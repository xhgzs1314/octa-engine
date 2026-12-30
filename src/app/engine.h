#pragma once

#include "core/command.h"
#include "core/config.h"
#include "core/frame_clock.h"
#include "editor/editor.h"
#include "io/scene_format.h"
#include "platform/window.h"
#include "render/deferred.h"
#include "render/renderer.h"
#include "resource/resource_registry.h"
#include "resource/vfs.h"
#include "rhi/rhi.h"
#include "scene/scene.h"
#include "scene/scene_manager.h"
#include "script/scene_config.h"

#include <memory>
#include <string>
#include <unordered_map>

namespace octa::app {

// 共享配置辅助（Engine 与 qot 次选路径共用同一事实源）
void register_engine_cvars(ConfigRegistry &config);
script::SceneConfig read_scene_config_from(const ConfigRegistry &config);
void write_scene_config_to(ConfigRegistry &config, const script::SceneConfig &cfg);

struct EngineDesc {
    std::string assets_dir;    // 空则自动解析 <exe>/../assets 或 <exe>/assets
    std::string cfg_path;      // 可选：启动时 exec_cfg
    std::string scene_path;    // 可选：启动时 load_scene(.octascene)
    std::string script_path;   // 可选：覆盖 qot 模块路径
    std::string log_path;      // 可选：日志文件
    bool no_script = false;    // true：完全不加载 qot 与桥 DLL
    bool headless = false;     // true：不创建窗口/GL 上下文（纯 CPU 配置与场景）
};

// C++ 主 API 门面：单一持有配置/命令/帧时钟/VFS/资源/场景/渲染器/窗口/设备/可选 qot 运行时。
// 所有 GPU 与系统资源 RAII 成对释放；无全局可变状态。
class Engine {
public:
    Engine();
    ~Engine();
    Engine(const Engine &) = delete;
    Engine &operator=(const Engine &) = delete;

    bool init(const EngineDesc &desc);
    bool init_graphics(const script::SceneConfig &cfg);
    void shutdown();

    bool load_cfg(const std::string &path);
    bool save_cfg(const std::string &path) const;
    bool load_scene(const std::string &path);
    bool save_scene(const std::string &path) const;
    bool exec_command(const char *line, std::string &out);

    // 从 ConfigRegistry 读取当前配置快照（与 qot 次选共用单一事实源）
    script::SceneConfig read_scene_config() const;
    void apply_scene_config(const script::SceneConfig &cfg);
    // 每帧渲染：优先消费 .octascene 渲染列表，否则走 M5 HDR 多级 bloom 演示链
    bool run_frame(f32 time_sec, const script::FrameOutput *frame_out = nullptr,
                   u32 window_width = 0, u32 window_height = 0);

    ConfigRegistry &config() { return config_; }
    CommandRegistry &commands() { return commands_; }
    FrameClock &clock() { return clock_; }
    resource::Vfs &vfs() { return *vfs_; }
    resource::ResourceRegistry &resources() { return *resources_; }
    scene::Scene &scene() { return *scene_manager_->active(); }
    const scene::Scene &scene() const { return *scene_manager_->active(); }
    scene::SceneManager &scene_manager() { return *scene_manager_; }
    editor::Editor &editor() { return *editor_; }
    bool has_editor() const { return editor_ != nullptr; }
    // 获取/创建指定场景专属 Editor（按场景保留 undo 历史/选择/工具）
    editor::Editor *editor_for_scene(const std::string &name);
    render::DeferredRenderer *deferred_renderer() { return deferred_.get(); }
    const render::DeferredStats &last_deferred_stats() const { return deferred_stats_; }
    f32 last_gpu_frame_ms() const { return last_gpu_frame_ms_; }
    io::SceneMeta &scene_meta() { return meta_; }
    render::LegacyScene &legacy() { return legacy_; }
    platform::Window &window() { return window_; }
    rhi::Device &device() { return *device_; }
    script::SceneRuntime &runtime() { return *runtime_; }
    bool script_loaded() const { return runtime_ && runtime_->loaded(); }
    bool graphics_ready() const { return graphics_ready_; }
    bool scene_file_loaded() const;
    const std::string &assets_dir() const { return assets_dir_; }
    const std::string &default_cfg_path() const { return default_cfg_path_; }
    const std::string &default_scene_path() const { return default_scene_path_; }

private:
    void register_cvars();
    void register_commands();
    void rebind_editor();
    void set_scene_items_mode(const std::string &name, bool enabled);
    bool active_scene_items_mode() const;
    void mark_active_scene_edited();

    ConfigRegistry config_;
    CommandRegistry commands_;
    FrameClock clock_;
    platform::Window window_;
    std::unique_ptr<rhi::Device> device_;
    std::unique_ptr<resource::Vfs> vfs_;
    std::unique_ptr<resource::ResourceRegistry> resources_;
    std::unique_ptr<scene::SceneManager> scene_manager_;
    editor::Editor *editor_ = nullptr;
    std::unordered_map<std::string, std::unique_ptr<editor::Editor>> scene_editors_;
    std::unordered_map<std::string, bool> scene_items_mode_;
    std::unique_ptr<render::DeferredRenderer> deferred_;
    std::unique_ptr<script::SceneRuntime> runtime_;
    render::LegacyScene legacy_;
    render::MeshMaterialPipelines mesh_pipelines_;
    rhi::GpuTimerHandle frame_timers_[2] = {kInvalidHandle, kInvalidHandle};
    u32 frame_timer_index_ = 0;
    u32 pending_timer_index_ = 0;
    bool has_pending_timer_ = false;
    render::DeferredStats deferred_stats_{};
    f32 last_gpu_frame_ms_ = 0.0f;
    io::SceneMeta meta_;
    std::string assets_dir_;
    std::string default_cfg_path_;
    std::string default_scene_path_;
    std::string pending_scene_path_;
    bool graphics_ready_ = false;
    bool initialized_ = false;
};

}  // namespace octa::app
