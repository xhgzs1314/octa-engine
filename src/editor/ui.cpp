#include "editor/ui.h"
#include "editor/font.h"

#include "core/log.h"
#include "core/utf8.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace octa::editor {

namespace {

// 5x7 位图字体（ASCII 32..95，共 64 个字形；'#' 为点亮像素）
const char *const kGlyphRows[64][7] = {
    // 32 space
    {".....", ".....", ".....", ".....", ".....", ".....", "....."},
    // 33 !
    {"..#..", "..#..", "..#..", "..#..", "..#..", ".....", "..#.."},
    // 34 "
    {".#.#.", ".#.#.", ".....", ".....", ".....", ".....", "....."},
    // 35 #
    {".#.#.", ".#.#.", "#####", ".#.#.", "#####", ".#.#.", ".#.#."},
    // 36 $
    {"..#..", ".####", "#.#..", ".###.", "..#.#", "####.", "..#.."},
    // 37 %
    {"##..#", "##..#", "...#.", "..#..", ".#...", "#..##", "#..##"},
    // 38 &
    {".##..", "#..#.", "#.#..", ".#...", "#.#.#", "#..#.", ".##.#"},
    // 39 '
    {"..#..", "..#..", ".....", ".....", ".....", ".....", "....."},
    // 40 (
    {"...#.", "..#..", ".#...", ".#...", ".#...", "..#..", "...#."},
    // 41 )
    {".#...", "..#..", "...#.", "...#.", "...#.", "..#..", ".#..."},
    // 42 *
    {".....", "..#..", "#.#.#", ".###.", "#.#.#", "..#..", "....."},
    // 43 +
    {".....", "..#..", "..#..", "#####", "..#..", "..#..", "....."},
    // 44 ,
    {".....", ".....", ".....", ".....", "..#..", "..#..", ".#..."},
    // 45 -
    {".....", ".....", ".....", "#####", ".....", ".....", "....."},
    // 46 .
    {".....", ".....", ".....", ".....", ".....", "..#..", "..#.."},
    // 47 /
    {"....#", "...#.", "...#.", "..#..", ".#...", ".#...", "#...."},
    // 48 0
    {".###.", "#...#", "#..##", "#.#.#", "##..#", "#...#", ".###."},
    // 49 1
    {"..#..", ".##..", "..#..", "..#..", "..#..", "..#..", ".###."},
    // 50 2
    {".###.", "#...#", "....#", "...#.", "..#..", ".#...", "#####"},
    // 51 3
    {"#####", "...#.", "..#..", "...#.", "....#", "#...#", ".###."},
    // 52 4
    {"...#.", "..##.", ".#.#.", "#..#.", "#####", "...#.", "...#."},
    // 53 5
    {"#####", "#....", "####.", "....#", "....#", "#...#", ".###."},
    // 54 6
    {"..##.", ".#...", "#....", "####.", "#...#", "#...#", ".###."},
    // 55 7
    {"#####", "....#", "...#.", "..#..", ".#...", ".#...", ".#..."},
    // 56 8
    {".###.", "#...#", "#...#", ".###.", "#...#", "#...#", ".###."},
    // 57 9
    {".###.", "#...#", "#...#", ".####", "....#", "...#.", ".##.."},
    // 58 :
    {".....", "..#..", "..#..", ".....", "..#..", "..#..", "....."},
    // 59 ;
    {".....", "..#..", "..#..", ".....", "..#..", "..#..", ".#..."},
    // 60 <
    {"...#.", "..#..", ".#...", "#....", ".#...", "..#..", "...#."},
    // 61 =
    {".....", ".....", "#####", ".....", "#####", ".....", "....."},
    // 62 >
    {".#...", "..#..", "...#.", "....#", "...#.", "..#..", ".#..."},
    // 63 ?
    {".###.", "#...#", "....#", "...#.", "..#..", ".....", "..#.."},
    // 64 @
    {".###.", "#...#", "....#", ".##.#", "#.#.#", "#.#.#", ".###."},
    // 65 A
    {"..#..", ".#.#.", "#...#", "#...#", "#####", "#...#", "#...#"},
    // 66 B
    {"####.", "#...#", "#...#", "####.", "#...#", "#...#", "####."},
    // 67 C
    {".###.", "#...#", "#....", "#....", "#....", "#...#", ".###."},
    // 68 D
    {"####.", "#...#", "#...#", "#...#", "#...#", "#...#", "####."},
    // 69 E
    {"#####", "#....", "#....", "####.", "#....", "#....", "#####"},
    // 70 F
    {"#####", "#....", "#....", "####.", "#....", "#....", "#...."},
    // 71 G
    {".###.", "#...#", "#....", "#.###", "#...#", "#...#", ".###."},
    // 72 H
    {"#...#", "#...#", "#...#", "#####", "#...#", "#...#", "#...#"},
    // 73 I
    {".###.", "..#..", "..#..", "..#..", "..#..", "..#..", ".###."},
    // 74 J
    {"..###", "...#.", "...#.", "...#.", "#..#.", "#..#.", ".##.."},
    // 75 K
    {"#...#", "#..#.", "#.#..", "##...", "#.#..", "#..#.", "#...#"},
    // 76 L
    {"#....", "#....", "#....", "#....", "#....", "#....", "#####"},
    // 77 M
    {"#...#", "##.##", "#.#.#", "#.#.#", "#...#", "#...#", "#...#"},
    // 78 N
    {"#...#", "##..#", "#.#.#", "#..##", "#...#", "#...#", "#...#"},
    // 79 O
    {".###.", "#...#", "#...#", "#...#", "#...#", "#...#", ".###."},
    // 80 P
    {"####.", "#...#", "#...#", "####.", "#....", "#....", "#...."},
    // 81 Q
    {".###.", "#...#", "#...#", "#...#", "#.#.#", "#..#.", ".##.#"},
    // 82 R
    {"####.", "#...#", "#...#", "####.", "#.#..", "#..#.", "#...#"},
    // 83 S
    {".####", "#....", "#....", ".###.", "....#", "....#", "####."},
    // 84 T
    {"#####", "..#..", "..#..", "..#..", "..#..", "..#..", "..#.."},
    // 85 U
    {"#...#", "#...#", "#...#", "#...#", "#...#", "#...#", ".###."},
    // 86 V
    {"#...#", "#...#", "#...#", "#...#", "#...#", ".#.#.", "..#.."},
    // 87 W
    {"#...#", "#...#", "#...#", "#.#.#", "#.#.#", "##.##", "#...#"},
    // 88 X
    {"#...#", "#...#", ".#.#.", "..#..", ".#.#.", "#...#", "#...#"},
    // 89 Y
    {"#...#", "#...#", ".#.#.", "..#..", "..#..", "..#..", "..#.."},
    // 90 Z
    {"#####", "....#", "...#.", "..#..", ".#...", "#....", "#####"},
    // 91 [
    {".##..", ".#...", ".#...", ".#...", ".#...", ".#...", ".##.."},
    // 92 backslash
    {"#....", ".#...", ".#...", "..#..", "...#.", "...#.", "....#"},
    // 93 ]
    {".##..", "...#.", "...#.", "...#.", "...#.", "...#.", ".##.."},
    // 94 ^
    {"..#..", ".#.#.", "#...#", ".....", ".....", ".....", "....."},
    // 95 _
    {".....", ".....", ".....", ".....", ".....", ".....", "#####"},
};

u32 glyph_index(char ch)
{
    unsigned char c = static_cast<unsigned char>(ch);
    if (c >= 'a' && c <= 'z') c = static_cast<unsigned char>(c - 'a' + 'A');
    if (c < 32 || c > 95) return 0;  // 空格
    return static_cast<u32>(c - 32);
}

rhi::PipelineHandle make_ui_pipeline(rhi::Device &device, const rhi::VertexAttribute *attrs,
                                     u32 attr_count, u32 stride, const char *vs, const char *fs)
{
    rhi::ShaderDesc vsd{};
    vsd.stage = rhi::ShaderStage::Vertex;
    vsd.source = vs;
    rhi::ShaderDesc fsd{};
    fsd.stage = rhi::ShaderStage::Fragment;
    fsd.source = fs;
    const rhi::ShaderHandle vsh = device.create_shader(vsd);
    const rhi::ShaderHandle fsh = device.create_shader(fsd);
    rhi::PipelineHandle p = kInvalidHandle;
    if (vsh != kInvalidHandle && fsh != kInvalidHandle) {
        rhi::PipelineDesc pd{};
        pd.vertex_shader = vsh;
        pd.fragment_shader = fsh;
        pd.attributes = attrs;
        pd.attribute_count = attr_count;
        pd.stride_bytes = stride;
        pd.depth_test = false;
        pd.depth_write = false;
        pd.cull_back = false;
        pd.blend = true;
        p = device.create_pipeline(pd);
    }
    if (vsh != kInvalidHandle) device.destroy_shader(vsh);
    if (fsh != kInvalidHandle) device.destroy_shader(fsh);
    return p;
}

}  // namespace

bool builtin_ascii_glyph(u32 codepoint, bool pixels[7][5])
{
    if (codepoint >= 'a' && codepoint <= 'z') codepoint -= 'a' - 'A';
    if (codepoint < 32 || codepoint > 95) return false;
    const u32 idx = codepoint - 32;
    for (u32 r = 0; r < 7; ++r) {
        for (u32 c = 0; c < 5; ++c) {
            pixels[r][c] = kGlyphRows[idx][r][c] == '#';
        }
    }
    return true;
}

bool UiContext::click(u32 id, const UiRect &r)
{
    if (!is_hovered(r)) return false;
    hot_id = id;
    if (!mouse_pressed) return false;
    active_id = id;
    clicked_id = id;
    ++click_count;
    return true;
}

void UiDrawList::clear()
{
    vertices.clear();
    quad_count = 0;
    glyph_count = 0;
}

void UiDrawList::emit_quad(f32 x0, f32 y0, f32 x1, f32 y1,
                           f32 u0, f32 v0, f32 u1, f32 v1, const UiColor &c)
{
    const Vertex a{x0, y0, u0, v0, c.r, c.g, c.b, c.a};
    const Vertex b{x1, y0, u1, v0, c.r, c.g, c.b, c.a};
    const Vertex d{x1, y1, u1, v1, c.r, c.g, c.b, c.a};
    const Vertex e{x0, y1, u0, v1, c.r, c.g, c.b, c.a};
    vertices.push_back(a);
    vertices.push_back(b);
    vertices.push_back(d);
    vertices.push_back(a);
    vertices.push_back(d);
    vertices.push_back(e);
    ++quad_count;
}

void UiDrawList::white_uv(f32 &u0, f32 &v0, f32 &u1, f32 &v1) const
{
    // 实心白块：内置图集单元 64（col 0, row 4），动态图集保留左上角白块
    if (font && font->initialized()) {
        u0 = font->white_u0();
        v0 = font->white_v0();
        u1 = font->white_u1();
        v1 = font->white_v1();
    } else {
        u0 = 0.0f;
        v0 = (4.0f * 8.0f) / static_cast<f32>(kUiAtlasHeight);
        u1 = 8.0f / static_cast<f32>(kUiAtlasWidth);
        v1 = (5.0f * 8.0f) / static_cast<f32>(kUiAtlasHeight);
    }
}

void UiDrawList::rect(f32 x, f32 y, f32 w, f32 h, const UiColor &c)
{
    // 像素对齐：消除分数坐标采样带来的边缝与模糊
    const f32 x0 = std::floor(x + 0.5f);
    const f32 y0 = std::floor(y + 0.5f);
    const f32 x1 = std::floor(x + w + 0.5f);
    const f32 y1 = std::floor(y + h + 0.5f);
    if (x1 <= x0 || y1 <= y0) return;
    f32 u0, v0, u1, v1;
    white_uv(u0, v0, u1, v1);
    emit_quad(x0, y0, x1, y1, u0, v0, u1, v1, c);
}

void UiDrawList::rect_outline(f32 x, f32 y, f32 w, f32 h, f32 thickness, const UiColor &c)
{
    const f32 t = std::max(thickness, 0.5f);
    if (w <= 0.0f || h <= 0.0f) return;
    rect(x, y, w, t, c);
    rect(x, y + h - t, w, t, c);
    rect(x, y + t, t, std::max(0.0f, h - t * 2.0f), c);
    rect(x + w - t, y + t, t, std::max(0.0f, h - t * 2.0f), c);
}

void UiDrawList::rounded_rect(f32 x, f32 y, f32 w, f32 h, f32 radius, const UiColor &c)
{
    if (w <= 0.0f || h <= 0.0f) return;
    // 圆角掩码单元：圆盘锚定在单元右下角（u1,v1 为内角）
    f32 mu0, mv0, mu1, mv1;
    f32 mask_px;
    if (font && font->initialized() && font->mask_uv(mu0, mv0, mu1, mv1)) {
        mask_px = 32.0f;
    } else {
        mu0 = 96.0f / static_cast<f32>(kUiAtlasWidth);
        mv0 = 32.0f / static_cast<f32>(kUiAtlasHeight);
        mu1 = 112.0f / static_cast<f32>(kUiAtlasWidth);
        mv1 = 48.0f / static_cast<f32>(kUiAtlasHeight);
        mask_px = 16.0f;
    }
    const f32 x0 = std::floor(x + 0.5f);
    const f32 y0 = std::floor(y + 0.5f);
    const f32 x1 = std::floor(x + w + 0.5f);
    const f32 y1 = std::floor(y + h + 0.5f);
    f32 r = std::min(radius, mask_px);
    r = std::min(r, std::min(x1 - x0, y1 - y0) * 0.5f);
    if (r < 1.0f) {
        rect(x, y, w, h, c);
        return;
    }
    f32 wu0, wv0, wu1, wv1;
    white_uv(wu0, wv0, wu1, wv1);
    const f32 xi0 = x0 + r, yi0 = y0 + r, xi1 = x1 - r, yi1 = y1 - r;
    // 中心 + 四边
    emit_quad(xi0, yi0, xi1, yi1, wu0, wv0, wu1, wv1, c);
    emit_quad(xi0, y0, xi1, yi0, wu0, wv0, wu1, wv1, c);
    emit_quad(xi0, yi1, xi1, y1, wu0, wv0, wu1, wv1, c);
    emit_quad(x0, yi0, xi0, yi1, wu0, wv0, wu1, wv1, c);
    emit_quad(xi1, yi0, x1, yi1, wu0, wv0, wu1, wv1, c);
    // 四角（按内角对 (u1,v1) 翻转 UV）
    emit_quad(x0, y0, xi0, yi0, mu0, mv0, mu1, mv1, c);        // 左上
    emit_quad(xi1, y0, x1, yi0, mu1, mv0, mu0, mv1, c);        // 右上
    emit_quad(x0, yi1, xi0, y1, mu0, mv1, mu1, mv0, c);        // 左下
    emit_quad(xi1, yi1, x1, y1, mu1, mv1, mu0, mv0, c);        // 右下
}

void UiDrawList::panel(const UiRect &r, const UiColor &fill, const UiColor &border, f32 border_px)
{
    rect(r.x, r.y, r.w, r.h, fill);
    const f32 b = std::max(border_px, 0.0f);
    if (b <= 0.0f) return;
    rect(r.x, r.y, r.w, b, border);                       // top
    rect(r.x, r.y + r.h - b, r.w, b, border);             // bottom
    rect(r.x, r.y, b, r.h, border);                       // left
    rect(r.x + r.w - b, r.y, b, r.h, border);             // right
}

void UiDrawList::text(f32 x, f32 y, const char *text, const UiColor &c, f32 scale)
{
    if (!text || scale <= 0.0f) return;
    if (font && font->initialized()) {
        // 按最终绘制尺寸原生光栅化，1:1 绘制 + 整数对位，无重采样模糊
        const u32 px = font->pixel_size_for(scale);
        f32 pen_x = x;
        for (const char *p = text; *p;) {
            const u32 cp = utf8_decode(p);
            const UiGlyph *g = font->glyph(cp, px);
            if (!g) continue;
            const f32 gx = std::floor(pen_x + g->offset_x + 0.5f);
            const f32 gy = std::floor(y + g->offset_y + 0.5f);
            emit_quad(gx, gy, gx + g->width, gy + g->height,
                      g->u0, g->v0, g->u1, g->v1, c);
            ++glyph_count;
            pen_x += g->advance;
        }
        return;
    }
    const f32 gw = 5.0f * scale;
    const f32 gh = 7.0f * scale;
    const f32 advance = 6.0f * scale;
    f32 pen_x = x;
    for (const char *p = text; *p; ++p) {
        const u32 idx = glyph_index(*p);
        const u32 col = idx % 16u;
        const u32 row = idx / 16u;
        // 字形绘制在 8x8 单元内 (1,1) 起的 5x7 区域
        const f32 u0 = (static_cast<f32>(col) * 8.0f + 1.0f) / static_cast<f32>(kUiAtlasWidth);
        const f32 v0 = (static_cast<f32>(row) * 8.0f + 1.0f) / static_cast<f32>(kUiAtlasHeight);
        const f32 u1 = (static_cast<f32>(col) * 8.0f + 6.0f) / static_cast<f32>(kUiAtlasWidth);
        const f32 v1 = (static_cast<f32>(row) * 8.0f + 8.0f) / static_cast<f32>(kUiAtlasHeight);
        const f32 gx = std::floor(pen_x + 0.5f);
        const f32 gy = std::floor(y + 0.5f);
        emit_quad(gx, gy, gx + gw, gy + gh, u0, v0, u1, v1, c);
        ++glyph_count;
        pen_x += advance;
    }
}

f32 UiDrawList::text_width(const char *text, f32 scale) const
{
    if (!text || scale <= 0.0f) return 0.0f;
    if (font && font->initialized()) return font->text_width(text, scale);
    return static_cast<f32>(utf8_codepoint_count(text)) * 6.0f * scale;
}

void generate_ui_font_atlas(std::vector<u8> &pixels, u32 &width, u32 &height)
{
    width = kUiAtlasWidth;
    height = kUiAtlasHeight;
    pixels.assign(static_cast<std::size_t>(width) * height * 4, 0);
    auto put = [&](u32 x, u32 y) {
        if (x >= width || y >= height) return;
        u8 *p = &pixels[(static_cast<std::size_t>(y) * width + x) * 4];
        p[0] = 255;
        p[1] = 255;
        p[2] = 255;
        p[3] = 255;
    };
    for (u32 g = 0; g < 64; ++g) {
        const u32 col = g % 16u;
        const u32 row = g / 16u;
        for (u32 r = 0; r < 7; ++r) {
            for (u32 c = 0; c < 5; ++c) {
                if (kGlyphRows[g][r][c] == '#') put(col * 8 + 1 + c, row * 8 + 1 + r);
            }
        }
    }
    // 实心白块单元 64（col 0, row 4）
    for (u32 y = 0; y < 8; ++y) {
        for (u32 x = 0; x < 8; ++x) put(x, 4 * 8 + y);
    }
    // 四分之一圆角掩码 (96,32)-(112,48)：圆盘锚定单元右下角，1px 平滑边缘
    const f32 mcx = 112.0f, mcy = 48.0f, mr = 16.0f;
    for (u32 y = 32; y < 48; ++y) {
        for (u32 x = 96; x < 112; ++x) {
            const f32 dx = static_cast<f32>(x) + 0.5f - mcx;
            const f32 dy = static_cast<f32>(y) + 0.5f - mcy;
            const f32 d = std::sqrt(dx * dx + dy * dy);
            const f32 a = std::max(0.0f, std::min(1.0f, mr + 0.5f - d));
            if (a <= 0.0f) continue;
            u8 *p = &pixels[(static_cast<std::size_t>(y) * width + x) * 4];
            p[0] = 255;
            p[1] = 255;
            p[2] = 255;
            p[3] = static_cast<u8>(a * 255.0f + 0.5f);
        }
    }
}

bool UiRenderer::init(rhi::Device &device)
{
    return init(device, UiFontDesc{});
}

bool UiRenderer::init(rhi::Device &device, const UiFontDesc &desc)
{
    shutdown(device);
    const rhi::VertexAttribute attrs[3] = {
        {0, 2, 0, rhi::VertexAttribType::Float, 0},
        {1, 2, 8, rhi::VertexAttribType::Float, 0},
        {2, 4, 16, rhi::VertexAttribType::Float, 0},
    };
    const char *vs = R"GLSL(
#version 330 core
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUV;
layout(location = 2) in vec4 aColor;
uniform float uViewportW;
uniform float uViewportH;
out vec2 vUV;
out vec4 vColor;
void main()
{
    vec2 ndc = vec2(aPos.x / uViewportW * 2.0 - 1.0, 1.0 - aPos.y / uViewportH * 2.0);
    vUV = aUV;
    vColor = aColor;
    gl_Position = vec4(ndc, 0.0, 1.0);
}
)GLSL";
    const char *fs = R"GLSL(
#version 330 core
in vec2 vUV;
in vec4 vColor;
uniform sampler2D uAtlas;
out vec4 FragColor;
void main()
{
    vec4 t = texture(uAtlas, vUV);
    FragColor = vec4(vColor.rgb, vColor.a) * t;
}
)GLSL";
    pipeline_ = make_ui_pipeline(device, attrs, 3, sizeof(UiDrawList::Vertex), vs, fs);
    if (pipeline_ == kInvalidHandle) {
        log(LogLevel::Error, "ui: failed to create overlay pipeline");
        shutdown(device);
        return false;
    }
    u32 aw = 0, ah = 0;
    generate_ui_font_atlas(atlas_pixels_, aw, ah);
    rhi::TextureDesc td{};
    td.width = aw;
    td.height = ah;
    td.format = rhi::TextureFormat::RGBA8;
    td.min_filter = rhi::TextureFilter::Nearest;
    td.mag_filter = rhi::TextureFilter::Nearest;
    td.wrap_u = rhi::TextureWrap::ClampToEdge;
    td.wrap_v = rhi::TextureWrap::ClampToEdge;
    td.data = atlas_pixels_.data();
    atlas_ = device.create_texture(td);
    if (atlas_ == kInvalidHandle) {
        log(LogLevel::Error, "ui: failed to create font atlas texture");
        shutdown(device);
        return false;
    }
    font_.init(desc);
    if (!sync_font_atlas(device, font_)) {
        shutdown(device);
        return false;
    }
    // 预分配 64KB 动态顶点缓冲
    vbo_capacity_ = 64u * 1024u;
    rhi::BufferDesc bd{};
    bd.type = rhi::BufferType::Vertex;
    bd.usage = rhi::BufferUsage::Dynamic;
    bd.size_bytes = vbo_capacity_;
    vbo_ = device.create_buffer(bd, nullptr);
    if (vbo_ == kInvalidHandle) {
        log(LogLevel::Error, "ui: failed to create dynamic vertex buffer");
        shutdown(device);
        return false;
    }
    initialized_ = true;
    return true;
}

void UiRenderer::shutdown(rhi::Device &device)
{
    if (vbo_ != kInvalidHandle) {
        device.destroy_buffer(vbo_);
        vbo_ = kInvalidHandle;
    }
    if (font_atlas_ != kInvalidHandle) {
        device.destroy_texture(font_atlas_);
        font_atlas_ = kInvalidHandle;
    }
    if (atlas_ != kInvalidHandle) {
        device.destroy_texture(atlas_);
        atlas_ = kInvalidHandle;
    }
    if (pipeline_ != kInvalidHandle) {
        device.destroy_pipeline(pipeline_);
        pipeline_ = kInvalidHandle;
    }
    font_.shutdown();
    bound_font_ = nullptr;
    font_atlas_version_ = 0;
    font_atlas_w_ = 0;
    font_atlas_h_ = 0;
    vbo_capacity_ = 0;
    initialized_ = false;
}

bool UiRenderer::sync_font_atlas(rhi::Device &device, const UiFont &font)
{
    if (!font.initialized() || font.atlas_pixels().empty()) return false;
    if (font_atlas_ != kInvalidHandle && bound_font_ == &font &&
        font_atlas_version_ == font.atlas_version() &&
        font_atlas_w_ == font.atlas_width() && font_atlas_h_ == font.atlas_height()) {
        return true;
    }
    rhi::TextureDesc td{};
    td.width = font.atlas_width();
    td.height = font.atlas_height();
    td.format = rhi::TextureFormat::RGBA8;
    td.min_filter = rhi::TextureFilter::Linear;
    td.mag_filter = rhi::TextureFilter::Linear;
    td.wrap_u = rhi::TextureWrap::ClampToEdge;
    td.wrap_v = rhi::TextureWrap::ClampToEdge;
    td.data = font.atlas_pixels().data();
    const rhi::TextureHandle tex = device.create_texture(td);
    if (tex == kInvalidHandle) {
        log(LogLevel::Error, "ui: failed to create unicode font atlas texture");
        return false;
    }
    if (font_atlas_ != kInvalidHandle) device.destroy_texture(font_atlas_);
    font_atlas_ = tex;
    bound_font_ = &font;
    font_atlas_version_ = font.atlas_version();
    font_atlas_w_ = td.width;
    font_atlas_h_ = td.height;
    return true;
}

void UiRenderer::bind_font(UiDrawList &draw)
{
    draw.font = initialized_ && font_.initialized() ? &font_ : nullptr;
}

rhi::TextureHandle UiRenderer::atlas_texture() const
{
    return font_atlas_ != kInvalidHandle ? font_atlas_ : atlas_;
}

const std::vector<u8> &UiRenderer::atlas_pixels() const
{
    return font_.initialized() ? font_.atlas_pixels() : atlas_pixels_;
}

bool UiRenderer::render(rhi::Device &device, const UiDrawList &draw, u32 fb_width, u32 fb_height)
{
    if (!initialized_ || fb_width == 0 || fb_height == 0) return false;
    if (draw.vertices.empty()) return true;
    rhi::TextureHandle tex = atlas_;
    if (draw.font && draw.font->initialized()) {
        if (!sync_font_atlas(device, *draw.font)) return false;
        tex = font_atlas_;
    }
    const u32 need = static_cast<u32>(draw.vertices.size() * sizeof(UiDrawList::Vertex));
    if (need > vbo_capacity_) {
        rhi::BufferDesc bd{};
        bd.type = rhi::BufferType::Vertex;
        bd.usage = rhi::BufferUsage::Dynamic;
        bd.size_bytes = need + need / 2;
        const rhi::BufferHandle new_vbo = device.create_buffer(bd, nullptr);
        if (new_vbo == kInvalidHandle) {
            log(LogLevel::Error, "ui: failed to grow dynamic vertex buffer (%u bytes)", need);
            return false;
        }
        if (vbo_ != kInvalidHandle) device.destroy_buffer(vbo_);
        vbo_ = new_vbo;
        vbo_capacity_ = bd.size_bytes;
    }
    if (!device.update_buffer(vbo_, draw.vertices.data(), need, 0)) return false;
    device.set_viewport(0, 0, fb_width, fb_height);
    device.bind_pipeline(pipeline_);
    device.bind_vertex_buffer(vbo_);
    device.bind_sampler(0, kInvalidHandle);
    device.bind_texture(0, tex);
    device.set_uniform_f32(pipeline_, "uViewportW", static_cast<f32>(fb_width));
    device.set_uniform_f32(pipeline_, "uViewportH", static_cast<f32>(fb_height));
    device.set_uniform_i32(pipeline_, "uAtlas", 0);
    device.draw(rhi::PrimitiveType::Triangles, draw.vertex_count());
    device.bind_texture(0, kInvalidHandle);
    return true;
}

}  // namespace octa::editor
