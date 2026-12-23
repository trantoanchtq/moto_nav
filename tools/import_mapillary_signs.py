#!/usr/bin/env python3
"""
MotoNav v2.1 Zero-Dependency Mapillary v4 Traffic Sign Importer (stdlib only).

Fetches z=14 Mapbox Vector Tiles (mly_map_feature_traffic_sign) using ONLY the
Mapillary Client Access Token (starts with "MLY|..."). Never needs Client Secret.
"""

from __future__ import annotations

import argparse
import gzip
import json
import math
import os
import re
import struct
import sys
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOLS_DIR = Path(__file__).resolve().parent
DEFAULT_OUT = ROOT / "data" / "mapillary_hanoi_signs.json"
DEFAULT_BBOX = "20.95,105.74,21.10,105.90"

sys.path.insert(0, str(TOOLS_DIR))
from protocol_v2 import (
    SIGN_CAM_SPEED,
    SIGN_ENTER_KDC,
    SIGN_EXIT_KDC,
    SIGN_HAZARD_BUMP,
    SIGN_NO_MOTO_AHEAD,
    SIGN_RAILWAY,
)


def _read_varint(buf: bytes, pos: int) -> tuple[int, int]:
    val = 0
    shift = 0
    while True:
        if pos >= len(buf):
            raise ValueError("Truncated protobuf varint")
        b = buf[pos]
        pos += 1
        val |= (b & 0x7F) << shift
        if not (b & 0x80):
            return val, pos
        shift += 7
        if shift > 70:
            raise ValueError("Protobuf varint overflow")


def _zigzag(v: int) -> int:
    return (v >> 1) ^ -(v & 1)


def _iter_pb_fields(buf: bytes):
    pos = 0
    n = len(buf)
    while pos < n:
        tag, pos = _read_varint(buf, pos)
        fn = tag >> 3
        wt = tag & 0x7
        if wt == 0:
            v, pos = _read_varint(buf, pos)
            yield fn, wt, v
        elif wt == 1:
            if pos + 8 > n:
                raise ValueError("Truncated fixed64")
            yield fn, wt, buf[pos:pos + 8]
            pos += 8
        elif wt == 2:
            ln, pos = _read_varint(buf, pos)
            if pos + ln > n:
                raise ValueError("Truncated bytes")
            yield fn, wt, buf[pos:pos + ln]
            pos += ln
        elif wt == 5:
            if pos + 4 > n:
                raise ValueError("Truncated fixed32")
            yield fn, wt, buf[pos:pos + 4]
            pos += 4
        else:
            raise ValueError(f"Unsupported protobuf wire type {wt}")


def _decode_mvt_value(raw: bytes):
    for fn, wt, val in _iter_pb_fields(raw):
        if fn == 1 and wt == 2:
            return val.decode("utf-8", errors="replace")
        if fn == 2 and wt == 5:
            return struct.unpack("<f", val)[0]
        if fn == 3 and wt == 1:
            return struct.unpack("<d", val)[0]
        if fn == 4 and wt == 0:
            return val - (1 << 64) if val & (1 << 63) else val
        if fn == 5 and wt == 0:
            return val
        if fn == 6 and wt == 0:
            return _zigzag(val)
        if fn == 7 and wt == 0:
            return bool(val)
    return None


def _decode_packed_u32(raw: bytes) -> list[int]:
    out: list[int] = []
    pos = 0
    while pos < len(raw):
        v, pos = _read_varint(raw, pos)
        out.append(v)
    return out


def decode_mvt_points(tile_bytes: bytes, target_layer: str = "traffic_sign") -> list[tuple[float, float, dict]]:
    """Decode MVT v2.1 POINT features from target_layer into (norm_x, norm_y, props)."""
    if tile_bytes[:2] == b"\x1f\x8b":
        tile_bytes = gzip.decompress(tile_bytes)
    points: list[tuple[float, float, dict]] = []
    for fn, wt, layer_raw in _iter_pb_fields(tile_bytes):
        if fn != 3 or wt != 2:
            continue
        name = ""
        extent = 4096
        keys: list[str] = []
        values: list = []
        features: list[bytes] = []
        for lfn, lwt, lval in _iter_pb_fields(layer_raw):
            if lfn == 1 and lwt == 2:
                name = lval.decode("utf-8", errors="replace")
            elif lfn == 2 and lwt == 2:
                features.append(lval)
            elif lfn == 3 and lwt == 2:
                keys.append(lval.decode("utf-8", errors="replace"))
            elif lfn == 4 and lwt == 2:
                values.append(_decode_mvt_value(lval))
            elif lfn == 5 and lwt == 0:
                extent = int(lval) or 4096
        if name != target_layer:
            continue
        for fraw in features:
            ftype = 0
            tags: list[int] = []
            geom: list[int] = []
            for ffn, fwt, fval in _iter_pb_fields(fraw):
                if ffn == 2 and fwt == 2:
                    tags = _decode_packed_u32(fval)
                elif ffn == 3 and fwt == 0:
                    ftype = int(fval)
                elif ffn == 4 and fwt == 2:
                    geom = _decode_packed_u32(fval)
            if ftype != 1 or not geom:
                continue
            props = {}
            for i in range(0, len(tags) - 1, 2):
                ki, vi = tags[i], tags[i + 1]
                if ki < len(keys) and vi < len(values):
                    props[keys[ki]] = values[vi]
            cx = cy = 0
            gi = 0
            while gi < len(geom):
                cmd_int = geom[gi]
                gi += 1
                cmd_id = cmd_int & 0x7
                count = cmd_int >> 3
                if cmd_id == 1:  # MoveTo
                    for _ in range(count):
                        if gi + 1 >= len(geom):
                            break
                        cx += _zigzag(geom[gi])
                        cy += _zigzag(geom[gi + 1])
                        gi += 2
                        points.append((cx / extent, cy / extent, props))
                else:
                    break
    return points


def tile_point_to_latlon(z: int, tx: int, ty: int, norm_x: float, norm_y: float) -> tuple[float, float]:
    scale = float(1 << z)
    lon = ((tx + norm_x) / scale) * 360.0 - 180.0
    n = math.pi - (2.0 * math.pi * (ty + norm_y)) / scale
    lat = math.degrees(math.atan(math.sinh(n)))
    return lat, lon


def latlon_to_tile(lat: float, lon: float, z: int = 14) -> tuple[int, int]:
    scale = float(1 << z)
    tx = int((lon + 180.0) / 360.0 * scale)
    lat_rad = math.radians(max(-85.0511, min(85.0511, lat)))
    ty = int((1.0 - math.log(math.tan(lat_rad) + 1.0 / math.cos(lat_rad)) / math.pi) * 0.5 * scale)
    return tx, ty


def bbox_to_tiles(min_lat: float, min_lon: float, max_lat: float, max_lon: float, z: int = 14) -> list[tuple[int, int]]:
    tx0, ty1 = latlon_to_tile(min_lat, min_lon, z)
    tx1, ty0 = latlon_to_tile(max_lat, max_lon, z)
    return [(tx, ty) for tx in range(min(tx0, tx1), max(tx0, tx1) + 1) for ty in range(min(ty0, ty1), max(ty0, ty1) + 1)]


def haversine_m(lat1: float, lon1: float, lat2: float, lon2: float) -> float:
    p1, p2 = math.radians(lat1), math.radians(lat2)
    dp = math.radians(lat2 - lat1)
    dl = math.radians(lon2 - lon1)
    a = math.sin(dp * 0.5) ** 2 + math.cos(p1) * math.cos(p2) * math.sin(dl * 0.5) ** 2
    return 2.0 * 6371000.0 * math.asin(min(1.0, math.sqrt(a)))


def map_mapillary_sign(object_value: str) -> dict | None:
    """Map Mapillary v4 traffic sign taxonomy string to MotoNav alert or speed_sign audit entry."""
    s = (object_value or "").strip().lower()
    if not s:
        return None
    if "no-motorcycles" in s or "no-mopeds" in s:
        return {"kind": "alert", "sign_type": SIGN_NO_MOTO_AHEAD, "value": 0}
    if "railroad-crossing" in s or "level-crossing" in s:
        return {"kind": "alert", "sign_type": SIGN_RAILWAY, "value": 0}
    if "warning--bump" in s or "uneven-road" in s or "warning--dip" in s:
        return {"kind": "alert", "sign_type": SIGN_HAZARD_BUMP, "value": 0}
    if "end-of-built-up-area" in s or "end-of-city-limit" in s:
        return {"kind": "alert", "sign_type": SIGN_EXIT_KDC, "value": 0}
    if "built-up-area" in s or "city-limit" in s:
        return {"kind": "alert", "sign_type": SIGN_ENTER_KDC, "value": 50}
    if "speed-camera" in s:
        return {"kind": "alert", "sign_type": SIGN_CAM_SPEED, "value": 0}
    m = re.match(r"regulatory--maximum-speed-limit-(\d+)", s)
    if m:
        val = int(m.group(1))
        if 10 <= val <= 130:
            return {"kind": "speed_sign", "value": val}
    return None


def dedup_points(items: list[dict], key_field: str, radius_m: float = 25.0) -> list[dict]:
    kept: list[dict] = []
    for it in items:
        kv = it[key_field]
        lat, lon = float(it["lat"]), float(it["lon"])
        if any(k[key_field] == kv and haversine_m(lat, lon, float(k["lat"]), float(k["lon"])) <= radius_m for k in kept):
            continue
        kept.append(it)
    return kept


def load_env_token(cli_token: str = "") -> str:
    if cli_token.strip():
        return cli_token.strip()
    for k in ("MAPILLARY_ACCESS_TOKEN", "MAPILLARY_CLIENT_TOKEN"):
        if os.environ.get(k, "").strip():
            return os.environ[k].strip()
    env_path = TOOLS_DIR / ".env"
    if env_path.exists():
        for line in env_path.read_text(encoding="utf-8").splitlines():
            line = line.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            k, v = line.split("=", 1)
            k = k.strip()
            v = v.strip().strip('"').strip("'")
            if k in ("MAPILLARY_ACCESS_TOKEN", "MAPILLARY_CLIENT_TOKEN") and v:
                return v
    return ""


def fetch_hanoi_signs(token: str, bbox: tuple[float, float, float, float], z: int = 14) -> dict:
    min_lat, min_lon, max_lat, max_lon = bbox
    tiles = bbox_to_tiles(min_lat, min_lon, max_lat, max_lon, z)
    print(f"Fetching {len(tiles)} Mapillary z={z} traffic_sign tiles...")
    raw_alerts: list[dict] = []
    raw_speed_signs: list[dict] = []
    fetched = 0
    for idx, (tx, ty) in enumerate(tiles, 1):
        url = f"https://tiles.mapillary.com/maps/vtp/mly_map_feature_traffic_sign/2/{z}/{tx}/{ty}?access_token={token}"
        req = urllib.request.Request(url, headers={"User-Agent": "MotoNav-Mapillary/2.1"})
        try:
            with urllib.request.urlopen(req, timeout=20) as resp:
                if resp.status == 204:
                    continue
                body = resp.read()
        except urllib.error.HTTPError as exc:
            if exc.code in (204, 404):
                continue
            raise RuntimeError(f"Mapillary HTTP {exc.code} on tile {z}/{tx}/{ty}: {exc.reason}") from exc
        fetched += 1
        for nx, ny, props in decode_mvt_points(body, "traffic_sign"):
            lat, lon = tile_point_to_latlon(z, tx, ty, nx, ny)
            if not (min_lat <= lat <= max_lat and min_lon <= lon <= max_lon):
                continue
            obj_val = str(props.get("value") or props.get("object_value") or "")
            mapped = map_mapillary_sign(obj_val)
            if mapped is None:
                continue
            fid = str(props.get("id", f"{tx}_{ty}_{idx}"))
            if mapped["kind"] == "alert":
                raw_alerts.append({
                    "id": f"mly_{fid}",
                    "sign_type": mapped["sign_type"],
                    "value": mapped["value"],
                    "lat": round(lat, 6),
                    "lon": round(lon, 6),
                    "heading_deg": 65535,
                    "mapillary_value": obj_val,
                    "source": "mapillary",
                })
            else:
                raw_speed_signs.append({
                    "id": f"mly_spd_{fid}",
                    "speed_limit_kmh": mapped["value"],
                    "lat": round(lat, 6),
                    "lon": round(lon, 6),
                    "mapillary_value": obj_val,
                    "source": "mapillary",
                })
        if idx % 25 == 0 or idx == len(tiles):
            print(f"  Progress: {idx}/{len(tiles)} tiles (alerts={len(raw_alerts)}, speed_signs={len(raw_speed_signs)})")

    alerts = dedup_points(raw_alerts, "sign_type", radius_m=25.0)
    speed_signs = dedup_points(raw_speed_signs, "speed_limit_kmh", radius_m=25.0)
    return {
        "schema_version": 1,
        "note": "Imported from Mapillary v4 mly_map_feature_traffic_sign vector tiles (speed_signs kept separate for road-zone auditing).",
        "tiles_queried": len(tiles),
        "tiles_nonempty": fetched,
        "speed_zones": [],
        "alerts": alerts,
        "speed_signs": speed_signs,
    }


def _pb_varint(v: int) -> bytes:
    out = bytearray()
    while True:
        b = v & 0x7F
        v >>= 7
        out.append(b | 0x80 if v else b)
        if not v:
            return bytes(out)


def _pb_zz(v: int) -> int:
    return (v << 1) ^ (v >> 63)


def _pb_bytes(fn: int, data: bytes) -> bytes:
    return _pb_varint((fn << 3) | 2) + _pb_varint(len(data)) + data


def _build_synthetic_mvt_tile(tx: int, ty: int, z: int, pts: list[tuple[float, float, str]]) -> bytes:
    extent = 4096
    scale = float(1 << z)
    keys = [b"value"]
    vals = []
    feats = []
    for lat, lon, obj_val in pts:
        # Forward Slippy Map coords inside tile (tx, ty)
        fx = (lon + 180.0) / 360.0 * scale - tx
        lat_rad = math.radians(lat)
        fy = (1.0 - math.log(math.tan(lat_rad) + 1.0 / math.cos(lat_rad)) / math.pi) * 0.5 * scale - ty
        px = int(round(fx * extent))
        py = int(round(fy * extent))
        vi = len(vals)
        vals.append(_pb_bytes(1, obj_val.encode("utf-8")))
        tags = _pb_bytes(2, _pb_varint(0) + _pb_varint(vi))
        geom = _pb_bytes(4, _pb_varint((1 << 3) | 1) + _pb_varint(_pb_zz(px)) + _pb_varint(_pb_zz(py)))
        feats.append(tags + _pb_varint(3 << 3) + _pb_varint(1) + geom)

    layer = (
        _pb_bytes(1, b"traffic_sign")
        + b"".join(_pb_bytes(2, f) for f in feats)
        + b"".join(_pb_bytes(3, k) for k in keys)
        + b"".join(_pb_bytes(4, v) for v in vals)
        + _pb_varint(5 << 3) + _pb_varint(extent)
    )
    return _pb_bytes(3, layer)


def self_test() -> None:
    z = 14
    lat0, lon0 = 21.0285, 105.8542
    tx, ty = latlon_to_tile(lat0, lon0, z)
    tile = _build_synthetic_mvt_tile(tx, ty, z, [
        (21.02850, 105.85420, "regulatory--no-motorcycles--g1"),
        (21.02854, 105.85422, "regulatory--no-motorcycles--g1"),  # ~5m dup
        (21.02900, 105.85500, "regulatory--maximum-speed-limit-50--g1"),
        (21.03000, 105.85600, "warning--railroad-crossing--g1"),
    ])
    pts = decode_mvt_points(tile)
    assert len(pts) == 4, f"Expected 4 MVT points, got {len(pts)}"
    alerts = []
    speeds = []
    for nx, ny, props in pts:
        la, lo = tile_point_to_latlon(z, tx, ty, nx, ny)
        m = map_mapillary_sign(props["value"])
        assert m is not None
        if m["kind"] == "alert":
            alerts.append({"sign_type": m["sign_type"], "value": m["value"], "lat": la, "lon": lo})
        else:
            speeds.append({"speed_limit_kmh": m["value"], "lat": la, "lon": lo})
    assert haversine_m(lat0, lon0, alerts[0]["lat"], alerts[0]["lon"]) < 2.0
    ded_a = dedup_points(alerts, "sign_type", radius_m=25.0)
    assert len(ded_a) == 2, f"Expected 2 deduped alerts, got {len(ded_a)}"
    assert {a["sign_type"] for a in ded_a} == {SIGN_NO_MOTO_AHEAD, SIGN_RAILWAY}
    assert len(speeds) == 1 and speeds[0]["speed_limit_kmh"] == 50
    # Gzip wrapper must also decode cleanly
    assert len(decode_mvt_points(gzip.compress(tile))) == 4
    print("import_mapillary_signs self-test: ALL PASSED")


def main() -> None:
    parser = argparse.ArgumentParser(description="Import Hanoi traffic signs from Mapillary v4 vector tiles")
    parser.add_argument("--token", default="", help="Mapillary Client Access Token (MLY|...); or set MAPILLARY_ACCESS_TOKEN in tools/.env")
    parser.add_argument("--bbox", default=DEFAULT_BBOX, help="min_lat,min_lon,max_lat,max_lon (default inner Hanoi)")
    parser.add_argument("--zoom", type=int, default=14, help="Tile zoom (default 14)")
    parser.add_argument("--out", default=str(DEFAULT_OUT), help="Output JSON path")
    parser.add_argument("--merge", action="store_true", help="Merge imported alerts into Hanoi live pack & hanoi_signs.bin")
    parser.add_argument("--self-test", action="store_true", help="Run offline MVT v2.1 decoding & dedup test")
    args = parser.parse_args()

    if args.self_test:
        self_test()
        return

    token = load_env_token(args.token)
    if not token:
        print(
            "Thiếu Mapillary Access Token (Client Token, bắt đầu bằng 'MLY|...').\n"
            "KHÔNG dùng Client Secret hay Authorization URL.\n"
            f"Thêm dòng sau vào {TOOLS_DIR / '.env'} rồi chạy lại:\n"
            "  MAPILLARY_ACCESS_TOKEN=MLY|...",
            file=sys.stderr,
        )
        sys.exit(2)

    parts = [float(x.strip()) for x in args.bbox.split(",")]
    if len(parts) != 4:
        raise ValueError("--bbox must be min_lat,min_lon,max_lat,max_lon")
    data = fetch_hanoi_signs(token, (parts[0], parts[1], parts[2], parts[3]), z=args.zoom)
    out_path = Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding="utf-8")
    print(f"Saved {out_path}: {len(data['alerts'])} alerts, {len(data['speed_signs'])} speed_signs")

    if args.merge:
        from enrich_hanoi_data import merge_extra_file
        res = merge_extra_file(out_path, merge_bin=True)
        print("Merged:", json.dumps(res, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
