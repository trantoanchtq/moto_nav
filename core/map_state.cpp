#include "map_state.hpp"
#include "../protocol/byte_io.hpp"
#include "fixed_math.hpp"

namespace motonav {

void MapState::reset(uint32_t epoch) noexcept {
    hello = HelloMsg{};
    has_hello = false;
    maneuver = ManeuverMsg{};
    has_maneuver = false;
    pose = PoseMsg{};
    has_pose = false;
    pose_rx_ms = 0u;
    trip = TripClockMsg{};
    has_trip = false;
    view_cfg = ViewCfgMsg{};
    lane_info = LaneInfoMsg{};
    has_lane_info = false;
    traffic_sign = TrafficSignMsg{};
    has_traffic_sign = false;
    telemetry = TelemetryMsg{};
    has_telemetry = false;
    telemetry_rx_ms = 0u;
    north_up = false;
    pan_x_u = 0;
    pan_y_u = 0;
    route.valid = false;
    route.route_id = 0u;
    route.s0_dm = 0u;
    route.count = 0u;
    for (size_t i = 0u; i < kTileSlots; ++i) {
        tiles[i].valid = false;
        tiles[i].tx = 0;
        tiles[i].ty = 0;
        tiles[i].lru_tick = 0u;
        tiles[i].len = 0u;
    }
    lru_counter = 0u;
    cache_epoch = epoch;
}

const TileSlot* MapState::find_tile(int32_t tx, int32_t ty) const noexcept {
    for (size_t i = 0u; i < kTileSlots; ++i) {
        if (tiles[i].valid && tiles[i].tx == tx && tiles[i].ty == ty) {
            return &tiles[i];
        }
    }
    return nullptr;
}

bool MapState::ingest_tile(const uint8_t* body, size_t len) noexcept {
    if (!body || len < 10u || len > kTileSlotBytes) return false;

    ByteReader r(body, len);
    const int32_t tx = r.read_i32();
    const int32_t ty = r.read_i32();
    const uint8_t n_poly = r.read_u8();
    const uint8_t n_label = r.read_u8();
    if (!r.ok()) return false;

    // Validate structural integrity before committing to active slot
    for (uint8_t p = 0u; p < n_poly; ++p) {
        (void)r.read_u8(); // hdr
        const uint8_t n_vtx = r.read_u8();
        const uint16_t x0 = r.read_u16();
        const uint16_t y0 = r.read_u16();
        if (!r.ok() || n_vtx < 2u || x0 > 512u || y0 > 512u) return false;
        int32_t cx = x0;
        int32_t cy = y0;
        for (uint8_t v = 1u; v < n_vtx; ++v) {
            const uint8_t first = r.read_u8();
            if (!r.ok()) return false;
            if (first == 0x80u) {
                cx = r.read_i16();
                cy = r.read_i16();
            } else {
                cx += static_cast<int8_t>(first);
                cy += r.read_i8();
            }
            if (!r.ok() || cx < 0 || cx > 512 || cy < 0 || cy > 512) return false;
        }
    }
    for (uint8_t l = 0u; l < n_label; ++l) {
        const uint16_t lx = r.read_u16();
        const uint16_t ly = r.read_u16();
        const uint8_t llen = r.read_u8();
        if (!r.ok() || lx > 512u || ly > 512u || llen > 48u || !r.require(llen)) return false;
        r.read_bytes(nullptr, llen);
    }
    if (!r.ok() || r.remaining() != 0u) return false;

    // Find matching slot, empty slot, or LRU victim
    size_t target = kTileSlots;
    uint32_t oldest = 0xFFFFFFFFu;
    size_t oldest_idx = 0u;
    for (size_t i = 0u; i < kTileSlots; ++i) {
        if (tiles[i].valid && tiles[i].tx == tx && tiles[i].ty == ty) {
            target = i;
            break;
        }
        if (!tiles[i].valid && target == kTileSlots) {
            target = i;
        }
        if (tiles[i].valid && tiles[i].lru_tick < oldest) {
            oldest = tiles[i].lru_tick;
            oldest_idx = i;
        }
    }
    if (target == kTileSlots) {
        target = oldest_idx;
    }

    tiles[target].tx = tx;
    tiles[target].ty = ty;
    tiles[target].len = static_cast<uint16_t>(len);
    std::memcpy(tiles[target].raw, body, len);
    tiles[target].lru_tick = ++lru_counter;
    tiles[target].valid = true;
    return true;
}

bool MapState::ingest_route_chunk(const uint8_t* body, size_t len) noexcept {
    PointI32 tmp[kRouteMaxVerts];
    uint16_t rid = 0u;
    uint32_t s0_dm = 0u;
    uint16_t cnt = 0u;
    if (!decode_route_chunk(body, len, rid, s0_dm, tmp, static_cast<uint16_t>(kRouteMaxVerts), cnt)) {
        return false;
    }

    const uint16_t cos_q15 = has_hello ? hello.cos_lat0_q15 : 32189u;
    route.route_id = rid;
    route.s0_dm = s0_dm;
    route.count = cnt;

    uint32_t acc_s = s0_dm;
    route.verts[0].x = tmp[0].x;
    route.verts[0].y = tmp[0].y;
    route.verts[0].s_dm = acc_s;

    for (uint16_t i = 1u; i < cnt; ++i) {
        const int32_t dx = tmp[i].x - tmp[i - 1].x;
        const int32_t dy = tmp[i].y - tmp[i - 1].y;
        const uint64_t dist2_q8 = (static_cast<uint64_t>(static_cast<int64_t>(dx) * dx +
                                                        static_cast<int64_t>(dy) * dy)) << 8;
        const uint32_t dist_q4 = isqrt64(dist2_q8);
        acc_s += mercator_units_to_ground_dm(dist_q4, cos_q15);
        route.verts[i].x = tmp[i].x;
        route.verts[i].y = tmp[i].y;
        route.verts[i].s_dm = acc_s;
    }
    route.valid = (cnt > 0u);
    return true;
}

bool RouteRing::sample_at_s(uint32_t s_dm, int32_t& out_x, int32_t& out_y, uint16_t& out_hdg_cdeg) const noexcept {
    if (!valid || count == 0u) return false;
    if (count == 1u || s_dm <= verts[0].s_dm) {
        out_x = verts[0].x;
        out_y = verts[0].y;
        out_hdg_cdeg = (count >= 2u)
            ? atan2_cdeg(verts[1].x - verts[0].x, verts[1].y - verts[0].y)
            : 0u;
        return true;
    }
    if (s_dm >= verts[count - 1u].s_dm) {
        out_x = verts[count - 1u].x;
        out_y = verts[count - 1u].y;
        out_hdg_cdeg = atan2_cdeg(verts[count - 1u].x - verts[count - 2u].x,
                                  verts[count - 1u].y - verts[count - 2u].y);
        return true;
    }

    // Binary search segment containing s_dm
    uint16_t lo = 0u;
    uint16_t hi = static_cast<uint16_t>(count - 1u);
    while (lo + 1u < hi) {
        const uint16_t mid = static_cast<uint16_t>((lo + hi) >> 1);
        if (verts[mid].s_dm <= s_dm) lo = mid;
        else hi = mid;
    }

    const RouteVertex& a = verts[lo];
    const RouteVertex& b = verts[lo + 1u];
    const uint32_t seg_ds = (b.s_dm > a.s_dm) ? (b.s_dm - a.s_dm) : 1u;
    const uint32_t ds = s_dm - a.s_dm;
    // Q12 t in [0..4096] with rounding
    const int32_t t_q12 = static_cast<int32_t>((static_cast<uint64_t>(ds) * 4096ull + (seg_ds >> 1)) / seg_ds);
    const int64_t dx_sum = static_cast<int64_t>(b.x - a.x) * t_q12;
    const int64_t dy_sum = static_cast<int64_t>(b.y - a.y) * t_q12;
    out_x = a.x + static_cast<int32_t>((dx_sum >= 0 ? (dx_sum + 2048) : (dx_sum - 2048)) >> 12);
    out_y = a.y + static_cast<int32_t>((dy_sum >= 0 ? (dy_sum + 2048) : (dy_sum - 2048)) >> 12);
    out_hdg_cdeg = atan2_cdeg(b.x - a.x, b.y - a.y);
    return true;
}

} // namespace motonav
