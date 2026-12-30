#pragma once

#include "script/scene_config.h"

#include <string>

namespace octa::verify {

// runtime 可为 nullptr（--no-script 模式）：跳过 qot 回调与热重载用例，其余 C++/GL 用例全跑
bool run_verify(const script::SceneConfig &config, script::SceneRuntime *runtime,
                const std::string &bridge_path, const std::string &script_path,
                const std::string &alt_module_path, const std::string &assets_root);
// 独立进程内验证 Engine C++ 图形 + 场景/实体/编辑器/预制体命令成功路径
bool run_verify_engine(const std::string &assets_root);
bool run_self_test();

}  // namespace octa::verify
