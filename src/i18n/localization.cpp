#include "i18n/localization.h"
#include "core/cfg_doc.h"
#include "core/log.h"

#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <filesystem>

namespace octa::i18n {

namespace {

void collect_strings(const CfgValue *table, const std::string &prefix, StringMap &out)
{
    if (!table || table->type != CfgValue::Type::Table) return;
    for (const auto &kv : table->table) {
        const std::string key = prefix.empty() ? kv.first : prefix + "." + kv.first;
        if (kv.second.type == CfgValue::Type::String) out[key] = kv.second.s;
        else if (kv.second.type == CfgValue::Type::Table) collect_strings(&kv.second, key, out);
    }
}

std::string language_from_filename(const std::string &path)
{
    std::string name = path;
    const std::size_t slash = name.find_last_of("/\\");
    if (slash != std::string::npos) name = name.substr(slash + 1);
    const std::size_t dot = name.find('.');
    if (dot != std::string::npos) name = name.substr(0, dot);
    return Localization::normalize_language(name);
}

}  // namespace

Localization::Localization()
{
    register_builtins();
}

std::string Localization::normalize_language(const std::string &lang)
{
    std::string out;
    for (char c : lang) {
        if (c == '_') out.push_back('-');
        else out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

std::vector<std::string> Localization::fallback_chain(const std::string &lang)
{
    const std::string l = normalize_language(lang);
    std::vector<std::string> chain;
    auto push = [&](const std::string &s) {
        if (!s.empty() && std::find(chain.begin(), chain.end(), s) == chain.end()) {
            chain.push_back(s);
        }
    };
    push(l);
    const std::size_t dash = l.find('-');
    if (dash != std::string::npos) push(l.substr(0, dash));
    push("en");
    return chain;
}

bool Localization::set_language(const std::string &lang)
{
    const std::string norm = normalize_language(lang);
    if (norm.empty()) return false;
    const std::string prev = language_;
    language_ = norm;
    std::string chosen = norm;
    for (const auto &cand : fallback_chain(norm)) {
        if (packs_.find(cand) != packs_.end()) {
            chosen = cand;
            break;
        }
    }
    language_ = chosen;
    if (on_change_ && chosen != prev) on_change_(chosen);
    return packs_.find(chosen) != packs_.end();
}

bool Localization::has_language(const std::string &lang) const
{
    return packs_.find(normalize_language(lang)) != packs_.end();
}

std::vector<std::string> Localization::available_languages() const
{
    std::vector<std::string> out;
    out.reserve(packs_.size());
    for (const auto &kv : packs_) out.push_back(kv.first);
    std::sort(out.begin(), out.end());
    return out;
}

void Localization::set_pack(const std::string &lang, const StringMap &strings)
{
    const std::string norm = normalize_language(lang);
    if (norm.empty()) return;
    StringMap &dst = packs_[norm];
    for (const auto &kv : strings) dst[kv.first] = kv.second;
}

std::string Localization::tr(const std::string &key, const std::string &fallback) const
{
    for (const auto &lang : fallback_chain(language_)) {
        const auto it_pack = packs_.find(lang);
        if (it_pack == packs_.end()) continue;
        const auto it = it_pack->second.find(key);
        if (it != it_pack->second.end()) return it->second;
    }
    if (hooks_.missing) return hooks_.missing(language_, key, fallback);
    return fallback.empty() ? key : fallback;
}

std::string Localization::format(const char *fmt, ...)
{
    if (!fmt) return {};
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    const int need = std::vsnprintf(nullptr, 0, fmt, ap);
    va_end(ap);
    if (need < 0) {
        va_end(ap2);
        return fmt;
    }
    std::string out(static_cast<std::size_t>(need), '\0');
    std::vsnprintf(&out[0], out.size() + 1, fmt, ap2);
    va_end(ap2);
    return out;
}

bool Localization::load_pack(const std::string &path)
{
    StringMap strings;
    std::string lang = language_from_filename(path);
    if (hooks_.load_pack) {
        if (!hooks_.load_pack(path, strings)) return false;
    } else {
        CfgDoc doc;
        if (!doc.load_file(path)) {
            log(LogLevel::Warn, "i18n: failed to load language pack '%s': %s", path.c_str(),
                doc.diags().empty() ? "parse error" : doc.diags().front().message.c_str());
            return false;
        }
        const CfgValue *loc = doc.get("locale.language");
        if (loc && loc->type == CfgValue::Type::String) lang = normalize_language(loc->s);
        collect_strings(&doc.root(), "", strings);
        collect_strings(doc.get("strings"), "", strings);
        collect_strings(doc.get("ui.text"), "", strings);
    }
    set_pack(lang, strings);
    pack_paths_.push_back(path);
    if (on_change_ && language_ == lang) on_change_(language_);
    return true;
}

u32 Localization::load_dir(const std::string &dir)
{
    u32 count = 0;
    std::error_code ec;
    for (const auto &entry : std::filesystem::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        if (entry.path().extension() != ".octalang") continue;
        if (load_pack(entry.path().string())) ++count;
    }
    return count;
}

bool Localization::reload()
{
    const std::vector<std::string> paths = pack_paths_;
    packs_.clear();
    pack_paths_.clear();
    register_builtins();
    for (const auto &path : paths) load_pack(path);
    set_language(language_);
    return true;
}

void Localization::register_builtins()
{
    StringMap en = {
        {"editor.title", "OCTA EDITOR"},
        {"editor.tool.select", "SELECT"},
        {"editor.tool.move", "MOVE"},
        {"editor.tool.rotate", "ROTATE"},
        {"editor.tool.scale", "SCALE"},
        {"editor.undo", "UNDO"},
        {"editor.redo", "REDO"},
        {"editor.entities", "ENTITIES"},
        {"editor.empty", "EMPTY"},
        {"editor.inspector", "INSPECTOR"},
        {"editor.no_selection", "NO SELECTION"},
        {"editor.entity", "ENTITY"},
        {"editor.name_fmt", "NAME: %s"},
        {"editor.pos_fmt", "POS: %.2f %.2f %.2f"},
        {"editor.rot_fmt", "ROT: %.1f %.1f %.1f"},
        {"editor.mesh_fmt", "MESH: %s"},
        {"editor.id_fmt", "ID: %u PARENT: %u"},
        {"editor.status_fmt", "TOOL=%s ENT=%u SEL=%s UNDO=%u REDO=%u"},
        {"editor.yes", "YES"},
        {"editor.no", "NO"},
    };
    StringMap zh = {
        {"editor.title", "八面体编辑器"},
        {"editor.tool.select", "选择"},
        {"editor.tool.move", "移动"},
        {"editor.tool.rotate", "旋转"},
        {"editor.tool.scale", "缩放"},
        {"editor.undo", "撤销"},
        {"editor.redo", "重做"},
        {"editor.entities", "实体列表"},
        {"editor.empty", "空场景"},
        {"editor.inspector", "属性面板"},
        {"editor.no_selection", "未选择实体"},
        {"editor.entity", "实体"},
        {"editor.name_fmt", "名称: %s"},
        {"editor.pos_fmt", "位置: %.2f %.2f %.2f"},
        {"editor.rot_fmt", "旋转: %.1f %.1f %.1f"},
        {"editor.mesh_fmt", "网格: %s"},
        {"editor.id_fmt", "编号: %u 父级: %u"},
        {"editor.status_fmt", "工具=%s 实体=%u 选中=%s 撤销=%u 重做=%u"},
        {"editor.yes", "是"},
        {"editor.no", "否"},
    };
    set_pack("en", en);
    set_pack("zh", zh);
}

}  // namespace octa::i18n
