#include "core/log.h"

#include <cstdarg>
#include <cstdio>
#include <ctime>

namespace octa {

void log(LogLevel level, const char *fmt, ...)
{
    static const char *kTags[] = {"DEBUG", "INFO ", "WARN ", "ERROR"};
    std::time_t now = std::time(nullptr);
    std::tm tm_buf{};
    localtime_s(&tm_buf, &now);
    std::printf("[%02d:%02d:%02d][%s] ",
        tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec, kTags[static_cast<int>(level)]);

    va_list args;
    va_start(args, fmt);
    std::vprintf(fmt, args);
    va_end(args);
    std::putchar('\n');
    std::fflush(stdout);
}

}  // namespace octa
