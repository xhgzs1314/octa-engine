#include "texcodec/texcodec.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace octa::texcodec {
namespace {

#include "astc_tables.inc"

constexpr u32 kMaxTexels = 36;
constexpr u32 kMaxWeights = 64;

struct IseInfo {
    u8 bits;
    u8 trits;
    u8 quints;
};

constexpr IseInfo kIseInfo[21] = {
    {1, 0, 0},  // QUANT_2
    {0, 1, 0},  // QUANT_3
    {2, 0, 0},  // QUANT_4
    {0, 0, 1},  // QUANT_5
    {1, 1, 0},  // QUANT_6
    {3, 0, 0},  // QUANT_8
    {1, 0, 1},  // QUANT_10
    {2, 1, 0},  // QUANT_12
    {4, 0, 0},  // QUANT_16
    {2, 0, 1},  // QUANT_20
    {3, 1, 0},  // QUANT_24
    {5, 0, 0},  // QUANT_32
    {3, 0, 1},  // QUANT_40
    {4, 1, 0},  // QUANT_48
    {6, 0, 0},  // QUANT_64
    {4, 0, 1},  // QUANT_80
    {5, 1, 0},  // QUANT_96
    {7, 0, 0},  // QUANT_128
    {5, 0, 1},  // QUANT_160
    {6, 1, 0},  // QUANT_192
    {8, 0, 0},  // QUANT_256
};

constexpr u32 kQuantLevels[21] = {2,  3,  4,  5,  6,  8,  10,  12,  16,  20, 24,
                                  32, 40, 48, 64, 80, 96, 128, 160, 192, 256};

inline u32 ise_bitcount(u32 count, u32 quant)
{
    if (quant >= 21) return 1024;
    const IseInfo &inf = kIseInfo[quant];
    u32 bits = static_cast<u32>(inf.bits) * count;
    if (inf.trits) bits += (8 * count + 4) / 5;
    if (inf.quints) bits += (7 * count + 2) / 3;
    return bits;
}

inline u32 bitrev8(u32 v)
{
    v = ((v & 0x0Fu) << 4) | ((v >> 4) & 0x0Fu);
    v = ((v & 0x33u) << 2) | ((v >> 2) & 0x33u);
    v = ((v & 0x55u) << 1) | ((v >> 1) & 0x55u);
    return v & 0xFFu;
}

inline u32 read_bits(const u8 *buf, u32 pos, u32 n)
{
    u32 v = 0;
    for (u32 i = 0; i < n; ++i) {
        const u32 bitpos = pos + i;
        v |= static_cast<u32>((buf[bitpos >> 3] >> (bitpos & 7u)) & 1u) << i;
    }
    return v;
}

inline void write_bits(u8 *buf, u32 pos, u32 val, u32 n)
{
    for (u32 i = 0; i < n; ++i) {
        const u32 bitpos = pos + i;
        const u8 mask = static_cast<u8>(1u << (bitpos & 7u));
        if ((val >> i) & 1u) buf[bitpos >> 3] |= mask;
        else buf[bitpos >> 3] &= static_cast<u8>(~mask);
    }
}

// ---- bounded integer sequence (BISE / trit-quint) codec ----

void decode_ise(u32 quant, u32 count, const u8 *buf, u32 bitpos, u8 *out)
{
    if (quant >= 21) {
        for (u32 i = 0; i < count; ++i) out[i] = 0;
        return;
    }
    const IseInfo inf = kIseInfo[quant];
    const u32 bits = inf.bits;
    const bool trits = inf.trits != 0;
    const bool quints = inf.quints != 0;
    u8 results[68] = {};
    u8 tq[22] = {};
    u32 lc = 0;
    u32 hc = 0;
    for (u32 i = 0; i < count; ++i) {
        results[i] = static_cast<u8>(read_bits(buf, bitpos, bits));
        bitpos += bits;
        if (trits) {
            static const u8 kTbits[5] = {2, 2, 1, 2, 1};
            static const u8 kTshift[5] = {0, 2, 4, 5, 7};
            static const u8 kNext[5] = {1, 2, 3, 4, 0};
            static const u8 kHinc[5] = {0, 0, 0, 0, 1};
            const u32 td = read_bits(buf, bitpos, kTbits[lc]);
            bitpos += kTbits[lc];
            tq[hc] |= static_cast<u8>(td << kTshift[lc]);
            hc += kHinc[lc];
            lc = kNext[lc];
        }
        if (quints) {
            static const u8 kQbits[3] = {3, 2, 2};
            static const u8 kQshift[3] = {0, 3, 5};
            static const u8 kNext[3] = {1, 2, 0};
            static const u8 kHinc[3] = {0, 0, 1};
            const u32 td = read_bits(buf, bitpos, kQbits[lc]);
            bitpos += kQbits[lc];
            tq[hc] |= static_cast<u8>(td << kQshift[lc]);
            hc += kHinc[lc];
            lc = kNext[lc];
        }
    }
    if (trits) {
        const u32 blocks = (count + 4) / 5;
        for (u32 i = 0; i < blocks; ++i) {
            const u8 *p = kTritDigits[tq[i]];
            for (u32 j = 0; j < 5; ++j) results[5 * i + j] |= static_cast<u8>(p[j] << bits);
        }
    }
    if (quints) {
        const u32 blocks = (count + 2) / 3;
        for (u32 i = 0; i < blocks; ++i) {
            const u8 *p = kQuintDigits[tq[i]];
            for (u32 j = 0; j < 3; ++j) results[3 * i + j] |= static_cast<u8>(p[j] << bits);
        }
    }
    for (u32 i = 0; i < count; ++i) out[i] = results[i];
}

void encode_ise(u32 quant, u32 count, const u8 *symbols, u8 *buf, u32 bitpos)
{
    if (quant >= 21) return;
    const IseInfo inf = kIseInfo[quant];
    const u32 bits = inf.bits;
    const u32 mask = (1u << bits) - 1u;
    if (inf.trits) {
        u32 i = 0;
        const u32 full = count / 5;
        for (u32 blk = 0; blk < full; ++blk) {
            const u32 i4 = static_cast<u32>(symbols[i + 4]) >> bits;
            const u32 i3 = static_cast<u32>(symbols[i + 3]) >> bits;
            const u32 i2 = static_cast<u32>(symbols[i + 2]) >> bits;
            const u32 i1 = static_cast<u32>(symbols[i + 1]) >> bits;
            const u32 i0 = static_cast<u32>(symbols[i + 0]) >> bits;
            const u32 t = kTritCode[i4 * 81 + i3 * 27 + i2 * 9 + i1 * 3 + i0];
            write_bits(buf, bitpos, (static_cast<u32>(symbols[i]) & mask) |
                                         (((t >> 0) & 0x3u) << bits),
                       bits + 2);
            bitpos += bits + 2;
            ++i;
            write_bits(buf, bitpos, (static_cast<u32>(symbols[i]) & mask) |
                                         (((t >> 2) & 0x3u) << bits),
                       bits + 2);
            bitpos += bits + 2;
            ++i;
            write_bits(buf, bitpos, (static_cast<u32>(symbols[i]) & mask) |
                                         (((t >> 4) & 0x1u) << bits),
                       bits + 1);
            bitpos += bits + 1;
            ++i;
            write_bits(buf, bitpos, (static_cast<u32>(symbols[i]) & mask) |
                                         (((t >> 5) & 0x3u) << bits),
                       bits + 2);
            bitpos += bits + 2;
            ++i;
            write_bits(buf, bitpos, (static_cast<u32>(symbols[i]) & mask) |
                                         (((t >> 7) & 0x1u) << bits),
                       bits + 1);
            bitpos += bits + 1;
            ++i;
        }
        if (i < count) {
            const u32 i4 = 0;
            const u32 i3 = (i + 3 < count) ? (static_cast<u32>(symbols[i + 3]) >> bits) : 0;
            const u32 i2 = (i + 2 < count) ? (static_cast<u32>(symbols[i + 2]) >> bits) : 0;
            const u32 i1 = (i + 1 < count) ? (static_cast<u32>(symbols[i + 1]) >> bits) : 0;
            const u32 i0 = static_cast<u32>(symbols[i + 0]) >> bits;
            const u32 t = kTritCode[i4 * 81 + i3 * 27 + i2 * 9 + i1 * 3 + i0];
            static const u8 kTbits[4] = {2, 2, 1, 2};
            static const u8 kTshift[4] = {0, 2, 4, 5};
            u32 j = 0;
            while (i < count) {
                const u32 pack = (static_cast<u32>(symbols[i]) & mask) |
                                 (((t >> kTshift[j]) & ((1u << kTbits[j]) - 1u)) << bits);
                write_bits(buf, bitpos, pack, bits + kTbits[j]);
                bitpos += bits + kTbits[j];
                ++i;
                ++j;
            }
        }
    } else if (inf.quints) {
        u32 i = 0;
        const u32 full = count / 3;
        for (u32 blk = 0; blk < full; ++blk) {
            const u32 i2 = static_cast<u32>(symbols[i + 2]) >> bits;
            const u32 i1 = static_cast<u32>(symbols[i + 1]) >> bits;
            const u32 i0 = static_cast<u32>(symbols[i + 0]) >> bits;
            const u32 t = kQuintCode[i2 * 25 + i1 * 5 + i0];
            write_bits(buf, bitpos, (static_cast<u32>(symbols[i]) & mask) |
                                         (((t >> 0) & 0x7u) << bits),
                       bits + 3);
            bitpos += bits + 3;
            ++i;
            write_bits(buf, bitpos, (static_cast<u32>(symbols[i]) & mask) |
                                         (((t >> 3) & 0x3u) << bits),
                       bits + 2);
            bitpos += bits + 2;
            ++i;
            write_bits(buf, bitpos, (static_cast<u32>(symbols[i]) & mask) |
                                         (((t >> 5) & 0x3u) << bits),
                       bits + 2);
            bitpos += bits + 2;
            ++i;
        }
        if (i < count) {
            const u32 i2 = 0;
            const u32 i1 = (i + 1 < count) ? (static_cast<u32>(symbols[i + 1]) >> bits) : 0;
            const u32 i0 = static_cast<u32>(symbols[i + 0]) >> bits;
            const u32 t = kQuintCode[i2 * 25 + i1 * 5 + i0];
            static const u8 kQbits[2] = {3, 2};
            static const u8 kQshift[2] = {0, 3};
            u32 j = 0;
            while (i < count) {
                const u32 pack = (static_cast<u32>(symbols[i]) & mask) |
                                 (((t >> kQshift[j]) & ((1u << kQbits[j]) - 1u)) << bits);
                write_bits(buf, bitpos, pack, bits + kQbits[j]);
                bitpos += bits + kQbits[j];
                ++i;
                ++j;
            }
        }
    } else {
        for (u32 i = 0; i < count; ++i) {
            write_bits(buf, bitpos, static_cast<u32>(symbols[i]) & mask, bits);
            bitpos += bits;
        }
    }
}

// ---- ASTC block mode / footprint ----

struct ModeInfo {
    u32 wx = 0;
    u32 wy = 0;
    bool dual = false;
    u32 wquant = 0;
    u32 wbits = 0;
};

bool parse_block_mode(u32 bm, ModeInfo &out)
{
    u32 base = (bm >> 4) & 1u;
    u32 h = (bm >> 9) & 1u;
    u32 d = (bm >> 10) & 1u;
    const u32 a = (bm >> 5) & 3u;
    u32 wx = 0;
    u32 wy = 0;
    if (bm & 3u) {
        base |= (bm & 3u) << 1;
        u32 b = (bm >> 7) & 3u;
        switch ((bm >> 2) & 3u) {
            case 0: wx = b + 4; wy = a + 2; break;
            case 1: wx = b + 8; wy = a + 2; break;
            case 2: wx = a + 2; wy = b + 8; break;
            default:
                b &= 1u;
                if (bm & 0x100u) {
                    wx = b + 2;
                    wy = a + 2;
                } else {
                    wx = a + 2;
                    wy = b + 6;
                }
                break;
        }
    } else {
        base |= ((bm >> 2) & 3u) << 1;
        if (((bm >> 2) & 3u) == 0) return false;
        const u32 b = (bm >> 9) & 3u;
        switch ((bm >> 7) & 3u) {
            case 0: wx = 12; wy = a + 2; break;
            case 1: wx = a + 2; wy = 12; break;
            case 2:
                wx = a + 6;
                wy = b + 6;
                d = 0;
                h = 0;
                break;
            default:
                switch ((bm >> 5) & 3u) {
                    case 0: wx = 6; wy = 10; break;
                    case 1: wx = 10; wy = 6; break;
                    default: return false;
                }
                break;
        }
    }
    const u32 wc = wx * wy * (d + 1);
    const u32 quant = (base - 2) + 6 * h;
    const u32 wb = ise_bitcount(wc, quant);
    if (wc > kMaxWeights || wb < 24 || wb > 96) return false;
    out.wx = wx;
    out.wy = wy;
    out.dual = d != 0;
    out.wquant = quant;
    out.wbits = wb;
    return true;
}

// ---- weight grid decimation ----

void interpolate_weights(const u8 *grid, u32 wx, u32 wy, u32 bw, u32 bh, u8 *out)
{
    if (wx == bw && wy == bh) {
        std::memcpy(out, grid, bw * bh);
        return;
    }
    for (u32 y = 0; y < bh; ++y) {
        const u32 y_weight = (((1024u + bh / 2u) / (bh - 1u)) * y * (wy - 1u) + 32u) >> 6;
        const u32 yf = y_weight & 0xFu;
        const u32 yi = y_weight >> 4;
        for (u32 x = 0; x < bw; ++x) {
            const u32 x_weight = (((1024u + bw / 2u) / (bw - 1u)) * x * (wx - 1u) + 32u) >> 6;
            const u32 xf = x_weight & 0xFu;
            const u32 xi = x_weight >> 4;
            const u32 qw0 = xi + yi * wx;
            const u32 idx[4] = {qw0, qw0 + 1, qw0 + wx, qw0 + wx + 1};
            const u32 prod = xf * yf;
            const u32 w3 = (prod + 8u) >> 4;
            const u32 w1 = xf - w3;
            const u32 w2 = yf - w3;
            const u32 w0 = 16u - xf - yf + w3;
            const u32 contrib[4] = {w0, w1, w2, w3};
            u32 sum = 0;
            for (int t = 0; t < 4; ++t) {
                if (contrib[t] == 0) continue;
                const u32 ci = idx[t] < wx * wy ? idx[t] : wx * wy - 1u;
                sum += contrib[t] * grid[ci];
            }
            out[y * bw + x] = static_cast<u8>((sum + 8u) >> 4);
        }
    }
}

// ---- procedural partitioning ----

u32 partition_hash(u32 inp)
{
    inp ^= inp >> 15;
    inp *= 0xEEDE0891u;
    inp ^= inp >> 5;
    inp += inp << 16;
    inp ^= inp >> 7;
    inp ^= inp >> 3;
    inp ^= inp << 6;
    inp ^= inp >> 17;
    return inp;
}

u8 select_partition(u32 seed, u32 x, u32 y, u32 part_count, bool small_block)
{
    if (small_block) {
        x <<= 1;
        y <<= 1;
    }
    const u32 s = seed + (part_count - 1) * 1024u;
    const u32 r = partition_hash(s);
    auto nib = [&](u32 sh) -> int {
        const u32 v = (r >> sh) & 0xFu;
        return static_cast<int>(v * v);
    };
    int s1 = nib(0);
    int s2 = nib(4);
    int s3 = nib(8);
    int s4 = nib(12);
    int s5 = nib(16);
    int s6 = nib(20);
    int s7 = nib(24);
    int s8 = nib(28);
    int s9 = nib(18);
    int s10 = nib(22);
    int s11 = nib(26);
    const u32 s12raw = ((r >> 30) | (r << 2)) & 0xFu;
    int s12 = static_cast<int>(s12raw * s12raw);
    int sh1 = 0, sh2 = 0;
    if (s & 1u) {
        sh1 = (s & 2u) ? 4 : 5;
        sh2 = (part_count == 3) ? 6 : 5;
    } else {
        sh1 = (part_count == 3) ? 6 : 5;
        sh2 = (s & 2u) ? 4 : 5;
    }
    const int sh3 = (s & 0x10u) ? sh1 : sh2;
    s1 >>= sh1; s2 >>= sh2; s3 >>= sh1; s4 >>= sh2;
    s5 >>= sh1; s6 >>= sh2; s7 >>= sh1; s8 >>= sh2;
    s9 >>= sh3; s10 >>= sh3; s11 >>= sh3; s12 >>= sh3;
    const int ix = static_cast<int>(x);
    const int iy = static_cast<int>(y);
    int a = (s1 * ix + s2 * iy + static_cast<int>(r >> 14)) & 0x3F;
    int b = (s3 * ix + s4 * iy + static_cast<int>(r >> 10)) & 0x3F;
    int c = (s5 * ix + s6 * iy + static_cast<int>(r >> 6)) & 0x3F;
    int d = (s7 * ix + s8 * iy + static_cast<int>(r >> 2)) & 0x3F;
    if (part_count <= 3) d = 0;
    if (part_count <= 2) c = 0;
    if (part_count <= 1) b = 0;
    if (a >= b && a >= c && a >= d) return 0;
    if (b >= c && b >= d) return 1;
    if (c >= d) return 2;
    return 3;
}

bool build_partition(u32 seed, u32 part_count, u32 bw, u32 bh, u8 *out)
{
    const bool small = bw * bh < 32u;
    for (u32 y = 0; y < bh; ++y) {
        for (u32 x = 0; x < bw; ++x) {
            out[y * bw + x] = select_partition(seed, x, y, part_count, small);
        }
    }
    return true;
}

// ---- color interpolation (UNORM8 output rounding) ----

inline int astc_interp(int a, int b, int w)
{
    const int a16 = a * 257;
    const int b16 = b * 257;
    const int v = a16 + (((b16 - a16) * w + 32) >> 6);
    return (v >> 8) & 0xFF;
}

inline int asr1(int v)
{
    return v >= 0 ? v / 2 : -(((-v) + 1) / 2);
}

void uncontract(int v[4])
{
    v[0] = asr1(v[0] + v[2]);
    v[1] = asr1(v[1] + v[2]);
}

void rgba_unpack_direct(int in0[4], int in1[4], int e0[4], int e1[4])
{
    if (in0[0] + in0[1] + in0[2] > in1[0] + in1[1] + in1[2]) {
        uncontract(in0);
        uncontract(in1);
        for (int c = 0; c < 4; ++c) std::swap(in0[c], in1[c]);
    }
    for (int c = 0; c < 4; ++c) {
        e0[c] = in0[c];
        e1[c] = in1[c];
    }
}

void rgba_unpack_delta(const int encA[4], const int encB[4], int e0[4], int e1[4], bool with_alpha)
{
    int base[4] = {};
    int delta[4] = {};
    for (int c = 0; c < 4; ++c) {
        base[c] = (encA[c] >> 1) | (encB[c] & 0x80);
        int d = (encB[c] >> 1) & 0x3F;
        if (d & 0x20) d -= 0x40;
        delta[c] = d;
    }
    const int rgb_sum = delta[0] + delta[1] + delta[2];
    int a[4];
    int b[4];
    for (int c = 0; c < 4; ++c) {
        a[c] = base[c];
        b[c] = base[c] + delta[c];
    }
    if (rgb_sum < 0) {
        uncontract(a);
        uncontract(b);
        for (int c = 0; c < 4; ++c) std::swap(a[c], b[c]);
    }
    for (int c = 0; c < 4; ++c) {
        e0[c] = std::max(0, std::min(255, a[c]));
        e1[c] = std::max(0, std::min(255, b[c]));
    }
    if (!with_alpha) {
        e0[3] = 255;
        e1[3] = 255;
    }
}

bool unpack_color_endpoints(u32 format, const int in[8], int e0[4], int e1[4])
{
    for (int c = 0; c < 4; ++c) {
        e0[c] = 0;
        e1[c] = 0;
    }
    switch (format) {
        case 0:  // LDR luminance, direct
            e0[0] = e0[1] = e0[2] = in[0];
            e1[0] = e1[1] = e1[2] = in[1];
            e0[3] = e1[3] = 255;
            return true;
        case 1: {  // LDR luminance, base+offset
            const int l0 = (in[0] >> 2) | (in[1] & 0xC0);
            int l1 = l0 + (in[1] & 0x3F);
            if (l1 > 255) l1 = 255;
            e0[0] = e0[1] = e0[2] = l0;
            e1[0] = e1[1] = e1[2] = l1;
            e0[3] = e1[3] = 255;
            return true;
        }
        case 4:  // LDR luminance+alpha, direct
            e0[0] = e0[1] = e0[2] = in[0];
            e1[0] = e1[1] = e1[2] = in[1];
            e0[3] = in[2];
            e1[3] = in[3];
            return true;
        case 5: {  // LDR luminance+alpha, base+offset
            int lum0 = in[0] | ((in[1] & 0x80) << 1);
            int alpha0 = in[2] | ((in[3] & 0x80) << 1);
            int lum1 = in[1] & 0x7F;
            int alpha1 = in[3] & 0x7F;
            if (lum1 & 0x40) lum1 -= 0x80;
            if (alpha1 & 0x40) alpha1 -= 0x80;
            lum0 >>= 1;
            alpha0 >>= 1;
            lum1 = asr1(lum1);
            alpha1 = asr1(alpha1);
            lum1 += lum0;
            alpha1 += alpha0;
            lum1 = std::max(0, std::min(255, lum1));
            alpha1 = std::max(0, std::min(255, alpha1));
            e0[0] = e0[1] = e0[2] = lum0;
            e1[0] = e1[1] = e1[2] = lum1;
            e0[3] = alpha0;
            e1[3] = alpha1;
            return true;
        }
        case 6: {  // LDR RGB, base+scale
            const int scale = in[3];
            e1[0] = in[0];
            e1[1] = in[1];
            e1[2] = in[2];
            e0[0] = (in[0] * scale) >> 8;
            e0[1] = (in[1] * scale) >> 8;
            e0[2] = (in[2] * scale) >> 8;
            e0[3] = e1[3] = 255;
            return true;
        }
        case 8: {  // LDR RGB, direct
            int a0[4] = {in[0], in[2], in[4], 0};
            int a1[4] = {in[1], in[3], in[5], 0};
            rgba_unpack_direct(a0, a1, e0, e1);
            e0[3] = e1[3] = 255;
            return true;
        }
        case 9: {  // LDR RGB, base+offset
            int a0[4] = {in[0], in[2], in[4], 0};
            int a1[4] = {in[1], in[3], in[5], 0};
            rgba_unpack_delta(a0, a1, e0, e1, false);
            return true;
        }
        case 10: {  // LDR RGB base+scale and alpha direct
            const int scale = in[3];
            e1[0] = in[0];
            e1[1] = in[1];
            e1[2] = in[2];
            e1[3] = in[5];
            e0[0] = (in[0] * scale) >> 8;
            e0[1] = (in[1] * scale) >> 8;
            e0[2] = (in[2] * scale) >> 8;
            e0[3] = in[4];
            return true;
        }
        case 12: {  // LDR RGBA, direct
            int a0[4] = {in[0], in[2], in[4], in[6]};
            int a1[4] = {in[1], in[3], in[5], in[7]};
            rgba_unpack_direct(a0, a1, e0, e1);
            return true;
        }
        case 13: {  // LDR RGBA, base+offset
            int a0[4] = {in[0], in[2], in[4], in[6]};
            int a1[4] = {in[1], in[3], in[5], in[7]};
            rgba_unpack_delta(a0, a1, e0, e1, true);
            return true;
        }
        default:
            return false;  // HDR endpoint formats are invalid in the LDR decode profile
    }
}

// ---- decoder ----

Status decode_block_impl(u32 bw, u32 bh, const u8 *src, u8 *dst_rgba)
{
    if (!src || !dst_rgba) return Status::InvalidArgument;
    if (bw < 4 || bw > 6 || bh < 4 || bh > 6) return Status::InvalidArgument;
    const u32 texels = bw * bh;
    u8 raw[24] = {};
    std::memcpy(raw, src, 16);
    const u32 bm = read_bits(raw, 0, 11);
    if ((bm & 0x1FFu) == 0x1FCu) {
        if (bm & 0x200u) return Status::BadBlock;  // F16 constant block invalid in LDR profile
        if (read_bits(raw, 10, 2) != 3) return Status::BadBlock;
        const u32 vx_low_s = read_bits(raw, 12, 8) | (read_bits(raw, 20, 5) << 8);
        const u32 vx_high_s = read_bits(raw, 25, 13);
        const u32 vx_low_t = read_bits(raw, 38, 8) | (read_bits(raw, 46, 5) << 8);
        const u32 vx_high_t = read_bits(raw, 51, 13);
        const bool all_ones = vx_low_s == 0x1FFF && vx_high_s == 0x1FFF && vx_low_t == 0x1FFF &&
                              vx_high_t == 0x1FFF;
        if ((vx_low_s >= vx_high_s || vx_low_t >= vx_high_t) && !all_ones) return Status::BadBlock;
        const u8 r = static_cast<u8>(read_bits(raw, 72, 8));
        const u8 g = static_cast<u8>(read_bits(raw, 88, 8));
        const u8 b = static_cast<u8>(read_bits(raw, 104, 8));
        const u8 a = static_cast<u8>(read_bits(raw, 120, 8));
        for (u32 i = 0; i < texels; ++i) {
            dst_rgba[i * 4 + 0] = r;
            dst_rgba[i * 4 + 1] = g;
            dst_rgba[i * 4 + 2] = b;
            dst_rgba[i * 4 + 3] = a;
        }
        return Status::Ok;
    }

    ModeInfo mi;
    if (!parse_block_mode(bm, mi)) return Status::BadBlock;
    if (mi.wx > bw || mi.wy > bh) return Status::BadBlock;

    u32 pos = 11;
    const u32 part_count = read_bits(raw, pos, 2) + 1;
    pos += 2;
    const u32 bits_for_weights = mi.wbits;
    u32 below_weights_pos = 128 - bits_for_weights;

    u8 rb[24] = {};
    for (u32 i = 0; i < 16; ++i) rb[i] = static_cast<u8>(bitrev8(src[15 - i]));
    const u32 grid_count = mi.wx * mi.wy;
    const u32 real_wc = grid_count * (mi.dual ? 2u : 1u);
    u8 wsym[64] = {};
    decode_ise(mi.wquant, real_wc, rb, 0, wsym);
    const u8 *wunq = kWeightUnquant[mi.wquant];
    u8 grid1[64] = {};
    u8 grid2[64] = {};
    if (mi.dual) {
        for (u32 i = 0; i < grid_count; ++i) {
            grid1[i] = wunq[wsym[2 * i]];
            grid2[i] = wunq[wsym[2 * i + 1]];
        }
    } else {
        for (u32 i = 0; i < grid_count; ++i) grid1[i] = wunq[wsym[i]];
    }

    u32 color_formats[4] = {};
    u32 partition_index = 0;
    u32 encoded_type_highpart_size = 0;
    u32 endpoint_pos = 17;
    if (part_count == 1) {
        color_formats[0] = read_bits(raw, 13, 4);
    } else {
        if (part_count == 4 && mi.dual) return Status::BadBlock;
        encoded_type_highpart_size = 3 * part_count - 4;
        if (below_weights_pos < encoded_type_highpart_size) return Status::BadBlock;
        below_weights_pos -= encoded_type_highpart_size;
        const u32 enc_low = read_bits(raw, 13 + 10, 6);
        const u32 enc_high = read_bits(raw, below_weights_pos, encoded_type_highpart_size);
        const u32 enc_type = enc_low | (enc_high << 6);
        const u32 baseclass = enc_type & 3u;
        if (baseclass == 0) {
            const u32 cf = (enc_type >> 2) & 0xFu;
            for (u32 i = 0; i < part_count; ++i) color_formats[i] = cf;
            below_weights_pos += encoded_type_highpart_size;
            encoded_type_highpart_size = 0;
        } else {
            const u32 bc = baseclass - 1;
            u32 bp = 2;
            for (u32 i = 0; i < part_count; ++i) {
                color_formats[i] = ((((enc_type >> bp) & 1u) + bc) << 2);
                ++bp;
            }
            for (u32 i = 0; i < part_count; ++i) {
                color_formats[i] |= (enc_type >> bp) & 3u;
                bp += 2;
            }
        }
        partition_index = read_bits(raw, 13, 10);
        endpoint_pos = 29;
    }

    u32 color_integer_count = 0;
    for (u32 i = 0; i < part_count; ++i) color_integer_count += ((color_formats[i] >> 2) + 1) * 2;
    if (color_integer_count > 18) return Status::BadBlock;
    int color_bits = (part_count == 1 ? 111 : 99) - static_cast<int>(bits_for_weights) -
                     static_cast<int>(encoded_type_highpart_size);
    if (mi.dual) color_bits -= 2;
    if (color_bits < 0) color_bits = 0;
    if (color_bits > 127) color_bits = 127;
    const signed char qtab = kQuantModeTable[color_integer_count >> 1][color_bits];
    if (qtab < 4) return Status::BadBlock;
    const u32 qlevel = static_cast<u32>(qtab);
    if (qlevel > 20) return Status::BadBlock;

    u8 csym[18] = {};
    decode_ise(qlevel, color_integer_count, raw, endpoint_pos, csym);
    int ep0[4][4] = {};
    int ep1[4][4] = {};
    u32 vi = 0;
    for (u32 p = 0; p < part_count; ++p) {
        const u32 cls = color_formats[p] >> 2;
        const u32 vals = 2 * cls + 2;
        int cvals[8] = {};
        for (u32 j = 0; j < vals; ++j) {
            cvals[j] = kColorUnquant[qlevel - 4][csym[vi++]];
        }
        if (!unpack_color_endpoints(color_formats[p], cvals, ep0[p], ep1[p])) {
            return Status::BadBlock;
        }
    }

    u8 ptex[kMaxTexels] = {};
    if (part_count > 1) {
        if (!build_partition(partition_index, part_count, bw, bh, ptex)) {
            return Status::BadBlock;
        }
    }

    int plane2_comp = -1;
    if (mi.dual) {
        if (below_weights_pos < 2) return Status::BadBlock;
        plane2_comp = static_cast<int>(read_bits(raw, below_weights_pos - 2, 2));
    }

    u8 w1[kMaxTexels] = {};
    u8 w2[kMaxTexels] = {};
    interpolate_weights(grid1, mi.wx, mi.wy, bw, bh, w1);
    if (mi.dual) interpolate_weights(grid2, mi.wx, mi.wy, bw, bh, w2);

    for (u32 i = 0; i < texels; ++i) {
        const u32 p = ptex[i];
        for (int c = 0; c < 4; ++c) {
            const int w = (mi.dual && c == plane2_comp) ? w2[i] : w1[i];
            dst_rgba[i * 4 + c] = static_cast<u8>(astc_interp(ep0[p][c], ep1[p][c], w));
        }
    }
    return Status::Ok;
}

// ---- encoder helpers ----

inline int clamp255(int v)
{
    return v < 0 ? 0 : (v > 255 ? 255 : v);
}

inline int round_clamp(float v)
{
    return clamp255(static_cast<int>(std::floor(v + 0.5f)));
}

void fit_line(const int px[kMaxTexels][4], const int *idx, int count, int ncomp, const int *ch,
              float lo[4], float hi[4])
{
    for (int c = 0; c < 4; ++c) {
        lo[c] = 0.0f;
        hi[c] = 0.0f;
    }
    if (count <= 0) return;
    if (count == 1) {
        for (int c = 0; c < ncomp; ++c) {
            lo[c] = hi[c] = static_cast<float>(px[idx[0]][ch[c]]);
        }
        return;
    }
    double mean[4] = {};
    for (int i = 0; i < count; ++i)
        for (int c = 0; c < ncomp; ++c) mean[c] += px[idx[i]][ch[c]];
    for (int c = 0; c < ncomp; ++c) mean[c] /= count;
    double cov[4][4] = {};
    for (int i = 0; i < count; ++i) {
        double v[4];
        for (int c = 0; c < ncomp; ++c) v[c] = px[idx[i]][ch[c]] - mean[c];
        for (int a = 0; a < ncomp; ++a)
            for (int b = 0; b < ncomp; ++b) cov[a][b] += v[a] * v[b];
    }
    double best_axis[4] = {};
    double best_lam = -1.0;
    for (int s = 0; s < ncomp; ++s) {
        double a[4] = {};
        a[s] = 1.0;
        for (int it = 0; it < 10; ++it) {
            double nxt[4] = {};
            for (int c = 0; c < ncomp; ++c)
                for (int d = 0; d < ncomp; ++d) nxt[c] += cov[c][d] * a[d];
            double len = 0.0;
            for (int c = 0; c < ncomp; ++c) len += nxt[c] * nxt[c];
            len = std::sqrt(len);
            if (len < 1e-9) break;
            for (int c = 0; c < ncomp; ++c) a[c] = nxt[c] / len;
        }
        double lam = 0.0;
        for (int c = 0; c < ncomp; ++c)
            for (int d = 0; d < ncomp; ++d) lam += a[c] * cov[c][d] * a[d];
        if (lam > best_lam) {
            best_lam = lam;
            for (int c = 0; c < ncomp; ++c) best_axis[c] = a[c];
        }
    }
    if (best_lam < 1e-4) {
        for (int c = 0; c < ncomp; ++c) lo[c] = hi[c] = static_cast<float>(mean[c]);
        return;
    }
    double min_t = 1e30, max_t = -1e30;
    for (int i = 0; i < count; ++i) {
        double t = 0.0;
        for (int c = 0; c < ncomp; ++c) t += (px[idx[i]][ch[c]] - mean[c]) * best_axis[c];
        min_t = std::min(min_t, t);
        max_t = std::max(max_t, t);
    }
    for (int c = 0; c < ncomp; ++c) {
        const double v0 = mean[c] + min_t * best_axis[c];
        const double v1 = mean[c] + max_t * best_axis[c];
        lo[c] = static_cast<float>(std::max(0.0, std::min(255.0, v0)));
        hi[c] = static_cast<float>(std::max(0.0, std::min(255.0, v1)));
    }
}

int lum_of(const int p[4])
{
    return clamp255(static_cast<int>(std::floor(0.299 * p[0] + 0.587 * p[1] + 0.114 * p[2] + 0.5)));
}

void fit_scalar(const double *vals, const int *idx, int count, float &lo, float &hi)
{
    if (count <= 0) {
        lo = hi = 0.0f;
        return;
    }
    double mn = vals[idx[0]];
    double mx = vals[idx[0]];
    for (int i = 1; i < count; ++i) {
        mn = std::min(mn, vals[idx[i]]);
        mx = std::max(mx, vals[idx[i]]);
    }
    lo = static_cast<float>(mn);
    hi = static_cast<float>(mx);
}

bool make_target_ints(u32 format, const int px[kMaxTexels][4], const int *idx, int count,
                      int out[8])
{
    for (int i = 0; i < 8; ++i) out[i] = 0;
    switch (format) {
        case 0: {
            double lv[kMaxTexels];
            for (u32 i = 0; i < kMaxTexels; ++i) lv[i] = lum_of(px[i]);
            float lo, hi;
            fit_scalar(lv, idx, count, lo, hi);
            out[0] = round_clamp(lo);
            out[1] = round_clamp(hi);
            return true;
        }
        case 1: {
            double lv[kMaxTexels];
            for (u32 i = 0; i < kMaxTexels; ++i) lv[i] = lum_of(px[i]);
            float lo, hi;
            fit_scalar(lv, idx, count, lo, hi);
            int a = round_clamp(lo);
            int b = round_clamp(hi);
            if (a > b) std::swap(a, b);
            if (b - a > 63) b = a + 63;
            out[0] = (a & 0x3F) << 2;
            out[1] = (a & 0xC0) | ((b - a) & 0x3F);
            return true;
        }
        case 4:
        case 5: {
            int p2[kMaxTexels][4] = {};
            for (u32 i = 0; i < kMaxTexels; ++i) {
                p2[i][0] = lum_of(px[i]);
                p2[i][1] = px[i][3];
            }
            const int ch2[2] = {0, 1};
            float lo[4] = {}, hi[4] = {};
            fit_line(p2, idx, count, 2, ch2, lo, hi);
            int l0 = round_clamp(lo[0]);
            int l1 = round_clamp(hi[0]);
            int a0 = round_clamp(lo[1]);
            int a1 = round_clamp(hi[1]);
            if (format == 4) {
                out[0] = l0;
                out[1] = l1;
                out[2] = a0;
                out[3] = a1;
                return true;
            }
            const int dl = l1 - l0;
            const int da = a1 - a0;
            if (dl < -32 || dl > 31 || da < -32 || da > 31) return false;
            out[0] = ((l0 & 0x7F) << 1) & 0xFF;
            out[1] = ((l0 & 0x80) | ((dl & 0x3F) << 1)) & 0xFF;
            out[2] = ((a0 & 0x7F) << 1) & 0xFF;
            out[3] = ((a0 & 0x80) | ((da & 0x3F) << 1)) & 0xFF;
            return true;
        }
        case 6:
        case 10: {
            const int ch[4] = {0, 1, 2, 3};
            const int ncomp = (format == 10) ? 4 : 3;
            float lo[4] = {}, hi[4] = {};
            fit_line(px, idx, count, ncomp, ch, lo, hi);
            int b[3] = {round_clamp(hi[0]), round_clamp(hi[1]), round_clamp(hi[2])};
            int s[3] = {round_clamp(lo[0]), round_clamp(lo[1]), round_clamp(lo[2])};
            int alpha0 = (format == 10) ? round_clamp(lo[3]) : 255;
            int alpha1 = (format == 10) ? round_clamp(hi[3]) : 255;
            long orient = 0;
            for (int c = 0; c < 3; ++c) orient += b[c] - s[c];
            if (orient < 0) {
                for (int c = 0; c < 3; ++c) std::swap(b[c], s[c]);
                std::swap(alpha0, alpha1);
            }
            double num = 0.0;
            double den = 0.0;
            for (int c = 0; c < 3; ++c) {
                if (s[c] > b[c]) s[c] = b[c];
                num += 256.0 * b[c] * s[c];
                den += static_cast<double>(b[c]) * b[c];
            }
            int scale = 0;
            if (den > 1e-9) {
                scale = static_cast<int>(std::floor(num / den + 0.5));
                scale = std::max(0, std::min(255, scale));
            }
            out[0] = b[0];
            out[1] = b[1];
            out[2] = b[2];
            out[3] = scale;
            if (format == 10) {
                out[4] = alpha0;
                out[5] = alpha1;
            }
            return true;
        }
        case 8:
        case 12: {
            const int ch[4] = {0, 1, 2, 3};
            const int ncomp = (format == 12) ? 4 : 3;
            float lo[4] = {}, hi[4] = {};
            fit_line(px, idx, count, ncomp, ch, lo, hi);
            for (int c = 0; c < ncomp; ++c) {
                out[2 * c] = round_clamp(lo[c]);
                out[2 * c + 1] = round_clamp(hi[c]);
            }
            return true;
        }
        case 9:
        case 13: {
            const int ch[4] = {0, 1, 2, 3};
            const int ncomp = (format == 13) ? 4 : 3;
            float lo[4] = {}, hi[4] = {};
            fit_line(px, idx, count, ncomp, ch, lo, hi);
            int a[4] = {};
            int b[4] = {};
            for (int c = 0; c < ncomp; ++c) {
                a[c] = round_clamp(lo[c]);
                b[c] = round_clamp(hi[c]);
            }
            if (a[0] + a[1] + a[2] > b[0] + b[1] + b[2]) {
                for (int c = 0; c < ncomp; ++c) std::swap(a[c], b[c]);
            }
            for (int c = 0; c < ncomp; ++c) {
                int d = std::max(-32, std::min(31, b[c] - a[c]));
                int v = std::max(0, std::min(255, a[c] + d));
                d = v - a[c];
                out[2 * c] = ((a[c] & 0x7F) << 1) & 0xFF;
                out[2 * c + 1] = ((a[c] & 0x80) | ((d & 0x3F) << 1)) & 0xFF;
            }
            return true;
        }
        default:
            return false;
    }
}

void quantize_colors(u32 qlevel, const int *target, u32 count, u8 *symbols, int *actual)
{
    const u32 levels = kQuantLevels[qlevel];
    const u8 *tab = kColorUnquant[qlevel - 4];
    for (u32 i = 0; i < count; ++i) {
        const int t = clamp255(target[i]);
        int best = 0;
        int bestd = 1 << 30;
        for (u32 s = 0; s < levels; ++s) {
            const int d = std::abs(static_cast<int>(tab[s]) - t);
            if (d < bestd) {
                bestd = d;
                best = static_cast<int>(s);
            }
        }
        symbols[i] = static_cast<u8>(best);
        actual[i] = tab[best];
    }
}

u8 pick_weight_symbol(u32 wquant, const int e0[4], const int e1[4], const int px[4],
                      int chan_mask, int &best_err)
{
    const u32 levels = kQuantLevels[wquant];
    const u8 *tab = kWeightUnquant[wquant];
    u8 best_s = 0;
    int best_e = std::numeric_limits<int>::max();
    for (u32 s = 0; s < levels; ++s) {
        const int w = tab[s];
        int err = 0;
        for (int c = 0; c < 4; ++c) {
            if (!((chan_mask >> c) & 1)) continue;
            const int v = astc_interp(e0[c], e1[c], w);
            const int d = v - px[c];
            err += d * d;
        }
        if (err < best_e) {
            best_e = err;
            best_s = static_cast<u8>(s);
        }
    }
    best_err = best_e;
    return best_s;
}

struct PackRequest {
    u32 bw = 4;
    u32 bh = 4;
    u32 bm = 0;
    ModeInfo mi{};
    u32 part_count = 1;
    u32 seed = 0;
    u32 format = 8;
    u32 qlevel = 0;
    u32 color_count = 0;
    u8 color_syms[18] = {};
    u32 weight_count = 0;
    u8 weight_syms[64] = {};
    int plane2_comp = -1;
};

void pack_block(const PackRequest &r, u8 dst[16])
{
    u8 pcb[24] = {};
    u8 wbuf[24] = {};
    encode_ise(r.mi.wquant, r.weight_count, r.weight_syms, wbuf, 0);
    for (u32 i = 0; i < 16; ++i) pcb[i] = static_cast<u8>(bitrev8(wbuf[15 - i]));
    write_bits(pcb, 0, r.bm, 11);
    write_bits(pcb, 11, r.part_count - 1, 2);
    if (r.part_count == 1) {
        write_bits(pcb, 13, r.format, 4);
        encode_ise(r.qlevel, r.color_count, r.color_syms, pcb, 17);
        if (r.mi.dual) {
            const u32 bwpos = 128 - r.mi.wbits;
            if (bwpos >= 2) write_bits(pcb, bwpos - 2, static_cast<u32>(r.plane2_comp), 2);
        }
    } else {
        write_bits(pcb, 13, r.seed, 10);
        write_bits(pcb, 23, (r.format << 2) & 0x3F, 6);
        encode_ise(r.qlevel, r.color_count, r.color_syms, pcb, 29);
    }
    std::memcpy(dst, pcb, 16);
}

void fill_all_idx(int *idx, int count)
{
    for (int i = 0; i < count; ++i) idx[i] = i;
}

u32 eval_error(u32 bw, u32 bh, const int px[kMaxTexels][4], const u8 *src_rgba,
               const u8 block[16])
{
    u8 decoded[kMaxTexels * 4] = {};
    if (decode_block_impl(bw, bh, block, decoded) != Status::Ok) {
        return std::numeric_limits<u32>::max();
    }
    (void)px;
    u32 err = 0;
    const u32 texels = bw * bh;
    for (u32 i = 0; i < texels; ++i) {
        for (int c = 0; c < 4; ++c) {
            const int d = static_cast<int>(decoded[i * 4 + c]) - static_cast<int>(src_rgba[i * 4 + c]);
            err += static_cast<u32>(d * d);
        }
    }
    return err;
}

struct EncodedBlock {
    bool valid = false;
    u32 error = std::numeric_limits<u32>::max();
    u8 block[16] = {};
};

void consider_block(EncodedBlock &best, u32 bw, u32 bh, const int px[kMaxTexels][4],
                    const u8 *src_rgba, const u8 block[16])
{
    const u32 err = eval_error(bw, bh, px, src_rgba, block);
    if (err < best.error) {
        best.valid = true;
        best.error = err;
        std::memcpy(best.block, block, 16);
    }
}

bool encode_single_format(u32 bw, u32 bh, const int px[kMaxTexels][4], const u8 *src_rgba,
                          u32 bm, u32 format, EncodedBlock &best)
{
    ModeInfo mi;
    if (!parse_block_mode(bm, mi) || mi.dual || mi.wx != bw || mi.wy != bh) return false;
    const u32 texels = bw * bh;
    const u32 ints = ((format >> 2) + 1) * 2;
    if (ints > 18) return false;
    u32 color_bits = 111u - mi.wbits;
    if (color_bits > 127) color_bits = 127;
    const signed char qt = kQuantModeTable[ints >> 1][color_bits];
    if (qt < 4) return false;
    const u32 qlevel = static_cast<u32>(qt);
    int idx[kMaxTexels];
    fill_all_idx(idx, static_cast<int>(texels));
    int target[8] = {};
    if (!make_target_ints(format, px, idx, static_cast<int>(texels), target)) return false;
    u8 csym[8] = {};
    int cactual[8] = {};
    quantize_colors(qlevel, target, ints, csym, cactual);
    int e0[4], e1[4];
    if (!unpack_color_endpoints(format, cactual, e0, e1)) return false;
    u8 wsym[kMaxTexels] = {};
    for (u32 i = 0; i < texels; ++i) {
        int be = 0;
        wsym[i] = pick_weight_symbol(mi.wquant, e0, e1, px[i], 0xF, be);
    }
    PackRequest req;
    req.bw = bw;
    req.bh = bh;
    req.bm = bm;
    req.mi = mi;
    req.part_count = 1;
    req.format = format;
    req.qlevel = qlevel;
    req.color_count = ints;
    for (u32 i = 0; i < ints; ++i) req.color_syms[i] = csym[i];
    req.weight_count = texels;
    for (u32 i = 0; i < texels; ++i) req.weight_syms[i] = wsym[i];
    u8 block[16] = {};
    pack_block(req, block);
    consider_block(best, bw, bh, px, src_rgba, block);
    return true;
}

bool encode_dual_format(u32 bw, u32 bh, const int px[kMaxTexels][4], const u8 *src_rgba,
                        u32 bm, u32 format, int plane2_comp, EncodedBlock &best)
{
    ModeInfo mi;
    if (!parse_block_mode(bm, mi) || !mi.dual || mi.wx != bw || mi.wy != bh) return false;
    const u32 texels = bw * bh;
    const u32 ints = ((format >> 2) + 1) * 2;
    if (ints > 18) return false;
    u32 color_bits = 111u - mi.wbits;
    if (color_bits < 2) return false;
    color_bits -= 2;
    if (color_bits > 127) color_bits = 127;
    const signed char qt = kQuantModeTable[ints >> 1][color_bits];
    if (qt < 4) return false;
    const u32 qlevel = static_cast<u32>(qt);
    int idx[kMaxTexels];
    fill_all_idx(idx, static_cast<int>(texels));
    int target[8] = {};
    if (!make_target_ints(format, px, idx, static_cast<int>(texels), target)) return false;
    u8 csym[8] = {};
    int cactual[8] = {};
    quantize_colors(qlevel, target, ints, csym, cactual);
    int e0[4], e1[4];
    if (!unpack_color_endpoints(format, cactual, e0, e1)) return false;
    const int mask1 = 0xF & ~(1 << plane2_comp);
    const int mask2 = 1 << plane2_comp;
    PackRequest req;
    req.bw = bw;
    req.bh = bh;
    req.bm = bm;
    req.mi = mi;
    req.part_count = 1;
    req.format = format;
    req.qlevel = qlevel;
    req.color_count = ints;
    for (u32 i = 0; i < ints; ++i) req.color_syms[i] = csym[i];
    req.weight_count = texels * 2;
    req.plane2_comp = plane2_comp;
    for (u32 i = 0; i < texels; ++i) {
        int be = 0;
        const u8 s1 = pick_weight_symbol(mi.wquant, e0, e1, px[i], mask1, be);
        const u8 s2 = pick_weight_symbol(mi.wquant, e0, e1, px[i], mask2, be);
        req.weight_syms[2 * i] = s1;
        req.weight_syms[2 * i + 1] = s2;
    }
    u8 block[16] = {};
    pack_block(req, block);
    consider_block(best, bw, bh, px, src_rgba, block);
    return true;
}

bool encode_multi_format(u32 bw, u32 bh, const int px[kMaxTexels][4], const u8 *src_rgba,
                         u32 bm, u32 part_count, u32 format, EncodedBlock &best)
{
    ModeInfo mi;
    if (!parse_block_mode(bm, mi) || mi.dual || mi.wx != bw || mi.wy != bh) return false;
    if (part_count < 2 || part_count > 3) return false;
    const u32 texels = bw * bh;
    const u32 ints_per_part = ((format >> 2) + 1) * 2;
    const u32 ints_total = ints_per_part * part_count;
    if (ints_total > 18) return false;
    u32 color_bits = 99u - mi.wbits;
    if (color_bits > 127) color_bits = 127;
    const signed char qt = kQuantModeTable[ints_total >> 1][color_bits];
    if (qt < 4) return false;
    const u32 qlevel = static_cast<u32>(qt);

    u32 best_seed = 0;
    u32 best_err = std::numeric_limits<u32>::max();
    u8 best_colors[18] = {};
    u8 best_weights[kMaxTexels] = {};
    bool found = false;
    u8 ptex[kMaxTexels] = {};
    int lists[3][kMaxTexels];
    int counts[3];
    for (u32 seed = 0; seed < 1024u; ++seed) {
        if (!build_partition(seed, part_count, bw, bh, ptex)) continue;
        for (u32 p = 0; p < 3; ++p) counts[p] = 0;
        for (u32 i = 0; i < texels; ++i) {
            const u32 p = ptex[i];
            lists[p][counts[p]++] = static_cast<int>(i);
        }
        bool empty_part = false;
        for (u32 p = 0; p < part_count; ++p) {
            if (counts[p] == 0) empty_part = true;
        }
        if (empty_part) continue;
        u8 csyms[18] = {};
        u8 wsym[kMaxTexels] = {};
        u32 total_err = 0;
        bool ok = true;
        for (u32 p = 0; p < part_count && ok; ++p) {
            int target[8] = {};
            if (!make_target_ints(format, px, lists[p], counts[p], target)) {
                ok = false;
                break;
            }
            u8 psym[8] = {};
            int pact[8] = {};
            quantize_colors(qlevel, target, ints_per_part, psym, pact);
            int e0[4], e1[4];
            if (!unpack_color_endpoints(format, pact, e0, e1)) {
                ok = false;
                break;
            }
            for (u32 j = 0; j < ints_per_part; ++j) csyms[p * ints_per_part + j] = psym[j];
            for (int j = 0; j < counts[p]; ++j) {
                const int ti = lists[p][j];
                int be = 0;
                wsym[ti] = pick_weight_symbol(mi.wquant, e0, e1, px[ti], 0xF, be);
                total_err += static_cast<u32>(be);
            }
        }
        if (!ok) continue;
        if (total_err < best_err) {
            best_err = total_err;
            best_seed = seed;
            found = true;
            for (u32 i = 0; i < ints_total; ++i) best_colors[i] = csyms[i];
            for (u32 i = 0; i < texels; ++i) best_weights[i] = wsym[i];
        }
    }
    if (!found) return false;
    PackRequest req;
    req.bw = bw;
    req.bh = bh;
    req.bm = bm;
    req.mi = mi;
    req.part_count = part_count;
    req.seed = best_seed;
    req.format = format;
    req.qlevel = qlevel;
    req.color_count = ints_total;
    for (u32 i = 0; i < ints_total; ++i) req.color_syms[i] = best_colors[i];
    req.weight_count = texels;
    for (u32 i = 0; i < texels; ++i) req.weight_syms[i] = best_weights[i];
    u8 block[16] = {};
    pack_block(req, block);
    consider_block(best, bw, bh, px, src_rgba, block);
    return true;
}

void encode_void_extent(const Rgba8 &c, u8 dst[16])
{
    static const u8 hdr[8] = {0xFC, 0xFD, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    std::memcpy(dst, hdr, 8);
    dst[8] = c.r;
    dst[9] = c.r;
    dst[10] = c.g;
    dst[11] = c.g;
    dst[12] = c.b;
    dst[13] = c.b;
    dst[14] = c.a;
    dst[15] = c.a;
}

}  // namespace

Status astc_decode_block(u32 block_w, u32 block_h, const u8 src[16], Rgba8 *dst_rgba)
{
    if (!dst_rgba) return Status::InvalidArgument;
    u8 tmp[kMaxTexels * 4] = {};
    const Status st = decode_block_impl(block_w, block_h, src, tmp);
    if (st != Status::Ok) return st;
    const u32 texels = block_w * block_h;
    for (u32 i = 0; i < texels; ++i) {
        dst_rgba[i] = Rgba8{tmp[i * 4 + 0], tmp[i * 4 + 1], tmp[i * 4 + 2], tmp[i * 4 + 3]};
    }
    return Status::Ok;
}

Status astc_encode_block(u32 block_w, u32 block_h, const Rgba8 *src_rgba, u8 dst[16])
{
    if (!src_rgba || !dst) return Status::InvalidArgument;
    if (block_w < 4 || block_w > 6 || block_h < 4 || block_h > 6) {
        return Status::InvalidArgument;
    }
    const u32 texels = block_w * block_h;
    int px[kMaxTexels][4] = {};
    u8 src_bytes[kMaxTexels * 4] = {};
    bool constant = true;
    const Rgba8 first = src_rgba[0];
    for (u32 i = 0; i < texels; ++i) {
        px[i][0] = src_rgba[i].r;
        px[i][1] = src_rgba[i].g;
        px[i][2] = src_rgba[i].b;
        px[i][3] = src_rgba[i].a;
        src_bytes[i * 4 + 0] = src_rgba[i].r;
        src_bytes[i * 4 + 1] = src_rgba[i].g;
        src_bytes[i * 4 + 2] = src_rgba[i].b;
        src_bytes[i * 4 + 3] = src_rgba[i].a;
        if (src_rgba[i] != first) constant = false;
    }
    if (constant) {
        encode_void_extent(first, dst);
        return Status::Ok;
    }
    bool has_alpha = false;
    for (u32 i = 0; i < texels; ++i) {
        if (src_rgba[i].a != 255) has_alpha = true;
    }
    EncodedBlock best;

    struct ModePlan {
        u32 bm;
        u32 part_count;
        bool dual;
    };
    static const ModePlan kPlan4x4[] = {
        {0x242, 1, false}, {0x53, 1, false},
        {0x53, 2, false},  {0x43, 2, false},
        {0x43, 3, false},  {0x442, 1, true},
    };
    static const ModePlan kPlan5x5[] = {
        {0xf3, 1, false}, {0xe3, 1, false},
        {0xe2, 2, false}, {0x4f1, 1, true},
    };
    static const ModePlan kPlan6x6[] = {
        {0x108, 1, false}, {0x118, 1, false}, {0x104, 1, false},
        {0x104, 2, false}, {0x104, 3, false},
    };
    const ModePlan *plan = kPlan4x4;
    u32 plan_count = 6;
    if (block_w == 5 && block_h == 5) {
        plan = kPlan5x5;
        plan_count = 4;
    } else if (block_w == 6 && block_h == 6) {
        plan = kPlan6x6;
        plan_count = 5;
    }
    static const u32 kOpaqueFormats[] = {0, 1, 6, 8, 9};
    static const u32 kAlphaFormats[] = {4, 5, 10, 12, 13};
    const u32 *single_formats = has_alpha ? kAlphaFormats : kOpaqueFormats;
    const u32 single_format_count = has_alpha ? 5 : 5;
    const u32 direct_format = has_alpha ? 12 : 8;

    for (u32 m = 0; m < plan_count; ++m) {
        const ModePlan &mp = plan[m];
        if (mp.part_count == 1) {
            if (mp.dual) {
                if (!has_alpha) continue;
                encode_dual_format(block_w, block_h, px, src_bytes, mp.bm, 12, 3, best);
            } else {
                for (u32 f = 0; f < single_format_count; ++f) {
                    encode_single_format(block_w, block_h, px, src_bytes, mp.bm, single_formats[f],
                                         best);
                }
            }
        } else if (mp.part_count == 2) {
            encode_multi_format(block_w, block_h, px, src_bytes, mp.bm, 2, direct_format, best);
        } else if (mp.part_count == 3) {
            if (has_alpha) continue;
            encode_multi_format(block_w, block_h, px, src_bytes, mp.bm, 3, 8, best);
        }
    }
    if (!best.valid) {
        encode_void_extent(first, dst);
        return Status::Ok;
    }
    std::memcpy(dst, best.block, 16);
    return Status::Ok;
}

Status astc4x4_decode_block(const u8 src[16], BlockPixels &dst)
{
    if (!src) return Status::InvalidArgument;
    Rgba8 tmp[16] = {};
    const Status st = astc_decode_block(4, 4, src, tmp);
    if (st != Status::Ok) return st;
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) dst[y][x] = tmp[y * 4 + x];
    return Status::Ok;
}

Status astc4x4_encode_block(const BlockPixels &src, u8 dst[16])
{
    if (!dst) return Status::InvalidArgument;
    Rgba8 tmp[16];
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) tmp[y * 4 + x] = src[y][x];
    return astc_encode_block(4, 4, tmp, dst);
}

}  // namespace octa::texcodec
