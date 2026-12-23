#include "dead_reckoning.hpp"
#include "fixed_math.hpp"

namespace motonav {

void DeadReckoning::reset() noexcept {
    initialized_ = false;
    last_tick_ms_ = 0u;
    last_pose_rx_ms_ = 0u;
    disp_x_q4_ = 0;
    disp_y_q4_ = 0;
    err_x_q4_ = 0;
    err_y_q4_ = 0;
    disp_hdg_cdeg_ = 0u;
    view_width_m_ = 135u;
}

SpeedSample DeadReckoning::fused_speed(const MapState& state, uint32_t now_ms) noexcept {
    SpeedSample out{};
    if (state.has_telemetry) {
        const uint32_t can_age = now_ms - state.telemetry_rx_ms;
        if (can_age < 200u) {
            out.cm_s = state.telemetry.can_speed_cmps;
            out.t_ms = state.telemetry_rx_ms;
            out.src = SpeedSample::Src::CAN;
            return out;
        }
    }
    out.cm_s = state.pose.speed_cmps;
    out.t_ms = state.pose_rx_ms;
    out.src = SpeedSample::Src::PHONE;
    return out;
}

void DeadReckoning::on_new_pose(const MapState& state, uint32_t now_ms) noexcept {
    if (!state.has_pose) return;
    const int32_t target_x_q4 = state.pose.x * 16;
    const int32_t target_y_q4 = state.pose.y * 16;

    if (!initialized_) {
        initialized_ = true;
        last_tick_ms_ = now_ms;
        last_pose_rx_ms_ = state.pose_rx_ms;
        disp_x_q4_ = target_x_q4;
        disp_y_q4_ = target_y_q4;
        err_x_q4_ = 0;
        err_y_q4_ = 0;
        disp_hdg_cdeg_ = (state.pose.heading_cdeg < 36000u) ? state.pose.heading_cdeg : 0u;
        return;
    }

    last_pose_rx_ms_ = state.pose_rx_ms;
    const int32_t dx = disp_x_q4_ - target_x_q4;
    const int32_t dy = disp_y_q4_ - target_y_q4;
    // 15 m = 30 units = 480 Q4 units. If offset >= 15m, jump immediately; else blend over tau=250ms.
    const int64_t dist2 = static_cast<int64_t>(dx) * dx + static_cast<int64_t>(dy) * dy;
    if (dist2 >= static_cast<int64_t>(480) * 480) {
        err_x_q4_ = 0;
        err_y_q4_ = 0;
        disp_x_q4_ = target_x_q4;
        disp_y_q4_ = target_y_q4;
    } else {
        err_x_q4_ = dx;
        err_y_q4_ = dy;
    }
}

DisplayPose DeadReckoning::update(const MapState& state, uint32_t now_ms) noexcept {
    DisplayPose out{};
    if (!state.has_pose) return out;

    if (!initialized_ || state.pose_rx_ms != last_pose_rx_ms_) {
        on_new_pose(state, now_ms);
    }

    uint32_t dt_ms = now_ms - last_tick_ms_;
    if (dt_ms > 250u) dt_ms = 250u;
    last_tick_ms_ = now_ms;

    const uint32_t age_ms = now_ms - state.pose_rx_ms;
    const bool gps_flag = (state.pose.flags & FLAG_GPS_OK) != 0u;
    const bool snapped_flag = (state.pose.flags & FLAG_SNAPPED) != 0u;
    const bool off_route_flag = (state.pose.flags & FLAG_OFF_ROUTE) != 0u;
    const bool has_route_flag = (state.pose.flags & FLAG_HAS_ROUTE) != 0u;
    const bool stopped_flag = (state.pose.flags & FLAG_STOPPED) != 0u;

    out.valid = true;
    out.gps_ok = gps_flag;
    out.snapped = snapped_flag;
    out.off_route = off_route_flag;
    out.stopped = stopped_flag;
    const uint32_t stale_ms = (stopped_flag && gps_flag) ? 20000u : 3500u;
    const uint32_t lost_ms = (stopped_flag && gps_flag) ? 45000u : 5000u;
    out.is_stale = (age_ms > stale_ms);
    out.gps_lost = (age_ms > lost_ms) || !gps_flag;

    const SpeedSample spd = fused_speed(state, now_ms);
    out.speed_cmps = (stopped_flag || (out.gps_lost && spd.src == SpeedSample::Src::PHONE)) ? 0u : spd.cm_s;

    // Dead-reckoning capped at 1.0s from latest fix, disabled when stopped or GPS lost
    uint32_t dr_dt_ms = (age_ms <= 1000u) ? age_ms : 1000u;
    if (stopped_flag || out.gps_lost) {
        dr_dt_ms = 0u;
    }

    const uint16_t cos_lat_q15 = (state.has_hello && state.hello.cos_lat0_q15 > 0u) ? state.hello.cos_lat0_q15 : 32189u;
    int32_t target_x_q4 = disp_x_q4_;
    int32_t target_y_q4 = disp_y_q4_;
    uint16_t target_hdg = (state.pose.heading_cdeg < 36000u) ? state.pose.heading_cdeg : disp_hdg_cdeg_;
    uint32_t s_cur_dm = state.pose.s_dm;

    if (!out.gps_lost) {
        target_x_q4 = state.pose.x * 16;
        target_y_q4 = state.pose.y * 16;

        if (snapped_flag && has_route_flag && state.route.valid && state.pose.s_dm != 0xFFFFFFFFu) {
            // Advance s along the route polyline (cm/s * ms / 10000 = dm)
            const uint32_t ds_dm = (static_cast<uint32_t>(out.speed_cmps) * dr_dt_ms) / 10000u;
            s_cur_dm = state.pose.s_dm + ds_dm;

            int32_t rx = state.pose.x;
            int32_t ry = state.pose.y;
            uint16_t rhdg = target_hdg;
            if (state.route.sample_at_s(s_cur_dm, rx, ry, rhdg)) {
                target_x_q4 = rx * 16;
                target_y_q4 = ry * 16;
                if (!stopped_flag && ds_dm > 0u) {
                    target_hdg = rhdg;
                }
            }
        } else if (dr_dt_ms > 0u && out.speed_cmps > 0u && target_hdg < 36000u) {
            // Linear extrapolation when unsnapped/off-route
            const uint64_t dist_ground_q4 = (static_cast<uint64_t>(out.speed_cmps) * dr_dt_ms * 32ull) / 100000ull;
            const int32_t dist_merc_q4 = static_cast<int32_t>((dist_ground_q4 * 32768ull) / cos_lat_q15);
            target_x_q4 += (dist_merc_q4 * sin_q15(target_hdg)) >> 15;
            target_y_q4 += (dist_merc_q4 * cos_q15(target_hdg)) >> 15;
        }
    } else {
        err_x_q4_ = 0;
        err_y_q4_ = 0;
    }

    // Smooth decay of position error (tau = 250ms => alpha ~= dt / (250 + dt))
    if (err_x_q4_ != 0 || err_y_q4_ != 0) {
        const int32_t keep_q8 = (dt_ms >= 250u) ? 94 : static_cast<int32_t>((250u * 256u) / (250u + dt_ms));
        err_x_q4_ = (err_x_q4_ * keep_q8) >> 8;
        err_y_q4_ = (err_y_q4_ * keep_q8) >> 8;
        if (abs_i32(err_x_q4_) <= 1) err_x_q4_ = 0;
        if (abs_i32(err_y_q4_) <= 1) err_y_q4_ = 0;
    }

    disp_x_q4_ = target_x_q4 + err_x_q4_;
    disp_y_q4_ = target_y_q4 + err_y_q4_;

    // Rate-limited heading smoothing (<= 90 deg/s = 9000 cdeg/s)
    if (dt_ms > 0u && !stopped_flag && !out.gps_lost) {
        const int32_t diff = angle_diff_cdeg(target_hdg, disp_hdg_cdeg_);
        const int32_t max_step = static_cast<int32_t>((9000u * dt_ms) / 1000u);
        int32_t step = (diff * static_cast<int32_t>(dt_ms)) / 250;
        if (step == 0 && diff != 0) step = (diff > 0) ? 1 : -1;
        step = clamp_i32(step, -max_step, max_step);
        if (abs_i32(step) > abs_i32(diff)) step = diff;
        disp_hdg_cdeg_ = wrap_cdeg(static_cast<int32_t>(disp_hdg_cdeg_) + step);
    }

    out.x_q4 = disp_x_q4_;
    out.y_q4 = disp_y_q4_;
    out.heading_cdeg = disp_hdg_cdeg_;
    out.s_cur_dm = s_cur_dm;

    // Live 30 FPS dist_to_turn calculation on ESP
    if (has_route_flag && state.has_maneuver &&
        (!state.route.valid || state.maneuver.route_id == state.route.route_id) &&
        s_cur_dm != 0xFFFFFFFFu) {
        const uint32_t rem_dm = (state.maneuver.s_turn_dm > s_cur_dm) ? (state.maneuver.s_turn_dm - s_cur_dm) : 0u;
        out.dist_to_turn_m = (rem_dm + 5u) / 10u;
    }

    // Auto-zoom: clamp(110 + 3 * v_kmh, 115, 220); near a turn, wide enough to show it
    // Manual zoom levels: 1=60m, 2=85m, 3=115m, 4=155m, 5=210m, 6=300m
    static constexpr uint16_t kZoomTable[7] = {135u, 60u, 85u, 115u, 155u, 210u, 300u};
    uint16_t target_zoom = 135u;
    if (state.view_cfg.zoom_mode >= 1u && state.view_cfg.zoom_mode <= 6u) {
        target_zoom = kZoomTable[state.view_cfg.zoom_mode];
    } else {
        const int32_t v_kmh = (static_cast<int32_t>(out.speed_cmps) * 36) / 1000;
        target_zoom = static_cast<uint16_t>(clamp_i32(110 + 3 * v_kmh, 115, 220));
        if (out.dist_to_turn_m < 150u) {
            target_zoom = static_cast<uint16_t>(clamp_i32(2 * static_cast<int32_t>(out.dist_to_turn_m) + 10, 115, 220));
        }
    }

    if (view_width_m_ < target_zoom) {
        const uint16_t d = target_zoom - view_width_m_;
        view_width_m_ += (d > 10u) ? 10u : d;
    } else if (view_width_m_ > target_zoom) {
        const uint16_t d = view_width_m_ - target_zoom;
        view_width_m_ -= (d > 10u) ? 10u : d;
    }
    out.view_width_m = view_width_m_;

    return out;
}

} // namespace motonav
