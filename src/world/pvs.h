#pragma once

#include "core/math.h"
#include "core/types.h"
#include "world/cube_world.h"

#include <vector>

namespace octa::world {

struct PvsStats {
    u32 view_cells = 0;        // 视线格数
    u32 occluder_nodes = 0;    // 合并后的实心遮挡体数
    u32 hidden_entries = 0;    // 隐藏位集池条目数（去重后）
    u32 dedup_saved = 0;       // 去重节省的位集行数
    f32 avg_visible_ratio = 0.0f;  // 平均可见视线格比例
};

// 视线格 PVS：从实心体素盒生成保守体素束（shaft）可见性位集。
// 透明/非实心体（Water/Grass/Sky）不参与实心遮挡，另留材质层查询。
class Pvs {
public:
    // 兼容旧接口：max_cells 映射为视线格网格上限（≤8 轴）
    bool compute_from_world(const CubeWorld &world, u32 max_cells = 8);
    // 按 viewcell_size 划分视线格并计算保守体素束可见性
    bool compute_view_cells(const CubeWorld &world, u32 viewcell_size = 32);

    void set_view_cell(const vec3 &pos) const;
    void clear_view_cell() const { active_cell_ = kInvalidIndex; }
    bool has_view_cell() const { return active_cell_ < cell_count_; }
    u32 active_cell() const { return active_cell_; }

    u32 cell_of(i32 x, i32 y, i32 z) const;
    u32 cell_of(const vec3 &p) const;
    u32 cell_count() const { return cell_count_; }
    u32 grid_dim() const { return grid_dim_; }
    u32 cell_size() const { return cell_size_; }
    bool valid() const { return cell_count_ > 0 && !hidden_pool_.empty(); }

    bool is_visible(u32 from_cell, u32 to_cell) const;
    u32 visible_count(u32 from_cell) const;
    // 当前视线格对任意实心 AABB 的保守遮挡判定
    bool is_occluded(const Aabb &box) const;
    // 透明/特殊材质层：位于当前视线格内可见，否则随实心遮挡隐藏
    bool material_occluded(CubeKind kind, const Aabb &box) const;

    // 运行时动态实体遮挡体（不重算静态位集，仅参与 is_occluded/material_occluded 与逐面剔除）
    void set_dynamic_occluders(std::vector<Aabb> boxes);
    void add_dynamic_occluder(const Aabb &box);
    void clear_dynamic_occluders() { dynamic_occluders_.clear(); }
    u32 dynamic_occluder_count() const { return static_cast<u32>(dynamic_occluders_.size()); }
    const std::vector<Aabb> &dynamic_occluders() const { return dynamic_occluders_; }

    const PvsStats &stats() const { return stats_; }
    const Aabb &cell_bounds(u32 cell) const { return cell_bounds_[cell]; }
    const std::vector<Aabb> &occluder_boxes() const { return occluder_boxes_; }

private:
    static constexpr u32 kInvalidIndex = 0xFFFFFFFFu;
    bool is_occluded_from(u32 from_cell, const Aabb &box,
                          const std::vector<u32> &sorted_blockers) const;
    bool is_occluded_from(u32 from_cell, const Aabb &box) const;
    static bool shaft_blocks(const Aabb &view, const Aabb &blocker, const Aabb &target);
    void build_occluders(const CubeWorld &world);

    u32 grid_dim_ = 0;
    u32 cell_size_ = 1;
    u32 cell_count_ = 0;
    u32 words_per_cell_ = 0;
    mutable u32 active_cell_ = kInvalidIndex;
    std::vector<Aabb> cell_bounds_;
    std::vector<Aabb> occluder_boxes_;       // 精确实心盒（用于面 AABB 严格保守遮挡）
    std::vector<Aabb> coarse_occluders_;     // 视线格尺寸扩张后的粗遮挡盒（用于视线格间位集）
    std::vector<Aabb> dynamic_occluders_;    // 运行时动态实体保守遮挡盒
    std::vector<u32> hidden_offset_;  // 每视线格在池中的位集偏移
    std::vector<u64> hidden_pool_;    // 去重后的隐藏位集
    PvsStats stats_;
};

}  // namespace octa::world
