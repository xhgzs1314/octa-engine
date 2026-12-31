#include "security/hash.h"

#include <chrono>
#include <cstring>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace octa::security {

u64 Entropy::ticks()
{
    LARGE_INTEGER counter{};
    if (QueryPerformanceCounter(&counter)) return static_cast<u64>(counter.QuadPart);
    return static_cast<u64>(
        std::chrono::steady_clock::now().time_since_epoch().count());
}

u64 Entropy::mix()
{
    u64 state = ticks();
    state = combine64(state, reinterpret_cast<u64>(&state));
    state = combine64(state, static_cast<u64>(GetCurrentProcessId()));
    state = combine64(state, thread_id());
    state = combine64(state, static_cast<u64>(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    return splitmix64(state);
}

u32 Entropy::thread_id()
{
    return static_cast<u32>(GetCurrentThreadId());
}

u64 fnv1a64(const void *data, std::size_t len, u64 seed)
{
    constexpr u64 kPrime = 1099511628211ull;
    u64 h = seed;
    const auto *p = static_cast<const u8 *>(data);
    for (std::size_t i = 0; i < len; ++i) {
        h ^= static_cast<u64>(p[i]);
        h *= kPrime;
    }
    return h;
}

u64 splitmix64(u64 &state)
{
    state += 0x9e3779b97f4a7c15ull;
    u64 z = state;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

u64 combine64(u64 a, u64 b)
{
    u64 h = a ^ (b + 0x9e3779b97f4a7c15ull + (a << 6) + (a >> 2));
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33;
    h *= 0xc4ceb9fe1a85ec53ull;
    h ^= h >> 33;
    return h;
}

namespace {

inline u64 rotl64(u64 x, int b)
{
    return (x << b) | (x >> (64 - b));
}

// SipRound 压缩函数
inline void sip_round(u64 &v0, u64 &v1, u64 &v2, u64 &v3)
{
    v0 += v1;
    v1 = rotl64(v1, 13);
    v1 ^= v0;
    v0 = rotl64(v0, 32);
    v2 += v3;
    v3 = rotl64(v3, 16);
    v3 ^= v2;
    v0 += v3;
    v3 = rotl64(v3, 21);
    v3 ^= v0;
    v2 += v1;
    v1 = rotl64(v1, 17);
    v1 ^= v2;
    v2 = rotl64(v2, 32);
}

u64 load_le64(const u8 *p)
{
    u64 v = 0;
    for (int i = 0; i < 8; ++i) v |= static_cast<u64>(p[i]) << (8 * i);
    return v;
}

}  // namespace

u64 mac64(const void *data, std::size_t len, u64 key)
{
    const u64 k0 = key;
    const u64 k1 = combine64(key, 0x517cc1b727220a95ull);
    u64 v0 = 0x736f6d6570736575ull ^ k0;
    u64 v1 = 0x646f72616e646f6dull ^ k1;
    u64 v2 = 0x6c7967656e657261ull ^ k0;
    u64 v3 = 0x7465646279746573ull ^ k1;

    const auto *in = static_cast<const u8 *>(data);
    const std::size_t whole = len & ~std::size_t(7);
    for (std::size_t i = 0; i < whole; i += 8) {
        const u64 m = load_le64(in + i);
        v3 ^= m;
        sip_round(v0, v1, v2, v3);
        sip_round(v0, v1, v2, v3);
        v0 ^= m;
    }

    u64 b = static_cast<u64>(len & 0xff) << 56;
    const std::size_t rem = len - whole;
    for (std::size_t i = 0; i < rem; ++i) b |= static_cast<u64>(in[whole + i]) << (8 * i);
    v3 ^= b;
    sip_round(v0, v1, v2, v3);
    sip_round(v0, v1, v2, v3);
    v0 ^= b;
    v2 ^= 0xff;
    for (int i = 0; i < 4; ++i) sip_round(v0, v1, v2, v3);
    return v0 ^ v1 ^ v2 ^ v3;
}

Digest block_digest(const void *data, std::size_t len, u32 block_index, u64 key)
{
    const u64 tag = combine64(key, static_cast<u64>(block_index));
    // 带块位置与长度的密钥化摘要，防止相同内容块互换而不被察觉
    const u64 body = mac64(data, len, tag);
    u64 tail = static_cast<u64>(len);
    return combine64(body, mac64(&tail, sizeof(tail), tag ^ 0xa5a5a5a5a5a5a5a5ull));
}

}  // namespace octa::security
