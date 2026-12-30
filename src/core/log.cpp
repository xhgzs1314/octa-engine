#include "core/log.h"

#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <deque>

namespace octa {

namespace {

constexpr std::size_t kHistoryLimit = 1000;
FILE *g_log_file = nullptr;
std::deque<std::string> g_history;

void record_line(const std::string &line)
{
    if (g_history.size() >= kHistoryLimit) g_history.pop_front();
    g_history.push_back(line);
}

}  // namespace

void log(LogLevel level, const char *fmt, ...)
{
    static const char *kTags[] = {"DEBUG", "INFO ", "WARN ", "ERROR"};
    std::time_t now = std::time(nullptr);
    std::tm tm_buf{};
    localtime_s(&tm_buf, &now);
    char prefix[32];
    std::snprintf(prefix, sizeof(prefix), "[%02d:%02d:%02d][%s] ",
        tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec, kTags[static_cast<int>(level)]);

    va_list args;
    va_start(args, fmt);
    va_list copy;
    va_copy(copy, args);
    int n = std::vsnprintf(nullptr, 0, fmt, args);
    va_end(args);
    std::string body;
    if (n > 0) {
        body.resize(static_cast<std::size_t>(n));
        std::vsnprintf(&body[0], body.size() + 1, fmt, copy);
    }
    va_end(copy);

    std::string line = prefix + body;
    std::printf("%s\n", line.c_str());
    std::fflush(stdout);
    if (g_log_file) {
        std::fprintf(g_log_file, "%s\n", line.c_str());
        std::fflush(g_log_file);
    }
    record_line(line);
}

bool set_log_file(const char *path)
{
    close_log_file();
    if (!path || !*path) return true;
    g_log_file = std::fopen(path, "w");
    if (!g_log_file) {
        log(LogLevel::Error, "failed to open log file: %s", path);
        return false;
    }
    log(LogLevel::Info, "log file opened: %s", path);
    return true;
}

void close_log_file()
{
    if (g_log_file) {
        std::fclose(g_log_file);
        g_log_file = nullptr;
    }
}

std::vector<std::string> log_history()
{
    return std::vector<std::string>(g_history.begin(), g_history.end());
}

u32 log_history_count()
{
    return static_cast<u32>(g_history.size());
}

}  // namespace octa
