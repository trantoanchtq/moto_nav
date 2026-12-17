#pragma once
#include <cstdint>

#include "band_renderer.hpp"

namespace motonav {

void render_hud_band(const FrameScene& scene, int y0, int h,
                     uint16_t* band_px, bool swap_bytes) noexcept;

} // namespace motonav
