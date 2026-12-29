#pragma once

namespace octa {

enum class LogLevel { Debug, Info, Warn, Error };

void log(LogLevel level, const char *fmt, ...);

}  // namespace octa
