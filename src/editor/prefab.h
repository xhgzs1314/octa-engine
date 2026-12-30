#pragma once

#include "core/math.h"
#include "core/types.h"
#include "scene/scene.h"

#include <string>
#include <vector>

namespace octa::editor {

struct PrefabEntity {
    std::string name;
    vec3 position{};
    vec3 rotation_deg{};
    vec3 scale{1.0f, 1.0f, 1.0f};
    bool has_mesh = false;
    scene::MeshRendererComponent mesh;
    bool has_camera = false;
    scene::CameraComponent camera;
    bool has_light = false;
    scene::PointLightComponent light;
    // v2：AnimationComponent / InstanceGroupComponent / 自定义 ECS 组件 blob
    bool has_animation = false;
    scene::AnimationComponent animation;
    bool has_instance_group = false;
    scene::InstanceGroupComponent instance_group;
    std::vector<scene::CustomComponentBlob> custom_components;
    i32 parent_index = -1;
};

struct Prefab {
    std::string name = "prefab";
    std::vector<PrefabEntity> entities;
    bool valid() const { return !entities.empty(); }
};

// 版本化二进制 .octaprefab：magic "OCTP" + version(u32=1) + CRC32(payload) + 显式小端 payload
bool encode_prefab(const Prefab &prefab, std::vector<u8> &out);
bool decode_prefab(const std::vector<u8> &bytes, Prefab &out);
bool save_prefab(const std::string &path, const Prefab &prefab);
bool load_prefab(const std::string &path, Prefab &out);

// 捕获选中实体为 prefab：位置相对第一个实体；父实体在选中集合内则保留父子关系
Prefab capture_prefab(const scene::Scene &scene, const std::vector<scene::EntityId> &ids,
                      const std::string &name = "prefab");
// 实例化 prefab 到场景（偏移 offset），返回新建实体 id 列表（与 prefab.entities 顺序一致）
std::vector<scene::EntityId> instantiate_prefab(scene::Scene &scene, const Prefab &prefab,
                                                const vec3 &offset,
                                                std::vector<scene::EntityId> *out_ids = nullptr);

}  // namespace octa::editor
