#include "config/ui_layout.h"
#include "core/utf8.h"
#include "editor/font.h"
#include "editor/ui.h"
#include "i18n/localization.h"
#include "platform/font.h"
#include "platform/window.h"
#include "rhi/gl/gl_device.h"
#include "rhi/rhi.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

using namespace octa;

namespace {

int g_pass = 0;
int g_fail = 0;

void check(bool cond, const char *name)
{
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("[i18n-test] FAIL: %s\n", name);
        std::fflush(stdout);
    }
}

void write_text_file(const std::string &path, const std::string &text)
{
    std::ofstream f(path, std::ios::binary);
    f.write(text.data(), static_cast<std::streamsize>(text.size()));
}

void test_utf8()
{
    const char *s = "Aé中😀";
    const char *p = s;
    u32 cps[4];
    for (int i = 0; i < 4; ++i) cps[i] = utf8_decode(p);
    check(cps[0] == 'A' && cps[1] == 0x00E9 && cps[2] == 0x4E2D && cps[3] == 0x1F600 &&
              *p == '\0',
          "utf8: decode 1/2/3/4-byte codepoints");
    check(utf8_valid(s, std::strlen(s)) && utf8_codepoint_count(s) == 4,
          "utf8: valid text and codepoint count");
    std::string enc;
    for (u32 cp : cps) utf8_encode(cp, enc);
    check(enc == s, "utf8: encode roundtrip");

    const char *bad = "\xC0\xAF" "\xE0\x80\xAF" "\xED\xA0\x80" "\xF0\x80\x80\x80" "abc";
    std::size_t consumed = 0;
    const u32 r1 = utf8_decode(bad, std::strlen(bad), consumed);
    check(r1 == kUtf8Replacement && consumed == 1 && !utf8_valid(bad, std::strlen(bad)),
          "utf8: overlong / surrogate / truncated rejected");
    check(utf8_decode(nullptr, 0, consumed) == 0, "utf8: null input");
}

void test_localization()
{
    i18n::Localization loc;
    check(loc.language() == "en" && loc.tr("editor.title") == "OCTA EDITOR",
          "i18n: builtin English default");
    check(loc.set_language("zh_CN") && loc.language() == "zh" &&
              loc.tr("editor.title", "OCTA EDITOR") == "八面体编辑器" &&
              loc.tr("editor.undo") == "撤销",
          "i18n: switch to Chinese builtin pack");
    check(loc.tr("unknown.key", "FALLBACK") == "FALLBACK" &&
              loc.tr_fmt("editor.pos_fmt", "POS: %.2f", 1.5f, 2.0f, 3.0f) == "位置: 1.50 2.00 3.00",
          "i18n: fallback and formatted translation");
    check(loc.set_language("en") && loc.tr("editor.title") == "OCTA EDITOR",
          "i18n: switch back to English");

    const auto chain = i18n::Localization::fallback_chain("zh-CN");
    check(chain.size() == 3 && chain[0] == "zh-cn" && chain[1] == "zh" && chain[2] == "en",
          "i18n: fallback chain zh-CN -> zh -> en");

    i18n::StringMap ja = {{"hello", "こんにちは"}};
    loc.set_pack("ja", ja);
    check(loc.set_language("ja") && loc.tr("hello") == "こんにちは" &&
              loc.tr("editor.title") == "OCTA EDITOR",
          "i18n: custom language pack with English fallback");

    const std::string dir = "build/i18n_test";
    std::system("if not exist build\\i18n_test mkdir build\\i18n_test");
    const std::string pack = dir + "/zh-CN.octalang";
    write_text_file(pack,
                    "[locale]\nlanguage = \"zh-CN\"\n\n[strings]\n"
                    "menu.title = \"靶场训练\"\nmenu.hint = \"按 ESC 暂停\"\n");
    check(loc.load_pack(pack) && loc.has_language("zh-cn") &&
              loc.set_language("zh-CN") && loc.tr("menu.title") == "靶场训练",
          "i18n: UTF-8 language pack load and exact language tag");
    check(loc.tr("editor.title") == "八面体编辑器" &&
              loc.tr("menu.hint") == "按 ESC 暂停",
          "i18n: pack merges with builtin zh fallback");

    int changes = 0;
    loc.set_on_change([&](const std::string &) { ++changes; });
    loc.set_language("en");
    loc.set_language("zh-CN");
    check(changes == 2, "i18n: on_change callback");

    write_text_file(pack, "[locale]\nlanguage = \"zh-CN\"\n[strings]\nmenu.title = \"更新靶场\"\n");
    check(loc.reload() && loc.tr("menu.title") == "更新靶场" &&
              loc.tr("editor.title") == "八面体编辑器",
          "i18n: reload language packs from disk");

    i18n::Localization hooked;
    i18n::LocalizationHooks h;
    h.load_pack = [](const std::string &path, i18n::StringMap &out) {
        out["custom"] = path;
        return true;
    };
    h.missing = [](const std::string &lang, const std::string &key, const std::string &) {
        return lang + ":" + key;
    };
    hooked.set_hooks(h);
    check(hooked.load_pack("dummy.octalang") && hooked.set_language("dummy") &&
              hooked.tr("custom") == "dummy.octalang" && hooked.tr("nope") == "dummy:nope",
          "i18n: overridable load_pack and missing hooks");

    const std::string ui_path = dir + "/sample.ui";
    write_text_file(ui_path, "[ui.text]\nmenu.title = \"OCTA RANGE\"\n");
    config::UiLayout ui;
    ui.set_text_resolver([&](const std::string &key, const std::string &fallback) {
        return loc.tr(key, fallback);
    });
    loc.set_language("zh-CN");
    const std::string expected = loc.tr("menu.title", "?");
    check(expected != "OCTA RANGE" && ui.load(ui_path) &&
              ui.text("menu.title") == expected && ui.reload(ui_path) &&
              ui.text("menu.title") == expected,
          "i18n: UiLayout text resolver survives reload");
}

void test_platform_font()
{
    std::unique_ptr<platform::FontRasterizer> r(platform::create_font_rasterizer());
    check(r != nullptr && !r->family().empty(), "font: platform CJK font selected");
    if (!r) return;
    const platform::FontMetrics m = r->metrics(16);
    check(m.line_height > 0 && m.ascender > 0, "font: metrics valid");
    platform::GlyphBitmap zh, en;
    const bool ok_zh = r->rasterize(0x4E2D, 20, zh);
    const bool ok_en = r->rasterize('A', 20, en);
    u32 zh_lit = 0;
    for (u8 a : zh.alpha) if (a > 128) ++zh_lit;
    u32 en_lit = 0;
    for (u8 a : en.alpha) if (a > 128) ++en_lit;
    check(ok_zh && zh.width > 0 && zh.height > 0 && zh.advance > 0 && zh_lit > 20,
          "font: GDI rasterizes Chinese glyph with grayscale coverage");
    check(ok_en && en.width > 0 && en.height > 0 && en_lit > 10,
          "font: GDI rasterizes ASCII glyph");
    platform::GlyphBitmap bad;
    check(!r->rasterize(0, 20, bad), "font: codepoint 0 rejected");
}

class BigGlyphProvider final : public editor::GlyphProvider {
public:
    bool rasterize(u32 cp, u32, platform::GlyphBitmap &out) override
    {
        out = platform::GlyphBitmap{};
        out.width = 48;
        out.height = 48;
        out.advance = 50;
        out.offset_x = 0;
        out.offset_y = 0;
        out.alpha.assign(48 * 48, 0);
        for (u32 y = 0; y < 48; ++y) {
            for (u32 x = 0; x < 48; ++x) {
                out.alpha[y * 48 + x] = static_cast<u8>((x + y + cp) % 3 == 0 ? 255 : 0);
            }
        }
        return true;
    }
    platform::FontMetrics metrics(u32 px) const override
    {
        return {px, static_cast<i32>(px), 2};
    }
};

void test_ui_font()
{
    editor::UiFont font;
    editor::UiFontDesc desc;
    desc.em_height = 10.0f;
    check(font.init(desc) && font.initialized() && !font.family().empty(),
          "ui-font: initialized with platform font");
    check(font.glyph_count() >= 90 && font.atlas_version() >= 1 &&
              font.atlas_pixels().size() == font.atlas_width() * font.atlas_height() * 4,
          "ui-font: ASCII prewarmed into atlas");
    u32 lit = 0;
    for (std::size_t i = 0; i < font.atlas_pixels().size(); i += 4) {
        if (font.atlas_pixels()[i + 3] > 0) ++lit;
    }
    check(lit > 500, "ui-font: atlas has lit glyph pixels");
    const u8 *p = font.atlas_pixels().data();
    check(p[3] == 255 && p[(7 * font.atlas_width() + 7) * 4 + 3] == 255,
          "ui-font: reserved white block intact");

    const editor::UiGlyph *g1 = font.glyph(0x4E2D);
    const editor::UiGlyph *g2 = font.glyph(0x4E2D);
    check(g1 && g1 == g2 && g1->valid && g1->width > 0 && g1->height > 0 &&
              g1->u1 > g1->u0 && g1->v1 > g1->v0,
          "ui-font: Chinese glyph cached with valid UVs");
    check(font.atlas_pixels().size() == font.atlas_width() * font.atlas_height() * 4 &&
              font.text_width("中文", 1.0f) > font.text_width("A", 1.0f),
          "ui-font: Chinese text width > ASCII width");
    const editor::UiGlyph *sp = font.glyph(' ');
    check(sp && sp->valid && sp->u0 == sp->u1 && sp->advance > 0.0f,
          "ui-font: space maps to transparent atlas pixel (no tofu)");

    editor::UiDrawList dl;
    dl.font = &font;
    dl.text(0.0f, 0.0f, "中文ABC", {1, 1, 1, 1}, 1.0f);
    check(dl.glyph_count == 5 && dl.quad_count == 5 && dl.vertex_count() == 30,
          "ui-drawlist: UTF-8 codepoint glyph count (5 chars, not 8 bytes)");
    check(dl.text_width("中文", 2.0f) > 0.0f, "ui-drawlist: text_width with font");

    editor::UiFont grown;
    std::unique_ptr<editor::GlyphProvider> big(new BigGlyphProvider());
    check(grown.init(editor::UiFontDesc{}, std::move(big)), "ui-font: custom provider hook");
    const u32 before = grown.atlas_version();
    for (u32 cp = 0x4E00; cp < 0x4E00 + 140; ++cp) grown.glyph(cp);
    check(grown.atlas_width() > 256 || grown.atlas_height() > 256,
          "ui-font: atlas grows when capacity exhausted");
    check(grown.atlas_version() > before && grown.glyph(0x4E00) &&
              grown.glyph(0x4E00 + 139) && grown.atlas_pixels()[3] == 255,
          "ui-font: grown atlas retains cached glyphs and white block");
    font.shutdown();
    grown.shutdown();
    check(!font.initialized() && !grown.initialized(), "ui-font: shutdown clears state");
}

void test_gpu_chinese()
{
    platform::Window window;
    platform::WindowDesc wd;
    wd.title = "OctaEngine i18n Test";
    wd.width = 320;
    wd.height = 240;
    wd.resizable = false;
    const bool win_ok = window.create(wd) && window.make_context_current();
    check(win_ok, "i18n-gpu: window and GL context");
    if (!win_ok) return;
    std::unique_ptr<rhi::Device> dev(rhi::create_gl_device());
    const bool dev_ok = dev && dev->init();
    check(dev_ok, "i18n-gpu: GL device init");
    if (!dev_ok) {
        window.destroy();
        return;
    }
    editor::UiRenderer renderer;
    editor::UiFontDesc fd;
    fd.em_height = 12.0f;
    const bool ui_ok = renderer.init(*dev, fd);
    check(ui_ok && renderer.atlas_texture() != kInvalidHandle, "i18n-gpu: UiRenderer init");
    if (!ui_ok) {
        renderer.shutdown(*dev);
        window.destroy();
        return;
    }
    rhi::FramebufferDesc fbd{};
    fbd.width = 320;
    fbd.height = 240;
    fbd.color_format = rhi::TextureFormat::RGBA8;
    fbd.depth = false;
    fbd.samples = 1;
    const rhi::FramebufferHandle fbo = dev->create_framebuffer(fbd);
    check(fbo != kInvalidHandle, "i18n-gpu: offscreen framebuffer");
    std::vector<u8> px(320 * 240 * 4, 0);
    auto render_and_count = [&](const char *text, f32 scale, std::vector<u8> *out) -> u32 {
        editor::UiDrawList draw;
        renderer.bind_font(draw);
        draw.panel({10.0f, 10.0f, 300.0f, 100.0f}, {0.8f, 0.2f, 0.1f, 1.0f},
                   {1.0f, 1.0f, 1.0f, 1.0f});
        draw.text(30.0f, 40.0f, text, {1.0f, 1.0f, 1.0f, 1.0f}, scale);
        dev->bind_framebuffer(fbo);
        dev->set_viewport(0, 0, 320, 240);
        dev->clear(0.0f, 0.0f, 0.0f, 1.0f);
        if (!renderer.render(*dev, draw, 320, 240)) return 0;
        if (!dev->read_pixels(0, 0, 320, 240, px.data(), static_cast<u32>(px.size()))) return 0;
        dev->bind_framebuffer(kInvalidHandle);
        if (out) *out = px;
        u32 bright = 0;
        for (u32 ty = 30; ty < 110; ++ty) {
            const u32 y = 240 - 1 - ty;
            for (u32 tx = 20; tx < 310; ++tx) {
                const std::size_t i = (static_cast<std::size_t>(y) * 320 + tx) * 4;
                if (px[i] > 200 && px[i + 1] > 200 && px[i + 2] > 200) ++bright;
            }
        }
        return bright;
    };
    std::vector<u8> zh_px;
    const u32 zh_bright = render_and_count("中文测试", 2.0f, &zh_px);
    std::vector<u8> en_px;
    const u32 en_bright = render_and_count("CHINESE", 2.0f, &en_px);
    u32 diff = 0;
    for (std::size_t i = 0; i < zh_px.size(); ++i) {
        if (zh_px[i] != en_px[i]) ++diff;
    }
    std::printf("[i18n-test] gpu text: zh_pixels=%u en_pixels=%u diff=%u atlas=%ux%u glyphs=%u\n",
                zh_bright, en_bright, diff, renderer.font().atlas_width(),
                renderer.font().atlas_height(), renderer.font().glyph_count());
    std::fflush(stdout);
    check(zh_bright > 100 && en_bright > 100 && diff > 500,
          "i18n-gpu: Chinese glyphs render distinct pixels from ASCII");
    const std::size_t panel_i = (static_cast<std::size_t>(240 - 1 - 80) * 320 + 250) * 4;
    check(std::abs(static_cast<int>(zh_px[panel_i]) - 204) <= 4 &&
              std::abs(static_cast<int>(zh_px[panel_i + 1]) - 51) <= 4,
          "i18n-gpu: dynamic font atlas white block renders solid rects");
    {
        std::ofstream f("build/i18n_test/zh_text.ppm", std::ios::binary);
        f << "P6\n320 240\n255\n";
        for (u32 y = 0; y < 240; ++y) {
            for (u32 x = 0; x < 320; ++x) {
                const u32 sy = 240 - 1 - y;
                const std::size_t i = (static_cast<std::size_t>(sy) * 320 + x) * 4;
                const char rgb[3] = {static_cast<char>(zh_px[i]),
                                     static_cast<char>(zh_px[i + 1]),
                                     static_cast<char>(zh_px[i + 2])};
                f.write(rgb, 3);
            }
        }
    }
    if (fbo != kInvalidHandle) dev->destroy_framebuffer(fbo);
    renderer.shutdown(*dev);
    check(!renderer.initialized(), "i18n-gpu: renderer shutdown");
    dev->shutdown();
    dev.reset();
    window.destroy();
}

}  // namespace

int main()
{
    test_utf8();
    test_localization();
    test_platform_font();
    test_ui_font();
    test_gpu_chinese();
    std::printf("[i18n-test] RESULT: %d passed, %d failed\n", g_pass, g_fail);
    std::fflush(stdout);
    return g_fail == 0 ? 0 : 1;
}
