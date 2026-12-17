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
    lane_rx_ms = 0u;
    traffic_sign = TrafficSignMsg{};
    has_traffic_sign = false;
    sign_rx_ms = 0u;
    maneuver_rx_ms = 0u;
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
    last_center_tx = 0;
    last_center_ty = 0;
    has_center_tile = false;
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

    // Find matching slot, empty slot, or evict Chebyshev-farthest tile from camera center
    size_t target = kTileSlots;
    int32_t max_dist = -1;
    uint32_t oldest = 0xFFFFFFFFu;
    size_t victim_idx = 0u;
    for (size_t i = 0u; i < kTileSlots; ++i) {
        if (tiles[i].valid && tiles[i].tx == tx && tiles[i].ty == ty) {
            target = i;
            break;
        }
        if (!tiles[i].valid && target == kTileSlots) {
            target = i;
        }
        if (tiles[i].valid) {
            int32_t cheb = 0;
            if (has_center_tile) {
                const int64_t adx = static_cast<int64_t>(tiles[i].tx) - last_center_tx;
                const int64_t ady = static_cast<int64_t>(tiles[i].ty) - last_center_ty;
                const int64_t ux = (adx < 0) ? -adx : adx;
                const int64_t uy = (ady < 0) ? -ady : ady;
                const int64_t m = (ux > uy) ? ux : uy;
                cheb = (m > 0x7FFFFFFFLL) ? 0x7FFFFFFF : static_cast<int32_t>(m);
            }
            if (cheb > max_dist || (cheb == max_dist && tiles[i].lru_tick < oldest)) {
                max_dist = cheb;
                oldest = tiles[i].lru_tick;
                victim_idx = i;
            }
        }
    }
    if (target == kTileSlots) {
        target = victim_idx;
    }

    tiles[target].tx = tx;
    tiles[target].ty = ty;
    tiles[target].len = static_cast<uint16_t>(len);
    std::memcpy(tiles[target].raw, body, len);
    tiles[target].lru_tick = ++lru_counter;
    tiles[target].valid = true;
    return true;
}

void MapState::recompute_route_s() noexcept {
    if (!route.valid || route.count == 0u) return;
    const uint16_t cos_q15 = (has_hello && hello.cos_lat0_q15 > 0u) ? hello.cos_lat0_q15 : 32189u;
    uint32_t acc_s = route.s0_dm;
    route.verts[0].s_dm = acc_s;
    for (uint16_t i = 1u; i < route.count; ++i) {
        const int32_t dx = route.verts[i].x - route.verts[i - 1u].x;
        const int32_t dy = route.verts[i].y - route.verts[i - 1u].y;
        const uint64_t dist2_q8 = (static_cast<uint64_t>(static_cast<int64_t>(dx) * dx +
                                                        static_cast<int64_t>(dy) * dy)) << 8;
        const uint32_t dist_q4 = isqrt64(dist2_q8);
        acc_s += mercator_units_to_ground_dm(dist_q4, cos_q15);
        route.verts[i].s_dm = acc_s;
    }
}

bool MapState::ingest_route_chunk(const uint8_t* body, size_t len) noexcept {
    // Pass 1: validate whole ROUTE_CHUNK without mutating live route or allocating 6 KiB on stack
    uint16_t rid = 0u;
    uint32_t s0_dm = 0u;
    uint16_t cnt = 0u;
    if (!decode_route_chunk(body, len, rid, s0_dm, nullptr, static_cast<uint16_t>(kRouteMaxVerts), cnt)) {
        return false;
    }
    if (len < 16u) return false;
    ByteReader r(body, len);
    (void)r.read_u16();
    (void)r.read_u32();
    const int32_t x0 = r.read_i32();
    const int32_t y0 = r.read_i32();
    (void)r.read_u16();
    route.route_id = rid;
    route.s0_dm = s0_dm;
    route.count = cnt;
    route.verts[0].x = x0;
    route.verts[0].y = y0;
    int32_t cx = x0;
    int32_t cy = y0;
    for (uint16_t i = 1u; i < cnt; ++i) {
        const uint8_t first = r.read_u8();
        if (first == 0x80u) {
            cx = x0 + static_cast<int32_t>(r.read_i16());
            cy = y0 + static_cast<int32_t>(r.read_i16());
        } else {
            cx += static_cast<int32_t>(static_cast<int8_t>(first));
            cy += static_cast<int32_t>(r.read_i8());
        }
        route.verts[i].x = cx;
        route.verts[i].y = cy;
    }
    route.valid = (cnt > 0u);
    recompute_route_s();
    return true;
}

bool RouteRing::sample_at_s(uint32_t s_dm, int32_t& out_x, int32_t& out_y, uint16_t& out_hdg_cdeg) const noexcept {
    if (!valid || count == 0u) return false;
    // Reject samples outside current sliding window (+15 m grace) so DR falls back to live POSE
    if (s_dm + 150u < verts[0].s_dm || s_dm > verts[count - 1u].s_dm + 150u) {
        return false;
    }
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
    // Q12 t in [0..4096] with symmetric rounding for positive and negative deltas
    const int32_t t_q12 = static_cast<int32_t>((static_cast<uint64_t>(ds) * 4096ull + (seg_ds >> 1)) / seg_ds);
    const int64_t dx_sum = static_cast<int64_t>(b.x - a.x) * t_q12;
    const int64_t dy_sum = static_cast<int64_t>(b.y - a.y) * t_q12;
    const int32_t dx_q0 = (dx_sum >= 0) ? static_cast<int32_t>((dx_sum + 2048) >> 12)
                                        : -static_cast<int32_t>(((-dx_sum) + 2048) >> 12);
    const int32_t dy_q0 = (dy_sum >= 0) ? static_cast<int32_t>((dy_sum + 2048) >> 12)
                                        : -static_cast<int32_t>(((-dy_sum) + 2048) >> 12);
    out_x = a.x + dx_q0;
    out_y = a.y + dy_q0;
    out_hdg_cdeg = atan2_cdeg(b.x - a.x, b.y - a.y);
    return true;
}

} // namespace motonav
