#pragma once

#include "rhi/rhi.h"
#include "world/pvs.h"

#include <unordered_map>
#include <vector>

namespace octa::world {

struct VisibilityStats {
    u32 candidates = 0;      // 本帧提交的对象数
    u32 pvs_culled = 0;      // PVS 静态+动态体素束剔除
    u32 query_culled = 0;    // 上一帧 GPU 遮挡查询判定为不可见
    u32 query_issued = 0;    // 本帧发起的 GPU 遮挡查询
    u32 query_ready = 0;     // 本帧回收并就绪的查询
    u32 visible = 0;         // 本帧实际绘制的对象数
    u32 skipped_frames = 0;  // 跳帧沿用缓存的次数
    u32 active_queries = 0;  // 当前在飞/待回收的查询
};

// 渐进式遮挡调度：PVS 静态位集 + 动态实体遮挡体 + 硬件 OcclusionQuery 跳帧预算融合。
// 用法：begin_frame → poll(回收上一帧) → 对每个对象 should_render / begin_query / 绘制 /
// end_query → 下一帧 poll。无 GPU 查询时退化为纯 PVS 判定。
class VisibilityScheduler {
public:
    VisibilityScheduler();
    ~VisibilityScheduler();
    VisibilityScheduler(const VisibilityScheduler &) = delete;
    VisibilityScheduler &operator=(const VisibilityScheduler &) = delete;

    bool init(rhi::Device &device, u32 max_queries = 32, u32 queries_per_frame = 8,
              u32 skip_frames = 2);
    void shutdown(rhi::Device &device);
    bool initialized() const { return initialized_; }

    void begin_frame(const Pvs *pvs, const vec3 &eye);
    void poll(rhi::Device &device);

    // PVS 剔除 + 跳帧缓存判定；返回 true 表示本帧应提交绘制
    bool should_render(u32 id, const Aabb &box);
    // 为对象发起一次 GPU 遮挡查询（由调用方包裹其绘制调用）
    bool begin_query(u32 id, rhi::Device &device);
    void end_query(u32 id, rhi::Device &device);
    bool is_visible(u32 id) const;
    void set_visible(u32 id, bool visible);

    const VisibilityStats &stats() const { return stats_; }
    u32 query_pool_size() const { return static_cast<u32>(queries_.size()); }
    void reset_cache();

private:
    struct Entry {
        bool visible = true;
        bool has_cache = false;
        u32 last_query_frame = 0;
        u32 active_query = 0xFFFFFFFFu;  // 索引到 queries_
        bool pending = false;
    };
    Entry &entry(u32 id);
    const Entry *find_entry(u32 id) const;

    std::vector<rhi::OcclusionQueryHandle> queries_;
    std::unordered_map<u32, Entry> entries_;
    const Pvs *pvs_ = nullptr;
    VisibilityStats stats_;
    u32 frame_ = 0;
    u32 queries_per_frame_ = 8;
    u32 skip_frames_ = 2;
    u32 issued_this_frame_ = 0;
    bool initialized_ = false;
};

}  // namespace octa::world
