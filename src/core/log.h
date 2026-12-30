#pragma once

#include "core/types.h"

#include <string>
#include <vector>

namespace octa {

enum class LogLevel { Debug, Info, Warn, Error };

void log(LogLevel level, const char *fmt, ...);

// 可选日志文件 sink（传入 nullptr 关闭）；与控制台同步输出
bool set_log_file(const char *path);
void close_log_file();

// 最近 1000 行日志环形缓冲的快照（最旧在前）
std::vector<std::string> log_history();
u32 log_history_count();

}  // namespace octa
