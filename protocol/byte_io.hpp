#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace motonav {

class ByteReader {
public:
    ByteReader(const uint8_t* data, size_t len) noexcept
        : data_(data), len_(len), pos_(0), ok_(data != nullptr || len == 0) {}

    bool ok() const noexcept { return ok_; }
    size_t pos() const noexcept { return pos_; }
    size_t remaining() const noexcept { return (ok_ && pos_ <= len_) ? (len_ - pos_) : 0u; }

    bool require(size_t n) noexcept {
        if (!ok_ || n > len_ - pos_) {
            ok_ = false;
            return false;
        }
        return true;
    }

    uint8_t read_u8() noexcept {
        if (!require(1)) return 0;
        return data_[pos_++];
    }

    int8_t read_i8() noexcept {
        return static_cast<int8_t>(read_u8());
    }

    uint16_t read_u16() noexcept {
        if (!require(2)) return 0;
        const uint16_t v = static_cast<uint16_t>(data_[pos_]) |
                           (static_cast<uint16_t>(data_[pos_ + 1]) << 8);
        pos_ += 2;
        return v;
    }

    int16_t read_i16() noexcept {
        return static_cast<int16_t>(read_u16());
    }

    uint32_t read_u32() noexcept {
        if (!require(4)) return 0;
        const uint32_t v = static_cast<uint32_t>(data_[pos_]) |
                           (static_cast<uint32_t>(data_[pos_ + 1]) << 8) |
                           (static_cast<uint32_t>(data_[pos_ + 2]) << 16) |
                           (static_cast<uint32_t>(data_[pos_ + 3]) << 24);
        pos_ += 4;
        return v;
    }

    int32_t read_i32() noexcept {
        return static_cast<int32_t>(read_u32());
    }

    bool read_bytes(uint8_t* dst, size_t n) noexcept {
        if (!require(n)) return false;
        if (n > 0 && dst != nullptr) {
            std::memcpy(dst, data_ + pos_, n);
        }
        pos_ += n;
        return true;
    }

    const uint8_t* ptr() const noexcept { return data_ + pos_; }

private:
    const uint8_t* data_;
    size_t len_;
    size_t pos_;
    bool ok_;
};

class ByteWriter {
public:
    ByteWriter(uint8_t* dst, size_t cap) noexcept
        : dst_(dst), cap_(cap), pos_(0), ok_(dst != nullptr || cap == 0) {}

    bool ok() const noexcept { return ok_; }
    size_t pos() const noexcept { return pos_; }
    size_t remaining() const noexcept { return (ok_ && pos_ <= cap_) ? (cap_ - pos_) : 0u; }

    bool ensure(size_t n) noexcept {
        if (!ok_ || n > cap_ - pos_) {
            ok_ = false;
            return false;
        }
        return true;
    }

    bool write_u8(uint8_t v) noexcept {
        if (!ensure(1)) return false;
        dst_[pos_++] = v;
        return true;
    }

    bool write_i8(int8_t v) noexcept {
        return write_u8(static_cast<uint8_t>(v));
    }

    bool write_u16(uint16_t v) noexcept {
        if (!ensure(2)) return false;
        dst_[pos_++] = static_cast<uint8_t>(v & 0xFFu);
        dst_[pos_++] = static_cast<uint8_t>((v >> 8) & 0xFFu);
        return true;
    }

    bool write_i16(int16_t v) noexcept {
        return write_u16(static_cast<uint16_t>(v));
    }

    bool write_u32(uint32_t v) noexcept {
        if (!ensure(4)) return false;
        dst_[pos_++] = static_cast<uint8_t>(v & 0xFFu);
        dst_[pos_++] = static_cast<uint8_t>((v >> 8) & 0xFFu);
        dst_[pos_++] = static_cast<uint8_t>((v >> 16) & 0xFFu);
        dst_[pos_++] = static_cast<uint8_t>((v >> 24) & 0xFFu);
        return true;
    }

    bool write_i32(int32_t v) noexcept {
        return write_u32(static_cast<uint32_t>(v));
    }

    bool write_bytes(const uint8_t* src, size_t n) noexcept {
        if (!ensure(n)) return false;
        if (n > 0 && src != nullptr) {
            std::memcpy(dst_ + pos_, src, n);
        }
        pos_ += n;
        return true;
    }

private:
    uint8_t* dst_;
    size_t cap_;
    size_t pos_;
    bool ok_;
};

} // namespace motonav
