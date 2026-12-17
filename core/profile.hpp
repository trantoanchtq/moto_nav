#pragma once
#include <cstddef>
#include <cstdint>

namespace motonav {

static constexpr size_t kTileSlots      = 9u;
static constexpr size_t kTileSlotBytes  = 4096u;
static constexpr size_t kRouteMaxVerts  = 768u;
static constexpr size_t kMaxProjVerts   = 3072u; // 3072 * 4B = 12 KiB static projection buffer
static constexpr size_t kMaxDrawPolys   = 512u;
static constexpr size_t kMaxDrawLabels  = 32u;
static constexpr size_t kRxRingBytes    = 8192u;
static constexpr int    kBandHeight     = 32;
static constexpr int    kDefaultW       = 240;
static constexpr int    kDefaultH       = 320;
static constexpr int    kMaxScreenW     = 466;
static constexpr int    kMaxScreenH     = 466;

} // namespace motonav
