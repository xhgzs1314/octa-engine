#include "script/scene_config.h"

#include "core/log.h"
#include "script/qot_host.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cmath>
#include <map>
#include <string>

namespace octa::script {

namespace {

using SinkFn = void (*)(int kind, const char *key, double num, const char *str, void *user);
using SetSinkFn = void (*)(SinkFn sink, void *user);

constexpr int kKindNumber = 0;
constexpr int kKindString = 1;
constexpr int kKindLog = 2;

struct Collector {
    std::map<std::string, double> numbers;
    std::map<std::string, std::string> strings;
    u32 log_count = 0;
};

void collect_sink(int kind, const char *key, double num, const char *str, void *user)
{
    auto *collector = static_cast<Collector *>(user);
    if (!collector) return;
    if (kind == kKindNumber) {
        if (key) collector->numbers[key] = num;
    } else if (kind == kKindString) {
        if (key) collector->strings[key] = str ? str : "";
    } else if (kind == kKindLog) {
        ++collector->log_count;
        log(LogLevel::Info, "[qot] %s", str ? str : "(null)");
    }
}

}  // namespace

bool load_scene_config(const char *module_path, const char *bridge_path, SceneConfig &out)
{
    if (!module_path || !*module_path) {
        log(LogLevel::Error, "qot config: empty module path");
        return false;
    }
    if (!bridge_path || !*bridge_path) {
        log(LogLevel::Error, "qot config: empty bridge path");
        return false;
    }

    HMODULE bridge = LoadLibraryA(bridge_path);
    if (!bridge) {
        log(LogLevel::Error, "qot config: failed to load bridge DLL '%s' (GetLastError=%lu)",
            bridge_path, static_cast<unsigned long>(GetLastError()));
        return false;
    }
    auto set_sink = reinterpret_cast<SetSinkFn>(
        reinterpret_cast<void *>(GetProcAddress(bridge, "octa_bridge_set_sink")));
    if (!set_sink) {
        log(LogLevel::Error, "qot config: bridge DLL missing export 'octa_bridge_set_sink'");
        FreeLibrary(bridge);
        return false;
    }

    Collector collector;
    set_sink(&collect_sink, &collector);

    bool run_ok = false;
    {
        QotHost host;
        if (host.load_module(module_path)) {
            run_ok = host.run();
            host.unload_module();
        }
    }

    // 卸载桥前移除 sink，避免卸载顺序问题
    set_sink(nullptr, nullptr);
    FreeLibrary(bridge);

    if (!run_ok) {
        log(LogLevel::Error, "qot config: script execution failed: %s", module_path);
        return false;
    }

    log(LogLevel::Info, "qot config: received %zu numeric + %zu string entries (%u log messages)",
        collector.numbers.size(), collector.strings.size(), static_cast<unsigned>(collector.log_count));

    SceneConfig cfg;
    bool ok = true;

    auto require_str = [&](const char *key, std::string &value) -> bool {
        auto it = collector.strings.find(key);
        if (it == collector.strings.end()) {
            log(LogLevel::Error, "qot config: missing string key '%s'", key);
            ok = false;
            return false;
        }
        value = it->second;
        return true;
    };

    auto require_num = [&](const char *key, f32 &value) -> bool {
        auto it = collector.numbers.find(key);
        if (it == collector.numbers.end()) {
            log(LogLevel::Error, "qot config: missing numeric key '%s'", key);
            ok = false;
            return false;
        }
        if (!std::isfinite(it->second)) {
            log(LogLevel::Error, "qot config: key '%s' is not finite", key);
            ok = false;
            return false;
        }
        value = static_cast<f32>(it->second);
        return true;
    };

    auto require_u32 = [&](const char *key, u32 min_value, u32 max_value, u32 &value) -> bool {
        auto it = collector.numbers.find(key);
        if (it == collector.numbers.end()) {
            log(LogLevel::Error, "qot config: missing numeric key '%s'", key);
            ok = false;
            return false;
        }
        const double raw = it->second;
        if (!std::isfinite(raw) || raw != std::floor(raw) ||
            raw < static_cast<double>(min_value) || raw > static_cast<double>(max_value)) {
            log(LogLevel::Error, "qot config: key '%s' value %.3f invalid (integer in [%u, %u] required)",
                key, raw, static_cast<unsigned>(min_value), static_cast<unsigned>(max_value));
            ok = false;
            return false;
        }
        value = static_cast<u32>(raw);
        return true;
    };

    ok = require_str("window.title", cfg.title) && ok;
    if (ok && cfg.title.empty()) {
        log(LogLevel::Error, "qot config: 'window.title' must not be empty");
        ok = false;
    }
    ok = require_u32("window.width", 64, 4096, cfg.window_width) && ok;
    ok = require_u32("window.height", 64, 4096, cfg.window_height) && ok;

    ok = require_num("clear.r", cfg.clear_color[0]) && ok;
    ok = require_num("clear.g", cfg.clear_color[1]) && ok;
    ok = require_num("clear.b", cfg.clear_color[2]) && ok;
    ok = require_num("clear.a", cfg.clear_color[3]) && ok;

    ok = require_num("camera.eye.x", cfg.camera_eye[0]) && ok;
    ok = require_num("camera.eye.y", cfg.camera_eye[1]) && ok;
    ok = require_num("camera.eye.z", cfg.camera_eye[2]) && ok;
    ok = require_num("camera.target.x", cfg.camera_target[0]) && ok;
    ok = require_num("camera.target.y", cfg.camera_target[1]) && ok;
    ok = require_num("camera.target.z", cfg.camera_target[2]) && ok;
    ok = require_num("camera.fov_deg", cfg.camera_fov_deg) && ok;
    if (ok && (cfg.camera_fov_deg <= 1.0f || cfg.camera_fov_deg >= 179.0f)) {
        log(LogLevel::Error, "qot config: 'camera.fov_deg' %.2f out of range (1, 179)",
            cfg.camera_fov_deg);
        ok = false;
    }

    ok = require_num("cube.speed", cfg.cube_speed) && ok;
    ok = require_u32("texture.cells", 1, 64, cfg.texture_cells) && ok;
    ok = require_u32("render.width", 16, 4096, cfg.render_width) && ok;
    ok = require_u32("render.height", 16, 4096, cfg.render_height) && ok;
    ok = require_num("post.vignette", cfg.post_vignette) && ok;
    if (ok && (cfg.post_vignette < 0.0f || cfg.post_vignette > 1.0f)) {
        log(LogLevel::Error, "qot config: 'post.vignette' %.2f out of range [0, 1]",
            cfg.post_vignette);
        ok = false;
    }

    if (!ok) {
        log(LogLevel::Error, "qot config: validation failed");
        return false;
    }

    out = cfg;
    log(LogLevel::Info,
        "qot scene config applied: title='%s' window=%ux%u render=%ux%u fov=%.1f cube_speed=%.2f cells=%u vignette=%.2f",
        out.title.c_str(), static_cast<unsigned>(out.window_width),
        static_cast<unsigned>(out.window_height), static_cast<unsigned>(out.render_width),
        static_cast<unsigned>(out.render_height), out.camera_fov_deg, out.cube_speed,
        static_cast<unsigned>(out.texture_cells), out.post_vignette);
    return true;
}

}  // namespace octa::script
