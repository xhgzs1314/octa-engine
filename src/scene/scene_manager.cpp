#include "scene/scene_manager.h"

#include "core/log.h"

#include <algorithm>

namespace octa::scene {

SceneManager::SceneManager(resource::ResourceRegistry &registry) : registry_(registry) {}

Scene *SceneManager::create_scene(const std::string &name)
{
    if (name.empty()) return nullptr;
    if (scenes_.find(name) != scenes_.end()) return nullptr;
    auto scene = std::make_unique<Scene>(registry_);
    Scene *ptr = scene.get();
    scenes_.emplace(name, std::move(scene));
    order_.push_back(name);
    if (!active_) {
        active_ = ptr;
        active_name_ = name;
    }
    log(LogLevel::Info, "scene_manager: created scene '%s' (total=%zu)", name.c_str(),
        order_.size());
    return ptr;
}

bool SceneManager::destroy_scene(const std::string &name)
{
    auto it = scenes_.find(name);
    if (it == scenes_.end()) return false;
    if (order_.size() <= 1) {
        log(LogLevel::Warn, "scene_manager: refusing to destroy the only remaining scene '%s'",
            name.c_str());
        return false;
    }
    const bool was_active = (active_name_ == name);
    scenes_.erase(it);
    order_.erase(std::remove(order_.begin(), order_.end(), name), order_.end());
    if (was_active) {
        const std::string next = order_.front();
        auto nit = scenes_.find(next);
        active_ = nit != scenes_.end() ? nit->second.get() : nullptr;
        active_name_ = active_ ? next : std::string();
    }
    log(LogLevel::Info, "scene_manager: destroyed scene '%s' (active='%s', total=%zu)",
        name.c_str(), active_name_.c_str(), order_.size());
    return true;
}

Scene *SceneManager::find_scene(const std::string &name)
{
    auto it = scenes_.find(name);
    return it == scenes_.end() ? nullptr : it->second.get();
}

const Scene *SceneManager::find_scene(const std::string &name) const
{
    auto it = scenes_.find(name);
    return it == scenes_.end() ? nullptr : it->second.get();
}

Scene *SceneManager::set_active(const std::string &name)
{
    auto it = scenes_.find(name);
    if (it == scenes_.end()) {
        log(LogLevel::Warn, "scene_manager: unknown scene '%s'", name.c_str());
        return nullptr;
    }
    active_ = it->second.get();
    active_name_ = name;
    return active_;
}

void SceneManager::clear()
{
    scenes_.clear();
    order_.clear();
    active_name_.clear();
    active_ = nullptr;
}

}  // namespace octa::scene
