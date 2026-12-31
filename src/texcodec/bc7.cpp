#include "texcodec/texcodec.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace octa::texcodec {
namespace {

#include "bc7_tables.inc"

constexpr u32 kWeights2[4] = {0, 21, 43, 64};
constexpr u32 kWeights3[8] = {0, 9, 18, 27, 37, 46, 55, 64};
constexpr u32 kWeights4[16] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};

const u32 *weight_table(int bits)
{
    if (bits == 2) return kWeights2;
    if (bits == 3) return kWeights3;
    return kWeights4;
}

int mode_subsets(int m)
{
    static const int t[8] = {3, 2, 3, 2, 1, 1, 1, 2};
    return t[m];
}

int mode_has_pbits(int m)
{
    static const int t[8] = {1, 1, 0, 1, 0, 0, 1, 1};
    return t[m];
}

int mode_shared_p(int m)
{
    return m == 1 ? 1 : 0;
}

int mode_partition_bits(int m)
{
    static const int t[8] = {4, 6, 6, 6, 0, 0, 0, 6};
    return t[m];
}

int mode_comps(int m)
{
    return m >= 4 ? 4 : 3;
}

constexpr int kColorBits[8] = {4, 6, 5, 7, 5, 7, 7, 5};
constexpr int kAlphaBits[8] = {0, 0, 0, 0, 6, 8, 7, 5};
constexpr int kWeightBits[8] = {3, 3, 2, 2, 2, 2, 4, 2};

struct BitReader {
    u8 buf[16] = {};
    u32 pos = 0;
    u32 read(u32 n)
    {
        u32 v = 0;
        for (u32 i = 0; i < n; ++i) {
            v |= static_cast<u32>((buf[pos >> 3] >> (pos & 7)) & 1u) << i;
            ++pos;
        }
        return v;
    }
};

struct BitWriter {
    u8 buf[16] = {};
    u32 pos = 0;
    void write(u32 v, u32 n)
    {
        for (u32 i = 0; i < n; ++i) {
            if ((v >> i) & 1u) buf[pos >> 3] |= static_cast<u8>(1u << (pos & 7));
            ++pos;
        }
    }
};

inline int clamp255(int v)
{
    return v < 0 ? 0 : (v > 255 ? 255 : v);
}

inline int interp_ch(int l, int h, int w)
{
    return (l * (64 - w) + h * w + 32) >> 6;
}

u8 deq_value(u32 v, u32 bits, int pbit)
{
    u32 total = bits;
    if (pbit >= 0) {
        total = bits + 1;
        v = (v << 1) | static_cast<u32>(pbit & 1);
    }
    if (total < 8) {
        v <<= (8 - total);
        v |= v >> total;
    }
    return static_cast<u8>(v & 0xFFu);
}

struct QuantTable {
    u8 no_p[5][256];
    u8 with_p[4][2][256];
    QuantTable()
    {
        for (int b = 4; b <= 8; ++b) {
            const int n = 1 << b;
            for (int t = 0; t < 256; ++t) {
                int best = 0;
                int bed = 1 << 30;
                for (int v = 0; v < n; ++v) {
                    int d = std::abs(static_cast<int>(deq_value(static_cast<u32>(v),
                                                               static_cast<u32>(b), -1)) - t);
                    if (d < bed) { bed = d; best = v; }
                }
                no_p[b - 4][t] = static_cast<u8>(best);
            }
        }
        for (int b = 4; b <= 7; ++b) {
            const int n = 1 << b;
            for (int p = 0; p < 2; ++p) {
                for (int t = 0; t < 256; ++t) {
                    int best = 0;
                    int bed = 1 << 30;
                    for (int v = 0; v < n; ++v) {
                        int d = std::abs(static_cast<int>(deq_value(static_cast<u32>(v),
                                                                   static_cast<u32>(b), p)) - t);
                        if (d < bed) { bed = d; best = v; }
                    }
                    with_p[b - 4][p][t] = static_cast<u8>(best);
                }
            }
        }
    }
};

const QuantTable &quant_table()
{
    static const QuantTable t;
    return t;
}

struct GroupQuant {
    int ncomp = 0;
    int ch[4] = {0, 1, 2, 3};
    int bits = 0;
    bool has_p = false;
    bool shared_p = false;
    int wbits = 2;
    float lo[4] = {};
    float hi[4] = {};
    u8 c_lo[4] = {};
    u8 c_hi[4] = {};
    u8 d_lo[4] = {};
    u8 d_hi[4] = {};
    u8 p_lo = 0;
    u8 p_hi = 0;
    u8 w[16] = {};
};

void fit_line(const int px[16][4], const int *idx, int count, GroupQuant &g)
{
    for (int c = 0; c < g.ncomp; ++c) { g.lo[c] = 0.0f; g.hi[c] = 0.0f; }
    if (count <= 0) return;
    if (count == 1) {
        for (int c = 0; c < g.ncomp; ++c) {
            g.lo[c] = g.hi[c] = static_cast<float>(px[idx[0]][g.ch[c]]);
        }
        return;
    }
    double mean[4] = {};
    for (int i = 0; i < count; ++i) {
        for (int c = 0; c < g.ncomp; ++c) mean[c] += px[idx[i]][g.ch[c]];
    }
    for (int c = 0; c < g.ncomp; ++c) mean[c] /= count;
    double cov[4][4] = {};
    for (int i = 0; i < count; ++i) {
        double v[4];
        for (int c = 0; c < g.ncomp; ++c) v[c] = px[idx[i]][g.ch[c]] - mean[c];
        for (int a = 0; a < g.ncomp; ++a)
            for (int b = 0; b < g.ncomp; ++b) cov[a][b] += v[a] * v[b];
    }
    double best_axis[4] = {};
    double best_lambda = -1.0;
    for (int seed = 0; seed < g.ncomp; ++seed) {
        double a[4] = {};
        a[seed] = 1.0;
        for (int it = 0; it < 20; ++it) {
            double nxt[4] = {};
            for (int c = 0; c < g.ncomp; ++c)
                for (int d = 0; d < g.ncomp; ++d) nxt[c] += cov[c][d] * a[d];
            double len = 0.0;
            for (int c = 0; c < g.ncomp; ++c) len += nxt[c] * nxt[c];
            len = std::sqrt(len);
            if (len < 1e-9) break;
            for (int c = 0; c < g.ncomp; ++c) a[c] = nxt[c] / len;
        }
        double lam = 0.0;
        for (int c = 0; c < g.ncomp; ++c)
            for (int d = 0; d < g.ncomp; ++d) lam += a[c] * cov[c][d] * a[d];
        if (lam > best_lambda) {
            best_lambda = lam;
            for (int c = 0; c < g.ncomp; ++c) best_axis[c] = a[c];
        }
    }
    if (best_lambda < 1e-4) {
        for (int c = 0; c < g.ncomp; ++c) {
            g.lo[c] = g.hi[c] = static_cast<float>(mean[c]);
        }
        return;
    }
    double min_t = 1e30, max_t = -1e30;
    for (int i = 0; i < count; ++i) {
        double t = 0.0;
        for (int c = 0; c < g.ncomp; ++c) t += (px[idx[i]][g.ch[c]] - mean[c]) * best_axis[c];
        if (t < min_t) min_t = t;
        if (t > max_t) max_t = t;
    }
    for (int c = 0; c < g.ncomp; ++c) {
        double v0 = mean[c] + min_t * best_axis[c];
        double v1 = mean[c] + max_t * best_axis[c];
        g.lo[c] = static_cast<float>(std::max(0.0, std::min(255.0, v0)));
        g.hi[c] = static_cast<float>(std::max(0.0, std::min(255.0, v1)));
    }
}

void quantize_group(GroupQuant &g)
{
    const QuantTable &q = quant_table();
    int tl[4], th[4];
    for (int c = 0; c < g.ncomp; ++c) {
        tl[c] = clamp255(static_cast<int>(std::floor(g.lo[c] + 0.5f)));
        th[c] = clamp255(static_cast<int>(std::floor(g.hi[c] + 0.5f)));
    }
    if (!g.has_p) {
        g.p_lo = g.p_hi = 0;
        for (int c = 0; c < g.ncomp; ++c) {
            g.c_lo[c] = q.no_p[g.bits - 4][tl[c]];
            g.c_hi[c] = q.no_p[g.bits - 4][th[c]];
            g.d_lo[c] = deq_value(g.c_lo[c], static_cast<u32>(g.bits), -1);
            g.d_hi[c] = deq_value(g.c_hi[c], static_cast<u32>(g.bits), -1);
        }
        return;
    }
    if (g.shared_p) {
        int best_p = 0;
        long best_err = -1;
        for (int p = 0; p < 2; ++p) {
            long err = 0;
            for (int c = 0; c < g.ncomp; ++c) {
                int a = static_cast<int>(deq_value(q.with_p[g.bits - 4][p][tl[c]],
                                                   static_cast<u32>(g.bits), p));
                int b = static_cast<int>(deq_value(q.with_p[g.bits - 4][p][th[c]],
                                                   static_cast<u32>(g.bits), p));
                err += (a - tl[c]) * (a - tl[c]) + (b - th[c]) * (b - th[c]);
            }
            if (best_err < 0 || err < best_err) { best_err = err; best_p = p; }
        }
        g.p_lo = g.p_hi = static_cast<u8>(best_p);
        for (int c = 0; c < g.ncomp; ++c) {
            g.c_lo[c] = q.with_p[g.bits - 4][best_p][tl[c]];
            g.c_hi[c] = q.with_p[g.bits - 4][best_p][th[c]];
            g.d_lo[c] = deq_value(g.c_lo[c], static_cast<u32>(g.bits), best_p);
            g.d_hi[c] = deq_value(g.c_hi[c], static_cast<u32>(g.bits), best_p);
        }
        return;
    }
    for (int side = 0; side < 2; ++side) {
        const int *t = side == 0 ? tl : th;
        int best_p = 0;
        long best_err = -1;
        for (int p = 0; p < 2; ++p) {
            long err = 0;
            for (int c = 0; c < g.ncomp; ++c) {
                int a = static_cast<int>(deq_value(q.with_p[g.bits - 4][p][t[c]],
                                                   static_cast<u32>(g.bits), p));
                err += (a - t[c]) * (a - t[c]);
            }
            if (best_err < 0 || err < best_err) { best_err = err; best_p = p; }
        }
        for (int c = 0; c < g.ncomp; ++c) {
            u8 code = q.with_p[g.bits - 4][best_p][t[c]];
            u8 dv = deq_value(code, static_cast<u32>(g.bits), best_p);
            if (side == 0) { g.c_lo[c] = code; g.d_lo[c] = dv; }
            else { g.c_hi[c] = code; g.d_hi[c] = dv; }
        }
        if (side == 0) g.p_lo = static_cast<u8>(best_p);
        else g.p_hi = static_cast<u8>(best_p);
    }
}

void select_group(GroupQuant &g, const int px[16][4], const int *idx, int count)
{
    const u32 *wtab = weight_table(g.wbits);
    const int nw = 1 << g.wbits;
    for (int s = 0; s < count; ++s) {
        const int pi = idx[s];
        int best_k = 0;
        long best_err = std::numeric_limits<long>::max();
        for (int k = 0; k < nw; ++k) {
            const int w = static_cast<int>(wtab[k]);
            long err = 0;
            for (int c = 0; c < g.ncomp; ++c) {
                int v = interp_ch(g.d_lo[c], g.d_hi[c], w);
                int d = v - px[pi][g.ch[c]];
                err += static_cast<long>(d) * d;
            }
            if (err < best_err) { best_err = err; best_k = k; }
        }
        g.w[pi] = static_cast<u8>(best_k);
    }
}

void normalize_group(GroupQuant &g, const int *idx, int count, int anchor_px)
{
    const int nw = 1 << g.wbits;
    if ((g.w[anchor_px] & (nw >> 1)) == 0) return;
    for (int i = 0; i < count; ++i) {
        g.w[idx[i]] = static_cast<u8>((nw - 1) - g.w[idx[i]]);
    }
    for (int c = 0; c < g.ncomp; ++c) {
        std::swap(g.lo[c], g.hi[c]);
        std::swap(g.c_lo[c], g.c_hi[c]);
        std::swap(g.d_lo[c], g.d_hi[c]);
    }
    if (g.has_p && !g.shared_p) std::swap(g.p_lo, g.p_hi);
}

void ls_group(GroupQuant &g, const int px[16][4], const int *idx, int count)
{
    const u32 *wtab = weight_table(g.wbits);
    double A = 0.0, B = 0.0, C = 0.0;
    double X[4] = {}, Y[4] = {};
    for (int s = 0; s < count; ++s) {
        const int pi = idx[s];
        double w = static_cast<double>(wtab[g.w[pi]]) / 64.0;
        double u = 1.0 - w;
        A += u * u;
        B += u * w;
        C += w * w;
        for (int c = 0; c < g.ncomp; ++c) {
            double p = px[pi][g.ch[c]];
            X[c] += u * p;
            Y[c] += w * p;
        }
    }
    double det = A * C - B * B;
    if (det > 1e-6) {
        for (int c = 0; c < g.ncomp; ++c) {
            double L = (C * X[c] - B * Y[c]) / det;
            double H = (A * Y[c] - B * X[c]) / det;
            g.lo[c] = static_cast<float>(std::max(0.0, std::min(255.0, L)));
            g.hi[c] = static_cast<float>(std::max(0.0, std::min(255.0, H)));
        }
        return;
    }
    for (int c = 0; c < g.ncomp; ++c) {
        int mn = 255, mx = 0;
        for (int s = 0; s < count; ++s) {
            mn = std::min(mn, px[idx[s]][g.ch[c]]);
            mx = std::max(mx, px[idx[s]][g.ch[c]]);
        }
        g.lo[c] = static_cast<float>(mn);
        g.hi[c] = static_cast<float>(mx);
    }
}

struct EncodedState {
    int mode = 6;
    int partition = 0;
    int rotation = 0;
    int index_mode = 0;
    int subsets = 1;
    u8 lo[3][4] = {};
    u8 hi[3][4] = {};
    u8 p_lo[3] = {};
    u8 p_hi[3] = {};
    u8 w_color[16] = {};
    u8 w_alpha[16] = {};
};

void pack_state(const EncodedState &st, u8 dst[16])
{
    const int mode = st.mode;
    BitWriter bw;
    bw.write(1u << mode, static_cast<u32>(mode + 1));
    if (mode == 4 || mode == 5) bw.write(static_cast<u32>(st.rotation), 2);
    if (mode == 4) bw.write(static_cast<u32>(st.index_mode), 1);
    if (st.subsets > 1) {
        bw.write(static_cast<u32>(st.partition), static_cast<u32>(mode_partition_bits(mode)));
    }
    const int comps = mode_comps(mode);
    for (int c = 0; c < comps; ++c) {
        const int bits = (c == 3) ? kAlphaBits[mode] : kColorBits[mode];
        for (int s = 0; s < st.subsets; ++s) {
            bw.write(st.lo[s][c], static_cast<u32>(bits));
            bw.write(st.hi[s][c], static_cast<u32>(bits));
        }
    }
    if (mode_has_pbits(mode)) {
        for (int s = 0; s < st.subsets; ++s) {
            bw.write(st.p_lo[s], 1);
            if (!mode_shared_p(mode)) bw.write(st.p_hi[s], 1);
        }
    }
    if (mode == 4 || mode == 5) {
        int cb = mode == 4 ? (st.index_mode ? 3 : 2) : 2;
        int ab = mode == 4 ? (st.index_mode ? 2 : 3) : 2;
        const bool alpha_first = (mode == 4 && st.index_mode == 1);
        for (int g = 0; g < 2; ++g) {
            const bool is_alpha = (g == 0) == alpha_first;
            const u8 *src_w = is_alpha ? st.w_alpha : st.w_color;
            const int bits = is_alpha ? ab : cb;
            for (int i = 0; i < 16; ++i) {
                const int n = bits - (i == 0 ? 1 : 0);
                bw.write(src_w[i], static_cast<u32>(n));
            }
        }
    } else {
        int anchors[3] = {0, -1, -1};
        if (st.subsets == 2) anchors[1] = kAnchor2[st.partition];
        else if (st.subsets == 3) {
            anchors[1] = kAnchor3_1[st.partition];
            anchors[2] = kAnchor3_2[st.partition];
        }
        const int wbits = kWeightBits[mode];
        for (int i = 0; i < 16; ++i) {
            bool is_anchor = false;
            for (int s = 0; s < st.subsets; ++s) if (anchors[s] == i) is_anchor = true;
            const int n = wbits - (is_anchor ? 1 : 0);
            bw.write(st.w_color[i], static_cast<u32>(n));
        }
    }
    std::memcpy(dst, bw.buf, 16);
}

struct Candidate {
    u64 error = ~0ull;
    u8 block[16] = {};
    bool valid = false;
};

u64 block_error(const BlockPixels &src, const u8 block[16])
{
    BlockPixels dec{};
    if (bc7_decode_block(block, dec) != Status::Ok) return ~0ull;
    u64 err = 0;
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            const Rgba8 &a = src[y][x];
            const Rgba8 &b = dec[y][x];
            int dr = static_cast<int>(a.r) - b.r;
            int dg = static_cast<int>(a.g) - b.g;
            int db = static_cast<int>(a.b) - b.b;
            int da = static_cast<int>(a.a) - b.a;
            err += static_cast<u64>(dr * dr + dg * dg + db * db + da * da);
        }
    }
    return err;
}

void consider(const BlockPixels &src, const EncodedState &st, Candidate &best)
{
    u8 block[16] = {};
    pack_state(st, block);
    u64 err = block_error(src, block);
    if (!best.valid || err < best.error) {
        best.valid = true;
        best.error = err;
        std::memcpy(best.block, block, 16);
    }
}

void make_group(GroupQuant &g, int ncomp, const int *ch, int bits, bool has_p, bool shared_p,
                int wbits)
{
    g = GroupQuant{};
    g.ncomp = ncomp;
    for (int c = 0; c < 4; ++c) g.ch[c] = ch[c];
    g.bits = bits;
    g.has_p = has_p;
    g.shared_p = shared_p;
    g.wbits = wbits;
}

void evaluate_group(GroupQuant &g, const int px[16][4], const int *idx, int count, int anchor)
{
    for (int it = 0; it < 2; ++it) {
        quantize_group(g);
        select_group(g, px, idx, count);
        normalize_group(g, idx, count, anchor);
        if (it == 0) ls_group(g, px, idx, count);
    }
    quantize_group(g);
    select_group(g, px, idx, count);
    normalize_group(g, idx, count, anchor);
}

void encode_single_joint(int mode, const int px[16][4], EncodedState &st)
{
    int all[16];
    for (int i = 0; i < 16; ++i) all[i] = i;
    const int ch[4] = {0, 1, 2, 3};
    GroupQuant g;
    make_group(g, 4, ch, kColorBits[mode], mode_has_pbits(mode) != 0, false, kWeightBits[mode]);
    fit_line(px, all, 16, g);
    evaluate_group(g, px, all, 16, 0);
    st = EncodedState{};
    st.mode = mode;
    st.subsets = 1;
    for (int c = 0; c < 4; ++c) {
        st.lo[0][c] = g.c_lo[c];
        st.hi[0][c] = g.c_hi[c];
    }
    st.p_lo[0] = g.p_lo;
    st.p_hi[0] = g.p_hi;
    for (int i = 0; i < 16; ++i) st.w_color[i] = g.w[i];
}

void encode_single_separate(int mode, int index_mode, const int px[16][4], EncodedState &st)
{
    int all[16];
    for (int i = 0; i < 16; ++i) all[i] = i;
    const int rgb_ch[4] = {0, 1, 2, 3};
    const int a_ch[4] = {3, 0, 0, 0};
    GroupQuant rgb, alpha;
    int rgb_wbits = 2;
    int a_wbits = 2;
    if (mode == 4) {
        rgb_wbits = index_mode ? 3 : 2;
        a_wbits = index_mode ? 2 : 3;
    }
    make_group(rgb, 3, rgb_ch, mode == 4 ? 5 : 7, false, false, rgb_wbits);
    make_group(alpha, 1, a_ch, mode == 4 ? 6 : 8, false, false, a_wbits);
    fit_line(px, all, 16, rgb);
    evaluate_group(rgb, px, all, 16, 0);
    fit_line(px, all, 16, alpha);
    evaluate_group(alpha, px, all, 16, 0);

    st = EncodedState{};
    st.mode = mode;
    st.subsets = 1;
    st.index_mode = index_mode;
    st.rotation = 0;
    for (int c = 0; c < 3; ++c) {
        st.lo[0][c] = rgb.c_lo[c];
        st.hi[0][c] = rgb.c_hi[c];
    }
    st.lo[0][3] = alpha.c_lo[0];
    st.hi[0][3] = alpha.c_hi[0];
    for (int i = 0; i < 16; ++i) {
        st.w_color[i] = rgb.w[i];
        st.w_alpha[i] = alpha.w[i];
    }
}

void encode_multi(int mode, int partition, const int px[16][4], EncodedState &st)
{
    const int subsets = mode_subsets(mode);
    const u8 *table = subsets == 2 ? kPartition2[partition] : kPartition3[partition];
    int anchors[3] = {0, -1, -1};
    if (subsets == 2) anchors[1] = kAnchor2[partition];
    else {
        anchors[1] = kAnchor3_1[partition];
        anchors[2] = kAnchor3_2[partition];
    }
    const int ncomp = mode == 7 ? 4 : 3;
    const int ch[4] = {0, 1, 2, 3};
    GroupQuant g[3];
    int lists[3][16];
    int counts[3] = {};
    for (int s = 0; s < subsets; ++s) {
        make_group(g[s], ncomp, ch, kColorBits[mode], mode_has_pbits(mode) != 0,
                   mode_shared_p(mode) != 0, kWeightBits[mode]);
    }
    for (int i = 0; i < 16; ++i) {
        int s = table[i];
        if (s < 0 || s >= subsets) return;
        lists[s][counts[s]++] = i;
    }
    for (int s = 0; s < subsets; ++s) {
        fit_line(px, lists[s], counts[s], g[s]);
        evaluate_group(g[s], px, lists[s], counts[s], anchors[s]);
    }
    st = EncodedState{};
    st.mode = mode;
    st.partition = partition;
    st.subsets = subsets;
    for (int s = 0; s < subsets; ++s) {
        for (int c = 0; c < ncomp; ++c) {
            st.lo[s][c] = g[s].c_lo[c];
            st.hi[s][c] = g[s].c_hi[c];
        }
        st.p_lo[s] = g[s].p_lo;
        st.p_hi[s] = g[s].p_hi;
        for (int k = 0; k < counts[s]; ++k) {
            int pi = lists[s][k];
            st.w_color[pi] = g[s].w[pi];
        }
    }
}

}  // namespace

Status bc7_decode_block(const u8 src[16], BlockPixels &dst)
{
    if (!src) return Status::InvalidArgument;
    u8 first = src[0];
    int mode = -1;
    for (int m = 0; m < 8; ++m) {
        if (first & (1u << m)) { mode = m; break; }
    }
    if (mode < 0) return Status::BadBlock;

    BitReader br;
    std::memcpy(br.buf, src, 16);
    br.pos = static_cast<u32>(mode + 1);

    int rotation = 0, index_mode = 0;
    if (mode == 4 || mode == 5) rotation = static_cast<int>(br.read(2));
    if (mode == 4) index_mode = static_cast<int>(br.read(1));

    const int subsets = mode_subsets(mode);
    const int comps = mode_comps(mode);
    const int cbits = kColorBits[mode];
    const int abits = kAlphaBits[mode];
    int partition = 0;
    if (subsets > 1) partition = static_cast<int>(br.read(static_cast<u32>(mode_partition_bits(mode))));

    u8 elo[3][4] = {};
    u8 ehi[3][4] = {};
    for (int c = 0; c < comps; ++c) {
        const u32 bits = static_cast<u32>((c == 3) ? abits : cbits);
        for (int s = 0; s < subsets; ++s) {
            elo[s][c] = static_cast<u8>(br.read(bits));
            ehi[s][c] = static_cast<u8>(br.read(bits));
        }
    }
    u8 p_lo[3] = {};
    u8 p_hi[3] = {};
    if (mode_has_pbits(mode)) {
        for (int s = 0; s < subsets; ++s) {
            p_lo[s] = static_cast<u8>(br.read(1));
            if (mode_shared_p(mode)) p_hi[s] = p_lo[s];
            else p_hi[s] = static_cast<u8>(br.read(1));
        }
    }

    u8 w_color[16] = {};
    u8 w_alpha[16] = {};
    if (mode == 4 || mode == 5) {
        const int cb = mode == 4 ? (index_mode ? 3 : 2) : 2;
        const int ab = mode == 4 ? (index_mode ? 2 : 3) : 2;
        const bool alpha_first = (mode == 4 && index_mode == 1);
        for (int grp = 0; grp < 2; ++grp) {
            const bool is_alpha = (grp == 0) == alpha_first;
            const int bits = is_alpha ? ab : cb;
            for (int i = 0; i < 16; ++i) {
                const u32 n = static_cast<u32>(bits - (i == 0 ? 1 : 0));
                const u8 v = static_cast<u8>(br.read(n));
                if (is_alpha) w_alpha[i] = v;
                else w_color[i] = v;
            }
        }
    } else {
        int anchors[3] = {0, -1, -1};
        if (subsets == 2) anchors[1] = kAnchor2[partition];
        else if (subsets == 3) {
            anchors[1] = kAnchor3_1[partition];
            anchors[2] = kAnchor3_2[partition];
        }
        const int wbits = kWeightBits[mode];
        for (int i = 0; i < 16; ++i) {
            bool is_anchor = false;
            for (int s = 0; s < subsets; ++s) if (anchors[s] == i) is_anchor = true;
            const u32 n = static_cast<u32>(wbits - (is_anchor ? 1 : 0));
            w_color[i] = static_cast<u8>(br.read(n));
        }
    }

    BlockPixels out{};
    if (mode == 4 || mode == 5) {
        u8 dlo[4] = {}, dhi[4] = {};
        for (int c = 0; c < 4; ++c) {
            const u32 bits = static_cast<u32>((c == 3) ? abits : cbits);
            dlo[c] = deq_value(elo[0][c], bits, -1);
            dhi[c] = deq_value(ehi[0][c], bits, -1);
        }
        const int cb = mode == 4 ? (index_mode ? 3 : 2) : 2;
        const int ab = mode == 4 ? (index_mode ? 2 : 3) : 2;
        const u32 *cwtab = weight_table(cb);
        const u32 *awtab = weight_table(ab);
        for (int i = 0; i < 16; ++i) {
            int x = i & 3, y = i >> 2;
            Rgba8 c{};
            const int cw = static_cast<int>(cwtab[w_color[i]]);
            const int aw = static_cast<int>(awtab[w_alpha[i]]);
            c.r = static_cast<u8>(interp_ch(dlo[0], dhi[0], cw));
            c.g = static_cast<u8>(interp_ch(dlo[1], dhi[1], cw));
            c.b = static_cast<u8>(interp_ch(dlo[2], dhi[2], cw));
            c.a = static_cast<u8>(interp_ch(dlo[3], dhi[3], aw));
            if (rotation >= 1) {
                u8 *rgb[3] = {&c.r, &c.g, &c.b};
                std::swap(c.a, *rgb[rotation - 1]);
            }
            out[y][x] = c;
        }
        dst = out;
        return Status::Ok;
    }

    u8 dlo[3][4] = {};
    u8 dhi[3][4] = {};
    for (int s = 0; s < subsets; ++s) {
        for (int c = 0; c < 4; ++c) {
            if (c >= comps) {
                dlo[s][c] = 255;
                dhi[s][c] = 255;
                continue;
            }
            const u32 bits = static_cast<u32>((c == 3) ? abits : cbits);
            const int plo = mode_has_pbits(mode) ? p_lo[s] : -1;
            const int phi = mode_has_pbits(mode) ? p_hi[s] : -1;
            dlo[s][c] = deq_value(elo[s][c], bits, plo);
            dhi[s][c] = deq_value(ehi[s][c], bits, phi);
        }
    }
    const u8 *table = subsets == 1 ? nullptr : (subsets == 2 ? &kPartition2[partition][0]
                                                            : &kPartition3[partition][0]);
    const u32 *wtab = weight_table(kWeightBits[mode]);
    for (int i = 0; i < 16; ++i) {
        int x = i & 3, y = i >> 2;
        int s = table ? table[i] : 0;
        const int w = static_cast<int>(wtab[w_color[i]]);
        Rgba8 c{};
        c.r = static_cast<u8>(interp_ch(dlo[s][0], dhi[s][0], w));
        c.g = static_cast<u8>(interp_ch(dlo[s][1], dhi[s][1], w));
        c.b = static_cast<u8>(interp_ch(dlo[s][2], dhi[s][2], w));
        c.a = static_cast<u8>(interp_ch(dlo[s][3], dhi[s][3], w));
        out[y][x] = c;
    }
    dst = out;
    return Status::Ok;
}

Status bc7_encode_block(const BlockPixels &src, u8 dst[16])
{
    if (!dst) return Status::InvalidArgument;
    int px[16][4];
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            const int i = y * 4 + x;
            px[i][0] = src[y][x].r;
            px[i][1] = src[y][x].g;
            px[i][2] = src[y][x].b;
            px[i][3] = src[y][x].a;
        }
    }
    Candidate best;
    EncodedState st;

    encode_single_joint(6, px, st);
    consider(src, st, best);

    for (int mode = 4; mode <= 5; ++mode) {
        if (mode == 4) {
            for (int im = 0; im < 2; ++im) {
                encode_single_separate(4, im, px, st);
                consider(src, st, best);
            }
        } else {
            encode_single_separate(5, 0, px, st);
            consider(src, st, best);
        }
    }

    const int multi2[3] = {1, 3, 7};
    for (int m = 0; m < 3; ++m) {
        for (int part = 0; part < 64; ++part) {
            encode_multi(multi2[m], part, px, st);
            consider(src, st, best);
        }
    }

    for (int part = 0; part < 64; ++part) {
        encode_multi(2, part, px, st);
        consider(src, st, best);
    }
    for (int part = 0; part < 16; ++part) {
        encode_multi(0, part, px, st);
        consider(src, st, best);
    }

    if (!best.valid) return Status::BadBlock;
    std::memcpy(dst, best.block, 16);
    return Status::Ok;
}

}  // namespace octa::texcodec
