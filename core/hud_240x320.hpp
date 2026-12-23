#pragma once
#include <cstdint>

#include "band_renderer.hpp"

namespace motonav {

void render_hud_band(const FrameScene& scene, int y0, int h,
                     uint16_t* band_px, bool swap_bytes) noexcept;

void render_ota_band(int width, int height, uint8_t theme,
                     const char* title, const char* line1, const char* line2,
                     int progress_pct, int y0, int h,
                     uint16_t* band_px, bool swap_bytes) noexcept;

} // namespace motonav
