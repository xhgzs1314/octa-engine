#include "platform/filesystem.h"

#include "platform/paths.h"

#include <algorithm>
#include <cstring>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace octa::platform {

namespace {

#ifdef _WIN32
std::wstring utf8_to_wide(const std::string &s)
{
    if (s.empty()) return L"";
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (len <= 0) return L"";
    std::wstring out(static_cast<std::size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, out.data(), len);
    while (!out.empty() && out.back() == L'\0') out.pop_back();
    return out;
}

std::string wide_to_utf8(const std::wstring &s)
{
    if (s.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<std::size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, out.data(), len, nullptr, nullptr);
    while (!out.empty() && out.back() == '\0') out.pop_back();
    return out;
}

u64 filetime_u64(const FILETIME &ft)
{
    return (static_cast<u64>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

std::pair<u64, u64> fingerprint_of(const std::string &path)
{
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (GetFileAttributesExW(utf8_to_wide(path).c_str(), GetFileExInfoStandard, &data)) {
        return {filetime_u64(data.ftLastWriteTime),
                (static_cast<u64>(data.nFileSizeHigh) << 32) | data.nFileSizeLow};
    }
    return {0, 0};
}
#endif

bool extension_matches(const std::string &name, const std::string &filter)
{
    if (filter.empty()) return true;
    std::string lower = name;
    for (char &c : lower) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    std::size_t start = 0;
    while (start <= filter.size()) {
        std::size_t end = filter.find(';', start);
        if (end == std::string::npos) end = filter.size();
        std::string want = filter.substr(start, end - start);
        for (char &c : want) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (!want.empty() && lower.size() >= want.size() &&
            lower.compare(lower.size() - want.size(), want.size(), want) == 0)
            return true;
        if (end == filter.size()) break;
        start = end + 1;
    }
    return false;
}

void enum_directory_impl(const std::string &dir, bool recursive, const std::string &ext_filter,
                         std::vector<DirectoryEntry> &out, int depth)
{
    if (depth > 16) return;
#ifdef _WIN32
    std::wstring pattern = utf8_to_wide(join_path(dir, "*"));
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        std::string name = wide_to_utf8(fd.cFileName);
        if (name == "." || name == "..") continue;
        bool is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        std::string full = join_path(dir, name);
        DirectoryEntry e;
        e.name = name;
        e.path = full;
        e.is_directory = is_dir;
        if (!is_dir) e.size = (static_cast<u64>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
        if (extension_matches(name, ext_filter)) out.push_back(std::move(e));
        if (is_dir && recursive) enum_directory_impl(full, true, ext_filter, out, depth + 1);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
#else
    (void)dir; (void)recursive; (void)ext_filter; (void)out;
#endif
}

}  // namespace

std::string normalize_path(const std::string &path)
{
    if (path.empty()) return {};
    std::string s = path;
    for (char &c : s) if (c == '/') c = '\\';
    bool unc = s.size() >= 2 && s[0] == '\\' && s[1] == '\\';
    std::size_t start = 0;
    std::string prefix;
    if (unc) {
        start = 2;
    } else if (s.size() >= 3 && s[1] == ':' && s[2] == '\\') {
        prefix = s.substr(0, 3);
        start = 3;
    } else if (!s.empty() && s[0] == '\\') {
        prefix = "\\";
        start = 1;
    }
    std::vector<std::string> parts;
    std::size_t i = start;
    while (i < s.size()) {
        std::size_t j = s.find('\\', i);
        if (j == std::string::npos) j = s.size();
        std::string part = s.substr(i, j - i);
        if (!part.empty() && part != ".") {
            if (part == "..") {
                if (!parts.empty() && parts.back() != "..") parts.pop_back();
                else if (prefix.empty() && !unc) parts.push_back("..");
            } else {
                parts.push_back(part);
            }
        }
        i = j + 1;
    }
    std::string out = unc ? "\\\\" : prefix;
    for (std::size_t k = 0; k < parts.size(); ++k) {
        if (k) out += '\\';
        out += parts[k];
    }
    if (out.empty()) return ".";
    return out;
}

std::string relative_path(const std::string &base, const std::string &path)
{
    std::string b = normalize_path(base);
    std::string p = normalize_path(path);
    if (b.size() >= 2 && b[1] == ':' && p.size() >= 2 && p[1] == ':' &&
        (b[0] != p[0])) return path;
    auto split = [](const std::string &s) {
        std::vector<std::string> v;
        std::size_t start = (s.size() >= 3 && s[1] == ':') ? 3 : 0;
        std::size_t i = start;
        while (i < s.size()) {
            std::size_t j = s.find('\\', i);
            if (j == std::string::npos) j = s.size();
            if (j > i) v.push_back(s.substr(i, j - i));
            i = j + 1;
        }
        return v;
    };
    auto bp = split(b), pp = split(p);
    std::size_t common = 0;
    while (common < bp.size() && common < pp.size() && bp[common] == pp[common]) ++common;
    std::string out;
    for (std::size_t i = common; i < bp.size(); ++i) {
        if (!out.empty()) out += '\\';
        out += "..";
    }
    for (std::size_t i = common; i < pp.size(); ++i) {
        if (!out.empty()) out += '\\';
        out += pp[i];
    }
    return out.empty() ? "." : out;
}

std::vector<DirectoryEntry> enum_directory(const std::string &dir, bool recursive,
                                            const char *extension_filter)
{
    std::vector<DirectoryEntry> out;
    enum_directory_impl(dir, recursive, extension_filter ? extension_filter : "", out, 0);
    std::sort(out.begin(), out.end(),
              [](const DirectoryEntry &a, const DirectoryEntry &b) { return a.path < b.path; });
    return out;
}

FileWatcher::FileWatcher(const std::string &directory, f64 min_interval_sec,
                         bool recursive, const char *extension_filter)
    : directory_(directory), min_interval_(min_interval_sec > 0 ? min_interval_sec : 0.0),
      recursive_(recursive), ext_filter_(extension_filter ? extension_filter : "")
{
    reset();
}

void FileWatcher::reset()
{
    snapshot_ = enum_directory(directory_, recursive_, ext_filter_.empty() ? nullptr : ext_filter_.c_str());
    fingerprints_.resize(snapshot_.size());
    for (std::size_t i = 0; i < snapshot_.size(); ++i) {
        auto fp = fingerprint_of(snapshot_[i].path);
        fingerprints_[i].mtime = fp.first;
        fingerprints_[i].size = fp.second;
    }
    last_poll_ = -1e18;
}

std::size_t FileWatcher::poll(f64 now, std::vector<FileChange> &out)
{
    if (now - last_poll_ < min_interval_) return 0;
    last_poll_ = now;
    auto next = enum_directory(directory_, recursive_, ext_filter_.empty() ? nullptr : ext_filter_.c_str());
    std::vector<Fingerprint> next_fp(next.size());
    for (std::size_t i = 0; i < next.size(); ++i) {
        auto fp = fingerprint_of(next[i].path);
        next_fp[i].mtime = fp.first;
        next_fp[i].size = fp.second;
    }

    std::size_t a = 0, b = 0, added = 0;
    while (a < snapshot_.size() || b < next.size()) {
        if (b == next.size() || (a < snapshot_.size() && snapshot_[a].path < next[b].path)) {
            out.push_back({snapshot_[a].path, FileChange::Type::Removed});
            ++a; ++added;
        } else if (a == snapshot_.size() || next[b].path < snapshot_[a].path) {
            out.push_back({next[b].path, FileChange::Type::Added});
            ++b; ++added;
        } else {
            if (fingerprints_[a].mtime != next_fp[b].mtime ||
                fingerprints_[a].size != next_fp[b].size) {
                out.push_back({next[b].path, FileChange::Type::Modified});
                ++added;
            }
            ++a; ++b;
        }
    }
    snapshot_ = std::move(next);
    fingerprints_ = std::move(next_fp);
    return added;
}

}  // namespace octa::platform
