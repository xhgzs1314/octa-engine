#pragma once

#include "core/types.h"
#include "core/math.h"

#include <map>
#include <tuple>
#include <utility>
#include <vector>

namespace octa::gameplay {

class WaypointGraph;

// 可插拔最近点空间索引；为 nullptr 时 WaypointGraph::closest 走线性扫描。
struct SpatialIndex {
    u32 (*closest)(void *ctx, const WaypointGraph &g, const vec3 &p, f32 max_dist) = nullptr;
    void *ctx = nullptr;
};

constexpr u32 kMaxWaypoints = 65534;
constexpr u32 kMaxWaypointLinks = 6;

struct Waypoint {
    vec3 pos{};
    f32 weight = 1.0f;  // >=1，权重越大越不倾向经过
    std::vector<u32> links;
};

// 软障碍：只影响单次 A* 搜索，不修改图结构。
struct AvoidSet {
    std::vector<std::pair<u32, f32>> entries;

    void add(u32 node, f32 radius = 0.0f);
    void clear() { entries.clear(); }
    bool contains(u32 node) const;
};

// 轻量导航图 + A* 原语。空间索引/避障策略由调用方按需替换，不写死在引擎内。
class WaypointGraph {
public:
    // 航点 id 从 1 起（0 = kInvalidHandle）
    u32 add(const vec3 &pos, f32 weight = 1.0f);
    bool link(u32 a, u32 b);
    bool unlink(u32 a, u32 b);
    void clear();
    u32 size() const { return static_cast<u32>(nodes_.size()); }
    const Waypoint *node(u32 id) const
    {
        return (id != 0 && id <= nodes_.size()) ? &nodes_[id - 1] : nullptr;
    }
    u32 closest(const vec3 &p, f32 max_dist = 1e30f) const;
    void set_spatial_index(const SpatialIndex &idx) { spatial_index_ = idx; }
    void clear_spatial_index() { spatial_index_ = SpatialIndex{}; }

    // 返回含起终点的路线；起点/终点非法、被软障碍阻塞或不可达时返回空。
    std::vector<u32> find_route(u32 start, u32 goal, const AvoidSet *avoid = nullptr) const;
    u32 search_count() const { return route_id_; }

private:
    struct SearchData {
        f32 cur = 0.0f;
        f32 est = 0.0f;
        u32 prev = kInvalidHandle;
        u32 stamp = 0;
        bool closed = false;
    };

    std::vector<Waypoint> nodes_;
    mutable std::vector<SearchData> search_;
    mutable u32 route_id_ = 0;
    SpatialIndex spatial_index_{};
};

// 均匀网格哈希广相：ring 扩展按距离下界提前终止，保证与线性最近点结果一致。
// 图增删航点后需调用 rebuild() 刷新索引。
class UniformGridIndex {
public:
    explicit UniformGridIndex(f32 cell_size = 8.0f);
    void rebuild(const WaypointGraph &g);
    void clear();
    u32 closest(const WaypointGraph &g, const vec3 &p, f32 max_dist) const;
    SpatialIndex spatial_index() { return SpatialIndex{&UniformGridIndex::closest_thunk, this}; }
    f32 cell_size() const { return cell_size_; }
    u32 cell_count() const { return static_cast<u32>(cells_.size()); }

private:
    using CellKey = std::tuple<i32, i32, i32>;
    static u32 closest_thunk(void *ctx, const WaypointGraph &g, const vec3 &p, f32 max_dist)
    {
        return static_cast<UniformGridIndex *>(ctx)->closest(g, p, max_dist);
    }
    static CellKey cell_of(const vec3 &p, f32 s);

    f32 cell_size_;
    std::map<CellKey, std::vector<u32>> cells_;
    CellKey lo_{0, 0, 0};
    CellKey hi_{0, 0, 0};
};

}  // namespace octa::gameplay
