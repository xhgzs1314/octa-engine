#include "editor/font.h"
#include "editor/ui.h"

#include "core/utf8.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace octa::editor {

PlatformGlyphProvider::PlatformGlyphProvider(const std::string &family)
    : rasterizer_(platform::create_font_rasterizer(family))
{
}

bool PlatformGlyphProvider::rasterize(u32 cp, u32 pixel_size, platform::GlyphBitmap &out)
{
    return rasterizer_ && rasterizer_->rasterize(cp, pixel_size, out);
}

platform::FontMetrics PlatformGlyphProvider::metrics(u32 pixel_size) const
{
    return rasterizer_ ? rasterizer_->metrics(pixel_size) : platform::FontMetrics{};
}

std::string PlatformGlyphProvider::family() const
{
    return rasterizer_ ? rasterizer_->family() : std::string{};
}

namespace {

// 图集头部固定单元：实心白块 (0,0)-(8,8) 与四分之一圆角掩码 (8,0)-(40,32)
constexpr u32 kMaskX = 8, kMaskY = 0, kMaskW = 32, kMaskH = 32;
constexpr u32 kCursorStartX = 41, kCursorStartY = 1;

void stamp_fixed_cells(std::vector<u8> &atlas, u32 w, u32 h)
{
    std::fill(atlas.begin(), atlas.end(), static_cast<u8>(0));
    for (u32 y = 0; y < 8; ++y) {
        for (u32 x = 0; x < 8; ++x) {
            const std::size_t i = (static_cast<std::size_t>(y) * w + x) * 4;
            atlas[i] = 255;
            atlas[i + 1] = 255;
            atlas[i + 2] = 255;
            atlas[i + 3] = 255;
        }
    }
    // 圆盘锚定在掩码单元右下角，1px 平滑边缘供线性过滤
    const f32 cx = static_cast<f32>(kMaskX + kMaskW);
    const f32 cy = static_cast<f32>(kMaskY + kMaskH);
    const f32 r = static_cast<f32>(kMaskW);
    for (u32 y = kMaskY; y < kMaskY + kMaskH; ++y) {
        for (u32 x = kMaskX; x < kMaskX + kMaskW; ++x) {
            const f32 dx = static_cast<f32>(x) + 0.5f - cx;
            const f32 dy = static_cast<f32>(y) + 0.5f - cy;
            const f32 d = std::sqrt(dx * dx + dy * dy);
            const f32 a = std::max(0.0f, std::min(1.0f, r + 0.5f - d));
            if (a <= 0.0f) continue;
            const std::size_t i = (static_cast<std::size_t>(y) * w + x) * 4;
            atlas[i] = 255;
            atlas[i + 1] = 255;
            atlas[i + 2] = 255;
            atlas[i + 3] = static_cast<u8>(a * 255.0f + 0.5f);
        }
    }
    (void)h;
}

void tofu_bitmap(u32 px, platform::GlyphBitmap &out)
{
    const u32 w = std::max(4u, px / 2);
    const u32 h = std::max(4u, px / 2);
    out = platform::GlyphBitmap{};
    out.width = w;
    out.height = h;
    out.offset_x = 0;
    out.offset_y = px / 4;
    out.advance = w + 2;
    out.alpha.assign(static_cast<std::size_t>(w) * h, 0);
    for (u32 y = 0; y < h; ++y) {
        for (u32 x = 0; x < w; ++x) {
            const bool edge = x == 0 || y == 0 || x + 1 == w || y + 1 == h;
            out.alpha[static_cast<std::size_t>(y) * w + x] = edge ? 200 : 0;
        }
    }
}

bool builtin_bitmap(u32 cp, u32 px, platform::GlyphBitmap &out)
{
    bool rows[7][5] = {};
    if (!builtin_ascii_glyph(cp, rows)) return false;
    const f32 s = static_cast<f32>(px) / 7.0f;
    out = platform::GlyphBitmap{};
    out.offset_x = 0;
    out.offset_y = 0;
    out.advance = std::max(1, static_cast<i32>(std::lround(6.0f * s)));
    bool any = false;
    for (u32 r = 0; r < 7 && !any; ++r) {
        for (u32 c = 0; c < 5; ++c) if (rows[r][c]) { any = true; break; }
    }
    if (!any) return true;
    out.width = px;
    out.height = px;
    out.alpha.assign(static_cast<std::size_t>(px) * px, 0);
    for (u32 y = 0; y < px; ++y) {
        const u32 sy = std::min(6u, static_cast<u32>(y / s));
        for (u32 x = 0; x < px; ++x) {
            const u32 sx = std::min(4u, static_cast<u32>(x / s));
            out.alpha[static_cast<std::size_t>(y) * px + x] = rows[sy][sx] ? 255 : 0;
        }
    }
    return true;
}

}  // namespace

bool UiFont::init(const UiFontDesc &desc, std::unique_ptr<GlyphProvider> provider)
{
    shutdown();
    em_height_ = std::max(4.0f, std::min(128.0f, desc.em_height > 0.0f ? desc.em_height : 10.0f));
    raster_px_ = std::max(8u, static_cast<u32>(std::lround(em_height_ * 2.0f)));
    provider_ = provider ? std::move(provider)
                         : std::unique_ptr<GlyphProvider>(new PlatformGlyphProvider(desc.family));
    family_ = provider_ ? provider_->family() : std::string{};
    const platform::FontMetrics m = provider_ ? provider_->metrics(raster_px_)
                                              : platform::FontMetrics{};
    const f32 s = em_height_ / static_cast<f32>(raster_px_);
    line_height_ = m.line_height > 0 ? std::max(1.0f, static_cast<f32>(m.line_height) * s)
                                     : em_height_;
    atlas_w_ = 256;
    atlas_h_ = 256;
    atlas_.assign(static_cast<std::size_t>(atlas_w_) * atlas_h_ * 4, 0);
    stamp_fixed_cells(atlas_, atlas_w_, atlas_h_);
    cursor_x_ = kCursorStartX;
    cursor_y_ = kCursorStartY;
    row_h_ = 0;
    atlas_version_ = 1;
    cache_.clear();
    initialized_ = true;
    for (u32 cp = 32; cp < 127; ++cp) glyph(cp);
    return true;
}

void UiFont::shutdown()
{
    cache_.clear();
    atlas_.clear();
    provider_.reset();
    family_.clear();
    initialized_ = false;
    atlas_version_ = 0;
}

void UiFont::set_provider(std::unique_ptr<GlyphProvider> provider)
{
    if (!initialized_) return;
    provider_ = std::move(provider);
    family_ = provider_ ? provider_->family() : std::string{};
    const f32 s = em_height_ / static_cast<f32>(raster_px_);
    const platform::FontMetrics m = provider_ ? provider_->metrics(raster_px_)
                                              : platform::FontMetrics{};
    line_height_ = m.line_height > 0 ? std::max(1.0f, static_cast<f32>(m.line_height) * s)
                                     : em_height_;
    cache_.clear();
    atlas_w_ = 256;
    atlas_h_ = 256;
    atlas_.assign(static_cast<std::size_t>(atlas_w_) * atlas_h_ * 4, 0);
    stamp_fixed_cells(atlas_, atlas_w_, atlas_h_);
    cursor_x_ = kCursorStartX;
    cursor_y_ = kCursorStartY;
    row_h_ = 0;
    ++atlas_version_;
    for (u32 cp = 32; cp < 127; ++cp) glyph(cp);
}

bool UiFont::grow(u32 need_w, u32 need_h)
{
    u32 nw = atlas_w_;
    u32 nh = atlas_h_;
    while (nw < need_w || nh < need_h) {
        if (nw < 1024) nw *= 2;
        else if (nh < 1024) nh *= 2;
        else return false;
    }
    atlas_w_ = nw;
    atlas_h_ = nh;
    return repack();
}

bool UiFont::repack()
{
    atlas_.assign(static_cast<std::size_t>(atlas_w_) * atlas_h_ * 4, 0);
    stamp_fixed_cells(atlas_, atlas_w_, atlas_h_);
    cursor_x_ = kCursorStartX;
    cursor_y_ = kCursorStartY;
    row_h_ = 0;
    for (auto &kv : cache_) {
        Cached &c = kv.second;
        const u32 cw = c.w + 2;
        const u32 ch = c.h + 2;
        if (cursor_x_ + cw > atlas_w_) {
            cursor_x_ = kCursorStartX;
            cursor_y_ += row_h_;
            row_h_ = 0;
        }
        if (cursor_y_ + ch > atlas_h_) return false;
        c.x = cursor_x_;
        c.y = cursor_y_;
        const f32 w = static_cast<f32>(atlas_w_);
        const f32 h = static_cast<f32>(atlas_h_);
        // 边到边精确映射：绘制 1:1 时四边形覆盖全部字形纹素
        c.g.u0 = static_cast<f32>(c.x + 1) / w;
        c.g.v0 = static_cast<f32>(c.y + 1) / h;
        c.g.u1 = static_cast<f32>(c.x + c.w) / w;
        c.g.v1 = static_cast<f32>(c.y + c.h) / h;
        for (u32 y = 0; y < c.h; ++y) {
            for (u32 x = 0; x < c.w; ++x) {
                const std::size_t ai = (static_cast<std::size_t>(c.y + 1 + y) * atlas_w_ +
                                        (c.x + 1 + x)) * 4;
                atlas_[ai] = 255;
                atlas_[ai + 1] = 255;
                atlas_[ai + 2] = 255;
                atlas_[ai + 3] = c.alpha[static_cast<std::size_t>(y) * c.w + x];
            }
        }
        cursor_x_ += cw;
        row_h_ = std::max(row_h_, ch);
    }
    ++atlas_version_;
    return true;
}

bool UiFont::insert(u32 codepoint, u32 pixel_size, platform::GlyphBitmap bm)
{
    Cached c;
    c.g.valid = true;
    c.g.advance = std::max(1.0f, static_cast<f32>(bm.advance > 0 ? bm.advance
                                                                 : pixel_size / 2));
    if (bm.width == 0 || bm.height == 0) {
        c.g.width = c.g.advance;
        c.g.height = static_cast<f32>(pixel_size);
        c.g.offset_x = 0;
        c.g.offset_y = 0;
        // 透明保留区采样点（x<8、y>40 的左列区域无内容）
        const f32 u = 0.5f / static_cast<f32>(atlas_w_);
        const f32 v = static_cast<f32>(kCursorStartY + 34) / static_cast<f32>(atlas_h_);
        c.g.u0 = c.g.u1 = u;
        c.g.v0 = c.g.v1 = v;
        cache_.emplace(cache_key(codepoint, pixel_size), std::move(c));
        return true;
    }
    const u32 cw = bm.width + 2;
    const u32 ch = bm.height + 2;
    if (cursor_x_ + cw > atlas_w_) {
        cursor_x_ = kCursorStartX;
        cursor_y_ += row_h_;
        row_h_ = 0;
    }
    if (cursor_y_ + ch > atlas_h_ && !grow(cw, ch + cursor_y_)) return false;
    c.x = cursor_x_;
    c.y = cursor_y_;
    c.w = bm.width;
    c.h = bm.height;
    c.alpha = std::move(bm.alpha);
    const f32 w = static_cast<f32>(atlas_w_);
    const f32 h = static_cast<f32>(atlas_h_);
    c.g.u0 = static_cast<f32>(c.x + 1) / w;
    c.g.v0 = static_cast<f32>(c.y + 1) / h;
    c.g.u1 = static_cast<f32>(c.x + c.w) / w;
    c.g.v1 = static_cast<f32>(c.y + c.h) / h;
    c.g.width = static_cast<f32>(bm.width);
    c.g.height = static_cast<f32>(bm.height);
    c.g.offset_x = static_cast<f32>(bm.offset_x);
    c.g.offset_y = static_cast<f32>(bm.offset_y);
    for (u32 y = 0; y < c.h; ++y) {
        for (u32 x = 0; x < c.w; ++x) {
            const std::size_t ai = (static_cast<std::size_t>(c.y + 1 + y) * atlas_w_ +
                                    (c.x + 1 + x)) * 4;
            atlas_[ai] = 255;
            atlas_[ai + 1] = 255;
            atlas_[ai + 2] = 255;
            atlas_[ai + 3] = c.alpha[static_cast<std::size_t>(y) * c.w + x];
        }
    }
    cursor_x_ += cw;
    row_h_ = std::max(row_h_, ch);
    ++atlas_version_;
    cache_.emplace(cache_key(codepoint, pixel_size), std::move(c));
    return true;
}

const UiGlyph *UiFont::glyph(u32 codepoint)
{
    return glyph(codepoint, raster_px_);
}

const UiGlyph *UiFont::glyph(u32 codepoint, u32 pixel_size)
{
    if (!initialized_) return nullptr;
    pixel_size = std::max(8u, std::min(128u, pixel_size));
    const u64 key = cache_key(codepoint, pixel_size);
    const auto it = cache_.find(key);
    if (it != cache_.end()) return &it->second.g;
    platform::GlyphBitmap bm;
    bool ok = provider_ && provider_->rasterize(codepoint, pixel_size, bm);
    if (!ok) ok = builtin_bitmap(codepoint, pixel_size, bm);
    if (!ok && codepoint >= 32 && codepoint != kUtf8Replacement) {
        ok = true;
        tofu_bitmap(pixel_size, bm);
    }
    if (!ok) return nullptr;
    return insert(codepoint, pixel_size, std::move(bm))
        ? &cache_.find(key)->second.g
        : nullptr;
}

u32 UiFont::pixel_size_for(f32 scale) const
{
    const f32 px = em_height_ * std::max(0.05f, scale);
    return std::max(8u, std::min(128u, static_cast<u32>(std::lround(px))));
}

bool UiFont::mask_uv(f32 &u0, f32 &v0, f32 &u1, f32 &v1) const
{
    if (!initialized_) return false;
    const f32 w = static_cast<f32>(atlas_w_);
    const f32 h = static_cast<f32>(atlas_h_);
    u0 = static_cast<f32>(kMaskX) / w;
    v0 = static_cast<f32>(kMaskY) / h;
    u1 = static_cast<f32>(kMaskX + kMaskW) / w;
    v1 = static_cast<f32>(kMaskY + kMaskH) / h;
    return true;
}

f32 UiFont::text_width(const char *text, f32 scale)
{
    if (!initialized_ || !text || scale <= 0.0f) return 0.0f;
    const u32 px = pixel_size_for(scale);
    f32 w = 0.0f;
    for (const char *p = text; *p;) {
        const u32 cp = utf8_decode(p);
        const UiGlyph *g = glyph(cp, px);
        w += g ? g->advance : static_cast<f32>(px);
    }
    return w;
}

}  // namespace octa::editor
