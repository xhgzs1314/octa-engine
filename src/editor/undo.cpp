#include "editor/undo.h"

#include <algorithm>

namespace octa::editor {

namespace {

bool vec3_equal(const vec3 &a, const vec3 &b)
{
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

bool mat4_equal(const mat4 &a, const mat4 &b)
{
    for (int i = 0; i < 16; ++i) {
        if (a.m[i] != b.m[i]) return false;
    }
    return true;
}

bool snapshots_equal(const EntitySnapshot &a, const EntitySnapshot &b)
{
    if (a.id != b.id || a.name != b.name || a.has_transform != b.has_transform ||
        a.has_mesh != b.has_mesh || a.has_camera != b.has_camera || a.has_light != b.has_light ||
        a.has_instance_group != b.has_instance_group || a.has_animation != b.has_animation ||
        a.parent != b.parent) {
        return false;
    }
    if (a.has_transform) {
        if (!vec3_equal(a.transform.position, b.transform.position) ||
            !vec3_equal(a.transform.rotation_deg, b.transform.rotation_deg) ||
            !vec3_equal(a.transform.scale, b.transform.scale)) {
            return false;
        }
    }
    if (a.has_mesh) {
        if (a.mesh.mesh_name != b.mesh.mesh_name ||
            a.mesh.slot_overrides != b.mesh.slot_overrides ||
            a.mesh.emissive != b.mesh.emissive ||
            a.mesh.emissive_scale != b.mesh.emissive_scale || !(a.mesh.tint == b.mesh.tint)) {
            return false;
        }
    }
    if (a.has_camera) {
        if (a.camera.fov_deg != b.camera.fov_deg || a.camera.active != b.camera.active) {
            return false;
        }
    }
    if (a.has_light) {
        if (!vec3_equal(a.light.color, b.light.color) || a.light.intensity != b.light.intensity ||
            a.light.radius != b.light.radius) {
            return false;
        }
    }
    if (a.has_instance_group) {
        if (a.instance_group.mesh_name != b.instance_group.mesh_name ||
            a.instance_group.transforms.size() != b.instance_group.transforms.size()) {
            return false;
        }
        for (std::size_t i = 0; i < a.instance_group.transforms.size(); ++i) {
            if (!mat4_equal(a.instance_group.transforms[i], b.instance_group.transforms[i])) {
                return false;
            }
        }
    }
    if (a.has_animation) {
        if (a.animation.mesh_name != b.animation.mesh_name ||
            a.animation.clip != b.animation.clip || a.animation.time != b.animation.time ||
            a.animation.speed != b.animation.speed || a.animation.loop != b.animation.loop ||
            a.animation.dual_quat != b.animation.dual_quat) {
            return false;
        }
    }
    if (a.custom_components.size() != b.custom_components.size()) return false;
    for (std::size_t i = 0; i < a.custom_components.size(); ++i) {
        if (a.custom_components[i].name != b.custom_components[i].name ||
            a.custom_components[i].bytes != b.custom_components[i].bytes) {
            return false;
        }
    }
    return true;
}

}  // namespace

SceneState capture_scene_state(const scene::Scene &scene)
{
    SceneState state;
    const auto ids = scene.entities();
    state.entities.reserve(ids.size());
    const ecs::World &w = scene.world();
    for (scene::EntityId id : ids) {
        EntitySnapshot s;
        s.id = id;
        if (const auto *n = w.get<scene::NameComponent>(id)) s.name = n->name;
        if (const auto *t = w.get<scene::Transform>(id)) {
            s.has_transform = true;
            s.transform = *t;
        }
        if (const auto *m = w.get<scene::MeshRendererComponent>(id)) {
            s.has_mesh = true;
            s.mesh = *m;
        }
        if (const auto *c = w.get<scene::CameraComponent>(id)) {
            s.has_camera = true;
            s.camera = *c;
        }
        if (const auto *l = w.get<scene::PointLightComponent>(id)) {
            s.has_light = true;
            s.light = *l;
        }
        if (const auto *g = w.get<scene::InstanceGroupComponent>(id)) {
            s.has_instance_group = true;
            s.instance_group = *g;
        }
        if (const auto *a = w.get<scene::AnimationComponent>(id)) {
            s.has_animation = true;
            s.animation = *a;
        }
        s.parent = w.parent_of(id);
        scene.encode_custom_components(w, id, s.custom_components);
        state.entities.push_back(std::move(s));
    }
    return state;
}

void restore_scene_state(scene::Scene &scene, const SceneState &state)
{
    scene.clear();
    std::vector<const EntitySnapshot *> sorted;
    sorted.reserve(state.entities.size());
    for (const EntitySnapshot &s : state.entities) sorted.push_back(&s);
    std::sort(sorted.begin(), sorted.end(), [](const EntitySnapshot *a, const EntitySnapshot *b) {
        return scene::entity_slot(a->id) < scene::entity_slot(b->id);
    });
    ecs::World &w = scene.world();
    for (const EntitySnapshot *s : sorted) {
        const scene::EntityId id =
            w.create_entity_reserved(scene::entity_slot(s->id), scene::entity_generation(s->id));
        if (id == scene::kInvalidEntity) continue;
        w.add<scene::NameComponent>(id, scene::NameComponent{s->name});
        if (s->has_transform) w.add<scene::Transform>(id, s->transform);
        if (s->has_mesh) w.add<scene::MeshRendererComponent>(id, s->mesh);
        if (s->has_camera) w.add<scene::CameraComponent>(id, s->camera);
        if (s->has_light) w.add<scene::PointLightComponent>(id, s->light);
        if (s->has_instance_group) w.add<scene::InstanceGroupComponent>(id, s->instance_group);
        if (s->has_animation) w.add<scene::AnimationComponent>(id, s->animation);
        if (!s->custom_components.empty()) {
            scene.decode_custom_components(w, id, s->custom_components);
        }
    }
    for (const EntitySnapshot *s : sorted) {
        if (s->parent != scene::kInvalidEntity && scene.valid(s->parent) && scene.valid(s->id)) {
            scene.set_parent(s->id, s->parent);
        }
    }
}

bool scene_states_equal(const SceneState &a, const SceneState &b)
{
    if (a.entities.size() != b.entities.size()) return false;
    for (std::size_t i = 0; i < a.entities.size(); ++i) {
        if (!snapshots_equal(a.entities[i], b.entities[i])) return false;
    }
    return true;
}

UndoStack::UndoStack(std::size_t max_depth) : max_depth_(max_depth == 0 ? 1 : max_depth) {}

bool UndoStack::push(const std::string &label, SceneState before, SceneState after)
{
    if (cursor_ < stack_.size()) stack_.resize(cursor_);
    UndoCommand cmd;
    cmd.label = label;
    cmd.before = std::move(before);
    cmd.after = std::move(after);
    stack_.push_back(std::move(cmd));
    if (stack_.size() > max_depth_) {
        stack_.erase(stack_.begin());
    }
    cursor_ = stack_.size();
    return true;
}

bool UndoStack::undo(scene::Scene &scene)
{
    if (cursor_ == 0) return false;
    --cursor_;
    restore_scene_state(scene, stack_[cursor_].before);
    return true;
}

bool UndoStack::redo(scene::Scene &scene)
{
    if (cursor_ >= stack_.size()) return false;
    restore_scene_state(scene, stack_[cursor_].after);
    ++cursor_;
    return true;
}

void UndoStack::clear()
{
    stack_.clear();
    cursor_ = 0;
}

const std::string &UndoStack::next_undo_label() const
{
    static const std::string kEmpty;
    if (cursor_ == 0) return kEmpty;
    return stack_[cursor_ - 1].label;
}

const std::string &UndoStack::next_redo_label() const
{
    static const std::string kEmpty;
    if (cursor_ >= stack_.size()) return kEmpty;
    return stack_[cursor_].label;
}

}  // namespace octa::editor
