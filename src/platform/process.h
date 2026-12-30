#pragma once

#include "core/types.h"

#include <string>

namespace octa::platform {

// 同步启动子进程并等待退出（Win32 CreateProcessA）；失败返回 false
bool run_process(const std::string &executable, const std::string &command_line,
                 u32 &exit_code);
// 给子进程参数加引号并转义内部双引号/反斜杠（Windows CommandLineToArgvW 规则）
std::string quote_arg(const std::string &arg);

}  // namespace octa::platform
