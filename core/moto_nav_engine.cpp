#include "moto_nav_engine.hpp"
#include "fixed_math.hpp"

#include <cstring>

namespace motonav {

void MotoNavEngine::init(uint8_t hw_kind, uint16_t w, uint16_t h, uint16_t caps, uint32_t cache_epoch) noexcept {
    hw_kind_ = hw_kind;
    screen_w_ = w;
    screen_h_ = h;
    caps_ = caps;
    current_ms_ = 0u;
    last_rx_ms_ = 0u;
    tx_seq_ = 0u;
    tx_head_ = 0u;
    tx_tail_ = 0u;
    rx_msgs_ok_ = 0u;
    rx_msgs_err_ = 0u;
    ota_requested_ = false;

    rx_ring_.reset();
    parser_.reset();
    state_.reset(cache_epoch);
    dr_.reset();
}

void MotoNavEngine::reset_link() noexcept {
    tx_head_ = 0u;
    tx_tail_ = 0u;
    last_rx_ms_ = 0u;
    rx_ring_.reset();
    parser_.reset();
    state_.has_maneuver = false;
    state_.has_lane_info = false;
    state_.lane_rx_ms = 0u;
    state_.has_traffic_sign = false;
    state_.sign_rx_ms = 0u;
    state_.maneuver_rx_ms = 0u;
    state_.route.valid = false;
    state_.route.count = 0u;
    state_.pan_x_u = 0;
    state_.pan_y_u = 0;
}

void MotoNavEngine::on_message_thunk(const ParsedMessage& msg, void* ctx) noexcept {
    if (ctx) {
        static_cast<MotoNavEngine*>(ctx)->on_message(msg);
    }
}

void MotoNavEngine::push_tx_bytes(const uint8_t* data, size_t len) noexcept {
    for (size_t i = 0u; i < len; ++i) {
        const size_t next = (tx_head_ + 1u) & (sizeof(tx_buf_) - 1u);
        if (next == tx_tail_) break; // full
        tx_buf_[tx_head_] = data[i];
        tx_head_ = next;
    }
}

size_t MotoNavEngine::pop_tx_bytes(uint8_t* out, size_t max_len) noexcept {
    if (!out || max_len == 0u) return 0u;
    size_t n = 0u;
    while (n < max_len && tx_tail_ != tx_head_) {
        out[n++] = tx_buf_[tx_tail_];
        tx_tail_ = (tx_tail_ + 1u) & (sizeof(tx_buf_) - 1u);
    }
    return n;
}

void MotoNavEngine::queue_status() noexcept {
    StatusMsg st{};
    st.proto_ver = kProtoVersion;
    st.hw = hw_kind_;
    st.w = screen_w_;
    st.h = screen_h_;
    st.caps = caps_;
    st.tile_slots = static_cast<uint8_t>(kTileSlots);
    st.tile_slot_bytes = static_cast<uint16_t>(kTileSlotBytes);
    st.route_cap = static_cast<uint16_t>(kRouteMaxVerts);
    st.cache_epoch = state_.cache_epoch;

    uint8_t body[32];
    uint8_t framed[64];
    const size_t blen = encode_status(st, body, sizeof(body));
    const size_t flen = encode_frames(static_cast<uint8_t>(MsgType::STATUS), tx_seq_++, body, blen, framed, sizeof(framed));
    if (flen > 0u) push_tx_bytes(framed, flen);
}

void MotoNavEngine::queue_ack(uint8_t type, uint8_t seq, uint8_t status) noexcept {
    AckMsg ack{};
    ack.type = type;
    ack.seq = seq;
    ack.status = status;
    uint8_t body[8];
    uint8_t framed[16];
    const size_t blen = encode_ack(ack, body, sizeof(body));
    const size_t flen = encode_frames(static_cast<uint8_t>(MsgType::ACK), tx_seq_++, body, blen, framed, sizeof(framed));
    if (flen > 0u) push_tx_bytes(framed, flen);
}

void MotoNavEngine::on_message(const ParsedMessage& msg) noexcept {
    if (msg.status != ACK_OK) {
        ++rx_msgs_err_;
        if (msg.type == static_cast<uint8_t>(MsgType::ROUTE_CHUNK) ||
            msg.type == static_cast<uint8_t>(MsgType::TILE) ||
            msg.type == static_cast<uint8_t>(MsgType::HELLO)) {
            queue_ack(msg.type, msg.seq, msg.status);
        }
        return;
    }

    switch (static_cast<MsgType>(msg.type)) {
        case MsgType::HELLO: {
            HelloMsg m{};
            if (decode_hello(msg.body, msg.body_len, m)) {
                state_.hello = m;
                state_.has_hello = true;
                state_.recompute_route_s();
                ++rx_msgs_ok_;
                queue_ack(msg.type, msg.seq, ACK_OK);
                queue_status();
            } else {
                ++rx_msgs_err_;
                queue_ack(msg.type, msg.seq, ACK_BAD);
            }
            break;
        }
        case MsgType::MANEUVER: {
            ManeuverMsg m{};
            if (decode_maneuver(msg.body, msg.body_len, m)) {
                state_.maneuver = m;
                state_.has_maneuver = (m.type != MAN_NONE); // phone sends MAN_NONE when the ride is ended
                state_.maneuver_rx_ms = current_ms_;
                ++rx_msgs_ok_;
            } else {
                ++rx_msgs_err_;
            }
            break;
        }
        case MsgType::POSE: {
            PoseMsg m{};
            if (decode_pose(msg.body, msg.body_len, m)) {
                state_.pose = m;
                state_.has_pose = true;
                state_.pose_rx_ms = current_ms_;
                state_.last_center_tx = floor_div_512(m.x + state_.pan_x_u);
                state_.last_center_ty = floor_div_512(m.y + state_.pan_y_u);
                state_.has_center_tile = true;
                dr_.on_new_pose(state_, current_ms_);
                ++rx_msgs_ok_;
            } else {
                ++rx_msgs_err_;
            }
            break;
        }
        case MsgType::ROUTE_CHUNK: {
            if (state_.ingest_route_chunk(msg.body, msg.body_len)) {
                ++rx_msgs_ok_;
                queue_ack(msg.type, msg.seq, ACK_OK);
            } else {
                ++rx_msgs_err_;
                queue_ack(msg.type, msg.seq, ACK_BAD);
            }
            break;
        }
        case MsgType::TILE: {
            if (state_.ingest_tile(msg.body, msg.body_len)) {
                ++rx_msgs_ok_;
                queue_ack(msg.type, msg.seq, ACK_OK);
            } else {
                ++rx_msgs_err_;
                queue_ack(msg.type, msg.seq, ACK_BAD);
            }
            break;
        }
        case MsgType::TRIP_CLOCK: {
            TripClockMsg m{};
            if (decode_trip_clock(msg.body, msg.body_len, m)) {
                const uint8_t prev_mode = state_.has_trip ? state_.trip.screen_mode : 1u;
                state_.trip = m;
                if (m.screen_mode == 0xFEu) {
                    ota_requested_ = true;
                    state_.trip.screen_mode = prev_mode;
                } else if (m.screen_mode == 0xFFu) {
                    state_.trip.screen_mode = prev_mode;
                }
                state_.has_trip = true;
                state_.trip_rx_ms = current_ms_;
                ++rx_msgs_ok_;
            } else {
                ++rx_msgs_err_;
            }
            break;
        }
        case MsgType::VIEW_CFG: {
            ViewCfgMsg m{};
            if (decode_view_cfg(msg.body, msg.body_len, m)) {
                state_.view_cfg = m;
                state_.north_up = (m.rotation & 0x01u) != 0u;
                ++rx_msgs_ok_;
            } else {
                ++rx_msgs_err_;
            }
            break;
        }
        case MsgType::TRAFFIC_SIGN: {
            TrafficSignMsg m{};
            if (decode_traffic_sign(msg.body, msg.body_len, m)) {
                state_.traffic_sign = m;
                state_.has_traffic_sign = (m.speed_limit_kmh > 0u || m.alert_count > 0u);
                state_.sign_rx_ms = current_ms_;
                ++rx_msgs_ok_;
            } else {
                ++rx_msgs_err_;
            }
            break;
        }
        case MsgType::LANE_INFO: {
            LaneInfoMsg m{};
            if (decode_lane_info(msg.body, msg.body_len, m)) {
                state_.lane_info = m;
                state_.has_lane_info = (m.count > 0u);
                state_.lane_rx_ms = current_ms_;
                ++rx_msgs_ok_;
            } else {
                ++rx_msgs_err_;
            }
            break;
        }
        case MsgType::TELEMETRY: {
            TelemetryMsg m{};
            if (decode_telemetry(msg.body, msg.body_len, m)) {
                state_.telemetry = m;
                state_.has_telemetry = true;
                state_.telemetry_rx_ms = current_ms_;
                ++rx_msgs_ok_;
            } else {
                ++rx_msgs_err_;
            }
            break;
        }
        default:
            ++rx_msgs_err_;
            break;
    }
}

void MotoNavEngine::process_rx(uint32_t now_ms) noexcept {
    current_ms_ = now_ms;
    uint8_t chunk[256];
    for (;;) {
        const size_t n = rx_ring_.pop(chunk, sizeof(chunk));
        if (n == 0u) break;
        if (now_ms - last_rx_ms_ > 300u) parser_.reset();
        last_rx_ms_ = now_ms;
        parser_.feed(chunk, n, &MotoNavEngine::on_message_thunk, this);
    }
}

const FrameScene& MotoNavEngine::tick_and_prepare(uint32_t now_ms) noexcept {
    current_ms_ = now_ms;
    last_pose_ = dr_.update(state_, now_ms);
    // Phone gone for long: an old map with an old speed is worse than saying so
    const uint32_t sig_lost_ms = (last_pose_.stopped && last_pose_.gps_ok) ? 90000u : 30000u;
    const bool signal_lost = state_.has_pose && (now_ms - state_.pose_rx_ms > sig_lost_ms);
    if (signal_lost) last_pose_.valid = false;
    if (last_pose_.valid) {
        const int32_t cam_x_u = (last_pose_.x_q4 >> 4) + state_.pan_x_u;
        const int32_t cam_y_u = (last_pose_.y_q4 >> 4) + state_.pan_y_u;
        state_.last_center_tx = floor_div_512(cam_x_u);
        state_.last_center_ty = floor_div_512(cam_y_u);
        state_.has_center_tile = true;
    }
    // Expire dynamic lane/sign overlays after 15s without fresh phone packet or on GPS loss
    if (last_pose_.gps_lost) {
        state_.has_lane_info = false;
        state_.has_traffic_sign = false;
    } else {
        if (state_.has_lane_info && state_.lane_rx_ms != 0u && (now_ms - state_.lane_rx_ms > 15000u)) {
            state_.has_lane_info = false;
        }
        if (state_.has_traffic_sign && state_.sign_rx_ms != 0u && (now_ms - state_.sign_rx_ms > 15000u)) {
            state_.has_traffic_sign = false;
        }
    }
    renderer_.prepare_frame(state_, last_pose_, screen_w_, screen_h_, scene_);
    scene_.blink_phase = ((now_ms / 400u) & 1u) != 0u;
    scene_.signal_lost = signal_lost;
    // The phone only sends the time while positions arrive, so the display keeps counting on its own
    scene_.clock_min = (state_.has_trip && state_.trip.now_min < 1440u)
        ? static_cast<uint16_t>((state_.trip.now_min + (now_ms - state_.trip_rx_ms) / 60000u) % 1440u)
        : static_cast<uint16_t>(65535u);
    return scene_;
}

namespace {
constexpr uint16_t kManualZoomMeters[7] = {135u, 60u, 85u, 115u, 155u, 210u, 300u};
}

void MotoNavEngine::zoom_in() noexcept {
    uint8_t& zm = state_.view_cfg.zoom_mode;
    if (zm == 0u) {
        const uint16_t cur = (last_pose_.view_width_m > 0u) ? last_pose_.view_width_m : 135u;
        uint8_t pick = 1u;
        for (uint8_t i = 6u; i >= 1u; --i) {
            if (kManualZoomMeters[i] < cur) { pick = i; break; }
            if (i == 1u) break;
        }
        zm = pick;
    } else if (zm > 1u) {
        --zm;
    }
}

void MotoNavEngine::zoom_out() noexcept {
    uint8_t& zm = state_.view_cfg.zoom_mode;
    if (zm == 0u) {
        const uint16_t cur = (last_pose_.view_width_m > 0u) ? last_pose_.view_width_m : 135u;
        uint8_t pick = 6u;
        for (uint8_t i = 1u; i <= 6u; ++i) {
            if (kManualZoomMeters[i] > cur) { pick = i; break; }
        }
        zm = pick;
    } else if (zm < 6u) {
        ++zm;
    }
}

void MotoNavEngine::set_auto_zoom() noexcept {
    state_.view_cfg.zoom_mode = 0u;
}

void MotoNavEngine::toggle_north_up() noexcept {
    state_.north_up = !state_.north_up;
}

void MotoNavEngine::pan_screen(int32_t right_m, int32_t up_m) noexcept {
    const uint16_t cos_lat_q15 = state_.has_hello ? state_.hello.cos_lat0_q15 : 32189u;
    const int32_t rot_cdeg = state_.north_up ? 0 : static_cast<int32_t>(last_pose_.heading_cdeg);
    const int32_t ch = cos_q15(rot_cdeg);
    const int32_t sh = sin_q15(rot_cdeg);
    // 1 ground m = 2 / cos_lat0 units -> Q0 units = m * 65536 / cos_lat_q15
    const int32_t rx_u = static_cast<int32_t>((static_cast<int64_t>(right_m) * 65536) / cos_lat_q15);
    const int32_t ry_u = static_cast<int32_t>((static_cast<int64_t>(up_m) * 65536) / cos_lat_q15);
    // Inverse of camera rotation:
    // dx =  rx*cos(h) + ry*sin(h)
    // dy = -rx*sin(h) + ry*cos(h)
    const int32_t dx_u = static_cast<int32_t>((static_cast<int64_t>(rx_u) * ch + static_cast<int64_t>(ry_u) * sh) >> 15);
    const int32_t dy_u = static_cast<int32_t>((-static_cast<int64_t>(rx_u) * sh + static_cast<int64_t>(ry_u) * ch) >> 15);
    state_.pan_x_u = clamp_i32(state_.pan_x_u + dx_u, -1000, 1000);
    state_.pan_y_u = clamp_i32(state_.pan_y_u + dy_u, -1000, 1000);
}

void MotoNavEngine::recenter() noexcept {
    state_.pan_x_u = 0;
    state_.pan_y_u = 0;
}

void MotoNavEngine::toggle_theme() noexcept {
    state_.view_cfg.theme = (state_.view_cfg.theme == 0u) ? 1u : 0u;
}

void MotoNavEngine::cycle_screen_mode() noexcept {
    state_.has_trip = true;
    state_.trip.screen_mode = static_cast<uint8_t>((state_.trip.screen_mode + 1u) % 4u);
}

void MotoNavEngine::set_lane_info(const LaneInfoMsg& m) noexcept {
    state_.lane_info = m;
    state_.has_lane_info = (m.count > 0u && m.count <= 8u);
}

void MotoNavEngine::set_traffic_sign(const TrafficSignMsg& m) noexcept {
    state_.traffic_sign = m;
    state_.has_traffic_sign = (m.speed_limit_kmh > 0u || m.alert_count > 0u);
}

bool MotoNavEngine::consume_ota_request() noexcept {
    const bool req = ota_requested_;
    ota_requested_ = false;
    return req;
}

} // namespace motonav
