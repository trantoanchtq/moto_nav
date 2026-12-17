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
        case PolyKind::ROUTE_MAIN:  return 80; // 10 px core (+ 2px casing each side = 14 px total)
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
    const int32_t min_y_px = ((x0_q4 == x1_q4 && y0_q4 == y1_q4) ? y0_q4 : ((y0_q4 < y1_q4) ? y0_q4 : y1_q4)) - aa_pad_q4;
    const int32_t max_y_px = ((y0_q4 > y1_q4) ? y0_q4 : y1_q4) + aa_pad_q4;
    const int py_start = (min_y_px >> 4);
    const int py_end = (max_y_px + 15) >> 4;
    if (py_end < y0 || py_start >= y0 + h) return;

    const int32_t min_x_px = (((x0_q4 < x1_q4) ? x0_q4 : x1_q4) - aa_pad_q4) >> 4;
    const int32_t max_x_px = (((x0_q4 > x1_q4) ? x0_q4 : x1_q4) + aa_pad_q4 + 15) >> 4;
    if (max_x_px < 0 || min_x_px >= w) return;

    const int sy0 = (py_start < y0) ? y0 : py_start;
    const int sy1 = (py_end >= y0 + h) ? (y0 + h - 1) : py_end;
    const int sx_clamp0 = (min_x_px < 0) ? 0 : min_x_px;
    const int sx_clamp1 = (max_x_px >= w) ? (w - 1) : max_x_px;

    const int32_t vx = x1_q4 - x0_q4;
    const int32_t vy = y1_q4 - y0_q4;
    const int64_t len2 = static_cast<int64_t>(vx) * vx + static_cast<int64_t>(vy) * vy;

    const int64_t r_inner_q4 = (radius_q4 > 8) ? (radius_q4 - 8) : 0;
    const int64_t r_outer_q4 = radius_q4 + 8;
    const int64_t r_in2 = r_inner_q4 * r_inner_q4;
    const int64_t r_out2 = r_outer_q4 * r_outer_q4;

    const uint16_t solid_px = store_px(color_native, swap_bytes);

    // Analytic horizontal span per scanline:
    // For any y, point on segment has x_seg(t) = x0 + t*vx; dist to segment <= r_outer.
    // Exact horizontal span on scanline y is intersection of segment +/- horizontal extent.
    // Using exact projection in x when dy != 0 gives tight span [x_l, x_r] -> O(width) instead of O(bbox^2).
    const int32_t adx = abs_i32(vx);
    const int32_t ady = abs_i32(vy);
    const int32_t horiz_pad_px = ((radius_q4 + 24) >> 4) + 1;

    for (int py = sy0; py <= sy1; ++py) {
        const int32_t py_q4 = (py << 4) + 8;
        int span_x0 = sx_clamp0;
        int span_x1 = sx_clamp1;

        if (len2 > 0 && ady > 0) {
            // Compute segment x-range overlapping [py_q4 - r_outer, py_q4 + r_outer]
            const int32_t y_lo = py_q4 - static_cast<int32_t>(r_outer_q4);
            const int32_t y_hi = py_q4 + static_cast<int32_t>(r_outer_q4);
            // Map y_lo..y_hi onto t in [0..1024]
            int64_t t0_q10 = (static_cast<int64_t>(y_lo - y0_q4) * 1024) / vy;
            int64_t t1_q10 = (static_cast<int64_t>(y_hi - y0_q4) * 1024) / vy;
            if (t0_q10 > t1_q10) {
                const int64_t tmp = t0_q10;
                t0_q10 = t1_q10;
                t1_q10 = tmp;
            }
            if (t0_q10 < 0) t0_q10 = 0;
            if (t1_q10 > 1024) t1_q10 = 1024;
            if (t0_q10 > 1024 || t1_q10 < 0) {
                // Still might touch endpoint cap? Already handled by clamping t to [0,1024]
            }
            const int32_t x_a = x0_q4 + static_cast<int32_t>((t0_q10 * vx) >> 10);
            const int32_t x_b = x0_q4 + static_cast<int32_t>((t1_q10 * vx) >> 10);
            const int32_t lo_x = ((x_a < x_b) ? x_a : x_b) >> 4;
            const int32_t hi_x = (((x_a > x_b) ? x_a : x_b) >> 4);
            const int lx = lo_x - horiz_pad_px;
            const int rx = hi_x + horiz_pad_px;
            if (lx > span_x0) span_x0 = lx;
            if (rx < span_x1) span_x1 = rx;
        } else if (len2 > 0 && adx > 0) {
            // Near-horizontal segment
            if (py_q4 < ((y0_q4 < y1_q4 ? y0_q4 : y1_q4) - r_outer_q4) ||
                py_q4 > ((y0_q4 > y1_q4 ? y0_q4 : y1_q4) + r_outer_q4)) {
                continue;
            }
        }

        if (span_x0 > span_x1) continue;

        uint16_t* row = band_px + (py - y0) * w;
        const int32_t dy0 = py_q4 - y0_q4;
        const int64_t dot_y = static_cast<int64_t>(dy0) * vy;

        for (int px = span_x0; px <= span_x1; ++px) {
            const int32_t px_q4 = (px << 4) + 8;
            const int32_t dx0 = px_q4 - x0_q4;
            int64_t dist2 = 0;

            if (len2 == 0) {
                dist2 = static_cast<int64_t>(dx0) * dx0 + static_cast<int64_t>(dy0) * dy0;
            } else {
                const int64_t dot = static_cast<int64_t>(dx0) * vx + dot_y;
                if (dot <= 0) {
                    dist2 = static_cast<int64_t>(dx0) * dx0 + static_cast<int64_t>(dy0) * dy0;
                } else if (dot >= len2) {
                    const int32_t dx1 = px_q4 - x1_q4;
                    const int32_t dy1 = py_q4 - y1_q4;
                    dist2 = static_cast<int64_t>(dx1) * dx1 + static_cast<int64_t>(dy1) * dy1;
                } else {
                    // Perpendicular distance squared = |p0 x v|^2 / |v|^2
                    const int64_t cross = static_cast<int64_t>(dx0) * vy - static_cast<int64_t>(dy0) * vx;
                    const int64_t abs_cross = (cross < 0) ? -cross : cross;
                    // Use sqrt-free check when cross fits, else scale down
                    if (abs_cross < 3000000000LL) {
                        dist2 = (abs_cross * abs_cross) / len2;
                    } else {
                        const int64_t cs = abs_cross >> 8;
                        const int64_t l2s = (len2 >> 16) ? (len2 >> 16) : 1;
                        dist2 = (cs * cs) / l2s;
                    }
                }
            }

            if (dist2 <= r_in2) {
                row[px] = solid_px;
            } else if (dist2 < r_out2) {
                const uint32_t d_q4 = isqrt64(static_cast<uint64_t>(dist2));
                const int32_t rem = static_cast<int32_t>(r_outer_q4) - static_cast<int32_t>(d_q4);
                const int32_t a = clamp_i32((rem * 15) / 16, 0, 15);
                if (a > 0) {
                    const uint16_t bg = swap_bytes ? swap_rgb565(row[px]) : row[px];
                    row[px] = store_px(blend565(bg, color_native, static_cast<uint8_t>(a)), swap_bytes);
                }
            }
        }
    }
}

void draw_triangle_band(uint16_t* band_px, int w, int y0, int h,
                        int x0, int y0_p, int x1, int y1_p, int x2, int y2_p,
                        uint16_t color_native, bool swap_bytes) noexcept {
    if (!band_px) return;
    int min_y = y0_p; if (y1_p < min_y) min_y = y1_p; if (y2_p < min_y) min_y = y2_p;
    int max_y = y0_p; if (y1_p > max_y) max_y = y1_p; if (y2_p > max_y) max_y = y2_p;
    int min_x = x0; if (x1 < min_x) min_x = x1; if (x2 < min_x) min_x = x2;
    int max_x = x0; if (x1 > max_x) max_x = x1; if (x2 > max_x) max_x = x2;

    if (max_y < y0 || min_y >= y0 + h || max_x < 0 || min_x >= w) return;
    if (min_y < y0) min_y = y0;
    if (max_y >= y0 + h) max_y = y0 + h - 1;
    if (min_x < 0) min_x = 0;
    if (max_x >= w) max_x = w - 1;

    const int area = (x1 - x0) * (y2_p - y0_p) - (y1_p - y0_p) * (x2 - x0);
    if (area == 0) return;
    const int sign = (area > 0) ? 1 : -1;
    const uint16_t solid_px = store_px(color_native, swap_bytes);

    for (int py = min_y; py <= max_y; ++py) {
        uint16_t* row = band_px + (py - y0) * w;
        for (int px = min_x; px <= max_x; ++px) {
            const int e0 = ((x1 - x0) * (py - y0_p) - (y1_p - y0_p) * (px - x0)) * sign;
            const int e1 = ((x2 - x1) * (py - y1_p) - (y2_p - y1_p) * (px - x1)) * sign;
            const int e2 = ((x0 - x2) * (py - y2_p) - (y0_p - y2_p) * (px - x2)) * sign;
            if (e0 >= 0 && e1 >= 0 && e2 >= 0) {
                row[px] = solid_px;
            }
        }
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

    // Layout geometry for 240x320 (scales cleanly for S3 466x466 too)
    if (screen_h >= 400) {
        scene.map_y0 = 104;
        scene.map_y1 = screen_h - 42;
    } else {
        scene.map_y0 = 76;
        scene.map_y1 = screen_h - 32;
    }
    scene.veh_px_x = screen_w / 2;
    scene.veh_px_y = scene.map_y0 + ((scene.map_y1 - scene.map_y0) * 68) / 100;
    scene.veh_draw_x = scene.veh_px_x;
    scene.veh_draw_y = scene.veh_px_y;
    scene.veh_draw_hdg_cdeg = state.north_up ? pose.heading_cdeg : 0u;

    if (scene.screen_mode != 1u || !pose.valid) {
        return;
    }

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

            if (scene.label_count < kMaxDrawLabels && llen > 0u) {
                int16_t sx_q4 = 0, sy_q4 = 0;
                project_point(base_x + lx, base_y + ly, sx_q4, sy_q4);
                const int16_t px = static_cast<int16_t>(sx_q4 >> 4);
                const int16_t py = static_cast<int16_t>(sy_q4 >> 4);
                if (px >= -20 && px < screen_w + 20 && py >= scene.map_y0 + 14 && py < scene.map_y1 - 8) {
                    DrawLabel& dl = scene.labels[scene.label_count++];
                    dl.x_px = px;
                    dl.y_px = py;
                    dl.len = llen;
                    std::memcpy(dl.text, text_buf, llen + 1u);
                }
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
        const int band_y1 = y0 + h - 1;
        const int map_y0 = (y0 < scene.map_y0) ? scene.map_y0 : y0;
        const int map_y1 = (y0 + h > scene.map_y1) ? scene.map_y1 : (y0 + h);

        if (map_y0 < map_y1) {
            const uint16_t view_w_m = scene.pose.view_width_m;
            const int sub_y0 = map_y0;
            const int sub_h = map_y1 - map_y0;
            uint16_t* map_px = px + (sub_y0 - y0) * scene.width;

            auto draw_poly_list = [&](bool only_route, bool casing_pass, bool bridge_filter, bool match_bridge) {
                for (uint16_t i = 0u; i < scene.poly_count; ++i) {
                    const DrawPoly& p = scene.polys[i];
                    if (p.y_max_px < sub_y0 || p.y_min_px >= map_y1) continue;
                    const bool is_route = (p.kind == static_cast<uint8_t>(PolyKind::ROUTE_MAIN));
                    if (is_route != only_route) continue;
                    const bool is_bridge = (p.flags & 0x01u) != 0u;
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
            // Layer 2: bridges casing -> fill
            draw_poly_list(false, true, true, true);
            draw_poly_list(false, false, true, true);
            // Layer 3: main route thick casing -> bright core (P0 anti-double-line)
            draw_poly_list(true, true, false, false);
            draw_poly_list(true, false, false, false);

            // Layer 4: road labels (centered around x_px, halo + text)
            for (uint8_t l = 0u; l < scene.label_count; ++l) {
                const DrawLabel& dl = scene.labels[l];
                if (dl.y_px + 8 < sub_y0 || dl.y_px - 22 >= map_y1) continue;
                const int tw = measure_text_px(kFontVn16, dl.text, dl.len);
                const int lx = dl.x_px - (tw / 2);
                draw_text_band(map_px, scene.width, sub_y0, sub_h, lx + 1, dl.y_px + 1,
                               kFontVn16, dl.text, dl.len, th.label_halo, swap_bytes);
                draw_text_band(map_px, scene.width, sub_y0, sub_h, lx, dl.y_px,
                               kFontVn16, dl.text, dl.len, th.label_text, swap_bytes);
            }

            // Layer 5: vehicle chevron (rotates with vehicle heading when in North-Up mode)
            if (scene.veh_draw_y + 16 >= sub_y0 && scene.veh_draw_y - 16 < map_y1 &&
                scene.veh_draw_x + 16 >= 0 && scene.veh_draw_x - 16 < scene.width) {
                const int vx = scene.veh_draw_x;
                const int vy = scene.veh_draw_y;
                const int32_t ch_sin = sin_q15(scene.veh_draw_hdg_cdeg);
                const int32_t ch_cos = cos_q15(scene.veh_draw_hdg_cdeg);
                auto rot_pt = [&](int dx, int dy, int& ox, int& oy) {
                    // Screen +y is down; clockwise heading rotates (0, -r) -> (+sin, -cos)*r
                    ox = vx + ((dx * ch_cos - dy * ch_sin) >> 15);
                    oy = vy + ((dx * ch_sin + dy * ch_cos) >> 15);
                };
                int tx, ty, lx, ly, bx, by, rx, ry;
                rot_pt(0, -12, tx, ty); rot_pt(-10, 9, lx, ly); rot_pt(0, 4, bx, by); rot_pt(10, 9, rx, ry);
                draw_triangle_band(map_px, scene.width, sub_y0, sub_h, tx, ty, lx, ly, bx, by, th.veh_casing, swap_bytes);
                draw_triangle_band(map_px, scene.width, sub_y0, sub_h, tx, ty, bx, by, rx, ry, th.veh_casing, swap_bytes);
                rot_pt(0, -9, tx, ty); rot_pt(-7, 6, lx, ly); rot_pt(0, 2, bx, by); rot_pt(7, 6, rx, ry);
                draw_triangle_band(map_px, scene.width, sub_y0, sub_h, tx, ty, lx, ly, bx, by, th.veh_fill, swap_bytes);
                draw_triangle_band(map_px, scene.width, sub_y0, sub_h, tx, ty, bx, by, rx, ry, th.veh_fill, swap_bytes);
            }
        }
        (void)band_y1;
    }

    // Layer 6: HUD overlays (top banner, bottom trip bar, off-route/GPS alerts, or full-screen idle/arrow/arrived)
    render_hud_band(scene, y0, h, px, swap_bytes);
}

} // namespace motonav
