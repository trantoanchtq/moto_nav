#!/usr/bin/env python3
"""
Generate 7 compact 24x24 2bpp traffic sign icons into moto_nav/core/sign_icons.hpp.
Total Flash footprint: 7 * 144 B = 1,008 B + 42 B palettes = 1,050 B (< 1.1 KB).
"""

from pathlib import Path
from PIL import Image, ImageDraw


def pack_2bpp(img: Image.Image) -> bytes:
    # Pixel values are 0 (transparent), 1 (accent), 2 (dark), 3 (white)
    px = img.load()
    out = bytearray()
    for y in range(24):
        for x0 in range(0, 24, 4):
            b = ((px[x0, y] & 3) << 6) | ((px[x0 + 1, y] & 3) << 4) | ((px[x0 + 2, y] & 3) << 2) | (px[x0 + 3, y] & 3)
            out.append(b)
    assert len(out) == 144
    return bytes(out)


def make_icons() -> list[dict]:
    icons = []

    # 1: cam_den_do (red traffic light + camera) -> 1=red, 2=dark_gray, 3=white
    im = Image.new("L", (24, 24), 0)
    d = ImageDraw.Draw(im)
    d.rounded_rectangle([2, 2, 11, 21], radius=2, fill=2, outline=3)
    d.ellipse([4, 4, 9, 9], fill=1)    # red light
    d.ellipse([5, 11, 8, 14], fill=3)   # amber/mid
    d.ellipse([5, 16, 8, 19], fill=3)   # green/bot
    # Camera body on right
    d.rectangle([13, 8, 22, 16], fill=3)
    d.rectangle([14, 9, 21, 15], fill=2)
    d.ellipse([16, 10, 19, 13], fill=1)
    icons.append({"name": "CAM_RED_LIGHT", "c1": (255, 48, 48), "c2": (24, 28, 36), "c3": (255, 255, 255), "data": pack_2bpp(im)})

    # 2: cam_ban_toc_do (speed camera + radar waves) -> 1=red, 2=dark, 3=white
    im = Image.new("L", (24, 24), 0)
    d = ImageDraw.Draw(im)
    d.rounded_rectangle([2, 7, 15, 17], radius=2, fill=3, outline=2)
    d.rectangle([4, 9, 13, 15], fill=2)
    d.ellipse([6, 10, 11, 14], fill=3)
    d.line([(16, 8), (19, 5)], fill=1, width=2)
    d.line([(17, 12), (22, 12)], fill=1, width=2)
    d.line([(16, 16), (19, 19)], fill=1, width=2)
    icons.append({"name": "CAM_SPEED", "c1": (255, 56, 56), "c2": (24, 28, 36), "c3": (255, 255, 255), "data": pack_2bpp(im)})

    # 3: vao_KDC (R.420 blue/white city skyline) -> 1=blue, 2=dark, 3=white
    im = Image.new("L", (24, 24), 0)
    d = ImageDraw.Draw(im)
    d.rounded_rectangle([1, 2, 22, 21], radius=2, fill=1, outline=3)
    # White skyline silhouettes
    d.rectangle([3, 12, 8, 19], fill=3)
    d.rectangle([9, 7, 14, 19], fill=3)
    d.polygon([(9, 7), (11, 4), (14, 7)], fill=3)
    d.rectangle([15, 10, 20, 19], fill=3)
    d.point([(10, 10), (12, 10), (10, 13), (12, 13), (5, 14), (17, 13)], fill=2)
    icons.append({"name": "ENTER_KDC", "c1": (24, 116, 232), "c2": (20, 24, 32), "c3": (255, 255, 255), "data": pack_2bpp(im)})

    # 4: het_KDC (R.421 skyline with red diagonal slash) -> 1=red, 2=dark, 3=white
    im = Image.new("L", (24, 24), 0)
    d = ImageDraw.Draw(im)
    d.rounded_rectangle([1, 2, 22, 21], radius=2, fill=3, outline=2)
    d.rectangle([3, 12, 8, 19], fill=2)
    d.rectangle([9, 7, 14, 19], fill=2)
    d.rectangle([15, 10, 20, 19], fill=2)
    d.line([(3, 20), (20, 3)], fill=1, width=3)
    icons.append({"name": "EXIT_KDC", "c1": (240, 42, 42), "c2": (28, 32, 40), "c3": (245, 248, 255), "data": pack_2bpp(im)})

    # 5: duong_sat (warning triangle + rail track) -> 1=red, 2=dark, 3=yellow
    im = Image.new("L", (24, 24), 0)
    d = ImageDraw.Draw(im)
    d.polygon([(12, 1), (22, 21), (1, 21)], fill=1)
    d.polygon([(12, 5), (19, 19), (4, 19)], fill=3)
    # Crossbar rail symbol
    d.line([(10, 10), (10, 18)], fill=2, width=2)
    d.line([(14, 10), (14, 18)], fill=2, width=2)
    d.line([(8, 12), (16, 12)], fill=2, width=1)
    d.line([(7, 16), (17, 16)], fill=2, width=1)
    icons.append({"name": "RAILWAY", "c1": (235, 36, 36), "c2": (16, 16, 16), "c3": (255, 216, 32), "data": pack_2bpp(im)})

    # 6: cam_xe_may (red prohibition circle + slash + moto silhouette) -> 1=red, 2=dark, 3=white
    im = Image.new("L", (24, 24), 0)
    d = ImageDraw.Draw(im)
    d.ellipse([1, 1, 22, 22], fill=1)
    d.ellipse([4, 4, 19, 19], fill=3)
    # Simple moto icon in dark
    d.ellipse([5, 13, 9, 17], fill=2)
    d.ellipse([14, 13, 18, 17], fill=2)
    d.line([(7, 14), (11, 10), (15, 14)], fill=2, width=2)
    d.line([(13, 8), (16, 13)], fill=2, width=2)
    d.line([(5, 18), (18, 5)], fill=1, width=2)
    icons.append({"name": "NO_MOTO_AHEAD", "c1": (235, 36, 36), "c2": (16, 16, 20), "c3": (255, 255, 255), "data": pack_2bpp(im)})

    # 7: canh_bao / go giam toc (red triangle + yellow fill + speed bump / !) -> 1=red, 2=dark, 3=yellow
    im = Image.new("L", (24, 24), 0)
    d = ImageDraw.Draw(im)
    d.polygon([(12, 1), (22, 21), (1, 21)], fill=1)
    d.polygon([(12, 5), (19, 19), (4, 19)], fill=3)
    d.rectangle([11, 9, 12, 14], fill=2)
    d.rectangle([11, 16, 12, 17], fill=2)
    icons.append({"name": "HAZARD_BUMP", "c1": (235, 36, 36), "c2": (16, 16, 16), "c3": (255, 216, 32), "data": pack_2bpp(im)})

    return icons


LANE_MASKS = [
    ("kLaneIconCar", 18, 12, [
        "....##########....",
        "...############...",
        "..###........###..",
        "..##..........##..",
        "##################",
        ".################.",
        ".###..######..###.",
        ".################.",
        ".################.",
        "..####......####..",
        "..####......####..",
        "...##........##...",
    ]),
    ("kLaneIconBus", 16, 13, [
        "..############..",
        ".##############.",
        ".##..........##.",
        ".##..........##.",
        ".##..........##.",
        ".##..........##.",
        ".##############.",
        ".##..######..##.",
        ".##############.",
        ".##############.",
        ".####......####.",
        ".####......####.",
        "..##........##..",
    ]),
    ("kLaneIconMoto", 18, 13, [
        "......###.........",
        "......###.........",
        ".....#####........",
        ".....####...###...",
        "....#####..##.....",
        "...#########......",
        "..###########.....",
        "..###.#######.##..",
        ".##.##..##..##.##.",
        "##...##....##...##",
        "##...##....##...##",
        ".##.##......##.##.",
        "..###........###..",
    ]),
    ("kLaneIconCarSm", 14, 10, [
        "...########...",
        "..##########..",
        ".##........##.",
        "##############",
        ".############.",
        ".##..####..##.",
        ".############.",
        ".###......###.",
        ".###......###.",
        "..#........#..",
    ]),
    ("kLaneIconMotoSm", 14, 10, [
        "....###.......",
        "....###.##....",
        "...######.....",
        "..#######.....",
        ".##########...",
        ".##.#####.##..",
        "##..##..##.##.",
        "##..##..##..##",
        "##..##..##..##",
        ".####....####.",
    ]),
]


def pack_1bpp_mask(rows: list[str], w: int, h: int) -> tuple[int, list[int]]:
    assert len(rows) == h and all(len(r) == w for r in rows)
    stride = (w + 7) // 8
    out = []
    for row in rows:
        for b_idx in range(stride):
            byte = 0
            for bit in range(8):
                x = b_idx * 8 + bit
                if x < w and row[x] == "#":
                    byte |= (1 << (7 - bit))
            out.append(byte)
    return stride, out


def rgb565(r: int, g: int, b: int) -> int:
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


def main():
    icons = make_icons()
    out_path = Path(__file__).resolve().parents[1] / "core" / "sign_icons.hpp"
    lines = [
        "#pragma once",
        "// Auto-generated by moto_nav/tools/gen_sign_icons.py — 7 x 24x24 2bpp icons (1,050 B Flash)",
        "#include <cstdint>",
        "",
        "namespace motonav {",
        "",
        "struct SignIcon2bpp {",
        "    uint16_t pal[3]; // index 1, 2, 3 (0 = transparent)",
        "    uint8_t px[144]; // 24*24 * 2bpp",
        "};",
        "",
        "inline const SignIcon2bpp kSignIcons[7] = {",
    ]
    for ic in icons:
        c1, c2, c3 = rgb565(*ic["c1"]), rgb565(*ic["c2"]), rgb565(*ic["c3"])
        hex_bytes = ", ".join(f"0x{b:02X}u" for b in ic["data"])
        lines.append(f"    {{ // {ic['name']}")
        lines.append(f"        {{0x{c1:04X}u, 0x{c2:04X}u, 0x{c3:04X}u}},")
        lines.append(f"        {{{hex_bytes}}}")
        lines.append("    },")
    lines.extend([
        "};",
        "",
        "inline void draw_sign_icon_24_band(uint16_t* band_px, int w, int y0, int h,",
        "                                   int x, int y, uint8_t sign_type, bool swap_bytes) noexcept {",
        "    if (!band_px || sign_type == 0u || sign_type > 7u) return;",
        "    if (y + 24 <= y0 || y >= y0 + h || x + 24 <= 0 || x >= w) return;",
        "    const SignIcon2bpp& ic = kSignIcons[sign_type - 1u];",
        "    const int sy0 = (y < y0) ? (y0 - y) : 0;",
        "    const int sy1 = (y + 24 > y0 + h) ? (y0 + h - y) : 24;",
        "    const int sx0 = (x < 0) ? -x : 0;",
        "    const int sx1 = (x + 24 > w) ? (w - x) : 24;",
        "    for (int yy = sy0; yy < sy1; ++yy) {",
        "        uint16_t* row = band_px + (y + yy - y0) * w;",
        "        const uint8_t* src = ic.px + yy * 6;",
        "        for (int xx = sx0; xx < sx1; ++xx) {",
        "            const uint8_t b = src[xx >> 2];",
        "            const uint8_t idx = (b >> ((3 - (xx & 3)) * 2)) & 0x03u;",
        "            if (idx == 0u) continue;",
        "            const uint16_t col = ic.pal[idx - 1u];",
        "            row[x + xx] = swap_bytes ? static_cast<uint16_t>((col >> 8) | (col << 8)) : col;",
        "        }",
        "    }",
        "}",
        "",
        "struct MaskIcon {",
        "    uint8_t w;",
        "    uint8_t h;",
        "    uint8_t stride;",
        "    const uint8_t* px;",
        "};",
        "",
    ])
    mask_bytes = 0
    for name, mw, mh, rows in LANE_MASKS:
        stride, raw = pack_1bpp_mask(rows, mw, mh)
        mask_bytes += len(raw)
        hbytes = ", ".join(f"0x{b:02X}u" for b in raw)
        lines.append(f"inline constexpr uint8_t {name}Data[] = {{{hbytes}}};")
        lines.append(f"inline constexpr MaskIcon {name}{{{mw}u, {mh}u, {stride}u, {name}Data}};")
    lines.extend([
        "",
        "inline void draw_mask_icon_band(uint16_t* band_px, int w, int y0, int h,",
        "                                 int x, int y, const MaskIcon& ic,",
        "                                 uint16_t color_native, bool swap_bytes) noexcept {",
        "    if (!band_px || !ic.px || y + ic.h <= y0 || y >= y0 + h || x + ic.w <= 0 || x >= w) return;",
        "    const uint16_t px_col = swap_bytes ? static_cast<uint16_t>((color_native >> 8) | (color_native << 8)) : color_native;",
        "    const int sy0 = (y < y0) ? (y0 - y) : 0;",
        "    const int sy1 = (y + ic.h > y0 + h) ? (y0 + h - y) : ic.h;",
        "    const int sx0 = (x < 0) ? -x : 0;",
        "    const int sx1 = (x + ic.w > w) ? (w - x) : ic.w;",
        "    for (int yy = sy0; yy < sy1; ++yy) {",
        "        uint16_t* row = band_px + (y + yy - y0) * w;",
        "        const uint8_t* src = ic.px + yy * ic.stride;",
        "        for (int xx = sx0; xx < sx1; ++xx) {",
        "            if ((src[xx >> 3] & (0x80u >> (xx & 7))) != 0u) {",
        "                row[x + xx] = px_col;",
        "            }",
        "        }",
        "    }",
        "}",
        "",
        "} // namespace motonav",
        "",
    ])
    out_path.write_text("\n".join(lines), encoding="utf-8")
    print(f"Wrote {out_path} ({len(icons) * (6 + 144) + mask_bytes} bytes Flash payload)")


if __name__ == "__main__":
    main()
