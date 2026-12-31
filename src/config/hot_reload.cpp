#include "config/hot_reload.h"
#include "core/log.h"
#include "platform/filesystem.h"
#include "platform/paths.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace octa::config {

namespace {

u64 read_fingerprint(const std::string &path)
{
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return 0;
    const std::streamoff sz = in.tellg();
    if (sz < 0) return 0;
    in.seekg(0, std::ios::beg);
    std::vector<u8> bytes(static_cast<std::size_t>(sz));
    if (sz > 0 && !in.read(reinterpret_cast<char *>(bytes.data()), sz)) return 0;
    return CfgDoc::hash_bytes(bytes.data(), bytes.size()) ^ (static_cast<u64>(sz) << 32);
}

}  // namespace

ReloadHooks make_config_hooks(ConfigRegistry &cfg, bool allow_dynamic, bool reset_missing)
{
    ReloadHooks h;
    h.user = &cfg;
    h.apply = [allow_dynamic, reset_missing](const std::string &, const CfgDoc &doc,
                                             void *user) {
        return static_cast<ConfigRegistry *>(user)->apply_doc(doc, allow_dynamic,
                                                              reset_missing);
    };
    return h;
}

u64 HotReloadManager::file_fingerprint(const std::string &path)
{
    return read_fingerprint(path);
}

HotReloadManager::HotReloadManager(f64 min_interval_sec) : min_interval_(min_interval_sec)
{
}

ReloadTarget *HotReloadManager::find(const std::string &path)
{
    const std::string norm = platform::normalize_path(path);
    for (auto &t : targets_) {
        if (platform::normalize_path(t.path) == norm) return &t;
    }
    return nullptr;
}

const ReloadTarget *HotReloadManager::target(const std::string &path) const
{
    const std::string norm = platform::normalize_path(path);
    for (const auto &t : targets_) {
        if (platform::normalize_path(t.path) == norm) return &t;
    }
    return nullptr;
}

u64 HotReloadManager::fingerprint_of(const ReloadTarget &t) const
{
    if (t.hooks.fingerprint) return t.hooks.fingerprint(t.path);
    return file_fingerprint(t.path);
}

namespace {

u64 mix_dep(u64 acc, u64 v)
{
    return acc ^ (v + 0x9E3779B97F4A7C15ull + (acc << 6) + (acc >> 2));
}

}  // namespace

bool HotReloadManager::add_file(const std::string &path, ReloadHooks hooks, bool load_now)
{
    if (path.empty() || find(path)) return false;
    ReloadTarget t;
    t.path = platform::normalize_path(path);
    t.hooks = std::move(hooks);
    targets_.push_back(std::move(t));
    if (load_now) return reload_now(path);
    return true;
}

bool HotReloadManager::remove_file(const std::string &path)
{
    ReloadTarget *t = find(path);
    if (!t) return false;
    targets_.erase(targets_.begin() + (t - targets_.data()));
    return true;
}

bool HotReloadManager::reload_now(const std::string &path)
{
    ReloadTarget *t = find(path);
    if (!t) {
        log(LogLevel::Error, "hot_reload: unregistered file '%s'", path.c_str());
        return false;
    }
    const u64 fp = fingerprint_of(*t);
    if (fp == 0) {
        t->status = ReloadStatus::Missing;
        t->last_error = "file missing or unreadable";
        ++t->fail_count;
        if (t->hooks.on_error) t->hooks.on_error(t->path, t->hooks.user);
        return false;
    }
    CfgDoc doc;
    if (t->hooks.parse_doc && !doc.load_file(t->path)) {
        t->status = ReloadStatus::Failed;
        t->last_error = doc.diags().empty() ? "parse failed" : doc.diags().front().message;
        ++t->fail_count;
        if (t->hooks.on_error) t->hooks.on_error(t->path, t->hooks.user);
        return false;
    }
    bool applied = true;
    if (t->hooks.apply) applied = t->hooks.apply(t->path, doc, t->hooks.user);
    if (!applied) {
        t->status = ReloadStatus::Failed;
        t->last_error = "apply callback rejected document";
        ++t->fail_count;
        u64 combined = fp;
        for (const auto &dep : t->dependencies) combined = mix_dep(combined, file_fingerprint(dep));
        t->failed_fingerprint = combined;
        if (t->hooks.on_error) t->hooks.on_error(t->path, t->hooks.user);
        return false;
    }
    t->dependencies = doc.includes();
    u64 combined = fp;
    for (const auto &dep : t->dependencies) combined = mix_dep(combined, file_fingerprint(dep));
    const bool changed = !t->has_valid || t->combined_fingerprint != combined;
    t->fingerprint = fp;
    t->combined_fingerprint = combined;
    t->failed_fingerprint = 0;
    t->has_valid = true;
    t->status = changed ? ReloadStatus::Reloaded : ReloadStatus::Unchanged;
    if (changed) ++t->reload_count;
    t->last_error.clear();
    return true;
}

u32 HotReloadManager::poll(f64 now)
{
    u32 reloaded = 0;
    for (auto &t : targets_) {
        if (now - t.last_checked < min_interval_) continue;
        t.last_checked = now;
        u64 fp = fingerprint_of(t);
        u64 combined = fp;
        for (const auto &dep : t.dependencies) {
            combined = mix_dep(combined, file_fingerprint(dep));
        }
        if (t.has_valid && combined == t.combined_fingerprint) {
            t.status = ReloadStatus::Unchanged;
            continue;
        }
        if (!t.has_valid && fp == 0) {
            t.status = ReloadStatus::Missing;
            continue;
        }
        if (combined == t.failed_fingerprint) continue;
        const u32 before = t.reload_count;
        if (reload_now(t.path) && t.reload_count > before) ++reloaded;
    }
    return reloaded;
}

u32 HotReloadManager::reload_count() const
{
    u32 n = 0;
    for (const auto &t : targets_) n += t.reload_count;
    return n;
}

u32 HotReloadManager::fail_count() const
{
    u32 n = 0;
    for (const auto &t : targets_) n += t.fail_count;
    return n;
}

}  // namespace octa::config
