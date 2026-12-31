#pragma once

#include "core/types.h"

#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace octa::i18n {

using StringMap = std::unordered_map<std::string, std::string>;

// 可覆盖钩子：语言包加载与缺失词条策略
struct LocalizationHooks {
    std::function<bool(const std::string &path, StringMap &out)> load_pack;
    std::function<std::string(const std::string &lang, const std::string &key,
                              const std::string &fallback)> missing;
};

class Localization {
public:
    Localization();

    // 规范化语言标签（如 zh_CN -> zh-CN）并按回退链选择可用的语言
    bool set_language(const std::string &lang);
    const std::string &language() const { return language_; }
    static std::string normalize_language(const std::string &lang);
    static std::vector<std::string> fallback_chain(const std::string &lang);

    std::string tr(const std::string &key, const std::string &fallback = {}) const;
    template <typename... Args>
    std::string tr_fmt(const std::string &key, const std::string &fallback,
                       Args... args) const
    {
        return format(tr(key, fallback).c_str(), args...);
    }

    bool load_pack(const std::string &path);
    u32 load_dir(const std::string &dir);
    void set_pack(const std::string &lang, const StringMap &strings);
    bool reload();
    std::vector<std::string> available_languages() const;
    bool has_language(const std::string &lang) const;

    void set_hooks(LocalizationHooks hooks) { hooks_ = std::move(hooks); }
    void set_on_change(std::function<void(const std::string &)> cb) { on_change_ = std::move(cb); }
    void register_builtins();

private:
    static std::string format(const char *fmt, ...);

    std::unordered_map<std::string, StringMap> packs_;
    std::vector<std::string> pack_paths_;
    std::string language_ = "en";
    LocalizationHooks hooks_;
    std::function<void(const std::string &)> on_change_;
};

}  // namespace octa::i18n
