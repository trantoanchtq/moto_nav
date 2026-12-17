#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "../protocol/protocol_v2.hpp"
#include "profile.hpp"

namespace motonav {

// Lock-free SPSC byte ring buffer (8 KiB).
// Producer (BLE/TCP/CAN callback) pushes bytes; Consumer (render task) drains bytes.
template <size_t Cap>
class SpscByteRing {
public:
    static_assert((Cap & (Cap - 1u)) == 0u, "SpscByteRing capacity must be power of two");

    void reset() noexcept {
        head_.store(0u, std::memory_order_relaxed);
        tail_.store(0u, std::memory_order_relaxed);
        dropped_.store(0u, std::memory_order_relaxed);
    }

    // Whole-buffer push prevents splitting a caller's frame mid-write on full ring
    size_t push(const uint8_t* data, size_t len) noexcept {
        if (!data || len == 0u) return 0u;
        const uint32_t h = head_.load(std::memory_order_relaxed);
        const uint32_t t = tail_.load(std::memory_order_acquire);
        const size_t used = static_cast<size_t>(h - t);
        const size_t avail = Cap - used;
        if (len > avail) {
            dropped_.fetch_add(static_cast<uint32_t>(len), std::memory_order_relaxed);
            return 0u;
        }
        const size_t n = len;
        const size_t idx = static_cast<size_t>(h) & (Cap - 1u);
        const size_t first = (n <= Cap - idx) ? n : (Cap - idx);
        std::memcpy(buf_ + idx, data, first);
        if (n > first) {
            std::memcpy(buf_, data + first, n - first);
        }
        head_.store(h + static_cast<uint32_t>(n), std::memory_order_release);
        return n;
    }

    size_t pop(uint8_t* dst, size_t max_len) noexcept {
        if (!dst || max_len == 0u) return 0u;
        const uint32_t t = tail_.load(std::memory_order_relaxed);
        const uint32_t h = head_.load(std::memory_order_acquire);
        const size_t avail = static_cast<size_t>(h - t);
        const size_t n = (avail <= max_len) ? avail : max_len;
        if (n == 0u) return 0u;

        const size_t idx = static_cast<size_t>(t) & (Cap - 1u);
        const size_t first = (n <= Cap - idx) ? n : (Cap - idx);
        std::memcpy(dst, buf_ + idx, first);
        if (n > first) {
            std::memcpy(dst + first, buf_, n - first);
        }
        tail_.store(t + static_cast<uint32_t>(n), std::memory_order_release);
        return n;
    }

    size_t available() const noexcept {
        const uint32_t h = head_.load(std::memory_order_acquire);
        const uint32_t t = tail_.load(std::memory_order_acquire);
        return static_cast<size_t>(h - t);
    }

    uint32_t dropped_bytes() const noexcept {
        return dropped_.load(std::memory_order_relaxed);
    }

private:
    uint8_t buf_[Cap] = {};
    std::atomic<uint32_t> head_{0u};
    std::atomic<uint32_t> tail_{0u};
    std::atomic<uint32_t> dropped_{0u};
};

struct TileSlot {
    bool valid = false;
    int32_t tx = 0;
    int32_t ty = 0;
    uint32_t lru_tick = 0u;
    uint16_t len = 0u;
    uint8_t raw[kTileSlotBytes] = {};
};

struct RouteVertex {
    int32_t x;
    int32_t y;
    uint32_t s_dm;
};
static_assert(sizeof(RouteVertex) == 12u, "RouteVertex must be 12 bytes");

struct RouteRing {
    bool valid = false;
    uint16_t route_id = 0u;
    uint32_t s0_dm = 0u;
    uint16_t count = 0u;
    RouteVertex verts[kRouteMaxVerts] = {};

    // Interpolate (x, y) and tangent heading_cdeg at route progress s_dm
    bool sample_at_s(uint32_t s_dm, int32_t& out_x, int32_t& out_y, uint16_t& out_hdg_cdeg) const noexcept;
};

struct MapState {
    HelloMsg hello{};
    bool has_hello = false;

    ManeuverMsg maneuver{};
    bool has_maneuver = false;

    PoseMsg pose{};
    bool has_pose = false;
    uint32_t pose_rx_ms = 0u;

    TripClockMsg trip{};
    bool has_trip = false;
    uint32_t trip_rx_ms = 0u;

    ViewCfgMsg view_cfg{};

    LaneInfoMsg lane_info{};
    bool has_lane_info = false;
    uint32_t lane_rx_ms = 0u;

    TrafficSignMsg traffic_sign{};
    bool has_traffic_sign = false;
    uint32_t sign_rx_ms = 0u;
    uint32_t maneuver_rx_ms = 0u;

    TelemetryMsg telemetry{};
    bool has_telemetry = false;
    uint32_t telemetry_rx_ms = 0u;

    // Local hardware-button display overrides (not transmitted over BLE)
    bool north_up = false;
    int32_t pan_x_u = 0;
    int32_t pan_y_u = 0;

    RouteRing route{};

    TileSlot tiles[kTileSlots] = {};
    int32_t last_center_tx = 0;
    int32_t last_center_ty = 0;
    bool has_center_tile = false;
    uint32_t lru_counter = 0u;
    uint32_t cache_epoch = 1u;

    void reset(uint32_t epoch) noexcept;
    const TileSlot* find_tile(int32_t tx, int32_t ty) const noexcept;
    bool ingest_tile(const uint8_t* body, size_t len) noexcept;
    bool ingest_route_chunk(const uint8_t* body, size_t len) noexcept;
    void recompute_route_s() noexcept;
};

// Returns false when alert has been passed by > 15m (s_cur > s_alert + 150dm) -> auto-hide
inline bool eval_traffic_alert_dist(const TrafficSignAlert& a, uint32_t s_cur_dm, uint16_t& out_dist_m) noexcept {
    if (a.sign_type == 0u || a.sign_type > SIGN_HAZARD_BUMP) return false;
    if (s_cur_dm != 0xFFFFFFFFu && a.s_alert_dm != 0xFFFFFFFFu) {
        if (s_cur_dm > a.s_alert_dm + 150u) return false;
        const uint32_t rem_dm = (a.s_alert_dm > s_cur_dm) ? (a.s_alert_dm - s_cur_dm) : 0u;
        out_dist_m = static_cast<uint16_t>((rem_dm + 5u) / 10u);
        return (out_dist_m <= 450u);
    }
    out_dist_m = a.dist_m;
    return (a.dist_m <= 400u);
}

inline bool is_traffic_overspeed(const TrafficSignMsg& ts, uint16_t speed_cmps) noexcept {
    if (ts.speed_limit_kmh == 0u) return false;
    const uint32_t speed_kmh = (static_cast<uint32_t>(speed_cmps) * 36u + 500u) / 1000u;
    return (speed_kmh > static_cast<uint32_t>(ts.speed_limit_kmh) + 3u) ||
           ((ts.limit_flags & SIGN_LIMIT_OVERSPEED) != 0u);
}

} // namespace motonav
