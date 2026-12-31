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

void fill_white_block(std::vector<u8> &atlas, u32 w)
{
    (void)w;
    std::fill(atlas.begin(), atlas.end(), 0);
    for (u32 y = 0; y < 8; ++y) {
        for (u32 x = 0; x < 8; ++x) {
            const std::size_t i = (static_cast<std::size_t>(y) * w + x) * 4;
            atlas[i] = 255;
            atlas[i + 1] = 255;
            atlas[i + 2] = 255;
            atlas[i + 3] = 255;
        }
    }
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
    fill_white_block(atlas_, atlas_w_);
    cursor_x_ = 9;
    cursor_y_ = 1;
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
    fill_white_block(atlas_, atlas_w_);
    cursor_x_ = 9;
    cursor_y_ = 1;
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
    fill_white_block(atlas_, atlas_w_);
    cursor_x_ = 9;
    cursor_y_ = 1;
    row_h_ = 0;
    for (auto &kv : cache_) {
        Cached &c = kv.second;
        const u32 cw = c.w + 2;
        const u32 ch = c.h + 2;
        if (cursor_x_ + cw > atlas_w_) {
            cursor_x_ = 9;
            cursor_y_ += row_h_;
            row_h_ = 0;
        }
        if (cursor_y_ + ch > atlas_h_) return false;
        c.x = cursor_x_;
        c.y = cursor_y_;
        const f32 w = static_cast<f32>(atlas_w_);
        const f32 h = static_cast<f32>(atlas_h_);
        c.g.u0 = (static_cast<f32>(c.x + 1) + 0.5f) / w;
        c.g.v0 = (static_cast<f32>(c.y + 1) + 0.5f) / h;
        c.g.u1 = (static_cast<f32>(c.x + c.w) + 0.5f) / w;
        c.g.v1 = (static_cast<f32>(c.y + c.h) + 0.5f) / h;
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

bool UiFont::insert(u32 codepoint, platform::GlyphBitmap bm)
{
    const f32 s = em_height_ / static_cast<f32>(raster_px_);
    Cached c;
    c.g.valid = true;
    c.g.advance = std::max(1.0f, static_cast<f32>(bm.advance > 0 ? bm.advance : raster_px_ / 2)) * s;
    if (bm.width == 0 || bm.height == 0) {
        c.g.width = c.g.advance;
        c.g.height = line_height_;
        c.g.offset_x = 0;
        c.g.offset_y = 0;
        const f32 u = 0.5f / static_cast<f32>(atlas_w_);
        const f32 v = 9.5f / static_cast<f32>(atlas_h_);
        c.g.u0 = c.g.v0 = c.g.u1 = c.g.v1 = u;
        c.g.v0 = c.g.v1 = v;
        cache_.emplace(codepoint, std::move(c));
        return true;
    }
    const u32 cw = bm.width + 2;
    const u32 ch = bm.height + 2;
    if (cursor_x_ + cw > atlas_w_) {
        cursor_x_ = 9;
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
    c.g.u0 = (static_cast<f32>(c.x + 1) + 0.5f) / w;
    c.g.v0 = (static_cast<f32>(c.y + 1) + 0.5f) / h;
    c.g.u1 = (static_cast<f32>(c.x + c.w) + 0.5f) / w;
    c.g.v1 = (static_cast<f32>(c.y + c.h) + 0.5f) / h;
    c.g.width = static_cast<f32>(bm.width) * s;
    c.g.height = static_cast<f32>(bm.height) * s;
    c.g.offset_x = static_cast<f32>(bm.offset_x) * s;
    c.g.offset_y = static_cast<f32>(bm.offset_y) * s;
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
    cache_.emplace(codepoint, std::move(c));
    return true;
}

const UiGlyph *UiFont::glyph(u32 codepoint)
{
    if (!initialized_) return nullptr;
    const auto it = cache_.find(codepoint);
    if (it != cache_.end()) return &it->second.g;
    platform::GlyphBitmap bm;
    bool ok = provider_ && provider_->rasterize(codepoint, raster_px_, bm);
    if (!ok) ok = builtin_bitmap(codepoint, raster_px_, bm);
    if (!ok && codepoint >= 32 && codepoint != kUtf8Replacement) {
        ok = true;
        tofu_bitmap(raster_px_, bm);
    }
    if (!ok) return nullptr;
    return insert(codepoint, std::move(bm)) ? &cache_.find(codepoint)->second.g : nullptr;
}

f32 UiFont::text_width(const char *text, f32 scale)
{
    if (!initialized_ || !text || scale <= 0.0f) return 0.0f;
    f32 w = 0.0f;
    for (const char *p = text; *p;) {
        const u32 cp = utf8_decode(p);
        const UiGlyph *g = glyph(cp);
        w += (g ? g->advance : em_height_) * scale;
    }
    return w;
}

}  // namespace octa::editor
