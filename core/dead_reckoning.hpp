#pragma once
#include <cstdint>

#include "map_state.hpp"

namespace motonav {

struct SpeedSample {
    enum class Src : uint8_t { PHONE = 0u, CAN = 1u };
    uint16_t cm_s = 0u;
    uint32_t t_ms = 0u;
    Src src = Src::PHONE;
};

static constexpr uint32_t kDistUnknown = 0xFFFFFFFFu;

struct DisplayPose {
    int32_t x_q4 = 0;         // Mercator 0.5m units * 16 (Q4) for smooth sub-pixel pan
    int32_t y_q4 = 0;
    uint16_t heading_cdeg = 0u;
    uint16_t speed_cmps = 0u;
    uint32_t s_cur_dm = 0xFFFFFFFFu;
    uint32_t dist_to_turn_m = kDistUnknown;
    uint16_t view_width_m = 135u;
    bool valid = false;
    bool gps_ok = false;
    bool snapped = false;
    bool off_route = false;
    bool stopped = false;
    bool is_stale = false;    // > 2s since last pose
    bool gps_lost = false;    // > 5s since last pose or gps_ok=0
};

class DeadReckoning {
public:
    void reset() noexcept;

    // Select CAN speed if < 200ms old, else phone pose speed
    static SpeedSample fused_speed(const MapState& state, uint32_t now_ms) noexcept;

    // Call whenever a new 0x02 POSE arrives so position error blends smoothly (tau = 250ms)
    void on_new_pose(const MapState& state, uint32_t now_ms) noexcept;

    // Call at ~30 FPS to advance DR along route, clamp heading rate <= 90 deg/s, and count dist_to_turn
    DisplayPose update(const MapState& state, uint32_t now_ms) noexcept;

private:
    bool initialized_ = false;
    uint32_t last_tick_ms_ = 0u;
    uint32_t last_pose_rx_ms_ = 0u;
    int32_t disp_x_q4_ = 0;
    int32_t disp_y_q4_ = 0;
    int32_t err_x_q4_ = 0;
    int32_t err_y_q4_ = 0;
    uint16_t disp_hdg_cdeg_ = 0u;
    uint16_t view_width_m_ = 135u;
};

} // namespace motonav
