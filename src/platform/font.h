#pragma once

#include "core/types.h"

#include <memory>
#include <string>
#include <vector>

namespace octa::platform {

// 灰度字形位图：左上角原点，alpha 为 0..255 覆盖率
struct GlyphBitmap {
    u32 width = 0;
    u32 height = 0;
    i32 offset_x = 0;  // 相对笔位左上角的水平偏移
    i32 offset_y = 0;  // 相对行顶部的垂直偏移
    i32 advance = 0;   // 水平步进
    std::vector<u8> alpha;
};

struct FontMetrics {
    u32 line_height = 0;
    i32 ascender = 0;
    i32 descender = 0;
};

class FontRasterizer {
public:
    virtual ~FontRasterizer() = default;
    virtual bool rasterize(u32 codepoint, u32 pixel_size, GlyphBitmap &out) = 0;
    virtual FontMetrics metrics(u32 pixel_size) const = 0;
    virtual const std::string &family() const = 0;
};

// family 为空时自动探测支持中文的系统字体；不支持或不可用时返回空指针
std::unique_ptr<FontRasterizer> create_font_rasterizer(const std::string &family = {});

}  // namespace octa::platform
