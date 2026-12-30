#pragma once

#include "core/types.h"

#include <cstring>
#include <string>

namespace octa::resource {

// 显式小端二进制读取器：所有读取带边界检查，拒绝越界/截断数据
class BinaryReader {
public:
    BinaryReader(const u8 *data, std::size_t size) : data_(data), size_(size) {}

    bool seek(std::size_t offset)
    {
        if (offset > size_) return false;
        pos_ = offset;
        return true;
    }
    bool skip(std::size_t n)
    {
        if (n > size_ - pos_) return false;
        pos_ += n;
        return true;
    }
    std::size_t tell() const { return pos_; }
    std::size_t size() const { return size_; }
    bool remaining(std::size_t n) const { return n <= size_ - pos_; }

    bool read_bytes(void *dst, std::size_t n)
    {
        if (!dst || !remaining(n)) return false;
        if (n > 0) std::memcpy(dst, data_ + pos_, n);
        pos_ += n;
        return true;
    }

    bool read_u8(u8 &v) { return read_bytes(&v, 1); }
    bool read_i8(i8 &v) { return read_bytes(&v, 1); }

    bool read_u16(u16 &v)
    {
        u8 b[2];
        if (!read_bytes(b, 2)) return false;
        v = static_cast<u16>(b[0] | (static_cast<u16>(b[1]) << 8));
        return true;
    }
    bool read_i16(i16 &v)
    {
        u16 t = 0;
        if (!read_u16(t)) return false;
        v = static_cast<i16>(t);
        return true;
    }
    bool read_u32(u32 &v)
    {
        u8 b[4];
        if (!read_bytes(b, 4)) return false;
        v = static_cast<u32>(b[0]) | (static_cast<u32>(b[1]) << 8) |
            (static_cast<u32>(b[2]) << 16) | (static_cast<u32>(b[3]) << 24);
        return true;
    }
    bool read_i32(i32 &v)
    {
        u32 t = 0;
        if (!read_u32(t)) return false;
        v = static_cast<i32>(t);
        return true;
    }
    bool read_f32(f32 &v)
    {
        u32 t = 0;
        if (!read_u32(t)) return false;
        std::memcpy(&v, &t, sizeof(v));
        return true;
    }
    bool read_f64(f64 &v)
    {
        u8 b[8];
        if (!read_bytes(b, 8)) return false;
        const u64 t = static_cast<u64>(b[0]) | (static_cast<u64>(b[1]) << 8) |
                      (static_cast<u64>(b[2]) << 16) | (static_cast<u64>(b[3]) << 24) |
                      (static_cast<u64>(b[4]) << 32) | (static_cast<u64>(b[5]) << 40) |
                      (static_cast<u64>(b[6]) << 48) | (static_cast<u64>(b[7]) << 56);
        std::memcpy(&v, &t, sizeof(v));
        return true;
    }

    // 读取定长字段并截断到第一个 NUL
    bool read_fixed_string(char *dst, std::size_t max_len)
    {
        if (!read_bytes(dst, max_len)) return false;
        std::size_t len = 0;
        while (len < max_len && dst[len] != '\0') ++len;
        dst[len] = '\0';
        return true;
    }

    std::string read_fixed_std_string(std::size_t len)
    {
        char buf[256];
        if (len > sizeof(buf)) len = sizeof(buf);
        if (!read_fixed_string(buf, len)) return {};
        return std::string(buf);
    }

private:
    const u8 *data_ = nullptr;
    std::size_t size_ = 0;
    std::size_t pos_ = 0;
};

}  // namespace octa::resource
