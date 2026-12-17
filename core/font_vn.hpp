#pragma once
#include <cstddef>
#include <cstdint>

#include "font_vn_data.hpp"

namespace motonav {

inline uint16_t swap_rgb565(uint16_t c) noexcept {
    return static_cast<uint16_t>((c >> 8) | (c << 8));
}

inline uint16_t blend565(uint16_t bg_native, uint16_t fg_native, uint8_t alpha4) noexcept {
    if (alpha4 == 0u) return bg_native;
    if (alpha4 >= 15u) return fg_native;
    const uint32_t bg = bg_native;
    const uint32_t fg = fg_native;
    const uint32_t br = (bg >> 11) & 0x1Fu;
    const uint32_t bg_g = (bg >> 5) & 0x3Fu;
    const uint32_t bb = bg & 0x1Fu;

    const uint32_t fr = (fg >> 11) & 0x1Fu;
    const uint32_t fg_g = (fg >> 5) & 0x3Fu;
    const uint32_t fb = fg & 0x1Fu;

    const uint32_t inv = 15u - alpha4;
    const uint32_t r = (br * inv + fr * alpha4 + 7u) / 15u;
    const uint32_t g = (bg_g * inv + fg_g * alpha4 + 7u) / 15u;
    const uint32_t b = (bb * inv + fb * alpha4 + 7u) / 15u;
    return static_cast<uint16_t>((r << 11) | (g << 5) | b);
}

inline uint32_t utf8_next(const char*& p, const char* end) noexcept {
    if (!p || p >= end) return 0u;
    const uint8_t b0 = static_cast<uint8_t>(*p++);
    if ((b0 & 0x80u) == 0u) return b0;
    if ((b0 & 0xE0u) == 0xC0u) {
        if (p >= end) return '?';
        const uint8_t b1 = static_cast<uint8_t>(*p++);
        if ((b1 & 0xC0u) != 0x80u) return '?';
        return (static_cast<uint32_t>(b0 & 0x1Fu) << 6) | static_cast<uint32_t>(b1 & 0x3Fu);
    }
    if ((b0 & 0xF0u) == 0xE0u) {
        if (end - p < 2) { p = end; return '?'; }
        const uint8_t b1 = static_cast<uint8_t>(*p++);
        const uint8_t b2 = static_cast<uint8_t>(*p++);
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) return '?';
        return (static_cast<uint32_t>(b0 & 0x0Fu) << 12) |
               (static_cast<uint32_t>(b1 & 0x3Fu) << 6) |
               static_cast<uint32_t>(b2 & 0x3Fu);
    }
    if ((b0 & 0xF8u) == 0xF0u) {
        if (end - p < 3) { p = end; return '?'; }
        p += 3;
        return '?';
    }
    return '?';
}

inline const GlyphMetric* find_glyph(const FontFace& font, uint32_t cp) noexcept {
    if (cp > 0xFFFFu) cp = '?';
    const uint16_t target = static_cast<uint16_t>(cp);
    uint16_t lo = 0u;
    uint16_t hi = font.glyph_count;
    while (lo < hi) {
        const uint16_t mid = static_cast<uint16_t>(lo + ((hi - lo) >> 1));
        const uint16_t mcp = font.glyphs[mid].cp;
        if (mcp < target) lo = static_cast<uint16_t>(mid + 1u);
        else if (mcp > target) hi = mid;
        else return &font.glyphs[mid];
    }
    if (cp != '?') return find_glyph(font, '?');
    return (font.glyph_count > 0u) ? &font.glyphs[0] : nullptr;
}

inline int measure_text_px(const FontFace& font, const char* utf8, size_t len) noexcept {
    if (!utf8 || len == 0u) return 0;
    const char* p = utf8;
    const char* end = utf8 + len;
    int w = 0;
    while (p < end) {
        const uint32_t cp = utf8_next(p, end);
        const GlyphMetric* g = find_glyph(font, cp);
        if (g) w += g->adv;
    }
    return w;
}

inline void draw_text_band(uint16_t* band_px, int w, int y0, int h,
                           int x, int baseline_y,
                           const FontFace& font, const char* utf8, size_t len,
                           uint16_t color_native, bool swap_bytes, int max_x = -1) noexcept {
    if (!band_px || !utf8 || len == 0u || w <= 0 || h <= 0) return;
    if (max_x < 0 || max_x > w) max_x = w;
    const char* p = utf8;
    const char* end = utf8 + len;
    const int y1 = y0 + h;

    int cx = x;
    while (p < end) {
        const uint32_t cp = utf8_next(p, end);
        const GlyphMetric* g = find_glyph(font, cp);
        if (!g) continue;
        if (cx + g->bx >= max_x) break;

        const int gx = cx + g->bx;
        const int gy = baseline_y - g->by;
        const int gw = g->w;
        const int gh = g->h;
        if (gw > 0 && gh > 0 && gy + gh > y0 && gy < y1 && gx + gw > 0 && gx < max_x) {
            const int row_bytes = (gw + 1) >> 1;
            const uint8_t* bmp = font.bitmap + g->off;
            const int sy0 = (gy < y0) ? (y0 - gy) : 0;
            const int sy1 = (gy + gh > y1) ? (y1 - gy) : gh;
            const int sx0 = (gx < 0) ? -gx : 0;
            const int sx1 = (gx + gw > max_x) ? (max_x - gx) : gw;

            for (int yy = sy0; yy < sy1; ++yy) {
                uint16_t* dst_row = band_px + (gy + yy - y0) * w;
                const uint8_t* src_row = bmp + yy * row_bytes;
                for (int xx = sx0; xx < sx1; ++xx) {
                    const uint8_t packed = src_row[xx >> 1];
                    const uint8_t a4 = ((xx & 1) == 0) ? static_cast<uint8_t>(packed >> 4)
                                                       : static_cast<uint8_t>(packed & 0x0Fu);
                    if (a4 == 0u) continue;
                    const int px_x = gx + xx;
                    if (a4 == 15u) {
                        dst_row[px_x] = swap_bytes ? swap_rgb565(color_native) : color_native;
                    } else {
                        const uint16_t cur = swap_bytes ? swap_rgb565(dst_row[px_x]) : dst_row[px_x];
                        const uint16_t out = blend565(cur, color_native, a4);
                        dst_row[px_x] = swap_bytes ? swap_rgb565(out) : out;
                    }
                }
            }
        }
        cx += g->adv;
    }
}

} // namespace motonav
