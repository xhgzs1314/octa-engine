#pragma once

#include "script/scene_config.h"

#include <cstdint>
#include <string>

namespace octa {

class ConfigRegistry;

namespace app {

// cfg_registry/cfg_path 可选：热重载后把脚本配置写回注册表并重新应用 --cfg 覆盖
bool run_demo(const script::SceneConfig &initial_config, script::SceneRuntime &runtime,
              std::int32_t max_frames, bool hot_reload,
              ConfigRegistry *cfg_registry = nullptr, const std::string &cfg_path = {});

}  // namespace app
}  // namespace octa
