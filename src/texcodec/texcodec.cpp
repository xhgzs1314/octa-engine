#include "texcodec/texcodec.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace octa::texcodec {

namespace {

constexpr int kModTable[8][4] = {
    {2, 8, -2, -8}, {5, 17, -5, -17}, {9, 29, -9, -29}, {13, 42, -13, -42},
    {18, 60, -18, -60}, {24, 80, -24, -80}, {33, 106, -33, -106}, {47, 183, -47, -183},
};

u16 pack16(const u8 *p)
{
    return static_cast<u16>(static_cast<u16>(p[0]) | (static_cast<u16>(p[1]) << 8));
}

u32 pack32(const u8 *p)
{
    return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
           (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
}

void write16(u8 *p, u16 v)
{
    p[0] = static_cast<u8>(v & 0xFF);
    p[1] = static_cast<u8>((v >> 8) & 0xFF);
}

void write32(u8 *p, u32 v)
{
    p[0] = static_cast<u8>(v & 0xFF);
    p[1] = static_cast<u8>((v >> 8) & 0xFF);
    p[2] = static_cast<u8>((v >> 16) & 0xFF);
    p[3] = static_cast<u8>((v >> 24) & 0xFF);
}

u16 rgb565(const Rgba8 &c)
{
    return static_cast<u16>((((c.r >> 3) & 31u) << 11) |
                            (((c.g >> 2) & 63u) << 5) |
                            ((c.b >> 3) & 31u));
}

Rgba8 from565(u16 v)
{
    u32 r5 = (v >> 11) & 31u;
    u32 g6 = (v >> 5) & 63u;
    u32 b5 = v & 31u;
    Rgba8 c;
    c.r = static_cast<u8>((r5 << 3) | (r5 >> 2));
    c.g = static_cast<u8>((g6 << 2) | (g6 >> 4));
    c.b = static_cast<u8>((b5 << 3) | (b5 >> 2));
    c.a = 255;
    return c;
}

i64 dist2(const Rgba8 &a, const Rgba8 &b)
{
    i64 dr = static_cast<i64>(a.r) - b.r;
    i64 dg = static_cast<i64>(a.g) - b.g;
    i64 db = static_cast<i64>(a.b) - b.b;
    return dr * dr + dg * dg + db * db;
}

int clamp255(int v)
{
    return v < 0 ? 0 : (v > 255 ? 255 : v);
}

u8 clamp_u8(int v)
{
    return static_cast<u8>(clamp255(v));
}

std::array<Rgba8, 4> bc1_palette(u16 c0, u16 c1, bool has_1bit_alpha)
{
    std::array<Rgba8, 4> pal{};
    pal[0] = from565(c0);
    pal[1] = from565(c1);
    if (c0 > c1) {
        u16 g2 = static_cast<u16>(((2 * (c0 & 0x07E0u) + (c1 & 0x07E0u)) / 3) & 0x07E0u);
        u16 r2 = static_cast<u16>(((2 * (c0 & 0xF800u) + (c1 & 0xF800u)) / 3) & 0xF800u);
        u16 b2 = static_cast<u16>(((2 * (c0 & 0x001Fu) + (c1 & 0x001Fu)) / 3) & 0x001Fu);
        u16 g3 = static_cast<u16>((((c0 & 0x07E0u) + 2 * (c1 & 0x07E0u)) / 3) & 0x07E0u);
        u16 r3 = static_cast<u16>((((c0 & 0xF800u) + 2 * (c1 & 0xF800u)) / 3) & 0xF800u);
        u16 b3 = static_cast<u16>((((c0 & 0x001Fu) + 2 * (c1 & 0x001Fu)) / 3) & 0x001Fu);
        pal[2] = from565(static_cast<u16>(r2 | g2 | b2));
        pal[3] = from565(static_cast<u16>(r3 | g3 | b3));
    } else {
        u16 g2 = static_cast<u16>((((c0 & 0x07E0u) + (c1 & 0x07E0u)) / 2) & 0x07E0u);
        u16 r2 = static_cast<u16>((((c0 & 0xF800u) + (c1 & 0xF800u)) / 2) & 0xF800u);
        u16 b2 = static_cast<u16>((((c0 & 0x001Fu) + (c1 & 0x001Fu)) / 2) & 0x001Fu);
        pal[2] = from565(static_cast<u16>(r2 | g2 | b2));
        if (has_1bit_alpha) {
            pal[3] = Rgba8{0, 0, 0, 0};
        } else {
            pal[3] = from565(0);
        }
    }
    return pal;
}

std::array<u8, 8> bc3_alpha_palette(u8 a0, u8 a1)
{
    std::array<u8, 8> pal{};
    pal[0] = a0;
    pal[1] = a1;
    if (a0 > a1) {
        for (int i = 2; i < 8; ++i) {
            pal[i] = static_cast<u8>((static_cast<int>(a0) * (8 - i) + static_cast<int>(a1) * (i - 1)) / 7);
        }
    } else {
        for (int i = 2; i < 6; ++i) {
            pal[i] = static_cast<u8>((static_cast<int>(a0) * (6 - i) + static_cast<int>(a1) * (i - 1)) / 5);
        }
        pal[6] = 0;
        pal[7] = 255;
    }
    return pal;
}

void bc1_endpoints(const BlockPixels &src, u16 &c0, u16 &c1)
{
    double mean[3] = {};
    double cov[3][3] = {};
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            const Rgba8 &p = src[y][x];
            double v[3] = {static_cast<double>(p.r), static_cast<double>(p.g), static_cast<double>(p.b)};
            for (int c = 0; c < 3; ++c) mean[c] += v[c] / 16.0;
        }
    }
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            const Rgba8 &p = src[y][x];
            double v[3] = {static_cast<double>(p.r), static_cast<double>(p.g), static_cast<double>(p.b)};
            for (int c = 0; c < 3; ++c)
                for (int d = 0; d < 3; ++d)
                    cov[c][d] += (v[c] - mean[c]) * (v[d] - mean[d]) / 16.0;
        }
    }
    // 幂迭代求协方差最大特征向量（三个基向量起步，取 Rayleigh 商最大者）
    double best_axis[3] = {1, 0, 0};
    double best_lambda = -1.0;
    for (int seed = 0; seed < 3; ++seed) {
        double a[3] = {seed == 0 ? 1.0 : 0.0, seed == 1 ? 1.0 : 0.0, seed == 2 ? 1.0 : 0.0};
        for (int it = 0; it < 24; ++it) {
            double nxt[3] = {};
            for (int c = 0; c < 3; ++c)
                for (int d = 0; d < 3; ++d) nxt[c] += cov[c][d] * a[d];
            double len = std::sqrt(nxt[0] * nxt[0] + nxt[1] * nxt[1] + nxt[2] * nxt[2]);
            if (len < 1e-9) break;
            a[0] = nxt[0] / len; a[1] = nxt[1] / len; a[2] = nxt[2] / len;
        }
        double lam = 0.0;
        for (int c = 0; c < 3; ++c)
            for (int d = 0; d < 3; ++d) lam += a[c] * cov[c][d] * a[d];
        if (lam > best_lambda) {
            best_lambda = lam;
            best_axis[0] = a[0]; best_axis[1] = a[1]; best_axis[2] = a[2];
        }
    }
    if (best_lambda < 1e-6) {
        c0 = c1 = rgb565(Rgba8{clamp_u8(static_cast<int>(mean[0] + 0.5)),
                               clamp_u8(static_cast<int>(mean[1] + 0.5)),
                               clamp_u8(static_cast<int>(mean[2] + 0.5)), 255});
        return;
    }
    double min_t = 1e18, max_t = -1e18;
    double end_lo[3] = {}, end_hi[3] = {};
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            const Rgba8 &p = src[y][x];
            double v[3] = {static_cast<double>(p.r), static_cast<double>(p.g), static_cast<double>(p.b)};
            double t = (v[0] - mean[0]) * best_axis[0] + (v[1] - mean[1]) * best_axis[1] +
                       (v[2] - mean[2]) * best_axis[2];
            if (t < min_t) { min_t = t; end_lo[0] = v[0]; end_lo[1] = v[1]; end_lo[2] = v[2]; }
            if (t > max_t) { max_t = t; end_hi[0] = v[0]; end_hi[1] = v[1]; end_hi[2] = v[2]; }
        }
    }
    double pad[3];
    for (int c = 0; c < 3; ++c) pad[c] = (end_hi[c] - end_lo[c]) / 16.0;
    Rgba8 p0{clamp_u8(static_cast<int>(end_lo[0] - pad[0] + 0.5)),
             clamp_u8(static_cast<int>(end_lo[1] - pad[1] + 0.5)),
             clamp_u8(static_cast<int>(end_lo[2] - pad[2] + 0.5)), 255};
    Rgba8 p1{clamp_u8(static_cast<int>(end_hi[0] + pad[0] + 0.5)),
             clamp_u8(static_cast<int>(end_hi[1] + pad[1] + 0.5)),
             clamp_u8(static_cast<int>(end_hi[2] + pad[2] + 0.5)), 255};
    c0 = rgb565(p0);
    c1 = rgb565(p1);
    if (c0 < c1) std::swap(c0, c1);
}

struct BitWriter {
    u64 bits = 0;
    int shift = 63;
    void put(u64 v, int n)
    {
        u64 mask = (n == 64) ? ~0ull : ((1ull << n) - 1ull);
        bits |= (v & mask) << (shift - n + 1);
        shift -= n;
    }
};

struct BitReader {
    u64 bits = 0;
    int shift = 63;
    u32 get(int n)
    {
        u64 mask = (n == 64) ? ~0ull : ((1ull << n) - 1ull);
        u32 v = static_cast<u32>((bits >> (shift - n + 1)) & mask);
        shift -= n;
        return v;
    }
};

bool subblock_pixel(int flip, int sub, int x, int y)
{
    return flip ? (x >= 2 ? 1 : 0) == sub : (y >= 2 ? 1 : 0) == sub;
}

int expand4(int v)
{
    int c = v & 15;
    return (c << 4) | c;
}

int expand5(int v)
{
    int c = v & 31;
    return (c << 3) | (c >> 2);
}

void etc1_subblock_color(const BlockPixels &src, int flip, int sub, int table,
                         bool diff, Rgba8 &c0, Rgba8 &c1, i64 &best_sse)
{
    Rgba8 px[8];
    int count = 0;
    double mean[3] = {};
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            if (!subblock_pixel(flip, sub, x, y)) continue;
            px[count++] = src[y][x];
            mean[0] += src[y][x].r;
            mean[1] += src[y][x].g;
            mean[2] += src[y][x].b;
        }
    }
    for (int c = 0; c < 3; ++c) mean[c] /= count;
    int base8[3] = {clamp255(static_cast<int>(mean[0] + 0.5)),
                    clamp255(static_cast<int>(mean[1] + 0.5)),
                    clamp255(static_cast<int>(mean[2] + 0.5))};
    for (int iter = 0; iter < 4; ++iter) {
        double sum[3] = {};
        for (int k = 0; k < count; ++k) {
            int pv[3] = {px[k].r, px[k].g, px[k].b};
            int best = 0;
            i64 bd = 1LL << 60;
            for (int m = 0; m < 4; ++m) {
                int mod = kModTable[table][m];
                i64 d = 0;
                for (int c = 0; c < 3; ++c) {
                    i64 v = pv[c] - clamp255(base8[c] + mod);
                    d += v * v;
                }
                if (d < bd) { bd = d; best = m; }
            }
            for (int c = 0; c < 3; ++c) sum[c] += pv[c] - kModTable[table][best];
        }
        for (int c = 0; c < 3; ++c) base8[c] = clamp255(static_cast<int>(sum[c] / count + 0.5));
    }

    int q[3];
    if (!diff) {
        for (int c = 0; c < 3; ++c) {
            int v = std::max(0, std::min(15, static_cast<int>(base8[c] / 17.0 + 0.5)));
            while (v > 0 && std::abs(expand4(v - 1) - base8[c]) < std::abs(expand4(v) - base8[c])) --v;
            while (v < 15 && std::abs(expand4(v + 1) - base8[c]) < std::abs(expand4(v) - base8[c])) ++v;
            q[c] = expand4(v);
        }
    } else {
        for (int c = 0; c < 3; ++c) {
            int v = std::max(0, std::min(31, static_cast<int>(base8[c] / 8.225 + 0.5)));
            while (v > 0 && std::abs(expand5(v - 1) - base8[c]) < std::abs(expand5(v) - base8[c])) --v;
            while (v < 31 && std::abs(expand5(v + 1) - base8[c]) < std::abs(expand5(v) - base8[c])) ++v;
            q[c] = expand5(v);
        }
    }
    c0 = c1 = Rgba8{static_cast<u8>(q[0]), static_cast<u8>(q[1]), static_cast<u8>(q[2]), 255};

    best_sse = 0;
    for (int k = 0; k < count; ++k) {
        int pv[3] = {px[k].r, px[k].g, px[k].b};
        i64 bd = 1LL << 60;
        for (int m = 0; m < 4; ++m) {
            int mod = kModTable[table][m];
            i64 d = 0;
            for (int c = 0; c < 3; ++c) {
                i64 v = pv[c] - clamp255(q[c] + mod);
                d += v * v;
            }
            bd = std::min(bd, d);
        }
        best_sse += bd;
    }
}

}  // namespace

const char *format_name(Format f)
{
    switch (f) {
        case Format::BC1: return "BC1";
        case Format::BC3: return "BC3";
        case Format::ETC1: return "ETC1";
        case Format::BC2: return "BC2";
        case Format::ETC2_RGB8: return "ETC2_RGB8";
        case Format::BC7: return "BC7";
        case Format::ASTC_4x4: return "ASTC_4x4";
        case Format::ASTC_5x5: return "ASTC_5x5";
        case Format::ASTC_6x6: return "ASTC_6x6";
    }
    return "unknown";
}

const char *status_name(Status s)
{
    switch (s) {
        case Status::Ok: return "ok";
        case Status::InvalidArgument: return "invalid_argument";
        case Status::TooLarge: return "too_large";
        case Status::Unsupported: return "unsupported";
        case Status::BadBlock: return "bad_block";
    }
    return "unknown";
}

std::size_t block_size(Format f)
{
    switch (f) {
        case Format::BC1: return 8;
        case Format::BC3: return 16;
        case Format::ETC1: return 8;
        case Format::BC2: return 16;
        case Format::ETC2_RGB8: return 8;
        case Format::BC7: return 16;
        case Format::ASTC_4x4: return 16;
        case Format::ASTC_5x5: return 16;
        case Format::ASTC_6x6: return 16;
    }
    return 0;
}

u32 format_block_width(Format f)
{
    return f == Format::ASTC_5x5 ? 5u : (f == Format::ASTC_6x6 ? 6u : 4u);
}

u32 format_block_height(Format f)
{
    return format_block_width(f);
}

std::size_t encoded_size(Format f, std::size_t w, std::size_t h)
{
    if (w == 0 || h == 0 || block_size(f) == 0) return 0;
    const std::size_t bw_px = format_block_width(f);
    const std::size_t bh_px = format_block_height(f);
    const std::size_t bw = (w + bw_px - 1) / bw_px;
    const std::size_t bh = (h + bh_px - 1) / bh_px;
    return bw * bh * block_size(f);
}

bool has_alpha(Format f)
{
    return f == Format::BC1 || f == Format::BC2 || f == Format::BC3 || f == Format::BC7 ||
           f == Format::ASTC_4x4 || f == Format::ASTC_5x5 || f == Format::ASTC_6x6;
}

Rgba8 ImageView::at(std::size_t x, std::size_t y) const
{
    if (!pixels || width == 0 || height == 0) return Rgba8{};
    if (x >= width) x = width - 1;
    if (y >= height) y = height - 1;
    return pixels[y * width + x];
}

Status bc1_encode_block(const BlockPixels &src, u8 dst[8], bool allow_1bit_alpha)
{
    if (!dst) return Status::InvalidArgument;
    bool transparent = false;
    if (allow_1bit_alpha) {
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x)
                if (src[y][x].a < 128) transparent = true;
    }
    u16 c0 = 0, c1 = 0;
    bc1_endpoints(src, c0, c1);
    if (transparent) {
        if (c0 <= c1) std::swap(c0, c1);
    }
    auto pal = bc1_palette(c0, c1, transparent);
    u32 indices = 0;
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            const Rgba8 &p = src[y][x];
            u32 best = 0;
            i64 bd = 1LL << 60;
            for (u32 i = 0; i < 4; ++i) {
                i64 d = dist2(p, pal[i]);
                if (d < bd) { bd = d; best = i; }
            }
            if (transparent && p.a < 128) best = 3;
            indices |= best << (2 * (y * 4 + x));
        }
    }
    write16(dst, c0);
    write16(dst + 2, c1);
    write32(dst + 4, indices);
    return Status::Ok;
}

Status bc1_decode_block(const u8 src[8], BlockPixels &dst, bool has_1bit_alpha)
{
    if (!src) return Status::InvalidArgument;
    u16 c0 = pack16(src);
    u16 c1 = pack16(src + 2);
    u32 indices = pack32(src + 4);
    auto pal = bc1_palette(c0, c1, has_1bit_alpha);
    bool three_color = c0 <= c1;
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            u32 idx = (indices >> (2 * (y * 4 + x))) & 3u;
            dst[y][x] = pal[idx];
            if (three_color && idx == 3 && !has_1bit_alpha) dst[y][x].a = 255;
        }
    }
    return Status::Ok;
}

Status bc3_encode_block(const BlockPixels &src, u8 dst[16])
{
    if (!dst) return Status::InvalidArgument;
    u8 min_a = 255, max_a = 0;
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) {
            min_a = std::min(min_a, src[y][x].a);
            max_a = std::max(max_a, src[y][x].a);
        }
    u8 a0 = max_a, a1 = min_a;
    auto pal = bc3_alpha_palette(a0, a1);
    int count = a0 > a1 ? 8 : 6;
    u64 indices = 0;
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            int a = src[y][x].a;
            u32 best = 0;
            int bd = 1000000;
            for (int i = 0; i < count; ++i) {
                int d = std::abs(a - static_cast<int>(pal[i]));
                if (d < bd) { bd = d; best = static_cast<u32>(i); }
            }
            indices |= static_cast<u64>(best) << (3 * (y * 4 + x));
        }
    }
    dst[0] = a0;
    dst[1] = a1;
    for (int i = 0; i < 6; ++i) dst[2 + i] = static_cast<u8>((indices >> (8 * i)) & 0xFF);
    return bc1_encode_block(src, dst + 8, false);
}

Status bc3_decode_block(const u8 src[16], BlockPixels &dst)
{
    if (!src) return Status::InvalidArgument;
    auto pal = bc3_alpha_palette(src[0], src[1]);
    u64 indices = 0;
    for (int i = 0; i < 6; ++i) indices |= static_cast<u64>(src[2 + i]) << (8 * i);
    BlockPixels rgb{};
    Status st = bc1_decode_block(src + 8, rgb, false);
    if (st != Status::Ok) return st;
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            u32 idx = static_cast<u32>((indices >> (3 * (y * 4 + x))) & 7u);
            dst[y][x] = rgb[y][x];
            dst[y][x].a = pal[idx];
        }
    }
    return Status::Ok;
}

Status etc1_encode_block(const BlockPixels &src, u8 dst[8])
{
    if (!dst) return Status::InvalidArgument;
    i64 best_sse = -1;
    int best_flip = 0, best_t0 = 0, best_t1 = 0;
    bool best_diff = false;
    Rgba8 best_c0[2]{}, best_c1[2]{};
    for (int flip = 0; flip < 2; ++flip) {
        for (int diff = 0; diff < 2; ++diff) {
            for (int t0 = 0; t0 < 8; ++t0) {
                for (int t1 = 0; t1 < 8; ++t1) {
                    i64 sse = 0;
                    Rgba8 c0[2], c1[2];
                    for (int sub = 0; sub < 2; ++sub) {
                        i64 sub_sse = 0;
                        etc1_subblock_color(src, flip, sub, sub == 0 ? t0 : t1,
                                            diff != 0, c0[sub], c1[sub], sub_sse);
                        sse += sub_sse;
                    }
                    if (best_sse < 0 || sse < best_sse) {
                        best_sse = sse;
                        best_flip = flip;
                        best_diff = (diff != 0);
                        best_t0 = t0;
                        best_t1 = t1;
                        best_c0[0] = c0[0]; best_c1[0] = c1[0];
                        best_c0[1] = c0[1]; best_c1[1] = c1[1];
                    }
                }
            }
        }
    }

    BitWriter bw;
    int r0 = best_c0[0].r >> 3, g0 = best_c0[0].g >> 3, b0 = best_c0[0].b >> 3;
    int r1 = best_c0[1].r >> 3, g1 = best_c0[1].g >> 3, b1 = best_c0[1].b >> 3;
    if (best_diff) {
        bw.put(static_cast<u64>(r0), 5);
        bw.put(static_cast<u64>(std::max(-4, std::min(3, (best_c1[0].r >> 3) - r0)) & 7u), 3);
        bw.put(static_cast<u64>(g0), 5);
        bw.put(static_cast<u64>(std::max(-4, std::min(3, (best_c1[0].g >> 3) - g0)) & 7u), 3);
        bw.put(static_cast<u64>(b0), 5);
        bw.put(static_cast<u64>(std::max(-4, std::min(3, (best_c1[0].b >> 3) - b0)) & 7u), 3);
    } else {
        bw.put(static_cast<u64>(r0 >> 1), 4);
        bw.put(static_cast<u64>(r1 >> 1), 4);
        bw.put(static_cast<u64>(g0 >> 1), 4);
        bw.put(static_cast<u64>(g1 >> 1), 4);
        bw.put(static_cast<u64>(b0 >> 1), 4);
        bw.put(static_cast<u64>(b1 >> 1), 4);
    }
    bw.put(static_cast<u64>(best_t0), 3);
    bw.put(static_cast<u64>(best_t1), 3);
    bw.put(best_diff ? 1ull : 0ull, 1);
    bw.put(static_cast<u64>(best_flip), 1);
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            int sub = best_flip ? (x >= 2 ? 1 : 0) : (y >= 2 ? 1 : 0);
            int table = sub == 0 ? best_t0 : best_t1;
            const Rgba8 &p = src[y][x];
            Rgba8 base = best_c0[sub];
            int best_m = 0;
            i64 bd = 1LL << 60;
            for (int m = 0; m < 4; ++m) {
                int mod = kModTable[table][m];
                i64 d = 0;
                for (int c = 0; c < 3; ++c) {
                    int bc = (c == 0 ? base.r : (c == 1 ? base.g : base.b));
                    int pv = (c == 0 ? p.r : (c == 1 ? p.g : p.b));
                    i64 v = pv - clamp255(bc + mod);
                    d += v * v;
                }
                if (d < bd) { bd = d; best_m = m; }
            }
            bw.put(static_cast<u64>(best_m), 2);
        }
    }
    for (int i = 0; i < 8; ++i) dst[i] = static_cast<u8>((bw.bits >> (56 - 8 * i)) & 0xFF);
    return Status::Ok;
}

Status etc1_decode_block(const u8 src[8], BlockPixels &dst)
{
    if (!src) return Status::InvalidArgument;
    u64 bits = 0;
    for (int i = 0; i < 8; ++i) bits |= static_cast<u64>(src[i]) << (56 - 8 * i);
    BitReader br{bits, 63};
    Rgba8 base[2];
    u32 rp = br.get(8), gp = br.get(8), bp = br.get(8);
    int table[2] = {static_cast<int>(br.get(3)), static_cast<int>(br.get(3))};
    bool diff = br.get(1) != 0;
    int flip = static_cast<int>(br.get(1));
    if (diff) {
        int r0 = static_cast<int>(rp >> 3);
        int g0 = static_cast<int>(gp >> 3);
        int b0 = static_cast<int>(bp >> 3);
        int dr = static_cast<int>(rp & 7u);
        int dg = static_cast<int>(gp & 7u);
        int db = static_cast<int>(bp & 7u);
        int sr = dr < 4 ? dr : dr - 8;
        int sg = dg < 4 ? dg : dg - 8;
        int sb = db < 4 ? db : db - 8;
        int r1 = std::max(0, std::min(31, r0 + sr));
        int g1 = std::max(0, std::min(31, g0 + sg));
        int b1 = std::max(0, std::min(31, b0 + sb));
        base[0] = Rgba8{static_cast<u8>((r0 << 3) | (r0 >> 2)),
                        static_cast<u8>((g0 << 3) | (g0 >> 2)),
                        static_cast<u8>((b0 << 3) | (b0 >> 2)), 255};
        base[1] = Rgba8{static_cast<u8>((r1 << 3) | (r1 >> 2)),
                        static_cast<u8>((g1 << 3) | (g1 >> 2)),
                        static_cast<u8>((b1 << 3) | (b1 >> 2)), 255};
    } else {
        int r0 = static_cast<int>(rp >> 4), r1 = static_cast<int>(rp & 0xFu);
        int g0 = static_cast<int>(gp >> 4), g1 = static_cast<int>(gp & 0xFu);
        int b0 = static_cast<int>(bp >> 4), b1 = static_cast<int>(bp & 0xFu);
        base[0] = Rgba8{static_cast<u8>((r0 << 4) | r0),
                        static_cast<u8>((g0 << 4) | g0),
                        static_cast<u8>((b0 << 4) | b0), 255};
        base[1] = Rgba8{static_cast<u8>((r1 << 4) | r1),
                        static_cast<u8>((g1 << 4) | g1),
                        static_cast<u8>((b1 << 4) | b1), 255};
    }
    if (table[0] > 7 || table[1] > 7) return Status::BadBlock;
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            int sub = flip ? (x >= 2 ? 1 : 0) : (y >= 2 ? 1 : 0);
            int m = static_cast<int>(br.get(2));
            int mod = kModTable[table[sub]][m];
            dst[y][x] = Rgba8{clamp_u8(base[sub].r + mod),
                              clamp_u8(base[sub].g + mod),
                              clamp_u8(base[sub].b + mod), 255};
        }
    }
    return Status::Ok;
}

Status bc2_encode_block(const BlockPixels &src, u8 dst[16])
{
    if (!dst) return Status::InvalidArgument;
    u64 abits = 0;
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            u32 a4 = std::min(15u, (static_cast<u32>(src[y][x].a) + 8u) / 17u);
            abits |= static_cast<u64>(a4) << (4 * (y * 4 + x));
        }
    }
    for (int i = 0; i < 8; ++i) dst[i] = static_cast<u8>((abits >> (8 * i)) & 0xFFu);
    return bc1_encode_block(src, dst + 8, false);
}

Status bc2_decode_block(const u8 src[16], BlockPixels &dst)
{
    if (!src) return Status::InvalidArgument;
    u64 abits = 0;
    for (int i = 0; i < 8; ++i) abits |= static_cast<u64>(src[i]) << (8 * i);
    Status st = bc1_decode_block(src + 8, dst, false);
    if (st != Status::Ok) return st;
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            u32 a4 = static_cast<u32>((abits >> (4 * (y * 4 + x))) & 0xFu);
            dst[y][x].a = static_cast<u8>(a4 * 17u);
        }
    }
    return Status::Ok;
}

Status etc2_rgb8_encode_block(const BlockPixels &src, u8 dst[8])
{
    return etc1_encode_block(src, dst);
}

Status etc2_rgb8_decode_block(const u8 src[8], BlockPixels &dst)
{
    return etc1_decode_block(src, dst);
}

Registry::Registry()
{
    for (std::size_t i = 0; i < encoders_.size(); ++i) {
        reset_format(static_cast<Format>(i));
    }
}

void Registry::register_format(Format f, const BlockEncoder &enc)
{
    std::size_t i = static_cast<std::size_t>(f);
    if (i >= encoders_.size()) return;
    encoders_[i] = enc;
}

void Registry::reset_format(Format f)
{
    std::size_t i = static_cast<std::size_t>(f);
    if (i >= encoders_.size()) return;
    auto &e = encoders_[i];
    e = BlockEncoder{};
    e.block_w = format_block_width(f);
    e.block_h = format_block_height(f);
    e.block_bytes = block_size(f);
    if (f == Format::BC1) {
        e.encode = [](const BlockPixels &src, u8 *dst, std::size_t) {
            return bc1_encode_block(src, dst, true);
        };
        e.decode = [](const u8 *src, std::size_t, BlockPixels &dst) {
            return bc1_decode_block(src, dst, true);
        };
    } else if (f == Format::BC3) {
        e.encode = [](const BlockPixels &src, u8 *dst, std::size_t) {
            return bc3_encode_block(src, dst);
        };
        e.decode = [](const u8 *src, std::size_t, BlockPixels &dst) {
            return bc3_decode_block(src, dst);
        };
    } else if (f == Format::ETC1) {
        e.encode = [](const BlockPixels &src, u8 *dst, std::size_t) {
            return etc1_encode_block(src, dst);
        };
        e.decode = [](const u8 *src, std::size_t, BlockPixels &dst) {
            return etc1_decode_block(src, dst);
        };
    } else if (f == Format::BC2) {
        e.encode = [](const BlockPixels &src, u8 *dst, std::size_t) {
            return bc2_encode_block(src, dst);
        };
        e.decode = [](const u8 *src, std::size_t, BlockPixels &dst) {
            return bc2_decode_block(src, dst);
        };
    } else if (f == Format::ETC2_RGB8) {
        e.encode = [](const BlockPixels &src, u8 *dst, std::size_t) {
            return etc2_rgb8_encode_block(src, dst);
        };
        e.decode = [](const u8 *src, std::size_t, BlockPixels &dst) {
            return etc2_rgb8_decode_block(src, dst);
        };
    } else if (f == Format::BC7) {
        e.encode = [](const BlockPixels &src, u8 *dst, std::size_t) {
            return bc7_encode_block(src, dst);
        };
        e.decode = [](const u8 *src, std::size_t, BlockPixels &dst) {
            return bc7_decode_block(src, dst);
        };
    } else if (f == Format::ASTC_4x4) {
        e.encode = [](const BlockPixels &src, u8 *dst, std::size_t) {
            return astc4x4_encode_block(src, dst);
        };
        e.decode = [](const u8 *src, std::size_t, BlockPixels &dst) {
            return astc4x4_decode_block(src, dst);
        };
    } else if (f == Format::ASTC_5x5 || f == Format::ASTC_6x6) {
        e.encode_rect = [](const Rgba8 *block, u32 bw, u32 bh, u8 *dst, std::size_t) {
            return astc_encode_block(bw, bh, block, dst);
        };
        e.decode_rect = [](const u8 *src, std::size_t, u32 bw, u32 bh, Rgba8 *dst) {
            return astc_decode_block(bw, bh, src, dst);
        };
    }
}

bool Registry::has(Format f) const
{
    std::size_t i = static_cast<std::size_t>(f);
    if (i >= encoders_.size() || encoders_[i].block_bytes != block_size(f)) return false;
    const BlockEncoder &e = encoders_[i];
    const bool classic = e.block_w == 4 && e.block_h == 4 && e.encode && e.decode;
    const bool rect = e.encode_rect && e.decode_rect;
    return classic || rect;
}

const BlockEncoder &Registry::encoder(Format f) const
{
    return encoders_[static_cast<std::size_t>(f)];
}

Status Registry::encode(Format f, const ImageView &img, std::vector<u8> &out) const
{
    if (!has(f)) return Status::Unsupported;
    if (!img.pixels || img.width == 0 || img.height == 0 || img.width > 16384 || img.height > 16384)
        return Status::InvalidArgument;
    const BlockEncoder &enc = encoders_[static_cast<std::size_t>(f)];
    std::size_t need = encoded_size(f, img.width, img.height);
    if (need > out.max_size()) return Status::TooLarge;
    out.assign(need, 0);
    const std::size_t bwp = enc.block_w;
    const std::size_t bhp = enc.block_h;
    const std::size_t bw = (img.width + bwp - 1) / bwp;
    const std::size_t bh = (img.height + bhp - 1) / bhp;
    const bool classic = !enc.encode_rect && bwp == 4 && bhp == 4;
    for (std::size_t by = 0; by < bh; ++by) {
        for (std::size_t bx = 0; bx < bw; ++bx) {
            u8 *dst = out.data() + (by * bw + bx) * enc.block_bytes;
            if (classic) {
                BlockPixels block{};
                for (int y = 0; y < 4; ++y)
                    for (int x = 0; x < 4; ++x)
                        block[y][x] = img.at(bx * 4 + static_cast<std::size_t>(x),
                                             by * 4 + static_cast<std::size_t>(y));
                Status st = enc.encode(block, dst, enc.block_bytes);
                if (st != Status::Ok) return st;
            } else {
                Rgba8 block[36] = {};
                for (std::size_t y = 0; y < bhp; ++y)
                    for (std::size_t x = 0; x < bwp; ++x)
                        block[y * bwp + x] =
                            img.at(bx * bwp + x, by * bhp + y);
                Status st = enc.encode_rect(block, enc.block_w, enc.block_h, dst,
                                            enc.block_bytes);
                if (st != Status::Ok) return st;
            }
        }
    }
    return Status::Ok;
}

Status Registry::decode(Format f, const u8 *data, std::size_t len,
                        std::size_t w, std::size_t h, std::vector<Rgba8> &out) const
{
    if (!has(f)) return Status::Unsupported;
    if (!data || w == 0 || h == 0 || w > 16384 || h > 16384) return Status::InvalidArgument;
    std::size_t need = encoded_size(f, w, h);
    if (len < need) return Status::BadBlock;
    const BlockEncoder &enc = encoders_[static_cast<std::size_t>(f)];
    out.assign(w * h, Rgba8{});
    const std::size_t bwp = enc.block_w;
    const std::size_t bhp = enc.block_h;
    const std::size_t bw = (w + bwp - 1) / bwp;
    const std::size_t bh = (h + bhp - 1) / bhp;
    const bool classic = !enc.decode_rect && bwp == 4 && bhp == 4;
    for (std::size_t by = 0; by < bh; ++by) {
        for (std::size_t bx = 0; bx < bw; ++bx) {
            const u8 *src = data + (by * bw + bx) * enc.block_bytes;
            if (classic) {
                BlockPixels block{};
                Status st = enc.decode(src, enc.block_bytes, block);
                if (st != Status::Ok) return st;
                for (int y = 0; y < 4; ++y) {
                    for (int x = 0; x < 4; ++x) {
                        std::size_t px = bx * 4 + static_cast<std::size_t>(x);
                        std::size_t py = by * 4 + static_cast<std::size_t>(y);
                        if (px < w && py < h) out[py * w + px] = block[y][x];
                    }
                }
            } else {
                Rgba8 block[36] = {};
                Status st = enc.decode_rect(src, enc.block_bytes, enc.block_w, enc.block_h,
                                            block);
                if (st != Status::Ok) return st;
                for (std::size_t y = 0; y < bhp; ++y) {
                    for (std::size_t x = 0; x < bwp; ++x) {
                        const std::size_t px = bx * bwp + x;
                        const std::size_t py = by * bhp + y;
                        if (px < w && py < h) out[py * w + px] = block[y * bwp + x];
                    }
                }
            }
        }
    }
    return Status::Ok;
}

Status encode(Format f, const ImageView &img, std::vector<u8> &out)
{
    static const Registry builtin;
    return builtin.encode(f, img, out);
}

Status decode(Format f, const u8 *data, std::size_t len,
              std::size_t w, std::size_t h, std::vector<Rgba8> &out)
{
    static const Registry builtin;
    return builtin.decode(f, data, len, w, h, out);
}

}  // namespace octa::texcodec
