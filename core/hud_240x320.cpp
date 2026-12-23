#include "hud_240x320.hpp"
#include "font_vn.hpp"
#include "sign_icons.hpp"

#include <cstdio>
#include <cstring>

namespace motonav {

namespace {

constexpr uint16_t kWhite = rgb565(255, 255, 255);
constexpr uint16_t kInk = rgb565(28, 27, 25); // text on amber

// One band of the screen plus the drawing calls the HUD needs
struct Canvas {
    uint16_t* px;
    int w;
    int y0;
    int h;
    bool swap;
    int l; // usable area: left edge, right edge, top
    int r;
    int t;

    bool hits(int y, int height) const noexcept { return y < y0 + h && y + height > y0; }
    void rect(int x, int y, int rw, int rh, uint16_t c) const noexcept {
        fill_rect_band(px, w, y0, h, x, y, rw, rh, c, swap);
    }
    void round_rect(int x, int y, int rw, int rh, int r, uint16_t c) const noexcept {
        fill_round_rect_band(px, w, y0, h, x, y, rw, rh, r, c, swap);
    }
    void disc(int32_t cx_q4, int32_t cy_q4, int32_t r_q4, uint16_t c) const noexcept {
        draw_capsule_band(px, w, y0, h, cx_q4, cy_q4, cx_q4, cy_q4, r_q4, c, swap);
    }
    void text(int x, int base, const FontFace& f, const char* s, size_t len, uint16_t c) const noexcept {
        draw_text_band(px, w, y0, h, x, base, f, s, len, c, swap);
    }
    void text(int x, int base, const FontFace& f, const char* s, uint16_t c) const noexcept {
        text(x, base, f, s, std::strlen(s), c);
    }
    void text_center(int cx, int base, const FontFace& f, const char* s, uint16_t c) const noexcept {
        text(cx - measure_text_px(f, s, std::strlen(s)) / 2, base, f, s, c);
    }
    void text_right(int right, int base, const FontFace& f, const char* s, uint16_t c) const noexcept {
        text(right - measure_text_px(f, s, std::strlen(s)), base, f, s, c);
    }
};

int width_of(const FontFace& f, const char* s) noexcept { return measure_text_px(f, s, std::strlen(s)); }

// Street name on one line: 22 px, else 16 px, else cut at a whole letter with "…"
void draw_fitted(const Canvas& c, int x, int base, int max_w, const char* s, size_t len,
                 uint16_t col, bool centered) noexcept {
    if (len == 0u || !c.hits(base - 26, 36)) return;
    const FontFace& f = (measure_text_px(kFontVn22, s, len) <= max_w) ? kFontVn22 : kFontVn16;
    int tw = measure_text_px(f, s, len);
    const char* tail = "";
    if (tw > max_w) {
        tail = "…";
        const int room = max_w - width_of(f, tail);
        const char* p = s;
        const char* end = s + len;
        const char* cut = s;
        tw = 0;
        while (p < end) {
            const char ch = *p;
            const GlyphMetric* g = find_glyph(f, utf8_next(p, end));
            const int adv = g ? g->adv : 0;
            if (tw + adv > room) break;
            tw += adv;
            if (ch != ' ') cut = p;
        }
        len = static_cast<size_t>(cut - s);
        tw = measure_text_px(f, s, len);
    }
    const int x0 = centered ? x + (max_w - tw - width_of(f, tail)) / 2 : x;
    c.text(x0, base, f, s, len, col);
    c.text(x0 + tw, base, f, tail, col);
}

// Map apps send whole instructions ("Rẽ phải vào Phố X"); the arrow already says the first half
void draw_street(const Canvas& c, const ManeuverMsg& m, int base, uint16_t col, bool centered) noexcept {
    static constexpr char kInto[] = " vào ";
    const char* hit = std::strstr(m.street, kInto);
    const char* s = (hit && hit[sizeof(kInto) - 1u] != '\0') ? hit + sizeof(kInto) - 1u : m.street;
    draw_fitted(c, c.l + 10, base, c.r - c.l - 20, s, std::strlen(s), col, centered);
}

struct Distance {
    char num[8];
    const char* unit;
};

// Rounded so the digits do not flicker at 30 fps: 5 m steps below 100 m, 10 m below 1 km, then 0,1 km
Distance format_distance(uint32_t m) noexcept {
    Distance d{};
    if (m == kDistUnknown) { // position on the route not known yet
        d.unit = "– m";
        return d;
    }
    m = (m < 100u) ? (m + 2u) / 5u * 5u : (m < 1000u) ? (m + 5u) / 10u * 10u : m;
    d.unit = (m < 1000u) ? "m" : "km";
    if (m < 1000u) {
        std::snprintf(d.num, sizeof(d.num), "%u", static_cast<unsigned>(m));
    } else if (m < 9950u) {
        const unsigned tenths = static_cast<unsigned>((m + 50u) / 100u);
        std::snprintf(d.num, sizeof(d.num), "%u,%u", tenths / 10u, tenths % 10u);
    } else {
        const uint32_t km = (m + 500u) / 1000u;
        std::snprintf(d.num, sizeof(d.num), "%u", static_cast<unsigned>(km > 9999u ? 9999u : km));
    }
    return d;
}

void format_clock(uint16_t minutes, char (&out)[8]) noexcept {
    std::snprintf(out, sizeof(out), "%02u:%02u", static_cast<unsigned>(minutes / 60u % 24u),
                  static_cast<unsigned>(minutes % 60u));
}

// Turn arrow in a size x size box. Shapes live on a 24-unit grid, in tenths of a unit;
// left turns are the mirrored right turns.
void draw_maneuver(const Canvas& c, int cx, int cy, int size, uint8_t type, uint8_t exit_no,
                   uint16_t col, uint16_t bg) noexcept {
    if (!c.hits(cy - size / 2 - 2, size + 4)) return;
    int mirror = 1;
    uint8_t shape = type;
    switch (type) {
        case MAN_LEFT: case MAN_ALLEY_LEFT: mirror = -1; shape = MAN_RIGHT; break;
        case MAN_ALLEY_RIGHT: shape = MAN_RIGHT; break;
        case MAN_SLIGHT_LEFT: mirror = -1; shape = MAN_SLIGHT_RIGHT; break;
        case MAN_SHARP_LEFT: mirror = -1; shape = MAN_SHARP_RIGHT; break;
        case MAN_UTURN_LEFT: mirror = -1; shape = MAN_UTURN_RIGHT; break;
        default: break;
    }
    const auto q4 = [size](int tenths) noexcept { return static_cast<int32_t>(tenths * size * 16 / 240); };
    const auto X = [&](int u) noexcept { return cx * 16 + q4(u * mirror); };
    const auto Y = [&](int u) noexcept { return cy * 16 + q4(u); };
    const auto line = [&](int x0, int y0, int x1, int y1) noexcept {
        draw_capsule_band(c.px, c.w, c.y0, c.h, X(x0), Y(y0), X(x1), Y(y1), q4(18), col, c.swap);
    };
    // Arrow head: base centre (x, y), unit direction in 1/100, scale in percent
    const auto head = [&](int x, int y, int dx, int dy, int pct) noexcept {
        const int len = 88 * pct / 100;
        const int half = 70 * pct / 100;
        draw_triangle_band(c.px, c.w, c.y0, c.h,
                           X(x + dx * len / 100), Y(y + dy * len / 100),
                           X(x - dy * half / 100), Y(y + dx * half / 100),
                           X(x + dy * half / 100), Y(y - dx * half / 100), col, c.swap);
    };

    switch (shape) {
        case MAN_RIGHT:
            line(-75, 100, -75, -35);
            line(-75, -35, 28, -35);
            head(24, -35, 100, 0, 100);
            break;
        case MAN_SLIGHT_RIGHT:
            line(-40, 100, -40, 15);
            line(-40, 15, 22, -47);
            head(20, -45, 71, -71, 100);
            break;
        case MAN_SHARP_RIGHT:
            line(-75, 100, -75, -80);
            line(-75, -80, 12, 7);
            head(10, 5, 71, 71, 100);
            break;
        case MAN_UTURN_RIGHT:
            line(-65, 100, -65, -35);
            line(-65, -35, -50, -70);
            line(-50, -70, -15, -85);
            line(-15, -85, 20, -70);
            line(20, -70, 35, -35);
            line(35, -35, 35, 12);
            head(35, 8, 0, 100, 100);
            break;
        case MAN_ROUNDABOUT: {
            c.disc(X(0), Y(-25), q4(93), col);
            c.disc(X(0), Y(-25), q4(57), bg);
            line(0, 100, 0, 70);
            head(75, -12, 0, -100, 60); // traffic circulates counter-clockwise
            if (exit_no > 0u && exit_no < 10u) {
                const char digit[2] = {static_cast<char>('0' + exit_no), '\0'};
                const FontFace& f = (size >= 96) ? kFontHud44 : kFontVn16;
                c.text_center(X(0) / 16, Y(-25) / 16 + f.pixel_size * 36 / 100, f, digit, col);
            }
            break;
        }
        case MAN_ARRIVE:
            c.disc(X(0), Y(-40), q4(72), col);
            draw_triangle_band(c.px, c.w, c.y0, c.h, X(-66), Y(-12), X(66), Y(-12), X(0), Y(110), col, c.swap);
            c.disc(X(0), Y(-40), q4(28), bg);
            break;
        default: // straight on / depart
            line(0, 100, 0, -25);
            head(0, -22, 0, -100, 100);
            break;
    }
}

bool just_arrived(const FrameScene& s) noexcept {
    return s.has_maneuver && s.maneuver.type == MAN_ARRIVE && s.pose.dist_to_turn_m <= 20u;
}

void draw_turn_card(const Canvas& c, const FrameScene& s, const ThemeColors& th) noexcept {
    if (!s.has_maneuver || !c.hits(0, s.map_y0)) return;
    const ManeuverMsg& m = s.maneuver;
    const int x = c.l + 66;
    c.rect(0, 0, c.w, s.map_y0, th.hud_bg);
    c.rect(0, s.map_y0 - 1, c.w, 1, th.hud_border);
    draw_maneuver(c, c.l + 32, c.t + 28, 46, m.type, m.exit_or_mod, th.hud_accent, th.hud_bg);

    if (just_arrived(s)) {
        c.text(x, c.t + 40, kFontSerif28, "Đã đến nơi", th.hud_text);
    } else {
        const Distance d = format_distance(s.pose.dist_to_turn_m);
        c.text(x, c.t + 44, kFontHud44, d.num, th.hud_text);
        c.text(x + width_of(kFontHud44, d.num) + 5, c.t + 44, kFontVn22, d.unit, th.hud_text);
        // The turn after this one, only when there is no time to read it later
        if (m.next_type != MAN_NONE && m.s_next_dm > m.s_turn_dm && m.s_next_dm - m.s_turn_dm <= 2000u) {
            c.text_center(c.r - 24, c.t + 18, kFontVn16, "rồi", th.hud_subtext);
            draw_maneuver(c, c.r - 24, c.t + 36, 26, m.next_type, 0u, th.hud_subtext, th.hud_bg);
        }
    }
    draw_street(c, m, c.t + 70, th.hud_subtext, false);
}

void draw_trip_bar(const Canvas& c, const FrameScene& s, const ThemeColors& th) noexcept {
    const int y = s.map_y1;
    const int x = c.l + 10;
    if (!c.hits(y, s.height - y)) return;
    c.rect(0, y, c.w, s.height - y, th.hud_bg);
    c.rect(0, y, c.w, 1, th.hud_border);

    const bool over = s.has_traffic_sign && is_traffic_overspeed(s.traffic_sign, s.pose.speed_cmps);
    char speed[8];
    std::snprintf(speed, sizeof(speed), "%u",
                  static_cast<unsigned>((static_cast<uint32_t>(s.pose.speed_cmps) * 36u + 500u) / 1000u));
    const int num_w = width_of(kFontHud32, speed);
    if (over) c.rect(0, y, x + num_w + 5 + width_of(kFontVn16, "km/h") + 10, s.height - y, th.hud_danger);
    c.text(x, y + 33, kFontHud32, speed, over ? kWhite : th.hud_text);
    c.text(x + num_w + 5, y + 33, kFontVn16, "km/h", over ? kWhite : th.hud_subtext);

    char clock[8];
    if (!s.has_trip || s.trip.rem_dist_m == 0u) {
        if (s.clock_min < 1440u) {
            format_clock(s.clock_min, clock);
            c.text_right(c.r - 10, y + 30, kFontVn22, clock, th.hud_text);
        }
        return;
    }
    const Distance d = format_distance(s.trip.rem_dist_m);
    char line[24];
    std::snprintf(line, sizeof(line), "%s %s", d.num, d.unit);
    c.text_right(c.r - 10, y + 19, kFontVn16, line, th.hud_text);
    // Older app versions always send 0 minutes: show the time of day instead of a wrong arrival
    const bool has_eta = s.trip.now_min < 1440u && s.trip.eta_min < 1440u &&
                         (s.trip.eta_min > 0u || s.trip.rem_dist_m < 500u);
    if (has_eta) {
        format_clock(static_cast<uint16_t>(s.trip.now_min + s.trip.eta_min), clock);
        std::snprintf(line, sizeof(line), "tới %s", clock);
        c.text_right(c.r - 10, y + 38, kFontVn16, line, th.hud_text);
    } else if (s.clock_min < 1440u) {
        format_clock(s.clock_min, clock);
        c.text_right(c.r - 10, y + 38, kFontVn16, clock, th.hud_subtext);
    }
}

// Lanes: Vietnam R.412/R.415 style plates showing car/bus/moto vehicle icons + direction arrows
void draw_lane_bar(const Canvas& c, const FrameScene& s, const ThemeColors& th, int y) noexcept {
    const LaneInfoMsg& li = s.lane_info;
    if (!s.has_lane_info || li.count == 0u || li.count > 8u || !c.hits(y, kLaneBarH)) return;
    c.rect(0, y, c.w, kLaneBarH, th.hud_bg);
    c.rect(0, y + kLaneBarH - 1, c.w, 1, th.hud_border);

    int left = c.l + 6;
    if (li.dist_m > 0u) {
        char dist[12];
        std::snprintf(dist, sizeof(dist), "%u m", static_cast<unsigned>(li.dist_m));
        c.text(c.l + 8, y + 32, kFontVn16, dist, th.hud_text);
        left = c.l + 14 + width_of(kFontVn16, dist);
    }
    const int count = li.count;
    const int gap = 4;
    int cell_w = (c.r - left - 6 - (count - 1) * gap) / count;
    if (cell_w > 50) cell_w = 50;
    const int cell_h = 44;
    const int top = y + 4;
    const int start = left + (c.r - left - 6 - count * cell_w - (count - 1) * gap) / 2;

    const bool daylight = (s.theme == 1u);
    const uint16_t col_forbid_bg = rgb565(198, 36, 36);
    const uint16_t col_rec_bg    = rgb565(18, 98, 206);
    const uint16_t col_allow_bg  = daylight ? rgb565(222, 232, 246) : rgb565(34, 62, 102);
    const uint16_t col_allow_fg  = daylight ? rgb565(22, 54, 108) : kWhite;

    for (int i = 0; i < count; ++i) {
        const uint8_t e = li.lanes[i];
        const bool forbid = (e & LANE_FORBID_MOTO) != 0u;
        const bool rec = !forbid && (e & LANE_RECOMMENDED) != 0u;
        const bool bus_brt = (e & LANE_BUS_BRT) != 0u;
        const int x = start + i * (cell_w + gap);
        const int mx = x + cell_w / 2;

        const uint16_t border_col = (forbid || rec) ? kWhite : th.hud_border;
        const uint16_t fill_col   = forbid ? col_forbid_bg : rec ? col_rec_bg : col_allow_bg;
        const uint16_t fg_col     = (forbid || rec) ? kWhite : col_allow_fg;

        c.round_rect(x, top, cell_w, cell_h, 6, border_col);
        c.round_rect(x + 1, top + 1, cell_w - 2, cell_h - 2, 5, fill_col);
        if (bus_brt) c.rect(x + 6, top + 2, cell_w - 12, 2, th.hud_warn);

        const auto line = [&](int x0, int y0, int x1, int y1, uint16_t col) noexcept {
            draw_capsule_band(c.px, c.w, c.y0, c.h, x0 * 16, y0 * 16, x1 * 16, y1 * 16, 18, col, c.swap);
        };
        const auto mask = [&](int ix, int iy, const MaskIcon& ic, uint16_t col) noexcept {
            draw_mask_icon_band(c.px, c.w, c.y0, c.h, ix, iy, ic, col, c.swap);
        };

        if (forbid) {
            if (bus_brt) {
                mask(mx - kLaneIconBus.w / 2, top + 4, kLaneIconBus, fg_col);
            } else if (cell_w >= 26) {
                mask(mx - kLaneIconCar.w / 2, top + 5, kLaneIconCar, fg_col);
            } else {
                mask(mx - kLaneIconCarSm.w / 2, top + 6, kLaneIconCarSm, fg_col);
            }
            const int my_x = top + 30;
            const int r = (cell_w >= 30) ? 5 : 4;
            line(mx - r, my_x - r, mx + r, my_x + r, fg_col);
            line(mx + r, my_x - r, mx - r, my_x + r, fg_col);
        } else {
            if (bus_brt) {
                mask(mx - kLaneIconBus.w / 2, top + 4, kLaneIconBus, fg_col);
            } else if ((e & LANE_MOTO_ONLY) != 0u) {
                if (cell_w >= 26) {
                    mask(mx - kLaneIconMoto.w / 2, top + 4, kLaneIconMoto, fg_col);
                } else {
                    mask(mx - kLaneIconMotoSm.w / 2, top + 5, kLaneIconMotoSm, fg_col);
                }
            } else if (cell_w >= 36) {
                mask(mx - 15, top + 6, kLaneIconCarSm, fg_col);
                mask(mx + 1,  top + 6, kLaneIconMotoSm, fg_col);
            } else {
                mask(mx - kLaneIconMotoSm.w / 2, top + 5, kLaneIconMotoSm, fg_col);
            }

            const auto head = [&](int tx, int ty, int dx, int dy) noexcept {
                draw_triangle_band(c.px, c.w, c.y0, c.h, tx * 16, ty * 16,
                                   (tx - dx * 5 - dy * 4) * 16, (ty - dy * 5 + dx * 4) * 16,
                                   (tx - dx * 5 + dy * 4) * 16, (ty - dy * 5 - dx * 4) * 16, fg_col, c.swap);
            };
            const bool go_l = (e & LANE_DIR_LEFT) != 0u;
            const bool go_r = (e & LANE_DIR_RIGHT) != 0u;
            const bool go_u = (e & LANE_DIR_UTURN) != 0u;
            const bool go_s = (e & LANE_DIR_STRAIGHT) != 0u || (!go_l && !go_r && !go_u);
            const int ay = top + 30;
            const int reach = (cell_w / 2 - 4 < 12) ? (cell_w / 2 - 4) : 12;
            const int sx = mx + ((go_l || go_u) && !go_r ? 3 : 0) - (go_r && !go_l && !go_u ? 3 : 0);
            const int bend = go_s ? (ay + 2) : (ay - 2);
            line(sx, top + 39, sx, go_s ? (top + 24) : bend, fg_col);
            if (go_s) head(sx, top + 20, 0, -1);
            if (go_l) { line(sx, bend, mx - reach + 4, bend, fg_col); head(mx - reach, bend, -1, 0); }
            if (go_r) { line(sx, bend, mx + reach - 4, bend, fg_col); head(mx + reach, bend, 1, 0); }
            if (go_u) { line(sx, bend, sx - 8, bend, fg_col); line(sx - 8, bend, sx - 8, ay + 5, fg_col); head(sx - 8, ay + 9, 0, 1); }
        }

        // Hard divider between the lanes motorcycles may use and the ones they may not
        if ((li.flags & LANE_FLAG_DIVIDER) != 0u && i + 1 < count &&
            forbid != ((li.lanes[i + 1] & LANE_FORBID_MOTO) != 0u)) {
            c.rect(x + cell_w, top - 2, gap, cell_h + 4, th.hud_warn);
        }
    }
}

void draw_speed_limit(const Canvas& c, const FrameScene& s, int cx, int cy) noexcept {
    const uint8_t limit = s.traffic_sign.speed_limit_kmh;
    if (!s.has_traffic_sign || limit == 0u || !c.hits(cy - 24, 48)) return;
    const uint16_t red = rgb565(214, 24, 32);
    const bool flash = is_traffic_overspeed(s.traffic_sign, s.pose.speed_cmps) && s.blink_phase;
    c.disc(cx * 16, cy * 16, 22 * 16, kWhite);
    c.disc(cx * 16, cy * 16, 20 * 16, red);
    if (!flash) c.disc(cx * 16, cy * 16, 15 * 16, kWhite);
    char buf[8];
    std::snprintf(buf, sizeof(buf), "%u", static_cast<unsigned>(limit));
    const FontFace& f = (limit >= 100u) ? kFontVn16 : kFontVn22;
    c.text_center(cx, cy + f.pixel_size * 36 / 100, f, buf, flash ? kWhite : rgb565(12, 12, 12));
}

struct Alert {
    uint8_t sign;
    uint16_t dist_m;
};

// Alerts still ahead, nearest first
int active_alerts(const FrameScene& s, Alert (&out)[3]) noexcept {
    int n = 0;
    for (uint8_t i = 0u; s.has_traffic_sign && i < s.traffic_sign.alert_count && i < 3u; ++i) {
        uint16_t dist = 0u;
        if (!eval_traffic_alert_dist(s.traffic_sign.alerts[i], s.pose.s_cur_dm, dist)) continue;
        int k = n++;
        for (; k > 0 && out[k - 1].dist_m > dist; --k) out[k] = out[k - 1];
        out[k] = Alert{s.traffic_sign.alerts[i].sign_type, dist};
    }
    return n;
}

void draw_alert(const Canvas& c, const ThemeColors& th, const Alert& a, int x, int y, bool big, bool centered) noexcept {
    const int h = big ? 38 : 30;
    if (!c.hits(y, h)) return;
    const bool severe = a.sign == SIGN_CAM_RED_LIGHT || a.sign == SIGN_CAM_SPEED || a.sign == SIGN_NO_MOTO_AHEAD;
    const FontFace& f = big ? kFontVn22 : kFontVn16;
    const Distance d = format_distance(a.dist_m);
    char dist[16];
    std::snprintf(dist, sizeof(dist), "%s %s", d.num, d.unit);
    const int w = 34 + width_of(f, dist) + 8;
    if (centered) x -= w / 2;
    c.round_rect(x, y, w, h, 9, severe ? th.hud_danger : th.hud_warn);
    c.round_rect(x + 2, y + 2, w - 4, h - 4, 7, th.hud_bg);
    draw_sign_icon_24_band(c.px, c.w, c.y0, c.h, x + 6, y + (h - 24) / 2, a.sign, c.swap);
    c.text(x + 34, y + h / 2 + f.pixel_size * 36 / 100, f, dist, th.hud_text);
}

// Returns the height it used, 0 when all is well
int draw_status(const Canvas& c, const FrameScene& s, const ThemeColors& th, int y) noexcept {
    const char* msg = s.pose.off_route ? "Lệch đường, đang tìm lại"
                    : s.pose.gps_lost  ? "Mất tín hiệu GPS"
                    : s.pose.is_stale  ? "Tín hiệu GPS yếu"
                                       : nullptr;
    if (!msg) return 0;
    const bool severe = s.pose.off_route || s.pose.gps_lost;
    c.round_rect(c.l + 6, y, c.r - c.l - 12, 28, 8, severe ? th.hud_danger : th.hud_warn);
    c.text_center(c.w / 2, y + 20, kFontVn16, msg, severe ? kWhite : kInk);
    return 32;
}

// Full-screen message while parked or waiting
void draw_message(const Canvas& c, const FrameScene& s, const ThemeColors& th,
                  const char* title, const char* hint) noexcept {
    const int cx = c.w / 2;
    const int oy = (s.height - kDefaultH) / 2;
    if (s.clock_min < 1440u) {
        char clock[8];
        format_clock(s.clock_min, clock);
        draw_maneuver(c, cx, oy + 64, 40, MAN_ARRIVE, 0u, th.hud_accent, th.bg);
        c.text_center(cx, oy + 160, kFontSerif72, clock, th.hud_text);
    } else {
        draw_maneuver(c, cx, oy + 112, 84, MAN_ARRIVE, 0u, th.hud_accent, th.bg);
    }
    c.text_center(cx, oy + 214, kFontSerif28, title, th.hud_text);
    c.text_center(cx, oy + 244, kFontVn16, hint, th.hud_subtext);
}

void draw_arrived(const Canvas& c, const FrameScene& s, const ThemeColors& th) noexcept {
    draw_maneuver(c, c.w / 2, c.t + 100, 96, MAN_ARRIVE, 0u, th.hud_accent, th.bg);
    c.text_center(c.w / 2, c.t + 196, kFontSerif28, "Đã đến nơi", th.hud_text);
    if (s.has_maneuver) draw_street(c, s.maneuver, c.t + 228, th.hud_subtext, true);
}

void draw_big_arrow(const Canvas& c, const FrameScene& s, const ThemeColors& th) noexcept {
    const ManeuverMsg& m = s.maneuver;
    const int cx = c.w / 2;
    const bool lanes = s.has_lane_info && s.lane_info.count > 0u;
    draw_maneuver(c, cx, c.t + (lanes ? 66 : 92), lanes ? 92 : 116, m.type, m.exit_or_mod, th.hud_accent, th.bg);

    const Distance d = format_distance(s.pose.dist_to_turn_m);
    const int num_w = width_of(kFontHud72, d.num);
    const int x = cx - (num_w + 7 + width_of(kFontVn22, d.unit)) / 2;
    const int base = c.t + (lanes ? 168 : 218);
    c.text(x, base, kFontHud72, d.num, th.hud_text);
    c.text(x + num_w + 7, base, kFontVn22, d.unit, th.hud_text);

    // A camera ahead matters more than the street name
    Alert alerts[3];
    if (active_alerts(s, alerts) > 0) draw_alert(c, th, alerts[0], cx, base + 14, true, true);
    else draw_street(c, m, base + 34, th.hud_subtext, true);

    if (lanes) draw_lane_bar(c, s, th, s.map_y1 - kLaneBarH);
    draw_speed_limit(c, s, c.l + 30, c.t + 34);
    draw_status(c, s, th, c.t + 4);
}

void draw_map_overlays(const Canvas& c, const FrameScene& s, const ThemeColors& th) noexcept {
    draw_turn_card(c, s, th);
    int y = s.map_y0;
    if (s.has_lane_info && s.lane_info.count > 0u) {
        draw_lane_bar(c, s, th, y);
        y += kLaneBarH;
    }
    y += 6;
    y += draw_status(c, s, th, y);

    // Only when the rider changed the view: what is different from normal
    char view[24] = "";
    if (s.is_panned) std::snprintf(view, sizeof(view), "Đã dời bản đồ");
    else if (s.zoom_mode != 0u) std::snprintf(view, sizeof(view), "%u m%s", static_cast<unsigned>(s.pose.view_width_m), s.north_up ? ", Bắc" : "");
    else if (s.north_up) std::snprintf(view, sizeof(view), "Bắc ở trên");
    if (view[0] != '\0') {
        const int w = width_of(kFontVn16, view) + 18;
        c.round_rect(c.r - w - 6, y, w, 26, 8, th.hud_border);
        c.round_rect(c.r - w - 5, y + 1, w - 2, 24, 7, th.hud_bg);
        c.text(c.r - w + 3, y + 19, kFontVn16, view, th.hud_text);
    }

    Alert alerts[3];
    const int n = active_alerts(s, alerts);
    if (n > 0) draw_alert(c, th, alerts[0], c.l + 4, y, true, false);
    if (n > 1) draw_alert(c, th, alerts[1], c.l + 4, y + 42, false, false);
    draw_speed_limit(c, s, c.l + 30, s.map_y1 - 30);
}

} // namespace

void render_hud_band(const FrameScene& scene, int y0, int h,
                     uint16_t* band_px, bool swap_bytes) noexcept {
    const ThemeColors& th = get_theme(scene.theme);
    const int pad = round_pad_x(scene.width);
    const Canvas c{band_px, scene.width, y0, h, swap_bytes, pad, scene.width - pad, round_pad_y(scene.width)};

    if (scene.signal_lost) {
        draw_message(c, scene, th, "Mất tín hiệu", "Kiểm tra iPhone và GPS");
    } else if (!scene.has_trip && !scene.pose.valid) {
        draw_message(c, scene, th, "MotoNav", "Mở app trên iPhone để kết nối");
    } else if (scene.screen_mode == 3u) {
        draw_arrived(c, scene, th);
        draw_trip_bar(c, scene, th);
    } else if (scene.screen_mode == 0u || (scene.screen_mode == 2u && !scene.has_maneuver)) {
        draw_message(c, scene, th, "Hôm nay đi đâu?", "Chọn điểm đến trên iPhone");
    } else if (!scene.pose.valid) {
        draw_message(c, scene, th, "Đang chờ GPS", "Ra chỗ thoáng để bắt sóng");
    } else if (scene.screen_mode == 2u) {
        draw_big_arrow(c, scene, th);
        draw_trip_bar(c, scene, th);
    } else {
        draw_map_overlays(c, scene, th);
        draw_trip_bar(c, scene, th);
    }
}

void render_ota_band(int width, int height, uint8_t theme,
                     const char* title, const char* line1, const char* line2,
                     int progress_pct, int y0, int h,
                     uint16_t* band_px, bool swap_bytes) noexcept {
    const ThemeColors& th = get_theme(theme);
    const int pad = round_pad_x(width);
    const Canvas c{band_px, width, y0, h, swap_bytes, pad, width - pad, round_pad_y(width)};
    c.rect(0, y0, width, h, th.bg);

    const int cx = width / 2;
    const int oy = (height - kDefaultH) / 2;
    if (title) c.text_center(cx, oy + 96, kFontSerif28, title, th.hud_accent);
    if (line1) c.text_center(cx, oy + 144, kFontVn22, line1, th.hud_text);
    if (line2) c.text_center(cx, oy + 178, kFontVn16, line2, th.hud_subtext);

    if (progress_pct >= 0) {
        const int pct = (progress_pct > 100) ? 100 : progress_pct;
        const int bar_w = c.r - c.l - 40;
        const int bar_x = cx - bar_w / 2;
        const int bar_y = oy + 214;
        const int bar_h = 18;
        c.round_rect(bar_x, bar_y, bar_w, bar_h, 6, th.hud_border);
        c.round_rect(bar_x + 2, bar_y + 2, bar_w - 4, bar_h - 4, 4, th.hud_bg);
        const int fill_w = ((bar_w - 4) * pct) / 100;
        if (fill_w >= 4) {
            c.round_rect(bar_x + 2, bar_y + 2, fill_w, bar_h - 4, 4, th.hud_accent);
        }
        char msg[24];
        std::snprintf(msg, sizeof(msg), "Đang nạp: %d%%", pct);
        c.text_center(cx, bar_y + 44, kFontVn16, msg, th.hud_text);
    }
}

} // namespace motonav
