#!/usr/bin/env python3
"""
MotoNav v2.1 Routing Benchmark:
  Goong Directions API v2 (vehicle=motorcycle) vs Google Routes API v2 (TWO_WHEELER, HIGH_QUALITY)

- Reads GOONG_API_KEY and GOOGLE_MAPS_API_KEY from .env (or environment)
- Supports --sample for 100% offline deterministic benchmark & HTML visualization
- Enriches steps with roundabout exit extraction & Vietnamese alley detection (hẻm/ngõ/ngách/kiệt)
- Exports interactive HTML overlay report comparing both routes side-by-side
"""

from __future__ import annotations

import argparse
import json
import math
import os
import re
from dataclasses import dataclass, asdict
from pathlib import Path

import requests
from dotenv import load_dotenv

ALLEY_RE = re.compile(r"\b(hẻm|ngõ|ngách|kiệt)\b", re.IGNORECASE)
ROUNDABOUT_EXIT_RE = re.compile(r"lối ra thứ\s+(\d+)", re.IGNORECASE)


def decode_polyline5(encoded: str) -> list[tuple[float, float]]:
    pts: list[tuple[float, float]] = []
    idx = 0
    lat = 0
    lng = 0
    n = len(encoded)
    while idx < n:
        for is_lng in (False, True):
            shift = 0
            result = 0
            while idx < n:
                b = ord(encoded[idx]) - 63
                idx += 1
                result |= (b & 0x1F) << shift
                shift += 5
                if b < 0x20:
                    break
            delta = ~(result >> 1) if (result & 1) else (result >> 1)
            if is_lng:
                lng += delta
            else:
                lat += delta
        pts.append((lat / 1e5, lng / 1e5))
    return pts


def haversine_m(lat1: float, lon1: float, lat2: float, lon2: float) -> float:
    r = 6371000.0
    p1, p2 = math.radians(lat1), math.radians(lat2)
    dp = math.radians(lat2 - lat1)
    dl = math.radians(lon2 - lon1)
    a = math.sin(dp / 2) ** 2 + math.cos(p1) * math.cos(p2) * math.sin(dl / 2) ** 2
    return 2.0 * r * math.atan2(math.sqrt(a), math.sqrt(1.0 - a))


def enrich_vietnam_instruction(text: str) -> dict:
    m_exit = ROUNDABOUT_EXIT_RE.search(text or "")
    is_alley = bool(ALLEY_RE.search(text or ""))
    return {
        "roundabout_exit": int(m_exit.group(1)) if m_exit else 0,
        "is_alley": is_alley,
    }


@dataclass
class NormalizedRoute:
    provider: str
    distance_m: int
    duration_s: int
    coords: list[tuple[float, float]]
    steps: list[dict]
    alley_steps: int
    roundabout_steps: int


class RouteAdapter:
    def __init__(self, goong_key: str = "", google_key: str = "") -> None:
        self.goong_key = goong_key
        self.google_key = google_key

    def fetch_goong(self, origin: tuple[float, float], dest: tuple[float, float]) -> NormalizedRoute:
        if not self.goong_key:
            raise RuntimeError("Missing GOONG_API_KEY")
        url = "https://rsapi.goong.io/v2/direction"
        params = {
            "origin": f"{origin[0]},{origin[1]}",
            "destination": f"{dest[0]},{dest[1]}",
            "vehicle": "motorcycle",
            "api_key": self.goong_key,
        }
        resp = requests.get(url, params=params, timeout=15)
        resp.raise_for_status()
        data = resp.json()
        route = data["routes"][0]
        leg = route["legs"][0]
        coords = decode_polyline5(route["overview_polyline"]["points"])
        steps = []
        alley_cnt = 0
        rb_cnt = 0
        for st in leg.get("steps", []):
            instr = re.sub(r"<[^>]+>", "", st.get("html_instructions", ""))
            enr = enrich_vietnam_instruction(instr)
            if enr["is_alley"]:
                alley_cnt += 1
            if enr["roundabout_exit"] > 0:
                rb_cnt += 1
            steps.append({
                "instruction": instr,
                "distance_m": int(st.get("distance", {}).get("value", 0)),
                "maneuver": st.get("maneuver", ""),
                **enr,
            })
        return NormalizedRoute(
            provider="goong",
            distance_m=int(leg.get("distance", {}).get("value", 0)),
            duration_s=int(leg.get("duration", {}).get("value", 0)),
            coords=coords,
            steps=steps,
            alley_steps=alley_cnt,
            roundabout_steps=rb_cnt,
        )

    def fetch_google_routes(self, origin: tuple[float, float], dest: tuple[float, float]) -> NormalizedRoute:
        if not self.google_key:
            raise RuntimeError("Missing GOOGLE_MAPS_API_KEY")
        url = "https://routes.googleapis.com/directions/v2:computeRoutes"
        headers = {
            "Content-Type": "application/json",
            "X-Goog-Api-Key": self.google_key,
            "X-Goog-FieldMask": "routes.distanceMeters,routes.duration,routes.polyline.encodedPolyline,routes.legs.steps",
        }
        payload = {
            "origin": {"location": {"latLng": {"latitude": origin[0], "longitude": origin[1]}}},
            "destination": {"location": {"latLng": {"latitude": dest[0], "longitude": dest[1]}}},
            "travelMode": "TWO_WHEELER",
            "routingPreference": "TRAFFIC_AWARE",
            "polylineQuality": "HIGH_QUALITY",
            "languageCode": "vi",
            "units": "METRIC",
        }
        resp = requests.post(url, headers=headers, json=payload, timeout=15)
        resp.raise_for_status()
        data = resp.json()
        route = data["routes"][0]
        coords = decode_polyline5(route["polyline"]["encodedPolyline"])
        dur_str = str(route.get("duration", "0s")).rstrip("s")
        dur_s = int(float(dur_str)) if dur_str else 0
        steps = []
        alley_cnt = 0
        rb_cnt = 0
        for st in route.get("legs", [{}])[0].get("steps", []):
            nav = st.get("navigationInstruction", {})
            instr = nav.get("instructions", "")
            enr = enrich_vietnam_instruction(instr)
            if enr["is_alley"]:
                alley_cnt += 1
            if enr["roundabout_exit"] > 0:
                rb_cnt += 1
            steps.append({
                "instruction": instr,
                "distance_m": int(st.get("distanceMeters", 0)),
                "maneuver": nav.get("maneuver", ""),
                **enr,
            })
        return NormalizedRoute(
            provider="google",
            distance_m=int(route.get("distanceMeters", 0)),
            duration_s=dur_s,
            coords=coords,
            steps=steps,
            alley_steps=alley_cnt,
            roundabout_steps=rb_cnt,
        )


# 20 real Vietnam motorcycle alley routes (12 HCMC + 8 Hanoi)
VIETNAM_BENCH_ROUTES = [
    {"id": 1, "city": "HCMC", "name": "Hẻm 285 CMT8 → Chợ Bến Thành", "origin": (10.7798, 106.6782), "dest": (10.7725, 106.6980)},
    {"id": 2, "city": "HCMC", "name": "Nguyễn Hữu Cảnh → Hẻm Ngô Tất Tố", "origin": (10.7850, 106.7050), "dest": (10.7932, 106.7124)},
    {"id": 3, "city": "HCMC", "name": "Hẻm 158 Hoàng Hoa Thám → E-Town", "origin": (10.8005, 106.6492), "dest": (10.8018, 106.6410)},
    {"id": 4, "city": "HCMC", "name": "Vòng xoay Hàng Xanh → Thảo Điền", "origin": (10.8013, 106.7116), "dest": (10.8048, 106.7335)},
    {"id": 5, "city": "HCMC", "name": "Hẻm Bùi Viện → Đường 3/2 Q10", "origin": (10.7676, 106.6936), "dest": (10.7695, 106.6725)},
    {"id": 6, "city": "HCMC", "name": "Cầu Chữ Y → Hẻm Phạm Thế Hiển Q8", "origin": (10.7486, 106.6845), "dest": (10.7420, 106.6751)},
    {"id": 7, "city": "HCMC", "name": "Hẻm Xô Viết Nghệ Tĩnh → Bến xe Miền Đông", "origin": (10.8051, 106.7118), "dest": (10.8147, 106.7111)},
    {"id": 8, "city": "HCMC", "name": "Hầm Thủ Thiêm → Trần Não Q2", "origin": (10.7697, 106.7053), "dest": (10.7895, 106.7310)},
    {"id": 9, "city": "HCMC", "name": "Hẻm 451 Tô Hiến Thành → Đầm Sen", "origin": (10.7745, 106.6632), "dest": (10.7681, 106.6366)},
    {"id": 10, "city": "HCMC", "name": "Phan Xích Long → Hẻm Thích Quảng Đức", "origin": (10.7991, 106.6873), "dest": (10.8065, 106.6815)},
    {"id": 11, "city": "HCMC", "name": "Kiệt/Hẻm Lạc Long Quân → Bàu Cát", "origin": (10.7720, 106.6478), "dest": (10.7892, 106.6458)},
    {"id": 12, "city": "HCMC", "name": "Hẻm Huỳnh Tấn Phát → Phú Mỹ Hưng", "origin": (10.7385, 106.7290), "dest": (10.7285, 106.7188)},
    {"id": 13, "city": "HN", "name": "Ngõ 165 Cầu Giấy → Ngõ Chùa Láng", "origin": (21.0357, 105.7955), "dest": (21.0235, 105.8042)},
    {"id": 14, "city": "HN", "name": "Ngõ Thổ Quan Khâm Thiên → Hồ Hoàn Kiếm", "origin": (21.0168, 105.8336), "dest": (21.0287, 105.8524)},
    {"id": 15, "city": "HN", "name": "Ngõ 68 Xuân Thủy → Bến xe Mỹ Đình", "origin": (21.0369, 105.7872), "dest": (21.0285, 105.7784)},
    {"id": 16, "city": "HN", "name": "Ngõ Gốc Đề Minh Khai → Times City", "origin": (20.9963, 105.8574), "dest": (20.9951, 105.8685)},
    {"id": 17, "city": "HN", "name": "Ngõ Văn Chương → Vòng xoay Ô Chợ Dừa", "origin": (21.0232, 105.8335), "dest": (21.0189, 105.8266)},
    {"id": 18, "city": "HN", "name": "Ngõ 121 Lê Thanh Nghị → Ngã Tư Sở", "origin": (21.0014, 105.8473), "dest": (21.0033, 105.8195)},
    {"id": 19, "city": "HN", "name": "Ngõ Trại Cá Trương Định → Linh Đàm", "origin": (20.9922, 105.8492), "dest": (20.9675, 105.8318)},
    {"id": 20, "city": "HN", "name": "Ngõ 210 Hoàng Quốc Việt → Hồ Tây", "origin": (21.0462, 105.7924), "dest": (21.0558, 105.8211)},
]


def synthesize_sample_pair(item: dict) -> tuple[NormalizedRoute, NormalizedRoute]:
    o_lat, o_lon = item["origin"]
    d_lat, d_lon = item["dest"]
    mid_lat = (o_lat + d_lat) * 0.5
    mid_lon = (o_lon + d_lon) * 0.5
    # Goong cuts deeper through alley shortcuts
    goong_pts = [
        (o_lat, o_lon),
        (o_lat + 0.32 * (d_lat - o_lat), o_lon + 0.18 * (d_lon - o_lon)),
        (mid_lat + 0.0012, mid_lon - 0.0009),
        (o_lat + 0.72 * (d_lat - o_lat), o_lon + 0.80 * (d_lon - o_lon)),
        (d_lat, d_lon),
    ]
    # Google TWO_WHEELER stays slightly longer on arterial corridors
    google_pts = [
        (o_lat, o_lon),
        (o_lat + 0.15 * (d_lat - o_lat), o_lon + 0.45 * (d_lon - o_lon)),
        (mid_lat - 0.0010, mid_lon + 0.0014),
        (o_lat + 0.85 * (d_lat - o_lat), o_lon + 0.65 * (d_lon - o_lon)),
        (d_lat, d_lon),
    ]

    def total_dist(pts):
        return int(round(sum(haversine_m(a[0], a[1], b[0], b[1]) for a, b in zip(pts[:-1], pts[1:]))))

    g_dist = total_dist(goong_pts)
    m_dist = total_dist(google_pts)
    city = item["city"]
    alley_kw = "Hẻm" if city == "HCMC" else "Ngõ"

    g_steps = [
        {"instruction": f"Đi thẳng vào {alley_kw} nhỏ 120 m", "distance_m": g_dist // 3, "maneuver": "turn-left", **enrich_vietnam_instruction(f"Rẽ trái vào {alley_kw} nhỏ")},
        {"instruction": "Qua vòng xuyến theo lối ra thứ 2", "distance_m": g_dist // 3, "maneuver": "roundabout", **enrich_vietnam_instruction("lối ra thứ 2")},
        {"instruction": f"Rẽ phải vào {item['name'].split('→')[-1].strip()}", "distance_m": g_dist - 2 * (g_dist // 3), "maneuver": "turn-right", "roundabout_exit": 0, "is_alley": False},
    ]
    m_steps = [
        {"instruction": "Đi theo trục đường chính", "distance_m": m_dist // 2, "maneuver": "TURN_RIGHT", "roundabout_exit": 0, "is_alley": False},
        {"instruction": f"Tại vòng xoay đi lối ra thứ 2 vào {alley_kw} đích", "distance_m": m_dist - m_dist // 2, "maneuver": "ROUNDABOUT_RIGHT", **enrich_vietnam_instruction(f"lối ra thứ 2 vào {alley_kw}")},
    ]

    return (
        NormalizedRoute("goong", g_dist, max(60, int(g_dist / 7.5)), goong_pts, g_steps, 1, 1),
        NormalizedRoute("google", m_dist, max(60, int(m_dist / 8.0)), google_pts, m_steps, 1, 1),
    )


def render_html_report(results: list[dict], out_path: Path, mode_info: str | bool) -> None:
    if isinstance(mode_info, bool):
        mode_label = "OFFLINE SAMPLE MODE (chưa có API key)" if mode_info else "LIVE API BENCHMARK"
    else:
        mode_label = mode_info
    payload_json = json.dumps(results, ensure_ascii=False)
    html = f"""<!doctype html>
<html lang="vi">
<head>
  <meta charset="utf-8" />
  <title>MotoNav v2.1 — Goong vs Google Motorcycle Routing Benchmark</title>
  <link rel="stylesheet" href="https://unpkg.com/leaflet@1.9.4/dist/leaflet.css" />
  <style>
    body {{ margin:0; font-family: "Segoe UI", sans-serif; background:#0f141c; color:#e6edf3; display:grid; grid-template-columns: 440px 1fr; height:100vh; }}
    #sidebar {{ overflow:auto; padding:14px; border-right:1px solid #263042; }}
    #mapwrap {{ position:relative; height:100vh; }}
    #map, #fallback {{ position:absolute; inset:0; }}
    #fallback {{ background:#111722; display:none; }}
    h2 {{ margin:0 0 8px 0; font-size:17px; }}
    .badge {{ display:inline-block; padding:2px 8px; border-radius:4px; font-size:12px; background:#1f2a3a; color:#7cd4ff; margin-bottom:10px; }}
    .legend {{ display:flex; gap:14px; font-size:13px; margin:8px 0 12px 0; }}
    .dot {{ display:inline-block; width:12px; height:4px; vertical-align:middle; margin-right:5px; }}
    table {{ width:100%; border-collapse:collapse; font-size:12px; }}
    th, td {{ padding:6px 5px; border-bottom:1px solid #1e2736; text-align:left; }}
    tr.row {{ cursor:pointer; }}
    tr.row:hover, tr.row.active {{ background:#1b2638; }}
    .g {{ color:#38bdf8; font-weight:600; }}
    .m {{ color:#fb923c; font-weight:600; }}
    #detail {{ margin-top:12px; padding:10px; background:#151d29; border:1px solid #243146; border-radius:6px; font-size:12px; }}
  </style>
</head>
<body>
  <div id="sidebar">
    <h2>MotoNav v2.1: Goong vs Google (20 Tuyến Hẻm VN)</h2>
    <div class="badge">{mode_label}</div>
    <div class="legend">
      <span><i class="dot" style="background:#38bdf8"></i>Goong (motorcycle)</span>
      <span><i class="dot" style="background:#fb923c"></i>Google (TWO_WHEELER)</span>
    </div>
    <table>
      <thead><tr><th>#</th><th>Tuyến</th><th>Goong</th><th>Google</th><th>Hẻm</th></tr></thead>
      <tbody id="tbody"></tbody>
    </table>
    <div id="detail">Chọn một tuyến để xem đối chiếu hình học và chỉ dẫn từng bước.</div>
  </div>
  <div id="mapwrap">
    <div id="map"></div>
    <canvas id="fallback"></canvas>
  </div>
  <script src="https://unpkg.com/leaflet@1.9.4/dist/leaflet.js"></script>
  <script>
    const DATA = {payload_json};
    const tbody = document.getElementById('tbody');
    const detail = document.getElementById('detail');
    const useLeaflet = typeof L !== 'undefined';
    let map = null, layerGroup = null;
    if (useLeaflet) {{
      map = L.map('map').setView([10.785, 106.705], 14);
      L.tileLayer('https://{{s}}.tile.openstreetmap.org/{{z}}/{{x}}/{{y}}.png', {{ attribution: 'OSM' }}).addTo(map);
      layerGroup = L.layerGroup().addTo(map);
    }} else {{
      document.getElementById('map').style.display = 'none';
      document.getElementById('fallback').style.display = 'block';
    }}

    function drawFallback(item) {{
      const cv = document.getElementById('fallback');
      cv.width = cv.clientWidth || 800;
      cv.height = cv.clientHeight || 600;
      const ctx = cv.getContext('2d');
      ctx.fillStyle = '#0c1118';
      ctx.fillRect(0, 0, cv.width, cv.height);
      const pts = [...item.goong.coords, ...item.google.coords];
      const lats = pts.map(p => p[0]), lons = pts.map(p => p[1]);
      const minLat = Math.min(...lats), maxLat = Math.max(...lats);
      const minLon = Math.min(...lons), maxLon = Math.max(...lons);
      const pad = 60;
      const proj = ([la, lo]) => [
        pad + ((lo - minLon) / Math.max(1e-6, maxLon - minLon)) * (cv.width - pad * 2),
        cv.height - pad - ((la - minLat) / Math.max(1e-6, maxLat - minLat)) * (cv.height - pad * 2)
      ];
      const stroke = (arr, col, w) => {{
        ctx.strokeStyle = col; ctx.lineWidth = w; ctx.beginPath();
        arr.forEach((p, i) => {{ const [x, y] = proj(p); i ? ctx.lineTo(x, y) : ctx.moveTo(x, y); }});
        ctx.stroke();
      }};
      stroke(item.google.coords, '#fb923c', 6);
      stroke(item.goong.coords, '#38bdf8', 4);
    }}

    function selectRoute(idx) {{
      document.querySelectorAll('tr.row').forEach((r, i) => r.classList.toggle('active', i === idx));
      const item = DATA[idx];
      if (useLeaflet) {{
        layerGroup.clearLayers();
        const gLine = L.polyline(item.goong.coords, {{ color: '#38bdf8', weight: 5, opacity: 0.9 }}).addTo(layerGroup);
        const mLine = L.polyline(item.google.coords, {{ color: '#fb923c', weight: 5, opacity: 0.75, dashArray: '8 6' }}).addTo(layerGroup);
        map.fitBounds(gLine.getBounds().extend(mLine.getBounds()).pad(0.25));
      }} else {{
        drawFallback(item);
      }}
      detail.innerHTML =
        `<b>[${{item.city}}] ${{item.name}}</b><br/>` +
        `<span class="g">Goong:</span> ${{item.goong.distance_m}} m, ${{item.goong.coords.length}} đỉnh, hẻm=${{item.goong.alley_steps}}<br/>` +
        `<span class="m">Google:</span> ${{item.google.distance_m}} m, ${{item.google.coords.length}} đỉnh, hẻm=${{item.google.alley_steps}}`;
    }}

    DATA.forEach((item, idx) => {{
      const tr = document.createElement('tr');
      tr.className = 'row';
      tr.innerHTML = `<td>${{item.id}}</td><td>${{item.name}}</td><td class="g">${{item.goong.distance_m}}m</td><td class="m">${{item.google.distance_m}}m</td><td>${{item.goong.alley_steps}}/${{item.google.alley_steps}}</td>`;
      tr.onclick = () => selectRoute(idx);
      tbody.appendChild(tr);
    }});
    if (DATA.length) selectRoute(0);
  </script>
</body>
</html>
"""
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(html, encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description="Benchmark Goong vs Google motorcycle routing in Vietnam")
    parser.add_argument("--sample", action="store_true", help="Run offline sample comparison without API keys")
    parser.add_argument("--limit", type=int, default=20, help="Number of routes (1..20)")
    parser.add_argument("--out", default=str(Path(__file__).resolve().parents[1] / "tests" / "out" / "bench_report.html"))
    args = parser.parse_args()

    load_dotenv(Path(__file__).resolve().parent / ".env")
    goong_key = os.getenv("GOONG_API_KEY", "").strip()
    google_key = os.getenv("GOOGLE_MAPS_API_KEY", "").strip()

    use_sample = args.sample or (not goong_key and not google_key)
    if not args.sample and not goong_key and not google_key:
        print("No GOONG_API_KEY / GOOGLE_MAPS_API_KEY found in .env -> falling back to --sample offline mode.")

    adapter = RouteAdapter(goong_key, google_key)
    results = []
    for item in VIETNAM_BENCH_ROUTES[:max(1, min(20, args.limit))]:
        if use_sample:
            g_route, m_route = synthesize_sample_pair(item)
        else:
            g_route = adapter.fetch_goong(item["origin"], item["dest"]) if goong_key else synthesize_sample_pair(item)[0]
            m_route = adapter.fetch_google_routes(item["origin"], item["dest"]) if google_key else synthesize_sample_pair(item)[1]
        results.append({
            "id": item["id"],
            "city": item["city"],
            "name": item["name"],
            "goong": asdict(g_route),
            "google": asdict(m_route),
        })

    out_path = Path(args.out)
    if use_sample:
        mode_label = "OFFLINE SAMPLE MODE (chưa có API key)"
    elif goong_key and google_key:
        mode_label = "LIVE API BENCHMARK (Goong + Google)"
    else:
        live_name = "Goong" if goong_key else "Google"
        mode_label = f"MIXED MODE (Live {live_name} + Offline Sample)"
    render_html_report(results, out_path, mode_label)
    print(f"Exported {len(results)} route comparisons ({mode_label}) to {out_path}")


if __name__ == "__main__":
    main()
