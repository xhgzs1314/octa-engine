#pragma once

#include "core/types.h"
#include "scene/scene.h"

#include <cstddef>
#include <string>
#include <vector>

namespace octa::editor {

// 单个实体的完整场景快照（保留 id/代际、组件与父子关系）
struct EntitySnapshot {
    scene::EntityId id = scene::kInvalidEntity;
    std::string name;
    bool has_transform = false;
    scene::Transform transform;
    bool has_mesh = false;
    scene::MeshRendererComponent mesh;
    bool has_camera = false;
    scene::CameraComponent camera;
    bool has_light = false;
    scene::PointLightComponent light;
    bool has_instance_group = false;
    scene::InstanceGroupComponent instance_group;
    bool has_animation = false;
    scene::AnimationComponent animation;
    scene::EntityId parent = scene::kInvalidEntity;
    std::vector<scene::CustomComponentBlob> custom_components;
};

struct SceneState {
    std::vector<EntitySnapshot> entities;
};

SceneState capture_scene_state(const scene::Scene &scene);
// 清空场景并按快照精确恢复实体 ID/代际/组件/父子关系
void restore_scene_state(scene::Scene &scene, const SceneState &state);
bool scene_states_equal(const SceneState &a, const SceneState &b);

struct UndoCommand {
    std::string label;
    SceneState before;
    SceneState after;
};

// 命令栈：按 before/after 快照恢复；新 push 清空 redo 分支；超过深度丢弃最旧命令
class UndoStack {
public:
    explicit UndoStack(std::size_t max_depth = 64);

    bool push(const std::string &label, SceneState before, SceneState after);
    bool can_undo() const { return cursor_ > 0; }
    bool can_redo() const { return cursor_ < stack_.size(); }
    bool undo(scene::Scene &scene);
    bool redo(scene::Scene &scene);
    void clear();
    u32 undo_count() const { return static_cast<u32>(cursor_); }
    u32 redo_count() const { return static_cast<u32>(stack_.size() - cursor_); }
    std::size_t max_depth() const { return max_depth_; }
    const std::string &next_undo_label() const;
    const std::string &next_redo_label() const;

private:
    std::vector<UndoCommand> stack_;
    std::size_t cursor_ = 0;
    std::size_t max_depth_;
};

}  // namespace octa::editor
