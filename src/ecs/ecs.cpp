#include "ecs/ecs.h"

#include <algorithm>

namespace octa::ecs {

World::EntitySlot *World::resolve(Entity e)
{
    const u32 slot = entity_slot(e);
    if (slot >= slots_.size()) return nullptr;
    EntitySlot &s = slots_[slot];
    if (!s.alive || s.generation != entity_generation(e)) return nullptr;
    return &s;
}

const World::EntitySlot *World::resolve(Entity e) const
{
    const u32 slot = entity_slot(e);
    if (slot >= slots_.size()) return nullptr;
    const EntitySlot &s = slots_[slot];
    if (!s.alive || s.generation != entity_generation(e)) return nullptr;
    return &s;
}

Entity World::create_entity()
{
    u32 slot = 0;
    if (!free_slots_.empty()) {
        slot = free_slots_.back();
        free_slots_.pop_back();
    } else {
        slot = static_cast<u32>(slots_.size());
        slots_.emplace_back();
    }
    EntitySlot &s = slots_[slot];
    s.generation = s.generation == 0xFFFFu ? 1u : s.generation + 1u;
    s.alive = true;
    ++alive_count_;
    return make_entity(slot, s.generation);
}

Entity World::create_entity_reserved(u32 slot, u32 generation)
{
    if (generation == 0 || slot >= 0xFFFFu) return kInvalidEntity;
    if (slot >= slots_.size()) {
        const u32 old_size = static_cast<u32>(slots_.size());
        slots_.resize(static_cast<std::size_t>(slot) + 1);
        for (u32 gap = old_size; gap < slot; ++gap) free_slots_.push_back(gap);
    }
    EntitySlot &s = slots_[slot];
    if (s.alive) return kInvalidEntity;
    // 保留的槽位若已在 free list 中必须移除，避免后续 create_entity 重复分配同一槽位
    auto fit = std::find(free_slots_.begin(), free_slots_.end(), slot);
    if (fit != free_slots_.end()) free_slots_.erase(fit);
    s.generation = generation;
    s.alive = true;
    ++alive_count_;
    return make_entity(slot, generation);
}

bool World::destroy_entity(Entity e)
{
    EntitySlot *s = resolve(e);
    if (!s) return false;
    // 清理父子关系：子实体脱离，父实体的子列表移除自身
    auto children_it = children_.find(e);
    if (children_it != children_.end()) {
        for (Entity child : children_it->second) {
            if (ParentComponent *pc = get<ParentComponent>(child)) {
                if (pc->parent == e) remove<ParentComponent>(child);
            }
        }
        children_.erase(children_it);
    }
    if (const ParentComponent *pc = get<ParentComponent>(e)) {
        auto pit = children_.find(pc->parent);
        if (pit != children_.end()) {
            auto &list = pit->second;
            list.erase(std::remove(list.begin(), list.end(), e), list.end());
        }
    }
    remove_all(e);
    s->alive = false;
    free_slots_.push_back(entity_slot(e));
    --alive_count_;
    return true;
}

bool World::valid(Entity e) const { return resolve(e) != nullptr; }

void World::clear()
{
    slots_.clear();
    free_slots_.clear();
    alive_count_ = 0;
    for (auto &pool : pools_) pool->clear();
    children_.clear();
}

std::vector<Entity> World::entities() const
{
    std::vector<Entity> out;
    out.reserve(alive_count_);
    for (u32 slot = 0; slot < slots_.size(); ++slot) {
        if (slots_[slot].alive) out.push_back(make_entity(slot, slots_[slot].generation));
    }
    return out;
}

const char *World::component_name(ComponentId id) const
{
    if (id == kInvalidComponent || id > component_names_.size()) return "";
    return component_names_[id - 1].c_str();
}

u32 World::component_count(ComponentId id) const
{
    if (id == kInvalidComponent || id > pools_.size()) return 0;
    return pools_[id - 1]->size();
}

void World::remove_all(Entity e)
{
    for (auto &pool : pools_) pool->remove(e);
}

SystemId World::add_system(const std::string &name, std::function<void(World &, f32)> fn,
                           i32 order)
{
    SystemEntry entry;
    entry.id = static_cast<SystemId>(systems_.size()) + 1;
    entry.name = name;
    entry.fn = std::move(fn);
    entry.order = order;
    entry.seq = system_seq_++;
    systems_.push_back(std::move(entry));
    return systems_.back().id;
}

bool World::remove_system(SystemId id)
{
    if (id == kInvalidSystem || id > systems_.size()) return false;
    SystemEntry &s = systems_[id - 1];
    if (!s.alive) return false;
    s.alive = false;
    s.fn = nullptr;
    return true;
}

bool World::set_system_enabled(SystemId id, bool enabled)
{
    if (id == kInvalidSystem || id > systems_.size()) return false;
    SystemEntry &s = systems_[id - 1];
    if (!s.alive) return false;
    s.enabled = enabled;
    return true;
}

bool World::system_enabled(SystemId id) const
{
    if (id == kInvalidSystem || id > systems_.size()) return false;
    const SystemEntry &s = systems_[id - 1];
    return s.alive && s.enabled;
}

u32 World::system_count() const
{
    u32 n = 0;
    for (const SystemEntry &s : systems_) {
        if (s.alive) ++n;
    }
    return n;
}

u32 World::system_run_count(SystemId id) const
{
    if (id == kInvalidSystem || id > systems_.size()) return 0;
    return systems_[id - 1].run_count;
}

void World::run_systems(f32 dt)
{
    std::vector<SystemId> order;
    order.reserve(systems_.size());
    for (const SystemEntry &s : systems_) {
        if (s.alive && s.enabled) order.push_back(s.id);
    }
    std::sort(order.begin(), order.end(), [this](SystemId a, SystemId b) {
        const SystemEntry &sa = systems_[a - 1];
        const SystemEntry &sb = systems_[b - 1];
        if (sa.order != sb.order) return sa.order < sb.order;
        return sa.seq < sb.seq;
    });
    for (SystemId id : order) {
        // 系统执行期间可能新增/移除系统，按 id 重新查找并复制回调
        if (id == kInvalidSystem || id > systems_.size()) continue;
        if (!systems_[id - 1].alive) continue;
        std::function<void(World &, f32)> fn = systems_[id - 1].fn;
        if (!fn) continue;
        ++systems_[id - 1].run_count;
        fn(*this, dt);
    }
}

bool World::set_parent(Entity child, Entity parent)
{
    if (!valid(child) || !valid(parent)) return false;
    if (child == parent) return false;
    // 防止把节点挂到自己的后代下形成环
    if (is_descendant(parent, child)) return false;
    if (const ParentComponent *pc = get<ParentComponent>(child)) {
        if (pc->parent == parent) return true;
        auto pit = children_.find(pc->parent);
        if (pit != children_.end()) {
            auto &list = pit->second;
            list.erase(std::remove(list.begin(), list.end(), child), list.end());
        }
    }
    if (!add<ParentComponent>(child, ParentComponent{parent})) return false;
    auto &list = children_[parent];
    if (std::find(list.begin(), list.end(), child) == list.end()) list.push_back(child);
    return true;
}

bool World::clear_parent(Entity child)
{
    if (!valid(child)) return false;
    const ParentComponent *pc = get<ParentComponent>(child);
    if (!pc) return true;
    auto pit = children_.find(pc->parent);
    if (pit != children_.end()) {
        auto &list = pit->second;
        list.erase(std::remove(list.begin(), list.end(), child), list.end());
    }
    return remove<ParentComponent>(child);
}

bool World::is_descendant(Entity node, Entity potential_ancestor) const
{
    if (!valid(node) || !valid(potential_ancestor)) return false;
    if (node == potential_ancestor) return true;
    Entity cur = node;
    for (int depth = 0; depth < 64; ++depth) {
        const ParentComponent *pc = get<ParentComponent>(cur);
        if (!pc || pc->parent == kInvalidEntity) return false;
        if (pc->parent == potential_ancestor) return true;
        cur = pc->parent;
    }
    return false;
}

Entity World::parent_of(Entity child) const
{
    const ParentComponent *pc = get<ParentComponent>(child);
    return pc ? pc->parent : kInvalidEntity;
}

std::vector<Entity> World::children_of(Entity parent) const
{
    auto it = children_.find(parent);
    if (it == children_.end()) return {};
    return it->second;
}

}  // namespace octa::ecs
