#!/usr/bin/env python3
"""
MotoNav Protocol v2.1 wire encoder/decoder & EPSG:3857 0.5m projection helpers.
Wire-identical to moto_nav/protocol/protocol_v2.{hpp,cpp}.
"""

from __future__ import annotations

import json
import math
import struct
import unicodedata
from dataclasses import dataclass
from pathlib import Path

PROTO_VERSION = 2
FRAME_HDR_SIZE = 4
MAX_FRAG_PAYLOAD = 240
MAX_FRAGS = 16
MAX_MSG_BYTES = MAX_FRAG_PAYLOAD * MAX_FRAGS  # 3840
MAX_TILE_BODY_BYTES = 3838

MSG_HELLO = 0x00
MSG_MANEUVER = 0x01
MSG_POSE = 0x02
MSG_ROUTE_CHUNK = 0x03
MSG_TILE = 0x04
MSG_TRIP_CLOCK = 0x05
MSG_VIEW_CFG = 0x06
MSG_TRAFFIC_SIGN = 0x07
MSG_LANE_INFO = 0x08

MSG_STATUS = 0x81
MSG_ACK = 0x82
MSG_TELEMETRY = 0x83

FLAG_GPS_OK = 0x01
FLAG_SNAPPED = 0x02
FLAG_OFF_ROUTE = 0x04
FLAG_TUNNEL = 0x08
FLAG_HAS_ROUTE = 0x10
FLAG_STOPPED = 0x20

LANE_DIR_STRAIGHT = 0x01
LANE_DIR_LEFT = 0x02
LANE_DIR_RIGHT = 0x04
LANE_DIR_UTURN = 0x08
LANE_FORBID_MOTO = 0x10
LANE_RECOMMENDED = 0x20
LANE_BUS_BRT = 0x40
LANE_MOTO_ONLY = 0x80

LANE_FLAG_DIVIDER = 0x01
LANE_FLAG_TIME_COND = 0x02
LANE_FLAG_UPCOMING = 0x04

SIGN_LIMIT_RESIDENTIAL = 0x01
SIGN_LIMIT_VERIFIED = 0x02
SIGN_LIMIT_OVERSPEED = 0x04

SIGN_CAM_RED_LIGHT = 1
SIGN_CAM_SPEED = 2
SIGN_ENTER_KDC = 3
SIGN_EXIT_KDC = 4
SIGN_RAILWAY = 5
SIGN_NO_MOTO_AHEAD = 6
SIGN_HAZARD_BUMP = 7

ACK_OK = 0
ACK_CRC_ERR = 1
ACK_NO_MEM = 2
ACK_BAD = 3

EARTH_RADIUS_M = 6378137.0
MAX_MERCATOR_LAT = 85.05112878


def crc16_ccitt(data: bytes) -> int:
    crc = 0xFFFF
    for b in data:
        crc ^= (b << 8)
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


def requires_crc16(msg_type: int, frag_total: int) -> bool:
    return msg_type in (MSG_ROUTE_CHUNK, MSG_TILE) or frag_total > 1


def latlon_to_mercator_m(lat: float, lon: float) -> tuple[float, float]:
    clamped_lat = max(-MAX_MERCATOR_LAT, min(MAX_MERCATOR_LAT, lat))
    x = EARTH_RADIUS_M * math.radians(lon)
    y = EARTH_RADIUS_M * math.log(math.tan(math.pi / 4.0 + math.radians(clamped_lat) / 2.0))
    return x, y


def mercator_m_to_latlon(xm: float, ym: float) -> tuple[float, float]:
    lon = math.degrees(xm / EARTH_RADIUS_M)
    lat = math.degrees(2.0 * math.atan(math.exp(ym / EARTH_RADIUS_M)) - math.pi / 2.0)
    return lat, lon


def latlon_to_units(lat: float, lon: float) -> tuple[int, int]:
    xm, ym = latlon_to_mercator_m(lat, lon)
    return int(round(xm * 2.0)), int(round(ym * 2.0))


def units_to_latlon(x_u: int, y_u: int) -> tuple[float, float]:
    return mercator_m_to_latlon(x_u * 0.5, y_u * 0.5)


def cos_lat0_q15(lat_deg: float) -> int:
    return max(1, min(32768, int(round(math.cos(math.radians(lat_deg)) * 32768.0))))


def tile_index_of(coord_u: int) -> int:
    return coord_u >> 9


def tile_local_coord(coord_u: int, tile_idx: int) -> int:
    return coord_u - (tile_idx << 9)


def encode_hello(proto_ver: int, flags: int, cos_q15: int, phone_ms: int, dataset_ver: int) -> bytes:
    return struct.pack("<BBHII", proto_ver & 0xFF, flags & 0xFF, cos_q15 & 0xFFFF, phone_ms & 0xFFFFFFFF, dataset_ver & 0xFFFFFFFF)


def decode_hello(body: bytes) -> dict:
    pv, fl, cq, ms, dv = struct.unpack("<BBHII", body)
    return {"proto_ver": pv, "flags": fl, "cos_lat0_q15": cq, "phone_monotonic_ms": ms, "dataset_ver": dv}


def encode_maneuver(route_id: int, s_turn_dm: int, man_type: int, exit_or_mod: int,
                    s_next_dm: int, next_type: int, street: str) -> bytes:
    nfc = unicodedata.normalize("NFC", street)
    raw = nfc.encode("utf-8")
    # Trim on UTF-8 character boundaries <= 64 bytes
    while len(raw) > 64:
        nfc = nfc[:-1]
        raw = nfc.encode("utf-8")
    return struct.pack("<HIBBIB", route_id & 0xFFFF, s_turn_dm & 0xFFFFFFFF, man_type & 0xFF,
                       exit_or_mod & 0xFF, s_next_dm & 0xFFFFFFFF, next_type & 0xFF) + bytes([len(raw)]) + raw


def decode_maneuver(body: bytes) -> dict:
    rid, sturn, mtype, ex, snext, ntype, nlen = struct.unpack("<HIBBIBB", body[:14])
    street = body[14:14 + nlen].decode("utf-8")
    return {
        "route_id": rid, "s_turn_dm": sturn, "type": mtype, "exit_or_mod": ex,
        "s_next_dm": snext, "next_type": ntype, "street": street
    }


def encode_pose(t_ms: int, x: int, y: int, s_dm: int, heading_cdeg: int,
                speed_cmps: int, yaw_ddps: int, h_acc_m: int, flags: int) -> bytes:
    return struct.pack("<HiiIHHhBB",
                       t_ms & 0xFFFF, int(x), int(y), s_dm & 0xFFFFFFFF,
                       heading_cdeg & 0xFFFF, speed_cmps & 0xFFFF, int(yaw_ddps),
                       h_acc_m & 0xFF, flags & 0xFF)


def decode_pose(body: bytes) -> dict:
    t_ms, x, y, s_dm, hdg, spd, yaw, hacc, flags = struct.unpack("<HiiIHHhBB", body)
    return {
        "t_ms": t_ms, "x": x, "y": y, "s_dm": s_dm, "heading_cdeg": hdg,
        "speed_cmps": spd, "yaw_ddps": yaw, "h_acc_m": hacc, "flags": flags
    }


def encode_route_chunk(route_id: int, s0_dm: int, pts: list[tuple[int, int]]) -> bytes:
    if not pts:
        raise ValueError("Route chunk requires >= 1 point")
    x0, y0 = int(pts[0][0]), int(pts[0][1])
    out = bytearray(struct.pack("<HIiiH", route_id & 0xFFFF, s0_dm & 0xFFFFFFFF, x0, y0, len(pts)))
    px, py = x0, y0
    for x, y in pts[1:]:
        ix, iy = int(x), int(y)
        dx, dy = ix - px, iy - py
        if -127 <= dx <= 127 and -127 <= dy <= 127:
            out.extend(struct.pack("<bb", dx, dy))
        else:
            rx, ry = ix - x0, iy - y0
            if not (-32768 <= rx <= 32767 and -32768 <= ry <= 32767):
                raise ValueError(f"Route escape out of i16 relative bounds: ({rx}, {ry})")
            out.append(0x80)
            out.extend(struct.pack("<hh", rx, ry))
        px, py = ix, iy
    return bytes(out)


def decode_route_chunk(body: bytes) -> tuple[int, int, list[tuple[int, int]]]:
    rid, s0_dm, x0, y0, count = struct.unpack("<HIiiH", body[:16])
    pos = 16
    pts = [(x0, y0)]
    cx, cy = x0, y0
    for _ in range(count - 1):
        b = body[pos]
        if b == 0x80:
            rx, ry = struct.unpack("<hh", body[pos + 1:pos + 5])
            cx, cy = x0 + rx, y0 + ry
            pos += 5
        else:
            dx, dy = struct.unpack("<bb", body[pos:pos + 2])
            cx += dx
            cy += dy
            pos += 2
        pts.append((cx, cy))
    if pos != len(body):
        raise ValueError("Trailing bytes in route chunk")
    return rid, s0_dm, pts


@dataclass
class TilePolyline:
    road_class: int  # 0..3
    oneway: bool
    bridge: bool
    tunnel: bool
    no_moto: bool
    pts: list[tuple[int, int]]  # local 0..512 inclusive


@dataclass
class TileLabel:
    x: int  # 0..512
    y: int  # 0..512
    text: str


def encode_tile_body(tx: int, ty: int, polylines: list[TilePolyline], labels: list[TileLabel]) -> bytes:
    out = bytearray(struct.pack("<iiBB", int(tx), int(ty), len(polylines), len(labels)))
    for pl in polylines:
        if not (2 <= len(pl.pts) <= 255):
            raise ValueError(f"Tile polyline vertex count out of range: {len(pl.pts)}")
        hdr = (
            (pl.road_class & 0x03)
            | (0x04 if pl.oneway else 0)
            | (0x08 if pl.bridge else 0)
            | (0x10 if pl.tunnel else 0)
            | (0x20 if pl.no_moto else 0)
        )
        x0, y0 = int(pl.pts[0][0]), int(pl.pts[0][1])
        if not (0 <= x0 <= 512 and 0 <= y0 <= 512):
            raise ValueError(f"Tile start vertex out of 0..512: ({x0}, {y0})")
        out.extend(struct.pack("<BBHH", hdr, len(pl.pts), x0, y0))
        px, py = x0, y0
        for x, y in pl.pts[1:]:
            ix, iy = int(x), int(y)
            if not (0 <= ix <= 512 and 0 <= iy <= 512):
                raise ValueError(f"Tile vertex out of 0..512: ({ix}, {iy})")
            dx, dy = ix - px, iy - py
            if -127 <= dx <= 127 and -127 <= dy <= 127:
                out.extend(struct.pack("<bb", dx, dy))
            else:
                out.append(0x80)
                out.extend(struct.pack("<hh", ix, iy))
            px, py = ix, iy

    for lb in labels:
        nfc = unicodedata.normalize("NFC", lb.text)
        raw = nfc.encode("utf-8")
        while len(raw) > 48:
            nfc = nfc[:-1]
            raw = nfc.encode("utf-8")
        out.extend(struct.pack("<HHB", int(lb.x), int(lb.y), len(raw)))
        out.extend(raw)
    return bytes(out)


def decode_tile_body(body: bytes) -> tuple[int, int, list[TilePolyline], list[TileLabel]]:
    tx, ty, n_poly, n_label = struct.unpack("<iiBB", body[:10])
    pos = 10
    polylines: list[TilePolyline] = []
    for _ in range(n_poly):
        hdr, n_vtx, x0, y0 = struct.unpack("<BBHH", body[pos:pos + 6])
        pos += 6
        pts = [(x0, y0)]
        cx, cy = x0, y0
        for _ in range(n_vtx - 1):
            b = body[pos]
            if b == 0x80:
                ax, ay = struct.unpack("<hh", body[pos + 1:pos + 5])
                cx, cy = ax, ay
                pos += 5
            else:
                dx, dy = struct.unpack("<bb", body[pos:pos + 2])
                cx += dx
                cy += dy
                pos += 2
            pts.append((cx, cy))
        polylines.append(TilePolyline(
            road_class=hdr & 0x03,
            oneway=bool(hdr & 0x04),
            bridge=bool(hdr & 0x08),
            tunnel=bool(hdr & 0x10),
            no_moto=bool(hdr & 0x20),
            pts=pts,
        ))

    labels: list[TileLabel] = []
    for _ in range(n_label):
        lx, ly, llen = struct.unpack("<HHB", body[pos:pos + 5])
        pos += 5
        text = body[pos:pos + llen].decode("utf-8")
        pos += llen
        labels.append(TileLabel(lx, ly, text))

    if pos != len(body):
        raise ValueError("Trailing bytes in tile body")
    return tx, ty, polylines, labels


def encode_trip_clock(rem_dist_m: int, eta_min: int, now_min: int, phone_bat: int, screen_mode: int) -> bytes:
    return struct.pack("<IHHBB", rem_dist_m & 0xFFFFFFFF, eta_min & 0xFFFF, now_min & 0xFFFF,
                       phone_bat & 0xFF, screen_mode & 0xFF)


def decode_trip_clock(body: bytes) -> dict:
    rem, eta, now, bat, mode = struct.unpack("<IHHBB", body)
    return {"rem_dist_m": rem, "eta_min": eta, "now_min": now, "phone_bat": bat, "screen_mode": mode}


def encode_view_cfg(zoom_mode: int, theme: int, brightness: int, rotation: int) -> bytes:
    return struct.pack("<BBBB", zoom_mode & 0xFF, theme & 0xFF, brightness & 0xFF, rotation & 0xFF)


def decode_view_cfg(body: bytes) -> dict:
    zm, th, br, rot = struct.unpack("<BBBB", body)
    return {"zoom_mode": zm, "theme": th, "brightness": br, "rotation": rot}


def encode_lane_info(lanes: list[int], flags: int = 0, dist_m: int = 0) -> bytes:
    if len(lanes) > 8:
        raise ValueError("Max 8 lanes supported")
    return struct.pack("<BBH", len(lanes) & 0xFF, flags & 0xFF, dist_m & 0xFFFF) + bytes(x & 0xFF for x in lanes)


def decode_lane_info(body: bytes) -> dict:
    cnt, fl, dist = struct.unpack("<BBH", body[:4])
    lanes = list(body[4:4 + cnt])
    return {"count": cnt, "flags": fl, "dist_m": dist, "lanes": lanes}


def encode_traffic_sign(speed_limit_kmh: int, limit_flags: int, alerts: list[tuple[int, int, int, int]]) -> bytes:
    if len(alerts) > 3:
        raise ValueError("Max 3 traffic sign alerts")
    out = bytearray(struct.pack("<BBB", speed_limit_kmh & 0xFF, limit_flags & 0xFF, len(alerts)))
    for sign_type, val, dist_m, s_alert_dm in alerts:
        if not (1 <= sign_type <= SIGN_HAZARD_BUMP):
            raise ValueError(f"Invalid sign_type: {sign_type}")
        out.extend(struct.pack("<BBHI", sign_type & 0xFF, val & 0xFF, dist_m & 0xFFFF, s_alert_dm & 0xFFFFFFFF))
    return bytes(out)


def decode_traffic_sign(body: bytes) -> dict:
    lim, fl, cnt = struct.unpack("<BBB", body[:3])
    alerts = []
    pos = 3
    for _ in range(cnt):
        st, val, dist_m, s_dm = struct.unpack("<BBHI", body[pos:pos + 8])
        pos += 8
        alerts.append({"sign_type": st, "value": val, "dist_m": dist_m, "s_alert_dm": s_dm})
    return {"speed_limit_kmh": lim, "limit_flags": fl, "alerts": alerts}


def encode_status(proto_ver: int, hw: int, w: int, h: int, caps: int,
                  tile_slots: int, tile_slot_bytes: int, route_cap: int, cache_epoch: int) -> bytes:
    return struct.pack("<BBHHHBHHI", proto_ver, hw, w, h, caps, tile_slots, tile_slot_bytes, route_cap, cache_epoch)


def decode_status(body: bytes) -> dict:
    pv, hw, w, h, caps, ts, tsb, rc, ep = struct.unpack("<BBHHHBHHI", body)
    return {
        "proto_ver": pv, "hw": hw, "w": w, "h": h, "caps": caps,
        "tile_slots": ts, "tile_slot_bytes": tsb, "route_cap": rc, "cache_epoch": ep
    }


def encode_ack(msg_type: int, seq: int, status: int) -> bytes:
    return struct.pack("<BBB", msg_type & 0xFF, seq & 0xFF, status & 0xFF)


def decode_ack(body: bytes) -> dict:
    t, s, st = struct.unpack("<BBB", body)
    return {"type": t, "seq": s, "status": st}


def encode_telemetry(t_ms: int, can_speed_cmps: int, soc_pct: int, mode: int, flags: int) -> bytes:
    return struct.pack("<HHBBB", t_ms & 0xFFFF, can_speed_cmps & 0xFFFF, soc_pct & 0xFF, mode & 0xFF, flags & 0xFF)


def decode_telemetry(body: bytes) -> dict:
    tms, spd, soc, mode, fl = struct.unpack("<HHBBB", body)
    return {"t_ms": tms, "can_speed_cmps": spd, "soc_pct": soc, "mode": mode, "flags": fl}


def frame_message(msg_type: int, seq: int, body: bytes, max_frag_payload: int = MAX_FRAG_PAYLOAD) -> bytes:
    if not (1 <= max_frag_payload <= MAX_FRAG_PAYLOAD):
        raise ValueError("Invalid max_frag_payload")
    force_crc = msg_type in (MSG_ROUTE_CHUNK, MSG_TILE)
    total_len = len(body) + (2 if force_crc else 0)
    frag_total = 1 if total_len == 0 else (total_len + max_frag_payload - 1) // max_frag_payload
    if not force_crc and frag_total > 1:
        total_len = len(body) + 2
        frag_total = (total_len + max_frag_payload - 1) // max_frag_payload
    if frag_total > MAX_FRAGS or total_len > MAX_MSG_BYTES:
        raise ValueError(f"Message too large: total_len={total_len}, frag_total={frag_total}")

    payload = body if (total_len == len(body)) else (body + struct.pack("<H", crc16_ccitt(body)))
    out = bytearray()
    for idx in range(frag_total):
        chunk = payload[idx * max_frag_payload:(idx + 1) * max_frag_payload]
        frag_byte = ((idx & 0x0F) << 4) | ((frag_total - 1) & 0x0F)
        out.extend(struct.pack("<BBBB", msg_type & 0xFF, seq & 0xFF, frag_byte, len(chunk)))
        out.extend(chunk)
    return bytes(out)


class FrameStreamDecoder:
    def __init__(self) -> None:
        self._buf = bytearray()
        self._asm_active = False
        self._asm_type = 0
        self._asm_seq = 0
        self._asm_total = 0
        self._asm_next_idx = 0
        self._asm_buf = bytearray()

    def feed(self, data: bytes) -> list[tuple[int, int, bytes, int]]:
        self._buf.extend(data)
        out: list[tuple[int, int, bytes, int]] = []
        while len(self._buf) >= FRAME_HDR_SIZE:
            mtype, seq, frag_byte, flen = self._buf[0], self._buf[1], self._buf[2], self._buf[3]
            if flen > MAX_FRAG_PAYLOAD:
                del self._buf[:FRAME_HDR_SIZE]
                self._asm_active = False
                out.append((mtype, seq, b"", ACK_BAD))
                continue
            if len(self._buf) < FRAME_HDR_SIZE + flen:
                break
            frag_data = bytes(self._buf[FRAME_HDR_SIZE:FRAME_HDR_SIZE + flen])
            del self._buf[:FRAME_HDR_SIZE + flen]

            fidx = (frag_byte >> 4) & 0x0F
            ftot = (frag_byte & 0x0F) + 1
            if fidx >= ftot or ftot > MAX_FRAGS:
                self._asm_active = False
                out.append((mtype, seq, b"", ACK_BAD))
                continue
            if fidx == 0:
                self._asm_active = True
                self._asm_type = mtype
                self._asm_seq = seq
                self._asm_total = ftot
                self._asm_next_idx = 0
                self._asm_buf.clear()
            elif not self._asm_active or mtype != self._asm_type or seq != self._asm_seq or ftot != self._asm_total or fidx != self._asm_next_idx:
                self._asm_active = False
                out.append((mtype, seq, b"", ACK_BAD))
                continue

            self._asm_buf.extend(frag_data)
            self._asm_next_idx += 1
            if self._asm_next_idx == self._asm_total:
                self._asm_active = False
                raw = bytes(self._asm_buf)
                if requires_crc16(self._asm_type, self._asm_total):
                    if len(raw) < 2:
                        out.append((self._asm_type, self._asm_seq, b"", ACK_BAD))
                    else:
                        body = raw[:-2]
                        rx_crc = struct.unpack("<H", raw[-2:])[0]
                        if rx_crc != crc16_ccitt(body):
                            out.append((self._asm_type, self._asm_seq, b"", ACK_CRC_ERR))
                        else:
                            out.append((self._asm_type, self._asm_seq, body, ACK_OK))
                else:
                    out.append((self._asm_type, self._asm_seq, raw, ACK_OK))
        return out


def generate_golden_packets(out_path: Path) -> dict:
    # Saigon landmark: 10.7850 N, 106.7050 E (Nguyen Huu Canh / Thi Nghe area)
    x_vn, y_vn = latlon_to_units(10.7850, 106.7050)
    tx_vn, ty_vn = tile_index_of(x_vn), tile_index_of(y_vn)

    hello_body = encode_hello(2, 0x01, cos_lat0_q15(10.7850), 123456, 20261217)
    maneuver_body = encode_maneuver(7, 1500, 4, 0, 4200, 7, "ĐƯỜNG NGUYỄN HỮU CẢNH")
    pose_body = encode_pose(5123, x_vn, y_vn, 345, 9025, 833, -120, 6,
                            FLAG_GPS_OK | FLAG_SNAPPED | FLAG_HAS_ROUTE)
    pose_neg_body = encode_pose(99, -513, -1, 0xFFFFFFFF, 65535, 0, 0, 18, FLAG_GPS_OK | FLAG_STOPPED)

    # Route with normal deltas + 0x80 escape jump (>127 units = >63.5m) + >240B multi-fragment
    route_pts = [(x_vn, y_vn)]
    for i in range(1, 130):
        step_x = 180 if i == 5 else 8
        step_y = -160 if i == 5 else 4
        route_pts.append((route_pts[-1][0] + step_x, route_pts[-1][1] + step_y))
    route_body = encode_route_chunk(7, 0, route_pts)

    # Tile with boundary 512 endpoint, 0x80 escape, negative tile coords, no_moto, bridge, tunnel, NFC label
    tile_polys = [
        TilePolyline(2, True, True, False, False, [(0, 120), (120, 120), (320, 260), (512, 512)]),
        TilePolyline(0, False, False, False, False, [(10, 400), (250, 410), (490, 420)]),
        TilePolyline(3, True, False, True, True, [(20, 20), (480, 480)]),
    ]
    tile_labels = [
        TileLabel(256, 256, "Hẻm 123/4 Ấp…"),
        TileLabel(100, 130, "Đ. Nguyễn Hữu Cảnh"),
    ]
    tile_body = encode_tile_body(tx_vn, ty_vn, tile_polys, tile_labels)
    tile_neg_body = encode_tile_body(-2, -1, [TilePolyline(1, False, False, False, False, [(0, 0), (512, 0), (512, 512)])], [])

    trip_body = encode_trip_clock(2350, 8, 9 * 60 + 45, 78, 1)
    view_body = encode_view_cfg(0, 1, 90, 0)
    sign_body = encode_traffic_sign(
        50,
        SIGN_LIMIT_RESIDENTIAL | SIGN_LIMIT_VERIFIED | SIGN_LIMIT_OVERSPEED,
        [(SIGN_CAM_RED_LIGHT, 0, 220, 4200), (SIGN_ENTER_KDC, 50, 140, 3400)],
    )
    lane_body = encode_lane_info([
        LANE_DIR_STRAIGHT | LANE_FORBID_MOTO,
        LANE_DIR_STRAIGHT | LANE_FORBID_MOTO,
        LANE_DIR_STRAIGHT | LANE_RECOMMENDED,
        LANE_DIR_STRAIGHT | LANE_DIR_RIGHT | LANE_RECOMMENDED,
    ], LANE_FLAG_DIVIDER, 0)
    status_body = encode_status(2, 1, 240, 320, 0x0001, 9, 4096, 768, 0xA1B2C3D4)
    ack_body = encode_ack(MSG_TILE, 42, ACK_OK)
    telem_body = encode_telemetry(250, 1111, 82, 2, 0x01)

    vectors = {
        "vn_sample": {"lat": 10.7850, "lon": 106.7050, "x": x_vn, "y": y_vn, "tx": tx_vn, "ty": ty_vn},
        "hello": {"type": MSG_HELLO, "seq": 1, "body_hex": hello_body.hex(), "frames_hex": frame_message(MSG_HELLO, 1, hello_body).hex()},
        "maneuver": {"type": MSG_MANEUVER, "seq": 2, "body_hex": maneuver_body.hex(), "frames_hex": frame_message(MSG_MANEUVER, 2, maneuver_body).hex()},
        "maneuver_mtu20": {"type": MSG_MANEUVER, "seq": 3, "body_hex": maneuver_body.hex(), "frames_hex": frame_message(MSG_MANEUVER, 3, maneuver_body, 16).hex()},
        "pose_vn": {"type": MSG_POSE, "seq": 4, "body_hex": pose_body.hex(), "frames_hex": frame_message(MSG_POSE, 4, pose_body).hex()},
        "pose_neg": {"type": MSG_POSE, "seq": 5, "body_hex": pose_neg_body.hex(), "frames_hex": frame_message(MSG_POSE, 5, pose_neg_body).hex()},
        "route_chunk": {"type": MSG_ROUTE_CHUNK, "seq": 6, "body_hex": route_body.hex(), "frames_hex": frame_message(MSG_ROUTE_CHUNK, 6, route_body).hex()},
        "tile_vn": {"type": MSG_TILE, "seq": 7, "body_hex": tile_body.hex(), "frames_hex": frame_message(MSG_TILE, 7, tile_body).hex()},
        "tile_neg": {"type": MSG_TILE, "seq": 8, "body_hex": tile_neg_body.hex(), "frames_hex": frame_message(MSG_TILE, 8, tile_neg_body).hex()},
        "trip_clock": {"type": MSG_TRIP_CLOCK, "seq": 9, "body_hex": trip_body.hex(), "frames_hex": frame_message(MSG_TRIP_CLOCK, 9, trip_body).hex()},
        "view_cfg": {"type": MSG_VIEW_CFG, "seq": 10, "body_hex": view_body.hex(), "frames_hex": frame_message(MSG_VIEW_CFG, 10, view_body).hex()},
        "traffic_sign": {"type": MSG_TRAFFIC_SIGN, "seq": 15, "body_hex": sign_body.hex(), "frames_hex": frame_message(MSG_TRAFFIC_SIGN, 15, sign_body).hex()},
        "lane_info": {"type": MSG_LANE_INFO, "seq": 14, "body_hex": lane_body.hex(), "frames_hex": frame_message(MSG_LANE_INFO, 14, lane_body).hex()},
        "status": {"type": MSG_STATUS, "seq": 11, "body_hex": status_body.hex(), "frames_hex": frame_message(MSG_STATUS, 11, status_body).hex()},
        "ack": {"type": MSG_ACK, "seq": 12, "body_hex": ack_body.hex(), "frames_hex": frame_message(MSG_ACK, 12, ack_body).hex()},
        "telemetry": {"type": MSG_TELEMETRY, "seq": 13, "body_hex": telem_body.hex(), "frames_hex": frame_message(MSG_TELEMETRY, 13, telem_body).hex()},
    }

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(vectors, indent=2, ensure_ascii=False), encoding="utf-8")
    return vectors


if __name__ == "__main__":
    p = Path(__file__).resolve().parents[1] / "tests" / "golden_packets.json"
    vecs = generate_golden_packets(p)
    print(f"Generated {len(vecs) - 1} golden packet vectors at {p} (VN tx={vecs['vn_sample']['tx']}, ty={vecs['vn_sample']['ty']})")
