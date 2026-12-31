#include "world/visibility.h"

#include <algorithm>

namespace octa::world {

VisibilityScheduler::VisibilityScheduler() = default;

VisibilityScheduler::~VisibilityScheduler() = default;

bool VisibilityScheduler::init(rhi::Device &device, u32 max_queries,
                               u32 queries_per_frame, u32 skip_frames)
{
    shutdown(device);
    if (max_queries == 0 || queries_per_frame == 0 || queries_per_frame > max_queries) {
        return false;
    }
    queries_.reserve(max_queries);
    for (u32 i = 0; i < max_queries; ++i) {
        const rhi::OcclusionQueryHandle q = device.create_occlusion_query();
        if (q == kInvalidHandle) {
            shutdown(device);
            return false;
        }
        queries_.push_back(q);
    }
    queries_per_frame_ = queries_per_frame;
    skip_frames_ = skip_frames;
    frame_ = 0;
    initialized_ = true;
    return true;
}

void VisibilityScheduler::shutdown(rhi::Device &device)
{
    for (rhi::OcclusionQueryHandle q : queries_) {
        if (q != kInvalidHandle) device.destroy_occlusion_query(q);
    }
    queries_.clear();
    entries_.clear();
    initialized_ = false;
    stats_ = VisibilityStats{};
}

void VisibilityScheduler::begin_frame(const Pvs *pvs, const vec3 &eye)
{
    ++frame_;
    pvs_ = pvs;
    if (pvs_ && pvs_->valid()) pvs_->set_view_cell(eye);
    stats_ = VisibilityStats{};
    issued_this_frame_ = 0;
    stats_.active_queries = static_cast<u32>(queries_.size());
}

void VisibilityScheduler::poll(rhi::Device &device)
{
    u32 active = 0;
    for (auto &kv : entries_) {
        Entry &e = kv.second;
        if (e.active_query != 0xFFFFFFFFu) ++active;
        if (!e.pending || e.active_query >= queries_.size()) continue;
        u32 samples = 0;
        const bool ready = device.occlusion_query_result(queries_[e.active_query], samples);
        if (!ready) {
            ++active;
            continue;
        }
        e.pending = false;
        e.active_query = 0xFFFFFFFFu;
        e.visible = samples > 0;
        e.has_cache = true;
        e.last_query_frame = frame_;
        ++stats_.query_ready;
        if (!e.visible) ++stats_.query_culled;
    }
    stats_.active_queries = active;
}

VisibilityScheduler::Entry &VisibilityScheduler::entry(u32 id)
{
    return entries_[id];
}

const VisibilityScheduler::Entry *VisibilityScheduler::find_entry(u32 id) const
{
    const auto it = entries_.find(id);
    return it == entries_.end() ? nullptr : &it->second;
}

bool VisibilityScheduler::should_render(u32 id, const Aabb &box)
{
    ++stats_.candidates;
    if (pvs_ && pvs_->valid() && pvs_->is_occluded(box)) {
        ++stats_.pvs_culled;
        return false;
    }
    const Entry *e = find_entry(id);
    if (e && e->has_cache && skip_frames_ > 0 &&
        frame_ > e->last_query_frame && frame_ - e->last_query_frame < skip_frames_) {
        ++stats_.skipped_frames;
        if (e->visible) ++stats_.visible;
        return e->visible;
    }
    if (!e || !e->has_cache || e->visible) ++stats_.visible;
    return true;
}

bool VisibilityScheduler::begin_query(u32 id, rhi::Device &device)
{
    if (!initialized_ || issued_this_frame_ >= queries_per_frame_) return false;
    Entry &e = entry(id);
    if (e.active_query != 0xFFFFFFFFu || e.pending) return false;
    for (u32 i = 0; i < queries_.size(); ++i) {
        const auto it = std::find_if(entries_.begin(), entries_.end(),
                                     [i](const auto &kv) {
                                         return kv.second.active_query == i;
                                     });
        if (it != entries_.end()) continue;
        if (!device.begin_occlusion_query(queries_[i])) return false;
        e.active_query = i;
        e.pending = false;
        ++issued_this_frame_;
        ++stats_.query_issued;
        return true;
    }
    return false;
}

void VisibilityScheduler::end_query(u32 id, rhi::Device &device)
{
    Entry &e = entry(id);
    if (e.active_query == 0xFFFFFFFFu || e.pending || e.active_query >= queries_.size()) {
        return;
    }
    device.end_occlusion_query(queries_[e.active_query]);
    e.pending = true;
}

bool VisibilityScheduler::is_visible(u32 id) const
{
    const Entry *e = find_entry(id);
    return !e || e->visible;
}

void VisibilityScheduler::set_visible(u32 id, bool visible)
{
    Entry &e = entry(id);
    e.visible = visible;
    e.has_cache = true;
    e.last_query_frame = frame_;
}

void VisibilityScheduler::reset_cache()
{
    entries_.clear();
    stats_ = VisibilityStats{};
}

}  // namespace octa::world
