#include "script/scene_config.h"

#include "core/command.h"
#include "core/config.h"
#include "core/log.h"
#include "platform/paths.h"
#include "script/qot_host.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <string>

namespace octa::script {

namespace {

using SinkFn = void (*)(int kind, const char *key, double num, const char *str, void *user);
using SetSinkFn = void (*)(SinkFn sink, void *user);
using SetHostNumberFn = void (*)(const char *key, double value);
using CvarNumFn = double (*)(const char *key, void *user);
using CvarStrFn = int (*)(const char *key, char *buf, int cap, void *user);
using ExecFn = int (*)(const char *cmd, void *user);
using SetCvarGettersFn = void (*)(CvarNumFn, CvarStrFn, void *);
using SetExecFn = void (*)(ExecFn, void *);

constexpr int kKindNumber = 0;
constexpr int kKindString = 1;
constexpr int kKindLog = 2;
constexpr int kKindCvarNum = 3;
constexpr int kKindCvarStr = 4;

// 进程内全局递增，保证多个 SceneRuntime 实例（主运行时 + verify 热重载测试）临时副本路径不冲突
u32 g_script_temp_counter = 0;

struct Collector {
    std::map<std::string, double> numbers;
    std::map<std::string, std::string> strings;
    u32 log_count = 0;
};

u64 fnv1a_file(const std::string &path, bool &ok)
{
    ok = false;
    std::FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) return 0;
    u64 hash = 1469598103934665603ull;
    u64 total = 0;
    u8 buf[4096];
    std::size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
        total += static_cast<u64>(n);
        for (std::size_t i = 0; i < n; ++i) {
            hash ^= static_cast<u64>(buf[i]);
            hash *= 1099511628211ull;
        }
    }
    const bool read_ok = std::ferror(f) == 0;
    std::fclose(f);
    if (!read_ok) return 0;
    hash ^= total;
    hash *= 1099511628211ull;
    ok = true;
    return hash;
}

bool validate_collector(const Collector &collector, SceneConfig &out, const char *tag)
{
    SceneConfig cfg;
    bool ok = true;

    auto require_str = [&](const char *key, std::string &value) -> bool {
        auto it = collector.strings.find(key);
        if (it == collector.strings.end()) {
            log(LogLevel::Error, "qot config[%s]: missing string key '%s'", tag, key);
            ok = false;
            return false;
        }
        value = it->second;
        return true;
    };

    auto require_num = [&](const char *key, f32 &value) -> bool {
        auto it = collector.numbers.find(key);
        if (it == collector.numbers.end()) {
            log(LogLevel::Error, "qot config[%s]: missing numeric key '%s'", tag, key);
            ok = false;
            return false;
        }
        if (!std::isfinite(it->second)) {
            log(LogLevel::Error, "qot config[%s]: key '%s' is not finite", tag, key);
            ok = false;
            return false;
        }
        value = static_cast<f32>(it->second);
        return true;
    };

    auto require_u32 = [&](const char *key, u32 min_value, u32 max_value, u32 &value) -> bool {
        auto it = collector.numbers.find(key);
        if (it == collector.numbers.end()) {
            log(LogLevel::Error, "qot config[%s]: missing numeric key '%s'", tag, key);
            ok = false;
            return false;
        }
        const double raw = it->second;
        if (!std::isfinite(raw) || raw != std::floor(raw) ||
            raw < static_cast<double>(min_value) || raw > static_cast<double>(max_value)) {
            log(LogLevel::Error,
                "qot config[%s]: key '%s' value %.3f invalid (integer in [%u, %u] required)",
                tag, key, raw, static_cast<unsigned>(min_value), static_cast<unsigned>(max_value));
            ok = false;
            return false;
        }
        value = static_cast<u32>(raw);
        return true;
    };

    auto optional_num = [&](const char *key, f32 min_value, f32 max_value, f32 &value) -> bool {
        auto it = collector.numbers.find(key);
        if (it == collector.numbers.end()) return true;
        const double raw = it->second;
        if (!std::isfinite(raw) || raw < static_cast<double>(min_value) ||
            raw > static_cast<double>(max_value)) {
            log(LogLevel::Error, "qot config[%s]: key '%s' value %.3f out of range [%.2f, %.2f]",
                tag, key, raw, static_cast<double>(min_value), static_cast<double>(max_value));
            ok = false;
            return false;
        }
        value = static_cast<f32>(raw);
        return true;
    };

    auto optional_msaa = [&](const char *key, u32 &value) -> bool {
        auto it = collector.numbers.find(key);
        if (it == collector.numbers.end()) return true;
        const double raw = it->second;
        const bool is_int = std::isfinite(raw) && raw == std::floor(raw);
        if (!is_int || (raw != 1.0 && raw != 2.0 && raw != 4.0 && raw != 8.0)) {
            log(LogLevel::Error, "qot config[%s]: key '%s' value %.3f invalid (1/2/4/8 required)",
                tag, key, raw);
            ok = false;
            return false;
        }
        value = static_cast<u32>(raw);
        return true;
    };

    ok = require_str("window.title", cfg.title) && ok;
    if (ok && cfg.title.empty()) {
        log(LogLevel::Error, "qot config[%s]: 'window.title' must not be empty", tag);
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
        log(LogLevel::Error, "qot config[%s]: 'camera.fov_deg' %.2f out of range (1, 179)",
            tag, cfg.camera_fov_deg);
        ok = false;
    }

    ok = require_num("cube.speed", cfg.cube_speed) && ok;
    ok = require_u32("texture.cells", 1, 64, cfg.texture_cells) && ok;
    ok = require_u32("render.width", 16, 4096, cfg.render_width) && ok;
    ok = require_u32("render.height", 16, 4096, cfg.render_height) && ok;
    ok = require_num("post.vignette", cfg.post_vignette) && ok;
    if (ok && (cfg.post_vignette < 0.0f || cfg.post_vignette > 1.0f)) {
        log(LogLevel::Error, "qot config[%s]: 'post.vignette' %.2f out of range [0, 1]",
            tag, cfg.post_vignette);
        ok = false;
    }

    ok = optional_msaa("render.msaa", cfg.render_msaa) && ok;
    ok = optional_num("post.bloom", 0.0f, 4.0f, cfg.post_bloom) && ok;
    ok = optional_num("post.threshold", 0.0f, 4.0f, cfg.post_threshold) && ok;
    ok = optional_num("post.exposure", 0.05f, 8.0f, cfg.post_exposure) && ok;

    if (!ok) {
        log(LogLevel::Error, "qot config[%s]: validation failed", tag);
        return false;
    }

    out = cfg;
    log(LogLevel::Info,
        "qot scene config applied[%s]: title='%s' window=%ux%u render=%ux%u msaa=%u fov=%.1f cube_speed=%.2f cells=%u vignette=%.2f bloom=%.2f threshold=%.2f exposure=%.2f",
        tag, out.title.c_str(), static_cast<unsigned>(out.window_width),
        static_cast<unsigned>(out.window_height), static_cast<unsigned>(out.render_width),
        static_cast<unsigned>(out.render_height), static_cast<unsigned>(out.render_msaa),
        out.camera_fov_deg, out.cube_speed, static_cast<unsigned>(out.texture_cells),
        out.post_vignette, out.post_bloom, out.post_threshold, out.post_exposure);
    return true;
}

}  // namespace

struct SceneRuntime::Impl {
    HMODULE bridge = nullptr;
    SetSinkFn set_sink = nullptr;
    SetHostNumberFn set_host_number = nullptr;
    SetCvarGettersFn set_cvar_getters = nullptr;
    SetExecFn set_exec = nullptr;
    ConfigRegistry *config = nullptr;
    CommandRegistry *commands = nullptr;
    std::unique_ptr<QotHost> host;
    std::string loaded_temp_path;
    u64 source_fingerprint = 0;
    bool has_fingerprint = false;
    Collector *active_collector = nullptr;
    Collector frame_collector;

    static void sink_entry(int kind, const char *key, double num, const char *str, void *user)
    {
        auto *impl = static_cast<Impl *>(user);
        if (!impl || !impl->active_collector) {
            if (kind == kKindLog && str) {
                log(LogLevel::Info, "[qot] %s", str);
            }
            return;
        }
        Collector &c = *impl->active_collector;
        if (kind == kKindLog) {
            ++c.log_count;
            log(LogLevel::Info, "[qot] %s", str ? str : "(null)");
            return;
        }
        if (!key) return;
        if (kind == kKindNumber || kind == kKindCvarNum) {
            c.numbers[key] = num;
            if (impl->config) {
                char buf[64];
                std::snprintf(buf, sizeof(buf), "%.9g", num);
                impl->config->set_from_string(key, buf);
            }
        } else if (kind == kKindString || kind == kKindCvarStr) {
            const std::string value = str ? str : "";
            c.strings[key] = value;
            if (impl->config) impl->config->set_from_string(key, value.c_str());
        }
    }

    static double bridge_cvar_num(const char *key, void *user)
    {
        auto *impl = static_cast<Impl *>(user);
        if (!impl || !impl->config || !key) return 0.0;
        f64 v = 0.0;
        return impl->config->get_double(key, v) ? v : 0.0;
    }

    static int bridge_cvar_str(const char *key, char *buf, int cap, void *user)
    {
        auto *impl = static_cast<Impl *>(user);
        if (!impl || !impl->config || !key || !buf || cap <= 0) return 0;
        std::string s = impl->config->get_as_string(key);
        if (s.empty()) return 0;
        const int n = static_cast<int>(s.size()) < cap - 1
            ? static_cast<int>(s.size()) : cap - 1;
        std::memcpy(buf, s.c_str(), static_cast<std::size_t>(n));
        buf[n] = '\0';
        return n;
    }

    static int bridge_exec(const char *cmd, void *user)
    {
        auto *impl = static_cast<Impl *>(user);
        if (!impl || !impl->commands || !cmd) return -1;
        std::string out;
        return impl->commands->execute(cmd, out) ? 0 : 1;
    }
};

SceneRuntime::SceneRuntime() : impl_(new Impl()) {}

SceneRuntime::~SceneRuntime()
{
    unload();
    delete impl_;
    impl_ = nullptr;
}

bool SceneRuntime::loaded() const
{
    return impl_ && impl_->host && impl_->host->loaded();
}

void SceneRuntime::bind_host(ConfigRegistry *config, CommandRegistry *commands)
{
    if (!impl_) return;
    impl_->config = config;
    impl_->commands = commands;
}

void SceneRuntime::unload()
{
    if (!impl_) return;
    Impl &d = *impl_;
    if (d.set_sink && d.bridge) d.set_sink(nullptr, nullptr);
    if (d.set_cvar_getters && d.bridge) d.set_cvar_getters(nullptr, nullptr, nullptr);
    if (d.set_exec && d.bridge) d.set_exec(nullptr, nullptr);
    if (d.host) {
        d.host->unload_module();
        d.host.reset();
    }
    if (!d.loaded_temp_path.empty()) {
        platform::remove_file(d.loaded_temp_path);
        d.loaded_temp_path.clear();
    }
    if (d.bridge) {
        FreeLibrary(d.bridge);
        d.bridge = nullptr;
    }
    d.set_sink = nullptr;
    d.set_host_number = nullptr;
    d.set_cvar_getters = nullptr;
    d.set_exec = nullptr;
    d.source_fingerprint = 0;
    d.has_fingerprint = false;
    d.active_collector = nullptr;
    d.frame_collector = Collector{};
    reload_count_ = 0;
    frame_callback_count_ = 0;
    module_path_.clear();
}

bool SceneRuntime::load(const char *module_path, const char *bridge_path, SceneConfig &out_config)
{
    unload();
    if (!module_path || !*module_path) {
        log(LogLevel::Error, "qot runtime: empty module path");
        return false;
    }
    if (!bridge_path || !*bridge_path) {
        log(LogLevel::Error, "qot runtime: empty bridge path");
        return false;
    }
    Impl &d = *impl_;
    module_path_ = platform::absolute_path(module_path);

    d.bridge = LoadLibraryA(bridge_path);
    if (!d.bridge) {
        log(LogLevel::Error, "qot runtime: failed to load bridge DLL '%s' (GetLastError=%lu)",
            bridge_path, static_cast<unsigned long>(GetLastError()));
        unload();
        return false;
    }
    d.set_sink = reinterpret_cast<SetSinkFn>(
        reinterpret_cast<void *>(GetProcAddress(d.bridge, "octa_bridge_set_sink")));
    d.set_host_number = reinterpret_cast<SetHostNumberFn>(
        reinterpret_cast<void *>(GetProcAddress(d.bridge, "octa_bridge_set_host_number")));
    d.set_cvar_getters = reinterpret_cast<SetCvarGettersFn>(
        reinterpret_cast<void *>(GetProcAddress(d.bridge, "octa_bridge_set_cvar_getters")));
    d.set_exec = reinterpret_cast<SetExecFn>(
        reinterpret_cast<void *>(GetProcAddress(d.bridge, "octa_bridge_set_exec_fn")));
    if (!d.set_sink || !d.set_host_number || !d.set_cvar_getters || !d.set_exec) {
        log(LogLevel::Error,
            "qot runtime: bridge DLL missing exports (set_sink=%s set_host_number=%s "
            "set_cvar_getters=%s set_exec=%s)",
            d.set_sink ? "ok" : "missing", d.set_host_number ? "ok" : "missing",
            d.set_cvar_getters ? "ok" : "missing", d.set_exec ? "ok" : "missing");
        unload();
        return false;
    }
    if (d.config || d.commands) {
        d.set_cvar_getters(&Impl::bridge_cvar_num, &Impl::bridge_cvar_str, &d);
        d.set_exec(&Impl::bridge_exec, &d);
    }

    bool fp_ok = false;
    const u64 fp = fnv1a_file(module_path_, fp_ok);
    if (!fp_ok) {
        log(LogLevel::Error, "qot runtime: failed to read module file '%s'", module_path_.c_str());
        unload();
        return false;
    }

    const std::string temp = platform::temp_file_path("octa_script", ++g_script_temp_counter, ".dll");
    if (!CopyFileA(module_path_.c_str(), temp.c_str(), FALSE)) {
        log(LogLevel::Error, "qot runtime: failed to copy module to temp '%s' (GetLastError=%lu)",
            temp.c_str(), static_cast<unsigned long>(GetLastError()));
        unload();
        return false;
    }

    auto host = std::make_unique<QotHost>();
    if (!host->load_module(temp.c_str())) {
        platform::remove_file(temp);
        unload();
        return false;
    }

    d.set_sink(&Impl::sink_entry, &d);
    Collector init_collector;
    d.active_collector = &init_collector;
    const bool run_ok = host->run();
    d.active_collector = nullptr;
    if (!run_ok) {
        log(LogLevel::Error, "qot runtime: script execution failed: %s", module_path_.c_str());
        host->unload_module();
        platform::remove_file(temp);
        unload();
        return false;
    }

    const int clo_count = host->closure_count();
    if (clo_count != 1) {
        log(LogLevel::Error,
            "qot runtime: expected exactly 1 closure for frame callback (on_frame_cb), got %d",
            clo_count);
        host->unload_module();
        platform::remove_file(temp);
        unload();
        return false;
    }

    SceneConfig cfg;
    if (!validate_collector(init_collector, cfg, "load")) {
        host->unload_module();
        platform::remove_file(temp);
        unload();
        return false;
    }

    log(LogLevel::Info, "qot config: received %zu numeric + %zu string entries (%u log messages)",
        init_collector.numbers.size(), init_collector.strings.size(),
        static_cast<unsigned>(init_collector.log_count));

    d.host = std::move(host);
    d.loaded_temp_path = temp;
    d.source_fingerprint = fp;
    d.has_fingerprint = true;
    reload_count_ = 0;
    frame_callback_count_ = 0;
    out_config = cfg;
    log(LogLevel::Info, "qot scene runtime ready: %s (fingerprint=%016llx, frame callback closure=1)",
        module_path_.c_str(), static_cast<unsigned long long>(fp));
    return true;
}

bool SceneRuntime::reload_if_changed(SceneConfig &out_config)
{
    if (!impl_) return false;
    Impl &d = *impl_;
    if (!d.host || !d.bridge || module_path_.empty()) return false;

    bool fp_ok = false;
    const u64 fp = fnv1a_file(module_path_, fp_ok);
    if (!fp_ok) return false;  // 文件暂不可读（可能正在被替换），下次轮询重试
    if (d.has_fingerprint && fp == d.source_fingerprint) return false;

    log(LogLevel::Info, "hot reload: source module changed (%s), reloading...",
        module_path_.c_str());
    const std::string temp = platform::temp_file_path("octa_script", ++g_script_temp_counter, ".dll");
    if (!CopyFileA(module_path_.c_str(), temp.c_str(), FALSE)) {
        log(LogLevel::Warn, "hot reload: failed to copy module to temp '%s' (GetLastError=%lu)",
            temp.c_str(), static_cast<unsigned long>(GetLastError()));
        return false;
    }
    auto host = std::make_unique<QotHost>();
    if (!host->load_module(temp.c_str())) {
        platform::remove_file(temp);
        d.source_fingerprint = fp;
        d.has_fingerprint = true;
        log(LogLevel::Error, "hot reload failed: cannot load module; keeping previous module/config");
        return false;
    }
    Collector init_collector;
    d.active_collector = &init_collector;
    const bool run_ok = host->run();
    d.active_collector = nullptr;
    if (!run_ok) {
        host->unload_module();
        platform::remove_file(temp);
        d.source_fingerprint = fp;
        d.has_fingerprint = true;
        log(LogLevel::Error,
            "hot reload failed: script execution failed; keeping previous module/config");
        return false;
    }
    const int clo_count = host->closure_count();
    if (clo_count != 1) {
        log(LogLevel::Error,
            "hot reload failed: expected exactly 1 closure for frame callback, got %d; keeping previous module/config",
            clo_count);
        host->unload_module();
        platform::remove_file(temp);
        d.source_fingerprint = fp;
        d.has_fingerprint = true;
        return false;
    }
    SceneConfig cfg;
    if (!validate_collector(init_collector, cfg, "hot reload")) {
        host->unload_module();
        platform::remove_file(temp);
        d.source_fingerprint = fp;
        d.has_fingerprint = true;
        log(LogLevel::Error, "hot reload failed: config validation failed; keeping previous module/config");
        return false;
    }

    const std::string old_temp = d.loaded_temp_path;
    d.host->unload_module();
    d.host.reset();
    if (!old_temp.empty()) platform::remove_file(old_temp);

    d.host = std::move(host);
    d.loaded_temp_path = temp;
    d.source_fingerprint = fp;
    d.has_fingerprint = true;
    ++reload_count_;
    frame_callback_count_ = 0;
    out_config = cfg;
    log(LogLevel::Info,
        "hot reload applied: reload #%u title='%s' vignette=%.2f cube_speed=%.2f cells=%u msaa=%u bloom=%.2f threshold=%.2f exposure=%.2f",
        static_cast<unsigned>(reload_count_), cfg.title.c_str(), cfg.post_vignette, cfg.cube_speed,
        static_cast<unsigned>(cfg.texture_cells), static_cast<unsigned>(cfg.render_msaa),
        cfg.post_bloom, cfg.post_threshold, cfg.post_exposure);
    return true;
}

bool SceneRuntime::invoke_frame(double time_sec, double dt_sec, u32 frame_index, u32 window_width,
                                u32 window_height, FrameOutput &out)
{
    if (!impl_) return false;
    Impl &d = *impl_;
    if (!d.host || !d.set_host_number) {
        log(LogLevel::Error, "frame callback: runtime not loaded");
        return false;
    }
    out = FrameOutput{};
    // 宿主 → qot：写入逐帧状态，脚本用 octa_bridge_get_number 读取
    d.set_host_number("host.time", time_sec);
    d.set_host_number("host.dt", dt_sec);
    d.set_host_number("host.frame_index", static_cast<double>(frame_index));
    d.set_host_number("host.width", static_cast<double>(window_width));
    d.set_host_number("host.height", static_cast<double>(window_height));

    d.frame_collector = Collector{};
    d.active_collector = &d.frame_collector;
    double result = 1.0;
    const double args[2] = {time_sec, dt_sec};
    const bool ok = d.host->call_closure(0, args, 2, result);
    d.active_collector = nullptr;
    if (!ok) {
        log(LogLevel::Error, "frame callback: qot on_frame invocation failed");
        return false;
    }
    if (!std::isfinite(result)) {
        log(LogLevel::Error, "frame callback: non-finite return value");
        return false;
    }
    out.cube_speed_multiplier = result;
    auto vit = d.frame_collector.numbers.find("frame.vignette");
    if (vit != d.frame_collector.numbers.end() && std::isfinite(vit->second)) {
        out.has_vignette_override = true;
        out.vignette_override = vit->second;
    }
    out.callback_log_count = d.frame_collector.log_count;
    ++frame_callback_count_;
    return true;
}

bool load_scene_config(const char *module_path, const char *bridge_path, SceneConfig &out)
{
    SceneRuntime runtime;
    SceneConfig cfg;
    if (!runtime.load(module_path, bridge_path, cfg)) return false;
    out = cfg;
    runtime.unload();
    return true;
}

}  // namespace octa::script
