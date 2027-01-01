#pragma once

#include "core/types.h"
#include "editor/font.h"
#include "rhi/rhi.h"

#include <string>
#include <vector>

namespace octa::editor {

struct UiColor {
    f32 r = 1.0f, g = 1.0f, b = 1.0f, a = 1.0f;
};

struct UiRect {
    f32 x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
    bool contains(f32 px, f32 py) const
    {
        return px >= x && px <= x + w && py >= y && py <= y + h;
    }
    f32 right() const { return x + w; }
    f32 bottom() const { return y + h; }
};

inline UiRect ui_inset(const UiRect &r, f32 amount)
{
    return {r.x - amount, r.y - amount, r.w + amount * 2.0f, r.h + amount * 2.0f};
}

// 即时模式 2D 绘制列表：三角形列表；纯色用图集白块，文本按最终像素尺寸原生光栅化
struct UiDrawList {
    struct Vertex {
        f32 x, y, u, v, r, g, b, a;
    };
    std::vector<Vertex> vertices;
    u32 quad_count = 0;
    u32 glyph_count = 0;
    UiFont *font = nullptr;  // 空则使用内置 5x7 ASCII 字形

    void clear();
    void rect(f32 x, f32 y, f32 w, f32 h, const UiColor &c);
    void rect_outline(f32 x, f32 y, f32 w, f32 h, f32 thickness, const UiColor &c);
    void rounded_rect(f32 x, f32 y, f32 w, f32 h, f32 radius, const UiColor &c);
    void panel(const UiRect &r, const UiColor &fill, const UiColor &border, f32 border_px = 1.0f);
    void text(f32 x, f32 y, const char *text, const UiColor &c, f32 scale = 1.0f);
    f32 text_width(const char *text, f32 scale = 1.0f) const;
    u32 vertex_count() const { return static_cast<u32>(vertices.size()); }

private:
    void emit_quad(f32 x0, f32 y0, f32 x1, f32 y1,
                   f32 u0, f32 v0, f32 u1, f32 v1, const UiColor &c);
    void white_uv(f32 &u0, f32 &v0, f32 &u1, f32 &v1) const;
};

// 控件命中/点击状态（像素坐标，左上原点）
struct UiContext {
    f32 mouse_x = 0.0f;
    f32 mouse_y = 0.0f;
    bool mouse_down = false;
    bool mouse_pressed = false;
    u32 active_id = 0;
    u32 hot_id = 0;
    u32 clicked_id = 0;
    u32 click_count = 0;

    bool is_hovered(const UiRect &r) const { return r.contains(mouse_x, mouse_y); }
    bool click(u32 id, const UiRect &r);
};

constexpr u32 kUiAtlasWidth = 128;
constexpr u32 kUiAtlasHeight = 64;

// 生成 5x7 位图字体图集：16x8 个 8x8 单元（前 64 为 ASCII 32..95，第 64 个为实心白块）
void generate_ui_font_atlas(std::vector<u8> &pixels, u32 &width, u32 &height);
// 内置 5x7 ASCII 字形（小写折叠到大写），非 ASCII 返回 false
bool builtin_ascii_glyph(u32 codepoint, bool pixels[7][5]);

// 2D UI 批渲染器：动态顶点缓冲 + 像素正交映射 + 字体图集，输出到当前绑定 framebuffer
class UiRenderer {
public:
    UiRenderer() = default;
    ~UiRenderer() = default;
    UiRenderer(const UiRenderer &) = delete;
    UiRenderer &operator=(const UiRenderer &) = delete;

    bool init(rhi::Device &device);
    bool init(rhi::Device &device, const UiFontDesc &desc);
    void shutdown(rhi::Device &device);
    bool render(rhi::Device &device, const UiDrawList &draw, u32 fb_width, u32 fb_height);

    UiFont &font() { return font_; }
    const UiFont &font() const { return font_; }
    void bind_font(UiDrawList &draw);
    rhi::TextureHandle atlas_texture() const;
    const std::vector<u8> &atlas_pixels() const;
    bool initialized() const { return initialized_; }

private:
    bool sync_font_atlas(rhi::Device &device, const UiFont &font);

    rhi::PipelineHandle pipeline_ = kInvalidHandle;
    rhi::BufferHandle vbo_ = kInvalidHandle;
    rhi::TextureHandle atlas_ = kInvalidHandle;
    rhi::TextureHandle font_atlas_ = kInvalidHandle;
    u32 font_atlas_version_ = 0;
    const UiFont *bound_font_ = nullptr;
    u32 font_atlas_w_ = 0;
    u32 font_atlas_h_ = 0;
    u32 vbo_capacity_ = 0;
    std::vector<u8> atlas_pixels_;
    UiFont font_;
    bool initialized_ = false;
};

}  // namespace octa::editor
