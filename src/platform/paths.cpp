#include "platform/paths.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdio>
#include <string>
#include <vector>

namespace octa::platform {

std::string executable_path()
{
    char buf[MAX_PATH];
    const DWORD len = GetModuleFileNameA(nullptr, buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return "";
    return std::string(buf, len);
}

std::string executable_dir()
{
    const std::string path = executable_path();
    if (path.empty()) return ".";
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

std::string default_assets_dir()
{
    const std::string exe_dir = executable_dir();
    const std::string parent_assets =
        join_path(join_path(exe_dir, ".."), "assets");
    const DWORD attrs = GetFileAttributesA(parent_assets.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        return absolute_path(parent_assets);
    }
    return absolute_path(join_path(exe_dir, "assets"));
}

std::string resolve_assets_dir(const std::string &override_dir)
{
    if (!override_dir.empty()) return absolute_path(override_dir);
    return default_assets_dir();
}

std::string temp_dir()
{
    char buf[MAX_PATH];
    const DWORD len = GetTempPathA(MAX_PATH, buf);
    if (len == 0 || len >= MAX_PATH) return ".";
    std::string dir(buf, len);
    while (!dir.empty() && (dir.back() == '\\' || dir.back() == '/')) {
        dir.pop_back();
    }
    return dir.empty() ? "." : dir;
}

std::string temp_file_path(const char *prefix, u32 index, const char *ext)
{
    std::string name = prefix ? prefix : "octa";
    name += "_";
    name += std::to_string(static_cast<unsigned long>(GetCurrentProcessId()));
    name += "_";
    name += std::to_string(static_cast<unsigned long>(index));
    name += (ext && *ext) ? ext : "";
    return join_path(temp_dir(), name);
}

bool remove_file(const std::string &path)
{
    if (path.empty()) return true;
    if (std::remove(path.c_str()) == 0) return true;
    return GetFileAttributesA(path.c_str()) == INVALID_FILE_ATTRIBUTES;
}

bool copy_file(const std::string &src, const std::string &dst)
{
    if (src.empty() || dst.empty()) return false;
    return CopyFileA(src.c_str(), dst.c_str(), FALSE) != FALSE;
}

}  // namespace octa::platform
