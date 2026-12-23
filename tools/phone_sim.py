#!/usr/bin/env python3
"""
MotoNav v2.1 Phone Simulator (Section 4.3 State Machine + .mnav Tile Corridor + TCP Protocol v2.1)

Implements strictly:
- 3-layer separation: raw_location -> navigation_estimate + confidence -> display_pose
- NO phone compass (pure GPS course + circular unit-vector (cos, sin) filter + route tangent)
- STOPPED / SLOW / MOVING hysteresis state machine
- Monotonic snap window: s in [s_prev - 20m, s_prev + v*dt + 40m], independent measured heading check
- Off-route detection on RAW fix:
    (a) d > max(25m, min(2*hAcc, 50m)) for 3 consecutive fixes when v > 5 km/h, OR
    (b) passed turn >= 20m and heading diff > 50 deg for 2 consecutive fixes
- Single in-flight reroute + 8-12s cooldown + route_id generation tag
- Sends Protocol v2.1 frames over TCP 127.0.0.1:9021, reads STATUS/ACK
"""

from __future__ import annotations

import argparse
import json
import math
import socket
import time
from dataclasses import dataclass
from pathlib import Path

from build_tiles import MnavReader, SignsReader, load_extra_signs
from protocol_v2 import (
    ACK_OK,
    FLAG_GPS_OK,
    FLAG_HAS_ROUTE,
    FLAG_OFF_ROUTE,
    FLAG_SNAPPED,
    FLAG_STOPPED,
    FrameStreamDecoder,
    LANE_BUS_BRT,
    LANE_DIR_LEFT,
    LANE_DIR_RIGHT,
    LANE_DIR_STRAIGHT,
    LANE_DIR_UTURN,
    LANE_FLAG_DIVIDER,
    LANE_FLAG_UPCOMING,
    LANE_FORBID_MOTO,
    LANE_MOTO_ONLY,
    LANE_RECOMMENDED,
    MSG_ACK,
    MSG_HELLO,
    MSG_LANE_INFO,
    MSG_MANEUVER,
    MSG_POSE,
    MSG_ROUTE_CHUNK,
    MSG_STATUS,
    MSG_TILE,
    MSG_TRAFFIC_SIGN,
    MSG_TRIP_CLOCK,
    MSG_VIEW_CFG,
    SIGN_LIMIT_OVERSPEED,
    cos_lat0_q15,
    decode_ack,
    decode_status,
    encode_hello,
    encode_lane_info,
    encode_maneuver,
    encode_pose,
    encode_route_chunk,
    encode_traffic_sign,
    encode_trip_clock,
    encode_view_cfg,
    frame_message,
    latlon_to_units,
    tile_index_of,
)


def wrap_deg(d: float) -> float:
    return d % 360.0


def ang_diff_deg(a: float, b: float) -> float:
    d = (a - b + 180.0) % 360.0 - 180.0
    return d


def heading_of_vec(dx: float, dy: float) -> float:
    if dx == 0.0 and dy == 0.0:
        return 0.0
    return wrap_deg(math.degrees(math.atan2(dx, dy)))


@dataclass
class RawGpsFix:
    t_s: float
    x_u: int
    y_u: int
    speed_mps: float
    course_deg: float          # < 0 means unknown
    course_acc_deg: float
    h_acc_m: float
    gps_ok: bool = True


@dataclass
class NavEstimate:
    state: str                 # "STOPPED" | "SLOW" | "MOVING"
    x_u: int
    y_u: int
    heading_deg: float
    speed_mps: float
    s_m: float | None
    snapped: bool
    off_route: bool
    stopped: bool
    gps_ok: bool
    reroute_triggered: bool = False


class RouteGeometry:
    def __init__(self, route_id: int, pts_u: list[tuple[int, int]], cos_lat: float,
                 maneuvers: list[dict] | None = None) -> None:
        self.route_id = route_id
        self.pts_u = pts_u
        self.cos_lat = cos_lat
        self.m_per_unit = 0.5 * cos_lat
        self.s_m: list[float] = [0.0]
        acc = 0.0
        for a, b in zip(pts_u[:-1], pts_u[1:]):
            acc += math.hypot(b[0] - a[0], b[1] - a[1]) * self.m_per_unit
            self.s_m.append(acc)
        self.total_m = acc
        self.maneuvers = maneuvers or [
            {"s_turn_m": max(30.0, acc * 0.55), "type": 7, "exit": 0, "street": "ĐƯỜNG NGUYỄN HỮU CẢNH"}
        ]

    def sample_at_s(self, s_m: float) -> tuple[float, float, float]:
        if s_m <= 0.0:
            a, b = self.pts_u[0], self.pts_u[1]
            return float(a[0]), float(a[1]), heading_of_vec(b[0] - a[0], b[1] - a[1])
        if s_m >= self.total_m:
            a, b = self.pts_u[-2], self.pts_u[-1]
            return float(b[0]), float(b[1]), heading_of_vec(b[0] - a[0], b[1] - a[1])
        for i in range(len(self.s_m) - 1):
            if self.s_m[i] <= s_m <= self.s_m[i + 1]:
                ds = max(1e-6, self.s_m[i + 1] - self.s_m[i])
                t = (s_m - self.s_m[i]) / ds
                a, b = self.pts_u[i], self.pts_u[i + 1]
                x = a[0] + t * (b[0] - a[0])
                y = a[1] + t * (b[1] - a[1])
                return x, y, heading_of_vec(b[0] - a[0], b[1] - a[1])
        return float(self.pts_u[-1][0]), float(self.pts_u[-1][1]), 0.0

    def find_snap_candidates(self, x_u: int, y_u: int, s_min: float, s_max: float) -> tuple[float, float, float, float] | None:
        best = None  # (dist_m, s_proj, tangent_deg, x_proj, y_proj)
        for i in range(len(self.pts_u) - 1):
            s0, s1 = self.s_m[i], self.s_m[i + 1]
            if s1 < s_min or s0 > s_max:
                continue
            ax, ay = self.pts_u[i]
            bx, by = self.pts_u[i + 1]
            vx, vy = bx - ax, by - ay
            len2 = vx * vx + vy * vy
            t = 0.0 if len2 == 0 else max(0.0, min(1.0, ((x_u - ax) * vx + (y_u - ay) * vy) / len2))
            px = ax + t * vx
            py = ay + t * vy
            s_proj = s0 + t * (s1 - s0)
            if not (s_min <= s_proj <= s_max):
                continue
            dist_m = math.hypot(x_u - px, y_u - py) * self.m_per_unit
            hdg = heading_of_vec(vx, vy)
            if best is None or dist_m < best[0]:
                best = (dist_m, s_proj, hdg, px, py)
        return None if best is None else best[:3]

    def active_maneuver(self, s_m: float) -> dict:
        for m in self.maneuvers:
            if m["s_turn_m"] >= s_m - 8.0:
                return m
        return {"s_turn_m": self.total_m, "type": 14, "exit": 0, "street": "Đích đến"}


class LaneDatabase:
    """Loads Hanoi/custom lane prohibition segments (JSON) and matches current vehicle pose."""
    def __init__(self, json_path: Path | None) -> None:
        self.segments: list[dict] = []
        if not json_path or not json_path.exists():
            return
        raw = json.loads(json_path.read_text(encoding="utf-8"))
        for seg in raw.get("segments", []):
            ax, ay = latlon_to_units(seg["start_lat"], seg["start_lon"])
            bx, by = latlon_to_units(seg["end_lat"], seg["end_lon"])
            m_per_unit = 0.5 * math.cos(math.radians(seg["start_lat"]))
            lanes_bytes = []
            for ln in seg.get("lanes", [])[:8]:
                b = 0
                for d in ln.get("dirs", []):
                    if d == "straight":
                        b |= LANE_DIR_STRAIGHT
                    elif d == "left":
                        b |= LANE_DIR_LEFT
                    elif d == "right":
                        b |= LANE_DIR_RIGHT
                    elif d == "uturn":
                        b |= LANE_DIR_UTURN
                if not ln.get("moto", True):
                    b |= LANE_FORBID_MOTO
                if ln.get("recommended", False):
                    b |= LANE_RECOMMENDED
                if ln.get("brt", False):
                    b |= LANE_BUS_BRT
                if ln.get("moto_only", False):
                    b |= LANE_MOTO_ONLY
                lanes_bytes.append(b)
            flags = LANE_FLAG_DIVIDER if seg.get("has_divider", False) else 0
            self.segments.append({
                "id": seg.get("id", ""),
                "ax": ax, "ay": ay, "bx": bx, "by": by,
                "m_per_unit": m_per_unit,
                "heading_deg": float(seg.get("heading_deg", 0.0)),
                "heading_tol_deg": float(seg.get("heading_tol_deg", 40.0)),
                "radius_m": float(seg.get("radius_m", 25.0)),
                "warn_ahead_m": float(seg.get("warn_ahead_m", 100.0)),
                "lanes": lanes_bytes,
                "flags": flags,
            })

    def match(self, x_u: int, y_u: int, heading_deg: float) -> tuple[list[int], int, int] | None:
        best = None  # (dist_to_seg_m, lanes, flags, dist_ahead_m)
        for seg in self.segments:
            if abs(ang_diff_deg(heading_deg, seg["heading_deg"])) > seg["heading_tol_deg"]:
                continue
            ax, ay, bx, by = seg["ax"], seg["ay"], seg["bx"], seg["by"]
            vx, vy = bx - ax, by - ay
            len2 = vx * vx + vy * vy
            if len2 == 0:
                continue
            seg_len_m = math.hypot(vx, vy) * seg["m_per_unit"]
            t_raw = ((x_u - ax) * vx + (y_u - ay) * vy) / len2
            px = ax + t_raw * vx
            py = ay + t_raw * vy
            lateral_m = math.hypot(x_u - px, y_u - py) * seg["m_per_unit"]
            if lateral_m > seg["radius_m"]:
                continue
            if 0.0 <= t_raw <= 1.0:
                cand = (lateral_m, seg["lanes"], seg["flags"], 0)
            elif t_raw < 0.0:
                ahead_m = -t_raw * seg_len_m
                if ahead_m > seg["warn_ahead_m"]:
                    continue
                cand = (lateral_m + ahead_m * 0.1, seg["lanes"], seg["flags"] | LANE_FLAG_UPCOMING, int(round(ahead_m)))
            else:
                continue
            if best is None or cand[0] < best[0]:
                best = cand
        return None if best is None else (best[1], best[2], best[3])


class TrafficSignTracker:
    """Offline traffic sign & speed-limit matcher (<= 400m corridor ahead, |dtheta| < 45 deg when unsnapped)."""
    def __init__(self, signs_bin: Path | None = None, extra_signs: Path | None = None) -> None:
        self.speed_zones: list[dict] = []
        self.alerts: list[dict] = []
        if signs_bin and signs_bin.exists():
            sr = SignsReader(signs_bin)
            self.speed_zones.extend(sr.speed_zones)
            self.alerts.extend(sr.alerts)
        if extra_signs and extra_signs.exists():
            ez, ea = load_extra_signs(extra_signs)
            self.speed_zones.extend(ez)
            self.alerts.extend(ea)

    def evaluate(self, x_u: int, y_u: int, heading_deg: float, speed_mps: float,
                 route: RouteGeometry | None, s_cur_m: float | None, snapped: bool) -> tuple[int, int, list[tuple[int, int, int, int]]]:
        m_per_u = route.m_per_unit if route else 0.491
        # 1. Speed limit on current segment (0 = unknown -> hide)
        speed_limit = 0
        limit_flags = 0
        for z in self.speed_zones:
            ax, ay, bx, by = z["ax"], z["ay"], z["bx"], z["by"]
            vx, vy = bx - ax, by - ay
            len2 = vx * vx + vy * vy
            if len2 == 0:
                continue
            t = max(0.0, min(1.0, ((x_u - ax) * vx + (y_u - ay) * vy) / len2))
            px = ax + t * vx
            py = ay + t * vy
            d_m = math.hypot(x_u - px, y_u - py) * m_per_u
            if d_m <= 25.0:
                speed_limit = int(z["limit"])
                limit_flags = int(z["flags"])
                break

        v_kmh = speed_mps * 3.6
        if speed_limit > 0 and v_kmh > speed_limit + 3.0:
            limit_flags |= SIGN_LIMIT_OVERSPEED

        # 2. Forward alerts within <= 400m
        matched_alerts: list[tuple[int, int, int, int]] = []
        for a in self.alerts:
            ax, ay = a["x"], a["y"]
            if a.get("heading_deg", 65535) != 65535:
                if abs(ang_diff_deg(heading_deg, float(a["heading_deg"]))) > 45.0:
                    continue

            if snapped and route is not None and s_cur_m is not None:
                cand = route.find_snap_candidates(ax, ay, max(0.0, s_cur_m - 15.0), min(route.total_m, s_cur_m + 400.0))
                if cand is None:
                    continue
                d_to_route_m, s_alert_m, _ = cand
                if d_to_route_m > 25.0:
                    continue
                rem_m = s_alert_m - s_cur_m
                if rem_m < -15.0 or rem_m > 400.0:
                    continue
                dist_m = max(0, int(round(rem_m)))
                s_alert_dm = int(round(s_alert_m * 10.0))
                matched_alerts.append((int(a["sign_type"]), int(a["value"]), dist_m, s_alert_dm))
            else:
                # Unsnapped: forward cone <= 400m and |dtheta| < 45 deg
                dx_u = ax - x_u
                dy_u = ay - y_u
                dist_m = math.hypot(dx_u, dy_u) * m_per_u
                if dist_m > 400.0 or dist_m < 1.0:
                    continue
                bearing = heading_of_vec(dx_u, dy_u)
                if abs(ang_diff_deg(heading_deg, bearing)) >= 45.0:
                    continue
                matched_alerts.append((int(a["sign_type"]), int(a["value"]), int(round(dist_m)), 0xFFFFFFFF))

        matched_alerts.sort(key=lambda item: item[2])
        return speed_limit, limit_flags, matched_alerts[:3]


class HeadingSnapStateMachine:
    """Exact Section 4.3 MotoNav v2.1 state machine (no phone compass)."""
    def __init__(self, route: RouteGeometry | None = None) -> None:
        self.route = route
        self.state = "STOPPED"
        self._low_v_since: float | None = None
        self._high_v_since: float | None = None
        self._stop_anchor_u: tuple[int, int] | None = None

        self._vec_x = 0.0
        self._vec_y = 1.0
        self._locked_hdg_deg = 0.0
        self._last_fix: RawGpsFix | None = None
        self._meas_hdg_deg = 0.0

        self.snapped = False
        self.s_prev_m = 0.0
        self._unsnap_strikes = 0
        self._offroute_dist_strikes = 0
        self._offroute_turn_strikes = 0
        self.off_route = False
        self._last_reroute_t = -999.0
        self._reroute_in_flight = False

    def set_route(self, route: RouteGeometry) -> None:
        self.route = route
        self.snapped = False
        self.s_prev_m = 0.0
        self._unsnap_strikes = 0
        self._offroute_dist_strikes = 0
        self._offroute_turn_strikes = 0
        self.off_route = False
        self._reroute_in_flight = False

    def _filter_heading(self, target_deg: float, dt: float, tau_s: float) -> float:
        alpha = 1.0 if tau_s <= 0.0 else (1.0 - math.exp(-max(0.01, dt) / tau_s))
        rad = math.radians(target_deg)
        tx, ty = math.sin(rad), math.cos(rad)  # North=0 (+y), East=90 (+x)
        self._vec_x = (1.0 - alpha) * self._vec_x + alpha * tx
        self._vec_y = (1.0 - alpha) * self._vec_y + alpha * ty
        mag = math.hypot(self._vec_x, self._vec_y)
        if mag > 1e-4:
            self._vec_x /= mag
            self._vec_y /= mag
            self._locked_hdg_deg = heading_of_vec(self._vec_x, self._vec_y)
        return self._locked_hdg_deg

    def step(self, fix: RawGpsFix) -> NavEstimate:
        dt = 1.0 if self._last_fix is None else max(0.05, fix.t_s - self._last_fix.t_s)
        v_kmh = fix.speed_mps * 3.6

        if not fix.gps_ok:
            return NavEstimate(
                state=self.state, x_u=fix.x_u, y_u=fix.y_u,
                heading_deg=self._locked_hdg_deg, speed_mps=0.0,
                s_m=self.s_prev_m if self.snapped else None,
                snapped=self.snapped, off_route=self.off_route,
                stopped=(self.state == "STOPPED"), gps_ok=False,
            )

        # Independent measured heading (never derived from locked route heading!)
        if fix.course_deg >= 0.0 and fix.course_acc_deg <= 30.0 and v_kmh >= 4.0:
            self._meas_hdg_deg = fix.course_deg
        elif self._last_fix is not None:
            dx_u = fix.x_u - self._last_fix.x_u
            dy_u = fix.y_u - self._last_fix.y_u
            if math.hypot(dx_u, dy_u) >= 4.0:  # >= 2 m displacement
                self._meas_hdg_deg = heading_of_vec(dx_u, dy_u)

        # 1. Motion state machine with hysteresis
        if self.state != "STOPPED":
            if v_kmh < 4.0:
                if self._low_v_since is None:
                    self._low_v_since = fix.t_s
                if fix.t_s - self._low_v_since >= 1.0:
                    self.state = "STOPPED"
                    self._stop_anchor_u = (fix.x_u, fix.y_u)
                    self._high_v_since = None
            else:
                self._low_v_since = None
                self.state = "SLOW" if v_kmh <= 10.0 else "MOVING"
        else:
            moved_m = 0.0
            if self._stop_anchor_u is not None:
                m_u = self.route.m_per_unit if self.route else 0.49
                moved_m = math.hypot(fix.x_u - self._stop_anchor_u[0], fix.y_u - self._stop_anchor_u[1]) * m_u
            if v_kmh > 7.0:
                if self._high_v_since is None:
                    self._high_v_since = fix.t_s
                if fix.t_s - self._high_v_since >= 0.8 or moved_m > 8.0:
                    self.state = "SLOW" if v_kmh <= 10.0 else "MOVING"
                    self._low_v_since = None
            else:
                self._high_v_since = None
                if moved_m > 8.0:
                    self.state = "SLOW"
                    self._low_v_since = None

        # 2. Monotonic Snap-to-Route using independent measured heading
        raw_d_m = 999.0
        raw_s_proj = self.s_prev_m
        raw_tan_deg = self._meas_hdg_deg
        if self.route is not None and fix.h_acc_m <= 50.0:
            if self.snapped:
                s_min = max(0.0, self.s_prev_m - 20.0)
                s_max = min(self.route.total_m, self.s_prev_m + fix.speed_mps * dt + 40.0)
            else:
                s_min = 0.0
                s_max = self.route.total_m
            cand = self.route.find_snap_candidates(fix.x_u, fix.y_u, s_min, s_max)
            if cand is not None:
                raw_d_m, raw_s_proj, raw_tan_deg = cand
                d_thresh = max(10.0, min(1.5 * fix.h_acc_m, 25.0))
                hdg_ok = abs(ang_diff_deg(self._meas_hdg_deg, raw_tan_deg)) <= 45.0 or v_kmh < 4.0
                if raw_d_m <= d_thresh and hdg_ok:
                    self.snapped = True
                    self.s_prev_m = raw_s_proj
                    self._unsnap_strikes = 0
                elif self.snapped:
                    if raw_d_m > d_thresh + 6.0 or not hdg_ok:
                        self._unsnap_strikes += 1
                        if self._unsnap_strikes >= 2:
                            self.snapped = False
                    else:
                        self._unsnap_strikes = 0

        # 3. Off-route detection on RAW fix (never on snapped display pose)
        reroute_now = False
        if self.route is not None and not self.off_route and fix.h_acc_m <= 50.0:
            off_d_thresh = max(25.0, min(2.0 * fix.h_acc_m, 50.0))
            if raw_d_m > off_d_thresh and v_kmh > 5.0:
                self._offroute_dist_strikes += 1
            else:
                self._offroute_dist_strikes = 0

            # Rule (b): passed turn >= 20m OR moved into divergent parallel alley with >50 deg heading diff x2 fixes
            man = self.route.active_maneuver(self.s_prev_m)
            passed_turn = (self.s_prev_m >= man["s_turn_m"] + 20.0) or (raw_d_m >= 8.0)
            hdg_div = abs(ang_diff_deg(self._meas_hdg_deg, raw_tan_deg)) > 50.0 and v_kmh > 5.0
            if passed_turn and hdg_div:
                self._offroute_turn_strikes += 1
            else:
                self._offroute_turn_strikes = 0

            if self._offroute_dist_strikes >= 3 or self._offroute_turn_strikes >= 2:
                self.off_route = True
                self.snapped = False
                if not self._reroute_in_flight and (fix.t_s - self._last_reroute_t >= 10.0):
                    self._reroute_in_flight = True
                    self._last_reroute_t = fix.t_s
                    reroute_now = True

        # 4. Heading & output pose by state
        out_x, out_y = fix.x_u, fix.y_u
        out_spd = fix.speed_mps
        if self.state == "STOPPED":
            out_spd = 0.0
            if self._stop_anchor_u is not None:
                out_x, out_y = self._stop_anchor_u
            hdg = self._locked_hdg_deg
        elif self.state == "SLOW":
            if self.snapped and self.route is not None:
                sx, sy, tan = self.route.sample_at_s(self.s_prev_m + 6.0)
                out_x, out_y = int(round(sx)), int(round(sy))
                hdg = self._filter_heading(tan, dt, tau_s=0.6)
            elif fix.course_deg >= 0.0 and fix.course_acc_deg < 25.0:
                hdg = self._filter_heading(fix.course_deg, dt, tau_s=1.0)
            else:
                hdg = self._locked_hdg_deg
        else:  # MOVING
            if self.snapped and self.route is not None:
                lookahead = max(6.0, min(25.0, fix.speed_mps * 0.8))
                sx, sy, _ = self.route.sample_at_s(self.s_prev_m)
                _, _, tan_ahead = self.route.sample_at_s(self.s_prev_m + lookahead)
                out_x, out_y = int(round(sx)), int(round(sy))
                hdg = self._filter_heading(tan_ahead, dt, tau_s=0.35)
            elif fix.course_deg >= 0.0:
                hdg = self._filter_heading(fix.course_deg, dt, tau_s=0.35)
            else:
                hdg = self._filter_heading(self._meas_hdg_deg, dt, tau_s=0.35)

        self._last_fix = fix
        return NavEstimate(
            state=self.state,
            x_u=out_x,
            y_u=out_y,
            heading_deg=hdg,
            speed_mps=out_spd,
            s_m=self.s_prev_m if self.snapped else None,
            snapped=self.snapped,
            off_route=self.off_route,
            stopped=(self.state == "STOPPED"),
            gps_ok=True,
            reroute_triggered=reroute_now,
        )


def build_scenario_fixes(scenario: str) -> tuple[RouteGeometry, RouteGeometry, list[tuple[RawGpsFix, dict]]]:
    lat0, lon0 = 10.7850, 106.7050
    cx, cy = latlon_to_units(lat0, lon0)
    cos_lat = cos_lat0_q15(lat0) / 32768.0

    # Main route: South -> North along main avenue, turns right into Hẻm 285/12, passes roundabout
    main_pts = [
        (cx, cy - 360),
        (cx, cy),
        (cx, cy + 200),
        (cx + 120, cy + 200),
        (cx + 120, cy + 450),
        (cx + 360, cy + 450),
    ]
    main_route = RouteGeometry(
        route_id=101,
        pts_u=main_pts,
        cos_lat=cos_lat,
        maneuvers=[
            {"s_turn_m": 280.0, "type": 7, "exit": 0, "street": "Hẻm 285/12 CMT8"},
            {"s_turn_m": 520.0, "type": 11, "exit": 2, "street": "ĐƯỜNG NGUYỄN HỮU CẢNH"},
        ],
    )

    reroute_pts = [
        (cx + 142, cy + 260),
        (cx + 142, cy + 430),
        (cx + 360, cy + 430),
    ]
    reroute_geom = RouteGeometry(
        route_id=102,
        pts_u=reroute_pts,
        cos_lat=cos_lat,
        maneuvers=[{"s_turn_m": 85.0, "type": 7, "exit": 0, "street": "ĐƯỜNG NGUYỄN HỮU CẢNH"}],
    )

    fixes: list[tuple[RawGpsFix, dict]] = []
    t = 0.0

    def add_seg(s0: float, s1: float, speed_mps: float, n_steps: int,
                lat_err_u: int = 0, h_acc: float = 6.0, theme: int | None = None):
        nonlocal t
        for i in range(n_steps):
            frac = i / max(1, n_steps - 1)
            s = s0 + frac * (s1 - s0)
            x, y, hdg = main_route.sample_at_s(s)
            meta = {"theme": theme} if (theme is not None and i == 0) else {}
            fixes.append((RawGpsFix(t, int(round(x)) + lat_err_u, int(round(y)), speed_mps, hdg, 8.0, h_acc, True), meta))
            t += 0.5

    if scenario == "speed_camera":
        # Standalone test: drive into 50 km/h KDC at 58 km/h (overspeed!) past red-light camera,
        # continue >25m past camera (auto-hide >15m), then exit speed zone (limit=0 -> hide sign).
        add_seg(0.0, 260.0, 16.1, 14, theme=0)
        add_seg(260.0, 360.0, 8.5, 6)
        return main_route, reroute_geom, fixes

    if scenario in ("vietnam_full", "red_light"):
        # Start at 58 km/h in 50 km/h KDC zone (s=0..120m) so vietnam_full triggers overspeed + camera alert cleanly
        add_seg(0.0, 120.0, 16.1 if scenario == "vietnam_full" else 9.5, 10, theme=0)
        # Red light stop 3 seconds with noisy GPS course jitter
        x_s, y_s, _ = main_route.sample_at_s(120.0)
        for k in range(6):
            fixes.append((RawGpsFix(t, int(round(x_s)) + (k % 2), int(round(y_s)) - (k % 2), 0.3, (k * 75) % 360, 45.0, 9.0, True), {}))
            t += 0.5
        if scenario == "red_light":
            add_seg(120.0, 220.0, 8.0, 8)
            return main_route, reroute_geom, fixes

    if scenario in ("vietnam_full", "narrow_alley"):
        # Narrow alley 8 km/h (2.2 m/s) corner turn
        add_seg(120.0, 320.0, 2.2, 10, theme=1 if scenario == "vietnam_full" else None)
        if scenario == "narrow_alley":
            return main_route, reroute_geom, fixes

    if scenario in ("vietnam_full", "roundabout"):
        # Roundabout pass
        add_seg(320.0, 410.0, 6.5, 8)
        if scenario == "roundabout":
            return main_route, reroute_geom, fixes

    if scenario in ("vietnam_full", "wrong_parallel_alley"):
        # Approach turn at (cx + 120, cy + 450) where route turns East (90 deg),
        # but rider keeps going North (0 deg) onto parallel alley at cx + 142 (~10.8m off).
        for k in range(4):
            fixes.append((RawGpsFix(t, cx + 120, cy + 390 + k * 14, 5.5, 0.0, 10.0, 6.0, True), {}))
            t += 0.5
        for k in range(6):
            fixes.append((RawGpsFix(t, cx + 142, cy + 465 + k * 14, 5.5, 0.0, 10.0, 6.0, True), {}))
            t += 0.5
        if scenario == "wrong_parallel_alley":
            return main_route, reroute_geom, fixes

    if scenario in ("vietnam_full", "gps_loss_5s"):
        # 5.5s GPS loss inside tunnel / alley shadow
        for k in range(11):
            fixes.append((RawGpsFix(t, cx + 142, cy + 310, 0.0, -1.0, 99.0, 99.0, False), {}))
            t += 0.5
        # Recovery on reroute
        for k in range(6):
            rx, ry, rhdg = reroute_geom.sample_at_s(k * 12.0)
            fixes.append((RawGpsFix(t, int(round(rx)), int(round(ry)), 8.0, rhdg, 8.0, 7.0, True), {"theme": 0} if k == 0 else {}))
            t += 0.5

    return main_route, reroute_geom, fixes


def send_stream_and_drain(sock: socket.socket, decoder: FrameStreamDecoder, payload: bytes, acks: list[dict]) -> None:
    sock.settimeout(3.0)
    sock.sendall(payload)
    sock.settimeout(0.02)
    while True:
        try:
            data = sock.recv(1024)
            if not data:
                break
            for mtype, seq, body, st in decoder.feed(data):
                if st == ACK_OK and mtype == MSG_ACK:
                    acks.append(decode_ack(body))
                elif st == ACK_OK and mtype == MSG_STATUS:
                    _ = decode_status(body)
        except (socket.timeout, BlockingIOError):
            break


def run_phone_sim(host: str, port: int, mnav_path: Path, scenario: str, pace_s: float,
                  lanes_path: Path | None = None, signs_bin_path: Path | None = None,
                  extra_signs_path: Path | None = None) -> dict:
    reader = MnavReader(mnav_path)
    default_lanes = Path(__file__).resolve().parents[1] / "data" / "hanoi_lanes.json"
    lane_db = LaneDatabase(lanes_path or default_lanes)
    default_signs = mnav_path.parent / "signs_city.bin"
    sign_tracker = TrafficSignTracker(signs_bin_path or default_signs, extra_signs_path)
    main_route, reroute_geom, fixes = build_scenario_fixes(scenario)
    sm = HeadingSnapStateMachine(main_route)

    sock = socket.create_connection((host, port), timeout=3.0)
    decoder = FrameStreamDecoder()
    acks: list[dict] = []
    sent_tiles: set[tuple[int, int]] = set()
    seq = 1

    def next_seq() -> int:
        nonlocal seq
        s = seq & 0xFF
        seq = (seq + 1) & 0xFF
        return s

    # Initial HELLO + VIEW_CFG + TRIP_CLOCK + ROUTE_CHUNK + MANEUVER
    lat0 = 10.7850
    send_stream_and_drain(sock, decoder, frame_message(MSG_HELLO, next_seq(), encode_hello(2, 0x01, cos_lat0_q15(lat0), 1000, reader.dataset_ver)), acks)
    send_stream_and_drain(sock, decoder, frame_message(MSG_VIEW_CFG, next_seq(), encode_view_cfg(0, 0, 90, 0)), acks)
    send_stream_and_drain(sock, decoder, frame_message(MSG_TRIP_CLOCK, next_seq(), encode_trip_clock(2400, 9, 10 * 60 + 5, 86, 1)), acks)
    send_stream_and_drain(sock, decoder, frame_message(MSG_ROUTE_CHUNK, next_seq(), encode_route_chunk(main_route.route_id, 0, main_route.pts_u)), acks)

    m0 = main_route.maneuvers[0]
    send_stream_and_drain(sock, decoder, frame_message(MSG_MANEUVER, next_seq(), encode_maneuver(main_route.route_id, int(round(m0["s_turn_m"] * 10)), m0["type"], m0["exit"], 0, 0, m0["street"])), acks)

    reroutes = 0
    off_routes = 0
    tiles_sent_cnt = 0
    lane_updates = 0
    sign_updates = 0
    last_lane_payload: bytes | None = None
    last_sign_payload: bytes | None = None

    for fix, meta in fixes:
        if "theme" in meta and meta["theme"] is not None:
            send_stream_and_drain(sock, decoder, frame_message(MSG_VIEW_CFG, next_seq(), encode_view_cfg(0, meta["theme"], 95, 0)), acks)

        # Prefetch 3x3 tiles around vehicle and forget evicted tiles outside 3x3 window
        txc, tyc = tile_index_of(fix.x_u), tile_index_of(fix.y_u)
        sent_tiles.intersection_update(
            {(txc + dx, tyc + dy) for dx in (-1, 0, 1) for dy in (-1, 0, 1)}
        )
        for dx in (-1, 0, 1):
            for dy in (-1, 0, 1):
                key = (txc + dx, tyc + dy)
                if key not in sent_tiles:
                    tbody = reader.get_tile(key[0], key[1])
                    if tbody is not None:
                        send_stream_and_drain(sock, decoder, frame_message(MSG_TILE, next_seq(), tbody), acks)
                        sent_tiles.add(key)
                        tiles_sent_cnt += 1

        est = sm.step(fix)
        if est.off_route:
            off_routes += 1

        if est.reroute_triggered:
            reroutes += 1
            sm.set_route(reroute_geom)
            send_stream_and_drain(sock, decoder, frame_message(MSG_ROUTE_CHUNK, next_seq(), encode_route_chunk(reroute_geom.route_id, 0, reroute_geom.pts_u)), acks)
            mr = reroute_geom.maneuvers[0]
            send_stream_and_drain(sock, decoder, frame_message(MSG_MANEUVER, next_seq(), encode_maneuver(reroute_geom.route_id, int(round(mr["s_turn_m"] * 10)), mr["type"], mr["exit"], 0, 0, mr["street"])), acks)
        else:
            mc = sm.route.active_maneuver(est.s_m or 0.0)
            send_stream_and_drain(sock, decoder, frame_message(MSG_MANEUVER, next_seq(), encode_maneuver(sm.route.route_id, int(round(mc["s_turn_m"] * 10)), mc["type"], mc["exit"], 0, 0, mc["street"])), acks)

        flags = 0
        if est.gps_ok:
            flags |= FLAG_GPS_OK
        if est.snapped:
            flags |= FLAG_SNAPPED
        if est.off_route:
            flags |= FLAG_OFF_ROUTE
        if sm.route is not None:
            flags |= FLAG_HAS_ROUTE
        if est.stopped:
            flags |= FLAG_STOPPED

        s_dm = 0xFFFFFFFF if est.s_m is None else int(round(est.s_m * 10.0))
        pose_b = encode_pose(
            int(fix.t_s * 1000) & 0xFFFF,
            est.x_u,
            est.y_u,
            s_dm,
            int(round(est.heading_deg * 100.0)) % 36000,
            int(round(est.speed_mps * 100.0)),
            0,
            int(min(255, round(fix.h_acc_m))),
            flags,
        )
        send_stream_and_drain(sock, decoder, frame_message(MSG_POSE, next_seq(), pose_b), acks)

        matched = lane_db.match(est.x_u, est.y_u, est.heading_deg) if est.gps_ok else None
        lane_body = encode_lane_info(matched[0], matched[1], matched[2]) if matched else encode_lane_info([], 0, 0)
        if lane_body != last_lane_payload:
            send_stream_and_drain(sock, decoder, frame_message(MSG_LANE_INFO, next_seq(), lane_body), acks)
            last_lane_payload = lane_body
            lane_updates += 1

        lim, lflags, salerts = sign_tracker.evaluate(
            est.x_u, est.y_u, est.heading_deg, est.speed_mps,
            sm.route, est.s_m, est.snapped,
        ) if est.gps_ok else (0, 0, [])
        sign_body = encode_traffic_sign(lim, lflags, salerts)
        if sign_body != last_sign_payload or len(salerts) > 0:
            send_stream_and_drain(sock, decoder, frame_message(MSG_TRAFFIC_SIGN, next_seq(), sign_body), acks)
            last_sign_payload = sign_body
            sign_updates += 1

        time.sleep(pace_s)

    sock.close()
    reader.close()
    return {
        "scenario": scenario,
        "fixes": len(fixes),
        "tiles_sent": tiles_sent_cnt,
        "acks_ok": sum(1 for a in acks if a["status"] == ACK_OK),
        "acks_err": sum(1 for a in acks if a["status"] != ACK_OK),
        "off_route_events": off_routes,
        "reroutes": reroutes,
        "lane_updates": lane_updates,
        "sign_updates": sign_updates,
    }


def main():
    parser = argparse.ArgumentParser(description="MotoNav v2.1 Phone Simulator (TCP LAN)")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=9021)
    parser.add_argument("--mnav", default=str(Path(__file__).resolve().parents[1] / "tests" / "out" / "hcmc_demo.mnav"))
    parser.add_argument("--signs", default="", help="Optional signs_city.bin path")
    parser.add_argument("--extra-signs", default="", help="Optional extra CSV/JSON signs path")
    parser.add_argument("--lanes", default=str(Path(__file__).resolve().parents[1] / "data" / "hanoi_lanes.json"))
    parser.add_argument("--scenario", default="vietnam_full",
                        choices=["vietnam_full", "speed_camera", "red_light", "narrow_alley", "roundabout", "wrong_parallel_alley", "gps_loss_5s"])
    parser.add_argument("--pace", type=float, default=0.12, help="Seconds per GPS tick")
    args = parser.parse_args()

    res = run_phone_sim(
        args.host, args.port, Path(args.mnav), args.scenario, args.pace,
        Path(args.lanes), Path(args.signs) if args.signs else None,
        Path(args.extra_signs) if args.extra_signs else None,
    )
    print(f"phone_sim finished: {res}")


if __name__ == "__main__":
    main()
