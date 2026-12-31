#pragma once

#include "core/cfg_doc.h"
#include "core/config.h"

#include <functional>
#include <string>
#include <vector>

namespace octa::config {

enum class ReloadStatus : u8 { Idle, Unchanged, Reloaded, Failed, Missing };

// 可覆盖的文件指纹与加载/应用钩子；apply 返回 false 时由调用方/管理器保留上一份有效状态
struct ReloadHooks {
    std::function<u64(const std::string &path)> fingerprint;
    std::function<bool(const std::string &path, const CfgDoc &doc, void *user)> apply;
    std::function<void(const std::string &path, void *user)> on_error;
    void *user = nullptr;
    bool parse_doc = true;  // false：二进制文件，由 apply 回调自行加载
};

struct ReloadTarget {
    std::string path;
    u64 fingerprint = 0;
    u64 combined_fingerprint = 0;
    u64 failed_fingerprint = 0;
    f64 last_checked = -1e18;
    ReloadStatus status = ReloadStatus::Idle;
    std::string last_error;
    std::vector<std::string> dependencies;
    u32 reload_count = 0;
    u32 fail_count = 0;
    bool has_valid = false;
    ReloadHooks hooks;
};

// 生成把 CfgDoc 事务化提交到 ConfigRegistry 的钩子（失败自动回滚）
ReloadHooks make_config_hooks(ConfigRegistry &cfg, bool allow_dynamic = true,
                              bool reset_missing = true);

// 无后台线程的文件变化轮询 + 原子重载：监听主文件与 @include 依赖；
// 内容指纹（FNV-1a + 长度）变化才触发加载，解析/应用失败保留上一份有效内容。
class HotReloadManager {
public:
    explicit HotReloadManager(f64 min_interval_sec = 0.12);

    bool add_file(const std::string &path, ReloadHooks hooks, bool load_now = true);
    bool remove_file(const std::string &path);
    bool reload_now(const std::string &path);
    // 按节流间隔轮询所有目标；返回本次成功重载的数量
    u32 poll(f64 now);
    void set_interval(f64 sec) { min_interval_ = sec < 0.0 ? 0.0 : sec; }
    f64 interval() const { return min_interval_; }
    void clear() { targets_.clear(); }

    const ReloadTarget *target(const std::string &path) const;
    const std::vector<ReloadTarget> &targets() const { return targets_; }
    u32 reload_count() const;
    u32 fail_count() const;
    static u64 file_fingerprint(const std::string &path);

private:
    ReloadTarget *find(const std::string &path);
    u64 fingerprint_of(const ReloadTarget &t) const;

    std::vector<ReloadTarget> targets_;
    f64 min_interval_ = 0.12;
};

}  // namespace octa::config
