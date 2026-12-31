#include "config/hot_reload.h"
#include "config/scene_layout.h"
#include "config/ui_layout.h"
#include "core/cfg_doc.h"
#include "core/config.h"
#include "core/log.h"
#include "platform/filesystem.h"
#include "platform/paths.h"
#include "platform/window.h"
#include "rhi/gl/gl_device.h"
#include "rhi/rhi.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

using namespace octa;

namespace {

int g_passed = 0;
int g_failed = 0;

void check(bool ok, const char *name)
{
    if (ok) {
        ++g_passed;
    } else {
        ++g_failed;
        std::printf("[config-test] FAIL %s\n", name);
    }
}

bool near(f32 a, f32 b, f32 eps = 1e-4f) { return std::fabs(a - b) <= eps; }

bool write_text(const std::string &path, const std::string &text)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.flush();
    return static_cast<bool>(out);
}

std::string temp_path(const char *name, u32 index = 1)
{
    return platform::temp_file_path(name, index, ".cfg");
}

void test_cfg_doc()
{
    CfgDoc doc;
    const std::string text =
        "# comment\n"
        "post.exposure = 1.85 // inline\n"
        "window.title = \"Hello \\\"World\\\"\"\n"
        "enabled = true\n"
        "count = 12\n"
        "ratio = 0.25\n"
        "tint = [0.2, 0.4, 0.6, 1.0]\n"
        "color = \"#ffbd40\"\n"
        "legacy_num 42\n"
        "[scene]\n"
        "name = 'OctaScene'\n"
        "camera_eye = [1, 2, 3]\n"
        "[[entity]]\n"
        "name = \"cube\"\n"
        "mesh = \"cube\"\n"
        "slots = { default = \"mat_red\", rim = \"mat_blue\" }\n"
        "instances = [ { position = [1, 2, 3], scale = [2, 2, 2] } ]\n"
        "[[entity]]\n"
        "name = \"light\"\n"
        "light = { color = [1, 0.5, 0.25], intensity = 2.0 }\n";
    check(doc.parse_text(text, "<test>"), "cfg_doc parses TOML subset + legacy lines");
    check(doc.ok() && doc.diags().empty(), "cfg_doc no diagnostics on valid input");
    check(near(static_cast<f32>(doc.get_float("post.exposure")), 1.85f),
          "cfg_doc dotted float");
    check(doc.get_string("window.title") == "Hello \"World\"", "cfg_doc escaped string");
    check(doc.get_bool("enabled") && doc.get_int("count") == 12, "cfg_doc bool/int");
    vec4 tint = doc.get_vec4("tint");
    check(near(tint.x, 0.2f) && near(tint.w, 1.0f), "cfg_doc vec4 array");
    vec4 color = doc.get_vec4("color");
    check(near(color.x, 1.0f) && near(color.y, 0.74f, 0.01f), "cfg_doc hex color");
    check(doc.get_int("legacy_num") == 42, "cfg_doc legacy space-separated value");
    check(doc.get_string("scene.name") == "OctaScene", "cfg_doc single-quoted literal");
    vec3 eye = doc.get_vec3("scene.camera_eye");
    check(near(eye.x, 1.0f) && near(eye.z, 3.0f), "cfg_doc vec3");
    check(doc.array_table_count("entity") == 2, "cfg_doc array-of-tables count");
    const CfgValue *e0 = doc.array_table("entity", 0);
    check(e0 && e0->find("slots") && e0->find("slots")->find("rim") &&
              e0->find("slots")->find("rim")->as_string() == "mat_blue",
          "cfg_doc inline table");
    const CfgValue *insts = e0 ? e0->find("instances") : nullptr;
    check(insts && insts->as_array() && !insts->arr.empty() &&
              insts->arr[0].find("position")->as_vec3().y == 2.0f,
          "cfg_doc array of inline tables");
    check(doc.get_string("missing.key", "fallback") == "fallback", "cfg_doc missing fallback");
    check(!doc.get("bad..key") && !doc.set("bad..key", CfgValue::make_int(1)),
          "cfg_doc rejects invalid dotted paths");

    const std::string dumped = doc.serialize();
    CfgDoc doc2;
    check(doc2.parse_text(dumped, "<dump>") && doc2.ok(), "cfg_doc serialize round-trip parses");
    check(doc2.get_string("window.title") == doc.get_string("window.title") &&
              doc2.array_table_count("entity") == 2 &&
              doc2.array_table("entity", 1)->find("light")->find("intensity")->as_float() == 2.0,
          "cfg_doc serialize round-trip preserves values");
    check(doc.fingerprint() != 0 && doc2.fingerprint() != 0, "cfg_doc fingerprint");

    const char *bad_inputs[] = {
        "key = \n",
        "key = [1, 2\n",
        "key = { a = 1\n",
        "key = \"unterminated\n",
        "a = 1\na = 2\n",
        "a = 1\n[bad..name]\n",
        "key = 1 trailing\n",
    };
    for (const char *bad : bad_inputs) {
        CfgDoc d;
        check(!d.parse_text(bad, "<bad>") && !d.ok() && !d.diags().empty(),
              "cfg_doc rejects malformed input");
    }
    CfgDoc deep;
    check(!deep.parse_text("a = " + std::string(40, '[') + "1" + std::string(40, ']'),
                           "<deep>"), "cfg_doc nesting depth guard");
}

void test_includes()
{
    const std::string dir = platform::temp_dir();
    const std::string main_f = platform::join_path(dir, "octa_cfg_inc_main.cfg");
    const std::string sub_f = platform::join_path(dir, "octa_cfg_inc_sub.cfg");
    const std::string loop_f = platform::join_path(dir, "octa_cfg_inc_loop.cfg");
    check(write_text(sub_f, "[game]\nscore = 25\nnote = \"from sub\"\n"),
          "cfg include: write sub");
    check(write_text(main_f, "@include \"octa_cfg_inc_sub.cfg\"\n[game]\nnote = \"from main\"\n"),
          "cfg include: write main");
    CfgDoc doc;
    check(doc.load_file(main_f) && doc.ok(), "cfg include: loads relative file");
    check(doc.get_int("game.score") == 25 && doc.get_string("game.note") == "from main",
          "cfg include: local overrides included key");
    check(!doc.includes().empty(), "cfg include: dependency recorded");
    check(write_text(loop_f, "@include \"octa_cfg_inc_loop.cfg\"\n") &&
              !doc.load_file(loop_f), "cfg include: circular include rejected");
    check(!doc.load_file(platform::join_path(dir, "octa_cfg_missing_xyz.cfg")),
          "cfg include: missing file rejected");
    platform::remove_file(main_f);
    platform::remove_file(sub_f);
    platform::remove_file(loop_f);
}

void test_config_registry()
{
    ConfigRegistry cfg;
    i32 changes = 0;
    auto on_change = [](const char *, void *user) { ++(*static_cast<i32 *>(user)); };
    check(cfg.register_var({"game.speed", VarType::Float, 1.0, "", 0.0, 10.0,
                            VarFlags::None, on_change, &changes}),
          "registry register_var");
    check(cfg.register_dynamic("game.custom_int", "7") && cfg.is_dynamic("game.custom_int"),
          "registry dynamic int registration");
    check(cfg.register_dynamic("game.custom_str", "hello world") &&
              cfg.get_as_string("game.custom_str") == "hello world",
          "registry dynamic string registration");
    check(cfg.register_dynamic("game.custom_bool", "on") && cfg.exists("game.custom_bool"),
          "registry dynamic bool registration");
    check(!cfg.register_dynamic("game.speed", "999"), "registry dynamic never overwrites existing");

    CfgDoc doc;
    check(doc.parse_text("game.speed = 2.5\ngame.extra = 3.5\n"), "registry doc parse");
    check(!doc.apply_to(cfg, false), "apply_to rejects unknown keys without dynamic");
    check(near(cfg.get_as_string("game.speed").empty() ? 0.0f :
               static_cast<f32>(std::strtod(cfg.get_as_string("game.speed").c_str(), nullptr)), 1.0f),
          "apply_to failure left old value intact");

    CfgDoc bad;
    check(bad.parse_text("game.speed = 99\ngame.extra = 3.5\n"), "registry bad doc parse");
    check(!bad.apply_to(cfg, true, nullptr), "apply_to dynamic still rejects out-of-range");
    f64 check_v = -1.0;
    check(changes == 0 && cfg.get_double("game.speed", check_v) &&
              std::fabs(check_v - 1.0) < 1e-6 && !cfg.exists("game.extra"),
          "apply_to transaction rollback: no partial write and no on_change");

    std::vector<std::string> applied;
    CfgDoc good;
    check(good.parse_text("game.speed = 2.5\ngame.extra = 3.5\n") &&
              good.apply_to(cfg, true, &applied) && applied.size() == 2 &&
              changes == 1 && cfg.is_dynamic("game.extra"),
          "apply_to dynamic commits batch with single on_change");
    f64 v = 0.0;
    check(cfg.get_double("game.speed", v) && std::fabs(v - 2.5) < 1e-6,
          "apply_to committed numeric value");
    check(cfg.reset_to_default("game.speed") && changes == 2 &&
              cfg.get_double("game.speed", v) && std::fabs(v - 1.0) < 1e-6,
          "reset_to_default restores value");
    std::printf("[dbg] set=%d extra=%s dyn=%d\n", cfg.set_float("game.speed", 4.0f) ? 1 : 0,
                cfg.get_as_string("game.extra").c_str(), cfg.is_dynamic("game.extra") ? 1 : 0);
    std::printf("[dbg] rc=%u speed=%s extra=%s\n", cfg.reset_all(false),
                cfg.get_as_string("game.speed").c_str(), cfg.get_as_string("game.extra").c_str());
    check(cfg.set_float("game.speed", 4.0f) && cfg.reset_all(false) == 1 &&
              cfg.get_double("game.speed", v) && std::fabs(v - 1.0) < 1e-6 &&
              cfg.get_as_string("game.extra") == "3.5",
          "reset_all(false) preserves dynamic keys");
    check(cfg.reset_all(true) == 0 && cfg.get_as_string("game.extra") == "3.5",
          "dynamic defaults equal registered values");

    check(!cfg.exec_cfg_text("game.speed = 7\n[missing]\nfoo = 1\n", "<mem>", false) &&
              cfg.get_as_string("game.speed") == "1",
          "exec_cfg_text two-phase rollback on unknown section key");
    check(cfg.exec_cfg_text("game.speed = 7\n[game]\ncustom_int = 9\n", "<mem>", true) &&
              cfg.get_as_string("game.speed") == "7" &&
              cfg.get_as_string("game.custom_int") == "9",
          "exec_cfg_text sections + dynamic keys");
    const std::string cfg_file = temp_path("octa_cfg_exec");
    check(write_text(cfg_file, "game.speed = 3.25\n") && cfg.exec_cfg(cfg_file.c_str()) &&
              cfg.get_as_string("game.speed") == "3.25",
          "exec_cfg reads file");
    platform::remove_file(cfg_file);
}

void test_hot_reload()
{
    const std::string dir = platform::temp_dir();
    const std::string main_f = platform::join_path(dir, "octa_cfg_hot_main.cfg");
    const std::string sub_f = platform::join_path(dir, "octa_cfg_hot_sub.cfg");
    check(write_text(sub_f, "[game]\nvalue = 10\n"), "hot_reload write sub");
    check(write_text(main_f, "@include \"octa_cfg_hot_sub.cfg\"\n"), "hot_reload write main");

    ConfigRegistry cfg;
    cfg.register_var({"game.value", VarType::Int, 0, "", 0, 100, VarFlags::None, nullptr, nullptr});
    config::HotReloadManager mgr(0.05);
    check(mgr.add_file(main_f, config::make_config_hooks(cfg, true, false)),
          "hot_reload initial add_file applies include");
    f64 v = 0.0;
    cfg.get_double("game.value", v);
    check(std::fabs(v - 10.0) < 1e-6, "hot_reload include value applied");
    check(mgr.target(main_f) && !mgr.target(main_f)->dependencies.empty(),
          "hot_reload tracks include dependency");
    check(mgr.poll(0.01) == 0 && mgr.target(main_f)->status == config::ReloadStatus::Unchanged,
          "hot_reload throttled poll unchanged");

    check(write_text(sub_f, "[game]\nvalue = 20\n") && mgr.poll(1.0) == 1 &&
              cfg.get_double("game.value", v) && std::fabs(v - 20.0) < 1e-6,
          "hot_reload editing include dependency triggers reload");
    check(mgr.poll(2.0) == 0, "hot_reload no spurious reload after dependency update");
    check(write_text(main_f, "[game]\nvalue = 999\n") && !mgr.reload_now(main_f) &&
              cfg.get_double("game.value", v) && std::fabs(v - 20.0) < 1e-6,
          "hot_reload failed apply rolls back config and keeps last good");
    check(mgr.target(main_f)->status == config::ReloadStatus::Failed &&
              mgr.fail_count() == 1, "hot_reload failure status recorded");
    check(write_text(main_f, "key = [1, 2\n") && !mgr.reload_now(main_f),
          "hot_reload parse error rejected");
    check(mgr.poll(3.0) == 0, "hot_reload suppresses repeated failed fingerprint");
    check(write_text(main_f, "[game]\nvalue = 30\n") && mgr.reload_now(main_f) &&
              cfg.get_double("game.value", v) && std::fabs(v - 30.0) < 1e-6,
          "hot_reload recovers after fixing file");
    check(mgr.remove_file(main_f) && !mgr.target(main_f), "hot_reload remove_file");
    platform::remove_file(main_f);
    platform::remove_file(sub_f);

    const std::string bin_f = temp_path("octa_cfg_bin", 3);
    check(write_text(bin_f, "binary payload"), "hot_reload binary file");
    config::ReloadHooks hooks;
    hooks.parse_doc = false;
    hooks.user = &v;
    hooks.fingerprint = [](const std::string &p) { return config::HotReloadManager::file_fingerprint(p); };
    hooks.apply = [](const std::string &, const CfgDoc &, void *user) {
        *static_cast<f64 *>(user) += 1.0;
        return true;
    };
    config::HotReloadManager mgr2(0.0);
    check(mgr2.add_file(bin_f, hooks) && std::fabs(v - 31.0) < 1e-6,
          "hot_reload custom binary hook");
    check(write_text(bin_f, "changed binary") && mgr2.poll(10.0) == 1 &&
              std::fabs(v - 32.0) < 1e-6, "hot_reload binary change detected");
    platform::remove_file(bin_f);
}

void test_scene_layout()
{
    config::SceneLayout layout;
    check(!layout.parse_text("[[entity]]\nname = \"\"\n", "<bad>", nullptr).ok,
          "scene_layout rejects unnamed entity");
    check(!layout.parse_text("[[entity]]\nname = \"a\"\n[[entity]]\nname = \"a\"\n",
                             "<bad>", nullptr).ok, "scene_layout rejects duplicate names");
    check(!layout.parse_text("[scene]\ncamera_fov_deg = 300\n", "<bad>", nullptr).ok,
          "scene_layout rejects invalid fov");
    check(!layout.parse_text("[[entity]]\nname = \"a\"\nscale = [0, 1, 1]\n",
                             "<bad>", nullptr).ok, "scene_layout rejects zero scale");
    check(!layout.parse_text("[[entity]]\nname = \"a\"\nmesh = \"cube\"\ninstances = [{}]\n"
                             "position = [NaN, 0, 0]\n", "<bad>", nullptr).ok,
          "scene_layout rejects bad instance");

    platform::Window window;
    platform::WindowDesc wd;
    wd.title = "OctaEngine Config Test";
    wd.width = 160;
    wd.height = 120;
    wd.resizable = false;
    wd.vsync = false;
    const bool win_ok = window.create(wd) && window.make_context_current();
    check(win_ok, "scene_layout GL test window created");
    if (!win_ok) return;
    std::unique_ptr<rhi::Device> dev(rhi::create_gl_device());
    const bool dev_ok = dev && dev->init();
    check(dev_ok, "scene_layout GL device created");
    if (!dev_ok) {
        if (dev) dev->shutdown();
        window.destroy();
        return;
    }
    resource::Vfs vfs;
    vfs.add_dir(platform::temp_dir());
    resource::ResourceRegistry reg(*dev, vfs);
    reg.get_or_load_mesh("cube", "models/cube.obj");
    scene::Scene sc(reg);
    io::SceneMeta meta;
    config::SceneLayout orphan;
    check(orphan.parse_text("[[entity]]\nname = \"a\"\nparent = \"ghost\"\n",
                            "<test>", nullptr).ok,
          "scene_layout parse accepts unresolved parent name");
    scene::Scene orphan_sc(reg);
    io::SceneMeta orphan_meta;
    check(!orphan.apply(orphan_sc, orphan_meta) && orphan_sc.entity_count() == 0,
          "scene_layout apply rejects unknown parent");

    const std::string layout_f = temp_path("octa_cfg_layout", 4);
    const std::string text =
        "[scene]\nname = \"TestLayout\"\nclear_color = [0.1, 0.2, 0.3, 1.0]\n"
        "camera_fov_deg = 66.0\n"
        "[[material]]\nname = \"mat_solid\"\npipeline = \"solid\"\n"
        "[[entity]]\nname = \"base\"\nmesh = \"cube\"\nmaterial = \"mat_solid\"\n"
        "position = [1, 2, 3]\nscale = [2, 3, 4]\ntint = \"#ff8000\"\n"
        "[[entity]]\nname = \"child\"\nparent = \"base\"\nposition = [0, 1, 0]\n"
        "light = { color = [1, 0.5, 0.25], intensity = 1.5, radius = 8.0 }\n"
        "[[entity]]\nname = \"cam\"\ncamera = { fov_deg = 70.0, active = true }\n"
        "[[entity]]\nname = \"insts\"\nmesh = \"cube\"\n"
        "instances = [ { position = [1, 0, 0], scale = [1, 1, 1] },\n"
        "              { position = [2, 0, 0], scale = [2, 2, 2] } ]\n";
    const auto res = layout.parse_text(text, "<test>", &reg);
    check(res.ok && res.entities == 4 && res.materials == 1, "scene_layout parse_text valid");
    check(layout.apply(sc, meta), "scene_layout apply builds scene");
    check(sc.entity_count() == 4 && meta.name == "TestLayout" &&
              near(meta.camera_fov_deg, 66.0f),
          "scene_layout applies meta and entities");
    scene::EntityId base = scene::kInvalidEntity, child = scene::kInvalidEntity;
    scene::EntityId insts = scene::kInvalidEntity, cam = scene::kInvalidEntity;
    for (scene::EntityId id : sc.entities()) {
        const auto *n = sc.get_name(id);
        if (!n) continue;
        if (n->name == "base") base = id;
        if (n->name == "child") child = id;
        if (n->name == "insts") insts = id;
        if (n->name == "cam") cam = id;
    }
    check(base != scene::kInvalidEntity && child != scene::kInvalidEntity &&
              sc.world().parent_of(child) == base,
          "scene_layout restores parent hierarchy");
    check(sc.get_transform(base) && near(sc.get_transform(base)->position.y, 2.0f) &&
              near(sc.get_mesh_renderer(base)->tint.x, 1.0f) &&
              near(sc.get_mesh_renderer(base)->tint.y, 0.5f, 0.01f),
          "scene_layout applies transform and hex tint");
    check(sc.get_light(child) && near(sc.get_light(child)->intensity, 1.5f),
          "scene_layout applies light component");
    check(sc.get_instance_group(insts) && sc.get_instance_group(insts)->transforms.size() == 2,
          "scene_layout applies instance group");
    check(cam != scene::kInvalidEntity && sc.get_camera(cam) &&
              sc.get_camera(cam)->active && near(sc.get_camera(cam)->fov_deg, 70.0f),
          "scene_layout applies camera component");

    const std::string dump = config::SceneLayout::dump_scene(sc, meta);
    config::SceneLayout round;
    check(round.parse_text(dump, "<dump>", &reg).ok, "scene_layout dump parses");
    scene::Scene sc2(reg);
    io::SceneMeta meta2;
    check(round.apply(sc2, meta2) && sc2.entity_count() == 4 &&
              near(meta2.clear_color.z, 0.3f),
          "scene_layout dump→apply round-trip");

    check(write_text(layout_f, text), "scene_layout write file");
    check(layout.reload(layout_f, sc, meta, &reg) && sc.entity_count() == 4,
          "scene_layout reload from file");
    check(!write_text(layout_f, "[[entity]]\nname = \"a\"\nscale = [0, 0, 0]\n") ||
              !layout.reload(layout_f, sc, meta, &reg),
          "scene_layout corrupt file rejected");
    check(sc.entity_count() == 4 && meta.name == "TestLayout",
          "scene_layout corrupt file rolls back current scene");
    check(write_text(layout_f, text) && layout.reload(layout_f, sc, meta, &reg),
          "scene_layout recovers after fixing file");
    platform::remove_file(layout_f);
    reg.clear();
    dev->shutdown();
    window.destroy();
}

void test_ui_layout()
{
    config::UiLayout ui;
    const std::string text =
        "[ui.palette]\nwhite = [1, 1, 1, 1]\ncyan = \"#47e0ff\"\n"
        "[ui.text]\ntitle = \"OCTA RANGE\"\nfmt = \"SCORE %05d\"\n"
        "[[ui.panel]]\nid = \"menu.box\"\nanchor = \"center\"\nx = -100.0\ny = 50.0\n"
        "w = 200.0\nh = 80.0\nstretch_width = false\n"
        "[[ui.label]]\nid = \"menu.title\"\nanchor = \"center\"\nx = -50.0\ny = 60.0\n"
        "scale = 3.0\ncolor = \"cyan\"\ntext_key = \"title\"\n"
        "[[ui.button]]\nid = \"menu.start\"\nanchor = \"center\"\nx = -60.0\ny = 150.0\n"
        "w = 120.0\nh = 40.0\naccent = true\nlabel_key = \"title\"\n";
    check(ui.parse_text(text, "<test>") && ui.ok(), "ui_layout parse");
    check(ui.text("title") == "OCTA RANGE" && ui.text("missing", "fb") == "fb",
          "ui_layout text lookup + fallback");
    editor::UiColor c = ui.color("cyan");
    check(near(c.r, 0.28f, 0.01f) && near(c.g, 0.88f, 0.01f), "ui_layout hex palette");
    check(near(ui.color("unknown", {0.5f, 0.5f, 0.5f, 1.0f}).r, 0.5f),
          "ui_layout color fallback");
    const config::UiLabel *lbl = ui.label("menu.title");
    check(lbl && lbl->text == "OCTA RANGE" && lbl->anchor == "center" &&
              near(config::UiLayout::anchor_x(lbl->anchor, lbl->x, 0.0f, 1280.0f), 590.0f),
          "ui_layout label + anchor resolution");
    const config::UiButton *btn = ui.button("menu.start");
    check(btn && btn->accent && btn->label == "OCTA RANGE" &&
              near(config::UiLayout::anchor_x(btn->anchor, btn->x, btn->w, 1280.0f), 580.0f),
          "ui_layout button fields");
    editor::UiDrawList draw;
    ui.emit(draw, "menu.", 1280.0f);
    check(draw.quad_count > 0 && draw.glyph_count > 0, "ui_layout emit panels + text");

    const std::string ui_f = temp_path("octa_cfg_ui", 5);
    check(write_text(ui_f, text), "ui_layout write file");
    check(ui.load(ui_f), "ui_layout load file");
    std::string bad = text;
    bad += "[[ui.button]]\nid = \"bad\"\nw = 0\n";
    check(!write_text(ui_f, bad) || !ui.reload(ui_f), "ui_layout corrupt file rejected");
    check(ui.ok() && ui.text("title") == "OCTA RANGE", "ui_layout corrupt reload keeps old UI");
    check(write_text(ui_f, "[ui.text]\ntitle = \"RELOADED\"\n") && ui.reload(ui_f) &&
              ui.text("title") == "RELOADED", "ui_layout reload applies new text");
    platform::remove_file(ui_f);
}

}  // namespace

int main()
{
    test_cfg_doc();
    test_includes();
    test_config_registry();
    test_hot_reload();
    test_scene_layout();
    test_ui_layout();
    std::printf("[config-test] RESULT: %d passed, %d failed\n", g_passed, g_failed);
    std::fflush(stdout);
    return g_failed == 0 ? 0 : 1;
}
