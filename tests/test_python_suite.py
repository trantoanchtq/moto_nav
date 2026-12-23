#!/usr/bin/env python3
"""
Python verification suite for MotoNav v2.1:
1. Golden packet parity (encode/decode/fragmentation/CRC16)
2. Offline .osm.pbf binary parser + exact 0..512 clip + .mnav mmap roundtrip
3. Section 4.3 Heading/Snap/Off-route state machine across all hard Vietnam scenarios
4. Routing benchmark HTML generator (--sample)
"""

import json
import struct
import sys
import tempfile
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import bench_routing
import build_tiles
import enrich_hanoi_data
import import_mapillary_signs
import phone_sim
import protocol_v2
import scan_dashcam_ai


def _pb_varint(v: int) -> bytes:
    out = bytearray()
    while True:
        b = v & 0x7F
        v >>= 7
        if v:
            out.append(b | 0x80)
        else:
            out.append(b)
            break
    return bytes(out)


def _pb_svarint(v: int) -> bytes:
    return _pb_varint((v << 1) ^ (v >> 63))


def _pb_bytes(fn: int, data: bytes) -> bytes:
    return _pb_varint((fn << 3) | 2) + _pb_varint(len(data)) + data


def _pb_packed_svarint(fn: int, vals: list[int]) -> bytes:
    body = b"".join(_pb_svarint(v) for v in vals)
    return _pb_bytes(fn, body)


def _pb_packed_uvarint(fn: int, vals: list[int]) -> bytes:
    body = b"".join(_pb_varint(v) for v in vals)
    return _pb_bytes(fn, body)


def build_tiny_osm_pbf(path: Path) -> None:
    # StringTable:
    # [0]="", [1]="highway", [2]="residential", [3]="name", [4]="Hẻm 285/12",
    # [5]="maxspeed", [6]="50", [7]="speed_camera", [8]="railway", [9]="level_crossing"
    strs = [b"", b"highway", b"residential", b"name", "Hẻm 285/12".encode("utf-8"),
            b"maxspeed", b"50", b"speed_camera", b"railway", b"level_crossing"]
    st_pb = b"".join(_pb_bytes(1, s) for s in strs)

    # DenseNodes (3 nodes; node 1 has highway=speed_camera, node 2 has railway=level_crossing)
    pts = [(10.7840, 106.7040), (10.7850, 106.7050), (10.7865, 106.7068)]
    ids = [100, 1, 1]
    lats = []
    lons = []
    prev_la, prev_lo = 0, 0
    for la, lo in pts:
        qla = int(round(la * 1e7))
        qlo = int(round(lo * 1e7))
        lats.append(qla - prev_la)
        lons.append(qlo - prev_lo)
        prev_la, prev_lo = qla, qlo
    keys_vals = [0, 1, 7, 0, 8, 9, 0]
    dn_pb = _pb_packed_svarint(1, ids) + _pb_packed_svarint(8, lats) + _pb_packed_svarint(9, lons) + _pb_packed_uvarint(10, keys_vals)

    # Way id=500, keys=[1,3,5], vals=[2,4,6], refs=[100, +1, +1]
    way_pb = (
        _pb_varint((1 << 3) | 0) + _pb_varint(500)
        + _pb_packed_uvarint(2, [1, 3, 5])
        + _pb_packed_uvarint(3, [2, 4, 6])
        + _pb_packed_svarint(8, [100, 1, 1])
    )
    pg_nodes = _pb_bytes(2, dn_pb)
    pg_ways = _pb_bytes(3, way_pb)
    pblk = _pb_bytes(1, st_pb) + _pb_bytes(2, pg_nodes) + _pb_bytes(2, pg_ways)

    zblk = zlib.compress(pblk)
    blob = _pb_varint((2 << 3) | 0) + _pb_varint(len(pblk)) + _pb_bytes(3, zblk)
    hdr = _pb_bytes(1, b"OSMData") + _pb_varint((3 << 3) | 0) + _pb_varint(len(blob))
    path.write_bytes(struct.pack(">I", len(hdr)) + hdr + blob)


def test_golden_packets():
    assert protocol_v2.crc16_ccitt(b"123456789") == 0x29B1
    golden_path = ROOT / "tests" / "golden_packets.json"
    data = json.loads(golden_path.read_text(encoding="utf-8"))
    dec = protocol_v2.FrameStreamDecoder()
    for name, item in data.items():
        if name == "vn_sample":
            continue
        frames = bytes.fromhex(item["frames_hex"])
        body_exp = bytes.fromhex(item["body_hex"])
        out = dec.feed(frames)
        assert len(out) == 1, f"{name} produced {len(out)} msgs"
        mtype, seq, body, status = out[0]
        assert status == protocol_v2.ACK_OK
        assert mtype == item["type"]
        assert seq == item["seq"]
        assert body == body_exp


def test_pbf_and_mnav_roundtrip():
    with tempfile.TemporaryDirectory() as td:
        tdp = Path(td)
        pbf = tdp / "test.osm.pbf"
        mnav = tdp / "test.mnav"
        build_tiny_osm_pbf(pbf)
        ways = build_tiles.build_from_pbf(pbf)
        assert len(ways) == 1 and ways[0]["name"] == "Hẻm 285/12"
        tiles = build_tiles.clip_and_encode_tiles(ways)
        assert len(tiles) >= 2  # crossed tile boundary cleanly
        for (tx, ty), body in tiles.items():
            dtx, dty, polys, _ = protocol_v2.decode_tile_body(body)
            assert (dtx, dty) == (tx, ty)
            for pl in polys:
                for x, y in pl.pts:
                    assert 0 <= x <= 512 and 0 <= y <= 512
        build_tiles.write_mnav(mnav, tiles)
        reader = build_tiles.MnavReader(mnav)
        for k, raw in tiles.items():
            assert reader.get_tile(*k) == raw
        assert reader.get_tile(-99999, -99999) is None
        reader.close()

        # Verify OSM sign extraction + --extra-signs CSV/JSON merge + signs_city.bin roundtrip
        zones, alerts = build_tiles.build_signs_from_pbf(pbf)
        assert len(zones) == 2 and zones[0]["limit"] == 50
        assert len(alerts) == 2
        assert {a["sign_type"] for a in alerts} == {protocol_v2.SIGN_CAM_SPEED, protocol_v2.SIGN_RAILWAY}
        csv_p = tdp / "extra.csv"
        csv_p.write_text("sign_type,lat,lon,heading_deg,value,name\n1,10.7852,106.7052,0,0,Cam den do\n", encoding="utf-8")
        ez, ea = build_tiles.load_extra_signs(csv_p)
        zones.extend(ez)
        alerts.extend(ea)
        signs_bin = tdp / "signs_city.bin"
        build_tiles.write_signs_bin(signs_bin, zones, alerts)
        sr = build_tiles.SignsReader(signs_bin)
        assert len(sr.speed_zones) == 2 and len(sr.alerts) == 3


def test_phone_sim_scenarios():
    # 1. Red light: enters STOPPED & ignores noisy GPS jitter
    r1, _, f1 = phone_sim.build_scenario_fixes("red_light")
    sm1 = phone_sim.HeadingSnapStateMachine(r1)
    ests1 = [sm1.step(fx) for fx, _ in f1]
    assert any(e.stopped for e in ests1)
    assert all(not e.off_route for e in ests1)

    # 2. Narrow alley 8 km/h corner
    r2, _, f2 = phone_sim.build_scenario_fixes("narrow_alley")
    sm2 = phone_sim.HeadingSnapStateMachine(r2)
    ests2 = [sm2.step(fx) for fx, _ in f2]
    assert any(e.state == "SLOW" and e.snapped for e in ests2)
    assert all(not e.off_route for e in ests2)

    # 3. Roundabout
    r3, _, f3 = phone_sim.build_scenario_fixes("roundabout")
    sm3 = phone_sim.HeadingSnapStateMachine(r3)
    ests3 = [sm3.step(fx) for fx, _ in f3]
    assert all(e.snapped and not e.off_route for e in ests3)

    # 4. Wrong parallel alley 10m apart -> MUST trigger off_route + reroute within ~2 fixes
    r4, _, f4 = phone_sim.build_scenario_fixes("wrong_parallel_alley")
    sm4 = phone_sim.HeadingSnapStateMachine(r4)
    ests4 = [sm4.step(fx) for fx, _ in f4]
    assert any(e.off_route and e.reroute_triggered for e in ests4)

    # 5. GPS loss 5.5s -> gps_ok=False cleanly, no bogus reroute
    r5, _, f5 = phone_sim.build_scenario_fixes("gps_loss_5s")
    sm5 = phone_sim.HeadingSnapStateMachine(r5)
    ests5 = [sm5.step(fx) for fx, _ in f5]
    assert any(not e.gps_ok for e in ests5)
    assert any(e.gps_ok for e in ests5[-3:])


def test_bench_routing_sample():
    out_html = ROOT / "tests" / "out" / "bench_report.html"
    results = []
    for item in bench_routing.VIETNAM_BENCH_ROUTES:
        g, m = bench_routing.synthesize_sample_pair(item)
        results.append({"id": item["id"], "city": item["city"], "name": item["name"], "goong": g.__dict__, "google": m.__dict__})
    bench_routing.render_html_report(results, out_html, True)
    txt = out_html.read_text(encoding="utf-8")
    assert "Hẻm 285 CMT8" in txt and "Ngõ 210 Hoàng Quốc Việt" in txt


def test_hanoi_lanes_matcher():
    lanes_path = ROOT / "data" / "hanoi_lanes.json"
    db = phone_sim.LaneDatabase(lanes_path)
    assert len(db.segments) >= 6
    # On Pham Van Dong northbound (4 lanes, 2 inner forbidden)
    px, py = protocol_v2.latlon_to_units(21.0550, 105.7823)
    m = db.match(px, py, 8.0)
    assert m is not None
    lanes, flags, dist_m = m
    assert len(lanes) == 4 and dist_m == 0
    assert (lanes[0] & protocol_v2.LANE_FORBID_MOTO) != 0
    assert (lanes[1] & protocol_v2.LANE_FORBID_MOTO) != 0
    assert (lanes[2] & protocol_v2.LANE_FORBID_MOTO) == 0
    assert (flags & protocol_v2.LANE_FLAG_DIVIDER) != 0
    # Opposite direction now matches real OSM southbound Phạm Văn Đồng carriageway
    m_sb = db.match(px, py, 188.0)
    assert m_sb is not None and len(m_sb[0]) == 4
    assert (m_sb[0][0] & protocol_v2.LANE_FORBID_MOTO) != 0
    assert (m_sb[0][2] & protocol_v2.LANE_MOTO_ONLY) != 0
    # Perpendicular heading must NOT match
    assert db.match(px, py, 98.0) is None
    assert len(db.segments) >= 400


def test_speed_camera_tracker():
    zones, alerts = build_tiles.generate_demo_signs()
    with tempfile.TemporaryDirectory() as td:
        sb = Path(td) / "signs_city.bin"
        build_tiles.write_signs_bin(sb, zones, alerts)
        tracker = phone_sim.TrafficSignTracker(sb, None)
        route, _, fixes = phone_sim.build_scenario_fixes("speed_camera")
        sm = phone_sim.HeadingSnapStateMachine(route)
        seen_overspeed = False
        seen_cam = False
        seen_hidden_after_pass = False
        seen_limit_zero = False
        for fx, _ in fixes:
            est = sm.step(fx)
            lim, fl, al = tracker.evaluate(est.x_u, est.y_u, est.heading_deg, est.speed_mps, route, est.s_m, est.snapped)
            if lim == 50 and (fl & protocol_v2.SIGN_LIMIT_OVERSPEED):
                seen_overspeed = True
            if any(a[0] == protocol_v2.SIGN_CAM_RED_LIGHT for a in al):
                seen_cam = True
            elif seen_cam and est.s_m is not None and est.s_m > 225.0:
                seen_hidden_after_pass = True
            if lim == 0 and est.s_m is not None and est.s_m > 290.0:
                seen_limit_zero = True
        assert seen_overspeed and seen_cam and seen_hidden_after_pass and seen_limit_zero


def test_audit_regressions():
    # 1. Non-dense PBF ZigZag Node ID helper check
    for v, exp in [(0, 0), (1, -1), (2, 1), (3, -2), (1000, 500)]:
        assert ((v >> 1) ^ -(v & 1)) == exp

    # 2. extract_from_parsed must split way chains across missing nodes instead of bridging
    nodes = {
        1: (21.0280, 105.8540),
        2: (21.0285, 105.8540),
        3: (21.0380, 105.8540),
        4: (21.0385, 105.8540),
    }
    raw_ways = [([1, 2, 999, 3, 4], {"highway": "primary", "name": "Test Split"})]
    ways_xy, _, _ = build_tiles.extract_from_parsed(nodes, raw_ways, [])
    assert len(ways_xy) == 2

    # 3. clip_and_encode_tiles must cap <= 255 polylines per tile without struct.error
    cx, cy = protocol_v2.latlon_to_units(21.03, 105.85)
    bx0, by0 = (cx >> 9) * 512, (cy >> 9) * 512
    dense_ways = [
        {"pts": [(bx0 + 10, by0 + 10 + i), (bx0 + 30, by0 + 10 + i)], "class": 0, "oneway": False, "bridge": False, "tunnel": False, "no_moto": False, "name": ""}
        for i in range(270)
    ]
    tiles = build_tiles.clip_and_encode_tiles(dense_ways)
    assert len(tiles) == 1
    dec = protocol_v2.decode_tile_body(next(iter(tiles.values())))
    assert len(dec[2]) <= 255

    # 4. LaneDatabase.match extended-line upcoming warning at 60m ahead (warn_ahead_m=100m > radius_m=25m)
    lanes_path = ROOT / "data" / "hanoi_lanes.json"
    db = phone_sim.LaneDatabase(lanes_path)
    s0 = db.segments[0]
    vx, vy = s0["bx"] - s0["ax"], s0["by"] - s0["ay"]
    seg_len = max(1e-6, (vx * vx + vy * vy) ** 0.5)
    # Step 60m behind segment start along -v
    back_u = 60.0 / s0["m_per_unit"]
    qx = int(round(s0["ax"] - back_u * (vx / seg_len)))
    qy = int(round(s0["ay"] - back_u * (vy / seg_len)))
    up = db.match(qx, qy, s0["heading_deg"])
    assert up is not None and (up[1] & protocol_v2.LANE_FLAG_UPCOMING) != 0 and 50 <= up[2] <= 70


def test_enrichment_suite():
    # 1. LANE_MOTO_ONLY parity across Python protocol_v2 & phone_sim.LaneDatabase
    assert protocol_v2.LANE_MOTO_ONLY == 0x80
    with tempfile.TemporaryDirectory() as td:
        lp = Path(td) / "lanes.json"
        lp.write_text(json.dumps({
            "segments": [{
                "id": "moto_only_test",
                "start_lat": 21.0500, "start_lon": 105.7820,
                "end_lat": 21.0520, "end_lon": 105.7820,
                "heading_deg": 0, "heading_tol_deg": 40,
                "radius_m": 25, "warn_ahead_m": 100,
                "has_divider": True,
                "lanes": [
                    {"dirs": ["straight"], "moto": False},
                    {"dirs": ["straight"], "moto": True, "moto_only": True, "recommended": True},
                ],
            }]
        }), encoding="utf-8")
        ldb = phone_sim.LaneDatabase(lp)
        qx, qy = protocol_v2.latlon_to_units(21.0510, 105.7820)
        matched = ldb.match(qx, qy, 0.0)
        assert matched is not None
        assert (matched[0][0] & protocol_v2.LANE_FORBID_MOTO) != 0
        assert (matched[0][1] & protocol_v2.LANE_MOTO_ONLY) != 0

    # 2. build_tiles explicit OSM lane extraction (never guesses from plain lanes=4)
    pts_ll = [(21.0500, 105.7820), (21.0510, 105.7820)]
    assert build_tiles.extract_osm_lanes_from_way({"highway": "primary", "lanes": "4"}, pts_ll, 1) == []
    segs = build_tiles.extract_osm_lanes_from_way({
        "highway": "primary", "oneway": "yes", "name": "Test Blvd",
        "motorcycle:lanes": "no|designated|yes",
        "turn:lanes": "through|through|through;right",
    }, pts_ll, 2)
    assert len(segs) == 1 and len(segs[0]["lanes"]) == 3
    assert segs[0]["lanes"][0]["moto"] is False
    assert segs[0]["lanes"][1]["moto_only"] is True
    assert segs[0]["lanes"][2]["dirs"] == ["straight", "right"]

    # 3. merge_extra_into_signs_bin preserves existing zones & deduplicates nearby alerts + u16 overflow guard
    with tempfile.TemporaryDirectory() as td:
        tdp = Path(td)
        base_bin = tdp / "base.bin"
        extra_json = tdp / "extra.json"
        zones, alerts = build_tiles.generate_demo_signs()
        build_tiles.write_signs_bin(base_bin, zones, alerts, dataset_ver=20261217)
        extra_json.write_text(json.dumps({
            "speed_zones": [],
            "alerts": [
                {"sign_type": 1, "value": 0, "lat": 21.0285, "lon": 105.8542, "heading_deg": 65535},
                {"sign_type": 1, "value": 0, "lat": 21.02855, "lon": 105.85422, "heading_deg": 65535},
            ],
        }), encoding="utf-8")
        st = build_tiles.merge_extra_into_signs_bin(base_bin, extra_json, base_bin, dedup_m=25.0, dataset_ver=20261223)
        assert st["base_zones"] == len(zones) and st["total_zones"] == len(zones)
        assert st["added_alerts"] == 1 and st["total_alerts"] == len(alerts) + 1
        try:
            build_tiles.write_signs_bin(tdp / "overflow.bin", [{"ax": 0, "ay": 0, "bx": 1, "by": 1, "limit": 50, "flags": 0}] * 65536, [])
            raise AssertionError("Expected u16 overflow ValueError")
        except ValueError:
            pass

    # 4. Run pure stdlib self-tests of the three new tools
    enrich_hanoi_data.self_test()
    import_mapillary_signs.self_test()
    scan_dashcam_ai.self_test()


if __name__ == "__main__":
    test_golden_packets()
    test_pbf_and_mnav_roundtrip()
    test_phone_sim_scenarios()
    test_bench_routing_sample()
    test_hanoi_lanes_matcher()
    test_speed_camera_tracker()
    test_audit_regressions()
    test_enrichment_suite()
    print("MotoNav Python Test Suite: ALL PASSED")
