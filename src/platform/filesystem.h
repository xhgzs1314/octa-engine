#pragma once

#include "core/types.h"

#include <string>
#include <vector>

namespace octa::platform {

// 规范化路径：统一分隔符、折叠 "." 与 ".."、去除尾部分隔符
std::string normalize_path(const std::string &path);
// 计算 path 相对于 base 目录的路径；不同盘符或无法计算时返回 path 本身
std::string relative_path(const std::string &base, const std::string &path);

struct DirectoryEntry {
    std::string name;
    std::string path;
    bool is_directory = false;
    u64 size = 0;
};

// 枚举目录条目（可选递归与扩展名过滤，扩展名含点如 ".png"）；失败返回空
std::vector<DirectoryEntry> enum_directory(const std::string &dir,
                                            bool recursive = false,
                                            const char *extension_filter = nullptr);

struct FileChange {
    enum class Type : u8 { Added, Modified, Removed };
    std::string path;
    Type type = Type::Added;
};

// 基于 mtime+size 轮询的文件变化监视原语（无后台线程、无全局状态）
class FileWatcher {
public:
    explicit FileWatcher(const std::string &directory, f64 min_interval_sec = 0.1,
                         bool recursive = false, const char *extension_filter = nullptr);

    // 重建基线快照，不产生事件
    void reset();
    // 按节流间隔轮询并将变化追加到 out，返回本次变化数量
    std::size_t poll(f64 now, std::vector<FileChange> &out);
    const std::string &directory() const { return directory_; }
    const std::vector<DirectoryEntry> &snapshot() const { return snapshot_; }

private:
    struct Fingerprint {
        u64 mtime = 0;
        u64 size = 0;
    };
    std::string directory_;
    f64 min_interval_ = 0.1;
    bool recursive_ = false;
    std::string ext_filter_;
    f64 last_poll_ = -1e18;
    std::vector<DirectoryEntry> snapshot_;
    std::vector<Fingerprint> fingerprints_;
};

}  // namespace octa::platform
