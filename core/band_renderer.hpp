#pragma once
#include <cstdint>

#include "dead_reckoning.hpp"
#include "map_state.hpp"
#include "profile.hpp"

namespace motonav {

// Projected vertex in Q4 pixel coordinates (1/16 pixel), 4 bytes per vertex -> 12 KiB for 3072 verts
struct VertexQ4 {
    int16_t x_q4;
    int16_t y_q4;
};
static_assert(sizeof(VertexQ4) == 4u, "VertexQ4 must be 4 bytes");

enum class PolyKind : uint8_t {
    ROAD_CLASS0 = 0u,
    ROAD_CLASS1 = 1u,
    ROAD_CLASS2 = 2u,
    ROAD_CLASS3 = 3u,
    ROAD_NO_MOTO = 4u,
    ROUTE_MAIN  = 5u,
};

struct DrawPoly {
    uint16_t first_vert;
    uint16_t vert_count;
    int16_t y_min_px;
    int16_t y_max_px;
    uint8_t kind;      // PolyKind
    uint8_t flags;     // bit0=bridge, bit1=tunnel, bit2=oneway
    uint8_t pad[2];
};

struct DrawLabel {
    int16_t x_px;
    int16_t y_px;
    uint8_t len;
    uint8_t half_w;    // half of the text width, measured once per frame
    char text[49];
};

struct ThemeColors {
    uint16_t bg;
    uint16_t road_casing;
    uint16_t road_c0;
    uint16_t road_c1;
    uint16_t road_c2;
    uint16_t road_c3;
    uint16_t road_no_moto;
    uint16_t road_tunnel;
    uint16_t route_casing;
    uint16_t route_fill;
    uint16_t label_text;
    uint16_t label_halo;
    uint16_t veh_casing;
    uint16_t veh_fill;
    uint16_t hud_bg;
    uint16_t hud_border;
    uint16_t hud_text;
    uint16_t hud_subtext;
    uint16_t hud_accent;
    uint16_t hud_warn;
    uint16_t hud_danger;
    uint16_t on_accent;    // arrow/text on top of hud_accent
};

constexpr uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) noexcept {
    return static_cast<uint16_t>(((r & 0xF8u) << 8) | ((g & 0xFCu) << 3) | (b >> 3));
}

// Same palette as the iPhone app: slate + ivory + clay. The route is the only strong colour on the map,
// roads no motorcycle may enter recede into dull red.
inline const ThemeColors& get_theme(uint8_t theme_id) noexcept {
    static constexpr ThemeColors kNight = {
        rgb565(28, 27, 25),    // bg
        rgb565(14, 13, 12),    // road_casing
        rgb565(76, 73, 67),    // road_c0 (alley)
        rgb565(104, 100, 92),  // road_c1
        rgb565(142, 137, 126), // road_c2
        rgb565(184, 177, 162), // road_c3 (arterial)
        rgb565(110, 42, 46),   // road_no_moto
        rgb565(62, 72, 84),    // road_tunnel
        rgb565(20, 14, 11),    // route_casing
        rgb565(238, 122, 78),  // route_fill
        rgb565(245, 243, 236), // label_text
        rgb565(20, 19, 17),    // label_halo
        rgb565(20, 19, 17),    // veh_casing
        rgb565(255, 253, 248), // veh_fill
        rgb565(40, 39, 36),    // hud_bg
        rgb565(72, 69, 63),    // hud_border
        rgb565(250, 249, 245), // hud_text
        rgb565(204, 200, 189), // hud_subtext
        rgb565(242, 142, 102), // hud_accent
        rgb565(242, 190, 78),  // hud_warn
        rgb565(208, 48, 44),   // hud_danger
        rgb565(28, 20, 16),    // on_accent
    };
    // Daylight: dark ink on ivory. A bright background washes out reflections that a black one shows.
    static constexpr ThemeColors kSunlight = {
        rgb565(250, 249, 245), // bg
        rgb565(250, 249, 245), // road_casing
        rgb565(190, 185, 172), // road_c0
        rgb565(156, 150, 138), // road_c1
        rgb565(116, 111, 101), // road_c2
        rgb565(78, 74, 66),    // road_c3
        rgb565(232, 168, 164), // road_no_moto
        rgb565(150, 168, 186), // road_tunnel
        rgb565(255, 255, 255), // route_casing
        rgb565(204, 78, 32),   // route_fill
        rgb565(20, 19, 17),    // label_text
        rgb565(250, 249, 245), // label_halo
        rgb565(255, 255, 255), // veh_casing
        rgb565(20, 19, 17),    // veh_fill
        rgb565(255, 255, 255), // hud_bg
        rgb565(176, 171, 158), // hud_border
        rgb565(20, 19, 17),    // hud_text
        rgb565(72, 68, 61),    // hud_subtext
        rgb565(180, 66, 24),   // hud_accent
        rgb565(242, 178, 40),  // hud_warn
        rgb565(196, 28, 26),   // hud_danger
        rgb565(255, 255, 255), // on_accent
    };
    return (theme_id == 1u) ? kSunlight : kNight;
}

// Screen layout in map mode: turn card on top (only while guiding), trip bar at the bottom, map between
static constexpr int kTurnCardH = 80;
static constexpr int kTripBarH = 44;
static constexpr int kLaneBarH = 52;

// The 466 px AMOLED is round: keep the HUD out of the corners it cannot show
constexpr int round_pad_x(int w) noexcept { return (w >= 400) ? 88 : 0; }
constexpr int round_pad_y(int w) noexcept { return (w >= 400) ? 44 : 0; }

struct FrameScene {
    int width = kDefaultW;
    int height = kDefaultH;
    int map_y0 = 0;
    int map_y1 = kDefaultH - kTripBarH;
    int veh_px_x = kDefaultW / 2;
    int veh_px_y = 0;
    int veh_draw_x = kDefaultW / 2;
    int veh_draw_y = 0;
    uint16_t veh_draw_hdg_cdeg = 0u;
    uint8_t theme = 0u;
    uint8_t screen_mode = 1u;
    uint8_t zoom_mode = 0u;
    bool north_up = false;
    bool is_panned = false;

    DisplayPose pose{};
    ManeuverMsg maneuver{};
    bool has_maneuver = false;
    TripClockMsg trip{};
    bool has_trip = false;
    LaneInfoMsg lane_info{};
    bool has_lane_info = false;
    TrafficSignMsg traffic_sign{};
    bool has_traffic_sign = false;
    bool blink_phase = false;
    uint16_t clock_min = 65535u; // minutes since midnight, kept running on the display itself
    bool signal_lost = false;    // no position from the phone for a long time
    TelemetryMsg telemetry{};
    bool has_telemetry = false;

    uint16_t vert_count = 0u;
    uint16_t poly_count = 0u;
    uint8_t label_count = 0u;

    VertexQ4 verts[kMaxProjVerts] = {};
    DrawPoly polys[kMaxDrawPolys] = {};
    DrawLabel labels[kMaxDrawLabels] = {};
};

class BandRenderer {
public:
    void prepare_frame(const MapState& state, const DisplayPose& pose,
                       int screen_w, int screen_h, FrameScene& scene) noexcept;

    void render_band(const FrameScene& scene, int y0, int h,
                     uint16_t* px, bool swap_bytes) noexcept;
};

// Shared low-level band primitives (used by both map renderer and HUD)
void fill_rect_band(uint16_t* band_px, int w, int y0, int h,
                    int rx, int ry, int rw, int rh,
                    uint16_t color_native, bool swap_bytes) noexcept;

void draw_capsule_band(uint16_t* band_px, int w, int y0, int h,
                       int32_t x0_q4, int32_t y0_q4, int32_t x1_q4, int32_t y1_q4,
                       int32_t radius_q4, uint16_t color_native, bool swap_bytes) noexcept;

// Anti-aliased triangle, corners in Q4 pixels
void draw_triangle_band(uint16_t* band_px, int w, int y0, int h,
                        int32_t x0_q4, int32_t y0_q4, int32_t x1_q4, int32_t y1_q4, int32_t x2_q4, int32_t y2_q4,
                        uint16_t color_native, bool swap_bytes) noexcept;

void fill_round_rect_band(uint16_t* band_px, int w, int y0, int h,
                          int rx, int ry, int rw, int rh, int radius,
                          uint16_t color_native, bool swap_bytes) noexcept;

} // namespace motonav
