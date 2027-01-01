#include "scene/scene.h"

#include "core/log.h"

#include <algorithm>
#include <cmath>
#include <tuple>
#include <unordered_set>

namespace octa::scene {

Scene::Scene(resource::ResourceRegistry &registry) : registry_(registry)
{
    // 注册场景内建组件（类型名供调试/反射使用）
    world_.register_component<NameComponent>("scene.name");
    world_.register_component<Transform>("scene.transform");
    world_.register_component<MeshRendererComponent>("scene.mesh_renderer");
    world_.register_component<CameraComponent>("scene.camera");
    world_.register_component<PointLightComponent>("scene.point_light");
    world_.register_component<InstanceGroupComponent>("scene.instance_group");
    world_.register_component<AnimationComponent>("scene.animation");
    world_.register_component<ecs::ParentComponent>("scene.parent");

    // 动画系统：按帧推进动画时间并更新同名动态网格
    animation_system_ = world_.add_system(
        "scene.animation",
        [this](ecs::World &w, f32 dt) {
            std::unordered_set<std::string> updated;
            w.each<AnimationComponent>([&](ecs::Entity, AnimationComponent &a) {
                const resource::AnimatedMeshResource *res =
                    registry_.find_animated_mesh(a.mesh_name);
                if (!res) return;
                const resource::AnimatedMeshData &data = res->data;
                a.time += dt * a.speed;
                std::string sample_clip = a.clip;
                f32 sample_time = a.time;
                if (!data.frame_clips.empty()) {
                    // 顶点关键帧格式（MD2）：显式 clip 时按秒换算帧号并在 clip 区间循环；
                    // 未指定 clip 时保持旧时间单位（帧号）与全局采样语义
                    if (!a.clip.empty()) {
                        const resource::FrameClip *clip = nullptr;
                        for (const resource::FrameClip &c : data.frame_clips) {
                            if (c.name == a.clip) { clip = &c; break; }
                        }
                        if (clip) {
                            const f32 fps = data.frame_fps > 0.0f ? data.frame_fps : 10.0f;
                            const f32 dur = static_cast<f32>(clip->frame_count) / fps;
                            if (dur > 0.0f && a.loop) {
                                a.time = std::fmod(std::max(a.time, 0.0f), dur);
                            } else if (dur > 0.0f) {
                                a.time = clampf(a.time, 0.0f, dur);
                            }
                            sample_clip = clip->name;
                            sample_time = a.time * fps;
                        }
                    } else {
                        sample_clip.clear();
                        sample_time = a.time;
                    }
                } else if (!data.clips.empty()) {
                    const f32 dur = data.clips[0].duration;
                    if (dur > 0.0f && a.loop) {
                        a.time = std::fmod(std::max(a.time, 0.0f), dur);
                    } else if (dur > 0.0f) {
                        a.time = clampf(a.time, 0.0f, dur);
                    }
                }
                if (updated.insert(a.mesh_name).second) {
                    registry_.update_animated_mesh(a.mesh_name, sample_clip, sample_time,
                                                   a.dual_quat);
                }
            });
        },
        0);
}

EntityId Scene::create_entity(const char *name)
{
    const EntityId id = world_.create_entity();
    if (id == kInvalidEntity) return id;
    world_.add<NameComponent>(id, NameComponent{name ? name : ""});
    world_.add<Transform>(id, Transform{});
    return id;
}

bool Scene::destroy_entity(EntityId id) { return world_.destroy_entity(id); }

bool Scene::valid(EntityId id) const { return world_.valid(id); }

void Scene::clear() { world_.clear(); }

std::vector<EntityId> Scene::entities() const { return world_.entities(); }

NameComponent *Scene::get_name(EntityId id)
{
    return world_.valid(id) ? world_.get_or_add<NameComponent>(id) : nullptr;
}
Transform *Scene::get_transform(EntityId id)
{
    return world_.valid(id) ? world_.get_or_add<Transform>(id) : nullptr;
}
MeshRendererComponent *Scene::get_mesh_renderer(EntityId id)
{
    return world_.valid(id) ? world_.get_or_add<MeshRendererComponent>(id) : nullptr;
}
CameraComponent *Scene::get_camera(EntityId id)
{
    return world_.valid(id) ? world_.get_or_add<CameraComponent>(id) : nullptr;
}
PointLightComponent *Scene::get_light(EntityId id)
{
    return world_.valid(id) ? world_.get_or_add<PointLightComponent>(id) : nullptr;
}
InstanceGroupComponent *Scene::get_instance_group(EntityId id)
{
    return world_.valid(id) ? world_.get_or_add<InstanceGroupComponent>(id) : nullptr;
}
AnimationComponent *Scene::get_animation(EntityId id)
{
    return world_.valid(id) ? world_.get_or_add<AnimationComponent>(id) : nullptr;
}

const NameComponent *Scene::get_name(EntityId id) const { return world_.get<NameComponent>(id); }
const Transform *Scene::get_transform(EntityId id) const { return world_.get<Transform>(id); }
const MeshRendererComponent *Scene::get_mesh_renderer(EntityId id) const
{
    return world_.get<MeshRendererComponent>(id);
}
const CameraComponent *Scene::get_camera(EntityId id) const
{
    return world_.get<CameraComponent>(id);
}
const PointLightComponent *Scene::get_light(EntityId id) const
{
    return world_.get<PointLightComponent>(id);
}
const InstanceGroupComponent *Scene::get_instance_group(EntityId id) const
{
    return world_.get<InstanceGroupComponent>(id);
}
const AnimationComponent *Scene::get_animation(EntityId id) const
{
    return world_.get<AnimationComponent>(id);
}

bool Scene::register_custom_component(
    const std::string &name,
    std::function<bool(const ecs::World &, EntityId, std::vector<u8> &)> encode,
    std::function<bool(ecs::World &, EntityId, const u8 *, std::size_t)> decode)
{
    if (name.empty() || !encode || !decode) return false;
    for (const auto &c : custom_codecs_) {
        if (c.name == name) {
            log(LogLevel::Warn, "scene: custom component codec '%s' already registered", name.c_str());
            return false;
        }
    }
    custom_codecs_.push_back(CustomComponentCodec{name, std::move(encode), std::move(decode)});
    return true;
}

bool Scene::encode_custom_components(const ecs::World &world, EntityId id,
                                     std::vector<CustomComponentBlob> &out) const
{
    out.clear();
    for (const CustomComponentCodec &codec : custom_codecs_) {
        std::vector<u8> bytes;
        if (!codec.encode(world, id, bytes)) continue;
        out.push_back(CustomComponentBlob{codec.name, std::move(bytes)});
    }
    return true;
}

bool Scene::decode_custom_components(ecs::World &world, EntityId id,
                                     const std::vector<CustomComponentBlob> &in) const
{
    for (const CustomComponentBlob &blob : in) {
        const CustomComponentCodec *found = nullptr;
        for (const CustomComponentCodec &codec : custom_codecs_) {
            if (codec.name == blob.name) {
                found = &codec;
                break;
            }
        }
        if (!found) {
            log(LogLevel::Error, "scene: unknown custom component codec '%s'", blob.name.c_str());
            return false;
        }
        const u8 *data = blob.bytes.empty() ? nullptr : blob.bytes.data();
        if (!found->decode(world, id, data, blob.bytes.size())) {
            log(LogLevel::Error, "scene: failed to decode custom component '%s'", blob.name.c_str());
            return false;
        }
    }
    return true;
}

bool Scene::set_parent(EntityId child, EntityId parent)
{
    return world_.set_parent(child, parent);
}

bool Scene::clear_parent(EntityId child) { return world_.clear_parent(child); }

mat4 Scene::world_matrix_recursive(EntityId id, int depth) const
{
    mat4 local{};
    if (const Transform *tr = world_.get<Transform>(id)) local = tr->matrix();
    if (depth >= 32) return local;
    const ecs::Entity parent = world_.parent_of(id);
    if (parent == kInvalidEntity || !world_.valid(parent)) return local;
    return world_matrix_recursive(parent, depth + 1) * local;
}

mat4 Scene::world_matrix(EntityId id) const
{
    if (!world_.valid(id)) return mat4{};
    return world_matrix_recursive(id, 0);
}

const std::string *Scene::mesh_name_of(const ecs::World &w, EntityId id)
{
    if (const MeshRendererComponent *mr = w.get<MeshRendererComponent>(id)) {
        if (!mr->mesh_name.empty()) return &mr->mesh_name;
    }
    if (const AnimationComponent *a = w.get<AnimationComponent>(id)) {
        if (!a->mesh_name.empty()) return &a->mesh_name;
    }
    return nullptr;
}

void Scene::update(f32 dt) { world_.run_systems(dt); }

Aabb Scene::world_bounds(EntityId id) const
{
    Aabb out;
    if (!world_.valid(id)) return out;
    const std::string *mesh_name = mesh_name_of(world_, id);
    if (!mesh_name) return out;
    const resource::MeshResource *mesh = registry_.find_mesh(*mesh_name);
    if (!mesh) return out;
    const mat4 model = world_matrix(id);
    const Aabb &local = mesh->cpu.bounds;
    if (!local.valid()) return out;
    const f32 xs[2] = {local.lo.x, local.hi.x};
    const f32 ys[2] = {local.lo.y, local.hi.y};
    const f32 zs[2] = {local.lo.z, local.hi.z};
    for (f32 x : xs) {
        for (f32 y : ys) {
            for (f32 z : zs) out.expand(model.transform_point({x, y, z}));
        }
    }
    return out;
}

bool Scene::build_render_list(const world::Frustum &frustum, const vec3 &eye,
                              std::vector<RenderItem> &out) const
{
    out.clear();
    for (EntityId id : world_.entities()) {
        const std::string *mesh_name = mesh_name_of(world_, id);
        if (!mesh_name) continue;
        const resource::MeshResource *mesh = registry_.find_mesh(*mesh_name);
        if (!mesh) continue;
        const Aabb wb = world_bounds(id);
        if (!wb.valid() || frustum.test_aabb(wb) == world::Frustum::Visibility::Out) continue;
        const f32 depth = (wb.center() - eye).length();
        const mat4 model = world_matrix(id);
        const MeshRendererComponent *mr = world_.get<MeshRendererComponent>(id);
        for (u32 s = 0; s < mesh->cpu.submeshes.size(); ++s) {
            const auto &sub = mesh->cpu.submeshes[s];
            RenderItem item;
            item.entity = id;
            item.mesh_name = *mesh_name;
            item.submesh_index = s;
            item.sort_depth = depth;
            item.emissive = mr ? mr->emissive : false;
            item.emissive_scale = mr ? mr->emissive_scale : 1.0f;
            item.tint = mr ? mr->tint : vec4{1, 1, 1, 1};
            item.model = model;
            std::string material_name = sub.vslot_name;
            if (mr) {
                auto it = mr->slot_overrides.find(sub.vslot_name);
                if (it != mr->slot_overrides.end()) material_name = it->second;
            }
            item.material_name = std::move(material_name);
            const resource::MaterialResource *mat = registry_.find_material(item.material_name);
            item.pipeline_kind = mat ? mat->slot.pipeline : "textured";
            out.push_back(std::move(item));
        }
    }
    std::sort(out.begin(), out.end(), [](const RenderItem &a, const RenderItem &b) {
        return std::tie(a.pipeline_kind, a.material_name, a.sort_depth, a.entity,
                        a.submesh_index) <
               std::tie(b.pipeline_kind, b.material_name, b.sort_depth, b.entity,
                        b.submesh_index);
    });
    return !out.empty();
}

bool Scene::build_instance_batches(std::vector<InstanceBatch> &out,
                                   const InstanceBatchCull *cull) const
{
    out.clear();
    for (EntityId id : world_.entities()) {
        const InstanceGroupComponent *group = world_.get<InstanceGroupComponent>(id);
        if (!group || group->mesh_name.empty() || group->transforms.empty()) continue;
        const resource::MeshResource *mesh = registry_.find_mesh(group->mesh_name);
        if (!mesh) continue;
        const MeshRendererComponent *mr = world_.get<MeshRendererComponent>(id);
        const Aabb &local = mesh->cpu.bounds;

        std::vector<InstanceItem> visible;
        visible.reserve(group->transforms.size());
        for (std::size_t i = 0; i < group->transforms.size(); ++i) {
            const mat4 &m = group->transforms[i];
            if (cull && local.valid()) {
                const f32 xs[2] = {local.lo.x, local.hi.x};
                const f32 ys[2] = {local.lo.y, local.hi.y};
                const f32 zs[2] = {local.lo.z, local.hi.z};
                Aabb wb;
                for (f32 x : xs) {
                    for (f32 y : ys) {
                        for (f32 z : zs) wb.expand(m.transform_point({x, y, z}));
                    }
                }
                if (cull->frustum && !cull->frustum->is_visible(wb)) continue;
                if (cull->max_distance > 0.0f &&
                    (wb.center() - cull->eye).length() > cull->max_distance) {
                    continue;
                }
            }
            InstanceItem item;
            item.model = m;
            if (i < group->tints.size()) item.tint = group->tints[i];
            if (i < group->emissives.size()) item.emissive = group->emissives[i];
            visible.push_back(item);
        }
        if (visible.empty()) continue;

        for (u32 s = 0; s < mesh->cpu.submeshes.size(); ++s) {
            const auto &sub = mesh->cpu.submeshes[s];
            InstanceBatch batch;
            batch.entity = id;
            batch.mesh_name = group->mesh_name;
            batch.submesh_index = s;
            batch.emissive = mr ? mr->emissive : false;
            batch.emissive_scale = mr ? mr->emissive_scale : 1.0f;
            batch.tint = mr ? mr->tint : vec4{1, 1, 1, 1};
            batch.instances = visible;
            std::string material_name = sub.vslot_name;
            if (mr) {
                auto it = mr->slot_overrides.find(sub.vslot_name);
                if (it != mr->slot_overrides.end()) material_name = it->second;
            }
            batch.material_name = std::move(material_name);
            const resource::MaterialResource *mat = registry_.find_material(batch.material_name);
            batch.pipeline_kind = mat ? mat->slot.pipeline : "textured";
            out.push_back(std::move(batch));
        }
    }
    return !out.empty();
}

bool Scene::raycast(const Ray &ray, f32 max_dist, RaycastResult &out) const
{
    out = RaycastResult{};
    bool found = false;
    f32 best = max_dist;
    for (EntityId id : world_.entities()) {
        const std::string *mesh_name = mesh_name_of(world_, id);
        const resource::MeshResource *mesh =
            mesh_name ? registry_.find_mesh(*mesh_name) : nullptr;
        if (!mesh || !mesh->bih.valid()) continue;
        const mat4 model = world_matrix(id);
        const mat4 inv = model.invert();
        const vec3 o_local = inv.transform_point(ray.origin);
        const vec3 p1 = inv.transform_point(ray.origin + ray.dir);
        const vec3 d_local = p1 - o_local;
        const f32 dlen = d_local.length();
        if (dlen < 1e-8f) continue;
        const vec3 dir_local = d_local * (1.0f / dlen);
        const Ray local_ray{o_local, dir_local};
        world::BihHit hit;
        if (!mesh->bih.raycast(mesh->cpu.view(), local_ray, best * dlen,
                               world::BihCull::None, hit)) {
            continue;
        }
        const f32 world_dist = hit.dist / dlen;
        if (world_dist >= best) continue;
        best = world_dist;
        found = true;
        out.entity = id;
        out.dist = world_dist;
        out.tri_index = hit.tri_index;
        out.point = ray.origin + ray.dir * world_dist;
        const vec3 no = inv.transform_point(hit.point + hit.normal) -
                        inv.transform_point(hit.point);
        out.normal = no.normalized();
        if (out.normal.dot(ray.dir) > 0.0f) out.normal = -out.normal;
    }
    return found;
}

}  // namespace octa::scene
