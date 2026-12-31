#include "texcodec/texcodec.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace octa;
using namespace octa::texcodec;

static int g_total = 0;
static int g_failed = 0;
#define CHECK(...)                                                                       \
    do {                                                                                 \
        ++g_total;                                                                       \
        if (!(__VA_ARGS__)) {                                                            \
            ++g_failed;                                                                  \
            std::printf("  FAIL line %d: %s\n", __LINE__, #__VA_ARGS__);                 \
        }                                                                                \
    } while (0)

static double mean_error(const std::vector<Rgba8> &a, const std::vector<Rgba8> &b, bool use_alpha)
{
    if (a.size() != b.size() || a.empty()) return 1e9;
    double sum = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        sum += std::abs(static_cast<int>(a[i].r) - b[i].r);
        sum += std::abs(static_cast<int>(a[i].g) - b[i].g);
        sum += std::abs(static_cast<int>(a[i].b) - b[i].b);
        if (use_alpha) sum += std::abs(static_cast<int>(a[i].a) - b[i].a);
    }
    return sum / (a.size() * (use_alpha ? 4.0 : 3.0));
}

static std::vector<Rgba8> solid(std::size_t w, std::size_t h, Rgba8 c)
{
    return std::vector<Rgba8>(w * h, c);
}

static std::vector<Rgba8> gradient(std::size_t w, std::size_t h)
{
    std::vector<Rgba8> out(w * h);
    for (std::size_t y = 0; y < h; ++y) {
        for (std::size_t x = 0; x < w; ++x) {
            int v = static_cast<int>((x + y) * 255 / (w + h > 2 ? w + h - 2 : 1));
            out[y * w + x] = Rgba8{static_cast<u8>(v), static_cast<u8>(v),
                                   static_cast<u8>(v), 255};
        }
    }
    return out;
}

static std::vector<Rgba8> checker(std::size_t w, std::size_t h)
{
    std::vector<Rgba8> out(w * h);
    for (std::size_t y = 0; y < h; ++y) {
        for (std::size_t x = 0; x < w; ++x) {
            bool odd = ((x / 4) + (y / 4)) % 2 != 0;
            out[y * w + x] = odd ? Rgba8{230, 40, 20, 255} : Rgba8{20, 60, 220, 255};
        }
    }
    return out;
}

static void test_meta()
{
    CHECK(std::string(format_name(Format::BC1)) == "BC1");
    CHECK(std::string(format_name(Format::BC3)) == "BC3");
    CHECK(std::string(format_name(Format::ETC1)) == "ETC1");
    CHECK(std::string(format_name(Format::BC2)) == "BC2");
    CHECK(std::string(format_name(Format::ETC2_RGB8)) == "ETC2_RGB8");
    CHECK(std::string(format_name(Format::BC7)) == "BC7");
    CHECK(std::string(format_name(Format::ASTC_4x4)) == "ASTC_4x4");
    CHECK(std::string(format_name(Format::ASTC_5x5)) == "ASTC_5x5");
    CHECK(std::string(format_name(Format::ASTC_6x6)) == "ASTC_6x6");
    CHECK(std::string(status_name(Status::Ok)) == "ok");
    CHECK(block_size(Format::BC1) == 8);
    CHECK(block_size(Format::BC3) == 16);
    CHECK(block_size(Format::ETC1) == 8);
    CHECK(block_size(Format::BC2) == 16);
    CHECK(block_size(Format::ETC2_RGB8) == 8);
    CHECK(block_size(Format::BC7) == 16);
    CHECK(block_size(Format::ASTC_4x4) == 16);
    CHECK(block_size(Format::ASTC_5x5) == 16);
    CHECK(block_size(Format::ASTC_6x6) == 16);
    CHECK(format_block_width(Format::BC7) == 4 && format_block_height(Format::BC7) == 4);
    CHECK(format_block_width(Format::ASTC_4x4) == 4 && format_block_height(Format::ASTC_4x4) == 4);
    CHECK(format_block_width(Format::ASTC_5x5) == 5 && format_block_height(Format::ASTC_5x5) == 5);
    CHECK(format_block_width(Format::ASTC_6x6) == 6 && format_block_height(Format::ASTC_6x6) == 6);
    CHECK(encoded_size(Format::BC7, 7, 5) == 16 * 4);
    CHECK(encoded_size(Format::ASTC_4x4, 7, 5) == 16 * 4);
    CHECK(encoded_size(Format::ASTC_5x5, 7, 5) == 16 * 2);
    CHECK(encoded_size(Format::ASTC_6x6, 7, 5) == 16 * 2);
    CHECK(encoded_size(Format::ASTC_5x5, 10, 10) == 16 * 4);
    CHECK(encoded_size(Format::ASTC_6x6, 12, 12) == 16 * 4);
    CHECK(encoded_size(Format::BC2, 4, 4) == 16);
    CHECK(encoded_size(Format::ETC2_RGB8, 7, 5) == 8 * 4);
    CHECK(encoded_size(Format::BC1, 4, 4) == 8);
    CHECK(encoded_size(Format::BC3, 4, 4) == 16);
    CHECK(encoded_size(Format::BC1, 7, 5) == 8 * 4);
    CHECK(encoded_size(Format::BC3, 7, 5) == 16 * 4);
    CHECK(encoded_size(Format::ETC1, 13, 9) == 8 * 4 * 3);
    CHECK(encoded_size(Format::BC1, 0, 4) == 0);
    CHECK(has_alpha(Format::BC3));
    CHECK(has_alpha(Format::BC1));
    CHECK(has_alpha(Format::BC2));
    CHECK(has_alpha(Format::BC7));
    CHECK(has_alpha(Format::ASTC_4x4));
    CHECK(has_alpha(Format::ASTC_5x5));
    CHECK(has_alpha(Format::ASTC_6x6));
    CHECK(!has_alpha(Format::ETC1));
    CHECK(!has_alpha(Format::ETC2_RGB8));
}

static void test_bc7_block()
{
    BlockPixels src{}, out{};
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) {
            int v = (y * 4 + x) * 17;
            src[y][x] = Rgba8{static_cast<u8>(v), 100, static_cast<u8>(255 - v), 255};
        }
    u8 dst[16] = {};
    CHECK(bc7_encode_block(src, dst) == Status::Ok);
    CHECK(bc7_decode_block(dst, out) == Status::Ok);
    std::vector<Rgba8> a, b;
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) { a.push_back(src[y][x]); b.push_back(out[y][x]); }
    CHECK(mean_error(a, b, true) < 5.0);

    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x)
            src[y][x] = Rgba8{120, 180, 60, 255};
    CHECK(bc7_encode_block(src, dst) == Status::Ok);
    CHECK(bc7_decode_block(dst, out) == Status::Ok);
    a.clear(); b.clear();
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) { a.push_back(src[y][x]); b.push_back(out[y][x]); }
    CHECK(mean_error(a, b, true) < 1.0);

    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) {
            int v = (y * 4 + x) * 17;
            src[y][x] = Rgba8{static_cast<u8>(v), 100, static_cast<u8>(255 - v), static_cast<u8>(v)};
        }
    CHECK(bc7_encode_block(src, dst) == Status::Ok);
    CHECK(bc7_decode_block(dst, out) == Status::Ok);
    a.clear(); b.clear();
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) { a.push_back(src[y][x]); b.push_back(out[y][x]); }
    CHECK(mean_error(a, b, true) < 8.0);

    CHECK(bc7_encode_block(src, nullptr) == Status::InvalidArgument);
    CHECK(bc7_decode_block(nullptr, out) == Status::InvalidArgument);
    u8 bad[16] = {};
    CHECK(bc7_decode_block(bad, out) == Status::BadBlock);
}

static void test_astc_block()
{
    BlockPixels src{}, out{};
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) src[y][x] = Rgba8{180, 60, 30, 128};
    u8 dst[16] = {};
    CHECK(astc4x4_encode_block(src, dst) == Status::Ok);
    CHECK(astc4x4_decode_block(dst, out) == Status::Ok);
    CHECK(out[0][0] == Rgba8{180, 60, 30, 128});
    CHECK(out[3][3] == Rgba8{180, 60, 30, 128});

    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) {
            int v = (y * 4 + x) * 17;
            src[y][x] = Rgba8{static_cast<u8>(v), 100, static_cast<u8>(255 - v), 255};
        }
    CHECK(astc4x4_encode_block(src, dst) == Status::Ok);
    CHECK(astc4x4_decode_block(dst, out) == Status::Ok);
    std::vector<Rgba8> a, b;
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) { a.push_back(src[y][x]); b.push_back(out[y][x]); }
    CHECK(mean_error(a, b, true) < 15.0);

    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) {
            int v = (y * 4 + x) * 17;
            src[y][x] = Rgba8{static_cast<u8>(v), static_cast<u8>(255 - v), 90, static_cast<u8>(v)};
        }
    CHECK(astc4x4_encode_block(src, dst) == Status::Ok);
    CHECK(astc4x4_decode_block(dst, out) == Status::Ok);
    a.clear(); b.clear();
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) { a.push_back(src[y][x]); b.push_back(out[y][x]); }
    CHECK(mean_error(a, b, true) < 15.0);

    CHECK(astc4x4_encode_block(src, nullptr) == Status::InvalidArgument);
    CHECK(astc4x4_decode_block(nullptr, out) == Status::InvalidArgument);
    u8 bad[16] = {};
    CHECK(astc4x4_decode_block(bad, out) == Status::BadBlock);

    // 通用 4x4/5x5/6x6 ASTC 块接口（实色精确、渐变/alpha 往返与非法尺寸拒绝）
    const u32 dims[3] = {4, 5, 6};
    for (u32 w : dims) {
        std::vector<Rgba8> in(w * w), dec(w * w);
        for (u32 y = 0; y < w; ++y)
            for (u32 x = 0; x < w; ++x) in[y * w + x] = Rgba8{180, 60, 30, 128};
        u8 blk[16] = {};
        CHECK(astc_encode_block(w, w, in.data(), blk) == Status::Ok);
        CHECK(astc_decode_block(w, w, blk, dec.data()) == Status::Ok);
        CHECK(dec[0] == (Rgba8{180, 60, 30, 128}));
        CHECK(dec[w * w - 1] == (Rgba8{180, 60, 30, 128}));

        for (u32 y = 0; y < w; ++y)
            for (u32 x = 0; x < w; ++x) {
                const int v = static_cast<int>((y * w + x) * 255 / (w * w - 1));
                in[y * w + x] = Rgba8{static_cast<u8>(v), 100, static_cast<u8>(255 - v), 255};
            }
        CHECK(astc_encode_block(w, w, in.data(), blk) == Status::Ok);
        CHECK(astc_decode_block(w, w, blk, dec.data()) == Status::Ok);
        CHECK(mean_error(in, dec, true) < 15.0);

        for (u32 y = 0; y < w; ++y)
            for (u32 x = 0; x < w; ++x) {
                const int v = static_cast<int>((y * w + x) * 255 / (w * w - 1));
                in[y * w + x] = Rgba8{static_cast<u8>(v), static_cast<u8>(255 - v), 90,
                                      static_cast<u8>(v)};
            }
        CHECK(astc_encode_block(w, w, in.data(), blk) == Status::Ok);
        CHECK(astc_decode_block(w, w, blk, dec.data()) == Status::Ok);
        CHECK(mean_error(in, dec, true) < 15.0);
    }
    {
        std::vector<Rgba8> one(16, Rgba8{1, 2, 3, 4});
        u8 blk[16] = {};
        CHECK(astc_encode_block(3, 4, one.data(), blk) == Status::InvalidArgument);
        CHECK(astc_encode_block(7, 4, one.data(), blk) == Status::InvalidArgument);
        CHECK(astc_encode_block(4, 4, nullptr, blk) == Status::InvalidArgument);
        CHECK(astc_encode_block(4, 4, one.data(), nullptr) == Status::InvalidArgument);
        CHECK(astc_decode_block(3, 4, blk, one.data()) == Status::InvalidArgument);
        CHECK(astc_decode_block(4, 4, nullptr, one.data()) == Status::InvalidArgument);
        CHECK(astc_decode_block(4, 4, blk, nullptr) == Status::InvalidArgument);
        // 无模式标记块拒绝
        u8 zero[16] = {};
        CHECK(astc_decode_block(4, 4, zero, one.data()) == Status::BadBlock);
    }
}

static void test_bc2_and_etc2()
{
    BlockPixels src{}, out{};
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) {
            int v = (y * 4 + x) * 17;
            src[y][x] = Rgba8{static_cast<u8>(v), 100, static_cast<u8>(255 - v),
                              static_cast<u8>((y * 4 + x) * 16)};
        }
    u8 dst[16] = {};
    CHECK(bc2_encode_block(src, dst) == Status::Ok);
    CHECK(bc2_decode_block(dst, out) == Status::Ok);
    std::vector<Rgba8> a, b;
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) { a.push_back(src[y][x]); b.push_back(out[y][x]); }
    CHECK(mean_error(a, b, true) < 20.0);
    double alpha_err = 0;
    for (std::size_t i = 0; i < a.size(); ++i)
        alpha_err += std::abs(static_cast<int>(a[i].a) - b[i].a);
    CHECK(alpha_err / a.size() < 8.0);
    CHECK(bc2_encode_block(src, nullptr) == Status::InvalidArgument);
    CHECK(bc2_decode_block(nullptr, out) == Status::InvalidArgument);

    u8 e1[8] = {}, e2[8] = {};
    CHECK(etc1_encode_block(src, e1) == Status::Ok);
    CHECK(etc2_rgb8_encode_block(src, e2) == Status::Ok);
    CHECK(std::memcmp(e1, e2, 8) == 0);
    BlockPixels o1{}, o2{};
    CHECK(etc1_decode_block(e1, o1) == Status::Ok);
    CHECK(etc2_rgb8_decode_block(e2, o2) == Status::Ok);
    CHECK(o1[0][0] == o2[0][0] && o1[3][3] == o2[3][3]);
}

static void test_bc1_block()
{
    BlockPixels src{};
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x)
            src[y][x] = Rgba8{120, 180, 60, 255};
    u8 dst[8] = {};
    CHECK(bc1_encode_block(src, dst) == Status::Ok);
    BlockPixels out{};
    CHECK(bc1_decode_block(dst, out) == Status::Ok);
    std::vector<Rgba8> a, b;
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) { a.push_back(src[y][x]); b.push_back(out[y][x]); }
    CHECK(mean_error(a, b, false) < 4.0);

    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) {
            u8 v = static_cast<u8>((y * 4 + x) * 17);
            src[y][x] = Rgba8{v, v, v, 255};
        }
    CHECK(bc1_encode_block(src, dst) == Status::Ok);
    CHECK(bc1_decode_block(dst, out) == Status::Ok);
    a.clear(); b.clear();
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) { a.push_back(src[y][x]); b.push_back(out[y][x]); }
    CHECK(mean_error(a, b, false) < 22.0);

    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x)
            src[y][x] = (x % 2 == 0) ? Rgba8{20, 200, 30, 255} : Rgba8{20, 200, 30, 0};
    CHECK(bc1_encode_block(src, dst, true) == Status::Ok);
    CHECK(bc1_decode_block(dst, out, true) == Status::Ok);
    int transparent = 0;
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) if (out[y][x].a == 0) ++transparent;
    CHECK(transparent == 8);
    CHECK(bc1_encode_block(src, nullptr) == Status::InvalidArgument);
    CHECK(bc1_decode_block(nullptr, out) == Status::InvalidArgument);
}

static void test_bc3_block()
{
    BlockPixels src{}, out{};
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) {
            int v = (y * 4 + x) * 17;
            src[y][x] = Rgba8{static_cast<u8>(v), 100, static_cast<u8>(255 - v), static_cast<u8>(v)};
        }
    u8 dst[16] = {};
    CHECK(bc3_encode_block(src, dst) == Status::Ok);
    CHECK(bc3_decode_block(dst, out) == Status::Ok);
    std::vector<Rgba8> a, b;
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) { a.push_back(src[y][x]); b.push_back(out[y][x]); }
    CHECK(mean_error(a, b, true) < 22.0);
    CHECK(bc3_encode_block(src, nullptr) == Status::InvalidArgument);
    CHECK(bc3_decode_block(nullptr, out) == Status::InvalidArgument);
}

static void test_etc1_block()
{
    BlockPixels src{}, out{};
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x)
            src[y][x] = Rgba8{90, 140, 200, 255};
    u8 dst[8] = {};
    CHECK(etc1_encode_block(src, dst) == Status::Ok);
    CHECK(etc1_decode_block(dst, out) == Status::Ok);
    std::vector<Rgba8> a, b;
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) { a.push_back(src[y][x]); b.push_back(out[y][x]); }
    CHECK(mean_error(a, b, false) < 4.0);

    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) {
            u8 v = static_cast<u8>((y * 4 + x) * 17);
            src[y][x] = Rgba8{v, v, v, 255};
        }
    CHECK(etc1_encode_block(src, dst) == Status::Ok);
    CHECK(etc1_decode_block(dst, out) == Status::Ok);
    a.clear(); b.clear();
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) { a.push_back(src[y][x]); b.push_back(out[y][x]); }
    CHECK(mean_error(a, b, false) < 26.0);
    CHECK(etc1_encode_block(src, nullptr) == Status::InvalidArgument);
    CHECK(etc1_decode_block(nullptr, out) == Status::InvalidArgument);
}

static void test_roundtrip()
{
    const Format formats[9] = {Format::BC1,      Format::BC3,      Format::ETC1,
                               Format::BC2,      Format::ETC2_RGB8, Format::BC7,
                               Format::ASTC_4x4, Format::ASTC_5x5,   Format::ASTC_6x6};
    const std::size_t sizes[4][2] = {{4, 4}, {8, 8}, {7, 5}, {13, 9}};
    for (Format f : formats) {
        const bool astc = (f == Format::ASTC_4x4 || f == Format::ASTC_5x5 || f == Format::ASTC_6x6);
        const bool hq = (f == Format::BC7 || astc);
        for (const auto &sz : sizes) {
            std::size_t w = sz[0], h = sz[1];
            auto src = gradient(w, h);
            std::vector<u8> wire;
            CHECK(encode(f, ImageView{src.data(), w, h}, wire) == Status::Ok);
            CHECK(wire.size() == encoded_size(f, w, h));
            std::vector<Rgba8> dst;
            CHECK(decode(f, wire.data(), wire.size(), w, h, dst) == Status::Ok);
            CHECK(dst.size() == w * h);
            bool et = (f == Format::ETC1 || f == Format::ETC2_RGB8);
            bool al = (f == Format::BC3 || f == Format::BC2 || f == Format::BC7 || astc);
            CHECK(mean_error(src, dst, al) < (et ? 50.0 : (hq ? 15.0 : 26.0)));
            CHECK(decode(f, wire.data(), wire.size() - 1, w, h, dst) == Status::BadBlock);
        }
        auto chk = checker(8, 8);
        std::vector<u8> wire;
        CHECK(encode(f, ImageView{chk.data(), 8, 8}, wire) == Status::Ok);
        std::vector<Rgba8> dst;
        CHECK(decode(f, wire.data(), wire.size(), 8, 8, dst) == Status::Ok);
        CHECK(mean_error(chk, dst, f == Format::BC3 || f == Format::BC2 || hq) < 15.0);
        auto sol = solid(6, 6, Rgba8{44, 88, 176, 255});
        CHECK(encode(f, ImageView{sol.data(), 6, 6}, wire) == Status::Ok);
        CHECK(decode(f, wire.data(), wire.size(), 6, 6, dst) == Status::Ok);
        CHECK(mean_error(sol, dst, false) < 8.0);
    }
    auto one = solid(1, 1, Rgba8{200, 100, 50, 255});
    std::vector<u8> wire;
    CHECK(encode(Format::BC3, ImageView{one.data(), 1, 1}, wire) == Status::Ok);
    std::vector<Rgba8> dst;
    CHECK(decode(Format::BC3, wire.data(), wire.size(), 1, 1, dst) == Status::Ok);
    CHECK(mean_error(one, dst, true) < 4.0);
}

static void test_errors_and_override()
{
    std::vector<u8> wire;
    CHECK(encode(Format::BC1, ImageView{}, wire) == Status::InvalidArgument);
    CHECK(encode(Format::BC1, ImageView{nullptr, 4, 4}, wire) == Status::InvalidArgument);
    std::vector<Rgba8> bad_dst;
    CHECK(decode(Format::BC1, nullptr, 0, 4, 4, bad_dst) == Status::InvalidArgument);

    Registry reg;
    CHECK(reg.has(Format::BC1) && reg.has(Format::BC3) && reg.has(Format::ETC1) &&
          reg.has(Format::BC2) && reg.has(Format::ETC2_RGB8) && reg.has(Format::BC7) &&
          reg.has(Format::ASTC_4x4) && reg.has(Format::ASTC_5x5) && reg.has(Format::ASTC_6x6));
    BlockEncoder custom;
    custom.block_bytes = block_size(Format::BC1);
    int calls = 0;
    custom.encode = [&](const BlockPixels &, u8 *dst, std::size_t) {
        ++calls;
        for (int i = 0; i < 8; ++i) dst[i] = 0;
        return Status::Ok;
    };
    custom.decode = [&](const u8 *, std::size_t, BlockPixels &dst) {
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x) dst[y][x] = Rgba8{7, 7, 7, 255};
        return Status::Ok;
    };
    reg.register_format(Format::BC1, custom);
    auto src = solid(4, 4, Rgba8{255, 255, 255, 255});
    std::vector<Rgba8> dst;
    CHECK(reg.encode(Format::BC1, ImageView{src.data(), 4, 4}, wire) == Status::Ok);
    CHECK(calls == 1);
    CHECK(reg.decode(Format::BC1, wire.data(), wire.size(), 4, 4, dst) == Status::Ok);
    CHECK(dst[0] == Rgba8{7, 7, 7, 255});
    reg.reset_format(Format::BC1);
    CHECK(reg.encode(Format::BC1, ImageView{src.data(), 4, 4}, wire) == Status::Ok);
    CHECK(calls == 1);
    CHECK(reg.decode(Format::BC1, wire.data(), wire.size(), 4, 4, dst) == Status::Ok);
    CHECK(dst[0] == Rgba8{255, 255, 255, 255} || dst[0].r > 240);

    BlockEncoder bad;
    bad.block_bytes = 999;
    reg.register_format(Format::ETC1, bad);
    CHECK(!reg.has(Format::ETC1));
    CHECK(reg.encode(Format::ETC1, ImageView{src.data(), 4, 4}, wire) == Status::Unsupported);
    reg.reset_format(Format::ETC1);
    CHECK(reg.has(Format::ETC1));
}

int main()
{
    test_meta();
    test_bc1_block();
    test_bc3_block();
    test_etc1_block();
    test_bc2_and_etc2();
    test_bc7_block();
    test_astc_block();
    test_roundtrip();
    test_errors_and_override();
    std::printf("[texcodec-test] RESULT: %d passed, %d failed\n", g_total - g_failed, g_failed);
    return g_failed ? 1 : 0;
}
