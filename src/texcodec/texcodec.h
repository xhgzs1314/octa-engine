#pragma once

#include "core/types.h"

#include <array>
#include <cstddef>
#include <functional>
#include <vector>

namespace octa::texcodec {

enum class Format : u8 {
    BC1 = 0,
    BC3 = 1,
    ETC1 = 2,
    BC2 = 3,
    ETC2_RGB8 = 4,
    BC7 = 5,
    ASTC_4x4 = 6,
    ASTC_5x5 = 7,
    ASTC_6x6 = 8
};
constexpr std::size_t kFormatCount = 9;
enum class Status : u8 { Ok, InvalidArgument, TooLarge, Unsupported, BadBlock };

const char *format_name(Format f);
const char *status_name(Status s);
std::size_t block_size(Format f);
// 块像素尺寸（像素存到图像的步长）：BC/ETC/BC7/ASTC_4x4 为 4x4，ASTC_5x5 为 5x5，ASTC_6x6 为 6x6
u32 format_block_width(Format f);
u32 format_block_height(Format f);
std::size_t encoded_size(Format f, std::size_t w, std::size_t h);
bool has_alpha(Format f);

struct Rgba8 {
    u8 r = 0, g = 0, b = 0, a = 255;
    bool operator==(const Rgba8 &o) const
    {
        return r == o.r && g == o.g && b == o.b && a == o.a;
    }
    bool operator!=(const Rgba8 &o) const { return !(*this == o); }
};

using BlockPixels = std::array<std::array<Rgba8, 4>, 4>;

struct ImageView {
    const Rgba8 *pixels = nullptr;
    std::size_t width = 0;
    std::size_t height = 0;
    Rgba8 at(std::size_t x, std::size_t y) const;
};

struct BlockEncoder {
    std::function<Status(const BlockPixels &, u8 *, std::size_t)> encode;
    std::function<Status(const u8 *, std::size_t, BlockPixels &)> decode;
    // 非 4x4 块（如 ASTC_5x5/6x6）的通用块接口；block 为 block_w*block_h 行主序
    std::function<Status(const Rgba8 *, u32, u32, u8 *, std::size_t)> encode_rect;
    std::function<Status(const u8 *, std::size_t, u32, u32, Rgba8 *)> decode_rect;
    u32 block_w = 4;
    u32 block_h = 4;
    std::size_t block_bytes = 0;
};

class Registry {
public:
    Registry();

    void register_format(Format f, const BlockEncoder &enc);
    void reset_format(Format f);
    bool has(Format f) const;
    const BlockEncoder &encoder(Format f) const;

    Status encode(Format f, const ImageView &img, std::vector<u8> &out) const;
    Status decode(Format f, const u8 *data, std::size_t len,
                  std::size_t w, std::size_t h, std::vector<Rgba8> &out) const;

private:
    std::array<BlockEncoder, kFormatCount> encoders_;
};

Status bc1_encode_block(const BlockPixels &src, u8 dst[8], bool allow_1bit_alpha = false);
Status bc1_decode_block(const u8 src[8], BlockPixels &dst, bool has_1bit_alpha = false);
Status bc3_encode_block(const BlockPixels &src, u8 dst[16]);
Status bc3_decode_block(const u8 src[16], BlockPixels &dst);
Status etc1_encode_block(const BlockPixels &src, u8 dst[8]);
Status etc1_decode_block(const u8 src[8], BlockPixels &dst);
Status bc2_encode_block(const BlockPixels &src, u8 dst[16]);
Status bc2_decode_block(const u8 src[16], BlockPixels &dst);
// ETC2_RGB8 对 ETC1 块向后兼容（规范保证），直接复用 ETC1 编解码
Status etc2_rgb8_encode_block(const BlockPixels &src, u8 dst[8]);
Status etc2_rgb8_decode_block(const u8 src[8], BlockPixels &dst);
Status bc7_encode_block(const BlockPixels &src, u8 dst[16]);
Status bc7_decode_block(const u8 src[16], BlockPixels &dst);
Status astc4x4_encode_block(const BlockPixels &src, u8 dst[16]);
Status astc4x4_decode_block(const u8 src[16], BlockPixels &dst);
// 通用 ASTC LDR 块编解码：block_w/block_h ∈ [4,6]（4x4/5x5/6x6）
Status astc_encode_block(u32 block_w, u32 block_h, const Rgba8 *src_rgba, u8 dst[16]);
Status astc_decode_block(u32 block_w, u32 block_h, const u8 src[16], Rgba8 *dst_rgba);

Status encode(Format f, const ImageView &img, std::vector<u8> &out);
Status decode(Format f, const u8 *data, std::size_t len,
              std::size_t w, std::size_t h, std::vector<Rgba8> &out);

}  // namespace octa::texcodec
