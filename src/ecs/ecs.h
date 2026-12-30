#pragma once

#include "core/types.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <tuple>
#include <typeindex>
#include <typeinfo>
#include <unordered_map>
#include <utility>
#include <vector>

namespace octa::ecs {

// 代际实体句柄：低 16 位槽索引 + 高 16 位代际，销毁后旧句柄失效
using Entity = u32;
constexpr Entity kInvalidEntity = 0;

inline u32 entity_slot(Entity e) { return e & 0xFFFFu; }
inline u32 entity_generation(Entity e) { return (e >> 16) & 0xFFFFu; }
inline Entity make_entity(u32 slot, u32 generation)
{
    return (generation << 16) | (slot & 0xFFFFu);
}

using ComponentId = u32;
constexpr ComponentId kInvalidComponent = 0;
using SystemId = u32;
constexpr SystemId kInvalidSystem = 0;

// 内置父子层级组件：世界矩阵/包围盒沿父链传播
struct ParentComponent {
    Entity parent = kInvalidEntity;
};

// 完整 ECS：
// - 代际实体与槽复用
// - 类型化组件池（稠密迭代 + 稳定指针 get/add/emplace/remove）
// - 多组件查询 each<Ts...>
// - 组件类型注册表（名称/数量，供调试与反射）
// - 系统调度（优先级排序、启用/禁用、运行计数）
// - 父子层级（防环与子实体索引）
// - 事件订阅/发送
class World {
private:
    struct PoolBase {
        virtual ~PoolBase() = default;
        virtual ComponentId id() const = 0;
        virtual const char *name() const = 0;
        virtual u32 size() const = 0;
        virtual const std::vector<Entity> &entities() const = 0;
        virtual bool has(Entity e) const = 0;
        virtual bool remove(Entity e) = 0;
        virtual void clear() = 0;
    };

    template <typename T>
    struct ComponentPool final : PoolBase {
        ComponentId id_ = kInvalidComponent;
        std::string name_;
        std::vector<Entity> dense_;
        std::vector<std::unique_ptr<T>> data_;
        std::unordered_map<Entity, u32> lookup_;

        ComponentPool(ComponentId cid, std::string nm) : id_(cid), name_(std::move(nm)) {}

        ComponentId id() const override { return id_; }
        const char *name() const override { return name_.c_str(); }
        u32 size() const override { return static_cast<u32>(dense_.size()); }
        const std::vector<Entity> &entities() const override { return dense_; }
        bool has(Entity e) const override { return lookup_.find(e) != lookup_.end(); }
        void clear() override
        {
            dense_.clear();
            data_.clear();
            lookup_.clear();
        }

        T *get(Entity e)
        {
            auto it = lookup_.find(e);
            return it == lookup_.end() ? nullptr : data_[it->second].get();
        }
        const T *get_const(Entity e) const
        {
            auto it = lookup_.find(e);
            return it == lookup_.end() ? nullptr : data_[it->second].get();
        }
        template <typename... Args>
        T *emplace(Entity e, Args &&...args)
        {
            auto it = lookup_.find(e);
            if (it != lookup_.end()) {
                data_[it->second].reset(new T(std::forward<Args>(args)...));
                return data_[it->second].get();
            }
            const u32 idx = static_cast<u32>(dense_.size());
            dense_.push_back(e);
            data_.push_back(std::make_unique<T>(std::forward<Args>(args)...));
            lookup_.emplace(e, idx);
            return data_[idx].get();
        }
        T *set(Entity e, T value)
        {
            auto it = lookup_.find(e);
            if (it != lookup_.end()) {
                *data_[it->second] = std::move(value);
                return data_[it->second].get();
            }
            const u32 idx = static_cast<u32>(dense_.size());
            dense_.push_back(e);
            data_.push_back(std::make_unique<T>(std::move(value)));
            lookup_.emplace(e, idx);
            return data_[idx].get();
        }
        T *get_or_add(Entity e)
        {
            auto it = lookup_.find(e);
            if (it != lookup_.end()) return data_[it->second].get();
            return emplace(e);
        }
        bool remove(Entity e) override
        {
            auto it = lookup_.find(e);
            if (it == lookup_.end()) return false;
            const u32 idx = it->second;
            const u32 last = static_cast<u32>(dense_.size() - 1);
            if (idx != last) {
                const Entity moved = dense_[last];
                dense_[idx] = moved;
                data_[idx] = std::move(data_[last]);
                lookup_[moved] = idx;
            }
            dense_.pop_back();
            data_.pop_back();
            lookup_.erase(it);
            return true;
        }
    };

    struct EventChannelBase {
        virtual ~EventChannelBase() = default;
    };
    template <typename E>
    struct EventChannel final : EventChannelBase {
        std::vector<std::function<void(const E &)>> handlers;
    };

    struct EntitySlot {
        u32 generation = 0;
        bool alive = false;
    };

    struct SystemEntry {
        SystemId id = kInvalidSystem;
        std::string name;
        std::function<void(World &, f32)> fn;
        i32 order = 0;
        u64 seq = 0;
        bool enabled = true;
        bool alive = true;
        u32 run_count = 0;
    };

public:
    World() = default;
    ~World() = default;
    World(const World &) = delete;
    World &operator=(const World &) = delete;

    // ---- Entity ----
    Entity create_entity();
    // 快照恢复：按给定槽/代际追加实体（要求 slot == capacity 且 generation != 0）
    Entity create_entity_reserved(u32 slot, u32 generation);
    bool destroy_entity(Entity e);
    bool valid(Entity e) const;
    // 清空实体与组件（保留已注册类型、系统与事件订阅）
    void clear();
    u32 entity_count() const { return alive_count_; }
    u32 capacity() const { return static_cast<u32>(slots_.size()); }
    std::vector<Entity> entities() const;

    // ---- Component type registration ----
    template <typename T>
    ComponentId register_component(const char *name = nullptr)
    {
        const std::type_index ti(typeid(T));
        auto it = type_ids_.find(ti);
        if (it != type_ids_.end()) return it->second;
        const ComponentId id = static_cast<ComponentId>(pools_.size()) + 1;
        const std::string nm = name ? name : typeid(T).name();
        pools_.push_back(std::make_unique<ComponentPool<T>>(id, nm));
        type_ids_.emplace(ti, id);
        component_names_.push_back(nm);
        return id;
    }

    template <typename T>
    ComponentId component_id() const
    {
        auto it = type_ids_.find(std::type_index(typeid(T)));
        return it != type_ids_.end() ? it->second : kInvalidComponent;
    }

    const char *component_name(ComponentId id) const;
    u32 component_type_count() const { return static_cast<u32>(pools_.size()); }
    u32 component_count(ComponentId id) const;

    template <typename T>
    u32 component_count() const
    {
        const ComponentPool<T> *p = find_pool<T>();
        return p ? p->size() : 0;
    }

    // ---- Component storage ----
    template <typename T, typename... Args>
    T *emplace(Entity e, Args &&...args)
    {
        if (!valid(e)) return nullptr;
        return ensure_pool<T>().emplace(e, std::forward<Args>(args)...);
    }

    template <typename T>
    T *add(Entity e, T value = T{})
    {
        if (!valid(e)) return nullptr;
        return ensure_pool<T>().set(e, std::move(value));
    }

    template <typename T>
    T *get_or_add(Entity e)
    {
        if (!valid(e)) return nullptr;
        return ensure_pool<T>().get_or_add(e);
    }

    template <typename T>
    T *get(Entity e)
    {
        ComponentPool<T> *p = find_pool<T>();
        return (p && valid(e)) ? p->get(e) : nullptr;
    }

    template <typename T>
    const T *get(Entity e) const
    {
        const ComponentPool<T> *p = find_pool<T>();
        return (p && valid(e)) ? p->get_const(e) : nullptr;
    }

    template <typename T>
    bool has(Entity e) const
    {
        const ComponentPool<T> *p = find_pool<T>();
        return p && valid(e) && p->has(e);
    }

    template <typename T>
    bool remove(Entity e)
    {
        ComponentPool<T> *p = find_pool<T>();
        return p && p->remove(e);
    }

    void remove_all(Entity e);

    // ---- Queries ----
    template <typename... Ts, typename Fn>
    void each(Fn &&fn)
    {
        if (!((find_pool<Ts>() != nullptr) && ...)) return;
        const std::vector<Entity> *driver = smallest_dense<Ts...>();
        if (!driver) return;
        const std::vector<Entity> list = *driver;
        auto call = std::forward<Fn>(fn);
        for (Entity e : list) {
            std::tuple<Ts *...> ptrs = std::make_tuple(find_pool<Ts>()->get(e)...);
            if (!tuple_all_non_null(ptrs, std::index_sequence_for<Ts...>{})) continue;
            if (!valid(e)) continue;
            invoke_with(call, e, ptrs, std::index_sequence_for<Ts...>{});
        }
    }

    template <typename... Ts, typename Fn>
    void each(Fn &&fn) const
    {
        if (!((find_pool<Ts>() != nullptr) && ...)) return;
        const std::vector<Entity> *driver = smallest_dense<Ts...>();
        if (!driver) return;
        const std::vector<Entity> list = *driver;
        auto call = std::forward<Fn>(fn);
        for (Entity e : list) {
            std::tuple<const Ts *...> ptrs = std::make_tuple(find_pool<Ts>()->get_const(e)...);
            if (!tuple_all_non_null(ptrs, std::index_sequence_for<Ts...>{})) continue;
            if (!valid(e)) continue;
            invoke_with(call, e, ptrs, std::index_sequence_for<Ts...>{});
        }
    }

    template <typename... Ts>
    std::vector<Entity> entities_with() const
    {
        std::vector<Entity> out;
        if (!((find_pool<Ts>() != nullptr) && ...)) return out;
        const std::vector<Entity> *driver = smallest_dense<Ts...>();
        if (!driver) return out;
        for (Entity e : *driver) {
            if (((has<Ts>(e)) && ...)) out.push_back(e);
        }
        return out;
    }

    // ---- Systems ----
    SystemId add_system(const std::string &name, std::function<void(World &, f32)> fn,
                        i32 order = 0);
    bool remove_system(SystemId id);
    bool set_system_enabled(SystemId id, bool enabled);
    bool system_enabled(SystemId id) const;
    u32 system_count() const;
    u32 system_run_count(SystemId id) const;
    void run_systems(f32 dt);

    // ---- Hierarchy ----
    bool set_parent(Entity child, Entity parent);
    bool clear_parent(Entity child);
    bool is_descendant(Entity node, Entity potential_ancestor) const;
    Entity parent_of(Entity child) const;
    std::vector<Entity> children_of(Entity parent) const;

    // ---- Events ----
    template <typename E>
    void subscribe(std::function<void(const E &)> fn)
    {
        auto &channel = event_channel<E>();
        channel.handlers.push_back(std::move(fn));
    }

    template <typename E>
    void send(const E &event)
    {
        auto it = events_.find(std::type_index(typeid(E)));
        if (it == events_.end()) return;
        auto *channel = static_cast<EventChannel<E> *>(it->second.get());
        const auto handlers = channel->handlers;
        for (const auto &h : handlers) h(event);
    }

    template <typename E>
    u32 subscriber_count() const
    {
        auto it = events_.find(std::type_index(typeid(E)));
        if (it == events_.end()) return 0;
        return static_cast<u32>(
            static_cast<const EventChannel<E> *>(it->second.get())->handlers.size());
    }

private:
    EntitySlot *resolve(Entity e);
    const EntitySlot *resolve(Entity e) const;

    template <typename T>
    ComponentPool<T> *find_pool()
    {
        auto it = type_ids_.find(std::type_index(typeid(T)));
        if (it == type_ids_.end()) return nullptr;
        return static_cast<ComponentPool<T> *>(pools_[it->second - 1].get());
    }

    template <typename T>
    const ComponentPool<T> *find_pool() const
    {
        auto it = type_ids_.find(std::type_index(typeid(T)));
        if (it == type_ids_.end()) return nullptr;
        return static_cast<const ComponentPool<T> *>(pools_[it->second - 1].get());
    }

    template <typename T>
    ComponentPool<T> &ensure_pool()
    {
        if (ComponentPool<T> *p = find_pool<T>()) return *p;
        const ComponentId id = register_component<T>();
        return *static_cast<ComponentPool<T> *>(pools_[id - 1].get());
    }

    template <typename... Ts>
    const std::vector<Entity> *smallest_dense() const
    {
        const std::vector<Entity> *best = nullptr;
        const std::vector<Entity> *candidates[] = {&find_pool<Ts>()->entities()...};
        for (const std::vector<Entity> *c : candidates) {
            if (!best || c->size() < best->size()) best = c;
        }
        return best;
    }

    template <typename Tuple, std::size_t... I>
    static bool tuple_all_non_null(const Tuple &t, std::index_sequence<I...>)
    {
        return ((std::get<I>(t) != nullptr) && ...);
    }

    template <typename Fn, typename Tuple, std::size_t... I>
    static void invoke_with(Fn &fn, Entity e, Tuple &tuple, std::index_sequence<I...>)
    {
        fn(e, *std::get<I>(tuple)...);
    }

    template <typename E>
    EventChannel<E> &event_channel()
    {
        const std::type_index ti(typeid(E));
        auto it = events_.find(ti);
        if (it == events_.end()) {
            auto channel = std::make_unique<EventChannel<E>>();
            auto *ptr = channel.get();
            events_.emplace(ti, std::move(channel));
            return *ptr;
        }
        return *static_cast<EventChannel<E> *>(it->second.get());
    }

    std::vector<EntitySlot> slots_;
    std::vector<u32> free_slots_;
    u32 alive_count_ = 0;

    std::vector<std::unique_ptr<PoolBase>> pools_;
    std::unordered_map<std::type_index, ComponentId> type_ids_;
    std::vector<std::string> component_names_;

    std::vector<SystemEntry> systems_;
    u64 system_seq_ = 0;

    std::unordered_map<Entity, std::vector<Entity>> children_;

    std::unordered_map<std::type_index, std::unique_ptr<EventChannelBase>> events_;
};

}  // namespace octa::ecs
