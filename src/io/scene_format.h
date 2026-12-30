#pragma once

#include "core/math.h"
#include "core/types.h"
#include "scene/scene.h"

#include <string>

namespace octa::io {

struct SceneMeta {
    std::string name = "OctaScene";
    vec3 camera_eye{2.4f, 2.0f, 3.4f};
    vec3 camera_target{0.0f, -0.1f, 0.0f};
    f32 camera_fov_deg = 55.0f;
    vec4 clear_color{0.05f, 0.08f, 0.11f, 1.0f};
};

// 自有版本化 .octascene 二进制格式：magic "OCTA" + version + 节表 + 显式小端 + CRC32。
// 不兼容 Sauerbraten .ogz；截断/坏 magic/坏版本/坏 CRC/未知节均返回 false。
bool save_scene(const std::string &path, const scene::Scene &scene, const SceneMeta &meta);
bool load_scene(const std::string &path, scene::Scene &scene, SceneMeta &meta);

}  // namespace octa::io
