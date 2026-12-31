#include "gameplay/nav.h"

#include <algorithm>
#include <cmath>
#include <queue>

namespace octa::gameplay {

namespace {

f32 dist3(const vec3 &a, const vec3 &b)
{
    return (a - b).length();
}

}  // namespace

void AvoidSet::add(u32 node, f32 radius)
{
    for (auto &e : entries) {
        if (e.first == node) {
            e.second = radius;
            return;
        }
    }
    entries.push_back({node, radius});
}

bool AvoidSet::contains(u32 node) const
{
    for (const auto &e : entries) {
        if (e.first == node) return true;
    }
    return false;
}

// 公开航点 id 从 1 起（0 = kInvalidHandle）；nodes_/search_ 内部为 0-based 索引。
u32 WaypointGraph::add(const vec3 &pos, f32 weight)
{
    if (nodes_.size() >= kMaxWaypoints) return kInvalidHandle;
    Waypoint w;
    w.pos = pos;
    w.weight = std::max(1.0f, weight);
    nodes_.push_back(w);
    search_.push_back(SearchData{});
    return static_cast<u32>(nodes_.size());
}

bool WaypointGraph::link(u32 a, u32 b)
{
    if (a == b || a == 0 || b == 0 || a > nodes_.size() || b > nodes_.size()) return false;
    if (nodes_[a - 1].links.size() >= kMaxWaypointLinks ||
        nodes_[b - 1].links.size() >= kMaxWaypointLinks) return false;
    if (std::find(nodes_[a - 1].links.begin(), nodes_[a - 1].links.end(), b) !=
        nodes_[a - 1].links.end()) return false;
    nodes_[a - 1].links.push_back(b);
    nodes_[b - 1].links.push_back(a);
    return true;
}

bool WaypointGraph::unlink(u32 a, u32 b)
{
    if (a == 0 || b == 0 || a > nodes_.size() || b > nodes_.size()) return false;
    bool removed = false;
    auto &la = nodes_[a - 1].links;
    auto ita = std::find(la.begin(), la.end(), b);
    if (ita != la.end()) { la.erase(ita); removed = true; }
    auto &lb = nodes_[b - 1].links;
    auto itb = std::find(lb.begin(), lb.end(), a);
    if (itb != lb.end()) { lb.erase(itb); removed = true; }
    return removed;
}

void WaypointGraph::clear()
{
    nodes_.clear();
    search_.clear();
    route_id_ = 0;
}

u32 WaypointGraph::closest(const vec3 &p, f32 max_dist) const
{
    if (spatial_index_.closest) {
        return spatial_index_.closest(spatial_index_.ctx, *this, p, max_dist);
    }
    u32 best = kInvalidHandle;
    f32 best_d = max_dist;
    for (u32 i = 0; i < nodes_.size(); ++i) {
        const f32 d = dist3(nodes_[i].pos, p);
        if (d <= best_d) {
            best_d = d;
            best = i + 1;
        }
    }
    return best;
}

UniformGridIndex::UniformGridIndex(f32 cell_size)
    : cell_size_(std::max(0.25f, cell_size))
{
}

UniformGridIndex::CellKey UniformGridIndex::cell_of(const vec3 &p, f32 s)
{
    auto quant = [s](f32 v) -> i32 {
        const f64 q = std::floor(static_cast<f64>(v) / static_cast<f64>(s));
        return static_cast<i32>(std::max(-1000000.0, std::min(1000000.0, q)));
    };
    return CellKey{quant(p.x), quant(p.y), quant(p.z)};
}

void UniformGridIndex::clear()
{
    cells_.clear();
    lo_ = hi_ = CellKey{0, 0, 0};
}

void UniformGridIndex::rebuild(const WaypointGraph &g)
{
    clear();
    bool first = true;
    for (u32 id = 1; id <= g.size(); ++id) {
        const Waypoint *w = g.node(id);
        if (!w) continue;
        const CellKey k = cell_of(w->pos, cell_size_);
        cells_[k].push_back(id);
        if (first) {
            lo_ = hi_ = k;
            first = false;
        } else {
            lo_ = CellKey{std::min(std::get<0>(lo_), std::get<0>(k)),
                          std::min(std::get<1>(lo_), std::get<1>(k)),
                          std::min(std::get<2>(lo_), std::get<2>(k))};
            hi_ = CellKey{std::max(std::get<0>(hi_), std::get<0>(k)),
                          std::max(std::get<1>(hi_), std::get<1>(k)),
                          std::max(std::get<2>(hi_), std::get<2>(k))};
        }
    }
}

u32 UniformGridIndex::closest(const WaypointGraph &g, const vec3 &p, f32 max_dist) const
{
    if (cells_.empty()) return kInvalidHandle;
    const CellKey ck = cell_of(p, cell_size_);
    const i32 cx = std::get<0>(ck), cy = std::get<1>(ck), cz = std::get<2>(ck);
    const i32 span = std::max({std::abs(cx - std::get<0>(lo_)), std::abs(cx - std::get<0>(hi_)),
                               std::abs(cy - std::get<1>(lo_)), std::abs(cy - std::get<1>(hi_)),
                               std::abs(cz - std::get<2>(lo_)), std::abs(cz - std::get<2>(hi_))});
    const f32 capped = std::min(max_dist, static_cast<f32>(span + 1) * cell_size_);
    const i32 ring_cap = std::min(span, static_cast<i32>(std::ceil(capped / cell_size_)) + 2);
    u32 best = kInvalidHandle;
    f32 best_d = max_dist;

    // 壳层搜索预算超过占用桶数时退化为遍历全部桶：避免查询点远离图时的立方级空转，
    // 且结果与线性扫描严格一致。
    const f64 shell_cells = static_cast<f64>(2 * ring_cap + 1) * (2 * ring_cap + 1) * (2 * ring_cap + 1);
    if (shell_cells > static_cast<f64>(cells_.size()) * 8.0) {
        for (const auto &kv : cells_) {
            for (u32 id : kv.second) {
                const Waypoint *w = g.node(id);
                if (!w) continue;
                const f32 d = dist3(w->pos, p);
                if (d <= best_d) {
                    best_d = d;
                    best = id;
                }
            }
        }
        return best;
    }

    for (i32 r = 0; r <= ring_cap; ++r) {
        const f32 lower = (r > 0) ? static_cast<f32>(r - 1) * cell_size_ : 0.0f;
        if (best != kInvalidHandle && best_d <= lower) break;
        for (i32 dx = -r; dx <= r; ++dx) {
            for (i32 dy = -r; dy <= r; ++dy) {
                for (i32 dz = -r; dz <= r; ++dz) {
                    if (std::max({std::abs(dx), std::abs(dy), std::abs(dz)}) != r) continue;
                    const auto it = cells_.find(CellKey{cx + dx, cy + dy, cz + dz});
                    if (it == cells_.end()) continue;
                    for (u32 id : it->second) {
                        const Waypoint *w = g.node(id);
                        if (!w) continue;
                        const f32 d = dist3(w->pos, p);
                        if (d <= best_d) {
                            best_d = d;
                            best = id;
                        }
                    }
                }
            }
        }
    }
    return best;
}

std::vector<u32> WaypointGraph::find_route(u32 start, u32 goal, const AvoidSet *avoid) const
{
    std::vector<u32> empty;
    if (start == 0 || goal == 0 || start > nodes_.size() || goal > nodes_.size()) return empty;
    if (avoid && (avoid->contains(start) || avoid->contains(goal))) return empty;
    const vec3 &goal_pos = nodes_[goal - 1].pos;
    if (start == goal) return {start};

    if (route_id_ == 0xFFFFFFFFu) {
        for (SearchData &sd : search_) sd.stamp = 0;
        route_id_ = 0;
    }
    ++route_id_;
    const u32 stamp = route_id_;

    using Entry = std::pair<f32, u32>;
    std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> open;

    auto &sd = search_[start - 1];
    sd.stamp = stamp;
    sd.cur = 0.0f;
    sd.est = dist3(nodes_[start - 1].pos, goal_pos);
    sd.prev = kInvalidHandle;
    sd.closed = false;
    open.push({sd.cur + sd.est, start});

    while (!open.empty()) {
        const u32 cur = open.top().second;
        open.pop();
        SearchData &csd = search_[cur - 1];
        if (csd.closed) continue;
        csd.closed = true;
        if (cur == goal) {
            std::vector<u32> route;
            u32 n = goal;
            while (n != kInvalidHandle) {
                route.push_back(n);
                n = search_[n - 1].prev;
            }
            std::reverse(route.begin(), route.end());
            return route;
        }
        for (u32 next : nodes_[cur - 1].links) {
            if (avoid && avoid->contains(next)) continue;
            const f32 step = dist3(nodes_[cur - 1].pos, nodes_[next - 1].pos) * nodes_[next - 1].weight;
            if (!std::isfinite(step)) continue;
            const f32 tentative = csd.cur + step;
            SearchData &nsd = search_[next - 1];
            if (nsd.stamp != stamp || tentative < nsd.cur) {
                nsd.stamp = stamp;
                nsd.cur = tentative;
                nsd.est = dist3(nodes_[next - 1].pos, goal_pos);
                nsd.prev = cur;
                nsd.closed = false;
                open.push({nsd.cur + nsd.est, next});
            }
        }
    }
    return empty;
}

}  // namespace octa::gameplay
