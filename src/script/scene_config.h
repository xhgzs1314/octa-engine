#pragma once

#include "core/types.h"

#include <string>

namespace octa::script {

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
};

// 加载桥 DLL、执行 qot 模块主块、收集并校验场景配置。
// bridge_path 需与脚本内 ffi_load 路径一致（默认 bin/octa_bridge.dll，相对工作目录）。
bool load_scene_config(const char *module_path, const char *bridge_path, SceneConfig &out);

}  // namespace octa::script
