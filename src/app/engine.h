#pragma once

#include "config/hot_reload.h"
#include "config/scene_layout.h"
#include "config/ui_layout.h"
#include "core/command.h"
#include "core/config.h"
#include "core/frame_clock.h"
#include "editor/editor.h"
#include "editor/font.h"
#include "i18n/localization.h"
#include "io/scene_format.h"
#include "platform/system.h"
#include "platform/window.h"
#include "render/deferred.h"
#include "render/renderer.h"
#include "resource/resource_registry.h"
#include "resource/vfs.h"
#include "rhi/rhi.h"
#include "scene/scene.h"
#include "scene/scene_manager.h"
#include "script/scene_config.h"
#include "world/cube_world.h"
#include "world/lightmap.h"
#include "world/ogz_loader.h"
#include "world/pvs.h"
#include "world/visibility.h"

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
    std::string cfg_path;      // 可选：启动时载入 cfg 并纳入热重载
    std::string scene_path;    // 可选：启动时 load_scene(.octascene)
    std::string layout_path;   // 可选：启动时载入 .octalayout 并纳入热重载
    std::string ui_path;       // 可选：启动时载入 .ui 并纳入热重载
    std::string script_path;   // 可选：覆盖 qot 模块路径
    std::string log_path;      // 可选：日志文件
    std::string world_path;    // 可选：.ogz 地图（只读）
    bool cube_demo = false;    // true：构建内置 cube 世界演示
    bool no_script = false;    // true：完全不加载 qot 与桥 DLL
    bool headless = false;     // true：不创建窗口/GL 上下文（纯 CPU 配置与场景）
    bool hot_reload = false;   // true：轮询 cfg / .octascene / .octalayout / .ui 并热重载
    std::string language;      // 可选：初始语言（如 en / zh，默认取 ui.language）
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
    bool save_cfg(const std::string &path, bool include_dynamic = false) const;
    // C++ 原生多场景 API：创建即启用实体渲染并激活；切换/销毁同步编辑器绑定
    scene::Scene *create_scene(const std::string &name);
    scene::Scene *switch_scene(const std::string &name);
    bool destroy_scene(const std::string &name);
    // 场景实体渲染模式（初始 legacy 演示场景除外，新建场景默认启用）
    void set_scene_renders_items(const std::string &name, bool enabled);
    bool scene_renders_items(const std::string &name) const;
    bool load_scene(const std::string &path);
    bool save_scene(const std::string &path) const;
    bool load_layout(const std::string &path);
    bool save_layout(const std::string &path) const;
    bool load_ui(const std::string &path);
    bool exec_command(const char *line, std::string &out);

    // 声明式配置与热重载
    bool watch_config(const std::string &path, bool allow_dynamic = true);
    bool watch_scene(const std::string &path);
    bool watch_layout(const std::string &path);
    bool watch_ui(const std::string &path);
    bool reload_config_now(const std::string &path = "");
    bool reload_layout_now(const std::string &path = "");
    bool reload_ui_now(const std::string &path = "");
    // 轮询配置/布局文件变化并按需重载；返回成功重载的文件数
    u32 poll_hot_reload(f64 now = -1.0);
    void set_hot_reload_enabled(bool enabled) { hot_reload_enabled_ = enabled; }
    bool hot_reload_enabled() const { return hot_reload_enabled_; }
    config::HotReloadManager &hot_reload() { return hot_reload_; }
    config::SceneLayout &layout() { return layout_; }
    const config::UiLayout &ui_layout() const { return ui_layout_; }
    config::UiLayout &ui_layout() { return ui_layout_; }
    i18n::Localization &localization() { return localization_; }
    const i18n::Localization &localization() const { return localization_; }
    bool set_language(const std::string &lang);
    editor::UiFontDesc font_desc() const;

    // cube 世界 + PVS + 光照图集资产（C++ 主 API）
    bool set_cube_world(const world::CubeWorld &world,
                        const std::vector<world::BakeLight> &lights = {});
    bool load_world_file(const std::string &path);
    // cube_mat_<slot> 漫反射贴图：按 slot 绑定资源名（空名清除），供 forward cube 渲染消费
    bool set_cube_slot_texture(u32 slot, const std::string &texture_name);
    bool bake_world_lightmaps(const world::BakeParams &params = {});
    bool rebuild_world_lighting(const std::vector<Aabb> &dirty_boxes);
    void set_dynamic_occluders(std::vector<Aabb> boxes);
    bool has_cube_world() const { return cube_active_ && cube_world_ && cube_world_->valid(); }
    world::CubeWorld &cube_world() { return *cube_world_; }
    world::Pvs &cube_pvs() { return *cube_pvs_; }
    world::VisibilityScheduler &visibility() { return *visibility_; }
    const world::LightmapSet &cube_lightmaps() const { return cube_lightmaps_; }
    const render::CubeRenderStats &last_cube_stats() const { return last_cube_stats_; }
    const world::VisibilityStats &last_visibility_stats() const;
    const world::BakeStats &last_bake_stats() const { return cube_lightmaps_.stats; }

    // 从 ConfigRegistry 读取当前配置快照（与 qot 次选共用单一事实源）
    script::SceneConfig read_scene_config() const;
    void apply_scene_config(const script::SceneConfig &cfg);
    // 每帧渲染：优先消费 .octascene 渲染列表，否则走 M5 HDR 多级 bloom 演示链
    bool run_frame(f32 time_sec, const script::FrameOutput *frame_out = nullptr,
                   u32 window_width = 0, u32 window_height = 0);

    // 二次相机视角叠加：在默认 framebuffer 上以独立视锥渲染指定场景实体。
    // 典型用途：第一人称视图模型（clear_depth_first=true 先只清深度）、后视镜。
    // 须在 run_frame 之后、UI 渲染之前调用（延迟路径下不可用）。
    struct SceneViewDesc {
        std::string scene;          // 空则用当前活动场景
        vec3 eye{};
        vec3 target{};
        f32 fov_deg = 55.0f;
        f32 near_z = 0.1f;
        f32 far_z = 100.0f;
        bool clear_depth_first = false;
        bool render_instances = false;
    };
    bool render_scene_view(const SceneViewDesc &desc, u32 width, u32 height);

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
    std::string pending_world_path_;
    bool pending_cube_demo_ = false;
    std::unique_ptr<world::CubeWorld> cube_world_;
    std::unique_ptr<world::Pvs> cube_pvs_;
    std::unique_ptr<world::LightmapBaker> cube_baker_;
    std::unique_ptr<world::VisibilityScheduler> visibility_;
    world::LightmapSet cube_lightmaps_;
    std::vector<rhi::TextureHandle> cube_lm_textures_;
    std::vector<rhi::TextureHandle> cube_dir_textures_;
    std::vector<rhi::TextureHandle> cube_slot_textures_;
    std::vector<world::BakeLight> cube_lights_;
    render::CubeRenderStats last_cube_stats_;
    bool cube_active_ = false;
    bool graphics_ready_ = false;
    bool initialized_ = false;
    config::HotReloadManager hot_reload_;
    config::SceneLayout layout_;
    config::UiLayout ui_layout_;
    i18n::Localization localization_;
    std::string cfg_path_;
    std::string scene_path_;
    std::string layout_path_;
    std::string ui_path_;
    bool hot_reload_enabled_ = false;
    platform::SteadyClock hot_reload_clock_;
};

}  // namespace octa::app
