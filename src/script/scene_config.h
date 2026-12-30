#pragma once

#include "core/types.h"

#include <string>

namespace octa {

class ConfigRegistry;
class CommandRegistry;

namespace script {

struct SceneConfig {
    std::string title = "OctaEngine";
    u32 window_width = 960;
    u32 window_height = 540;
    f32 clear_color[4] = {0.05f, 0.08f, 0.11f, 1.0f};
    f32 camera_eye[3] = {2.4f, 2.0f, 3.4f};
    f32 camera_target[3] = {0.0f, -0.1f, 0.0f};
    f32 camera_fov_deg = 55.0f;
    f32 cube_speed = 0.6f;
    u32 texture_cells = 4;
    u32 render_width = 960;
    u32 render_height = 540;
    f32 post_vignette = 0.55f;
    // M5 可选键（脚本未提供时使用默认值）
    u32 render_msaa = 4;
    f32 post_bloom = 0.75f;
    f32 post_threshold = 0.85f;
    f32 post_exposure = 1.1f;
};

// 每帧回调结果（qot → 宿主）：on_frame(t, dt) 返回值 + frame.vignette 覆盖值
struct FrameOutput {
    double cube_speed_multiplier = 1.0;
    bool has_vignette_override = false;
    double vignette_override = 0.0;
    u32 callback_log_count = 0;
};

// qot 场景运行时：桥 DLL + qot 模块生命周期、逐帧回调、配置热重载。
// 模块加载前会复制到临时文件，源模块文件不被锁定，运行中可替换/重编后热重载。
class SceneRuntime {
public:
    SceneRuntime();
    ~SceneRuntime();
    SceneRuntime(const SceneRuntime &) = delete;
    SceneRuntime &operator=(const SceneRuntime &) = delete;

    // 绑定单一事实源配置表与命令表；绑定后脚本写入的键值同步进入 ConfigRegistry，
    // 并暴露 qot → 宿主的 cvar 读写/白名单命令执行桥。
    void bind_host(ConfigRegistry *config, CommandRegistry *commands);

    bool load(const char *module_path, const char *bridge_path, SceneConfig &out_config);
    // 检测源模块变化并尝试热重载；成功返回 true 并写回新配置，失败保留旧模块/旧配置
    bool reload_if_changed(SceneConfig &out_config);
    // 宿主 → qot 逐帧回调：写入 host.* 状态，调用模块唯一闭包 on_frame(t, dt)，收集返回值与覆盖键
    bool invoke_frame(double time_sec, double dt_sec, u32 frame_index, u32 window_width,
                      u32 window_height, FrameOutput &out);
    void unload();

    bool loaded() const;
    u32 reload_count() const { return reload_count_; }
    u64 frame_callback_count() const { return frame_callback_count_; }
    const std::string &module_path() const { return module_path_; }

private:
    struct Impl;
    Impl *impl_ = nullptr;
    u32 reload_count_ = 0;
    u64 frame_callback_count_ = 0;
    std::string module_path_;
};

// 兼容旧接口：加载一次配置后卸载模块
bool load_scene_config(const char *module_path, const char *bridge_path, SceneConfig &out);

}  // namespace script
}  // namespace octa
