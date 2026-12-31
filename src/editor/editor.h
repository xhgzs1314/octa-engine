#pragma once

#include "core/input.h"
#include "core/math.h"
#include "editor/prefab.h"
#include "editor/ui.h"
#include "editor/undo.h"
#include "scene/scene.h"

#include <string>
#include <vector>

namespace octa::i18n {
class Localization;
}

namespace octa::editor {

enum class EditorTool : u32 { Select = 0, Move = 1, Rotate = 2, Scale = 3 };

// UI 布局辅助（像素坐标，左上原点），供 build_ui 与自动化点击测试共用
UiRect editor_tool_button_rect(u32 tool_index, f32 width);
UiRect editor_undo_button_rect(f32 width);
UiRect editor_redo_button_rect(f32 width);
UiRect editor_entity_row_rect(u32 row, f32 width);

// 场景编辑器核心：选择/工具/编辑操作自动记录 undo；prefab 保存与实例化；即时模式 UI 构建。
// 不拥有资源/GPU 句柄，只操作 Scene。
class Editor {
public:
    explicit Editor(scene::Scene &scene);

    // 选择与工具
    void select(scene::EntityId id);
    void clear_selection();
    scene::EntityId selected() const { return selected_; }
    bool has_selection() const;
    EditorTool tool() const { return tool_; }
    void set_tool(EditorTool tool) { tool_ = tool; }
    const char *tool_name() const;

    // 编辑操作（每个成功操作记录一条 undo）
    scene::EntityId create_entity(const std::string &name,
                                  const scene::Transform &initial = scene::Transform{});
    bool destroy_entity(scene::EntityId id);
    bool set_transform(scene::EntityId id, const scene::Transform &t);
    bool translate(scene::EntityId id, const vec3 &delta);
    bool rename_entity(scene::EntityId id, const std::string &name);
    bool set_material_override(scene::EntityId id, const std::string &vslot,
                               const std::string &material);
    bool set_light(scene::EntityId id, const scene::PointLightComponent &light);
    bool set_camera(scene::EntityId id, const scene::CameraComponent &camera);
    bool set_parent(scene::EntityId child, scene::EntityId parent);

    // 撤销/重做
    bool undo();
    bool redo();
    bool can_undo() const { return undo_.can_undo(); }
    bool can_redo() const { return undo_.can_redo(); }
    UndoStack &undo_stack() { return undo_; }
    const UndoStack &undo_stack() const { return undo_; }

    // 快捷键：Z=undo，Y=redo，1/2/3=Move/Rotate/Scale，Delete=删除选中
    bool handle_shortcut(const InputState &input);
    // 射线拾取选中
    bool pick(const Ray &ray, f32 max_dist);

    // prefab
    bool save_selection_prefab(const std::string &path, const std::string &name = "prefab");
    std::vector<scene::EntityId> spawn_prefab(const Prefab &prefab, const vec3 &offset);

    // 生成并处理 UI：工具栏（Select/Move/Rotate/Scale + Undo/Redo）、实体列表、属性面板
    void build_ui(UiContext &ui, UiDrawList &draw, f32 width, f32 height);
    void set_localization(const i18n::Localization *loc) { loc_ = loc; }

    scene::Scene &scene() { return scene_; }
    const scene::Scene &scene() const { return scene_; }

private:
    void commit(const char *label, SceneState &before);
    std::string tr(const char *key, const char *fallback) const;

    scene::Scene &scene_;
    const i18n::Localization *loc_ = nullptr;
    UndoStack undo_;
    scene::EntityId selected_ = scene::kInvalidEntity;
    EditorTool tool_ = EditorTool::Move;
};

}  // namespace octa::editor
