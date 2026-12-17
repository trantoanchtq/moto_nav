#pragma once
#include <cstdint>
#include <cstdio>
#include <vector>

namespace motonav {

// Zero-dependency uncompressed DEFLATE PNG writer for RGB565 buffers (host tools/tests only).
inline bool write_rgb565_png(const char* path, const uint16_t* px, int w, int h, bool input_is_swapped = false) noexcept {
    if (!path || !px || w <= 0 || h <= 0) return false;

    auto crc32_calc = [](const uint8_t* d, size_t n) -> uint32_t {
        uint32_t c = 0xFFFFFFFFu;
        for (size_t i = 0; i < n; ++i) {
            c ^= d[i];
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) ? ((c >> 1) ^ 0xEDB88320u) : (c >> 1);
            }
        }
        return c ^ 0xFFFFFFFFu;
    };

    auto push_be32 = [](std::vector<uint8_t>& v, uint32_t x) {
        v.push_back(static_cast<uint8_t>((x >> 24) & 0xFFu));
        v.push_back(static_cast<uint8_t>((x >> 16) & 0xFFu));
        v.push_back(static_cast<uint8_t>((x >> 8) & 0xFFu));
        v.push_back(static_cast<uint8_t>(x & 0xFFu));
    };

    auto append_chunk = [&](std::vector<uint8_t>& png, const char tag[4], const uint8_t* data, size_t len) {
        push_be32(png, static_cast<uint32_t>(len));
        const size_t crc_start = png.size();
        png.push_back(static_cast<uint8_t>(tag[0]));
        png.push_back(static_cast<uint8_t>(tag[1]));
        png.push_back(static_cast<uint8_t>(tag[2]));
        png.push_back(static_cast<uint8_t>(tag[3]));
        if (len > 0u && data) png.insert(png.end(), data, data + len);
        const uint32_t crc = crc32_calc(png.data() + crc_start, 4u + len);
        push_be32(png, crc);
    };

    const size_t row_raw = static_cast<size_t>(1 + w * 3);
    std::vector<uint8_t> raw;
    raw.reserve(row_raw * static_cast<size_t>(h));
    for (int y = 0; y < h; ++y) {
        raw.push_back(0u); // filter type 0
        for (int x = 0; x < w; ++x) {
            uint16_t c = px[y * w + x];
            if (input_is_swapped) {
                c = static_cast<uint16_t>((c >> 8) | (c << 8));
            }
            const uint8_t r = static_cast<uint8_t>((((c >> 11) & 0x1Fu) * 255u + 15u) / 31u);
            const uint8_t g = static_cast<uint8_t>((((c >> 5) & 0x3Fu) * 255u + 31u) / 63u);
            const uint8_t b = static_cast<uint8_t>(((c & 0x1Fu) * 255u + 15u) / 31u);
            raw.push_back(r);
            raw.push_back(g);
            raw.push_back(b);
        }
    }

    // Wrap raw in zlib stored blocks (no compression needed for 240x320 test/snap images)
    std::vector<uint8_t> zlib;
    zlib.reserve(raw.size() + 64u);
    zlib.push_back(0x78u);
    zlib.push_back(0x01u);

    size_t pos = 0u;
    uint32_t s1 = 1u, s2 = 0u;
    for (uint8_t b : raw) {
        s1 = (s1 + b) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }
    while (pos < raw.size()) {
        const size_t blk = (raw.size() - pos > 65535u) ? 65535u : (raw.size() - pos);
        const bool last = (pos + blk == raw.size());
        zlib.push_back(last ? 0x01u : 0x00u);
        zlib.push_back(static_cast<uint8_t>(blk & 0xFFu));
        zlib.push_back(static_cast<uint8_t>((blk >> 8) & 0xFFu));
        const uint16_t nlen = static_cast<uint16_t>(~static_cast<uint16_t>(blk));
        zlib.push_back(static_cast<uint8_t>(nlen & 0xFFu));
        zlib.push_back(static_cast<uint8_t>((nlen >> 8) & 0xFFu));
        zlib.insert(zlib.end(), raw.begin() + pos, raw.begin() + pos + blk);
        pos += blk;
    }
    push_be32(zlib, (s2 << 16) | s1);

    std::vector<uint8_t> png = {137u, 80u, 78u, 71u, 13u, 10u, 26u, 10u};
    std::vector<uint8_t> ihdr;
    push_be32(ihdr, static_cast<uint32_t>(w));
    push_be32(ihdr, static_cast<uint32_t>(h));
    ihdr.push_back(8u); // bit depth
    ihdr.push_back(2u); // RGB
    ihdr.push_back(0u);
    ihdr.push_back(0u);
    ihdr.push_back(0u);
    append_chunk(png, "IHDR", ihdr.data(), ihdr.size());
    append_chunk(png, "IDAT", zlib.data(), zlib.size());
    append_chunk(png, "IEND", nullptr, 0u);

    std::FILE* fp = std::fopen(path, "wb");
    if (!fp) return false;
    const size_t written = std::fwrite(png.data(), 1u, png.size(), fp);
    std::fclose(fp);
    return written == png.size();
}

} // namespace motonav
