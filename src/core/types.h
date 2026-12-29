#pragma once

#include <cstddef>
#include <cstdint>

namespace octa {

using u8  = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using i8  = std::int8_t;
using i16 = std::int16_t;
using i32 = std::int32_t;
using i64 = std::int64_t;
using f32 = float;
using f64 = double;

using Handle = u32;
constexpr Handle kInvalidHandle = 0;

template <typename T>
struct Span {
    T *data = nullptr;
    std::size_t size = 0;

    T &operator[](std::size_t i) const { return data[i]; }
};

}  // namespace octa
