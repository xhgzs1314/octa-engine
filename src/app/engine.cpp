#include "app/engine.h"
#include "core/log.h"
#include "platform/paths.h"
#include "rhi/gl/gl_device.h"
#include "security/cfi.h"
#include "world/frustum.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iterator>

namespace octa::app {

void register_engine_cvars(ConfigRegistry &config)
{
    auto num = [&](const char *name, f64 def, f64 lo, f64 hi, VarFlags flags = VarFlags::None) {
        VarDesc d{};
        d.name = name;
        d.type = VarType::Float;
        d.default_num = def;
        d.min_val = lo;
        d.max_val = hi;
        d.flags = flags;
        config.register_var(d);
    };
    auto str = [&](const char *name, const char *def, VarFlags flags = VarFlags::None) {
        VarDesc d{};
        d.name = name;
        d.type = VarType::String;
        d.default_str = def;
        d.flags = flags;
        config.register_var(d);
    };
    str("window.title", "OctaEngine C++", VarFlags::Persist);
    num("window.width", 960, 64, 4096, VarFlags::Persist);
    num("window.height", 540, 64, 4096, VarFlags::Persist);
    num("clear.r", 0.05, -10.0, 10.0, VarFlags::Persist);
    num("clear.g", 0.08, -10.0, 10.0, VarFlags::Persist);
    num("clear.b", 0.11, -10.0, 10.0, VarFlags::Persist);
    num("clear.a", 1.0, 0.0, 1.0, VarFlags::Persist);
    num("camera.eye.x", 2.4, -1e4, 1e4, VarFlags::Persist);
    num("camera.eye.y", 2.0, -1e4, 1e4, VarFlags::Persist);
    num("camera.eye.z", 3.4, -1e4, 1e4, VarFlags::Persist);
    num("camera.target.x", 0.0, -1e4, 1e4, VarFlags::Persist);
    num("camera.target.y", -0.1, -1e4, 1e4, VarFlags::Persist);
    num("camera.target.z", 0.0, -1e4, 1e4, VarFlags::Persist);
    num("camera.fov_deg", 55.0, 1.0, 179.0, VarFlags::Persist);
    num("cube.speed", 0.6, 0.0, 10.0, VarFlags::Persist);
    num("texture.cells", 4, 1, 64, VarFlags::Persist);
    num("render.width", 960, 16, 4096, VarFlags::Persist);
    num("render.height", 540, 16, 4096, VarFlags::Persist);
    num("render.msaa", 4, 1, 8, VarFlags::Persist);
    num("post.vignette", 0.55, 0.0, 1.0, VarFlags::Persist);
    num("post.bloom", 0.75, 0.0, 4.0, VarFlags::Persist);
    num("post.threshold", 0.85, 0.0, 4.0, VarFlags::Persist);
    num("post.exposure", 1.1, 0.05, 8.0, VarFlags::Persist);
    // M7-3 可配置色调映射：0=Reinhard, 1=ACES Filmic, 2=Linear
    num("post.tonemap", 0, 0, 2, VarFlags::Persist);
    // 逐帧覆盖（qot → 宿主）：注册为非持久化 cvar，只作用于当前帧
    num("frame.vignette", 0.0, 0.0, 1.0, VarFlags::None);
    num("frame.cube_speed_mult", 1.0, 0.05, 4.0, VarFlags::None);
    // M9 渲染路径与延迟渲染开关：0=forward 原链路，1=deferred（G-buffer/法线/阴影）
    num("render.deferred", 0, 0, 1, VarFlags::Persist);
    num("render.shadows", 1, 0, 1, VarFlags::Persist);
    num("render.shadow_size", 512, 128, 2048, VarFlags::Persist);
    num("render.normal_maps", 1, 0, 1, VarFlags::Persist);
    num("hot_reload.interval", 0.12, 0.01, 5.0, VarFlags::Persist);
    num("resource.auto_poll", 1, 0, 1, VarFlags::Persist);
    str("ui.language", "en", VarFlags::Persist);
    num("ui.font_size", 10, 4, 64, VarFlags::Persist);
    str("ui.font_family", "", VarFlags::Persist);
    num("render.cube_pvs", 1, 0, 1, VarFlags::Persist);
    num("render.cube_occlusion", 1, 0, 1, VarFlags::Persist);
    num("render.cube_direction_maps", 0, 0, 1, VarFlags::Persist);
    num("render.cube_bounce_passes", 0, 0, 4, VarFlags::Persist);
    num("render.instance_max_distance", 0, 0, 100000, VarFlags::Persist);
    // 只读引擎版本信息
    str("engine.version", "M9", VarFlags::ReadOnly);
}

script::SceneConfig read_scene_config_from(const ConfigRegistry &config)
{
    script::SceneConfig cfg;
    std::string s;
    f32 f = 0;
    auto getf = [&](const char *name, f32 &out) {
        if (config.get_float(name, out)) return;
        f64 d = 0;
        if (config.get_double(name, d)) out = static_cast<f32>(d);
    };
    if (config.get_string("window.title", s)) cfg.title = s;
    getf("window.width", f); cfg.window_width = static_cast<u32>(f);
    getf("window.height", f); cfg.window_height = static_cast<u32>(f);
    getf("clear.r", cfg.clear_color[0]);
    getf("clear.g", cfg.clear_color[1]);
    getf("clear.b", cfg.clear_color[2]);
    getf("clear.a", cfg.clear_color[3]);
    getf("camera.eye.x", cfg.camera_eye[0]);
    getf("camera.eye.y", cfg.camera_eye[1]);
    getf("camera.eye.z", cfg.camera_eye[2]);
    getf("camera.target.x", cfg.camera_target[0]);
    getf("camera.target.y", cfg.camera_target[1]);
    getf("camera.target.z", cfg.camera_target[2]);
    getf("camera.fov_deg", cfg.camera_fov_deg);
    getf("cube.speed", cfg.cube_speed);
    getf("texture.cells", f); cfg.texture_cells = static_cast<u32>(f);
    getf("render.width", f); cfg.render_width = static_cast<u32>(f);
    getf("render.height", f); cfg.render_height = static_cast<u32>(f);
    getf("render.msaa", f); cfg.render_msaa = static_cast<u32>(f);
    getf("post.vignette", cfg.post_vignette);
    getf("post.bloom", cfg.post_bloom);
    getf("post.threshold", cfg.post_threshold);
    getf("post.exposure", cfg.post_exposure);
    return cfg;
}

void write_scene_config_to(ConfigRegistry &config, const script::SceneConfig &cfg)
{
    config.set_string("window.title", cfg.title.c_str());
    config.set_double("window.width", cfg.window_width);
    config.set_double("window.height", cfg.window_height);
    config.set_double("clear.r", cfg.clear_color[0]);
    config.set_double("clear.g", cfg.clear_color[1]);
    config.set_double("clear.b", cfg.clear_color[2]);
    config.set_double("clear.a", cfg.clear_color[3]);
    config.set_double("camera.eye.x", cfg.camera_eye[0]);
    config.set_double("camera.eye.y", cfg.camera_eye[1]);
    config.set_double("camera.eye.z", cfg.camera_eye[2]);
    config.set_double("camera.target.x", cfg.camera_target[0]);
    config.set_double("camera.target.y", cfg.camera_target[1]);
    config.set_double("camera.target.z", cfg.camera_target[2]);
    config.set_double("camera.fov_deg", cfg.camera_fov_deg);
    config.set_double("cube.speed", cfg.cube_speed);
    config.set_double("texture.cells", cfg.texture_cells);
    config.set_double("render.width", cfg.render_width);
    config.set_double("render.height", cfg.render_height);
    config.set_double("render.msaa", cfg.render_msaa);
    config.set_double("post.vignette", cfg.post_vignette);
    config.set_double("post.bloom", cfg.post_bloom);
    config.set_double("post.threshold", cfg.post_threshold);
    config.set_double("post.exposure", cfg.post_exposure);
}

Engine::Engine() = default;

Engine::~Engine()
{
    shutdown();
}

void Engine::register_cvars()
{
    register_engine_cvars(config_);
}

void Engine::register_commands()
{
    auto add = [&](const char *name, const char *sig, CommandRegistry::Callback cb) {
        commands_.register_command(name, sig, std::move(cb), this);
    };
    add("quit", "", [](const std::vector<std::string> &, void *user, std::string &out) {
        static_cast<Engine *>(user)->window_.request_close();
        out = "quit requested";
        return true;
    });
    add("echo", "v", [](const std::vector<std::string> &args, void *, std::string &out) {
        out.clear();
        for (std::size_t i = 1; i < args.size(); ++i) {
            if (i > 1) out.push_back(' ');
            out += args[i];
        }
        log(LogLevel::Info, "[echo] %s", out.c_str());
        return true;
    });
    add("help", "", [](const std::vector<std::string> &, void *, std::string &out) {
        out = "whitelisted commands: quit echo help config.write config.reload scene.load "
              "scene.save scene.reload layout.load layout.save layout.reload ui.load ui.reload "
              "scene.create scene.switch scene.destroy scene.list texture.reload "
              "script.reload entity.create entity.destroy entity.move entity.select editor.undo "
              "editor.redo prefab.save prefab.spawn world.load world.bake world.pvs world.dirty "
              "locale.set locale.list";
        log(LogLevel::Info, "%s", out.c_str());
        return true;
    });
    add("locale.set", "s", [](const std::vector<std::string> &args, void *user,
                              std::string &out) {
        auto *e = static_cast<Engine *>(user);
        const bool ok = e->set_language(args[1]);
        if (ok) e->config().set_string("ui.language", e->localization().language().c_str());
        out = e->localization().language();
        return ok;
    });
    add("locale.list", "", [](const std::vector<std::string> &, void *user,
                              std::string &out) {
        auto *e = static_cast<Engine *>(user);
        out.clear();
        for (const auto &lang : e->localization().available_languages()) {
            if (!out.empty()) out.push_back(' ');
            out += lang;
        }
        return true;
    });
    add("world.load", "s", [](const std::vector<std::string> &args, void *user,
                              std::string &out) {
        auto *e = static_cast<Engine *>(user);
        out = args[1];
        return e->load_world_file(args[1]);
    });
    add("world.bake", "", [](const std::vector<std::string> &, void *user,
                             std::string &out) {
        auto *e = static_cast<Engine *>(user);
        const bool ok = e->bake_world_lightmaps();
        out = ok ? "world lightmaps baked" : "world lightmap bake failed";
        return ok;
    });
    add("world.pvs", "", [](const std::vector<std::string> &, void *user,
                            std::string &out) {
        auto *e = static_cast<Engine *>(user);
        if (!e->has_cube_world()) { out = "no cube world"; return false; }
        const bool ok = e->cube_pvs().compute_from_world(e->cube_world(), 8);
        out = ok ? "pvs recomputed" : "pvs compute failed";
        return ok;
    });
    add("world.dirty", "ffffff", [](const std::vector<std::string> &args, void *user,
                                    std::string &out) {
        auto *e = static_cast<Engine *>(user);
        const f32 lo[3] = {std::stof(args[1]), std::stof(args[2]), std::stof(args[3])};
        const f32 hi[3] = {std::stof(args[4]), std::stof(args[5]), std::stof(args[6])};
        const std::vector<Aabb> boxes{{lo[0] < hi[0] ? lo[0] : hi[0],
                                       lo[1] < hi[1] ? lo[1] : hi[1],
                                       lo[2] < hi[2] ? lo[2] : hi[2]},
                                      {lo[0] > hi[0] ? lo[0] : hi[0],
                                       lo[1] > hi[1] ? lo[1] : hi[1],
                                       lo[2] > hi[2] ? lo[2] : hi[2]}};
        const bool ok = e->rebuild_world_lighting(boxes);
        out = ok ? "dirty lightmaps rebuilt" : "dirty rebuild failed";
        return ok;
    });
    add("config.write", "s", [](const std::vector<std::string> &args, void *user,
                                std::string &out) {
        auto *e = static_cast<Engine *>(user);
        const std::string path = args[1].empty() ? e->default_cfg_path_ : args[1];
        out = path;
        return e->config_.write_cfg(path.c_str());
    });
    add("config.reload", "v", [](const std::vector<std::string> &args, void *user,
                                 std::string &out) {
        auto *e = static_cast<Engine *>(user);
        const std::string path = args.size() > 1 ? args[1] : e->cfg_path_;
        out = path;
        if (path.empty()) out = e->default_cfg_path_;
        return e->reload_config_now(path.empty() ? e->default_cfg_path_ : path);
    });
    add("scene.load", "s", [](const std::vector<std::string> &args, void *user,
                              std::string &out) {
        auto *e = static_cast<Engine *>(user);
        out = args[1];
        return e->load_scene(args[1]);
    });
    add("scene.save", "s", [](const std::vector<std::string> &args, void *user,
                              std::string &out) {
        auto *e = static_cast<Engine *>(user);
        out = args[1];
        return e->save_scene(args[1]);
    });
    add("scene.reload", "v", [](const std::vector<std::string> &args, void *user,
                                std::string &out) {
        auto *e = static_cast<Engine *>(user);
        const std::string path = args.size() > 1 ? args[1]
            : (e->scene_path_.empty() ? e->default_scene_path_ : e->scene_path_);
        out = path;
        return e->load_scene(path);
    });
    add("layout.load", "s", [](const std::vector<std::string> &args, void *user,
                               std::string &out) {
        auto *e = static_cast<Engine *>(user);
        out = args[1];
        return e->load_layout(args[1]);
    });
    add("layout.save", "s", [](const std::vector<std::string> &args, void *user,
                               std::string &out) {
        auto *e = static_cast<Engine *>(user);
        out = args[1];
        return e->save_layout(args[1]);
    });
    add("layout.reload", "v", [](const std::vector<std::string> &args, void *user,
                                 std::string &out) {
        auto *e = static_cast<Engine *>(user);
        const std::string path = args.size() > 1 ? args[1] : e->layout_path_;
        out = path;
        return e->reload_layout_now(path);
    });
    add("ui.load", "s", [](const std::vector<std::string> &args, void *user,
                           std::string &out) {
        auto *e = static_cast<Engine *>(user);
        out = args[1];
        return e->load_ui(args[1]);
    });
    add("ui.reload", "v", [](const std::vector<std::string> &args, void *user,
                             std::string &out) {
        auto *e = static_cast<Engine *>(user);
        const std::string path = args.size() > 1 ? args[1] : e->ui_path_;
        out = path;
        return e->reload_ui_now(path);
    });
    add("texture.reload", "s", [](const std::vector<std::string> &args, void *user,
                                  std::string &out) {
        auto *e = static_cast<Engine *>(user);
        out = args[1];
        return e->resources_ && e->resources_->reload_texture(args[1]);
    });
    add("script.reload", "", [](const std::vector<std::string> &, void *user,
                                std::string &out) {
        auto *e = static_cast<Engine *>(user);
        if (!e->runtime_ || !e->runtime_->loaded()) {
            out = "no qot script loaded";
            return false;
        }
        script::SceneConfig cfg;
        const bool ok = e->runtime_->reload_if_changed(cfg);
        out = ok ? "script reloaded" : "script unchanged or failed";
        return ok;
    });
    // ---- M9 多场景命令 ----
    add("scene.create", "s", [](const std::vector<std::string> &args, void *user,
                                std::string &out) {
        auto *e = static_cast<Engine *>(user);
        if (!e->scene_manager_) {
            out = "scene manager not ready";
            return false;
        }
        if (e->scene_manager_->find_scene(args[1])) {
            out = "scene exists: " + args[1];
            return false;
        }
        if (!e->create_scene(args[1])) {
            out = "failed to create scene: " + args[1];
            return false;
        }
        e->rebind_editor();
        out = args[1];
        log(LogLevel::Info, "scene.create: active scene '%s'", args[1].c_str());
        return true;
    });
    add("scene.switch", "s", [](const std::vector<std::string> &args, void *user,
                                std::string &out) {
        auto *e = static_cast<Engine *>(user);
        if (!e->scene_manager_ || !e->scene_manager_->set_active(args[1])) {
            out = "unknown scene: " + args[1];
            return false;
        }
        e->rebind_editor();
        out = args[1];
        return true;
    });
    add("scene.destroy", "s", [](const std::vector<std::string> &args, void *user,
                                 std::string &out) {
        auto *e = static_cast<Engine *>(user);
        if (!e->scene_manager_ || !e->scene_manager_->find_scene(args[1])) {
            out = "failed to destroy scene: " + args[1];
            return false;
        }
        if (!e->destroy_scene(args[1])) {
            out = "failed to destroy scene: " + args[1];
            return false;
        }
        out = args[1];
        return true;
    });
    add("scene.list", "", [](const std::vector<std::string> &, void *user, std::string &out) {
        auto *e = static_cast<Engine *>(user);
        out.clear();
        if (!e->scene_manager_) return false;
        const auto names = e->scene_manager_->scene_names();
        for (std::size_t i = 0; i < names.size(); ++i) {
            if (i > 0) out += ',';
            out += names[i];
        }
        return true;
    });
    // ---- M9 编辑器命令 ----
    auto need_editor = [](Engine *e, std::string &out) -> bool {
        if (!e->editor_) {
            out = "editor not ready (graphics not initialized)";
            return false;
        }
        return true;
    };
    add("entity.create", "s", [need_editor](const std::vector<std::string> &args, void *user,
                                            std::string &out) {
        auto *e = static_cast<Engine *>(user);
        if (!need_editor(e, out)) return false;
        const scene::EntityId id = e->editor_->create_entity(args[1]);
        if (id == scene::kInvalidEntity) return false;
        e->mark_active_scene_edited();
        out = std::to_string(id);
        return true;
    });
    add("entity.destroy", "i", [need_editor](const std::vector<std::string> &args, void *user,
                                             std::string &out) {
        auto *e = static_cast<Engine *>(user);
        if (!need_editor(e, out)) return false;
        const scene::EntityId id = static_cast<scene::EntityId>(std::strtoul(args[1].c_str(), nullptr, 10));
        const bool ok = e->editor_->destroy_entity(id);
        if (ok) e->mark_active_scene_edited();
        out = args[1];
        return ok;
    });
    add("entity.move", "ifff", [need_editor](const std::vector<std::string> &args, void *user,
                                                std::string &out) {
        auto *e = static_cast<Engine *>(user);
        if (!need_editor(e, out)) return false;
        const scene::EntityId id = static_cast<scene::EntityId>(std::strtoul(args[1].c_str(), nullptr, 10));
        const vec3 delta{static_cast<f32>(std::strtod(args[2].c_str(), nullptr)),
                         static_cast<f32>(std::strtod(args[3].c_str(), nullptr)),
                         static_cast<f32>(std::strtod(args[4].c_str(), nullptr))};
        const bool ok = e->editor_->translate(id, delta);
        if (ok) e->mark_active_scene_edited();
        out = args[1];
        return ok;
    });
    add("entity.select", "i", [need_editor](const std::vector<std::string> &args, void *user,
                                            std::string &out) {
        auto *e = static_cast<Engine *>(user);
        if (!need_editor(e, out)) return false;
        const scene::EntityId id = static_cast<scene::EntityId>(std::strtoul(args[1].c_str(), nullptr, 10));
        if (!e->editor_->scene().valid(id)) {
            out = "invalid entity id";
            return false;
        }
        e->editor_->select(id);
        out = args[1];
        return true;
    });
    add("editor.undo", "", [need_editor](const std::vector<std::string> &, void *user,
                                         std::string &out) {
        auto *e = static_cast<Engine *>(user);
        if (!need_editor(e, out)) return false;
        const bool ok = e->editor_->undo();
        if (ok) e->mark_active_scene_edited();
        out = "undo";
        return ok;
    });
    add("editor.redo", "", [need_editor](const std::vector<std::string> &, void *user,
                                         std::string &out) {
        auto *e = static_cast<Engine *>(user);
        if (!need_editor(e, out)) return false;
        const bool ok = e->editor_->redo();
        if (ok) e->mark_active_scene_edited();
        out = "redo";
        return ok;
    });
    add("prefab.save", "s", [need_editor](const std::vector<std::string> &args, void *user,
                                          std::string &out) {
        auto *e = static_cast<Engine *>(user);
        if (!need_editor(e, out)) return false;
        out = args[1];
        return e->editor_->save_selection_prefab(args[1]);
    });
    add("prefab.spawn", "sfff", [need_editor](const std::vector<std::string> &args, void *user,
                                                 std::string &out) {
        auto *e = static_cast<Engine *>(user);
        if (!need_editor(e, out)) return false;
        editor::Prefab prefab;
        if (!editor::load_prefab(args[1], prefab)) {
            out = "failed to load prefab";
            return false;
        }
        const vec3 offset{static_cast<f32>(std::strtod(args[2].c_str(), nullptr)),
                          static_cast<f32>(std::strtod(args[3].c_str(), nullptr)),
                          static_cast<f32>(std::strtod(args[4].c_str(), nullptr))};
        const auto ids = e->editor_->spawn_prefab(prefab, offset);
        if (ids.empty()) return false;
        e->mark_active_scene_edited();
        out = std::to_string(ids.size());
        return true;
    });
}

bool Engine::init(const EngineDesc &desc)
{
    shutdown();
    if (!desc.log_path.empty()) set_log_file(desc.log_path.c_str());
    register_cvars();
    register_commands();

    const std::string exe_dir = platform::executable_dir();
    assets_dir_ = platform::resolve_assets_dir(desc.assets_dir);
    default_cfg_path_ = platform::join_path(exe_dir, "octa.cfg");
    default_scene_path_ = platform::join_path(exe_dir, "octa.octascene");

    vfs_.reset(new resource::Vfs());
    vfs_->add_dir(platform::temp_dir());
    vfs_->add_dir(assets_dir_);

    const u32 lang_packs = localization_.load_dir(platform::join_path(assets_dir_, "lang"));
    ui_layout_.set_text_resolver(
        [this](const std::string &key, const std::string &fallback) {
            return localization_.tr(key, fallback);
        });
    {
        std::string lang;
        config_.get_string("ui.language", lang);
        if (!desc.language.empty()) lang = desc.language;
        localization_.set_language(lang);
        config_.set_string("ui.language", localization_.language().c_str());
        log(LogLevel::Debug, "i18n: loaded %u language pack(s), active=%s", lang_packs,
            localization_.language().c_str());
    }

    cfg_path_ = desc.cfg_path;
    layout_path_ = desc.layout_path;
    ui_path_ = desc.ui_path;
    hot_reload_enabled_ = desc.hot_reload;
    {
        f64 interval = 0.12;
        config_.get_double("hot_reload.interval", interval);
        hot_reload_.set_interval(interval);
    }
    if (!cfg_path_.empty() && !watch_config(cfg_path_, true)) return false;

    runtime_.reset(new script::SceneRuntime());
    if (!desc.no_script) {
        const std::string bridge_path = platform::join_path(exe_dir, "octa_bridge.dll");
        std::string script_path = desc.script_path.empty()
            ? platform::join_path(exe_dir, "scene_module.dll")
            : platform::absolute_path(desc.script_path);
        runtime_->bind_host(&config_, &commands_);
        script::SceneConfig script_cfg;
        if (!runtime_->load(script_path.c_str(), bridge_path.c_str(), script_cfg)) {
            log(LogLevel::Error, "engine: failed to load qot scene config");
            return false;
        }
    }

    pending_scene_path_ = desc.scene_path;  // 需等 init_graphics 建立资源/场景后加载
    pending_world_path_ = desc.world_path;
    pending_cube_demo_ = desc.cube_demo;
    initialized_ = true;
    return true;
}

editor::Editor *Engine::editor_for_scene(const std::string &name)
{
    if (!scene_manager_) return nullptr;
    scene::Scene *scene = scene_manager_->find_scene(name);
    if (!scene) return nullptr;
    auto it = scene_editors_.find(name);
    if (it != scene_editors_.end()) return it->second.get();
    auto ed = std::make_unique<editor::Editor>(*scene);
    ed->set_localization(&localization_);
    editor::Editor *ptr = ed.get();
    scene_editors_.emplace(name, std::move(ed));
    return ptr;
}

bool Engine::set_language(const std::string &lang)
{
    if (!localization_.set_language(lang)) return false;
    localization_.reload();
    localization_.set_language(lang);
    return true;
}

editor::UiFontDesc Engine::font_desc() const
{
    editor::UiFontDesc d;
    f64 size = 10.0;
    if (config_.get_double("ui.font_size", size)) {
        d.em_height = static_cast<f32>(std::max(4.0, std::min(64.0, size)));
    }
    config_.get_string("ui.font_family", d.family);
    return d;
}

void Engine::rebind_editor()
{
    editor_ = nullptr;
    if (scene_manager_ && scene_manager_->active()) {
        editor_ = editor_for_scene(scene_manager_->active_name());
    }
}

void Engine::set_scene_items_mode(const std::string &name, bool enabled)
{
    if (name.empty()) return;
    scene_items_mode_[name] = enabled;
}

bool Engine::active_scene_items_mode() const
{
    if (!scene_manager_ || !scene_manager_->has_active()) return false;
    auto it = scene_items_mode_.find(scene_manager_->active_name());
    // 未显式登记的场景默认实体渲染；legacy 演示场景（main）在 init 时显式登记为 false
    return it == scene_items_mode_.end() ? true : it->second;
}

void Engine::mark_active_scene_edited()
{
    if (scene_manager_ && scene_manager_->has_active()) {
        scene_items_mode_[scene_manager_->active_name()] = true;
    }
}

bool Engine::scene_file_loaded() const
{
    return active_scene_items_mode();
}

bool Engine::init_graphics(const script::SceneConfig &cfg)
{
    if (!initialized_) return false;
    if (graphics_ready_) return true;
    std::unique_ptr<rhi::Device> dev;
    if (!render::init_graphics(window_, dev, cfg)) return false;
    device_ = std::move(dev);
    resources_.reset(new resource::ResourceRegistry(*device_, *vfs_));
    scene_manager_.reset(new scene::SceneManager(*resources_));
    if (!scene_manager_->create_scene("main")) {
        shutdown();
        return false;
    }
    scene_manager_->set_active("main");
    scene_editors_.clear();
    scene_items_mode_.clear();
    set_scene_items_mode("main", false);  // 初始 main 未加载/未编辑：legacy 演示链
    editor_ = nullptr;
    rebind_editor();
    legacy_ = render::LegacyScene{};
    if (!render::build_scene(*device_, cfg, legacy_) ||
        !render::create_mesh_pipelines(*device_, mesh_pipelines_)) {
        shutdown();
        return false;
    }
    frame_timers_[0] = device_->create_gpu_timer();
    frame_timers_[1] = device_->create_gpu_timer();
    frame_timer_index_ = 0;
    pending_timer_index_ = 0;
    has_pending_timer_ = false;
    graphics_ready_ = true;
    if (!pending_scene_path_.empty() && !load_scene(pending_scene_path_)) {
        log(LogLevel::Error, "engine: failed to load pending scene '%s'", pending_scene_path_.c_str());
        shutdown();
        return false;
    }
    if (!layout_path_.empty() && !watch_layout(layout_path_)) {
        shutdown();
        return false;
    }
    if (!ui_path_.empty() && !watch_ui(ui_path_)) {
        shutdown();
        return false;
    }
    if (!scene_path_.empty() && !watch_scene(scene_path_)) {
        shutdown();
        return false;
    }
    if (pending_cube_demo_) {
        world::CubeWorld cw(4);
        for (i32 x = 1; x <= 14; ++x) {
            for (i32 z = 1; z <= 14; ++z) cw.set_cube(x, 1, z, world::CubeKind::Solid, 1);
        }
        for (i32 y = 2; y <= 8; ++y) {
            for (i32 z = 2; z <= 8; ++z) cw.set_cube(6, y, z, world::CubeKind::Solid, 1);
        }
        cw.set_cube(4, 2, 4, world::CubeKind::Solid, 2);
        cw.set_cube(10, 2, 10, world::CubeKind::Water, 3);
        cw.set_cube(11, 2, 6, world::CubeKind::Grass, 4);
        cw.set_cube(3, 10, 3, world::CubeKind::Sky, 5);
        world::BakeLight sun;
        sun.dir = {0.4f, -0.9f, 0.2f};
        sun.intensity = 1.2f;
        if (!set_cube_world(cw, {sun}) || !bake_world_lightmaps()) {
            log(LogLevel::Error, "engine: cube demo setup failed");
            shutdown();
            return false;
        }
        config_.set_float("camera.eye.x", 18.0);
        config_.set_float("camera.eye.y", 13.0);
        config_.set_float("camera.eye.z", 22.0);
        config_.set_float("camera.target.x", 7.5);
        config_.set_float("camera.target.y", 3.0);
        config_.set_float("camera.target.z", 7.5);
        config_.set_float("camera.fov_deg", 55.0);
        pending_cube_demo_ = false;
    }
    if (!pending_world_path_.empty()) {
        const std::string path = pending_world_path_;
        pending_world_path_.clear();
        if (!load_world_file(path)) {
            log(LogLevel::Error, "engine: failed to load world '%s'", path.c_str());
            shutdown();
            return false;
        }
        const f32 ext = static_cast<f32>(cube_world_->extent());
        config_.set_float("camera.eye.x", ext * 1.15);
        config_.set_float("camera.eye.y", ext * 0.85);
        config_.set_float("camera.eye.z", ext * 1.25);
        config_.set_float("camera.target.x", ext * 0.5);
        config_.set_float("camera.target.y", ext * 0.25);
        config_.set_float("camera.target.z", ext * 0.5);
        config_.set_float("camera.fov_deg", 60.0);
    }
    return true;
}

bool Engine::load_cfg(const std::string &path)
{
    return config_.exec_cfg(path.c_str());
}

bool Engine::save_cfg(const std::string &path, bool include_dynamic) const
{
    return config_.write_cfg(path.c_str(), include_dynamic);
}

scene::Scene *Engine::create_scene(const std::string &name)
{
    if (!scene_manager_ || name.empty()) return nullptr;
    if (scene_manager_->find_scene(name)) return nullptr;
    scene::Scene *scene = scene_manager_->create_scene(name);
    if (!scene) return nullptr;
    set_scene_items_mode(name, true);
    scene_manager_->set_active(name);
    rebind_editor();
    return scene;
}

scene::Scene *Engine::switch_scene(const std::string &name)
{
    if (!scene_manager_) return nullptr;
    scene::Scene *scene = scene_manager_->set_active(name);
    if (!scene) return nullptr;
    rebind_editor();
    return scene;
}

bool Engine::destroy_scene(const std::string &name)
{
    if (!scene_manager_ || !scene_manager_->destroy_scene(name)) return false;
    scene_editors_.erase(name);
    scene_items_mode_.erase(name);
    rebind_editor();
    return true;
}

void Engine::set_scene_renders_items(const std::string &name, bool enabled)
{
    if (enabled && scene_manager_ && scene_manager_->find_scene(name)) {
        // 首次启用场景时同步绑定编辑器，保持与原命令行为一致
        rebind_editor();
    }
    set_scene_items_mode(name, enabled);
}

bool Engine::scene_renders_items(const std::string &name) const
{
    auto it = scene_items_mode_.find(name);
    if (it != scene_items_mode_.end()) return it->second;
    // 未显式登记的场景（SceneManager 直接创建的）默认走实体渲染链；
    // 初始 main 会在 init_graphics 显式登记为 false 走 legacy 演示链。
    return scene_manager_ && scene_manager_->find_scene(name) != nullptr;
}

bool Engine::load_scene(const std::string &path)
{
    if (!scene_manager_ || !scene_manager_->active()) {
        // headless 模式也需要可查询的 CPU 场景：延迟创建不依赖 GPU 的注册表不可用，
        // 因此要求在 init_graphics 之后调用（C++ demo 路径）。
        log(LogLevel::Error, "engine: load_scene requires graphics/resources initialized");
        return false;
    }
    const bool ok = io::load_scene(path, *scene_manager_->active(), meta_);
    if (ok) {
        scene_path_ = path;
        set_scene_items_mode(scene_manager_->active_name(), true);
        apply_scene_config(read_scene_config());
        rebind_editor();
        if (!hot_reload_.target(path)) watch_scene(path);
    }
    return ok;
}

bool Engine::save_scene(const std::string &path) const
{
    if (!scene_manager_ || !scene_manager_->active()) return false;
    return io::save_scene(path, *scene_manager_->active(), meta_);
}

bool Engine::load_layout(const std::string &path)
{
    if (!scene_manager_ || !scene_manager_->active() || !resources_) {
        log(LogLevel::Error, "engine: load_layout requires graphics initialized");
        return false;
    }
    const auto res = layout_.load(path, resources_.get(), nullptr);
    if (!res.ok) return false;
    if (!layout_.apply(*scene_manager_->active(), meta_)) return false;
    layout_path_ = path;
    set_scene_items_mode(scene_manager_->active_name(), true);
    apply_scene_config(read_scene_config());
    rebind_editor();
    hot_reload_.remove_file(path);
    watch_layout(path);
    return true;
}

bool Engine::save_layout(const std::string &path) const
{
    if (!scene_manager_ || !scene_manager_->active()) return false;
    const std::string text = config::SceneLayout::dump_scene(*scene_manager_->active(), meta_);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        log(LogLevel::Error, "engine: failed to write layout '%s'", path.c_str());
        return false;
    }
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.flush();
    if (!out) return false;
    log(LogLevel::Info, "engine: saved layout '%s' (%zu bytes)", path.c_str(), text.size());
    return true;
}

bool Engine::load_ui(const std::string &path)
{
    if (!ui_layout_.load(path)) return false;
    ui_path_ = path;
    return true;
}

bool Engine::watch_config(const std::string &path, bool allow_dynamic)
{
    if (path.empty()) return false;
    cfg_path_ = path;
    return hot_reload_.add_file(path, config::make_config_hooks(config_, allow_dynamic, true),
                                true);
}

bool Engine::watch_scene(const std::string &path)
{
    if (path.empty() || !scene_manager_ || !scene_manager_->active()) return false;
    scene_path_ = path;
    config::ReloadHooks h;
    h.user = this;
    h.parse_doc = false;
    h.apply = [](const std::string &p, const CfgDoc &, void *user) {
        auto *e = static_cast<Engine *>(user);
        return e->load_scene(p);
    };
    hot_reload_.remove_file(path);
    return hot_reload_.add_file(path, std::move(h), false) &&
           hot_reload_.reload_now(path);
}

bool Engine::watch_layout(const std::string &path)
{
    if (path.empty() || !scene_manager_ || !scene_manager_->active() || !resources_) return false;
    layout_path_ = path;
    hot_reload_.remove_file(path);
    const bool ok = hot_reload_.add_file(
        path, layout_.make_hooks(*scene_manager_->active(), meta_, resources_.get()), false);
    return ok && hot_reload_.reload_now(path);
}

bool Engine::watch_ui(const std::string &path)
{
    if (path.empty()) return false;
    ui_path_ = path;
    hot_reload_.remove_file(path);
    return hot_reload_.add_file(path, ui_layout_.make_hooks(), true);
}

bool Engine::reload_config_now(const std::string &path)
{
    const std::string target = path.empty() ? cfg_path_ : path;
    if (target.empty()) return false;
    if (!hot_reload_.target(target)) return watch_config(target, true);
    return hot_reload_.reload_now(target);
}

bool Engine::reload_layout_now(const std::string &path)
{
    const std::string target = path.empty() ? layout_path_ : path;
    if (target.empty()) return false;
    if (!hot_reload_.target(target)) return load_layout(target);
    return hot_reload_.reload_now(target);
}

bool Engine::reload_ui_now(const std::string &path)
{
    const std::string target = path.empty() ? ui_path_ : path;
    if (target.empty()) return false;
    if (!hot_reload_.target(target)) return load_ui(target);
    return hot_reload_.reload_now(target);
}

u32 Engine::poll_hot_reload(f64 now)
{
    f64 interval = 0.12;
    config_.get_double("hot_reload.interval", interval);
    hot_reload_.set_interval(interval);
    f32 auto_poll = 1.0f;
    config_.get_float("resource.auto_poll", auto_poll);
    u32 n = auto_poll > 0.5f && resources_ ? (resources_->poll_changes() ? 1u : 0u) : 0u;
    n += hot_reload_.poll(now < 0.0 ? hot_reload_clock_.now_sec() : now);
    return n;
}

bool Engine::exec_command(const char *line, std::string &out)
{
    OCTA_SHADOW_CALL();
    return commands_.execute(line, out);
}

script::SceneConfig Engine::read_scene_config() const
{
    return read_scene_config_from(config_);
}

void Engine::apply_scene_config(const script::SceneConfig &cfg)
{
    write_scene_config_to(config_, cfg);
}

namespace {

void destroy_textures(rhi::Device &device, std::vector<rhi::TextureHandle> &handles)
{
    for (rhi::TextureHandle h : handles) {
        if (h != kInvalidHandle) device.destroy_texture(h);
    }
    handles.clear();
}

bool upload_atlases(rhi::Device &device, const std::vector<world::LightmapData> &src,
                    std::vector<rhi::TextureHandle> &dst,
                    const std::vector<u32> *only = nullptr)
{
    if (!only) {
        destroy_textures(device, dst);
        dst.resize(src.size(), kInvalidHandle);
    }
    for (u32 i = 0; i < src.size(); ++i) {
        if (only && std::find(only->begin(), only->end(), i) == only->end()) continue;
        if (i < dst.size() && dst[i] != kInvalidHandle) device.destroy_texture(dst[i]);
        rhi::TextureDesc td;
        td.width = src[i].width;
        td.height = src[i].height;
        td.format = rhi::TextureFormat::RGBA8;
        td.wrap_u = rhi::TextureWrap::ClampToEdge;
        td.wrap_v = rhi::TextureWrap::ClampToEdge;
        td.generate_mipmaps = false;
        td.data = src[i].pixels.data();
        dst[i] = device.create_texture(td);
        if (dst[i] == kInvalidHandle) return false;
    }
    return true;
}

}  // namespace

const world::VisibilityStats &Engine::last_visibility_stats() const
{
    static const world::VisibilityStats empty;
    return visibility_ ? visibility_->stats() : empty;
}

void Engine::set_dynamic_occluders(std::vector<Aabb> boxes)
{
    if (cube_pvs_) cube_pvs_->set_dynamic_occluders(std::move(boxes));
}

bool Engine::set_cube_world(const world::CubeWorld &world,
                            const std::vector<world::BakeLight> &lights)
{
    cube_world_.reset(new world::CubeWorld(world));
    cube_pvs_.reset(new world::Pvs());
    cube_pvs_->compute_from_world(*cube_world_, 8);
    cube_baker_.reset(new world::LightmapBaker());
    cube_lights_ = lights;
    if (cube_lights_.empty()) {
        world::BakeLight sun;
        sun.dir = {0.4f, -0.9f, 0.2f};
        sun.intensity = 1.2f;
        cube_lights_.push_back(sun);
    }
    cube_lightmaps_ = world::LightmapSet{};
    if (device_) {
        destroy_textures(*device_, cube_lm_textures_);
        destroy_textures(*device_, cube_dir_textures_);
    }
    cube_slot_textures_.clear();
    visibility_.reset(new world::VisibilityScheduler());
    if (device_) visibility_->init(*device_, 32, 8, 2);
    cube_active_ = true;
    if (deferred_) deferred_->set_cube_binding({});
    log(LogLevel::Info, "engine: cube world set (extent=%u, pvs cells=%u)",
        cube_world_->extent(), cube_pvs_->cell_count());
    return true;
}

bool Engine::load_world_file(const std::string &path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        log(LogLevel::Error, "engine: cannot read world file '%s'", path.c_str());
        return false;
    }
    const std::vector<u8> bytes((std::istreambuf_iterator<char>(f)),
                                std::istreambuf_iterator<char>());
    world::OgzMap ogz;
    if (!world::load_ogz(bytes, ogz)) {
        log(LogLevel::Error, "engine: failed to decode .ogz map '%s'", path.c_str());
        return false;
    }
    world::BakeLight sun;
    sun.dir = {0.4f, -0.9f, 0.2f};
    sun.intensity = 1.2f;
    if (!set_cube_world(ogz.world, {sun})) return false;
    world::LightmapSet ogz_lm;
    if (world::build_ogz_lightmap_set(ogz, ogz_lm)) {
        cube_lightmaps_ = ogz_lm;
        if (device_) {
            upload_atlases(*device_, cube_lightmaps_.atlases, cube_lm_textures_);
            destroy_textures(*device_, cube_dir_textures_);
        }
        log(LogLevel::Info, "engine: loaded .ogz '%s' with %u built-in lightmaps (direct UV)",
            path.c_str(), cube_lightmaps_.atlas_count());
    } else if (!bake_world_lightmaps()) {
        return false;
    }
    if (deferred_ && device_ && deferred_->initialized()) {
        deferred_->set_cube_binding({cube_world_.get(), &cube_lightmaps_,
                                     &cube_lm_textures_, cube_pvs_.get(),
                                     cube_lights_.empty() ? vec3{} : cube_lights_[0].dir});
    }
    return true;
}

bool Engine::set_cube_slot_texture(u32 slot, const std::string &texture_name)
{
    if (!device_ || !graphics_ready_) return false;
    if (slot >= 4096) return false;
    if (cube_slot_textures_.size() <= slot) cube_slot_textures_.resize(slot + 1, kInvalidHandle);
    rhi::TextureHandle handle = kInvalidHandle;
    if (!texture_name.empty()) {
        const resource::TextureResource *tex =
            resources().get_or_load_texture(texture_name, texture_name);
        if (tex) handle = tex->handle;
    }
    // 句柄由 ResourceRegistry 统一管理与销毁，此处仅缓存引用
    cube_slot_textures_[slot] = handle;
    return texture_name.empty() || handle != kInvalidHandle;
}

bool Engine::bake_world_lightmaps(const world::BakeParams &params)
{
    if (!cube_world_ || !cube_world_->valid()) return false;
    world::BakeParams p = params;
    f32 dir_flag = 0.0f, bounce = 0.0f;
    config_.get_float("render.cube_direction_maps", dir_flag);
    config_.get_float("render.cube_bounce_passes", bounce);
    p.direction_maps = dir_flag > 0.5f;
    p.bounce_passes = std::clamp(static_cast<u32>(bounce + 0.5f), 0u, 4u);
    cube_baker_.reset(new world::LightmapBaker());
    if (!cube_baker_->init(*cube_world_, cube_lights_, p)) {
        log(LogLevel::Error, "engine: cube lightmap bake failed");
        return false;
    }
    cube_lightmaps_ = cube_baker_->lightmaps();
    if (device_) {
        upload_atlases(*device_, cube_lightmaps_.atlases, cube_lm_textures_);
        if (cube_lightmaps_.direction_atlases.empty()) {
            destroy_textures(*device_, cube_dir_textures_);
        } else {
            upload_atlases(*device_, cube_lightmaps_.direction_atlases, cube_dir_textures_);
        }
    }
    if (deferred_ && device_ && deferred_->initialized()) {
        deferred_->set_cube_binding({cube_world_.get(), &cube_lightmaps_,
                                     &cube_lm_textures_, cube_pvs_.get(),
                                     cube_lights_.empty() ? vec3{} : cube_lights_[0].dir});
    }
    log(LogLevel::Info, "engine: cube lightmaps baked: atlases=%u surfaces=%u dir=%u bounce=%u",
        cube_lightmaps_.atlas_count(), static_cast<u32>(cube_lightmaps_.surfaces.size()),
        static_cast<u32>(cube_lightmaps_.direction_atlases.size()),
        cube_lightmaps_.stats.bounce_passes);
    return cube_lightmaps_.valid();
}

bool Engine::rebuild_world_lighting(const std::vector<Aabb> &dirty_boxes)
{
    if (!cube_world_ || !cube_baker_) return false;
    std::vector<u32> dirty_atlases;
    if (!cube_baker_->rebuild_dirty(dirty_boxes, cube_lights_, dirty_atlases)) return false;
    cube_lightmaps_ = cube_baker_->lightmaps();
    if (device_) {
        upload_atlases(*device_, cube_lightmaps_.atlases, cube_lm_textures_, &dirty_atlases);
        if (!cube_lightmaps_.direction_atlases.empty()) {
            upload_atlases(*device_, cube_lightmaps_.direction_atlases,
                           cube_dir_textures_, &dirty_atlases);
        }
    }
    log(LogLevel::Info, "engine: rebuilt dirty cube lighting: dirty_faces=%u atlases=%u",
        cube_baker_->last_dirty_faces(), static_cast<u32>(dirty_atlases.size()));
    return true;
}

bool Engine::run_frame(f32 time_sec, const script::FrameOutput *frame_out,
                       u32 window_width, u32 window_height)
{
    OCTA_SHADOW_CALL();
    if (!graphics_ready_ || !device_ || !scene_manager_ || !scene_manager_->active()) return false;
    if (hot_reload_enabled_) poll_hot_reload();
    const script::SceneConfig cfg = read_scene_config();
    if (window_width == 0) window_width = std::max(1u, window_.width());
    if (window_height == 0) window_height = std::max(1u, window_.height());
    f32 tm = 0.0f;
    if (config_.get_float("post.tonemap", tm)) legacy_.tonemap_mode = static_cast<u32>(tm);
    f32 defer_flag = 0.0f;
    config_.get_float("render.deferred", defer_flag);
    f32 shadow_flag = 1.0f;
    config_.get_float("render.shadows", shadow_flag);
    f32 shadow_size_f = 512.0f, normal_maps_f = 1.0f;
    config_.get_float("render.shadow_size", shadow_size_f);
    config_.get_float("render.normal_maps", normal_maps_f);
    const u32 shadow_size = static_cast<u32>(clampf(shadow_size_f, 128.0f, 2048.0f));
    const bool normal_maps = normal_maps_f > 0.5f;
    auto ensure_deferred = [&]() {
        if (!deferred_) {
            deferred_.reset(new render::DeferredRenderer());
            if (!deferred_->init(*device_, window_width, window_height, shadow_size)) {
                deferred_.reset();
                log(LogLevel::Error, "engine: deferred renderer init failed");
            }
        } else if (deferred_->shadow_size() != shadow_size) {
            deferred_->shutdown(*device_);
            if (!deferred_->init(*device_, window_width, window_height, shadow_size)) {
                deferred_.reset();
                log(LogLevel::Error, "engine: deferred renderer reinit failed");
            }
        } else if (deferred_->width() != window_width ||
                   deferred_->height() != window_height) {
            if (!deferred_->resize(*device_, window_width, window_height)) {
                log(LogLevel::Error, "engine: deferred renderer resize failed");
            }
        }
    };

    scene::Scene &active_scene = *scene_manager_->active();
    const scene::Scene &cscene = active_scene;
    f32 fov = cfg.camera_fov_deg;
    vec3 eye = {cfg.camera_eye[0], cfg.camera_eye[1], cfg.camera_eye[2]};
    vec3 target = {cfg.camera_target[0], cfg.camera_target[1], cfg.camera_target[2]};
    for (scene::EntityId id : cscene.entities()) {
        const auto *cam = cscene.get_camera(id);
        if (cam && cam->active) {
            fov = cam->fov_deg;
            const auto *tr = cscene.world().get<scene::Transform>(id);
            if (tr) {
                eye = tr->position;
                if (cam->use_rotation) {
                    const f32 y = radians(tr->rotation_deg.y);
                    const f32 p = radians(tr->rotation_deg.x);
                    const vec3 fwd{-std::sin(y) * std::cos(p), std::sin(p),
                                   -std::cos(y) * std::cos(p)};
                    target = eye + fwd;
                }
            }
            break;
        }
    }

    // 非阻塞读取上一帧 GPU 计时结果（若仍未就绪则保留，不 Finish 阻塞帧循环）
    if (has_pending_timer_) {
        f32 prev_ms = 0.0f;
        if (device_->gpu_timer_result_ms_nonblocking(frame_timers_[pending_timer_index_], prev_ms)) {
            last_gpu_frame_ms_ = prev_ms;
            has_pending_timer_ = false;
        }
    }
    const u32 timer_slot = frame_timer_index_;
    frame_timer_index_ ^= 1u;
    const bool timing = frame_timers_[timer_slot] != kInvalidHandle &&
                        device_->begin_gpu_timer(frame_timers_[timer_slot]);
    bool ok = false;
    f32 instance_max_dist = 0.0f;
    config_.get_float("render.instance_max_distance", instance_max_dist);
    if (cube_active_ && cube_world_ && cube_world_->valid()) {
        const mat4 proj = mat4::perspective(
            radians(fov), static_cast<f32>(window_width) / static_cast<f32>(window_height),
            0.1f, 1000.0f);
        const mat4 view = mat4::look_at(eye, target, {0.0f, 1.0f, 0.0f});
        f32 pvs_flag = 1.0f, occ_flag = 1.0f;
        config_.get_float("render.cube_pvs", pvs_flag);
        config_.get_float("render.cube_occlusion", occ_flag);
        if (defer_flag > 0.5f) {
            ensure_deferred();
            if (deferred_ && deferred_->initialized()) {
                world::Frustum frustum;
                frustum.set_from_view_proj(proj * view);
                render::DeferredConfig dcfg;
                for (int i = 0; i < 4; ++i) dcfg.clear_color[i] = cfg.clear_color[i];
                dcfg.shadow_size = shadow_size;
                dcfg.shadows = shadow_flag > 0.5f;
                dcfg.normal_maps = normal_maps;
                dcfg.exposure = cfg.post_exposure;
                dcfg.vignette = cfg.post_vignette;
                dcfg.tonemap_aces = static_cast<u32>(tm + 0.5f) == 1u;
                deferred_->set_cube_binding({cube_world_.get(), &cube_lightmaps_,
                                             &cube_lm_textures_,
                                             pvs_flag > 0.5f ? cube_pvs_.get() : nullptr,
                                             eye});
                scene::InstanceBatchCull icull;
                icull.frustum = &frustum;
                icull.eye = eye;
                icull.max_distance = instance_max_dist;
                std::vector<scene::InstanceBatch> instance_batches;
                active_scene.build_instance_batches(instance_batches, &icull);
                ok = deferred_->render(*device_, active_scene, frustum, eye, view, proj,
                                       window_width, window_height, dcfg, &deferred_stats_,
                                       &instance_batches);
                last_cube_stats_.draw_calls = deferred_stats_.geometry_draws;
                last_cube_stats_.culled_by_pvs = cube_pvs_ && cube_pvs_->valid()
                    ? static_cast<u32>(cube_pvs_->cell_count() -
                                       cube_pvs_->visible_count(cube_pvs_->cell_of(eye))) * 2u
                    : 0u;
            }
        } else {
            if (visibility_ && visibility_->initialized()) {
                visibility_->begin_frame(pvs_flag > 0.5f ? cube_pvs_.get() : nullptr, eye);
                visibility_->poll(*device_);
            }
            device_->bind_framebuffer(kInvalidHandle);
            device_->set_viewport(0, 0, window_width, window_height);
            device_->clear(cfg.clear_color[0], cfg.clear_color[1], cfg.clear_color[2],
                           cfg.clear_color[3]);
            render::CubeRenderDesc desc;
            desc.lightmaps = &cube_lightmaps_;
            desc.lightmap_textures = &cube_lm_textures_;
            if (!cube_slot_textures_.empty()) desc.slot_textures = &cube_slot_textures_;
            if (!cube_dir_textures_.empty()) desc.direction_textures = &cube_dir_textures_;
            desc.pvs = pvs_flag > 0.5f ? cube_pvs_.get() : nullptr;
            desc.visibility = occ_flag > 0.5f ? visibility_.get() : nullptr;
            desc.eye = eye;
            ok = render::render_cube_world(*device_, *cube_world_, proj * view,
                                           mesh_pipelines_, desc, &last_cube_stats_);
        }
    } else if (defer_flag > 0.5f) {
        ensure_deferred();
        if (deferred_ && deferred_->initialized()) {
            const mat4 proj = mat4::perspective(
                radians(fov), static_cast<f32>(window_width) / static_cast<f32>(window_height),
                0.1f, 100.0f);
            const mat4 view = mat4::look_at(eye, target, {0.0f, 1.0f, 0.0f});
            world::Frustum frustum;
            frustum.set_from_view_proj(proj * view);
            render::DeferredConfig dcfg;
            for (int i = 0; i < 4; ++i) dcfg.clear_color[i] = cfg.clear_color[i];
            dcfg.shadow_size = shadow_size;
            dcfg.shadows = shadow_flag > 0.5f;
            dcfg.normal_maps = normal_maps;
            dcfg.exposure = cfg.post_exposure;
            dcfg.vignette = cfg.post_vignette;
            dcfg.tonemap_aces = static_cast<u32>(tm + 0.5f) == 1u;
            scene::InstanceBatchCull icull;
            icull.frustum = &frustum;
            icull.eye = eye;
            icull.max_distance = instance_max_dist;
            std::vector<scene::InstanceBatch> instance_batches;
            active_scene.build_instance_batches(instance_batches, &icull);
            ok = deferred_->render(*device_, active_scene, frustum, eye, view, proj, window_width,
                                   window_height, dcfg, &deferred_stats_, &instance_batches);
        }
    } else if (active_scene_items_mode()) {
        const mat4 proj = mat4::perspective(
            radians(fov), static_cast<f32>(window_width) / static_cast<f32>(window_height), 0.1f,
            100.0f);
        const mat4 view = mat4::look_at(eye, target, {0.0f, 1.0f, 0.0f});
        world::Frustum frustum;
        frustum.set_from_view_proj(proj * view);
        std::vector<scene::RenderItem> items;
        active_scene.build_render_list(frustum, eye, items);
        scene::InstanceBatchCull icull;
        icull.frustum = &frustum;
        icull.eye = eye;
        icull.max_distance = instance_max_dist;
        std::vector<scene::InstanceBatch> instance_batches;
        active_scene.build_instance_batches(instance_batches, &icull);
        device_->bind_framebuffer(kInvalidHandle);
        device_->set_viewport(0, 0, window_width, window_height);
        device_->clear(cfg.clear_color[0], cfg.clear_color[1], cfg.clear_color[2],
                       cfg.clear_color[3]);
        ok = render::render_scene_items(*device_, active_scene, items, proj * view,
                                        mesh_pipelines_);
        ok = render::render_instance_batches(*device_, active_scene, instance_batches,
                                             proj * view, mesh_pipelines_) &&
             ok;
    } else {
        render::CameraView camera;
        camera.eye = eye;
        camera.target = target;
        camera.fov_deg = fov;
        ok = render::render_frame(*device_, legacy_, cfg, camera, window_width, window_height,
                                  time_sec, frame_out);
    }
    if (timing && device_->end_gpu_timer(frame_timers_[timer_slot])) {
        pending_timer_index_ = timer_slot;
        has_pending_timer_ = true;
    }
    return ok;
}

bool Engine::render_scene_view(const SceneViewDesc &desc, u32 width, u32 height)
{
    OCTA_SHADOW_CALL();
    if (!graphics_ready_ || !device_ || !scene_manager_ || width == 0 || height == 0)
        return false;
    scene::Scene *sc = desc.scene.empty()
        ? scene_manager_->active()
        : scene_manager_->find_scene(desc.scene);
    if (!sc) return false;
    if (desc.near_z <= 0.0f || desc.far_z <= desc.near_z || desc.fov_deg <= 0.0f) return false;
    const f32 aspect = static_cast<f32>(width) / static_cast<f32>(height);
    const mat4 proj = mat4::perspective(radians(desc.fov_deg), aspect, desc.near_z, desc.far_z);
    const mat4 view = mat4::look_at(desc.eye, desc.target, {0.0f, 1.0f, 0.0f});
    world::Frustum frustum;
    frustum.set_from_view_proj(proj * view);
    std::vector<scene::RenderItem> items;
    sc->build_render_list(frustum, desc.eye, items);
    if (desc.clear_depth_first) {
        device_->bind_framebuffer(kInvalidHandle);
        device_->clear_depth();
    }
    device_->bind_framebuffer(kInvalidHandle);
    device_->set_viewport(0, 0, width, height);
    bool ok = render::render_scene_items(*device_, *sc, items, proj * view, mesh_pipelines_);
    if (desc.render_instances) {
        f32 instance_max_dist = 0.0f;
        config_.get_float("render.instance_max_distance", instance_max_dist);
        scene::InstanceBatchCull icull;
        icull.frustum = &frustum;
        icull.eye = desc.eye;
        icull.max_distance = instance_max_dist;
        std::vector<scene::InstanceBatch> batches;
        sc->build_instance_batches(batches, &icull);
        ok = render::render_instance_batches(*device_, *sc, batches, proj * view,
                                             mesh_pipelines_) &&
             ok;
    }
    return ok;
}

void Engine::shutdown()
{
    hot_reload_.clear();
    if (graphics_ready_ && device_) {
        if (deferred_) {
            deferred_->shutdown(*device_);
            deferred_.reset();
        }
        if (visibility_) {
            visibility_->shutdown(*device_);
            visibility_.reset();
        }
        destroy_textures(*device_, cube_lm_textures_);
        destroy_textures(*device_, cube_dir_textures_);
        cube_slot_textures_.clear();
        for (rhi::GpuTimerHandle &t : frame_timers_) {
            if (t != kInvalidHandle) {
                device_->destroy_gpu_timer(t);
                t = kInvalidHandle;
            }
        }
        frame_timer_index_ = 0;
        pending_timer_index_ = 0;
        has_pending_timer_ = false;
        render::destroy_mesh_pipelines(*device_, mesh_pipelines_);
        render::destroy_scene(*device_, legacy_);
    }
    deferred_.reset();
    deferred_stats_ = render::DeferredStats{};
    last_gpu_frame_ms_ = 0.0f;
    mesh_pipelines_ = render::MeshMaterialPipelines{};
    legacy_ = render::LegacyScene{};
    editor_ = nullptr;
    scene_editors_.clear();
    scene_items_mode_.clear();
    scene_manager_.reset();
    resources_.reset();
    if (device_) {
        device_->shutdown();
        device_.reset();
    }
    window_.destroy();
    graphics_ready_ = false;
    runtime_.reset();
    pending_scene_path_.clear();
    pending_world_path_.clear();
    pending_cube_demo_ = false;
    cube_world_.reset();
    cube_pvs_.reset();
    cube_baker_.reset();
    cube_lightmaps_ = world::LightmapSet{};
    cube_lights_.clear();
    cube_active_ = false;
    last_cube_stats_ = render::CubeRenderStats{};
    vfs_.reset();
    // 日志文件由 main / 进程统一管理生命周期；Engine::shutdown 不再关闭全局日志文件，
    // 保证调用方在引擎关闭后仍可把汇总结果写入 --log 文件。
    initialized_ = false;
}

}  // namespace octa::app
