#pragma once

#include "core/math.h"
#include "core/types.h"
#include "ecs/ecs.h"
#include "resource/resource_registry.h"
#include "world/bih.h"
#include "world/frustum.h"

#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace octa::scene {

// 稳定实体 ID：低 16 位为槽索引，高 16 位为代际（销毁后旧 ID 失效）
using EntityId = ecs::Entity;
constexpr EntityId kInvalidEntity = ecs::kInvalidEntity;

inline u32 entity_slot(EntityId id) { return ecs::entity_slot(id); }
inline u32 entity_generation(EntityId id) { return ecs::entity_generation(id); }
inline EntityId make_entity_id(u32 slot, u32 generation)
{
    return ecs::make_entity(slot, generation);
}

struct Transform {
    vec3 position{};
    vec3 rotation_deg{};
    vec3 scale{1.0f, 1.0f, 1.0f};
    mat4 matrix() const
    {
        const mat4 r = mat4::rotate_z(radians(rotation_deg.z)) *
                       mat4::rotate_y(radians(rotation_deg.y)) *
                       mat4::rotate_x(radians(rotation_deg.x));
        return mat4::translate(position) * r * mat4::scale(scale);
    }
};

struct NameComponent {
    std::string name;
};

struct MeshRendererComponent {
    std::string mesh_name;
    // VSlot 名 → 材质名覆盖；未覆盖时用 VSlot 默认材质
    std::unordered_map<std::string, std::string> slot_overrides;
    bool emissive = false;
    f32 emissive_scale = 1.0f;
    vec4 tint{1.0f, 1.0f, 1.0f, 1.0f};
};

struct CameraComponent {
    f32 fov_deg = 55.0f;
    bool active = false;
    bool use_rotation = false;
};

struct PointLightComponent {
    vec3 color{1.0f, 1.0f, 1.0f};
    f32 intensity = 1.0f;
    f32 radius = 10.0f;
};

struct InstanceGroupComponent {
    std::string mesh_name;
    std::vector<mat4> transforms;
    // 可选逐实例属性（与 transforms 下标对应；缺省/不足时 tint=1、emissive=1）
    std::vector<vec4> tints;
    std::vector<f32> emissives;
};

// 动画驱动组件：引用 ResourceRegistry 中的动画资源，不拥有 GPU 缓冲
struct AnimationComponent {
    std::string mesh_name;
    std::string clip;        // 空表示默认片段
    f32 time = 0.0f;
    f32 speed = 1.0f;
    bool loop = true;
    bool dual_quat = true;
};

struct RenderItem {
    EntityId entity = kInvalidEntity;
    std::string mesh_name;
    std::string material_name;
    u32 submesh_index = 0;
    f32 sort_depth = 0.0f;
    bool emissive = false;
    f32 emissive_scale = 1.0f;
    vec4 tint{1.0f, 1.0f, 1.0f, 1.0f};
    std::string pipeline_kind;
    mat4 model{};
};

// 单次 draw_indexed_instanced 的实例上限；超出按块拆分多次绘制
constexpr u32 kInstanceChunkSize = 4096;

// 实例数据：与 GPU 实例流布局一致（mat4 + tint + params，共 96 字节）
struct InstanceItem {
    mat4 model{};
    vec4 tint{1.0f, 1.0f, 1.0f, 1.0f};
    f32 emissive = 1.0f;
    f32 _pad[3] = {0.0f, 0.0f, 0.0f};
};

// 实例组渲染批：一个 (mesh, 材质, submesh) 分段 + 全部可见实例，
// 渲染端对实例流进行单次或分块 draw_indexed_instanced
struct InstanceBatch {
    EntityId entity = kInvalidEntity;
    std::string mesh_name;
    std::string material_name;
    std::string pipeline_kind;
    u32 submesh_index = 0;
    bool emissive = false;
    f32 emissive_scale = 1.0f;
    vec4 tint{1.0f, 1.0f, 1.0f, 1.0f};
    std::vector<InstanceItem> instances;
};

// 实例批剔除参数（可选）：视锥按实例包围盒逐个剔除，距离按实例包围盒中心剔除
struct InstanceBatchCull {
    const world::Frustum *frustum = nullptr;
    vec3 eye{};
    f32 max_distance = 0.0f;  // <= 0 表示不限
};

struct RaycastResult {
    EntityId entity = kInvalidEntity;
    f32 dist = 0.0f;
    u32 tri_index = 0;
    vec3 point{};
    vec3 normal{};
};

// 自定义 ECS 组件持久化编解码 blob（.octascene / Editor 快照 / .octaprefab 共用）
struct CustomComponentBlob {
    std::string name;
    std::vector<u8> bytes;
};

// 自定义组件 codec：encode 在该组件不存在时返回 false，存在时填充 bytes 返回 true；
// decode 收到保存的 bytes 并写入具体类型组件，失败返回 false。
struct CustomComponentCodec {
    std::string name;
    std::function<bool(const ecs::World &, EntityId, std::vector<u8> &)> encode;
    std::function<bool(ecs::World &, EntityId, const u8 *, std::size_t)> decode;
};

// 场景只引用 ResourceRegistry 中的资源名，不拥有 GPU 句柄。
// M9：底层为完整 ECS（ecs::World），组件通过类型化组件池存储；旧 API 保持兼容。
class Scene {
public:
    explicit Scene(resource::ResourceRegistry &registry);

    EntityId create_entity(const char *name = nullptr);
    bool destroy_entity(EntityId id);
    bool valid(EntityId id) const;
    void clear();
    u32 entity_count() const { return world_.entity_count(); }
    u32 capacity() const { return world_.capacity(); }

    NameComponent *get_name(EntityId id);
    Transform *get_transform(EntityId id);
    MeshRendererComponent *get_mesh_renderer(EntityId id);
    CameraComponent *get_camera(EntityId id);
    PointLightComponent *get_light(EntityId id);
    InstanceGroupComponent *get_instance_group(EntityId id);
    AnimationComponent *get_animation(EntityId id);
    const NameComponent *get_name(EntityId id) const;
    const Transform *get_transform(EntityId id) const;
    const MeshRendererComponent *get_mesh_renderer(EntityId id) const;
    const CameraComponent *get_camera(EntityId id) const;
    const PointLightComponent *get_light(EntityId id) const;
    const InstanceGroupComponent *get_instance_group(EntityId id) const;
    const AnimationComponent *get_animation(EntityId id) const;

    std::vector<EntityId> entities() const;

    // M9 ECS 访问与层级
    ecs::World &world() { return world_; }
    const ecs::World &world() const { return world_; }
    bool set_parent(EntityId child, EntityId parent);
    bool clear_parent(EntityId child);
    // 沿父链组合的世界变换矩阵（含自身本地变换）
    mat4 world_matrix(EntityId id) const;

    void update(f32 dt);
    Aabb world_bounds(EntityId id) const;
    bool build_render_list(const world::Frustum &frustum, const vec3 &eye,
                           std::vector<RenderItem> &out) const;
    // 从 InstanceGroupComponent 生成实例批（按 mesh submesh 与 VSlot 材质分段）；
    // cull 非空时逐实例做视锥与距离剔除，全被剔除的批不产出
    bool build_instance_batches(std::vector<InstanceBatch> &out,
                                const InstanceBatchCull *cull = nullptr) const;
    bool raycast(const Ray &ray, f32 max_dist, RaycastResult &out) const;

    resource::ResourceRegistry &registry() { return registry_; }
    const resource::ResourceRegistry &registry() const { return registry_; }

    // 自定义 ECS 组件 codec 注册（按名称唯一）；注册后参与 .octascene/undo/prefab
    bool register_custom_component(
        const std::string &name,
        std::function<bool(const ecs::World &, EntityId, std::vector<u8> &)> encode,
        std::function<bool(ecs::World &, EntityId, const u8 *, std::size_t)> decode);
    const std::vector<CustomComponentCodec> &custom_components() const { return custom_codecs_; }
    bool encode_custom_components(const ecs::World &world, EntityId id,
                                  std::vector<CustomComponentBlob> &out) const;
    bool decode_custom_components(ecs::World &world, EntityId id,
                                  const std::vector<CustomComponentBlob> &in) const;

private:
    static const std::string *mesh_name_of(const ecs::World &w, EntityId id);
    mat4 world_matrix_recursive(EntityId id, int depth) const;

    resource::ResourceRegistry &registry_;
    ecs::World world_;
    ecs::SystemId animation_system_ = ecs::kInvalidSystem;
    std::vector<CustomComponentCodec> custom_codecs_;
};

}  // namespace octa::scene
