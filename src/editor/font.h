#pragma once

#include "core/types.h"
#include "platform/font.h"

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace octa::editor {

struct UiFontDesc {
    f32 em_height = 10.0f;  // scale=1 时的逻辑行高（像素）
    std::string family;     // 空则用平台默认中文字体
};

struct UiGlyph {
    f32 u0 = 0.0f, v0 = 0.0f, u1 = 0.0f, v1 = 0.0f;
    f32 width = 0.0f, height = 0.0f;
    f32 offset_x = 0.0f, offset_y = 0.0f;
    f32 advance = 0.0f;
    bool valid = false;
};

// 可覆盖字形来源：默认平台字体光栅化，缺字回退内置 5x7 ASCII
class GlyphProvider {
public:
    virtual ~GlyphProvider() = default;
    virtual bool rasterize(u32 codepoint, u32 pixel_size, platform::GlyphBitmap &out) = 0;
    virtual platform::FontMetrics metrics(u32 pixel_size) const = 0;
    virtual std::string family() const { return {}; }
};

class PlatformGlyphProvider final : public GlyphProvider {
public:
    explicit PlatformGlyphProvider(const std::string &family = {});
    bool rasterize(u32 codepoint, u32 pixel_size, platform::GlyphBitmap &out) override;
    platform::FontMetrics metrics(u32 pixel_size) const override;
    std::string family() const override;

private:
    std::unique_ptr<platform::FontRasterizer> rasterizer_;
};

// 动态 Unicode 字形图集：按 (码点, 像素尺寸) 懒加载、缓存与自动扩容，不拥有 GPU 资源。
// 每个字形按最终绘制像素尺寸原生光栅化，绘制 1:1 无重采样。
// 图集头部保留两个固定单元：实心白块 (0,0)-(8,8)、四分之一圆角掩码 (8,0)-(40,32)。
class UiFont {
public:
    UiFont() = default;
    ~UiFont() = default;
    UiFont(const UiFont &) = delete;
    UiFont &operator=(const UiFont &) = delete;

    bool init(const UiFontDesc &desc = {}, std::unique_ptr<GlyphProvider> provider = nullptr);
    void shutdown();
    bool initialized() const { return initialized_; }
    void set_provider(std::unique_ptr<GlyphProvider> provider);

    const UiGlyph *glyph(u32 codepoint);
    const UiGlyph *glyph(u32 codepoint, u32 pixel_size);
    // scale 语义：scale=1 对应 em_height 像素；返回实际光栅化像素尺寸
    u32 pixel_size_for(f32 scale) const;
    f32 text_width(const char *text, f32 scale = 1.0f);
    f32 line_height() const { return line_height_; }
    f32 em_height() const { return em_height_; }
    u32 raster_pixel_size() const { return raster_px_; }
    const std::string &family() const { return family_; }

    const std::vector<u8> &atlas_pixels() const { return atlas_; }
    u32 atlas_width() const { return atlas_w_; }
    u32 atlas_height() const { return atlas_h_; }
    u32 atlas_version() const { return atlas_version_; }
    u32 glyph_count() const { return static_cast<u32>(cache_.size()); }
    // 供 UiDrawList::rect 使用：位于保留实心白块内部，线性过滤也不会采到边缘
    f32 white_u0() const { return 1.0f / static_cast<f32>(atlas_w_); }
    f32 white_v0() const { return 1.0f / static_cast<f32>(atlas_h_); }
    f32 white_u1() const { return 7.0f / static_cast<f32>(atlas_w_); }
    f32 white_v1() const { return 7.0f / static_cast<f32>(atlas_h_); }
    // 四分之一圆角掩码单元 UV：圆盘锚定在单元右下角（u1,v1 对应圆角内角）；未初始化返回 false
    bool mask_uv(f32 &u0, f32 &v0, f32 &u1, f32 &v1) const;

private:
    struct Cached {
        u32 x = 0, y = 0, w = 0, h = 0;
        UiGlyph g;
        std::vector<u8> alpha;
    };
    static u64 cache_key(u32 codepoint, u32 pixel_size)
    {
        return (static_cast<u64>(pixel_size) << 32) | static_cast<u64>(codepoint);
    }
    bool insert(u32 codepoint, u32 pixel_size, platform::GlyphBitmap bm);
    bool grow(u32 need_w, u32 need_h);
    bool repack();

    std::unique_ptr<GlyphProvider> provider_;
    std::unordered_map<u64, Cached> cache_;
    std::vector<u8> atlas_;
    u32 atlas_w_ = 256;
    u32 atlas_h_ = 256;
    u32 cursor_x_ = 41;
    u32 cursor_y_ = 1;
    u32 row_h_ = 0;
    u32 atlas_version_ = 0;
    u32 raster_px_ = 20;
    f32 em_height_ = 10.0f;
    f32 line_height_ = 10.0f;
    std::string family_;
    bool initialized_ = false;
};

}  // namespace octa::editor
