#include "app/engine.h"
#include "core/log.h"
#include "platform/paths.h"
#include "rhi/gl/gl_device.h"
#include "world/frustum.h"

#include <algorithm>
#include <cstdlib>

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
              "scene.save scene.create scene.switch scene.destroy scene.list texture.reload "
              "script.reload entity.create entity.destroy entity.move entity.select editor.undo "
              "editor.redo prefab.save prefab.spawn";
        log(LogLevel::Info, "%s", out.c_str());
        return true;
    });
    add("config.write", "s", [](const std::vector<std::string> &args, void *user,
                                std::string &out) {
        auto *e = static_cast<Engine *>(user);
        const std::string path = args[1].empty() ? e->default_cfg_path_ : args[1];
        out = path;
        return e->config_.write_cfg(path.c_str());
    });
    add("config.reload", "", [](const std::vector<std::string> &, void *user,
                                std::string &out) {
        auto *e = static_cast<Engine *>(user);
        out = e->default_cfg_path_;
        return e->config_.exec_cfg(e->default_cfg_path_.c_str());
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
        if (!e->scene_manager_->create_scene(args[1]) ||
            !e->scene_manager_->set_active(args[1])) {
            out = "failed to create scene: " + args[1];
            return false;
        }
        e->set_scene_items_mode(args[1], true);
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
        if (!e->scene_manager_ || !e->scene_manager_->destroy_scene(args[1])) {
            out = "failed to destroy scene: " + args[1];
            return false;
        }
        e->scene_editors_.erase(args[1]);
        e->scene_items_mode_.erase(args[1]);
        e->rebind_editor();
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

    if (!desc.cfg_path.empty() && !load_cfg(desc.cfg_path)) return false;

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
    editor::Editor *ptr = ed.get();
    scene_editors_.emplace(name, std::move(ed));
    return ptr;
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
    return it == scene_items_mode_.end() ? false : it->second;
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
    return true;
}

bool Engine::load_cfg(const std::string &path)
{
    return config_.exec_cfg(path.c_str());
}

bool Engine::save_cfg(const std::string &path) const
{
    return config_.write_cfg(path.c_str());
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
        set_scene_items_mode(scene_manager_->active_name(), true);
        apply_scene_config(read_scene_config());
    }
    return ok;
}

bool Engine::save_scene(const std::string &path) const
{
    if (!scene_manager_ || !scene_manager_->active()) return false;
    return io::save_scene(path, *scene_manager_->active(), meta_);
}

bool Engine::exec_command(const char *line, std::string &out)
{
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

bool Engine::run_frame(f32 time_sec, const script::FrameOutput *frame_out,
                       u32 window_width, u32 window_height)
{
    if (!graphics_ready_ || !device_ || !scene_manager_ || !scene_manager_->active()) return false;
    const script::SceneConfig cfg = read_scene_config();
    if (window_width == 0) window_width = std::max(1u, window_.width());
    if (window_height == 0) window_height = std::max(1u, window_.height());
    f32 tm = 0.0f;
    if (config_.get_float("post.tonemap", tm)) legacy_.tonemap_mode = static_cast<u32>(tm);
    f32 defer_flag = 0.0f;
    config_.get_float("render.deferred", defer_flag);
    f32 shadow_flag = 1.0f;
    config_.get_float("render.shadows", shadow_flag);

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
            if (tr) eye = tr->position;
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
    if (defer_flag > 0.5f) {
        if (!deferred_) {
            deferred_.reset(new render::DeferredRenderer());
            if (!deferred_->init(*device_, window_width, window_height, 512)) {
                deferred_.reset();
                log(LogLevel::Error, "engine: deferred renderer init failed");
            }
        } else if (deferred_->width() != window_width || deferred_->height() != window_height) {
            if (!deferred_->resize(*device_, window_width, window_height)) {
                log(LogLevel::Error, "engine: deferred renderer resize failed");
            }
        }
        if (deferred_ && deferred_->initialized()) {
            const mat4 proj = mat4::perspective(
                radians(fov), static_cast<f32>(window_width) / static_cast<f32>(window_height),
                0.1f, 100.0f);
            const mat4 view = mat4::look_at(eye, target, {0.0f, 1.0f, 0.0f});
            world::Frustum frustum;
            frustum.set_from_view_proj(proj * view);
            render::DeferredConfig dcfg;
            for (int i = 0; i < 4; ++i) dcfg.clear_color[i] = cfg.clear_color[i];
            dcfg.shadow_size = 512;
            dcfg.shadows = shadow_flag > 0.5f;
            dcfg.normal_maps = true;
            dcfg.exposure = cfg.post_exposure;
            dcfg.vignette = cfg.post_vignette;
            dcfg.tonemap_aces = static_cast<u32>(tm + 0.5f) == 1u;
            ok = deferred_->render(*device_, active_scene, frustum, eye, view, proj, window_width,
                                   window_height, dcfg, &deferred_stats_);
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
        device_->bind_framebuffer(kInvalidHandle);
        device_->set_viewport(0, 0, window_width, window_height);
        device_->clear(cfg.clear_color[0], cfg.clear_color[1], cfg.clear_color[2],
                       cfg.clear_color[3]);
        ok = render::render_scene_items(*device_, active_scene, items, proj * view,
                                        mesh_pipelines_);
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

void Engine::shutdown()
{
    if (graphics_ready_ && device_) {
        if (deferred_) {
            deferred_->shutdown(*device_);
            deferred_.reset();
        }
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
    vfs_.reset();
    // 日志文件由 main / 进程统一管理生命周期；Engine::shutdown 不再关闭全局日志文件，
    // 保证调用方在引擎关闭后仍可把汇总结果写入 --log 文件。
    initialized_ = false;
}

}  // namespace octa::app
