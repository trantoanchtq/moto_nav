#!/usr/bin/env python3
"""
MotoNav v2.1 Hanoi Map-Data Enrichment Builder & LAN Live-Sync Server (stdlib only).

Ground-truth rule:
- Every Hanoi intersection and lane polyline coordinate is resolved from REAL OpenStreetMap
  geometry via Overpass API. Unresolved targets are skipped and reported, never fabricated.
- Preserves existing demo_simulation, mapillary, dashcam_ai, and user_1tap_ios entries.
- Syncs moto_nav/data/{hanoi_lanes,vn_extra_signs}.json -> mobile_app/src/data/, writes
  data/hanoi_live_pack.json for Wi-Fi hot-reload on iPhone, and safely merges into
  mobile_app/modules/motonav-native/ios/Resources/hanoi_signs.bin preserving OSM speed zones.
"""

from __future__ import annotations

import argparse
import datetime
import functools
import http.server
import json
import math
import re
import socket
import sys
import time
import urllib.parse
import urllib.request
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DATA_DIR = ROOT / "data"
MOBILE_DATA_DIR = ROOT / "mobile_app" / "src" / "data"
DEFAULT_LANES_JSON = DATA_DIR / "hanoi_lanes.json"
DEFAULT_SIGNS_JSON = DATA_DIR / "vn_extra_signs.json"
DEFAULT_LIVE_PACK = DATA_DIR / "hanoi_live_pack.json"
DEFAULT_SIGNS_BIN = ROOT / "mobile_app" / "modules" / "motonav-native" / "ios" / "Resources" / "hanoi_signs.bin"

sys.path.insert(0, str(Path(__file__).resolve().parent))
from build_tiles import extract_osm_lanes_from_way, merge_extra_into_signs_bin
from protocol_v2 import SIGN_CAM_RED_LIGHT, SIGN_CAM_SPEED

HANOI_BBOX = (20.94, 105.74, 21.12, 105.92)  # min_lat, min_lon, max_lat, max_lon
OVERPASS_MIRRORS = [
    "https://overpass-api.de/api/interpreter",
    "https://overpass.kumi.systems/api/interpreter",
    "https://maps.mail.ru/osm/tools/overpass/api/interpreter",
]

PRESERVED_SOURCES = {"demo_simulation", "mapillary", "dashcam_ai", "user_1tap_ios", "user_pin"}
GENERATED_SOURCES = {"osm_overpass_intersection", "osm_overpass_camera", "osm_lanes_tag", "hanoi_corridor_osm_snapped", "template_verify_on_road"}

# Publicly announced Hanoi AI / red-light camera intersections (2025-2026 PC08 deployments).
# Exact coordinates are resolved exclusively from OSM street crossings; never hardcoded.
AI_CAMERA_INTERSECTIONS: list[tuple[str, str, list[str], list[str]]] = [
    ("hn_ai_giang_vo_cat_linh", "Giảng Võ – Cát Linh", ["giảng võ"], ["cát linh"]),
    ("hn_ai_giang_vo_lang_ha", "Giảng Võ – Láng Hạ", ["giảng võ"], ["láng hạ"]),
    ("hn_ai_giang_vo_la_thanh", "Giảng Võ – Đê La Thành", ["giảng võ"], ["la thành", "đê la thành"]),
    ("hn_ai_giang_vo_tran_huy_lieu", "Giảng Võ – Trần Huy Liệu", ["giảng võ"], ["trần huy liệu"]),
    ("hn_ai_dien_bien_phu_tran_phu", "Điện Biên Phủ – Trần Phú", ["điện biên phủ"], ["trần phú"]),
    ("hn_ai_dien_bien_phu_nguyen_tri_phuong", "Điện Biên Phủ – Nguyễn Tri Phương", ["điện biên phủ"], ["nguyễn tri phương"]),
    ("hn_ai_phan_dinh_phung_hang_cot", "Phan Đình Phùng – Hàng Cót", ["phan đình phùng"], ["hàng cót"]),
    ("hn_ai_o_cho_dua", "Ô Chợ Dừa (Khâm Thiên – Tôn Đức Thắng)", ["khâm thiên"], ["tôn đức thắng"]),
    ("hn_ai_xa_dan_pham_ngoc_thach", "Xã Đàn – Phạm Ngọc Thạch", ["xã đàn"], ["phạm ngọc thạch"]),
    ("hn_ai_dai_co_viet_giai_phong", "Đại Cồ Việt – Giải Phóng", ["đại cồ việt"], ["giải phóng"]),
    ("hn_ai_dai_co_viet_pho_hue", "Đại Cồ Việt – Phố Huế", ["đại cồ việt"], ["phố huế", "huế"]),
    ("hn_ai_pho_hue_tran_khat_chan", "Phố Huế – Trần Khát Chân", ["phố huế", "huế"], ["trần khát chân"]),
    ("hn_ai_lang_ha_thai_ha", "Láng Hạ – Thái Hà", ["láng hạ"], ["thái hà"]),
    ("hn_ai_lang_ha_huynh_thuc_khang", "Láng Hạ – Huỳnh Thúc Kháng", ["láng hạ"], ["huỳnh thúc kháng"]),
    ("hn_ai_lang_ha_lang", "Láng Hạ – Đường Láng", ["láng hạ"], ["láng"]),
    ("hn_ai_thai_ha_chua_boc", "Thái Hà – Chùa Bộc", ["thái hà"], ["chùa bộc"]),
    ("hn_ai_tay_son_chua_boc", "Tây Sơn – Chùa Bộc", ["tây sơn"], ["chùa bộc"]),
    ("hn_ai_nct_lang", "Nguyễn Chí Thanh – Đường Láng", ["nguyễn chí thanh"], ["láng"]),
    ("hn_ai_nct_kim_ma", "Nguyễn Chí Thanh – Kim Mã", ["nguyễn chí thanh"], ["kim mã"]),
    ("hn_ai_kim_ma_nui_truc", "Kim Mã – Núi Trúc", ["kim mã"], ["núi trúc"]),
    ("hn_ai_hoang_cau_la_thanh", "Hoàng Cầu – Đê La Thành", ["hoàng cầu"], ["la thành", "đê la thành"]),
    ("hn_ai_xuan_thuy_nps", "Xuân Thủy – Nguyễn Phong Sắc", ["xuân thủy"], ["nguyễn phong sắc"]),
    ("hn_ai_cau_giay_lang", "Cầu Giấy – Đường Láng", ["cầu giấy"], ["láng"]),
    ("hn_ai_pham_hung_xuan_thuy", "Phạm Hùng – Xuân Thủy", ["phạm hùng"], ["xuân thủy"]),
    ("hn_ai_pham_hung_me_tri", "Phạm Hùng – Mễ Trì", ["phạm hùng"], ["mễ trì"]),
    ("hn_ai_pham_hung_tdh", "Phạm Hùng – Trần Duy Hưng", ["phạm hùng"], ["trần duy hưng"]),
    ("hn_ai_pvd_hqv", "Phạm Văn Đồng – Hoàng Quốc Việt", ["phạm văn đồng"], ["hoàng quốc việt"]),
    ("hn_ai_pvd_co_nhue", "Phạm Văn Đồng – Cổ Nhuế", ["phạm văn đồng"], ["cổ nhuế"]),
    ("hn_ai_pvd_xuan_dinh", "Phạm Văn Đồng – Xuân Đỉnh", ["phạm văn đồng"], ["xuân đỉnh"]),
    ("hn_ai_pvd_tan_xuan", "Phạm Văn Đồng – Tân Xuân", ["phạm văn đồng"], ["tân xuân"]),
    ("hn_ai_vcc_xuan_la", "Võ Chí Công – Xuân La", ["võ chí công"], ["xuân la"]),
    ("hn_ai_vcc_nguyen_hoang_ton", "Võ Chí Công – Nguyễn Hoàng Tôn", ["võ chí công"], ["nguyễn hoàng tôn"]),
    ("hn_ai_au_co_lac_long_quan", "Âu Cơ – Lạc Long Quân", ["âu cơ"], ["lạc long quân"]),
    ("hn_ai_llq_hoang_hoa_tham", "Lạc Long Quân – Hoàng Hoa Thám", ["lạc long quân"], ["hoàng hoa thám"]),
    ("hn_ai_lvl_khuat_duy_tien", "Lê Văn Lương – Khuất Duy Tiến", ["lê văn lương"], ["khuất duy tiến"]),
    ("hn_ai_lvl_hoang_dao_thuy", "Lê Văn Lương – Hoàng Đạo Thúy", ["lê văn lương"], ["hoàng đạo thúy"]),
    ("hn_ai_lvl_lang", "Lê Văn Lương – Đường Láng", ["lê văn lương"], ["láng"]),
    ("hn_ai_kdt_tran_duy_hung", "Khuất Duy Tiến – Trần Duy Hưng", ["khuất duy tiến"], ["trần duy hưng"]),
    ("hn_ai_kdt_nguyen_trai", "Khuất Duy Tiến – Nguyễn Trãi", ["khuất duy tiến"], ["nguyễn trãi"]),
    ("hn_ai_nga_tu_so", "Ngã Tư Sở (Nguyễn Trãi – Trường Chinh)", ["nguyễn trãi"], ["trường chinh"]),
    ("hn_ai_nga_tu_vong", "Ngã Tư Vọng (Trường Chinh – Giải Phóng)", ["trường chinh"], ["giải phóng"]),
    ("hn_ai_giai_phong_kim_dong", "Giải Phóng – Kim Đồng", ["giải phóng"], ["kim đồng"]),
    ("hn_ai_giai_phong_ngoc_hoi", "Giải Phóng – Ngọc Hồi", ["giải phóng"], ["ngọc hồi"]),
    ("hn_ai_nvc_nguyen_son", "Nguyễn Văn Cừ – Nguyễn Sơn", ["nguyễn văn cừ"], ["nguyễn sơn"]),
    ("hn_ai_co_linh_dam_quang_trung", "Cổ Linh – Đàm Quang Trung", ["cổ linh"], ["đàm quang trung"]),
]

# Verified Hanoi lane-separation / BRT corridors snapped onto real OSM road centerlines.
# Rules reflect published Hanoi road markings; verify on-road / via dashcam AI.
CORRIDOR_SPECS: list[dict] = [
    {
        "id_prefix": "hn_pvd",
        "road": "Đường Phạm Văn Đồng",
        "names": ["phạm văn đồng"],
        "bbox": (21.036, 105.776, 21.084, 105.792),
        "allowed_headings": [(5, 55), (185, 55)],
        "has_divider": True,
        "radius_m": 32,
        "warn_ahead_m": 130,
        "lanes": [
            {"dirs": ["straight"], "moto": False, "recommended": False, "brt": False, "note": "Làn trong ô tô"},
            {"dirs": ["straight"], "moto": False, "recommended": False, "brt": False, "note": "Làn trong ô tô"},
            {"dirs": ["straight"], "moto": True, "moto_only": True, "recommended": True, "brt": False, "note": "Làn xe máy"},
            {"dirs": ["straight", "right"], "moto": True, "recommended": True, "brt": False, "note": "Làn ngoài"},
        ],
    },
    {
        "id_prefix": "hn_vcc",
        "road": "Đường Võ Chí Công",
        "names": ["võ chí công"],
        "bbox": (21.049, 105.799, 21.084, 105.820),
        "allowed_headings": [(15, 55), (195, 55)],
        "has_divider": True,
        "radius_m": 32,
        "warn_ahead_m": 130,
        "lanes": [
            {"dirs": ["straight"], "moto": False, "recommended": False, "brt": False},
            {"dirs": ["straight"], "moto": False, "recommended": False, "brt": False},
            {"dirs": ["straight"], "moto": False, "recommended": False, "brt": False},
            {"dirs": ["straight"], "moto": True, "moto_only": True, "recommended": True, "brt": False},
            {"dirs": ["straight", "right"], "moto": True, "recommended": True, "brt": False},
        ],
    },
    {
        "id_prefix": "hn_cau_nhat_tan",
        "road": "Cầu Nhật Tân",
        "names": ["cầu nhật tân"],
        "bbox": (21.082, 105.815, 21.122, 105.832),
        "allowed_headings": [(5, 55), (185, 55)],
        "has_divider": True,
        "radius_m": 30,
        "warn_ahead_m": 150,
        "lanes": [
            {"dirs": ["straight"], "moto": False, "recommended": False, "brt": False},
            {"dirs": ["straight"], "moto": False, "recommended": False, "brt": False},
            {"dirs": ["straight"], "moto": False, "recommended": False, "brt": False},
            {"dirs": ["straight"], "moto": True, "moto_only": True, "recommended": True, "brt": False},
        ],
    },
    {
        "id_prefix": "hn_lvl",
        "road": "Đường Lê Văn Lương (BRT)",
        "names": ["lê văn lương"],
        "bbox": (20.996, 105.788, 21.015, 105.816),
        "allowed_headings": [(60, 55), (240, 55)],
        "has_divider": False,
        "radius_m": 28,
        "warn_ahead_m": 120,
        "lanes": [
            {"dirs": ["straight"], "moto": False, "recommended": False, "brt": True, "note": "Làn BRT cấm xe máy"},
            {"dirs": ["straight"], "moto": True, "recommended": True, "brt": False},
            {"dirs": ["straight", "right"], "moto": True, "recommended": True, "brt": False},
        ],
    },
    {
        "id_prefix": "hn_to_huu",
        "road": "Đường Tố Hữu (BRT)",
        "names": ["tố hữu"],
        "bbox": (20.962, 105.748, 21.006, 105.802),
        "allowed_headings": [(58, 55), (238, 55)],
        "has_divider": False,
        "radius_m": 28,
        "warn_ahead_m": 120,
        "lanes": [
            {"dirs": ["straight"], "moto": False, "recommended": False, "brt": True, "note": "Làn BRT cấm xe máy"},
            {"dirs": ["straight"], "moto": True, "recommended": True, "brt": False},
            {"dirs": ["straight", "right"], "moto": True, "recommended": True, "brt": False},
        ],
    },
    {
        "id_prefix": "hn_cau_vinh_tuy",
        "road": "Cầu Vĩnh Tuy",
        "names": ["cầu vĩnh tuy"],
        "bbox": (20.998, 105.868, 21.022, 105.898),
        "allowed_headings": [(55, 55), (235, 55)],
        "has_divider": True,
        "radius_m": 30,
        "warn_ahead_m": 150,
        "lanes": [
            {"dirs": ["straight"], "moto": False, "recommended": False, "brt": False},
            {"dirs": ["straight"], "moto": False, "recommended": False, "brt": False},
            {"dirs": ["straight"], "moto": False, "recommended": False, "brt": False},
            {"dirs": ["straight"], "moto": True, "moto_only": True, "recommended": True, "brt": False},
        ],
    },
    {
        "id_prefix": "hn_giai_phong",
        "road": "Đường Giải Phóng",
        "names": ["giải phóng"],
        "bbox": (20.962, 105.834, 21.009, 105.849),
        "allowed_headings": [(2, 55), (182, 55)],
        "has_divider": False,
        "radius_m": 28,
        "warn_ahead_m": 120,
        "lanes": [
            {"dirs": ["straight", "left"], "moto": False, "recommended": False, "brt": False},
            {"dirs": ["straight"], "moto": False, "recommended": False, "brt": False},
            {"dirs": ["straight"], "moto": True, "recommended": True, "brt": False},
            {"dirs": ["straight", "right"], "moto": True, "recommended": False, "brt": False},
        ],
    },
]

_MAIN_HW_OK = {"motorway", "trunk", "primary", "secondary", "tertiary", "unclassified", "residential"}


def normalize_street_name(name: str) -> str:
    s = re.sub(r"\s+", " ", (name or "").strip().lower())
    for prefix in ("đường ", "phố ", "đại lộ ", "đ. ", "p. "):
        if s.startswith(prefix):
            s = s[len(prefix):].strip()
    return s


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


def ang_diff_deg(a: float, b: float) -> float:
    return ((a - b + 540.0) % 360.0) - 180.0


def _point_to_seg_m(lat: float, lon: float, lat1: float, lon1: float, lat2: float, lon2: float) -> float:
    cos_lat = math.cos(math.radians(lat))
    m_lat = 111320.0
    m_lon = 111320.0 * cos_lat
    px, py = (lon - lon1) * m_lon, (lat - lat1) * m_lat
    vx, vy = (lon2 - lon1) * m_lon, (lat2 - lat1) * m_lat
    len2 = vx * vx + vy * vy
    if len2 <= 1e-6:
        return math.hypot(px, py)
    t = max(0.0, min(1.0, (px * vx + py * vy) / len2))
    return math.hypot(px - t * vx, py - t * vy)


def rdp_simplify_ll(pts: list[tuple[float, float]], eps_m: float = 6.0) -> list[tuple[float, float]]:
    if len(pts) <= 2:
        return list(pts)
    keep = [False] * len(pts)
    keep[0] = True
    keep[-1] = True
    stack = [(0, len(pts) - 1)]
    while stack:
        i0, i1 = stack.pop()
        if i1 <= i0 + 1:
            continue
        best_d = -1.0
        best_i = -1
        a, b = pts[i0], pts[i1]
        for k in range(i0 + 1, i1):
            d = _point_to_seg_m(pts[k][0], pts[k][1], a[0], a[1], b[0], b[1])
            if d > best_d:
                best_d = d
                best_i = k
        if best_d > eps_m and best_i >= 0:
            keep[best_i] = True
            stack.append((i0, best_i))
            stack.append((best_i, i1))
    return [p for p, k in zip(pts, keep) if k]


def _split_long_or_curving(
    pts: list[tuple[float, float]],
    max_len_m: float = 350.0,
    max_turn_deg: float = 12.0,
) -> list[tuple[tuple[float, float], tuple[float, float]]]:
    """Emit straight (p0, p1) chunks <= max_len_m after simplifying gentle curvature."""
    simp = rdp_simplify_ll(pts, eps_m=6.0)
    # Merge collinear adjacent segments with bearing delta <= max_turn_deg unless too long
    merged: list[tuple[float, float]] = [simp[0]]
    for i in range(1, len(simp) - 1):
        p_prev = merged[-1]
        p_cur = simp[i]
        p_nxt = simp[i + 1]
        b1 = bearing_deg(p_prev[0], p_prev[1], p_cur[0], p_cur[1])
        b2 = bearing_deg(p_cur[0], p_cur[1], p_nxt[0], p_nxt[1])
        if abs(ang_diff_deg(b1, b2)) <= max_turn_deg and haversine_m(p_prev[0], p_prev[1], p_nxt[0], p_nxt[1]) <= max_len_m:
            continue
        merged.append(p_cur)
    merged.append(simp[-1])

    out: list[tuple[tuple[float, float], tuple[float, float]]] = []
    for a, b in zip(merged[:-1], merged[1:]):
        dist = haversine_m(a[0], a[1], b[0], b[1])
        if dist < 25.0:
            continue
        if dist <= max_len_m:
            out.append((a, b))
        else:
            steps = int(math.ceil(dist / max_len_m))
            for k in range(steps):
                t0 = k / steps
                t1 = (k + 1) / steps
                p0 = (a[0] + (b[0] - a[0]) * t0, a[1] + (b[1] - a[1]) * t0)
                p1 = (a[0] + (b[0] - a[0]) * t1, a[1] + (b[1] - a[1]) * t1)
                out.append((p0, p1))
    return out


def resolve_intersection(
    ways_a: list[dict],
    ways_b: list[dict],
    max_dist_m: float = 35.0,
) -> tuple[float, float] | None:
    """Resolve intersection center from real OSM way node lists; returns None if not found."""
    if not ways_a or not ways_b:
        return None
    nodes_a: dict[int, tuple[float, float]] = {}
    for w in ways_a:
        for nid, ll in zip(w["nodes"], w["pts"]):
            nodes_a[nid] = ll
    shared: list[tuple[float, float]] = []
    seen_shared: set[int] = set()
    for w in ways_b:
        for nid, ll in zip(w["nodes"], w["pts"]):
            if nid in nodes_a and nid not in seen_shared:
                seen_shared.add(nid)
                shared.append(ll)

    if shared:
        # Cluster around the first point with the most neighbors inside 75m (handles dual carriageways)
        best_cluster: list[tuple[float, float]] = []
        for p in shared:
            cl = [q for q in shared if haversine_m(p[0], p[1], q[0], q[1]) <= 75.0]
            if len(cl) > len(best_cluster):
                best_cluster = cl
        lat = sum(p[0] for p in best_cluster) / len(best_cluster)
        lon = sum(p[1] for p in best_cluster) / len(best_cluster)
        return (round(lat, 6), round(lon, 6))

    # Fallback: closest vertex-to-segment pair within max_dist_m
    best_d = max_dist_m + 1.0
    best_pt: tuple[float, float] | None = None
    for wa in ways_a:
        for pa in wa["pts"]:
            for wb in ways_b:
                pts_b = wb["pts"]
                for b0, b1 in zip(pts_b[:-1], pts_b[1:]):
                    d = _point_to_seg_m(pa[0], pa[1], b0[0], b0[1], b1[0], b1[1])
                    if d < best_d:
                        best_d = d
                        best_pt = pa
    if best_pt is not None and best_d <= max_dist_m:
        return (round(best_pt[0], 6), round(best_pt[1], 6))
    return None


def corridor_ways_to_segments(ways: list[dict], spec: dict) -> list[dict]:
    """Convert matched OSM ways for one Hanoi corridor into directional MotoNav lane segments."""
    bmin_lat, bmin_lon, bmax_lat, bmax_lon = spec["bbox"]
    wanted_names = set(spec["names"])
    allowed_hdgs: list[tuple[float, float]] = spec["allowed_headings"]
    out: list[dict] = []
    seen_seg: set[tuple[int, int, int, int, int]] = set()
    seq = 0

    for w in ways:
        tags = w.get("tags", {})
        hw = tags.get("highway", "")
        if hw not in _MAIN_HW_OK:
            continue
        if tags.get("bridge") == "viaduct" and "ring" in tags.get("name", "").lower():
            continue
        core = normalize_street_name(tags.get("name", ""))
        if core not in wanted_names:
            continue
        pts_all = w["pts"]
        # Filter vertices within corridor bbox with tiny margin so bridge approaches stay intact
        pts_in = [p for p in pts_all if bmin_lat <= p[0] <= bmax_lat and bmin_lon <= p[1] <= bmax_lon]
        if len(pts_in) < 2:
            continue
        oneway = tags.get("oneway") in ("yes", "1", "true") or tags.get("junction") == "roundabout"
        directions = [("fwd", pts_in)] if oneway else [("fwd", pts_in), ("bwd", list(reversed(pts_in)))]
        for dir_tag, dpts in directions:
            for a, b in _split_long_or_curving(dpts, max_len_m=350.0, max_turn_deg=12.0):
                hdg = bearing_deg(a[0], a[1], b[0], b[1])
                if not any(abs(ang_diff_deg(hdg, c)) <= tol for c, tol in allowed_hdgs):
                    continue
                ihdg = int(round(hdg)) % 360
                key = (
                    int(round(a[0] * 1e4)), int(round(a[1] * 1e4)),
                    int(round(b[0] * 1e4)), int(round(b[1] * 1e4)),
                    ihdg // 15,
                )
                if key in seen_seg:
                    continue
                seen_seg.add(key)
                seq += 1
                dir_lbl = "nb" if (ihdg >= 270 or ihdg <= 90) else "sb"
                out.append({
                    "id": f"{spec['id_prefix']}_{dir_lbl}_{seq}",
                    "road": f"{spec['road']} ({'chiều đi' if dir_tag == 'fwd' else 'chiều ngược'})",
                    "start_lat": round(a[0], 6),
                    "start_lon": round(a[1], 6),
                    "end_lat": round(b[0], 6),
                    "end_lon": round(b[1], 6),
                    "heading_deg": ihdg,
                    "heading_tol_deg": 40,
                    "radius_m": spec["radius_m"],
                    "warn_ahead_m": spec["warn_ahead_m"],
                    "has_divider": spec["has_divider"],
                    "source": "hanoi_corridor_osm_snapped",
                    "lanes": spec["lanes"],
                })
    return out


def fetch_overpass(query: str, timeout_s: int = 60) -> dict:
    payload = urllib.parse.urlencode({"data": query}).encode("utf-8")
    last_err: Exception | None = None
    for url in OVERPASS_MIRRORS:
        for attempt in range(2):
            try:
                req = urllib.request.Request(
                    url,
                    data=payload,
                    headers={"User-Agent": "MotoNav-Hanoi-Builder/2.1 (+local-build)"},
                    method="POST",
                )
                with urllib.request.urlopen(req, timeout=timeout_s) as resp:
                    raw = resp.read().decode("utf-8")
                return json.loads(raw)
            except Exception as exc:
                last_err = exc
                print(f"[overpass] {url} attempt {attempt + 1} failed: {exc}", file=sys.stderr)
                time.sleep(2.0 * (attempt + 1))
    raise RuntimeError(f"All Overpass mirrors failed: {last_err}")


def parse_overpass_elements(data: dict) -> tuple[list[dict], list[dict]]:
    nodes: dict[int, tuple[float, float]] = {}
    tagged_nodes: list[dict] = []
    for el in data.get("elements", []):
        if el.get("type") == "node":
            lat, lon = float(el["lat"]), float(el["lon"])
            nodes[int(el["id"])] = (lat, lon)
            if el.get("tags"):
                tagged_nodes.append({"id": int(el["id"]), "lat": lat, "lon": lon, "tags": el["tags"]})
    ways: list[dict] = []
    for el in data.get("elements", []):
        if el.get("type") == "way":
            nids = [int(x) for x in el.get("nodes", [])]
            pts = [nodes[nid] for nid in nids if nid in nodes]
            valid_nids = [nid for nid in nids if nid in nodes]
            if len(pts) >= 2:
                ways.append({"id": int(el["id"]), "nodes": valid_nids, "pts": pts, "tags": el.get("tags", {})})
    return ways, tagged_nodes


def dedup_alerts(alerts: list[dict], radius_m: float = 25.0) -> list[dict]:
    kept: list[dict] = []
    for a in alerts:
        st = int(a["sign_type"])
        lat, lon = float(a["lat"]), float(a["lon"])
        if any(int(k["sign_type"]) == st and haversine_m(lat, lon, float(k["lat"]), float(k["lon"])) <= radius_m for k in kept):
            continue
        kept.append(a)
    return kept


def sync_and_export(
    lanes_path: Path = DEFAULT_LANES_JSON,
    signs_path: Path = DEFAULT_SIGNS_JSON,
    merge_bin: bool = True,
    signs_bin_path: Path = DEFAULT_SIGNS_BIN,
) -> dict:
    lanes_data = json.loads(lanes_path.read_text(encoding="utf-8"))
    signs_data = json.loads(signs_path.read_text(encoding="utf-8"))
    updated_at = datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds")
    lanes_data["updated_at"] = updated_at
    lanes_text = json.dumps(lanes_data, ensure_ascii=False, indent=2)
    lanes_path.write_text(lanes_text, encoding="utf-8")
    MOBILE_DATA_DIR.mkdir(parents=True, exist_ok=True)
    (MOBILE_DATA_DIR / "hanoi_lanes.json").write_text(lanes_text, encoding="utf-8")
    (MOBILE_DATA_DIR / "vn_extra_signs.json").write_text(
        json.dumps(signs_data, ensure_ascii=False, indent=2), encoding="utf-8"
    )
    live_pack = {
        "schema_version": 1,
        "updated_at": updated_at,
        "lanes": lanes_data,
        "signs": signs_data,
    }
    DEFAULT_LIVE_PACK.parent.mkdir(parents=True, exist_ok=True)
    DEFAULT_LIVE_PACK.write_text(json.dumps(live_pack, ensure_ascii=False, indent=2), encoding="utf-8")

    result = {
        "lane_segments": len(lanes_data.get("segments", [])),
        "speed_zones": len(signs_data.get("speed_zones", [])),
        "alerts": len(signs_data.get("alerts", [])),
        "live_pack_bytes": DEFAULT_LIVE_PACK.stat().st_size,
    }
    if merge_bin and signs_bin_path.exists():
        ds_ver = int(datetime.date.today().strftime("%Y%m%d"))
        result["signs_bin"] = merge_extra_into_signs_bin(signs_bin_path, signs_path, signs_bin_path, dedup_m=25.0, dataset_ver=ds_ver)
    return result


def build_from_overpass(merge_bin: bool = True) -> dict:
    # Collect unique core street names for 1 batched Overpass regex
    names_set: set[str] = set()
    for _, _, a_list, b_list in AI_CAMERA_INTERSECTIONS:
        names_set.update(a_list)
        names_set.update(b_list)
    for spec in CORRIDOR_SPECS:
        names_set.update(spec["names"])
    regex_parts = sorted({re.escape(n) for n in names_set}, key=len, reverse=True)
    bbox_s = ",".join(str(x) for x in HANOI_BBOX)

    q_ways = (
        f'[out:json][timeout:90];'
        f'way["highway"]["name"~"({"|".join(regex_parts)})",i]({bbox_s});'
        f'out body;>;out skel qt;'
    )
    print(f"[1/2] Fetching named Hanoi streets from Overpass ({len(regex_parts)} names)...")
    ways, _ = parse_overpass_elements(fetch_overpass(q_ways, timeout_s=90))
    print(f"      Received {len(ways)} OSM ways.")

    q_extras = (
        f'[out:json][timeout:60];('
        f'node["highway"="speed_camera"]({bbox_s});'
        f'node["enforcement"~"traffic_signals|maxspeed"]({bbox_s});'
        f'way["motorcycle:lanes"]({bbox_s});'
        f'way["motorcycle:lanes:forward"]({bbox_s});'
        f'way["motorcycle:lanes:backward"]({bbox_s});'
        f'way["bus:lanes"]({bbox_s});'
        f'way["psv:lanes"]({bbox_s});'
        f');out body;>;out skel qt;'
    )
    print("[2/2] Fetching OSM enforcement nodes & explicit lane-tagged ways...")
    lane_ways, cam_nodes = parse_overpass_elements(fetch_overpass(q_extras, timeout_s=60))
    print(f"      Received {len(cam_nodes)} enforcement nodes, {len(lane_ways)} explicit lane ways.")

    # Index ways by normalized core street name
    by_core: dict[str, list[dict]] = defaultdict(list)
    for w in ways:
        hw = w["tags"].get("highway", "")
        if hw not in _MAIN_HW_OK:
            continue
        core = normalize_street_name(w["tags"].get("name", ""))
        if core:
            by_core[core].append(w)

    # Load existing JSONs and preserve demo + user/mapillary/dashcam entries
    old_lanes = json.loads(DEFAULT_LANES_JSON.read_text(encoding="utf-8")) if DEFAULT_LANES_JSON.exists() else {"segments": []}
    old_signs = json.loads(DEFAULT_SIGNS_JSON.read_text(encoding="utf-8")) if DEFAULT_SIGNS_JSON.exists() else {"speed_zones": [], "alerts": []}

    kept_lane_segs = [s for s in old_lanes.get("segments", []) if s.get("source") in PRESERVED_SOURCES]
    kept_speed_zones = [z for z in old_signs.get("speed_zones", []) if z.get("source") in PRESERVED_SOURCES or z.get("source") not in GENERATED_SOURCES]
    kept_alerts = [a for a in old_signs.get("alerts", []) if a.get("source") in PRESERVED_SOURCES]

    # Resolve AI camera intersections from real OSM crossings
    new_alerts: list[dict] = list(kept_alerts)
    resolved_count = 0
    unresolved: list[str] = []
    for cid, label, a_names, b_names in AI_CAMERA_INTERSECTIONS:
        wa: list[dict] = []
        wb: list[dict] = []
        for nm in a_names:
            wa.extend(by_core.get(nm, []))
        for nm in b_names:
            wb.extend(by_core.get(nm, []))
        pt = resolve_intersection(wa, wb, max_dist_m=35.0)
        if pt is None:
            unresolved.append(label)
            continue
        resolved_count += 1
        new_alerts.append({
            "id": cid,
            "sign_type": SIGN_CAM_RED_LIGHT,
            "value": 0,
            "lat": pt[0],
            "lon": pt[1],
            "heading_deg": 65535,
            "note": f"Camera AI/đèn đỏ {label}",
            "source": "osm_overpass_intersection",
        })

    # Add real OSM speed/red-light enforcement nodes
    osm_cam_count = 0
    for nd in cam_nodes:
        tags = nd["tags"]
        if tags.get("enforcement") == "traffic_signals":
            st = SIGN_CAM_RED_LIGHT
        elif tags.get("highway") == "speed_camera" or tags.get("enforcement") == "maxspeed":
            st = SIGN_CAM_SPEED
        else:
            continue
        val = 0
        m = re.match(r"^(\d+)", str(tags.get("maxspeed", "")))
        if m:
            val = int(m.group(1))
        osm_cam_count += 1
        new_alerts.append({
            "id": f"osm_cam_{nd['id']}",
            "sign_type": st,
            "value": val,
            "lat": round(nd["lat"], 6),
            "lon": round(nd["lon"], 6),
            "heading_deg": 65535,
            "source": "osm_overpass_camera",
        })

    new_alerts = dedup_alerts(new_alerts, radius_m=25.0)

    # Build bidirectional OSM-snapped lane corridors (verified only) + explicit OSM lane tags
    corridor_segs: list[dict] = []
    for spec in CORRIDOR_SPECS:
        if not spec.get("verified"):
            continue
        segs = corridor_ways_to_segments(ways, spec)
        print(f"      Corridor {spec['road']}: {len(segs)} directional segments")
        corridor_segs.extend(segs)

    explicit_osm_segs: list[dict] = []
    for w in lane_ways:
        explicit_osm_segs.extend(extract_osm_lanes_from_way(w["tags"], w["pts"], way_id=w["id"]))
    print(f"      Explicit OSM lane tags: {len(explicit_osm_segs)} segments")

    lanes_out = {
        "schema_version": 1,
        "note": (
            "Lanes ordered LEFT -> RIGHT (median to curb). "
            "Geometry of hanoi_corridor_osm_snapped is snapped to real OpenStreetMap centerlines; "
            "lane restriction rules follow published Hanoi markings and should be verified on-road / via dashcam AI."
        ),
        "segments": kept_lane_segs + corridor_segs + explicit_osm_segs,
    }
    signs_out = {
        "schema_version": 1,
        "note": (
            "Vietnam traffic signs & Hanoi AI cameras. Intersection coordinates are resolved exclusively from "
            "real OpenStreetMap street crossings (source=osm_overpass_intersection). Demo entries preserved."
        ),
        "speed_zones": kept_speed_zones,
        "alerts": new_alerts,
    }

    DEFAULT_LANES_JSON.write_text(json.dumps(lanes_out, ensure_ascii=False, indent=2), encoding="utf-8")
    DEFAULT_SIGNS_JSON.write_text(json.dumps(signs_out, ensure_ascii=False, indent=2), encoding="utf-8")
    sync_stats = sync_and_export(merge_bin=merge_bin)
    return {
        "intersections_resolved": resolved_count,
        "intersections_total": len(AI_CAMERA_INTERSECTIONS),
        "intersections_unresolved": unresolved,
        "osm_cameras": osm_cam_count,
        "corridor_segments": len(corridor_segs),
        "explicit_osm_lane_segments": len(explicit_osm_segs),
        "sync": sync_stats,
    }


def merge_extra_file(extra_path: Path, merge_bin: bool = True) -> dict:
    extra = json.loads(extra_path.read_text(encoding="utf-8"))
    lanes_data = json.loads(DEFAULT_LANES_JSON.read_text(encoding="utf-8"))
    signs_data = json.loads(DEFAULT_SIGNS_JSON.read_text(encoding="utf-8"))

    added_alerts = 0
    cur_alerts = list(signs_data.get("alerts", []))
    for a in extra.get("alerts", []):
        st = int(a["sign_type"])
        lat, lon = float(a["lat"]), float(a["lon"])
        if any(int(k["sign_type"]) == st and haversine_m(lat, lon, float(k["lat"]), float(k["lon"])) <= 25.0 for k in cur_alerts):
            continue
        cur_alerts.append(a)
        added_alerts += 1
    signs_data["alerts"] = cur_alerts

    added_zones = 0
    zone_keys = {
        (round(float(z["start_lat"]), 5), round(float(z["start_lon"]), 5), round(float(z["end_lat"]), 5), round(float(z["end_lon"]), 5), int(z["speed_limit_kmh"]))
        for z in signs_data.get("speed_zones", [])
    }
    for z in extra.get("speed_zones", []):
        k = (round(float(z["start_lat"]), 5), round(float(z["start_lon"]), 5), round(float(z["end_lat"]), 5), round(float(z["end_lon"]), 5), int(z["speed_limit_kmh"]))
        if k not in zone_keys:
            zone_keys.add(k)
            signs_data.setdefault("speed_zones", []).append(z)
            added_zones += 1

    added_segs = 0
    seg_ids = {s.get("id") for s in lanes_data.get("segments", [])}
    for seg in extra.get("segments", []):
        if seg.get("id") in seg_ids:
            continue
        lanes_data.setdefault("segments", []).append(seg)
        seg_ids.add(seg.get("id"))
        added_segs += 1

    DEFAULT_LANES_JSON.write_text(json.dumps(lanes_data, ensure_ascii=False, indent=2), encoding="utf-8")
    DEFAULT_SIGNS_JSON.write_text(json.dumps(signs_data, ensure_ascii=False, indent=2), encoding="utf-8")
    stats = sync_and_export(merge_bin=merge_bin)
    return {"added_alerts": added_alerts, "added_zones": added_zones, "added_segments": added_segs, "sync": stats}


def get_lan_ip() -> str:
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            s.connect(("8.8.8.8", 80))
            return s.getsockname()[0]
    except OSError:
        return "127.0.0.1"


def serve_data_dir(port: int) -> None:
    if not DEFAULT_LIVE_PACK.exists():
        sync_and_export(merge_bin=False)
    ip = get_lan_ip()
    handler = functools.partial(http.server.SimpleHTTPRequestHandler, directory=str(DATA_DIR))
    httpd = http.server.ThreadingHTTPServer(("0.0.0.0", port), handler)
    print(f"Serving {DATA_DIR}")
    print(f"iPhone URL: http://{ip}:{port}/hanoi_live_pack.json")
    print("Press Ctrl+C to stop.")
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        print("\nStopped.")
    finally:
        httpd.server_close()


def self_test() -> None:
    # 1. Core name normalization prevents Láng matching Láng Hạ
    assert normalize_street_name("Đường Láng") == "láng"
    assert normalize_street_name("Đường Láng Hạ") == "láng hạ"
    assert normalize_street_name("Phố Huế") == "huế"

    # 2. Intersection resolution via shared node (dual carriageway centroid)
    wa = [{"nodes": [1, 2, 3], "pts": [(21.0200, 105.8200), (21.0210, 105.8200), (21.0220, 105.8200)], "tags": {"name": "A"}}]
    wb = [{"nodes": [10, 2, 11], "pts": [(21.0210, 105.8190), (21.0210, 105.8200), (21.0210, 105.8210)], "tags": {"name": "B"}}]
    pt = resolve_intersection(wa, wb)
    assert pt == (21.021, 105.82), f"Unexpected intersection: {pt}"
    assert resolve_intersection(wa, [{"nodes": [99, 98], "pts": [(21.0500, 105.8500), (21.0510, 105.8500)], "tags": {}}]) is None

    # 3. Dual carriageway oneway=yes emits fwd only; two-way emits fwd & bwd
    spec = {
        "id_prefix": "t",
        "road": "Test Road",
        "names": ["phạm văn đồng"],
        "bbox": (21.04, 105.77, 21.08, 105.79),
        "allowed_headings": [(0, 45), (180, 45)],
        "has_divider": True,
        "radius_m": 30,
        "warn_ahead_m": 100,
        "lanes": [{"dirs": ["straight"], "moto": True}],
    }
    w_one = [{"tags": {"highway": "primary", "name": "Đường Phạm Văn Đồng", "oneway": "yes"},
              "pts": [(21.0500, 105.7820), (21.0520, 105.7820)]}]
    w_two = [{"tags": {"highway": "primary", "name": "Đường Phạm Văn Đồng", "oneway": "no"},
              "pts": [(21.0500, 105.7820), (21.0520, 105.7820)]}]
    segs_one = corridor_ways_to_segments(w_one, spec)
    segs_two = corridor_ways_to_segments(w_two, spec)
    assert len(segs_one) == 1 and abs(segs_one[0]["heading_deg"] - 0) <= 5
    assert len(segs_two) == 2 and {s["heading_deg"] for s in segs_two} == {0, 180}

    # 4. Alert deduplication
    ded = dedup_alerts([
        {"sign_type": 1, "lat": 21.0285, "lon": 105.8542},
        {"sign_type": 1, "lat": 21.02855, "lon": 105.85425},  # ~8m away -> drop
        {"sign_type": 2, "lat": 21.02855, "lon": 105.85425},  # different type -> keep
    ], radius_m=25.0)
    assert len(ded) == 2
    print("enrich_hanoi_data self-test: ALL PASSED")


def main() -> None:
    parser = argparse.ArgumentParser(description="MotoNav Hanoi OSM enrichment builder & LAN sync server")
    parser.add_argument("--build", action="store_true", help="Fetch real Hanoi OSM geometry via Overpass and rebuild data files")
    parser.add_argument("--sync-only", action="store_true", help="Re-sync data/*.json to mobile_app + live pack + hanoi_signs.bin")
    parser.add_argument("--merge-extra", default="", help="Merge external Mapillary/dashcam JSON into Hanoi data and re-sync")
    parser.add_argument("--serve", action="store_true", help="Serve moto_nav/data/ over LAN HTTP for iPhone Wi-Fi update")
    parser.add_argument("--port", type=int, default=8090, help="HTTP port for --serve (default 8090)")
    parser.add_argument("--no-merge-bin", action="store_true", help="Skip merging alerts into hanoi_signs.bin")
    parser.add_argument("--self-test", action="store_true", help="Run offline unit checks")
    args = parser.parse_args()

    if args.self_test:
        self_test()
        return
    if args.serve:
        serve_data_dir(args.port)
        return
    if args.merge_extra:
        res = merge_extra_file(Path(args.merge_extra), merge_bin=not args.no_merge_bin)
        print(json.dumps(res, ensure_ascii=False, indent=2))
        return
    if args.sync_only:
        res = sync_and_export(merge_bin=not args.no_merge_bin)
        print(json.dumps(res, ensure_ascii=False, indent=2))
        return
    res = build_from_overpass(merge_bin=not args.no_merge_bin)
    print(json.dumps(res, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
