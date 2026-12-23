#pragma once
#include <cstddef>
#include <cstdint>

#include "../protocol/protocol_v2.hpp"
#include "band_renderer.hpp"
#include "dead_reckoning.hpp"
#include "map_state.hpp"
#include "profile.hpp"

namespace motonav {

class MotoNavEngine {
public:
    void init(uint8_t hw_kind, uint16_t w, uint16_t h, uint16_t caps, uint32_t cache_epoch) noexcept;
    void reset_link() noexcept;

    // Producer side (BLE/TCP/CAN ISR or callback): lock-free push into SPSC 8 KiB ring
    size_t ingest_rx_bytes(const uint8_t* data, size_t len) noexcept {
        return rx_ring_.push(data, len);
    }

    // Consumer side (render task): drain ring, update MapState, queue ACK replies
    void process_rx(uint32_t now_ms) noexcept;

    // Enqueue initial 0x81 STATUS frame when a client connects
    void queue_status() noexcept;

    // Pop framed bytes queued to send back to iOS/phone_sim (0x81 STATUS, 0x82 ACK)
    size_t pop_tx_bytes(uint8_t* out, size_t max_len) noexcept;

    // Run 30 FPS DR & project scene once per frame
    const FrameScene& tick_and_prepare(uint32_t now_ms) noexcept;

    // Render one band [y0, y0+h) into RGB565 buffer
    void render_band(int y0, int h, uint16_t* px, bool swap_bytes) noexcept {
        renderer_.render_band(scene_, y0, h, px, swap_bytes);
    }

    // Shared hardware button actions (used by both PC bezel & ESP32 GPIO buttons)
    void zoom_in() noexcept;
    void zoom_out() noexcept;
    void set_auto_zoom() noexcept;
    void toggle_north_up() noexcept;
    void pan_screen(int32_t right_m, int32_t up_m) noexcept;
    void recenter() noexcept;
    void toggle_theme() noexcept;
    void cycle_screen_mode() noexcept;
    void set_lane_info(const LaneInfoMsg& m) noexcept;
    void set_traffic_sign(const TrafficSignMsg& m) noexcept;
    bool consume_ota_request() noexcept;

    const MapState& state() const noexcept { return state_; }
    MapState& mutable_state() noexcept { return state_; }
    const FrameScene& scene() const noexcept { return scene_; }
    const DisplayPose& last_display_pose() const noexcept { return last_pose_; }

    uint32_t rx_msgs_ok() const noexcept { return rx_msgs_ok_; }
    uint32_t rx_msgs_err() const noexcept { return rx_msgs_err_; }
    uint32_t rx_dropped_bytes() const noexcept { return rx_ring_.dropped_bytes(); }

private:
    static void on_message_thunk(const ParsedMessage& msg, void* ctx) noexcept;
    void on_message(const ParsedMessage& msg) noexcept;
    void queue_ack(uint8_t type, uint8_t seq, uint8_t status) noexcept;
    void push_tx_bytes(const uint8_t* data, size_t len) noexcept;

    uint8_t hw_kind_ = HW_PC_SIM;
    uint16_t screen_w_ = kDefaultW;
    uint16_t screen_h_ = kDefaultH;
    uint16_t caps_ = CAP_NONE;
    uint32_t current_ms_ = 0u;
    uint32_t last_rx_ms_ = 0u;
    uint8_t tx_seq_ = 0u;

    SpscByteRing<kRxRingBytes> rx_ring_{};
    FrameStreamParser parser_{};
    MapState state_{};
    DeadReckoning dr_{};
    BandRenderer renderer_{};
    FrameScene scene_{};
    DisplayPose last_pose_{};

    uint8_t tx_buf_[1024] = {};
    size_t tx_head_ = 0u;
    size_t tx_tail_ = 0u;

    uint32_t rx_msgs_ok_ = 0u;
    uint32_t rx_msgs_err_ = 0u;
    bool ota_requested_ = false;
};

} // namespace motonav
