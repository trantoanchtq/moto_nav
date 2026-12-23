#include "band_renderer.hpp"
#include "../protocol/byte_io.hpp"
#include "fixed_math.hpp"
#include "font_vn.hpp"
#include "hud_240x320.hpp"

#include <cstring>

namespace motonav {

namespace {

inline uint16_t store_px(uint16_t color_native, bool swap_bytes) noexcept {
    return swap_bytes ? swap_rgb565(color_native) : color_native;
}

inline int road_half_width_q4(uint8_t kind, uint16_t view_width_m) noexcept {
    // Scale slightly narrower when zoomed wide
    const bool wide = (view_width_m > 180u);
    switch (static_cast<PolyKind>(kind)) {
        case PolyKind::ROAD_CLASS0: return wide ? 24 : 32;  // 3..4 px total
        case PolyKind::ROAD_CLASS1: return wide ? 32 : 44;  // 4..5.5 px
        case PolyKind::ROAD_CLASS2: return wide ? 44 : 56;  // 5.5..7 px
        case PolyKind::ROAD_CLASS3:
        case PolyKind::ROAD_NO_MOTO: return wide ? 56 : 72; // 7..9 px
        case PolyKind::ROUTE_MAIN:  return 88; // 11 px core (+ 2px casing each side = 15 px total)
        default: return 32;
    }
}

inline uint16_t road_fill_color(const ThemeColors& th, const DrawPoly& p) noexcept {
    if ((p.flags & 0x02u) != 0u && p.kind != static_cast<uint8_t>(PolyKind::ROUTE_MAIN)) {
        return th.road_tunnel;
    }
    switch (static_cast<PolyKind>(p.kind)) {
        case PolyKind::ROAD_CLASS0: return th.road_c0;
        case PolyKind::ROAD_CLASS1: return th.road_c1;
        case PolyKind::ROAD_CLASS2: return th.road_c2;
        case PolyKind::ROAD_CLASS3: return th.road_c3;
        case PolyKind::ROAD_NO_MOTO: return th.road_no_moto;
        case PolyKind::ROUTE_MAIN:  return th.route_fill;
        default: return th.road_c1;
    }
}

} // namespace

void fill_rect_band(uint16_t* band_px, int w, int y0, int h,
                    int rx, int ry, int rw, int rh,
                    uint16_t color_native, bool swap_bytes) noexcept {
    if (!band_px || rw <= 0 || rh <= 0) return;
    const int x0 = (rx < 0) ? 0 : rx;
    const int x1 = (rx + rw > w) ? w : (rx + rw);
    const int sy0 = (ry < y0) ? y0 : ry;
    const int sy1 = (ry + rh > y0 + h) ? (y0 + h) : (ry + rh);
    if (x0 >= x1 || sy0 >= sy1) return;

    const uint16_t px_val = store_px(color_native, swap_bytes);
    for (int y = sy0; y < sy1; ++y) {
        uint16_t* row = band_px + (y - y0) * w;
        for (int x = x0; x < x1; ++x) {
            row[x] = px_val;
        }
    }
}

void draw_capsule_band(uint16_t* band_px, int w, int y0, int h,
                       int32_t x0_q4, int32_t y0_q4, int32_t x1_q4, int32_t y1_q4,
                       int32_t radius_q4, uint16_t color_native, bool swap_bytes) noexcept {
    if (!band_px || radius_q4 <= 0) return;

    // Quick bounding box rejection against band [y0, y0+h) and width [0, w)
    const int32_t aa_pad_q4 = radius_q4 + 16; // +1 px AA margin
    const int32_t seg_y_min = (y0_q4 < y1_q4) ? y0_q4 : y1_q4;
    const int32_t seg_y_max = (y0_q4 > y1_q4) ? y0_q4 : y1_q4;
    const int32_t seg_x_min = (x0_q4 < x1_q4) ? x0_q4 : x1_q4;
    const int32_t seg_x_max = (x0_q4 > x1_q4) ? x0_q4 : x1_q4;

    const int py_start = (seg_y_min - aa_pad_q4) >> 4;
    const int py_end = (seg_y_max + aa_pad_q4 + 15) >> 4;
    if (py_end < y0 || py_start >= y0 + h) return;

    const int min_x_px = (seg_x_min - aa_pad_q4) >> 4;
    const int max_x_px = (seg_x_max + aa_pad_q4 + 15) >> 4;
    if (max_x_px < 0 || min_x_px >= w) return;

    const int sy0 = (py_start < y0) ? y0 : py_start;
    const int sy1 = (py_end >= y0 + h) ? (y0 + h - 1) : py_end;
    const int sx_clamp0 = (min_x_px < 0) ? 0 : min_x_px;
    const int sx_clamp1 = (max_x_px >= w) ? (w - 1) : max_x_px;

    const int32_t vx = x1_q4 - x0_q4;
    const int32_t vy = y1_q4 - y0_q4;
    const int64_t len2 = static_cast<int64_t>(vx) * vx + static_cast<int64_t>(vy) * vy;

    const int32_t r_inner_q4 = (radius_q4 > 8) ? (radius_q4 - 8) : 0;
    const int32_t r_outer_q4 = radius_q4 + 8;
    const int32_t r_in2_32 = r_inner_q4 * r_inner_q4;
    const int32_t r_out2_32 = r_outer_q4 * r_outer_q4;
    const uint32_t r_span2 = static_cast<uint32_t>((r_out2_32 > r_in2_32) ? (r_out2_32 - r_in2_32) : 1);

    const uint16_t solid_px = store_px(color_native, swap_bytes);

    if (len2 == 0) {
        // Fast circular disc path: pure 32-bit math + division-free isqrt32
        for (int py = sy0; py <= sy1; ++py) {
            const int32_t dy0 = ((py << 4) + 8) - y0_q4;
            const int32_t dy2 = dy0 * dy0;
            if (dy2 >= r_out2_32) continue;
            const int32_t dx_lim = static_cast<int32_t>(isqrt32(static_cast<uint32_t>(r_out2_32 - dy2)));
            const int x_lo = (x0_q4 - dx_lim) >> 4;
            const int x_hi = ((x0_q4 + dx_lim) >> 4) + 1;
            const int lx = (x_lo > sx_clamp0) ? x_lo : sx_clamp0;
            const int rx = (x_hi < sx_clamp1) ? x_hi : sx_clamp1;
            if (lx > rx) continue;
            uint16_t* row = band_px + (py - y0) * w;
            int32_t dx0 = ((lx << 4) + 8) - x0_q4;
            for (int px = lx; px <= rx; ++px, dx0 += 16) {
                const int32_t d2 = dx0 * dx0 + dy2;
                if (d2 <= r_in2_32) {
                    row[px] = solid_px;
                } else if (d2 < r_out2_32) {
                    const uint32_t a = (static_cast<uint32_t>(r_out2_32 - d2) * 15u) / r_span2;
                    if (a > 0u) {
                        const uint16_t bg = swap_bytes ? swap_rgb565(row[px]) : row[px];
                        row[px] = store_px(blend565(bg, color_native, static_cast<uint8_t>(a > 15u ? 15u : a)), swap_bytes);
                    }
                }
            }
        }
        return;
    }

    const int32_t ady = abs_i32(vy);
    const int32_t horiz_pad_px = ((radius_q4 + 40) >> 4) + 1;

    // Fast pure 32-bit inner loop for on-screen/nearby segments (native RV32IMC regs, 0 64-bit ops per pixel)
    if (seg_x_min >= -8192 && seg_x_max <= 12288 && seg_y_min >= -8192 && seg_y_max <= 12288 && len2 <= 0x3FFFFFFFLL) {
        const int32_t len2_32 = static_cast<int32_t>(len2);
        const int32_t len_q4 = static_cast<int32_t>(isqrt32(static_cast<uint32_t>(len2_32)));
        const int32_t cross_in = r_inner_q4 * len_q4;
        const int32_t cross_out = r_outer_q4 * len_q4;
        const uint32_t cross_span = static_cast<uint32_t>((cross_out > cross_in) ? (cross_out - cross_in) : 1);
        const int32_t slope_x_q12 = (ady >= 8) ? ((vx * 4096) / vy) : 0;
        const int32_t step_dot = vx << 4;
        const int32_t step_cross = vy << 4;

        for (int py = sy0; py <= sy1; ++py) {
            const int32_t py_q4 = (py << 4) + 8;
            int span_x0 = sx_clamp0;
            int span_x1 = sx_clamp1;

            if (ady >= 8) {
                int32_t y_lo = py_q4 - r_outer_q4;
                int32_t y_hi = py_q4 + r_outer_q4;
                if (y_lo < seg_y_min) y_lo = seg_y_min;
                if (y_lo > seg_y_max) y_lo = seg_y_max;
                if (y_hi < seg_y_min) y_hi = seg_y_min;
                if (y_hi > seg_y_max) y_hi = seg_y_max;
                const int32_t x_a = x0_q4 + (((y_lo - y0_q4) * slope_x_q12) >> 12);
                const int32_t x_b = x0_q4 + (((y_hi - y0_q4) * slope_x_q12) >> 12);
                const int lx = (((x_a < x_b) ? x_a : x_b) >> 4) - horiz_pad_px;
                const int rx = (((x_a > x_b) ? x_a : x_b) >> 4) + horiz_pad_px;
                if (lx > span_x0) span_x0 = lx;
                if (rx < span_x1) span_x1 = rx;
            } else if (py_q4 < seg_y_min - r_outer_q4 || py_q4 > seg_y_max + r_outer_q4) {
                continue;
            }

            if (span_x0 > span_x1) continue;

            uint16_t* row = band_px + (py - y0) * w;
            const int32_t dy0 = py_q4 - y0_q4;
            const int32_t dy1 = py_q4 - y1_q4;
            int32_t dx0 = ((span_x0 << 4) + 8) - x0_q4;
            int32_t dot = dx0 * vx + dy0 * vy;
            int32_t cross = dx0 * vy - dy0 * vx;

            for (int px = span_x0; px <= span_x1; ++px, dx0 += 16, dot += step_dot, cross += step_cross) {
                if (dot > 0 && dot < len2_32) {
                    const int32_t ac = (cross < 0) ? -cross : cross;
                    if (ac <= cross_in) {
                        row[px] = solid_px;
                    } else if (ac < cross_out) {
                        const uint32_t a = (static_cast<uint32_t>(cross_out - ac) * 15u) / cross_span;
                        if (a > 0u) {
                            const uint16_t bg = swap_bytes ? swap_rgb565(row[px]) : row[px];
                            row[px] = store_px(blend565(bg, color_native, static_cast<uint8_t>(a > 15u ? 15u : a)), swap_bytes);
                        }
                    }
                } else {
                    const int32_t ex = (dot <= 0) ? dx0 : (((px << 4) + 8) - x1_q4);
                    const int32_t ey = (dot <= 0) ? dy0 : dy1;
                    if (abs_i32(ex) >= r_outer_q4 || abs_i32(ey) >= r_outer_q4) continue;
                    const int32_t d2 = ex * ex + ey * ey;
                    if (d2 <= r_in2_32) {
                        row[px] = solid_px;
                    } else if (d2 < r_out2_32) {
                        const uint32_t a = (static_cast<uint32_t>(r_out2_32 - d2) * 15u) / r_span2;
                        if (a > 0u) {
                            const uint16_t bg = swap_bytes ? swap_rgb565(row[px]) : row[px];
                            row[px] = store_px(blend565(bg, color_native, static_cast<uint8_t>(a > 15u ? 15u : a)), swap_bytes);
                        }
                    }
                }
            }
        }
        return;
    }

    // Fallback 64-bit segment path for very long clipped off-screen segments
    const int64_t inv_cap_q20 = (15LL << 20) / r_span2;
    const int64_t len_q4 = static_cast<int64_t>(isqrt64(static_cast<uint64_t>(len2)));
    const int64_t cross_in = static_cast<int64_t>(r_inner_q4) * len_q4;
    const int64_t cross_out = static_cast<int64_t>(r_outer_q4) * len_q4;
    const int64_t cross_span = (cross_out > cross_in) ? (cross_out - cross_in) : 1;
    const int64_t inv_aa_q28 = (15LL << 28) / cross_span;
    const int64_t slope_x_q16 = (ady >= 8) ? ((static_cast<int64_t>(vx) << 16) / vy) : 0;
    const int64_t step_dot = static_cast<int64_t>(vx) << 4;
    const int64_t step_cross = static_cast<int64_t>(vy) << 4;

    for (int py = sy0; py <= sy1; ++py) {
        const int32_t py_q4 = (py << 4) + 8;
        int span_x0 = sx_clamp0;
        int span_x1 = sx_clamp1;

        if (ady >= 8) {
            int32_t y_lo = py_q4 - r_outer_q4;
            int32_t y_hi = py_q4 + r_outer_q4;
            if (y_lo < seg_y_min) y_lo = seg_y_min;
            if (y_lo > seg_y_max) y_lo = seg_y_max;
            if (y_hi < seg_y_min) y_hi = seg_y_min;
            if (y_hi > seg_y_max) y_hi = seg_y_max;
            const int32_t x_a = x0_q4 + static_cast<int32_t>((static_cast<int64_t>(y_lo - y0_q4) * slope_x_q16) >> 16);
            const int32_t x_b = x0_q4 + static_cast<int32_t>((static_cast<int64_t>(y_hi - y0_q4) * slope_x_q16) >> 16);
            const int lx = (((x_a < x_b) ? x_a : x_b) >> 4) - horiz_pad_px;
            const int rx = (((x_a > x_b) ? x_a : x_b) >> 4) + horiz_pad_px;
            if (lx > span_x0) span_x0 = lx;
            if (rx < span_x1) span_x1 = rx;
        } else if (py_q4 < seg_y_min - r_outer_q4 || py_q4 > seg_y_max + r_outer_q4) {
            continue;
        }

        if (span_x0 > span_x1) continue;

        uint16_t* row = band_px + (py - y0) * w;
        const int32_t dy0 = py_q4 - y0_q4;
        const int32_t dy1 = py_q4 - y1_q4;
        int32_t dx0 = ((span_x0 << 4) + 8) - x0_q4;
        int64_t dot = static_cast<int64_t>(dx0) * vx + static_cast<int64_t>(dy0) * vy;
        int64_t cross = static_cast<int64_t>(dx0) * vy - static_cast<int64_t>(dy0) * vx;

        for (int px = span_x0; px <= span_x1; ++px, dx0 += 16, dot += step_dot, cross += step_cross) {
            if (dot > 0 && dot < len2) {
                const int64_t ac = (cross < 0) ? -cross : cross;
                if (ac <= cross_in) {
                    row[px] = solid_px;
                } else if (ac < cross_out) {
                    const int32_t a = clamp_i32(static_cast<int32_t>(((cross_out - ac) * inv_aa_q28) >> 28), 0, 15);
                    if (a > 0) {
                        const uint16_t bg = swap_bytes ? swap_rgb565(row[px]) : row[px];
                        row[px] = store_px(blend565(bg, color_native, static_cast<uint8_t>(a)), swap_bytes);
                    }
                }
            } else {
                const int32_t ex = (dot <= 0) ? dx0 : (((px << 4) + 8) - x1_q4);
                const int32_t ey = (dot <= 0) ? dy0 : dy1;
                if (abs_i32(ex) >= r_outer_q4 || abs_i32(ey) >= r_outer_q4) continue;
                const int32_t d2 = ex * ex + ey * ey;
                if (d2 <= r_in2_32) {
                    row[px] = solid_px;
                } else if (d2 < r_out2_32) {
                    const int32_t a = clamp_i32(static_cast<int32_t>((static_cast<int64_t>(r_out2_32 - d2) * inv_cap_q20) >> 20), 0, 15);
                    if (a > 0) {
                        const uint16_t bg = swap_bytes ? swap_rgb565(row[px]) : row[px];
                        row[px] = store_px(blend565(bg, color_native, static_cast<uint8_t>(a)), swap_bytes);
                    }
                }
            }
        }
    }
}

void draw_triangle_band(uint16_t* band_px, int w, int y0, int h,
                        int32_t x0_q4, int32_t y0_q4, int32_t x1_q4, int32_t y1_q4, int32_t x2_q4, int32_t y2_q4,
                        uint16_t color_native, bool swap_bytes) noexcept {
    if (!band_px) return;
    const int32_t vx[3] = {x0_q4, x1_q4, x2_q4};
    const int32_t vy[3] = {y0_q4, y1_q4, y2_q4};
    const int64_t area = static_cast<int64_t>(vx[1] - vx[0]) * (vy[2] - vy[0]) -
                         static_cast<int64_t>(vy[1] - vy[0]) * (vx[2] - vx[0]);
    if (area == 0) return;

    int32_t min_x = vx[0], max_x = vx[0], min_y = vy[0], max_y = vy[0];
    // Edge function e = a*x + b*y + c (positive inside); half = e at half a pixel from the edge.
    // 32-bit is enough (and fast on the C3) for triangles up to ~500 px on screens up to ~500 px.
    int32_t a[3], b[3], c[3], half[3];
    for (int i = 0; i < 3; ++i) {
        const int n = (i + 1) % 3;
        const int32_t sign = (area > 0) ? 1 : -1;
        const int32_t dx = vx[n] - vx[i];
        const int32_t dy = vy[n] - vy[i];
        a[i] = -dy * sign;
        b[i] = dx * sign;
        c[i] = -(a[i] * vx[i] + b[i] * vy[i]);
        half[i] = static_cast<int32_t>(isqrt32(static_cast<uint32_t>(dx * dx + dy * dy))) * 8;
        if (half[i] == 0) return;
        if (vx[i] < min_x) min_x = vx[i];
        if (vx[i] > max_x) max_x = vx[i];
        if (vy[i] < min_y) min_y = vy[i];
        if (vy[i] > max_y) max_y = vy[i];
    }
    const int px0 = clamp_i32((min_x >> 4) - 1, 0, w);
    const int px1 = clamp_i32((max_x >> 4) + 2, 0, w);
    const int py0 = clamp_i32((min_y >> 4) - 1, y0, y0 + h);
    const int py1 = clamp_i32((max_y >> 4) + 2, y0, y0 + h);
    const uint16_t solid_px = store_px(color_native, swap_bytes);

    for (int py = py0; py < py1; ++py) {
        uint16_t* row = band_px + (py - y0) * w;
        for (int px = px0; px < px1; ++px) {
            int32_t cover = 15;
            for (int i = 0; i < 3 && cover > 0; ++i) {
                const int32_t e = a[i] * (px * 16 + 8) + b[i] * (py * 16 + 8) + c[i];
                if (e <= -half[i]) cover = 0;
                else if (e < half[i]) {
                    const int32_t k = ((e + half[i]) * 15) / (2 * half[i]);
                    if (k < cover) cover = k;
                }
            }
            if (cover >= 15) {
                row[px] = solid_px;
            } else if (cover > 0) {
                const uint16_t bg = swap_bytes ? swap_rgb565(row[px]) : row[px];
                row[px] = store_px(blend565(bg, color_native, static_cast<uint8_t>(cover)), swap_bytes);
            }
        }
    }
}

void fill_round_rect_band(uint16_t* band_px, int w, int y0, int h,
                          int rx, int ry, int rw, int rh, int radius,
                          uint16_t color_native, bool swap_bytes) noexcept {
    fill_rect_band(band_px, w, y0, h, rx + radius, ry, rw - 2 * radius, rh, color_native, swap_bytes);
    fill_rect_band(band_px, w, y0, h, rx, ry + radius, rw, rh - 2 * radius, color_native, swap_bytes);
    for (int i = 0; i < 4; ++i) { // corners: zero-length capsules
        const int32_t cx = ((i & 1) ? (rx + rw - radius) : (rx + radius)) * 16;
        const int32_t cy = ((i & 2) ? (ry + rh - radius) : (ry + radius)) * 16;
        draw_capsule_band(band_px, w, y0, h, cx, cy, cx, cy, radius * 16, color_native, swap_bytes);
    }
}

void BandRenderer::prepare_frame(const MapState& state, const DisplayPose& pose,
                                 int screen_w, int screen_h, FrameScene& scene) noexcept {
    scene.width = screen_w;
    scene.height = screen_h;
    scene.theme = (state.view_cfg.theme == 1u) ? 1u : 0u;
    scene.zoom_mode = state.view_cfg.zoom_mode;
    scene.north_up = state.north_up;
    scene.is_panned = (state.pan_x_u != 0 || state.pan_y_u != 0);
    scene.screen_mode = state.has_trip ? state.trip.screen_mode : (pose.valid ? 1u : 0u);
    scene.pose = pose;
    scene.maneuver = state.maneuver;
    scene.has_maneuver = state.has_maneuver;
    scene.trip = state.trip;
    scene.has_trip = state.has_trip;
    scene.lane_info = state.lane_info;
    scene.has_lane_info = state.has_lane_info;
    scene.traffic_sign = state.traffic_sign;
    scene.has_traffic_sign = state.has_traffic_sign;
    scene.telemetry = state.telemetry;
    scene.has_telemetry = state.has_telemetry;

    scene.vert_count = 0u;
    scene.poly_count = 0u;
    scene.label_count = 0u;

    // No turn card while riding without a route: the map takes the whole height
    scene.map_y0 = scene.has_maneuver ? kTurnCardH + round_pad_y(screen_w) : 0;
    scene.map_y1 = screen_h - kTripBarH - round_pad_y(screen_w);
    scene.veh_px_x = screen_w / 2;
    scene.veh_px_y = scene.map_y0 + ((scene.map_y1 - scene.map_y0) * 74) / 100;
    scene.veh_draw_x = scene.veh_px_x;
    scene.veh_draw_y = scene.veh_px_y;
    scene.veh_draw_hdg_cdeg = state.north_up ? pose.heading_cdeg : 0u;

    if (scene.screen_mode != 1u || !pose.valid) {
        return;
    }

    // Near a turn its shape matters, and the card already names the street
    const bool turn_close = pose.dist_to_turn_m < 150u && !scene.is_panned;

    const uint16_t cos_lat_q15 = (state.has_hello && state.hello.cos_lat0_q15 > 0u) ? state.hello.cos_lat0_q15 : 32189u;
    const uint16_t view_w_m = (pose.view_width_m >= 40u) ? pose.view_width_m : 135u;
    const int32_t scale_q16 = static_cast<int32_t>(
        (static_cast<int64_t>(screen_w) * static_cast<int64_t>(cos_lat_q15)) / static_cast<int64_t>(view_w_m)
    );

    const int64_t cam_x_q4 = static_cast<int64_t>(pose.x_q4) + static_cast<int64_t>(state.pan_x_u) * 16;
    const int64_t cam_y_q4 = static_cast<int64_t>(pose.y_q4) + static_cast<int64_t>(state.pan_y_u) * 16;
    const int32_t rot_cdeg = state.north_up ? 0 : static_cast<int32_t>(pose.heading_cdeg);
    const int32_t cos_h = cos_q15(rot_cdeg);
    const int32_t sin_h = sin_q15(rot_cdeg);
    const int32_t veh_x_q4 = scene.veh_px_x * 16;
    const int32_t veh_y_q4 = scene.veh_px_y * 16;

    auto project_raw_q4 = [&](int64_t wx_q4, int64_t wy_q4, int64_t& out_x_q4, int64_t& out_y_q4) noexcept {
        const int64_t dx_q4 = wx_q4 - cam_x_q4;
        const int64_t dy_q4 = wy_q4 - cam_y_q4;
        const int64_t rx_q4 = (dx_q4 * cos_h - dy_q4 * sin_h) >> 15;
        const int64_t ry_q4 = (dx_q4 * sin_h + dy_q4 * cos_h) >> 15;
        out_x_q4 = static_cast<int64_t>(veh_x_q4) + ((rx_q4 * scale_q16) >> 16);
        out_y_q4 = static_cast<int64_t>(veh_y_q4) - ((ry_q4 * scale_q16) >> 16);
    };

    auto clamp_q4_to_i16 = [](int64_t v) noexcept -> int16_t {
        if (v < -32000LL) return -32000;
        if (v > 32000LL) return 32000;
        return static_cast<int16_t>(v);
    };

    auto project_point_q4 = [&](int64_t wx_q4, int64_t wy_q4, int16_t& out_x_q4, int16_t& out_y_q4) noexcept {
        int64_t sx = 0, sy = 0;
        project_raw_q4(wx_q4, wy_q4, sx, sy);
        out_x_q4 = clamp_q4_to_i16(sx);
        out_y_q4 = clamp_q4_to_i16(sy);
    };

    auto project_point = [&](int32_t wx_units, int32_t wy_units, int16_t& out_x_q4, int16_t& out_y_q4) noexcept {
        project_point_q4(static_cast<int64_t>(wx_units) * 16, static_cast<int64_t>(wy_units) * 16, out_x_q4, out_y_q4);
    };

    if (scene.is_panned) {
        int16_t vx_q4 = 0, vy_q4 = 0;
        project_point_q4(pose.x_q4, pose.y_q4, vx_q4, vy_q4);
        scene.veh_draw_x = vx_q4 >> 4;
        scene.veh_draw_y = vy_q4 >> 4;
    }

    // Reserve vertex & poly capacity for active route LAST draw (guarantees route never starves in dense tiles)
    const bool has_route_draw = (state.route.valid && state.route.count >= 2u);
    const uint16_t route_vert_reserve = has_route_draw
        ? ((state.route.count < 512u) ? state.route.count : 512u)
        : 0u;
    const uint16_t tile_vert_limit = static_cast<uint16_t>(kMaxProjVerts - route_vert_reserve);
    const uint16_t tile_poly_limit = has_route_draw ? static_cast<uint16_t>(kMaxDrawPolys - 1u) : static_cast<uint16_t>(kMaxDrawPolys);

    // 1. Project visible tile polylines and labels around camera center
    const int32_t cx_u = static_cast<int32_t>(cam_x_q4 >> 4);
    const int32_t cy_u = static_cast<int32_t>(cam_y_q4 >> 4);
    const int32_t center_tx = floor_div_512(cx_u);
    const int32_t center_ty = floor_div_512(cy_u);

    for (size_t s = 0u; s < kTileSlots; ++s) {
        const TileSlot& tile = state.tiles[s];
        if (!tile.valid) continue;
        if (abs_i32(tile.tx - center_tx) > 2 || abs_i32(tile.ty - center_ty) > 2) continue;

        ByteReader r(tile.raw, tile.len);
        const int32_t tx = r.read_i32();
        const int32_t ty = r.read_i32();
        const uint8_t n_poly = r.read_u8();
        const uint8_t n_label = r.read_u8();
        if (!r.ok()) continue;

        const int32_t base_x = tx * 512;
        const int32_t base_y = ty * 512;

        for (uint8_t p = 0u; p < n_poly; ++p) {
            const uint8_t hdr_b = r.read_u8();
            const uint8_t n_vtx = r.read_u8();
            const uint16_t lx0 = r.read_u16();
            const uint16_t ly0 = r.read_u16();
            if (!r.ok() || n_vtx < 2u) break;

            const TilePolyHdr hdr = unpack_tile_poly_hdr(hdr_b);
            const bool can_store = (scene.poly_count < tile_poly_limit) &&
                                   (scene.vert_count + n_vtx <= tile_vert_limit);

            const uint16_t v_start = scene.vert_count;
            int32_t cx = lx0;
            int32_t cy = ly0;
            int16_t min_x = 32767;
            int16_t max_x = -32768;
            int16_t min_y = 32767;
            int16_t max_y = -32768;

            if (can_store) {
                VertexQ4& v0 = scene.verts[scene.vert_count++];
                project_point(base_x + cx, base_y + cy, v0.x_q4, v0.y_q4);
                const int16_t px0 = static_cast<int16_t>(v0.x_q4 >> 4);
                const int16_t py0 = static_cast<int16_t>(v0.y_q4 >> 4);
                min_x = max_x = px0;
                min_y = max_y = py0;
            }

            for (uint8_t v = 1u; v < n_vtx; ++v) {
                const uint8_t first = r.read_u8();
                if (!r.ok()) break;
                if (first == 0x80u) {
                    cx = r.read_i16();
                    cy = r.read_i16();
                } else {
                    cx += static_cast<int8_t>(first);
                    cy += r.read_i8();
                }
                if (can_store) {
                    VertexQ4& vt = scene.verts[scene.vert_count++];
                    project_point(base_x + cx, base_y + cy, vt.x_q4, vt.y_q4);
                    const int16_t px = static_cast<int16_t>(vt.x_q4 >> 4);
                    const int16_t py = static_cast<int16_t>(vt.y_q4 >> 4);
                    if (px < min_x) min_x = px;
                    if (px > max_x) max_x = px;
                    if (py < min_y) min_y = py;
                    if (py > max_y) max_y = py;
                }
            }

            if (can_store) {
                const uint8_t kind = hdr.no_moto ? static_cast<uint8_t>(PolyKind::ROAD_NO_MOTO)
                                                 : static_cast<uint8_t>(hdr.road_class & 0x03u);
                const int pad_px = (road_half_width_q4(kind, view_w_m) >> 4) + 4;
                if (max_x + pad_px >= 0 && min_x - pad_px < screen_w &&
                    max_y + pad_px >= scene.map_y0 && min_y - pad_px < scene.map_y1) {
                    DrawPoly& dp = scene.polys[scene.poly_count++];
                    dp.first_vert = v_start;
                    dp.vert_count = n_vtx;
                    dp.y_min_px = static_cast<int16_t>(min_y - pad_px);
                    dp.y_max_px = static_cast<int16_t>(max_y + pad_px);
                    dp.kind = kind;
                    dp.flags = static_cast<uint8_t>((hdr.bridge ? 1u : 0u) |
                                                    (hdr.tunnel ? 2u : 0u) |
                                                    (hdr.oneway ? 4u : 0u));
                } else {
                    scene.vert_count = v_start; // cull off-screen poly vertices on both X and Y
                }
            }
        }

        for (uint8_t l = 0u; l < n_label; ++l) {
            const uint16_t lx = r.read_u16();
            const uint16_t ly = r.read_u16();
            const uint8_t llen = r.read_u8();
            if (!r.ok() || llen > 48u || !r.require(llen)) break;
            char text_buf[49] = {};
            if (llen > 0u) {
                r.read_bytes(reinterpret_cast<uint8_t*>(text_buf), llen);
            }
            text_buf[llen] = '\0';

            if (!turn_close && scene.label_count < kMaxDrawLabels && llen > 0u) {
                const int pad = round_pad_x(screen_w);
                const int eff_map_y0 = scene.map_y0 + ((scene.has_lane_info && scene.lane_info.count > 0u) ? kLaneBarH : 0);
                int16_t sx_q4 = 0, sy_q4 = 0;
                project_point(base_x + lx, base_y + ly, sx_q4, sy_q4);
                int px = sx_q4 >> 4;
                const int py = sy_q4 >> 4;
                if (px < pad || px >= screen_w - pad || py < eff_map_y0 + 18 || py >= scene.map_y1 - 8) continue;
                const int half_w = measure_text_px(kFontVn16, text_buf, llen) / 2;
                if (half_w * 2 + 8 > screen_w - 2 * pad) continue;
                px = clamp_i32(px, pad + half_w + 4, screen_w - pad - half_w - 4); // never cut a street name at the edge

                // Keep clear of speed-limit disc at (pad + 30, map_y1 - 30)
                if (scene.has_traffic_sign && scene.traffic_sign.speed_limit_kmh > 0u &&
                    py + 5 >= scene.map_y1 - 54 && px - half_w - 2 <= pad + 56) {
                    const int shifted = pad + 58 + half_w;
                    if (shifted + half_w + 4 <= screen_w - pad) {
                        px = shifted;
                    } else {
                        continue;
                    }
                }
                // Keep clear of top-left alert badges
                if (scene.has_traffic_sign && scene.traffic_sign.alert_count > 0u) {
                    bool any_alert = false;
                    uint16_t tmp_d = 0u;
                    for (uint8_t ai = 0u; ai < scene.traffic_sign.alert_count && ai < 3u; ++ai) {
                        if (eval_traffic_alert_dist(scene.traffic_sign.alerts[ai], pose.s_cur_dm, tmp_d)) {
                            any_alert = true;
                            break;
                        }
                    }
                    if (any_alert && py - 16 <= eff_map_y0 + 86 && px - half_w <= pad + 136) continue;
                }

                // One label per street, and none on top of another label or the vehicle
                bool clash = abs_i32(px - scene.veh_draw_x) < half_w + 16 && abs_i32(py - 6 - scene.veh_draw_y) < 24;
                for (uint8_t k = 0u; k < scene.label_count && !clash; ++k) {
                    const DrawLabel& o = scene.labels[k];
                    clash = (o.len == llen && std::memcmp(o.text, text_buf, llen) == 0) ||
                            (abs_i32(py - o.y_px) < 20 && abs_i32(px - o.x_px) < half_w + o.half_w + 6);
                }
                if (clash) continue;
                DrawLabel& dl = scene.labels[scene.label_count++];
                dl.x_px = static_cast<int16_t>(px);
                dl.y_px = static_cast<int16_t>(py);
                dl.len = llen;
                dl.half_w = static_cast<uint8_t>(half_w);
                std::memcpy(dl.text, text_buf, llen + 1u);
            }
        }
    }

    // 2. Project active route LAST (so it draws cleanly on top of all base roads — P0 anti-double-line)
    if (state.route.valid && state.route.count >= 2u && scene.poly_count < kMaxDrawPolys) {
        const uint16_t avail = static_cast<uint16_t>(kMaxProjVerts - scene.vert_count);
        if (avail >= 2u) {
            const uint16_t v_start = scene.vert_count;
            uint16_t step = 1u;
            if (state.route.count > avail) {
                step = static_cast<uint16_t>((state.route.count + avail - 1u) / avail);
            }
            int16_t min_y = 32767;
            int16_t max_y = -32768;
            uint16_t pushed = 0u;
            for (uint16_t i = 0u; i < state.route.count && scene.vert_count < kMaxProjVerts; i = static_cast<uint16_t>(i + step)) {
                VertexQ4& vt = scene.verts[scene.vert_count++];
                project_point(state.route.verts[i].x, state.route.verts[i].y, vt.x_q4, vt.y_q4);
                const int16_t py = static_cast<int16_t>(vt.y_q4 >> 4);
                if (py < min_y) min_y = py;
                if (py > max_y) max_y = py;
                ++pushed;
            }
            // Ensure final vertex included when strided
            if (step > 1u && scene.vert_count < kMaxProjVerts) {
                const uint16_t last = static_cast<uint16_t>(state.route.count - 1u);
                VertexQ4& vt = scene.verts[scene.vert_count++];
                project_point(state.route.verts[last].x, state.route.verts[last].y, vt.x_q4, vt.y_q4);
                const int16_t py = static_cast<int16_t>(vt.y_q4 >> 4);
                if (py < min_y) min_y = py;
                if (py > max_y) max_y = py;
                ++pushed;
            }
            if (pushed >= 2u) {
                const int pad_px = 10;
                DrawPoly& dp = scene.polys[scene.poly_count++];
                dp.first_vert = v_start;
                dp.vert_count = pushed;
                dp.y_min_px = static_cast<int16_t>(min_y - pad_px);
                dp.y_max_px = static_cast<int16_t>(max_y + pad_px);
                dp.kind = static_cast<uint8_t>(PolyKind::ROUTE_MAIN);
                dp.flags = 0u;
            } else {
                scene.vert_count = v_start;
            }
        }
    }
}

void BandRenderer::render_band(const FrameScene& scene, int y0, int h,
                               uint16_t* px, bool swap_bytes) noexcept {
    if (!px || h <= 0 || scene.width <= 0) return;
    const ThemeColors& th = get_theme(scene.theme);
    const uint16_t bg_px = store_px(th.bg, swap_bytes);

    // Clear band background
    const int total_px = scene.width * h;
    for (int i = 0; i < total_px; ++i) {
        px[i] = bg_px;
    }

    if (scene.screen_mode == 1u && scene.pose.valid) {
        const int eff_map_y0 = scene.map_y0 + ((scene.has_lane_info && scene.lane_info.count > 0u) ? kLaneBarH : 0);
        const int map_y0 = (y0 < eff_map_y0) ? eff_map_y0 : y0;
        const int map_y1 = (y0 + h > scene.map_y1) ? scene.map_y1 : (y0 + h);

        if (map_y0 < map_y1) {
            const uint16_t view_w_m = scene.pose.view_width_m;
            const int sub_y0 = map_y0;
            const int sub_h = map_y1 - map_y0;
            uint16_t* map_px = px + (sub_y0 - y0) * scene.width;
            bool has_bridge = false;

            auto draw_poly_list = [&](bool only_route, bool casing_pass, bool bridge_filter, bool match_bridge) {
                for (uint16_t i = 0u; i < scene.poly_count; ++i) {
                    const DrawPoly& p = scene.polys[i];
                    if (p.y_max_px < sub_y0 || p.y_min_px >= map_y1) continue;
                    const bool is_route = (p.kind == static_cast<uint8_t>(PolyKind::ROUTE_MAIN));
                    if (is_route != only_route) continue;
                    const bool is_bridge = (p.flags & 0x01u) != 0u;
                    if (!only_route && is_bridge) has_bridge = true;
                    if (bridge_filter && (is_bridge != match_bridge)) continue;

                    const int32_t core_r = road_half_width_q4(p.kind, view_w_m);
                    const int32_t rad = casing_pass ? (core_r + (is_route ? 32 : 16)) : core_r;
                    const uint16_t col = casing_pass
                        ? (is_route ? th.route_casing : th.road_casing)
                        : road_fill_color(th, p);

                    for (uint16_t v = 0u; v + 1u < p.vert_count; ++v) {
                        const VertexQ4& a = scene.verts[p.first_vert + v];
                        const VertexQ4& b = scene.verts[p.first_vert + v + 1u];
                        draw_capsule_band(map_px, scene.width, sub_y0, sub_h,
                                          a.x_q4, a.y_q4, b.x_q4, b.y_q4,
                                          rad, col, swap_bytes);
                    }
                }
            };

            // Layer 1: ground roads casing -> fill
            draw_poly_list(false, true, true, false);
            draw_poly_list(false, false, true, false);
            // Layer 2: bridges casing -> fill (only when a bridge is actually in this band)
            if (has_bridge) {
                draw_poly_list(false, true, true, true);
                draw_poly_list(false, false, true, true);
            }
            // Layer 3: main route thick casing -> bright core (P0 anti-double-line)
            draw_poly_list(true, true, false, false);
            draw_poly_list(true, false, false, false);

            // Layer 4: road labels (centered around x_px, halo + text)
            for (uint8_t l = 0u; l < scene.label_count; ++l) {
                const DrawLabel& dl = scene.labels[l];
                if (dl.y_px + 8 < sub_y0 || dl.y_px - 22 >= map_y1) continue;
                const int lx = dl.x_px - dl.half_w;
                static constexpr int8_t kHalo[4][2] = {{-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
                for (const auto& d : kHalo) {
                    draw_text_band(map_px, scene.width, sub_y0, sub_h, lx + d[0], dl.y_px + d[1],
                                   kFontVn16, dl.text, dl.len, th.label_halo, swap_bytes);
                }
                draw_text_band(map_px, scene.width, sub_y0, sub_h, lx, dl.y_px,
                               kFontVn16, dl.text, dl.len, th.label_text, swap_bytes);
            }

            // Layer 5: vehicle chevron (rotates with vehicle heading when in North-Up mode)
            if (scene.veh_draw_y + 20 >= sub_y0 && scene.veh_draw_y - 20 < map_y1 &&
                scene.veh_draw_x + 20 >= 0 && scene.veh_draw_x - 20 < scene.width) {
                const int32_t ch_sin = sin_q15(scene.veh_draw_hdg_cdeg);
                const int32_t ch_cos = cos_q15(scene.veh_draw_hdg_cdeg);
                // tip, left, notch, right in Q4 pixels around the vehicle; outline first, then fill
                static constexpr int16_t kShape[2][4][2] = {
                    {{0, -256}, {-192, 192}, {0, 96}, {192, 192}},
                    {{0, -192}, {-132, 132}, {0, 58}, {132, 132}},
                };
                for (int k = 0; k < 2; ++k) {
                    int32_t x[4], y[4];
                    for (int i = 0; i < 4; ++i) {
                        // Screen +y is down; clockwise heading rotates (0, -r) -> (+sin, -cos)*r
                        const int32_t dx = kShape[k][i][0];
                        const int32_t dy = kShape[k][i][1];
                        x[i] = scene.veh_draw_x * 16 + ((dx * ch_cos - dy * ch_sin) >> 15);
                        y[i] = scene.veh_draw_y * 16 + ((dx * ch_sin + dy * ch_cos) >> 15);
                    }
                    const uint16_t col = (k == 0) ? th.veh_casing : th.veh_fill;
                    draw_triangle_band(map_px, scene.width, sub_y0, sub_h, x[0], y[0], x[1], y[1], x[2], y[2], col, swap_bytes);
                    draw_triangle_band(map_px, scene.width, sub_y0, sub_h, x[0], y[0], x[2], y[2], x[3], y[3], col, swap_bytes);
                    // Cover the soft seam between the two halves
                    draw_capsule_band(map_px, scene.width, sub_y0, sub_h, (3 * x[0] + x[2]) / 4, (3 * y[0] + y[2]) / 4,
                                      (x[0] + 7 * x[2]) / 8, (y[0] + 7 * y[2]) / 8, 14, col, swap_bytes);
                }
            }
        }
    }

    // Layer 6: HUD overlays (top banner, bottom trip bar, off-route/GPS alerts, or full-screen idle/arrow/arrived)
    render_hud_band(scene, y0, h, px, swap_bytes);
}

} // namespace motonav
