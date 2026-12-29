#include "platform/paths.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <vector>

namespace octa::platform {

std::string executable_dir()
{
    char buf[MAX_PATH];
    DWORD len = GetModuleFileNameA(nullptr, buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return ".";
    std::string path(buf, len);
    const std::size_t pos = path.find_last_of("\\/");
    if (pos == std::string::npos) return ".";
    if (pos == 0) return path.substr(0, 1);
    return path.substr(0, pos);
}

std::string join_path(const std::string &dir, const std::string &name)
{
    if (dir.empty()) return name;
    if (name.empty()) return dir;
    const char last = dir.back();
    if (last == '\\' || last == '/') return dir + name;
    return dir + "\\" + name;
}

std::string absolute_path(const std::string &path)
{
    if (path.empty()) return path;
    const DWORD needed = GetFullPathNameA(path.c_str(), 0, nullptr, nullptr);
    if (needed == 0) return path;
    std::vector<char> buf(static_cast<std::size_t>(needed), '\0');
    const DWORD len = GetFullPathNameA(path.c_str(), needed, buf.data(), nullptr);
    if (len == 0 || len >= needed) return path;
    return std::string(buf.data(), static_cast<std::size_t>(len));
}

}  // namespace octa::platform
