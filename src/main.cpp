#include "app/demo_scene.h"
#include "app/engine.h"
#include "core/command.h"
#include "core/config.h"
#include "core/frame_clock.h"
#include "core/input.h"
#include "core/log.h"
#include "editor/editor.h"
#include "editor/ui.h"
#include "platform/paths.h"
#include "verify/verify.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

using namespace octa;

namespace {

void print_usage()
{
    std::printf(
        "usage: octa [--frames N] [--script PATH] [--hot-reload] [--verify] [--self-test]\n"
        "            [--no-script] [--verify-engine] [--editor] [--cfg PATH] [--scene PATH]\n"
        "            [--assets DIR] [--log PATH] [--help]\n"
        "  --frames N    render N frames then exit (0 = until window closed)\n"
        "  --script P    qot scene module path (default: <exe dir>\\scene_module.dll)\n"
        "  --hot-reload  poll the scene module file and hot reload config/callback on change\n"
        "  --verify      deterministic render/readback + RHI negative + feature checks\n"
        "                (with --no-script: skip qot checks and never load qot/bridge DLLs)\n"
        "  --verify-engine  standalone child-process check of Engine C++ graphics + commands\n"
        "  --self-test   run CPU math/config/BIH/input self-test without creating a window\n"
        "  --no-script   C++ main API path: do not load qot or bridge DLL at all\n"
        "  --editor      with --no-script: draw editor UI overlay and handle editor shortcuts\n"
        "  --cfg P       load config file into ConfigRegistry (overrides qot config too)\n"
        "  --scene P     load .octascene file into Scene\n"
        "  --assets DIR  asset root directory (default: <exe>/../assets or <exe>/assets)\n"
        "  --log P       write log to file\n");
}

bool run_cpp_demo(app::Engine &engine, i32 max_frames, bool editor_ui)
{
    const script::SceneConfig cfg = engine.read_scene_config();
    if (!engine.init_graphics(cfg)) {
        log(LogLevel::Error, "C++ demo: graphics init failed");
        return false;
    }
    editor::UiRenderer ui_renderer;
    editor::UiDrawList ui_draw;
    if (editor_ui) {
        if (!engine.has_editor() || !ui_renderer.init(engine.device())) {
            log(LogLevel::Error, "C++ demo: editor UI init failed");
            engine.shutdown();
            return false;
        }
    }
    constexpr int kKeyEscape = 0x1B;
    FrameClock clock;
    i32 frames = 0;
    bool ok = true;
    while (true) {
        if (!engine.window().pump_events()) break;
        const InputState &input = engine.window().input();
        if (input.key_pressed(kKeyEscape)) break;
        if (editor_ui && engine.has_editor()) {
            engine.editor().handle_shortcut(input);
        }
        const FrameClock::State st = clock.tick();
        if (engine.resources().poll_changes()) {
            log(LogLevel::Info, "C++ demo: hot-reloaded changed resources");
        }
        const u32 w = engine.window().width();
        const u32 h = engine.window().height();
        if (!engine.run_frame(static_cast<f32>(st.time_sec), nullptr, w, h)) {
            log(LogLevel::Error, "C++ demo: frame render failed");
            ok = false;
            break;
        }
        if (editor_ui && engine.has_editor()) {
            editor::UiContext ctx;
            ctx.mouse_x = input.mouse_x();
            ctx.mouse_y = input.mouse_y();
            ctx.mouse_down = input.mouse_down(0);
            ctx.mouse_pressed = input.mouse_pressed(0);
            ui_draw.clear();
            engine.editor().build_ui(ctx, ui_draw, static_cast<f32>(w), static_cast<f32>(h));
            if (!ui_renderer.render(engine.device(), ui_draw, w, h)) {
                log(LogLevel::Error, "C++ demo: editor UI render failed");
                ok = false;
                break;
            }
        }
        engine.window().swap_buffers();
        ++frames;
        if (max_frames > 0 && frames >= max_frames) break;
    }
    if (editor_ui) ui_renderer.shutdown(engine.device());
    if (ok) {
        log(LogLevel::Info, "C++ demo rendered %d frame(s), qot loaded=%d, gpu_ms=%.3f",
            frames, engine.script_loaded() ? 1 : 0, engine.last_gpu_frame_ms());
    }
    return ok;
}

}  // namespace

int main(int argc, char **argv)
{
    log(LogLevel::Info, "octa-engine: M9 unified C++ core + qot secondary");

    i32 max_frames = 0;
    bool self_test = false;
    bool verify_mode = false;
    bool verify_engine = false;
    bool hot_reload = false;
    bool no_script = false;
    bool editor_ui = false;
    std::string script_path, cfg_path, scene_path, assets_dir, log_path;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--frames") == 0) {
            if (i + 1 >= argc) {
                log(LogLevel::Error, "--frames requires a value");
                print_usage();
                return 2;
            }
            const char *value = argv[++i];
            char *end = nullptr;
            const long parsed = std::strtol(value, &end, 10);
            if (!end || *end != '\0' || parsed < 1 || parsed > 1000000) {
                log(LogLevel::Error, "invalid --frames value: %s", value);
                print_usage();
                return 2;
            }
            max_frames = static_cast<i32>(parsed);
        } else if (std::strcmp(argv[i], "--script") == 0 ||
                   std::strcmp(argv[i], "--cfg") == 0 ||
                   std::strcmp(argv[i], "--scene") == 0 ||
                   std::strcmp(argv[i], "--assets") == 0 ||
                   std::strcmp(argv[i], "--log") == 0) {
            const std::string arg = argv[i];
            if (i + 1 >= argc) {
                log(LogLevel::Error, "%s requires a value", arg.c_str());
                print_usage();
                return 2;
            }
            const std::string value = argv[++i];
            if (arg == "--script") script_path = value;
            else if (arg == "--cfg") cfg_path = value;
            else if (arg == "--scene") scene_path = value;
            else if (arg == "--assets") assets_dir = value;
            else log_path = value;
        } else if (std::strcmp(argv[i], "--hot-reload") == 0) {
            hot_reload = true;
        } else if (std::strcmp(argv[i], "--verify") == 0) {
            verify_mode = true;
        } else if (std::strcmp(argv[i], "--verify-engine") == 0) {
            verify_engine = true;
        } else if (std::strcmp(argv[i], "--self-test") == 0) {
            self_test = true;
        } else if (std::strcmp(argv[i], "--no-script") == 0) {
            no_script = true;
        } else if (std::strcmp(argv[i], "--editor") == 0) {
            editor_ui = true;
        } else if (std::strcmp(argv[i], "--help") == 0) {
            print_usage();
            return 0;
        } else {
            log(LogLevel::Error, "unknown argument: %s", argv[i]);
            print_usage();
            return 2;
        }
    }

    if (self_test) {
        return verify::run_self_test() ? 0 : 1;
    }
    if (!log_path.empty()) set_log_file(log_path.c_str());

    const std::string exe_dir = platform::executable_dir();
    const std::string bridge_path = platform::join_path(exe_dir, "octa_bridge.dll");
    const std::string alt_module_path = platform::join_path(exe_dir, "scene_module_alt.dll");
    const std::string assets_root = platform::resolve_assets_dir(assets_dir);

    if (verify_engine) {
        const bool ok = verify::run_verify_engine(assets_root);
        if (ok) {
            log(LogLevel::Info, "verify-engine finished OK");
            return 0;
        }
        log(LogLevel::Error, "verify-engine failed");
        return 1;
    }

    if (script_path.empty()) {
        script_path = platform::join_path(exe_dir, "scene_module.dll");
    } else {
        script_path = platform::absolute_path(script_path);
    }

    // C++ 主路径独立验证：--no-script --verify 不加载 qot/桥 DLL
    if (no_script && verify_mode) {
        const bool ok = verify::run_verify(script::SceneConfig{}, nullptr, "", "", "",
                                           assets_root);
        if (ok) {
            log(LogLevel::Info, "M9 verify (no-script C++ path) finished OK");
            return 0;
        }
        log(LogLevel::Error, "M9 verify (no-script C++ path) failed");
        return 1;
    }

    app::EngineDesc desc;
    desc.no_script = no_script;
    desc.script_path = script_path;
    desc.cfg_path = cfg_path;
    desc.scene_path = scene_path;
    desc.assets_dir = assets_dir;
    desc.log_path = log_path;

    if (no_script) {
        app::Engine engine;
        if (!engine.init(desc)) {
            log(LogLevel::Error, "C++ engine init failed");
            return 1;
        }
        const bool ok = run_cpp_demo(engine, max_frames, editor_ui);
        engine.shutdown();
        if (ok) {
            log(LogLevel::Info, "M9 C++ demo finished OK");
            return 0;
        }
        log(LogLevel::Error, "M9 C++ demo failed");
        return 1;
    }

    ConfigRegistry qot_config;
    CommandRegistry qot_commands;
    app::register_engine_cvars(qot_config);
    script::SceneConfig config;
    script::SceneRuntime runtime;
    runtime.bind_host(&qot_config, &qot_commands);
    if (!runtime.load(script_path.c_str(), bridge_path.c_str(), config)) {
        log(LogLevel::Error, "failed to load scene config from qot module: %s",
            script_path.c_str());
        runtime.unload();
        return 1;
    }
    if (verify_mode) {
        const bool ok = verify::run_verify(config, &runtime, bridge_path, script_path,
                                           alt_module_path, assets_root);
        runtime.unload();
        if (ok) {
            log(LogLevel::Info, "M9 verify finished OK");
            return 0;
        }
        log(LogLevel::Error, "M9 verify failed");
        return 1;
    }
    // qot 路径的 --cfg 覆盖：脚本配置先写入 ConfigRegistry，再执行 cfg 文件
    if (!cfg_path.empty() && !qot_config.exec_cfg(cfg_path.c_str())) {
        log(LogLevel::Error, "failed to apply --cfg '%s' on qot config", cfg_path.c_str());
        runtime.unload();
        return 1;
    }
    config = app::read_scene_config_from(qot_config);
    log(LogLevel::Info,
        "qot effective config (cfg='%s'): title='%s' window=%ux%u render=%ux%u msaa=%u fov=%.1f cube_speed=%.2f cells=%u vignette=%.2f bloom=%.2f threshold=%.2f exposure=%.2f",
        cfg_path.empty() ? "(none)" : cfg_path.c_str(), config.title.c_str(),
        static_cast<unsigned>(config.window_width), static_cast<unsigned>(config.window_height),
        static_cast<unsigned>(config.render_width), static_cast<unsigned>(config.render_height),
        static_cast<unsigned>(config.render_msaa), config.camera_fov_deg, config.cube_speed,
        static_cast<unsigned>(config.texture_cells), config.post_vignette, config.post_bloom,
        config.post_threshold, config.post_exposure);
    if (editor_ui) {
        log(LogLevel::Warn,
            "--editor is only available on the --no-script C++ main API path; ignoring on qot legacy demo");
    }

    const bool ok = app::run_demo(config, runtime, max_frames, hot_reload, &qot_config, cfg_path);
    runtime.unload();
    if (ok) {
        log(LogLevel::Info, "M9 demo finished OK");
        return 0;
    }
    log(LogLevel::Error, "M9 demo failed");
    return 1;
}
