#include "platform/font.h"

#include <windows.h>

#include <algorithm>
#include <cstring>

namespace octa::platform {

namespace {

const wchar_t *const kCjkFamilies[] = {
    L"Microsoft YaHei", L"Microsoft YaHei UI", L"SimHei", L"SimSun",
    L"PingFang SC", L"Noto Sans CJK SC", L"Arial Unicode MS", nullptr
};

HFONT make_font(const wchar_t *face, u32 pixel_size)
{
    return CreateFontW(-static_cast<int>(pixel_size), 0, 0, 0, FW_NORMAL,
                       FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS,
                       CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                       DEFAULT_PITCH | FF_DONTCARE, face);
}

class Win32FontRasterizer final : public FontRasterizer {
public:
    explicit Win32FontRasterizer(const std::string &family)
    {
        dc_ = CreateCompatibleDC(nullptr);
        if (!dc_) return;
        std::wstring wide;
        if (!family.empty()) {
            const int n = MultiByteToWideChar(CP_UTF8, 0, family.c_str(), -1, nullptr, 0);
            if (n > 0) {
                wide.assign(static_cast<std::size_t>(n), L'\0');
                MultiByteToWideChar(CP_UTF8, 0, family.c_str(), -1, &wide[0], n);
                wide.pop_back();
            }
        }
        if (wide.empty()) {
            for (const wchar_t *cand : kCjkFamilies) {
                HFONT f = make_font(cand, 16);
                if (!f) continue;
                HFONT old = static_cast<HFONT>(SelectObject(dc_, f));
                GLYPHMETRICS gm{};
                MAT2 mat = {{0, 1}, {0, 0}, {0, 0}, {0, 1}};
                const DWORD sz = GetGlyphOutlineW(dc_, 0x4E2D, GGO_GRAY8_BITMAP, &gm, 0,
                                                  nullptr, &mat);
                SelectObject(dc_, old);
                if (sz != GDI_ERROR && gm.gmBlackBoxX > 0 && gm.gmBlackBoxY > 0) {
                    DeleteObject(f);
                    wide = cand ? cand : L"System";
                    break;
                }
                DeleteObject(f);
            }
        }
        if (wide.empty()) {
            DeleteDC(dc_);
            dc_ = nullptr;
            return;
        }
        family_ = family.empty() ? utf8_from_wide(wide) : family;
        face_.swap(wide);
    }

    ~Win32FontRasterizer() override
    {
        if (font_) DeleteObject(font_);
        if (dc_) DeleteDC(dc_);
    }
    Win32FontRasterizer(const Win32FontRasterizer &) = delete;
    Win32FontRasterizer &operator=(const Win32FontRasterizer &) = delete;

    const std::string &family() const override { return family_; }

    FontMetrics metrics(u32 pixel_size) const override
    {
        FontMetrics m{};
        if (!dc_ || pixel_size == 0) return m;
        HFONT f = make_font(face_.c_str(), pixel_size);
        if (!f) return m;
        HFONT old = static_cast<HFONT>(SelectObject(dc_, f));
        TEXTMETRICW tm{};
        if (GetTextMetricsW(dc_, &tm)) {
            m.line_height = static_cast<u32>(std::max(1L, tm.tmHeight));
            m.ascender = tm.tmAscent;
            m.descender = tm.tmDescent;
        }
        SelectObject(dc_, old);
        DeleteObject(f);
        return m;
    }

    bool rasterize(u32 codepoint, u32 pixel_size, GlyphBitmap &out) override
    {
        if (!dc_ || codepoint == 0 || pixel_size == 0) return false;
        if (pixel_size != size_ || !font_) {
            HFONT f = make_font(face_.c_str(), pixel_size);
            if (!f) return false;
            if (font_) DeleteObject(font_);
            font_ = f;
            SelectObject(dc_, font_);
            size_ = pixel_size;
            metrics_ = metrics(pixel_size);
        }
        if (codepoint <= 0xFFFFu) return rasterize_bmp(static_cast<WCHAR>(codepoint), out);
        return rasterize_surrogate(codepoint, out);
    }

private:
    static std::string utf8_from_wide(const std::wstring &w)
    {
        const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
        if (n <= 0) return {};
        std::string s(static_cast<std::size_t>(n), '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], n, nullptr, nullptr);
        s.pop_back();
        return s;
    }

    bool rasterize_bmp(WCHAR ch, GlyphBitmap &out)
    {
        MAT2 mat = {{0, 1}, {0, 0}, {0, 0}, {0, 1}};
        GLYPHMETRICS gm{};
        const DWORD need = GetGlyphOutlineW(dc_, ch, GGO_GRAY8_BITMAP, &gm, 0, nullptr, &mat);
        if (need == GDI_ERROR) return false;
        const u32 w = gm.gmBlackBoxX;
        const u32 h = gm.gmBlackBoxY;
        const u32 stride = ((w + 3u) / 4u) * 4u;
        std::vector<u8> buf(static_cast<std::size_t>(stride) * h, 0);
        if (w && h) {
            const DWORD got = GetGlyphOutlineW(dc_, ch, GGO_GRAY8_BITMAP, &gm,
                                               static_cast<DWORD>(buf.size()), buf.data(), &mat);
            if (got == GDI_ERROR) return false;
        }
        out = GlyphBitmap{};
        out.width = w;
        out.height = h;
        out.offset_x = gm.gmptGlyphOrigin.x;
        out.offset_y = metrics_.ascender - gm.gmptGlyphOrigin.y;
        out.advance = gm.gmCellIncX;
        out.alpha.resize(static_cast<std::size_t>(w) * h, 0);
        for (u32 y = 0; y < h; ++y) {
            for (u32 x = 0; x < w; ++x) {
                const u32 v = buf[static_cast<std::size_t>(y) * stride + x];
                out.alpha[static_cast<std::size_t>(y) * w + x] =
                    static_cast<u8>(std::min(255u, (v * 255u + 32u) / 64u));
            }
        }
        return true;
    }

    bool rasterize_surrogate(u32 codepoint, GlyphBitmap &out)
    {
        const u32 v = codepoint - 0x10000u;
        const WCHAR pair[2] = {static_cast<WCHAR>(0xD800u + (v >> 10)),
                               static_cast<WCHAR>(0xDC00u + (v & 0x3FFu))};
        SIZE extent{};
        if (!GetTextExtentPoint32W(dc_, pair, 2, &extent) || extent.cx <= 0) return false;
        const u32 pad = 8;
        const u32 cw = static_cast<u32>(extent.cx) + pad * 2;
        const u32 ch = static_cast<u32>(extent.cy) + pad * 2;
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = static_cast<LONG>(cw);
        bmi.bmiHeader.biHeight = -static_cast<LONG>(ch);
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        void *bits = nullptr;
        HBITMAP dib = CreateDIBSection(dc_, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dib || !bits) {
            if (dib) DeleteObject(dib);
            return false;
        }
        HBITMAP old_bmp = static_cast<HBITMAP>(SelectObject(dc_, dib));
        std::memset(bits, 0, static_cast<std::size_t>(cw) * ch * 4);
        SetTextColor(dc_, RGB(255, 255, 255));
        SetBkMode(dc_, TRANSPARENT);
        TextOutW(dc_, static_cast<int>(pad), static_cast<int>(pad), pair, 2);
        u32 minx = cw, miny = ch, maxx = 0, maxy = 0;
        const u8 *px = static_cast<const u8 *>(bits);
        for (u32 y = 0; y < ch; ++y) {
            for (u32 x = 0; x < cw; ++x) {
                const u8 a = px[(static_cast<std::size_t>(y) * cw + x) * 4];
                if (a) {
                    minx = std::min(minx, x);
                    maxx = std::max(maxx, x + 1);
                    miny = std::min(miny, y);
                    maxy = std::max(maxy, y + 1);
                }
            }
        }
        out = GlyphBitmap{};
        out.advance = extent.cx;
        if (maxx > minx && maxy > miny) {
            out.width = maxx - minx;
            out.height = maxy - miny;
            out.offset_x = static_cast<i32>(minx) - static_cast<i32>(pad);
            out.offset_y = static_cast<i32>(miny) - static_cast<i32>(pad);
            out.alpha.resize(static_cast<std::size_t>(out.width) * out.height);
            for (u32 y = 0; y < out.height; ++y) {
                for (u32 x = 0; x < out.width; ++x) {
                    out.alpha[static_cast<std::size_t>(y) * out.width + x] =
                        px[(static_cast<std::size_t>(miny + y) * cw + (minx + x)) * 4];
                }
            }
        }
        SelectObject(dc_, old_bmp);
        DeleteObject(dib);
        return true;
    }

    std::string family_;
    std::wstring face_;
    HDC dc_ = nullptr;
    HFONT font_ = nullptr;
    u32 size_ = 0;
    FontMetrics metrics_{};
};

}  // namespace

std::unique_ptr<FontRasterizer> create_font_rasterizer(const std::string &family)
{
    std::unique_ptr<Win32FontRasterizer> r(new Win32FontRasterizer(family));
    if (!r->metrics(16).line_height) return nullptr;
    return std::unique_ptr<FontRasterizer>(r.release());
}

}  // namespace octa::platform
