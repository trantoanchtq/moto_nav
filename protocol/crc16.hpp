#pragma once
#include <cstddef>
#include <cstdint>

namespace motonav {

// CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF, MSB-first, no xorout.
// Canonical check: crc16_ccitt("123456789", 9) == 0x29B1.
inline uint16_t crc16_ccitt(const uint8_t* data, size_t len) noexcept {
    uint16_t crc = 0xFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= static_cast<uint16_t>(data[i]) << 8;
        for (int b = 0; b < 8; ++b) {
            if (crc & 0x8000u) {
                crc = static_cast<uint16_t>((crc << 1) ^ 0x1021u);
            } else {
                crc = static_cast<uint16_t>(crc << 1);
            }
        }
    }
    return crc;
}

} // namespace motonav
