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
};

constexpr uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) noexcept {
    return static_cast<uint16_t>(((r & 0xF8u) << 8) | ((g & 0xFCu) << 3) | (b >> 3));
}

inline const ThemeColors& get_theme(uint8_t theme_id) noexcept {
    static constexpr ThemeColors kNight = {
        rgb565(12, 16, 24),    // bg
        rgb565(4, 6, 10),      // road_casing
        rgb565(56, 66, 84),    // road_c0 (alley)
        rgb565(84, 98, 120),   // road_c1
        rgb565(132, 146, 168), // road_c2
        rgb565(225, 180, 76),  // road_c3 (arterial)
        rgb565(130, 46, 54),   // road_no_moto
        rgb565(52, 74, 98),    // road_tunnel
        rgb565(255, 255, 255), // route_casing
        rgb565(18, 198, 92),   // route_fill
        rgb565(235, 242, 250), // label_text
        rgb565(8, 12, 18),     // label_halo
        rgb565(255, 255, 255), // veh_casing
        rgb565(40, 175, 255),  // veh_fill
        rgb565(18, 24, 36),    // hud_bg
        rgb565(54, 72, 98),    // hud_border
        rgb565(255, 255, 255), // hud_text
        rgb565(168, 192, 220), // hud_subtext
        rgb565(32, 220, 118),  // hud_accent
        rgb565(255, 184, 32),  // hud_warn
        rgb565(236, 58, 66),   // hud_danger
    };
    static constexpr ThemeColors kSunlight = {
        rgb565(0, 0, 0),       // bg (high contrast black)
        rgb565(24, 24, 24),    // road_casing
        rgb565(130, 130, 130), // road_c0
        rgb565(190, 190, 190), // road_c1
        rgb565(245, 245, 245), // road_c2
        rgb565(255, 220, 0),   // road_c3
        rgb565(195, 36, 48),   // road_no_moto
        rgb565(96, 130, 168),  // road_tunnel
        rgb565(255, 255, 255), // route_casing
        rgb565(0, 168, 64),    // route_fill (deep green + thick white casing)
        rgb565(255, 255, 180), // label_text
        rgb565(0, 0, 0),       // label_halo
        rgb565(0, 0, 0),       // veh_casing
        rgb565(0, 230, 255),   // veh_fill
        rgb565(0, 0, 0),       // hud_bg
        rgb565(255, 255, 255), // hud_border
        rgb565(255, 255, 255), // hud_text
        rgb565(255, 232, 96),  // hud_subtext
        rgb565(0, 236, 108),   // hud_accent
        rgb565(255, 204, 0),   // hud_warn
        rgb565(255, 48, 48),   // hud_danger
    };
    return (theme_id == 1u) ? kSunlight : kNight;
}

struct FrameScene {
    int width = kDefaultW;
    int height = kDefaultH;
    int map_y0 = 74;
    int map_y1 = 288;
    int veh_px_x = 120;
    int veh_px_y = 216;
    int veh_draw_x = 120;
    int veh_draw_y = 216;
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

void draw_triangle_band(uint16_t* band_px, int w, int y0, int h,
                        int x0, int y0_p, int x1, int y1_p, int x2, int y2_p,
                        uint16_t color_native, bool swap_bytes) noexcept;

} // namespace motonav
