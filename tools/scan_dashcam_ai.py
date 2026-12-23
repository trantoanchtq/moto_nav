#!/usr/bin/env python3
"""
MotoNav v2.1 PC AI Dashcam Sign & Lane Extractor (stdlib + ffmpeg + Gemini Vision REST).

Takes an Android/action-cam MP4 + GPX/CSV track (or JPEG folder), extracts frames at 1-2 FPS,
sends frames to Gemini Vision (gemini-2.5-flash) using GEMINI_API_KEY from tools/.env, and
exports MotoNav-compatible alerts + lane drafts ready for enrich_hanoi_data.py --merge-extra.
"""

from __future__ import annotations

import argparse
import base64
import csv
import datetime
import json
import math
import os
import subprocess
import sys
import tempfile
import urllib.request
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOLS_DIR = Path(__file__).resolve().parent
DEFAULT_OUT = ROOT / "data" / "dashcam_ai_signs.json"

sys.path.insert(0, str(TOOLS_DIR))
from protocol_v2 import (
    SIGN_CAM_RED_LIGHT,
    SIGN_CAM_SPEED,
    SIGN_ENTER_KDC,
    SIGN_EXIT_KDC,
    SIGN_HAZARD_BUMP,
    SIGN_NO_MOTO_AHEAD,
    SIGN_RAILWAY,
)

GEMINI_PROMPT = """Analyze this Vietnamese dashcam frame for QCVN 41:2024 traffic signs, overhead lane boards (R.412/R.415), and enforcement cameras.
Return ONLY valid JSON:
{
  "alerts": [
    {"kind": "cam_red_light|cam_speed|enter_kdc|exit_kdc|railway|no_moto|bump", "value": 0, "confidence": 0.9, "note": "short Vietnamese description"}
  ],
  "lane_board": null or {
    "has_divider": true,
    "lanes": [
      {"dirs": ["straight"], "moto": false, "moto_only": false, "brt": false, "recommended": false}
    ]
  }
}
If nothing clear is visible, return {"alerts": [], "lane_board": null}. Do not guess."""

_KIND_TO_SIGN = {
    "cam_red_light": SIGN_CAM_RED_LIGHT,
    "cam_speed": SIGN_CAM_SPEED,
    "enter_kdc": SIGN_ENTER_KDC,
    "exit_kdc": SIGN_EXIT_KDC,
    "railway": SIGN_RAILWAY,
    "no_moto": SIGN_NO_MOTO_AHEAD,
    "bump": SIGN_HAZARD_BUMP,
}


def haversine_m(lat1: float, lon1: float, lat2: float, lon2: float) -> float:
    p1, p2 = math.radians(lat1), math.radians(lat2)
    dp = math.radians(lat2 - lat1)
    dl = math.radians(lon2 - lon1)
    a = math.sin(dp * 0.5) ** 2 + math.cos(p1) * math.cos(p2) * math.sin(dl * 0.5) ** 2
    return 2.0 * 6371000.0 * math.asin(min(1.0, math.sqrt(a)))


def bearing_deg(lat1: float, lon1: float, lat2: float, lon2: float) -> float:
    cos_lat = math.cos(math.radians((lat1 + lat2) * 0.5))
    dx = (lon2 - lon1) * cos_lat
    dy = lat2 - lat1
    if dx == 0.0 and dy == 0.0:
        return 0.0
    return (math.degrees(math.atan2(dx, dy)) + 360.0) % 360.0


def load_gpx_track(path: Path) -> list[tuple[float, float, float]]:
    """Return sorted [(t_sec_rel, lat, lon), ...] from GPX 1.0/1.1."""
    tree = ET.parse(path)
    root = tree.getroot()
    pts_raw: list[tuple[float, float, float]] = []
    for elem in root.iter():
        if not elem.tag.endswith("trkpt"):
            continue
        lat = float(elem.attrib["lat"])
        lon = float(elem.attrib["lon"])
        time_el = None
        for ch in elem:
            if ch.tag.endswith("time") and ch.text:
                time_el = ch.text.strip()
                break
        if time_el:
            dt = datetime.datetime.fromisoformat(time_el)
            if dt.tzinfo is None:
                dt = dt.replace(tzinfo=datetime.timezone.utc)
            pts_raw.append((dt.timestamp(), lat, lon))
    if not pts_raw:
        return []
    pts_raw.sort(key=lambda x: x[0])
    t0 = pts_raw[0][0]
    return [(t - t0, la, lo) for t, la, lo in pts_raw]


def load_csv_track(path: Path) -> list[tuple[float, float, float]]:
    """Load CSV with columns (time_s or timestamp, lat, lon)."""
    pts_raw: list[tuple[float, float, float]] = []
    with open(path, "r", encoding="utf-8", newline="") as fp:
        for row in csv.DictReader(fp):
            lat = float(row["lat"])
            lon = float(row["lon"])
            tval = row.get("time_s") or row.get("timestamp") or row.get("time") or ""
            try:
                ts = float(tval)
            except ValueError:
                dt = datetime.datetime.fromisoformat(str(tval).strip())
                if dt.tzinfo is None:
                    dt = dt.replace(tzinfo=datetime.timezone.utc)
                ts = dt.timestamp()
            pts_raw.append((ts, lat, lon))
    if not pts_raw:
        return []
    pts_raw.sort(key=lambda x: x[0])
    t0 = pts_raw[0][0]
    return [(t - t0, la, lo) for t, la, lo in pts_raw]


def interpolate_pose(track: list[tuple[float, float, float]], t_sec: float) -> tuple[float, float, float] | None:
    if not track or t_sec < track[0][0] or t_sec > track[-1][0]:
        return None
    if len(track) == 1:
        return (track[0][1], track[0][2], 0.0)
    for (t0, la0, lo0), (t1, la1, lo1) in zip(track[:-1], track[1:]):
        if t0 <= t_sec <= t1:
            span = max(1e-6, t1 - t0)
            u = (t_sec - t0) / span
            lat = la0 + (la1 - la0) * u
            lon = lo0 + (lo1 - lo0) * u
            hdg = bearing_deg(la0, lo0, la1, lo1)
            return (lat, lon, hdg)
    return None


def extract_frames_ffmpeg(video_path: Path, out_dir: Path, fps: float = 1.0) -> list[Path]:
    out_dir.mkdir(parents=True, exist_ok=True)
    cmd = ["ffmpeg", "-y", "-i", str(video_path), "-vf", f"fps={fps}", "-q:v", "4", str(out_dir / "frame_%06d.jpg")]
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode != 0:
        raise RuntimeError(f"ffmpeg exited {proc.returncode}: {proc.stderr[-500:]}")
    return sorted(out_dir.glob("frame_*.jpg"))


def load_gemini_key(cli_key: str = "") -> str:
    if cli_key.strip():
        return cli_key.strip()
    if os.environ.get("GEMINI_API_KEY", "").strip():
        return os.environ["GEMINI_API_KEY"].strip()
    env_path = TOOLS_DIR / ".env"
    if env_path.exists():
        for line in env_path.read_text(encoding="utf-8").splitlines():
            line = line.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            k, v = line.split("=", 1)
            if k.strip() == "GEMINI_API_KEY" and v.strip():
                return v.strip().strip('"').strip("'")
    return ""


def call_gemini_vision(img_path: Path, api_key: str) -> dict:
    b64 = base64.b64encode(img_path.read_bytes()).decode("ascii")
    payload = {
        "contents": [{
            "parts": [
                {"text": GEMINI_PROMPT},
                {"inlineData": {"mimeType": "image/jpeg", "data": b64}},
            ]
        }],
        "generationConfig": {"responseMimeType": "application/json", "temperature": 0.1},
    }
    url = f"https://generativelanguage.googleapis.com/v1beta/models/gemini-2.5-flash:generateContent?key={api_key}"
    req = urllib.request.Request(
        url,
        data=json.dumps(payload).encode("utf-8"),
        headers={"Content-Type": "application/json"},
        method="POST",
    )
    with urllib.request.urlopen(req, timeout=30) as resp:
        body = json.loads(resp.read().decode("utf-8"))
    txt = body["candidates"][0]["content"]["parts"][0]["text"]
    return json.loads(txt)


def convert_detections_to_motonav(
    det: dict,
    lat: float,
    lon: float,
    heading_deg: float,
    det_id: str,
    min_conf: float = 0.65,
) -> tuple[list[dict], list[dict]]:
    alerts: list[dict] = []
    segs: list[dict] = []
    for i, a in enumerate(det.get("alerts") or []):
        conf = float(a.get("confidence", 1.0))
        st = _KIND_TO_SIGN.get(str(a.get("kind", "")).strip().lower())
        if st is None or conf < min_conf:
            continue
        alerts.append({
            "id": f"ai_{det_id}_{i}",
            "sign_type": st,
            "value": int(a.get("value", 0) or 0),
            "lat": round(lat, 6),
            "lon": round(lon, 6),
            "heading_deg": int(round(heading_deg)) % 360,
            "note": str(a.get("note", "")),
            "source": "dashcam_ai",
        })
    board = det.get("lane_board")
    if isinstance(board, dict) and isinstance(board.get("lanes"), list) and 2 <= len(board["lanes"]) <= 8:
        # Project a 100m forward draft segment along vehicle heading
        d_m = 100.0
        rad = math.radians(heading_deg)
        dlat = (d_m * math.cos(rad)) / 111320.0
        dlon = (d_m * math.sin(rad)) / (111320.0 * max(0.2, math.cos(math.radians(lat))))
        segs.append({
            "id": f"ai_lane_{det_id}",
            "road": f"Biển làn AI ({lat:.5f}, {lon:.5f})",
            "start_lat": round(lat, 6),
            "start_lon": round(lon, 6),
            "end_lat": round(lat + dlat, 6),
            "end_lon": round(lon + dlon, 6),
            "heading_deg": int(round(heading_deg)) % 360,
            "heading_tol_deg": 40,
            "radius_m": 25,
            "warn_ahead_m": 100,
            "has_divider": bool(board.get("has_divider", False)),
            "source": "dashcam_ai",
            "lanes": board["lanes"],
        })
    return alerts, segs


def dedup_alerts(alerts: list[dict], radius_m: float = 30.0) -> list[dict]:
    kept: list[dict] = []
    for a in alerts:
        st = int(a["sign_type"])
        lat, lon = float(a["lat"]), float(a["lon"])
        if any(int(k["sign_type"]) == st and haversine_m(lat, lon, float(k["lat"]), float(k["lon"])) <= radius_m for k in kept):
            continue
        kept.append(a)
    return kept


def self_test() -> None:
    sample_gpx = """<?xml version="1.0" encoding="UTF-8"?>
<gpx version="1.1" xmlns="http://www.topografix.com/GPX/1/1">
  <trk><trkseg>
    <trkpt lat="21.0500" lon="105.7820"><time>2026-12-23T08:00:00Z</time></trkpt>
    <trkpt lat="21.0520" lon="105.7820"><time>2026-12-23T08:00:20Z</time></trkpt>
  </trkseg></trk>
</gpx>"""
    with tempfile.TemporaryDirectory() as td:
        gpx_p = Path(td) / "ride.gpx"
        gpx_p.write_text(sample_gpx, encoding="utf-8")
        track = load_gpx_track(gpx_p)
        assert len(track) == 2 and abs(track[1][0] - 20.0) < 1e-6
        pose = interpolate_pose(track, 10.0)
        assert pose is not None
        assert abs(pose[0] - 21.0510) < 1e-5 and abs(pose[1] - 105.7820) < 1e-5 and abs(pose[2] - 0.0) < 1.0

    fake_det = {
        "alerts": [
            {"kind": "cam_red_light", "value": 0, "confidence": 0.92, "note": "Cam phạt nguội"},
            {"kind": "no_moto", "value": 0, "confidence": 0.30, "note": "Low conf ignored"},
        ],
        "lane_board": {
            "has_divider": True,
            "lanes": [
                {"dirs": ["straight"], "moto": False, "moto_only": False, "brt": False, "recommended": False},
                {"dirs": ["straight"], "moto": True, "moto_only": True, "brt": False, "recommended": True},
            ],
        },
    }
    al, sg = convert_detections_to_motonav(fake_det, 21.051, 105.782, 0.0, "f001")
    assert len(al) == 1 and al[0]["sign_type"] == SIGN_CAM_RED_LIGHT
    assert len(sg) == 1 and len(sg[0]["lanes"]) == 2 and sg[0]["end_lat"] > sg[0]["start_lat"]
    al2, _ = convert_detections_to_motonav(fake_det, 21.0511, 105.7820, 0.0, "f002")  # ~11m dup
    assert len(dedup_alerts(al + al2, radius_m=30.0)) == 1
    print("scan_dashcam_ai self-test: ALL PASSED")


def main() -> None:
    parser = argparse.ArgumentParser(description="Extract MotoNav signs & lane boards from dashcam video + GPX/CSV")
    parser.add_argument("--video", default="", help="Input dashcam MP4/MOV video")
    parser.add_argument("--images-dir", default="", help="Alternatively scan an existing folder of JPEG frames")
    parser.add_argument("--gpx", default="", help="Matching GPX track file")
    parser.add_argument("--gps-csv", default="", help="Matching CSV track file (time_s/timestamp,lat,lon)")
    parser.add_argument("--fps", type=float, default=1.0, help="Frame extraction rate (default 1.0 FPS)")
    parser.add_argument("--api-key", default="", help="Gemini API key (or set GEMINI_API_KEY in tools/.env)")
    parser.add_argument("--dry-run", action="store_true", help="Extract & align frames to GPS without calling Gemini API")
    parser.add_argument("--out", default=str(DEFAULT_OUT), help="Output MotoNav extra JSON path")
    parser.add_argument("--merge", action="store_true", help="Merge output into Hanoi live pack & hanoi_signs.bin")
    parser.add_argument("--self-test", action="store_true", help="Run offline GPX/interpolation/conversion test")
    args = parser.parse_args()

    if args.self_test:
        self_test()
        return
    if not args.video and not args.images_dir:
        parser.error("Provide --video or --images-dir")
    if not args.gpx and not args.gps_csv:
        parser.error("Provide --gpx or --gps-csv")

    track = load_gpx_track(Path(args.gpx)) if args.gpx else load_csv_track(Path(args.gps_csv))
    if not track:
        raise RuntimeError("Empty GPS track")

    api_key = "" if args.dry_run else load_gemini_key(args.api_key)
    if not args.dry_run and not api_key:
        print(f"Thiếu GEMINI_API_KEY trong {TOOLS_DIR / '.env'} (hoặc dùng --dry-run).", file=sys.stderr)
        sys.exit(2)

    all_alerts: list[dict] = []
    all_segs: list[dict] = []
    with tempfile.TemporaryDirectory() as td:
        if args.video:
            frames = extract_frames_ffmpeg(Path(args.video), Path(td), fps=args.fps)
        else:
            frames = sorted(Path(args.images_dir).glob("*.jpg"))
        print(f"Frames ready: {len(frames)} (GPS track duration: {track[-1][0]:.1f}s)")
        for idx, img in enumerate(frames):
            t_sec = idx / max(0.05, args.fps)
            pose = interpolate_pose(track, t_sec)
            if pose is None:
                continue
            if args.dry_run:
                continue
            det = call_gemini_vision(img, api_key)
            al, sg = convert_detections_to_motonav(det, pose[0], pose[1], pose[2], f"{idx:05d}")
            all_alerts.extend(al)
            all_segs.extend(sg)

    result = {
        "schema_version": 1,
        "note": "Extracted by scan_dashcam_ai.py; verify before production riding.",
        "speed_zones": [],
        "alerts": dedup_alerts(all_alerts, radius_m=30.0),
        "segments": all_segs,
    }
    out_path = Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8")
    print(f"Saved {out_path}: {len(result['alerts'])} alerts, {len(result['segments'])} lane drafts")

    if args.merge:
        from enrich_hanoi_data import merge_extra_file
        print("Merged:", json.dumps(merge_extra_file(out_path, merge_bin=True), ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
