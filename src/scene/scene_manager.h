#pragma once

#include "scene/scene.h"

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace octa::scene {

// 多场景管理：按名持有多个 Scene，维护单一 active 场景。
// - create_scene 名字为空或重复返回 nullptr
// - set_active 找不到返回 nullptr 且保持原 active
// - destroy_scene 不允许销毁最后一个场景（保证 active() 始终可用）；
//   销毁 active 时自动切换到剩余列表的第一个场景
class SceneManager {
public:
    explicit SceneManager(resource::ResourceRegistry &registry);

    Scene *create_scene(const std::string &name);
    bool destroy_scene(const std::string &name);
    Scene *find_scene(const std::string &name);
    const Scene *find_scene(const std::string &name) const;
    Scene *set_active(const std::string &name);
    Scene *active() { return active_; }
    const Scene *active() const { return active_; }
    bool has_active() const { return active_ != nullptr; }
    const std::string &active_name() const { return active_name_; }
    std::vector<std::string> scene_names() const { return order_; }
    u32 scene_count() const { return static_cast<u32>(order_.size()); }
    void clear();

private:
    resource::ResourceRegistry &registry_;
    std::unordered_map<std::string, std::unique_ptr<Scene>> scenes_;
    std::vector<std::string> order_;
    std::string active_name_;
    Scene *active_ = nullptr;
};

}  // namespace octa::scene
