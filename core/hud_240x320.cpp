#include "hud_240x320.hpp"
#include "font_vn.hpp"
#include "sign_icons.hpp"

#include <cstdio>
#include <cstring>

namespace motonav {

namespace {

inline void format_dist_text(uint32_t dist_m, char* buf, size_t cap) noexcept {
    if (dist_m < 1000u) {
        std::snprintf(buf, cap, "%u m", static_cast<unsigned>(dist_m));
    } else if (dist_m < 10000u) {
        const unsigned km = static_cast<unsigned>(dist_m / 1000u);
        const unsigned tenth = static_cast<unsigned>((dist_m % 1000u) / 100u);
        std::snprintf(buf, cap, "%u.%u km", km, tenth);
    } else {
        std::snprintf(buf, cap, "%u km", static_cast<unsigned>((dist_m + 500u) / 1000u));
    }
}

void draw_maneuver_icon(uint16_t* band_px, int w, int y0, int h,
                        int cx, int cy, int size, uint8_t type, uint8_t exit_no,
                        uint16_t color, uint16_t bg_color, bool swap_bytes) noexcept {
    const int32_t stem_r = (size >= 40) ? 48 : 32; // 2..3 px radius
    const int32_t half = size / 2;
    const int32_t q_cx = cx * 16;
    const int32_t q_cy = cy * 16;
    const int32_t q_bot = (cy + half - 2) * 16;
    const int32_t q_top = (cy - half + 4) * 16;

    auto draw_head = [&](int hx, int hy, int dx, int dy) {
        // Orthogonal perpendicular
        const int px = -dy;
        const int py = dx;
        draw_triangle_band(band_px, w, y0, h,
                           hx + dx * 6, hy + dy * 6,
                           hx - dx * 3 + px * 6, hy - dy * 3 + py * 6,
                           hx - dx * 3 - px * 6, hy - dy * 3 - py * 6,
                           color, swap_bytes);
    };

    switch (type) {
        case MAN_LEFT:
        case MAN_ALLEY_LEFT: {
            draw_capsule_band(band_px, w, y0, h, q_cx + 48, q_bot, q_cx + 48, q_cy - 32, stem_r, color, swap_bytes);
            draw_capsule_band(band_px, w, y0, h, q_cx + 48, q_cy - 32, (cx - half + 8) * 16, q_cy - 32, stem_r, color, swap_bytes);
            draw_head(cx - half + 8, cy - 2, -1, 0);
            break;
        }
        case MAN_RIGHT:
        case MAN_ALLEY_RIGHT: {
            draw_capsule_band(band_px, w, y0, h, q_cx - 48, q_bot, q_cx - 48, q_cy - 32, stem_r, color, swap_bytes);
            draw_capsule_band(band_px, w, y0, h, q_cx - 48, q_cy - 32, (cx + half - 8) * 16, q_cy - 32, stem_r, color, swap_bytes);
            draw_head(cx + half - 8, cy - 2, 1, 0);
            break;
        }
        case MAN_SLIGHT_LEFT: {
            draw_capsule_band(band_px, w, y0, h, q_cx + 32, q_bot, q_cx + 32, q_cy, stem_r, color, swap_bytes);
            draw_capsule_band(band_px, w, y0, h, q_cx + 32, q_cy, (cx - half + 10) * 16, q_top + 32, stem_r, color, swap_bytes);
            draw_head(cx - half + 10, cy - half + 6, -1, -1);
            break;
        }
        case MAN_SLIGHT_RIGHT: {
            draw_capsule_band(band_px, w, y0, h, q_cx - 32, q_bot, q_cx - 32, q_cy, stem_r, color, swap_bytes);
            draw_capsule_band(band_px, w, y0, h, q_cx - 32, q_cy, (cx + half - 10) * 16, q_top + 32, stem_r, color, swap_bytes);
            draw_head(cx + half - 10, cy - half + 6, 1, -1);
            break;
        }
        case MAN_SHARP_LEFT:
        case MAN_UTURN_LEFT: {
            draw_capsule_band(band_px, w, y0, h, q_cx + 64, q_bot, q_cx + 64, q_top + 64, stem_r, color, swap_bytes);
            draw_capsule_band(band_px, w, y0, h, q_cx + 64, q_top + 64, q_cx - 64, q_top + 64, stem_r, color, swap_bytes);
            draw_capsule_band(band_px, w, y0, h, q_cx - 64, q_top + 64, q_cx - 64, q_cy + 48, stem_r, color, swap_bytes);
            draw_head(cx - 4, cy + 4, 0, 1);
            break;
        }
        case MAN_SHARP_RIGHT:
        case MAN_UTURN_RIGHT: {
            draw_capsule_band(band_px, w, y0, h, q_cx - 64, q_bot, q_cx - 64, q_top + 64, stem_r, color, swap_bytes);
            draw_capsule_band(band_px, w, y0, h, q_cx - 64, q_top + 64, q_cx + 64, q_top + 64, stem_r, color, swap_bytes);
            draw_capsule_band(band_px, w, y0, h, q_cx + 64, q_top + 64, q_cx + 64, q_cy + 48, stem_r, color, swap_bytes);
            draw_head(cx + 4, cy + 4, 0, 1);
            break;
        }
        case MAN_ROUNDABOUT: {
            draw_capsule_band(band_px, w, y0, h, q_cx, q_cy, q_cx, q_cy, (half - 6) * 16, color, swap_bytes);
            draw_capsule_band(band_px, w, y0, h, q_cx, q_cy, q_cx, q_cy, (half - 11) * 16, bg_color, swap_bytes);
            draw_capsule_band(band_px, w, y0, h, q_cx, q_bot, q_cx, q_cy + (half - 9) * 16, stem_r, color, swap_bytes);
            if (exit_no > 0u && exit_no < 10u) {
                char eb[4] = {static_cast<char>('0' + exit_no), '\0', 0, 0};
                const int tw = measure_text_px(kFontVn16, eb, 1u);
                draw_text_band(band_px, w, y0, h, cx - tw / 2, cy + 6, kFontVn16, eb, 1u, color, swap_bytes);
            }
            break;
        }
        case MAN_ARRIVE: {
            draw_capsule_band(band_px, w, y0, h, q_cx, q_cy - 32, q_cx, q_cy - 32, (half - 8) * 16, color, swap_bytes);
            draw_capsule_band(band_px, w, y0, h, q_cx, q_cy - 32, q_cx, q_cy - 32, 48, bg_color, swap_bytes);
            draw_capsule_band(band_px, w, y0, h, q_cx, q_cy + 48, q_cx, q_bot, stem_r, color, swap_bytes);
            break;
        }
        default: { // STRAIGHT / DEPART
            draw_capsule_band(band_px, w, y0, h, q_cx, q_bot, q_cx, q_top + 64, stem_r, color, swap_bytes);
            draw_head(cx, cy - half + 8, 0, -1);
            break;
        }
    }
}

void draw_bottom_trip_bar(const FrameScene& scene, int y0, int h,
                          uint16_t* band_px, bool swap_bytes) noexcept {
    const ThemeColors& th = get_theme(scene.theme);
    const int bar_h = 32;
    const int bar_y = scene.height - bar_h;
    if (y0 + h <= bar_y || y0 >= scene.height) return;

    fill_rect_band(band_px, scene.width, y0, h, 0, bar_y, scene.width, bar_h, th.hud_bg, swap_bytes);
    fill_rect_band(band_px, scene.width, y0, h, 0, bar_y, scene.width, 1, th.hud_border, swap_bytes);

    const int base_y = bar_y + 22;
    const uint32_t v_kmh = (static_cast<uint32_t>(scene.pose.speed_cmps) * 36u + 500u) / 1000u;
    const bool overspeed = scene.has_traffic_sign &&
                           is_traffic_overspeed(scene.traffic_sign, scene.pose.speed_cmps);

    char spd_buf[20];
    std::snprintf(spd_buf, sizeof(spd_buf), "%u km/h", static_cast<unsigned>(v_kmh));
    draw_text_band(band_px, scene.width, y0, h, 8, base_y,
                   kFontVn16, spd_buf, std::strlen(spd_buf),
                   overspeed ? th.hud_danger : th.hud_accent, swap_bytes, 86);

    if (scene.has_trip) {
        char rem_buf[20];
        format_dist_text(scene.trip.rem_dist_m, rem_buf, sizeof(rem_buf));
        const int rw = measure_text_px(kFontVn16, rem_buf, std::strlen(rem_buf));
        draw_text_band(band_px, scene.width, y0, h, (scene.width - rw) / 2, base_y,
                       kFontVn16, rem_buf, std::strlen(rem_buf), th.hud_text, swap_bytes);

        char right_buf[20];
        if (scene.trip.now_min < 1440u) {
            std::snprintf(right_buf, sizeof(right_buf), "%02u:%02u",
                          static_cast<unsigned>(scene.trip.now_min / 60u),
                          static_cast<unsigned>(scene.trip.now_min % 60u));
        } else if (scene.trip.phone_bat <= 100u) {
            std::snprintf(right_buf, sizeof(right_buf), "%u%%", static_cast<unsigned>(scene.trip.phone_bat));
        } else {
            right_buf[0] = '\0';
        }
        if (right_buf[0] != '\0') {
            const int tw = measure_text_px(kFontVn16, right_buf, std::strlen(right_buf));
            draw_text_band(band_px, scene.width, y0, h, scene.width - tw - 8, base_y,
                           kFontVn16, right_buf, std::strlen(right_buf), th.hud_subtext, swap_bytes);
        }
    }
}

void draw_lane_bar(const FrameScene& scene, int y0, int h, int bar_y,
                   uint16_t* band_px, bool swap_bytes) noexcept {
    if (!scene.has_lane_info || scene.lane_info.count == 0u || scene.lane_info.count > 8u) return;
    const int bar_h = 36;
    if (y0 + h <= bar_y || y0 >= bar_y + bar_h) return;

    const ThemeColors& th = get_theme(scene.theme);
    const LaneInfoMsg& li = scene.lane_info;

    fill_rect_band(band_px, scene.width, y0, h, 0, bar_y, scene.width, bar_h, th.hud_bg, swap_bytes);
    fill_rect_band(band_px, scene.width, y0, h, 0, bar_y + bar_h - 1, scene.width, 1, th.hud_border, swap_bytes);

    int left_x = 4;
    if (li.dist_m > 0u) {
        char dbuf[16];
        std::snprintf(dbuf, sizeof(dbuf), "%um", static_cast<unsigned>(li.dist_m));
        const int dw = measure_text_px(kFontVn16, dbuf, std::strlen(dbuf));
        draw_text_band(band_px, scene.width, y0, h, 6, bar_y + 23,
                       kFontVn16, dbuf, std::strlen(dbuf), th.hud_warn, swap_bytes, 64);
        left_x = 10 + dw;
    }

    const int count = static_cast<int>(li.count);
    const int gap = 3;
    const int avail_w = scene.width - left_x - 4;
    int cell_w = (avail_w - (count - 1) * gap) / count;
    if (cell_w > 46) cell_w = 46;
    if (cell_w < 16) cell_w = 16;
    const int total_w = count * cell_w + (count - 1) * gap;
    const int start_x = left_x + ((avail_w - total_w) / 2);
    const int cell_h = 30;
    const int cell_y = bar_y + 3;

    const uint16_t ban_bg = (scene.theme == 1u) ? rgb565(150, 0, 0) : rgb565(112, 16, 22);
    const uint16_t ban_bd = rgb565(255, 72, 72);
    const uint16_t rec_bg = (scene.theme == 1u) ? rgb565(0, 96, 36) : rgb565(12, 68, 36);
    const uint16_t ok_bg  = (scene.theme == 1u) ? rgb565(18, 18, 18) : rgb565(24, 32, 46);
    const uint16_t brt_bar = rgb565(255, 160, 0);
    const uint16_t div_col = rgb565(255, 212, 0);
    const uint16_t white = rgb565(255, 255, 255);

    for (int i = 0; i < count; ++i) {
        const uint8_t entry = li.lanes[i];
        const bool forbid = (entry & LANE_FORBID_MOTO) != 0u;
        const bool rec = !forbid && ((entry & LANE_RECOMMENDED) != 0u);
        const bool brt = (entry & LANE_BUS_BRT) != 0u;

        const int cx0 = start_x + i * (cell_w + gap);
        const uint16_t bg = forbid ? ban_bg : (rec ? rec_bg : ok_bg);
        const uint16_t bd = forbid ? ban_bd : (rec ? th.hud_accent : th.hud_border);

        fill_rect_band(band_px, scene.width, y0, h, cx0, cell_y, cell_w, cell_h, bg, swap_bytes);
        fill_rect_band(band_px, scene.width, y0, h, cx0, cell_y, cell_w, 1, bd, swap_bytes);
        fill_rect_band(band_px, scene.width, y0, h, cx0, cell_y + cell_h - 1, cell_w, 1, bd, swap_bytes);
        fill_rect_band(band_px, scene.width, y0, h, cx0, cell_y, 1, cell_h, bd, swap_bytes);
        fill_rect_band(band_px, scene.width, y0, h, cx0 + cell_w - 1, cell_y, 1, cell_h, bd, swap_bytes);

        if (brt) {
            fill_rect_band(band_px, scene.width, y0, h, cx0 + 1, cell_y + 1, cell_w - 2, 3, brt_bar, swap_bytes);
        }

        const int mx = cx0 + cell_w / 2;
        const int my = cell_y + cell_h / 2 + (brt ? 1 : 0);

        if (forbid) {
            // Bold white X inside red cell — unmistakable forbidden motorcycle lane
            const int rx = (cell_w >= 30) ? 7 : 5;
            const int ry = 7;
            draw_capsule_band(band_px, scene.width, y0, h,
                              (mx - rx) * 16, (my - ry) * 16,
                              (mx + rx) * 16, (my + ry) * 16,
                              24, white, swap_bytes);
            draw_capsule_band(band_px, scene.width, y0, h,
                              (mx + rx) * 16, (my - ry) * 16,
                              (mx - rx) * 16, (my + ry) * 16,
                              24, white, swap_bytes);
        } else {
            const uint16_t arrow_col = rec ? th.hud_accent : white;
            const int stem_bot_q4 = (cell_y + cell_h - 5) * 16;
            const int stem_top_q4 = (cell_y + 7) * 16;
            const int mid_y_q4 = (my + 2) * 16;
            const bool go_str = (entry & LANE_DIR_STRAIGHT) != 0u;
            const bool go_l = (entry & LANE_DIR_LEFT) != 0u;
            const bool go_r = (entry & LANE_DIR_RIGHT) != 0u;
            const bool go_u = (entry & LANE_DIR_UTURN) != 0u;

            if (go_str || (!go_l && !go_r && !go_u)) {
                draw_capsule_band(band_px, scene.width, y0, h, mx * 16, stem_bot_q4, mx * 16, stem_top_q4 + 32, 20, arrow_col, swap_bytes);
                draw_triangle_band(band_px, scene.width, y0, h,
                                   mx, cell_y + 4, mx - 4, cell_y + 10, mx + 4, cell_y + 10,
                                   arrow_col, swap_bytes);
            } else {
                draw_capsule_band(band_px, scene.width, y0, h, mx * 16, stem_bot_q4, mx * 16, mid_y_q4, 20, arrow_col, swap_bytes);
            }
            if (go_l) {
                const int lx = cx0 + 6;
                draw_capsule_band(band_px, scene.width, y0, h, mx * 16, mid_y_q4, (lx + 3) * 16, (my - 3) * 16, 18, arrow_col, swap_bytes);
                draw_triangle_band(band_px, scene.width, y0, h,
                                   lx, my - 4, lx + 6, my - 6, lx + 4, my,
                                   arrow_col, swap_bytes);
            }
            if (go_r) {
                const int rx = cx0 + cell_w - 6;
                draw_capsule_band(band_px, scene.width, y0, h, mx * 16, mid_y_q4, (rx - 3) * 16, (my - 3) * 16, 18, arrow_col, swap_bytes);
                draw_triangle_band(band_px, scene.width, y0, h,
                                   rx, my - 4, rx - 6, my - 6, rx - 4, my,
                                   arrow_col, swap_bytes);
            }
            if (go_u) {
                draw_capsule_band(band_px, scene.width, y0, h, mx * 16, mid_y_q4, (mx - 6) * 16, (my - 4) * 16, 18, arrow_col, swap_bytes);
                draw_capsule_band(band_px, scene.width, y0, h, (mx - 6) * 16, (my - 4) * 16, (mx - 6) * 16, (my + 5) * 16, 18, arrow_col, swap_bytes);
                draw_triangle_band(band_px, scene.width, y0, h,
                                   mx - 6, my + 7, mx - 9, my + 2, mx - 3, my + 2,
                                   arrow_col, swap_bytes);
            }
        }

        // Hard yellow divider between forbidden inner lane and allowed motorcycle lane
        if ((li.flags & LANE_FLAG_DIVIDER) != 0u && i + 1 < count) {
            const bool next_forbid = (li.lanes[i + 1] & LANE_FORBID_MOTO) != 0u;
            if (forbid != next_forbid) {
                fill_rect_band(band_px, scene.width, y0, h, cx0 + cell_w, cell_y - 1, gap, cell_h + 2, div_col, swap_bytes);
            }
        }
    }
}

void draw_speed_limit_sign(const FrameScene& scene, int y0, int h,
                           int cx, int cy, uint16_t* band_px, bool swap_bytes) noexcept {
    if (!scene.has_traffic_sign || scene.traffic_sign.speed_limit_kmh == 0u) return;
    if (y0 + h <= cy - 20 || y0 >= cy + 20) return;

    const bool overspeed = is_traffic_overspeed(scene.traffic_sign, scene.pose.speed_cmps);
    const bool flash_red = overspeed && scene.blink_phase;
    const uint16_t red = rgb565(228, 28, 36);
    const uint16_t inner_bg = flash_red ? red : rgb565(255, 255, 255);
    const uint16_t text_col = flash_red ? rgb565(255, 255, 255) : rgb565(12, 14, 18);

    // Vector circle via zero-length capsule (0 KB icon Flash)
    draw_capsule_band(band_px, scene.width, y0, h, cx * 16, cy * 16, cx * 16, cy * 16,
                      19 * 16, red, swap_bytes);
    draw_capsule_band(band_px, scene.width, y0, h, cx * 16, cy * 16, cx * 16, cy * 16,
                      14 * 16, inner_bg, swap_bytes);

    char buf[8];
    std::snprintf(buf, sizeof(buf), "%u", static_cast<unsigned>(scene.traffic_sign.speed_limit_kmh));
    const FontFace& f = (scene.traffic_sign.speed_limit_kmh >= 100u) ? kFontVn16 : kFontVn22;
    const int tw = measure_text_px(f, buf, std::strlen(buf));
    const int dy = (scene.traffic_sign.speed_limit_kmh >= 100u) ? 6 : 8;
    draw_text_band(band_px, scene.width, y0, h, cx - tw / 2, cy + dy,
                   f, buf, std::strlen(buf), text_col, swap_bytes);
}

void draw_sign_alert_cards(const FrameScene& scene, int y0, int h, int start_y,
                           uint16_t* band_px, bool swap_bytes) noexcept {
    if (!scene.has_traffic_sign || scene.traffic_sign.alert_count == 0u) return;
    const ThemeColors& th = get_theme(scene.theme);

    struct ActiveAlert {
        uint8_t sign_type;
        uint16_t dist_m;
    };
    ActiveAlert active[3] = {};
    int n_active = 0;
    const uint8_t cnt = (scene.traffic_sign.alert_count <= 3u) ? scene.traffic_sign.alert_count : 3u;
    for (uint8_t i = 0u; i < cnt; ++i) {
        uint16_t dm = 0u;
        if (eval_traffic_alert_dist(scene.traffic_sign.alerts[i], scene.pose.s_cur_dm, dm)) {
            active[n_active++] = ActiveAlert{scene.traffic_sign.alerts[i].sign_type, dm};
        }
    }
    if (n_active == 0) return;

    // Sort closest first (at most 3 elements)
    for (int i = 0; i < n_active; ++i) {
        for (int j = i + 1; j < n_active; ++j) {
            if (active[j].dist_m < active[i].dist_m) {
                const ActiveAlert tmp = active[i];
                active[i] = active[j];
                active[j] = tmp;
            }
        }
    }

    const int max_cards = (n_active < 2) ? n_active : 2;
    const int card_w = 78;
    const int card_h = 28;
    const int card_x = 5;

    for (int k = 0; k < max_cards; ++k) {
        const int cy = start_y + k * (card_h + 4);
        if (y0 + h <= cy || y0 >= cy + card_h) continue;
        const uint8_t st = active[k].sign_type;
        const bool is_red = (st == SIGN_CAM_RED_LIGHT || st == SIGN_CAM_SPEED || st == SIGN_NO_MOTO_AHEAD);
        const uint16_t bd = is_red ? th.hud_danger : th.hud_warn;

        fill_rect_band(band_px, scene.width, y0, h, card_x, cy, card_w, card_h, th.hud_bg, swap_bytes);
        fill_rect_band(band_px, scene.width, y0, h, card_x, cy, card_w, 1, bd, swap_bytes);
        fill_rect_band(band_px, scene.width, y0, h, card_x, cy + card_h - 1, card_w, 1, bd, swap_bytes);
        fill_rect_band(band_px, scene.width, y0, h, card_x, cy, 1, card_h, bd, swap_bytes);
        fill_rect_band(band_px, scene.width, y0, h, card_x + card_w - 1, cy, 1, card_h, bd, swap_bytes);

        draw_sign_icon_24_band(band_px, scene.width, y0, h, card_x + 3, cy + 2, st, swap_bytes);

        char dbuf[12];
        std::snprintf(dbuf, sizeof(dbuf), "%um", static_cast<unsigned>(active[k].dist_m));
        draw_text_band(band_px, scene.width, y0, h, card_x + 30, cy + 20,
                       kFontVn16, dbuf, std::strlen(dbuf), th.hud_text, swap_bytes, card_x + card_w - 3);
    }
}

bool draw_status_warning_strip(const FrameScene& scene, int y0, int h, int wy,
                               uint16_t* band_px, bool swap_bytes) noexcept {
    const ThemeColors& th = get_theme(scene.theme);
    const char* warn_text = nullptr;
    uint16_t warn_bg = th.hud_warn;
    if (scene.pose.off_route) {
        warn_text = "LỆCH TUYẾN – TÍNH LẠI";
        warn_bg = th.hud_danger;
    } else if (scene.pose.gps_lost) {
        warn_text = "MẤT ĐỊNH VỊ GPS";
        warn_bg = th.hud_danger;
    } else if (scene.pose.is_stale) {
        warn_text = "TÍN HIỆU GPS CŨ";
        warn_bg = th.hud_warn;
    }
    if (!warn_text) return false;

    const int wh = 22;
    fill_rect_band(band_px, scene.width, y0, h, 6, wy, scene.width - 12, wh, warn_bg, swap_bytes);
    const int tw = measure_text_px(kFontVn16, warn_text, std::strlen(warn_text));
    draw_text_band(band_px, scene.width, y0, h, (scene.width - tw) / 2, wy + 17,
                   kFontVn16, warn_text, std::strlen(warn_text), rgb565(255, 255, 255), swap_bytes, scene.width - 10);
    return true;
}

} // namespace

void render_hud_band(const FrameScene& scene, int y0, int h,
                     uint16_t* band_px, bool swap_bytes) noexcept {
    const ThemeColors& th = get_theme(scene.theme);

    if (scene.screen_mode == 0u) {
        // Idle / Clock screen
        char clock_buf[16] = "--:--";
        if (scene.has_trip && scene.trip.now_min < 1440u) {
            std::snprintf(clock_buf, sizeof(clock_buf), "%02u:%02u",
                          static_cast<unsigned>(scene.trip.now_min / 60u),
                          static_cast<unsigned>(scene.trip.now_min % 60u));
        }
        const int cw = measure_text_px(kFontHud44, clock_buf, std::strlen(clock_buf));
        draw_text_band(band_px, scene.width, y0, h, (scene.width - cw) / 2, scene.height / 2 - 8,
                       kFontHud44, clock_buf, std::strlen(clock_buf), th.hud_text, swap_bytes);

        const char* sub = scene.pose.valid ? "Sẵn sàng dẫn đường" : "MotoNav v2.1 – Chờ iPhone";
        const int sw = measure_text_px(kFontVn16, sub, std::strlen(sub));
        draw_text_band(band_px, scene.width, y0, h, (scene.width - sw) / 2, scene.height / 2 + 28,
                       kFontVn16, sub, std::strlen(sub), th.hud_subtext, swap_bytes);
        return;
    }

    if (scene.screen_mode == 2u || scene.screen_mode == 3u) {
        // Big Arrow (2) or Arrived (3)
        const uint8_t mtype = (scene.screen_mode == 3u)
            ? static_cast<uint8_t>(MAN_ARRIVE)
            : (scene.has_maneuver ? scene.maneuver.type : static_cast<uint8_t>(MAN_STRAIGHT));
        draw_maneuver_icon(band_px, scene.width, y0, h,
                           scene.width / 2, 74, 72, mtype,
                           scene.has_maneuver ? scene.maneuver.exit_or_mod : 0u,
                           th.hud_accent, th.bg, swap_bytes);

        char dist_buf[24];
        if (scene.screen_mode == 3u) {
            std::snprintf(dist_buf, sizeof(dist_buf), "ĐÃ ĐẾN NƠI");
            const int tw = measure_text_px(kFontVn22, dist_buf, std::strlen(dist_buf));
            draw_text_band(band_px, scene.width, y0, h, (scene.width - tw) / 2, 166,
                           kFontVn22, dist_buf, std::strlen(dist_buf), th.hud_accent, swap_bytes);
        } else {
            format_dist_text(scene.pose.dist_to_turn_m, dist_buf, sizeof(dist_buf));
            const int dw = measure_text_px(kFontHud44, dist_buf, std::strlen(dist_buf));
            draw_text_band(band_px, scene.width, y0, h, (scene.width - dw) / 2, 172,
                           kFontHud44, dist_buf, std::strlen(dist_buf), th.hud_text, swap_bytes);
        }

        if (scene.has_maneuver && scene.maneuver.name_len > 0u) {
            draw_text_band(band_px, scene.width, y0, h, 12, 192,
                           kFontVn22, scene.maneuver.street, scene.maneuver.name_len,
                           th.hud_subtext, swap_bytes, scene.width - 12);
        }
        draw_status_warning_strip(scene, y0, h, 2, band_px, swap_bytes);
        if (scene.has_lane_info && scene.lane_info.count > 0u) {
            draw_lane_bar(scene, y0, h, scene.height - 32 - 36, band_px, swap_bytes);
        }
        draw_speed_limit_sign(scene, y0, h, 26, scene.height - 32 - 60, band_px, swap_bytes);
        draw_bottom_trip_bar(scene, y0, h, band_px, swap_bytes);
        return;
    }

    // Screen mode 1: Map + top maneuver card + bottom trip bar
    const int top_h = scene.map_y0;
    if (y0 < top_h) {
        fill_rect_band(band_px, scene.width, y0, h, 0, 0, scene.width, top_h, th.hud_bg, swap_bytes);
        fill_rect_band(band_px, scene.width, y0, h, 0, top_h - 1, scene.width, 1, th.hud_border, swap_bytes);

        if (scene.has_maneuver) {
            draw_maneuver_icon(band_px, scene.width, y0, h, 24, 24, 34,
                               scene.maneuver.type, scene.maneuver.exit_or_mod,
                               th.hud_accent, th.hud_bg, swap_bytes);

            char dist_buf[20];
            format_dist_text(scene.pose.dist_to_turn_m, dist_buf, sizeof(dist_buf));
            draw_text_band(band_px, scene.width, y0, h, 50, 41,
                           kFontHud44, dist_buf, std::strlen(dist_buf), th.hud_text, swap_bytes, scene.width - 6);

            if (scene.maneuver.name_len > 0u) {
                const int w22 = measure_text_px(kFontVn22, scene.maneuver.street, scene.maneuver.name_len);
                const FontFace& street_font = (w22 <= scene.width - 16) ? kFontVn22 : kFontVn16;
                const int base_y = (w22 <= scene.width - 16) ? 67 : 66;
                draw_text_band(band_px, scene.width, y0, h, 8, base_y,
                               street_font, scene.maneuver.street, scene.maneuver.name_len,
                               th.hud_subtext, swap_bytes, scene.width - 8);
            }
        } else {
            const char* title = "MotoNav v2.1";
            draw_text_band(band_px, scene.width, y0, h, 12, 42,
                           kFontVn22, title, std::strlen(title), th.hud_text, swap_bytes);
        }
    }

    const bool show_lanes = scene.has_lane_info && scene.lane_info.count > 0u;
    if (show_lanes) {
        draw_lane_bar(scene, y0, h, scene.map_y0, band_px, swap_bytes);
    }
    const int overlay_y = scene.map_y0 + (show_lanes ? 36 : 0);

    // Status warning strip inside top of map area when off-route or GPS lost/stale
    const bool has_warn = draw_status_warning_strip(scene, y0, h, overlay_y + 2, band_px, swap_bytes);

    // Top-right compact scale & mode pill on map (shows active zoom + North-Up / Pan state)
    if (scene.pose.valid) {
        char pill[32];
        const char* z_prefix = (scene.zoom_mode == 0u) ? "A " : "";
        const char* n_suffix = scene.north_up ? " BẮC" : "";
        const char* p_suffix = scene.is_panned ? " PAN" : "";
        std::snprintf(pill, sizeof(pill), "%s%um%s%s",
                      z_prefix, static_cast<unsigned>(scene.pose.view_width_m), n_suffix, p_suffix);
        const int pw = measure_text_px(kFontVn16, pill, std::strlen(pill)) + 10;
        const int px0 = scene.width - pw - 5;
        const int py0 = has_warn ? (overlay_y + 27) : (overlay_y + 4);
        const int ph = 20;
        fill_rect_band(band_px, scene.width, y0, h, px0, py0, pw, ph, th.hud_bg, swap_bytes);
        fill_rect_band(band_px, scene.width, y0, h, px0, py0, pw, 1, th.hud_border, swap_bytes);
        fill_rect_band(band_px, scene.width, y0, h, px0, py0 + ph - 1, pw, 1, th.hud_border, swap_bytes);
        fill_rect_band(band_px, scene.width, y0, h, px0, py0, 1, ph, th.hud_border, swap_bytes);
        fill_rect_band(band_px, scene.width, y0, h, px0 + pw - 1, py0, 1, ph, th.hud_border, swap_bytes);
        const uint16_t pcol = scene.is_panned ? th.hud_warn : (scene.north_up ? th.hud_accent : th.hud_subtext);
        draw_text_band(band_px, scene.width, y0, h, px0 + 5, py0 + 15,
                       kFontVn16, pill, std::strlen(pill), pcol, swap_bytes, scene.width - 6);
    } else {
        const char* wait_gps = "Đã kết nối – Chờ GPS...";
        const int ww = measure_text_px(kFontVn16, wait_gps, std::strlen(wait_gps));
        draw_text_band(band_px, scene.width, y0, h, (scene.width - ww) / 2, scene.map_y0 + 96,
                       kFontVn16, wait_gps, std::strlen(wait_gps), th.hud_subtext, swap_bytes);
    }

    // Left-side traffic sign alert cards (max 2) + bottom-left vector speed limit circle
    const int alert_y0 = has_warn ? (overlay_y + 27) : (overlay_y + 4);
    draw_sign_alert_cards(scene, y0, h, alert_y0, band_px, swap_bytes);
    draw_speed_limit_sign(scene, y0, h, 24, scene.map_y1 - 24, band_px, swap_bytes);

    draw_bottom_trip_bar(scene, y0, h, band_px, swap_bytes);
}

} // namespace motonav
