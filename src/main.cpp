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
#include "security/security.h"
#include "verify/verify.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

using namespace octa;

namespace {

void print_usage()
{
    std::printf(
        "usage: octa [--frames N] [--script PATH] [--hot-reload] [--verify] [--self-test]\n"
        "            [--no-script] [--verify-engine] [--editor] [--cfg PATH] [--scene PATH]\n"
        "            [--layout PATH] [--ui PATH] [--lang CODE]\n"
        "            [--assets DIR] [--log PATH] [--ogz PATH] [--cube-world PATH]\n"
        "            [--cube-demo] [--security-lab] [--help]\n"
        "  --frames N    render N frames then exit (0 = until window closed)\n"
        "  --security-lab  manual Cheat Engine testbed for security primitives\n"
        "  --script P    qot scene module path (default: <exe dir>\\scene_module.dll)\n"
        "  --hot-reload  poll cfg/scene/layout/ui files (and qot module) and hot reload on change\n"
        "  --verify      deterministic render/readback + RHI negative + feature checks\n"
        "                (with --no-script: skip qot checks and never load qot/bridge DLLs)\n"
        "  --verify-engine  standalone child-process check of Engine C++ graphics + commands\n"
        "  --self-test   run CPU math/config/BIH/input self-test without creating a window\n"
        "  --no-script   C++ main API path: do not load qot or bridge DLL at all\n"
        "  --editor      with --no-script: draw editor UI overlay and handle editor shortcuts\n"
        "  --cfg P       load config file into ConfigRegistry (overrides qot config too)\n"
        "  --scene P     load .octascene file into Scene\n"
        "  --layout P    load .octalayout declarative scene layout into Scene\n"
        "  --ui P        load .ui declarative UI text/palette/layout\n"
        "  --lang CODE   UI language code (en / zh, default: ui.language)\n"
        "  --assets DIR  asset root directory (default: <exe>/../assets or <exe>/assets)\n"
        "  --log P       write log to file\n"
        "  --ogz P       with --no-script: load Sauerbraten .ogz map (read-only) + built-in lightmaps\n"
        "  --cube-world P  alias of --ogz\n"
        "  --cube-demo   with --no-script: built-in cube world with PVS + baked lightmaps\n");
}

// 手动 CE 试验台：仅用于开发者本地实测安全原语，非自动测试，不加载 qot/窗口/GL。
// 会打印试验目标地址与当前密封值以便观察；真实游戏切勿输出明文值或内部地址。
bool run_security_lab(i32 max_frames)
{
    using namespace octa::security;

    void *integrity_buf = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    void *sentinel_buf = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!integrity_buf || !sentinel_buf) {
        std::printf("[security-lab] VirtualAlloc failed\n");
        if (integrity_buf) VirtualFree(integrity_buf, 0, MEM_RELEASE);
        if (sentinel_buf) VirtualFree(sentinel_buf, 0, MEM_RELEASE);
        return false;
    }

    SealedState<i32> health;
    health.init(100);
    DecoyField decoys;
    decoys.init(6, 80, 160);
    SecurityMonitor monitor;
    IntegrityGuard guard;
    PageSentinel sentinel;
    TimingProbe timing;

    for (std::size_t i = 0; i < 4096; ++i) {
        static_cast<u8 *>(integrity_buf)[i] = static_cast<u8>(i * 13 + 7);
    }
    guard.add_region(100, integrity_buf, 4096, 64);
    sentinel.install(sentinel_buf, 4096, true);

    EnvironmentProbe::capture_baseline();

    std::uintptr_t cells[decltype(health)::kCells] = {};
    health.cell_addresses(cells, decltype(health)::kCells);
    std::printf("[security-lab] pid=%u (attach Cheat Engine to this PID)\n",
                EnvironmentProbe::process_id());
    std::printf("[security-lab] sealed cells (%zu total, quorum=%zu, roles shuffled every 5 frames):\n",
                decltype(health)::kCells, decltype(health)::kQuorum);
    for (std::size_t i = 0; i < decltype(health)::kCells; ++i) {
        std::printf("[security-lab]   cell[%zu]=0x%llX\n", i,
                    static_cast<unsigned long long>(cells[i]));
    }
    for (u32 i = 0; i < decoys.count(); ++i) {
        std::printf("[security-lab] decoy[%u]=%u addr=0x%llX\n", i, decoys.value(i),
                    static_cast<unsigned long long>(
                        reinterpret_cast<std::uintptr_t>(decoys.address_of(i))));
    }
    std::printf("[security-lab] integrity=0x%llX sentinel=0x%llX\n",
                static_cast<unsigned long long>(
                    reinterpret_cast<std::uintptr_t>(integrity_buf)),
                static_cast<unsigned long long>(
                    reinterpret_cast<std::uintptr_t>(sentinel_buf)));
    std::fflush(stdout);

    i32 frame = 0;
    u32 last_sentinel_hits = 0;
    u32 last_flags = 0;
    bool ok = true;
    while (true) {
        bool sealed_tamper = false;
        i32 health_value = 0;
        u32 sus_mod = 0, sus_win = 0, rwx_pages = 0, assess_score = 0, assess = 0;
        const double t0 = TimingProbe::now_micros();
        {
            OCTA_SHADOW_CALL();
            health_value = health.get(sealed_tamper);
            if (sealed_tamper) {
                monitor.report(EventKind::SealedTamper, Severity::High, "health", cells[0]);
            }
            if ((frame % 5) == 0) health.rotate();

            TamperReport rep;
            guard.check_rolling(8, rep);
            if (rep.tampered) {
                monitor.report(EventKind::IntegrityMismatch, Severity::High, "region",
                               reinterpret_cast<u64>(integrity_buf) + rep.byte_offset,
                               rep.block_index);
                guard.update_region_snapshot(100);
            }

            GuardHit hit;
            sentinel.consume_hit(hit);
            if (sentinel.hit_count() != last_sentinel_hits) {
                last_sentinel_hits = sentinel.hit_count();
                monitor.report(EventKind::GuardPageHit, Severity::High, "sentinel",
                               hit.rip, hit.address);
            }

            u32 decoy_touched = 0;
            if (decoys.check_tamper(decoy_touched)) {
                monitor.report(EventKind::DecoyTouched, Severity::Warn, "decoy",
                               reinterpret_cast<u64>(decoys.address_of(decoy_touched)),
                               decoy_touched);
            }
        }
        timing.push(TimingProbe::now_micros() - t0);
        double median = 0.0, mad = 0.0;
        if (timing.anomalous(median, mad)) {
            monitor.report(EventKind::TimingAnomaly, Severity::Warn, "frame", 0,
                           static_cast<u64>(median * 1000.0));
            timing.reset();
        }

        if ((frame % 10) == 0) {
            const EnvironmentReport env = EnvironmentProbe::scan();
            sus_mod = env.suspicious_modules;
            sus_win = env.suspicious_windows;
            rwx_pages = env.new_rwx_pages;
            assess_score = env.assessment_score;
            assess = static_cast<u32>(env.assessment);
            // 单一弱特征只作 Observation 记录，不扣分；仅在组合证据达阈值时上报事件
            const bool credible = env.assessment >= Assessment::Suspicious;
            const u32 seen_env = monitor.flags();
            if (credible && sus_mod &&
                !(seen_env & static_cast<u32>(EventKind::SuspiciousModule))) {
                monitor.report(EventKind::SuspiciousModule, Severity::Warn, "module");
            }
            if (credible && sus_win &&
                !(seen_env & static_cast<u32>(EventKind::SuspiciousWindow))) {
                monitor.report(EventKind::SuspiciousWindow, Severity::Warn, "window");
            }
            if (credible && rwx_pages &&
                !(seen_env & static_cast<u32>(EventKind::ExecutablePrivatePage))) {
                monitor.report(EventKind::ExecutablePrivatePage, Severity::Info, "rwx");
            }
        }

        const DebugProbeResult dbg = DebugRegisterProbe::scan_current_thread();
        const u32 seen = monitor.flags();
        if (dbg.hardware_breakpoints &&
            !(seen & static_cast<u32>(EventKind::HardwareBreakpoint))) {
            monitor.report(EventKind::HardwareBreakpoint, Severity::Critical, "dr7", dbg.dr7,
                           dbg.active_slots);
        }
        if ((dbg.debugger_present || dbg.remote_debugger || dbg.debug_port) &&
            !(seen & static_cast<u32>(EventKind::DebuggerAttached))) {
            monitor.report(EventKind::DebuggerAttached, Severity::Critical, "debugger", 0);
        }
        const u32 flags = monitor.flags();
        if (flags != last_flags) {
            last_flags = flags;
            std::printf("[security-lab] EVENT flags=0x%X trust=%u policy=%u\n", flags,
                        monitor.trust_score(), static_cast<u32>(monitor.policy()));
            std::fflush(stdout);
        }
        std::printf("[security-lab] f=%d health=%d sealed_tamper=%d healed=%u unrec=%u "
                    "sentinel_hits=%u dbg=%d dr=%d active_slots=%u sus_mod=%u sus_win=%u "
                    "rwx_delta=%u assess=%u score=%u trust=%u events=%zu policy=%u\n",
                    frame, health_value, sealed_tamper ? 1 : 0, health.recovered_count(),
                    health.unrecoverable_count(), sentinel.hit_count(),
                    dbg.debugger_present || dbg.remote_debugger || dbg.debug_port ? 1 : 0,
                    dbg.hardware_breakpoints ? 1 : 0, dbg.active_slots,
                    sus_mod, sus_win, rwx_pages, assess, assess_score,
                    monitor.trust_score(), monitor.event_count(),
                    static_cast<u32>(monitor.policy()));
        std::fflush(stdout);

        ++frame;
        if (max_frames > 0 && frame >= max_frames) break;
        Sleep(200);
    }

    sentinel.uninstall();
    guard.clear();
    VirtualFree(integrity_buf, 0, MEM_RELEASE);
    VirtualFree(sentinel_buf, 0, MEM_RELEASE);
    std::printf("[security-lab] finished OK (frames=%d, events=%zu)\n", frame,
                monitor.event_count());
    return ok;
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
        if (!engine.has_editor() || !ui_renderer.init(engine.device(), engine.font_desc())) {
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
        if (engine.hot_reload_enabled()) {
            engine.poll_hot_reload();
        } else if (engine.resources().poll_changes()) {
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
            ui_renderer.bind_font(ui_draw);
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
    bool cube_demo = false;
    bool security_lab = false;
    std::string script_path, cfg_path, scene_path, layout_path, ui_path;
    std::string assets_dir, log_path, world_path, lang;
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
                   std::strcmp(argv[i], "--layout") == 0 ||
                   std::strcmp(argv[i], "--ui") == 0 ||
                   std::strcmp(argv[i], "--lang") == 0 ||
                   std::strcmp(argv[i], "--assets") == 0 ||
                   std::strcmp(argv[i], "--log") == 0 ||
                   std::strcmp(argv[i], "--ogz") == 0 ||
                   std::strcmp(argv[i], "--cube-world") == 0) {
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
            else if (arg == "--layout") layout_path = value;
            else if (arg == "--ui") ui_path = value;
            else if (arg == "--lang") lang = value;
            else if (arg == "--assets") assets_dir = value;
            else if (arg == "--ogz" || arg == "--cube-world") world_path = value;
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
        } else if (std::strcmp(argv[i], "--cube-demo") == 0) {
            cube_demo = true;
        } else if (std::strcmp(argv[i], "--security-lab") == 0) {
            security_lab = true;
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
    if (security_lab) {
        return run_security_lab(max_frames) ? 0 : 1;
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
    desc.layout_path = layout_path;
    desc.ui_path = ui_path;
    desc.assets_dir = assets_dir;
    desc.log_path = log_path;
    desc.world_path = world_path;
    desc.cube_demo = cube_demo;
    desc.hot_reload = hot_reload;
    desc.language = lang;

    if ((!world_path.empty() || cube_demo) && !no_script) {
        log(LogLevel::Error, "--ogz/--cube-demo require --no-script (C++ main API path)");
        return 2;
    }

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
    if (!lang.empty()) qot_config.set_string("ui.language", lang.c_str());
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
