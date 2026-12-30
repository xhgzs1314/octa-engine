#include "app/engine.h"
#include "core/command.h"
#include "core/config.h"
#include "core/frame_clock.h"
#include "core/input.h"
#include "core/log.h"
#include "core/math.h"
#include "platform/paths.h"
#include "platform/window.h"
#include "resource/image.h"
#include "resource/obj_loader.h"
#include "resource/resource_registry.h"
#include "resource/vfs.h"
#include "rhi/gl/gl_device.h"
#include "rhi/rhi.h"
#include "script/qot_host.h"
#include "script/scene_config.h"
#include "render/renderer.h"
#include "world/bih.h"
#include "world/frustum.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <random>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <vector>
#include <zlib.h>

#include "app/demo_scene.h"

namespace octa::app {
using namespace octa;
using namespace octa::render;

constexpr int kKeyEscape = 0x1B;

bool run_demo(const script::SceneConfig &initial_config, script::SceneRuntime &runtime,
              i32 max_frames, bool hot_reload, ConfigRegistry *cfg_registry,
              const std::string &cfg_path)
{
    script::SceneConfig config = initial_config;
    platform::Window window;
    std::unique_ptr<rhi::Device> device;
    if (!init_graphics(window, device, config)) return false;

    LegacyScene scene;
    bool ok = build_scene(*device, config, scene);
    if (ok) {
        OrbitCamera orbit = orbit_from_eye_target(
            {config.camera_eye[0], config.camera_eye[1], config.camera_eye[2]},
            {config.camera_target[0], config.camera_target[1], config.camera_target[2]},
            config.camera_fov_deg);

        const f32 render_scale_x = static_cast<f32>(initial_config.render_width) /
                                   static_cast<f32>(initial_config.window_width);
        const f32 render_scale_y = static_cast<f32>(initial_config.render_height) /
                                   static_cast<f32>(initial_config.window_height);
        u32 last_window_w = window.width();
        u32 last_window_h = window.height();

        i32 frames = 0;
        u32 frame_index = 0;
        FrameClock clock;
        f64 last_reload_poll = FrameClock::now_sec();
        f32 time_sec = 0.0f;
        while (true) {
            if (!window.pump_events()) break;
            const InputState &input = window.input();
            if (input.key_pressed(kKeyEscape)) break;

            const u32 width = window.width();
            const u32 height = window.height();
            if (width == 0 || height == 0) {
                window.swap_buffers();
                continue;
            }

            if (hot_reload) {
                const f64 now = FrameClock::now_sec();
                if (now - last_reload_poll >= 0.2) {
                    last_reload_poll = now;
                    script::SceneConfig reloaded = config;
                    if (runtime.reload_if_changed(reloaded)) {
                        if (cfg_registry && !cfg_path.empty()) {
                            // 重新把脚本配置写入单一事实源，再应用 --cfg 覆盖
                            write_scene_config_to(*cfg_registry, reloaded);
                            if (!cfg_registry->exec_cfg(cfg_path.c_str())) {
                                log(LogLevel::Error, "hot reload: failed to re-apply cfg '%s'",
                                    cfg_path.c_str());
                            } else {
                                reloaded = read_scene_config_from(*cfg_registry);
                            }
                        }
                        const bool targets_changed =
                            reloaded.render_width != config.render_width ||
                            reloaded.render_height != config.render_height ||
                            reloaded.render_msaa != config.render_msaa;
                        const bool cells_changed = reloaded.texture_cells != config.texture_cells;
                        config = reloaded;
                        if (targets_changed) {
                            if (!recreate_offscreen(*device, scene, config.render_width,
                                                    config.render_height, config.render_msaa)) {
                                log(LogLevel::Error, "hot reload: failed to rebuild render targets");
                                ok = false;
                                break;
                            }
                        }
                        if (cells_changed) {
                            if (!rebuild_checker_texture(*device, scene, config.texture_cells)) {
                                log(LogLevel::Error, "hot reload: failed to rebuild checker texture");
                                ok = false;
                                break;
                            }
                        }
                        orbit.fov_deg = config.camera_fov_deg;
                        window.set_title(config.title.c_str());
                        log(LogLevel::Info, "hot reload: demo applied new scene config");
                    }
                }
            }

            if (width != last_window_w || height != last_window_h) {
                const u32 rw = static_cast<u32>(clampf(static_cast<f32>(width) * render_scale_x, 16.0f, 4096.0f));
                const u32 rh = static_cast<u32>(clampf(static_cast<f32>(height) * render_scale_y, 16.0f, 4096.0f));
                if (!recreate_offscreen(*device, scene, rw, rh, config.render_msaa)) {
                    log(LogLevel::Error, "failed to resize offscreen framebuffer on window resize");
                    ok = false;
                    break;
                }
                last_window_w = width;
                last_window_h = height;
            }

            orbit_update(orbit, input);
            const CameraView camera{orbit_eye(orbit), orbit.target, orbit.fov_deg};

            const FrameClock::State clock_state = clock.tick();
            time_sec = static_cast<f32>(clock_state.time_sec);
            const f32 dt_sec = static_cast<f32>(clock_state.dt_sec);

            script::FrameOutput frame_out;
            if (!runtime.invoke_frame(time_sec, dt_sec, frame_index, width, height, frame_out)) {
                log(LogLevel::Error, "run_demo: qot frame callback failed");
                ok = false;
                break;
            }

            if (!render_frame(*device, scene, config, camera, width, height, time_sec, &frame_out)) {
                log(LogLevel::Error, "render_frame failed");
                ok = false;
                break;
            }
            window.swap_buffers();
            ++frames;
            ++frame_index;
            if (max_frames > 0 && frames >= max_frames) break;
        }
        log(LogLevel::Info, "rendered %d frame(s), qot frame callbacks=%llu, hot reloads=%u",
            static_cast<int>(frames),
            static_cast<unsigned long long>(runtime.frame_callback_count()),
            static_cast<unsigned>(runtime.reload_count()));
    } else {
        log(LogLevel::Error, "M5 scene resource creation failed");
    }

    destroy_scene(*device, scene);
    shutdown_graphics(window, device);
    return ok;
}

// ---------------------------------------------------------------------------
// Verify mode: HDR/MSAA/bloom, instancing, textures/samplers, callbacks, hot reload, negatives
// ---------------------------------------------------------------------------


}  // namespace octa::app
