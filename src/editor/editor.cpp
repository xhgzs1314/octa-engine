#include "editor/editor.h"

#include "core/log.h"

#include <cstdio>
#include <cstring>

namespace octa::editor {

namespace {

constexpr f32 kToolbarX = 12.0f;
constexpr f32 kToolbarY = 12.0f;
constexpr f32 kToolbarH = 44.0f;
constexpr f32 kToolStartX = 150.0f;
constexpr f32 kToolW = 84.0f;
constexpr f32 kToolGap = 6.0f;
constexpr f32 kToolY = 20.0f;
constexpr f32 kToolH = 28.0f;
constexpr f32 kEntitiesY = 64.0f;
constexpr f32 kEntitiesW = 220.0f;
constexpr f32 kEntitiesH = 220.0f;
constexpr f32 kInspectorX = 244.0f;
constexpr f32 kInspectorY = 64.0f;
constexpr f32 kInspectorH = 220.0f;
constexpr f32 kRowH = 20.0f;
constexpr f32 kRowStartY = 92.0f;
constexpr f32 kRowStep = 23.0f;
constexpr u32 kMaxVisibleRows = 7;

const UiColor kPanelFill{0.11f, 0.13f, 0.17f, 0.94f};
const UiColor kPanelBorder{0.35f, 0.42f, 0.55f, 1.0f};
const UiColor kTextColor{0.92f, 0.95f, 1.0f, 1.0f};
const UiColor kDimText{0.62f, 0.68f, 0.78f, 1.0f};
const UiColor kButtonFill{0.20f, 0.24f, 0.32f, 1.0f};
const UiColor kButtonHover{0.28f, 0.34f, 0.45f, 1.0f};
const UiColor kButtonActive{0.22f, 0.52f, 0.88f, 1.0f};

}  // namespace

UiRect editor_tool_button_rect(u32 tool_index, f32)
{
    return {kToolStartX + static_cast<f32>(tool_index) * (kToolW + kToolGap), kToolY, kToolW,
            kToolH};
}

UiRect editor_undo_button_rect(f32 width)
{
    return {width - 12.0f - 172.0f, kToolY, 82.0f, kToolH};
}

UiRect editor_redo_button_rect(f32 width)
{
    return {width - 12.0f - 84.0f, kToolY, 82.0f, kToolH};
}

UiRect editor_entity_row_rect(u32 row, f32)
{
    return {18.0f, kRowStartY + static_cast<f32>(row) * kRowStep, 208.0f, kRowH};
}

Editor::Editor(scene::Scene &scene) : scene_(scene) {}

void Editor::select(scene::EntityId id)
{
    selected_ = scene_.valid(id) ? id : scene::kInvalidEntity;
}

void Editor::clear_selection() { selected_ = scene::kInvalidEntity; }

bool Editor::has_selection() const { return selected_ != scene::kInvalidEntity && scene_.valid(selected_); }

const char *Editor::tool_name() const
{
    switch (tool_) {
    case EditorTool::Select:
        return "select";
    case EditorTool::Rotate:
        return "rotate";
    case EditorTool::Scale:
        return "scale";
    case EditorTool::Move:
    default:
        return "move";
    }
}

void Editor::commit(const char *label, SceneState &before)
{
    SceneState after = capture_scene_state(scene_);
    undo_.push(label ? label : "edit", std::move(before), std::move(after));
}

scene::EntityId Editor::create_entity(const std::string &name, const scene::Transform &initial)
{
    SceneState before = capture_scene_state(scene_);
    const scene::EntityId id = scene_.create_entity(name.c_str());
    if (id == scene::kInvalidEntity) return id;
    if (auto *tr = scene_.get_transform(id)) *tr = initial;
    selected_ = id;
    commit("create", before);
    return id;
}

bool Editor::destroy_entity(scene::EntityId id)
{
    if (!scene_.valid(id)) return false;
    SceneState before = capture_scene_state(scene_);
    const bool ok = scene_.destroy_entity(id);
    if (!ok) return false;
    if (selected_ == id) selected_ = scene::kInvalidEntity;
    commit("destroy", before);
    return true;
}

bool Editor::set_transform(scene::EntityId id, const scene::Transform &t)
{
    if (!scene_.valid(id)) return false;
    SceneState before = capture_scene_state(scene_);
    if (auto *tr = scene_.get_transform(id)) *tr = t;
    commit("transform", before);
    return true;
}

bool Editor::translate(scene::EntityId id, const vec3 &delta)
{
    if (!scene_.valid(id)) return false;
    SceneState before = capture_scene_state(scene_);
    if (auto *tr = scene_.get_transform(id)) tr->position += delta;
    commit("translate", before);
    return true;
}

bool Editor::rename_entity(scene::EntityId id, const std::string &name)
{
    if (!scene_.valid(id)) return false;
    SceneState before = capture_scene_state(scene_);
    if (auto *n = scene_.get_name(id)) n->name = name;
    commit("rename", before);
    return true;
}

bool Editor::set_material_override(scene::EntityId id, const std::string &vslot,
                                   const std::string &material)
{
    if (!scene_.valid(id)) return false;
    SceneState before = capture_scene_state(scene_);
    if (auto *mr = scene_.get_mesh_renderer(id)) mr->slot_overrides[vslot] = material;
    commit("material", before);
    return true;
}

bool Editor::set_light(scene::EntityId id, const scene::PointLightComponent &light)
{
    if (!scene_.valid(id)) return false;
    SceneState before = capture_scene_state(scene_);
    if (auto *l = scene_.get_light(id)) *l = light;
    commit("light", before);
    return true;
}

bool Editor::set_camera(scene::EntityId id, const scene::CameraComponent &camera)
{
    if (!scene_.valid(id)) return false;
    SceneState before = capture_scene_state(scene_);
    if (auto *c = scene_.get_camera(id)) *c = camera;
    commit("camera", before);
    return true;
}

bool Editor::set_parent(scene::EntityId child, scene::EntityId parent)
{
    if (!scene_.valid(child)) return false;
    if (parent != scene::kInvalidEntity && !scene_.valid(parent)) return false;
    SceneState before = capture_scene_state(scene_);
    const bool ok = parent == scene::kInvalidEntity ? scene_.clear_parent(child)
                                                     : scene_.set_parent(child, parent);
    if (!ok) return false;
    commit("parent", before);
    return true;
}

bool Editor::undo()
{
    if (!undo_.undo(scene_)) return false;
    if (!scene_.valid(selected_)) selected_ = scene::kInvalidEntity;
    return true;
}

bool Editor::redo()
{
    if (!undo_.redo(scene_)) return false;
    if (!scene_.valid(selected_)) selected_ = scene::kInvalidEntity;
    return true;
}

bool Editor::handle_shortcut(const InputState &input)
{
    bool handled = false;
    if (input.key_pressed('Z')) {
        handled = undo() || handled;
    }
    if (input.key_pressed('Y')) {
        handled = redo() || handled;
    }
    if (input.key_pressed('1')) {
        tool_ = EditorTool::Move;
        handled = true;
    }
    if (input.key_pressed('2')) {
        tool_ = EditorTool::Rotate;
        handled = true;
    }
    if (input.key_pressed('3')) {
        tool_ = EditorTool::Scale;
        handled = true;
    }
    if (input.key_pressed(0x2E) && has_selection()) {
        handled = destroy_entity(selected_) || handled;
    }
    return handled;
}

bool Editor::pick(const Ray &ray, f32 max_dist)
{
    scene::RaycastResult res;
    if (!scene_.raycast(ray, max_dist, res)) {
        clear_selection();
        return false;
    }
    select(res.entity);
    return true;
}

bool Editor::save_selection_prefab(const std::string &path, const std::string &name)
{
    if (!has_selection()) return false;
    std::vector<scene::EntityId> ids{selected_};
    const Prefab prefab = capture_prefab(scene_, ids, name);
    if (!prefab.valid()) return false;
    return save_prefab(path, prefab);
}

std::vector<scene::EntityId> Editor::spawn_prefab(const Prefab &prefab, const vec3 &offset)
{
    std::vector<scene::EntityId> ids;
    if (!prefab.valid()) return ids;
    SceneState before = capture_scene_state(scene_);
    ids = instantiate_prefab(scene_, prefab, offset, nullptr);
    if (!ids.empty()) {
        selected_ = ids.front();
        commit("spawn_prefab", before);
    }
    return ids;
}

void Editor::build_ui(UiContext &ui, UiDrawList &draw, f32 width, f32 height)
{
    if (width < 200.0f || height < 120.0f) return;
    // 顶部工具栏
    draw.panel({kToolbarX, kToolbarY, width - 24.0f, kToolbarH}, kPanelFill, kPanelBorder, 1.0f);
    draw.text(kToolbarX + 12.0f, kToolbarY + 12.0f, "OCTA EDITOR", kTextColor, 1.6f);

    static const char *kToolLabels[4] = {"SELECT", "MOVE", "ROTATE", "SCALE"};
    for (u32 i = 0; i < 4; ++i) {
        const UiRect r = editor_tool_button_rect(i, width);
        const bool hovered = ui.is_hovered(r);
        const bool active = static_cast<u32>(tool_) == i;
        const UiColor fill = active ? kButtonActive : (hovered ? kButtonHover : kButtonFill);
        draw.panel(r, fill, kPanelBorder, 1.0f);
        draw.text(r.x + 8.0f, r.y + 10.0f, kToolLabels[i], kTextColor, 1.0f);
        if (ui.click(100u + i, r)) {
            tool_ = static_cast<EditorTool>(i);
        }
    }

    const UiRect undo_r = editor_undo_button_rect(width);
    const UiRect redo_r = editor_redo_button_rect(width);
    draw.panel(undo_r, ui.is_hovered(undo_r) ? kButtonHover : kButtonFill, kPanelBorder, 1.0f);
    draw.text(undo_r.x + 14.0f, undo_r.y + 10.0f, "UNDO", can_undo() ? kTextColor : kDimText, 1.0f);
    if (ui.click(300, undo_r) && can_undo()) undo();
    draw.panel(redo_r, ui.is_hovered(redo_r) ? kButtonHover : kButtonFill, kPanelBorder, 1.0f);
    draw.text(redo_r.x + 14.0f, redo_r.y + 10.0f, "REDO", can_redo() ? kTextColor : kDimText, 1.0f);
    if (ui.click(301, redo_r) && can_redo()) redo();

    // 实体列表（以 const 视图读取组件，UI 绘制不得修改场景）
    const scene::Scene &cs = scene_;
    const UiRect ent_panel{kToolbarX, kEntitiesY, kEntitiesW, kEntitiesH};
    draw.panel(ent_panel, kPanelFill, kPanelBorder, 1.0f);
    draw.text(ent_panel.x + 10.0f, ent_panel.y + 8.0f, "ENTITIES", kTextColor, 1.0f);
    const auto ids = scene_.entities();
    const u32 visible = ids.size() < kMaxVisibleRows ? static_cast<u32>(ids.size())
                                                     : kMaxVisibleRows;
    for (u32 i = 0; i < visible; ++i) {
        const UiRect row = editor_entity_row_rect(i, width);
        const bool sel = ids[i] == selected_;
        const UiColor fill = sel ? kButtonActive : (ui.is_hovered(row) ? kButtonHover : kButtonFill);
        draw.rect(row.x, row.y, row.w, row.h, fill);
        const auto *name = cs.get_name(ids[i]);
        char label[64];
        std::snprintf(label, sizeof(label), "%s%s", sel ? "*" : " ",
                      name ? name->name.c_str() : "ENTITY");
        draw.text(row.x + 6.0f, row.y + 6.0f, label, kTextColor, 1.0f);
        if (ui.click(200u + i, row)) {
            select(ids[i]);
        }
    }
    if (ids.empty()) {
        draw.text(ent_panel.x + 10.0f, kRowStartY + 6.0f, "EMPTY", kDimText, 1.0f);
    }

    // 属性面板
    const f32 insp_w = width - kInspectorX - 12.0f;
    if (insp_w > 120.0f) {
        const UiRect insp{kInspectorX, kInspectorY, insp_w, kInspectorH};
        draw.panel(insp, kPanelFill, kPanelBorder, 1.0f);
        draw.text(insp.x + 10.0f, insp.y + 8.0f, "INSPECTOR", kTextColor, 1.0f);
        f32 ty = insp.y + 32.0f;
        if (has_selection()) {
            if (const auto *n = cs.get_name(selected_)) {
                char buf[96];
                std::snprintf(buf, sizeof(buf), "NAME: %s", n->name.c_str());
                draw.text(insp.x + 10.0f, ty, buf, kTextColor, 1.0f);
                ty += 16.0f;
            }
            if (const auto *t = cs.get_transform(selected_)) {
                char buf[128];
                std::snprintf(buf, sizeof(buf), "POS: %.2f %.2f %.2f", t->position.x,
                              t->position.y, t->position.z);
                draw.text(insp.x + 10.0f, ty, buf, kTextColor, 1.0f);
                ty += 16.0f;
                std::snprintf(buf, sizeof(buf), "ROT: %.1f %.1f %.1f", t->rotation_deg.x,
                              t->rotation_deg.y, t->rotation_deg.z);
                draw.text(insp.x + 10.0f, ty, buf, kTextColor, 1.0f);
                ty += 16.0f;
            }
            if (const auto *mr = cs.get_mesh_renderer(selected_)) {
                char buf[128];
                std::snprintf(buf, sizeof(buf), "MESH: %s", mr->mesh_name.c_str());
                draw.text(insp.x + 10.0f, ty, buf, kTextColor, 1.0f);
                ty += 16.0f;
            }
            char buf[96];
            std::snprintf(buf, sizeof(buf), "ID: %u PARENT: %u", static_cast<unsigned>(selected_),
                          static_cast<unsigned>(scene_.world().parent_of(selected_)));
            draw.text(insp.x + 10.0f, ty, buf, kDimText, 1.0f);
        } else {
            draw.text(insp.x + 10.0f, ty, "NO SELECTION", kDimText, 1.0f);
        }
    }

    // 底部状态栏
    char status[128];
    std::snprintf(status, sizeof(status), "TOOL=%s ENT=%u SEL=%s UNDO=%u REDO=%u", tool_name(),
                  static_cast<unsigned>(scene_.entity_count()),
                  has_selection() ? "YES" : "NO", undo_.undo_count(), undo_.redo_count());
    draw.text(16.0f, height - 22.0f, status, kTextColor, 1.0f);
}

}  // namespace octa::editor
