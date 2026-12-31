#pragma once

#include "core/types.h"

#include <cstddef>

namespace octa::security {

using Digest = u64;

// 运行时熵与轻量确定性 PRNG（仅用于加固随机化，非密码学安全保证）
struct Entropy {
    static u64 ticks();
    static u64 mix();
    static u32 thread_id();
};

u64 fnv1a64(const void *data, std::size_t len, u64 seed = 14695981039346656037ull);
u64 splitmix64(u64 &state);
u64 combine64(u64 a, u64 b);

// SipHash-2-4 风格密钥化 64-bit MAC：用于密封状态与完整性标签
u64 mac64(const void *data, std::size_t len, u64 key);

// 分块滚动哈希：同一字节在不同块偏移处得到不同摘要，抵御等值块替换
Digest block_digest(const void *data, std::size_t len, u32 block_index, u64 key);

}  // namespace octa::security
