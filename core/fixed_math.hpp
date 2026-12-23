#pragma once
#include <cstdint>

namespace motonav {

// Quarter-wave sine table in Q15 (0..90 degrees inclusive, 1 deg step).
// sin(90 deg) = 32767 to fit signed int16_t cleanly.
inline constexpr int16_t kSinQ15Table[91] = {
        0,   572,  1144,  1715,  2286,  2856,  3425,  3993,  4560,  5126,
     5690,  6252,  6813,  7371,  7927,  8481,  9032,  9580, 10126, 10668,
    11207, 11743, 12275, 12803, 13328, 13848, 14365, 14876, 15384, 15886,
    16384, 16877, 17364, 17847, 18324, 18795, 19261, 19720, 20174, 20622,
    21063, 21498, 21926, 22348, 22763, 23170, 23571, 23965, 24351, 24730,
    25102, 25466, 25822, 26170, 26510, 26842, 27166, 27482, 27789, 28088,
    28378, 28660, 28932, 29197, 29452, 29698, 29935, 30163, 30382, 30592,
    30792, 30983, 31164, 31336, 31499, 31651, 31795, 31928, 32052, 32166,
    32270, 32365, 32449, 32524, 32588, 32643, 32688, 32723, 32748, 32763,
    32767
};

inline int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi) noexcept {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

inline int32_t abs_i32(int32_t v) noexcept {
    if (v == (-2147483647 - 1)) return 2147483647;
    return (v < 0) ? -v : v;
}

inline uint32_t isqrt32(uint32_t n) noexcept {
    if (n <= 1u) return n;
#if defined(__GNUC__) || defined(__clang__)
    uint32_t bit = 1u << ((31u - static_cast<uint32_t>(__builtin_clz(n))) & ~1u);
#else
    uint32_t bit = 1u << 30;
    while (bit > n) bit >>= 2;
#endif
    uint32_t res = 0u;
    while (bit != 0u) {
        if (n >= res + bit) {
            n -= res + bit;
            res = (res >> 1) + bit;
        } else {
            res >>= 1;
        }
        bit >>= 2;
    }
    return res;
}

inline uint32_t isqrt64(uint64_t n) noexcept {
    if (n <= 0xFFFFFFFFull) return isqrt32(static_cast<uint32_t>(n));
#if defined(__GNUC__) || defined(__clang__)
    uint64_t bit = 1ull << ((63u - static_cast<uint32_t>(__builtin_clzll(n))) & ~1u);
#else
    uint64_t bit = 1ull << 62;
    while (bit > n) bit >>= 2;
#endif
    uint64_t res = 0ull;
    while (bit != 0ull) {
        if (n >= res + bit) {
            n -= res + bit;
            res = (res >> 1) + bit;
        } else {
            res >>= 1;
        }
        bit >>= 2;
    }
    return static_cast<uint32_t>(res);
}

// sin(cdeg) in Q15 (-32767..+32767), cdeg in 0..35999 (wrapping safely)
inline int32_t sin_q15(int32_t cdeg) noexcept {
    int32_t a = cdeg % 36000;
    if (a < 0) a += 36000;

    bool neg = false;
    if (a >= 18000) {
        a -= 18000;
        neg = true;
    }
    if (a > 9000) {
        a = 18000 - a;
    }
    const int32_t deg = a / 100;
    const int32_t rem = a - deg * 100;
    int32_t val = kSinQ15Table[deg];
    if (rem > 0 && deg < 90) {
        val += ((kSinQ15Table[deg + 1] - val) * rem) / 100;
    }
    return neg ? -val : val;
}

inline int32_t cos_q15(int32_t cdeg) noexcept {
    return sin_q15(cdeg + 9000);
}

// Clockwise from North (+Y) heading in centidegrees [0..35999], integer-only.
// +X is East, +Y is North.
inline uint16_t atan2_cdeg(int32_t dx, int32_t dy) noexcept {
    if (dx == 0 && dy == 0) return 0u;
    const int32_t adx = abs_i32(dx);
    const int32_t ady = abs_i32(dy);

    // Octant atan approximation: for t in [0, 1] scaled by 1024:
    // angle_cdeg ~ t * (4500 - (t_rem * 1050) / 1024) or minimax:
    // atan(u) ~= u * (45.0 + 16.0*(1-u) ... Wait: use accurate polynomial in Q12:
    // For u in [0, 1] (Q12 = 4096): atan(u) in deg ~= u * (57.2958 - u*(11.02 - ...))
    // Better: rational approx atan(u) ~= 45*u + 15.6*u*(1-u) deg (max error < 0.25 deg)
    int32_t base_cdeg = 0;
    if (adx <= ady) {
        // u in [0, 4096]
        const int32_t u = static_cast<int32_t>((static_cast<int64_t>(adx) * 4096) / ady);
        const int32_t corr = static_cast<int32_t>((static_cast<int64_t>(u) * (4096 - u) * 1560) >> 24);
        base_cdeg = ((u * 4500) >> 12) + corr;
    } else {
        const int32_t u = static_cast<int32_t>((static_cast<int64_t>(ady) * 4096) / adx);
        const int32_t corr = static_cast<int32_t>((static_cast<int64_t>(u) * (4096 - u) * 1560) >> 24);
        base_cdeg = 9000 - (((u * 4500) >> 12) + corr);
    }

    int32_t cdeg = 0;
    if (dx >= 0 && dy >= 0) {
        cdeg = base_cdeg;
    } else if (dx >= 0 && dy < 0) {
        cdeg = 18000 - base_cdeg;
    } else if (dx < 0 && dy < 0) {
        cdeg = 18000 + base_cdeg;
    } else {
        cdeg = 36000 - base_cdeg;
    }
    cdeg %= 36000;
    if (cdeg < 0) cdeg += 36000;
    return static_cast<uint16_t>(cdeg);
}

// Signed shortest angular difference (target - current) in [-18000, +18000] cdeg
inline int32_t angle_diff_cdeg(int32_t target_cdeg, int32_t current_cdeg) noexcept {
    int32_t d = (target_cdeg - current_cdeg) % 36000;
    if (d > 18000) d -= 36000;
    if (d < -18000) d += 36000;
    return d;
}

inline uint16_t wrap_cdeg(int32_t cdeg) noexcept {
    int32_t a = cdeg % 36000;
    if (a < 0) a += 36000;
    return static_cast<uint16_t>(a);
}

// Convert Mercator 0.5m units distance to ground decimeters (0.1m) using cos_lat0_q15.
// 1 unit = 0.5m Mercator -> 5 * cos_lat0 dm on ground.
inline uint32_t mercator_units_to_ground_dm(uint32_t dist_units_q4, uint16_t cos_lat0_q15) noexcept {
    // dist_units_q4 is distance * 16 (to preserve sub-unit accuracy on short segments)
    const uint64_t num = static_cast<uint64_t>(dist_units_q4) * 5ull * static_cast<uint64_t>(cos_lat0_q15);
    return static_cast<uint32_t>((num + (1ull << 18)) >> 19); // >> (4 + 15)
}

} // namespace motonav
