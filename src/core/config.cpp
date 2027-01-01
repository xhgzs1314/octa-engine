#include "core/config.h"
#include "core/cfg_doc.h"
#include "core/log.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace octa {

namespace {

std::string quote_escape(const std::string &s)
{
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') out.push_back('\\');
        out.push_back(c);
    }
    out.push_back('"');
    return out;
}

const char *type_name(VarType t)
{
    switch (t) {
        case VarType::Int: return "int";
        case VarType::Float: return "float";
        case VarType::String: return "string";
        case VarType::Bool: return "bool";
    }
    return "?";
}

}  // namespace

ConfigRegistry::Var *ConfigRegistry::find(const char *name)
{
    if (!name) return nullptr;
    for (auto &v : vars_) {
        if (v.name == name) return &v;
    }
    return nullptr;
}

const ConfigRegistry::Var *ConfigRegistry::find(const char *name) const
{
    if (!name) return nullptr;
    for (const auto &v : vars_) {
        if (v.name == name) return &v;
    }
    return nullptr;
}

namespace {

std::string format_num(VarType type, f64 value)
{
    char buf[64];
    if (type == VarType::Int) {
        std::snprintf(buf, sizeof(buf), "%d", static_cast<i32>(value));
    } else {
        std::snprintf(buf, sizeof(buf), "%.9g", value);
    }
    return std::string(buf);
}

bool parse_bool_text(const std::string &value, bool &out, bool allow_numeric = true)
{
    std::string s = value;
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (s == "true" || s == "yes" || s == "on" || (allow_numeric && s == "1")) {
        out = true;
        return true;
    }
    if (s == "false" || s == "no" || s == "off" || (allow_numeric && s == "0")) {
        out = false;
        return true;
    }
    return false;
}

bool parse_numeric_text(const std::string &text, f64 &out)
{
    char *end = nullptr;
    const f64 v = std::strtod(text.c_str(), &end);
    while (end && std::isspace(static_cast<unsigned char>(*end))) ++end;
    if (!end || *end != '\0' || !std::isfinite(v)) return false;
    out = v;
    return true;
}

}  // namespace

bool ConfigRegistry::register_var(const VarDesc &desc)
{
    if (!desc.name || !*desc.name) {
        log(LogLevel::Error, "config: register_var requires a name");
        return false;
    }
    if (find(desc.name)) {
        log(LogLevel::Error, "config: duplicate variable '%s'", desc.name);
        return false;
    }
    Var v;
    v.desc = desc;
    v.name = desc.name;
    v.default_str = desc.default_str ? desc.default_str : "";
    if (desc.type == VarType::String) {
        v.str_value = v.default_str;
        v.num_value = 0.0;
    } else {
        v.num_value = desc.default_num;
        v.str_value = format_num(desc.type, desc.default_num);
    }
    vars_.push_back(std::move(v));
    return true;
}

bool ConfigRegistry::register_dynamic(const char *name, const char *value, VarFlags flags)
{
    if (!name || !*name) return false;
    const std::string text = value ? value : "";
    if (find(name)) return false;
    VarDesc d{};
    d.name = name;
    d.flags = flags | VarFlags::Dynamic;
    bool bval = false;
    if (parse_bool_text(text, bval, false)) {
        d.type = VarType::Bool;
        d.default_num = bval ? 1.0 : 0.0;
        d.min_val = 0.0;
        d.max_val = 1.0;
    } else {
        f64 fv = 0.0;
        if (!text.empty() && text.find_first_of(" \t\n\r\"'") == std::string::npos &&
            parse_numeric_text(text, fv)) {
            const bool is_int = text.find_first_of(".eE") == std::string::npos;
            d.type = is_int ? VarType::Int : VarType::Float;
            d.default_num = fv;
            d.min_val = -1e30;
            d.max_val = 1e30;
        } else {
            d.type = VarType::String;
            d.default_str = text.c_str();
        }
    }
    return register_dynamic_desc(std::move(d), text);
}

bool ConfigRegistry::register_dynamic(const char *name, VarType type,
                                      const char *default_value, f64 min_val, f64 max_val,
                                      VarFlags flags)
{
    if (!name || !*name) {
        log(LogLevel::Error, "config: register_dynamic requires a name");
        return false;
    }
    const std::string text = default_value ? default_value : "";
    VarDesc d{};
    d.name = name;
    d.type = type;
    d.flags = flags | VarFlags::Dynamic;
    d.min_val = min_val;
    d.max_val = max_val;
    if (type == VarType::String) {
        d.default_str = text.c_str();
        d.min_val = 0.0;
        d.max_val = 0.0;
    } else if (type == VarType::Bool) {
        bool b = false;
        if (!parse_bool_text(text, b) && !text.empty()) {
            log(LogLevel::Error, "config: dynamic bool '%s' invalid default '%s'", name,
                text.c_str());
            return false;
        }
        d.default_num = b ? 1.0 : 0.0;
        if (min_val == -1e30 && max_val == 1e30) { d.min_val = 0.0; d.max_val = 1.0; }
    } else {
        f64 fv = 0.0;
        if (!text.empty() && !parse_numeric_text(text, fv)) {
            log(LogLevel::Error, "config: dynamic %s '%s' invalid default '%s'", name,
                type == VarType::Int ? "int" : "float", text.c_str());
            return false;
        }
        if (type == VarType::Int) fv = static_cast<f64>(static_cast<i32>(fv));
        if (fv < d.min_val || fv > d.max_val) {
            log(LogLevel::Error, "config: dynamic '%s' default out of range", name);
            return false;
        }
        d.default_num = fv;
    }
    return register_dynamic_desc(std::move(d), text);
}

bool ConfigRegistry::register_dynamic_desc(VarDesc desc, const std::string &default_text)
{
    Var *existing = find(desc.name);
    if (existing && !has_flag(existing->desc.flags, VarFlags::Dynamic)) {
        // 非动态变量不可被动态注册覆盖；保持既有行为
        return false;
    }
    VarDesc stored = desc;
    stored.name = nullptr;  // Var::name 持有名称；避免外部临时指针悬垂
    const std::string name_str = desc.name ? desc.name : "";
    if (!existing) {
        Var v;
        v.desc = stored;
        v.name = name_str;
        v.default_str = desc.type == VarType::String
            ? (desc.default_str ? desc.default_str : "")
            : (desc.type == VarType::Bool
                   ? (desc.default_num != 0.0 ? "true" : "false")
                   : format_num(desc.type, desc.default_num));
        if (desc.type == VarType::String) {
            v.str_value = v.default_str;
            v.num_value = 0.0;
        } else if (desc.type == VarType::Bool) {
            v.num_value = desc.default_num;
            v.str_value = v.default_str;
        } else {
            v.num_value = desc.default_num;
            v.str_value = format_num(desc.type, desc.default_num);
        }
        (void)default_text;
        vars_.push_back(std::move(v));
        return true;
    }

    // 已存在的动态变量：允许升级类型/范围/标志；尽力保留兼容的当前值
    Var &v = *existing;
    const VarType old_type = v.desc.type;
    const std::string old_str = v.str_value;
    const f64 old_num = v.num_value;
    const bool old_persist = has_flag(v.desc.flags, VarFlags::Persist);
    VarFlags new_flags = stored.flags | VarFlags::Dynamic;
    if (old_persist) new_flags = new_flags | VarFlags::Persist;
    stored.flags = new_flags;

    // 求升级后的值：优先把旧文本按新类型解析，失败则退回新默认
    f64 new_num = 0.0;
    std::string new_str;
    bool have_value = false;
    if (old_type == desc.type) {
        new_num = old_num;
        new_str = old_str;
        have_value = desc.type == VarType::String ? true : (old_num >= desc.min_val && old_num <= desc.max_val);
    } else if (desc.type == VarType::String) {
        new_str = old_str;
        new_num = 0.0;
        have_value = true;
    } else if (desc.type == VarType::Bool) {
        bool b = false;
        if (parse_bool_text(old_str, b)) {
            new_num = b ? 1.0 : 0.0;
            new_str = b ? "true" : "false";
            have_value = true;
        }
    } else {
        f64 parsed = 0.0;
        bool parsed_ok = false;
        if (old_type == VarType::Bool) {
            parsed = old_num;  // true/false -> 1/0，保留布尔配置值
            parsed_ok = true;
        } else {
            parsed_ok = parse_numeric_text(old_str, parsed);
        }
        if (parsed_ok) {
            if (desc.type == VarType::Int) parsed = static_cast<f64>(static_cast<i32>(parsed));
            if (parsed >= desc.min_val && parsed <= desc.max_val) {
                new_num = parsed;
                new_str = format_num(desc.type, parsed);
                have_value = true;
            }
        }
    }
    if (!have_value) {
        if (desc.type == VarType::String) {
            new_str = stored.default_str ? stored.default_str : "";
            new_num = 0.0;
        } else if (desc.type == VarType::Bool) {
            new_num = stored.default_num;
            new_str = stored.default_num != 0.0 ? "true" : "false";
        } else {
            new_num = stored.default_num;
            new_str = format_num(desc.type, stored.default_num);
        }
    }

    v.desc = stored;
    v.default_str = desc.type == VarType::String
        ? (desc.default_str ? desc.default_str : "")
        : (desc.type == VarType::Bool
               ? (stored.default_num != 0.0 ? "true" : "false")
               : format_num(desc.type, stored.default_num));
    const bool changed = v.str_value != new_str ||
                         (desc.type != VarType::String && v.num_value != new_num);
    v.str_value = new_str;
    v.num_value = new_num;
    if (changed && v.desc.on_change) notify_change(v);
    return true;
}

bool ConfigRegistry::is_dynamic(const char *name) const
{
    const Var *v = find(name);
    return v && has_flag(v->desc.flags, VarFlags::Dynamic);
}

bool ConfigRegistry::reset_to_default(const char *name)
{
    Var *v = find(name);
    if (!v) {
        log(LogLevel::Error, "config: unknown variable '%s'", name ? name : "(null)");
        return false;
    }
    if (has_flag(v->desc.flags, VarFlags::ReadOnly)) {
        log(LogLevel::Error, "config: '%s' is read-only", v->name.c_str());
        return false;
    }
    const std::string old_str = v->str_value;
    const f64 old_num = v->num_value;
    if (v->desc.type == VarType::String) {
        v->str_value = v->default_str;
        v->num_value = 0.0;
    } else {
        v->num_value = v->desc.default_num;
        v->str_value = v->desc.type == VarType::Bool ? v->default_str
                                                     : format_num(v->desc.type, v->desc.default_num);
    }
    if (v->str_value != old_str || v->num_value != old_num) notify_change(*v);
    return true;
}

u32 ConfigRegistry::reset_all(bool dynamic_only)
{
    const bool prev_batch = batch_persist_;
    set_batch_persist(true);
    u32 changed = 0;
    for (auto &v : vars_) {
        if (has_flag(v.desc.flags, VarFlags::ReadOnly)) continue;
        if (dynamic_only && !has_flag(v.desc.flags, VarFlags::Dynamic)) continue;
        const std::string old_str = v.str_value;
        const f64 old_num = v.num_value;
        if (v.desc.type == VarType::String) {
            v.str_value = v.default_str;
            v.num_value = 0.0;
        } else {
            v.num_value = v.desc.default_num;
            v.str_value = v.desc.type == VarType::Bool
                ? v.default_str
                : format_num(v.desc.type, v.desc.default_num);
        }
        if (v.str_value != old_str || v.num_value != old_num) ++changed;
    }
    set_batch_persist(prev_batch);
    return changed;
}

void ConfigRegistry::notify_change(Var &v)
{
    if (batch_persist_) {
        v.dirty = true;
        return;
    }
    if (v.desc.on_change) v.desc.on_change(v.name.c_str(), v.desc.user);
    v.dirty = false;
}

bool ConfigRegistry::set_num(Var &v, f64 value)
{
    if (has_flag(v.desc.flags, VarFlags::ReadOnly)) {
        log(LogLevel::Error, "config: '%s' is read-only", v.name.c_str());
        return false;
    }
    if (value < v.desc.min_val || value > v.desc.max_val) {
        log(LogLevel::Error, "config: '%s' value %.6g out of valid range [%.6g, %.6g]",
            v.name.c_str(), value, v.desc.min_val, v.desc.max_val);
        return false;
    }
    if (v.desc.type == VarType::Int) value = static_cast<f64>(static_cast<i32>(value));
    if (v.num_value == value) return true;
    v.num_value = value;
    v.str_value = (v.desc.type == VarType::Int)
        ? std::to_string(static_cast<i32>(value))
        : [](f64 d) {
              char buf[64];
              std::snprintf(buf, sizeof(buf), "%.9g", d);
              return std::string(buf);
          }(value);
    notify_change(v);
    return true;
}

bool ConfigRegistry::set_int(const char *name, i32 value)
{
    Var *v = find(name);
    if (!v) {
        log(LogLevel::Error, "config: unknown variable '%s'", name ? name : "(null)");
        return false;
    }
    if (v->desc.type != VarType::Int && v->desc.type != VarType::Float &&
        v->desc.type != VarType::Bool) {
        log(LogLevel::Error, "config: '%s' expects %s, got int", v->name.c_str(),
            type_name(v->desc.type));
        return false;
    }
    return set_num(*v, static_cast<f64>(value));
}

bool ConfigRegistry::set_float(const char *name, f32 value)
{
    return set_double(name, static_cast<f64>(value));
}

bool ConfigRegistry::set_double(const char *name, f64 value)
{
    Var *v = find(name);
    if (!v) {
        log(LogLevel::Error, "config: unknown variable '%s'", name ? name : "(null)");
        return false;
    }
    if (v->desc.type == VarType::Int || v->desc.type == VarType::Float) {
        return set_num(*v, value);
    }
    log(LogLevel::Error, "config: '%s' expects %s, got number", v->name.c_str(),
        type_name(v->desc.type));
    return false;
}

bool ConfigRegistry::set_string(const char *name, const char *value)
{
    Var *v = find(name);
    if (!v) {
        log(LogLevel::Error, "config: unknown variable '%s'", name ? name : "(null)");
        return false;
    }
    if (v->desc.type != VarType::String) {
        log(LogLevel::Error, "config: '%s' expects %s, got string", v->name.c_str(),
            type_name(v->desc.type));
        return false;
    }
    if (has_flag(v->desc.flags, VarFlags::ReadOnly)) {
        log(LogLevel::Error, "config: '%s' is read-only", v->name.c_str());
        return false;
    }
    std::string s = value ? value : "";
    if (v->str_value == s) return true;
    v->str_value = std::move(s);
    notify_change(*v);
    return true;
}

bool ConfigRegistry::set_bool(const char *name, bool value)
{
    Var *v = find(name);
    if (!v) {
        log(LogLevel::Error, "config: unknown variable '%s'", name ? name : "(null)");
        return false;
    }
    if (v->desc.type != VarType::Bool) {
        log(LogLevel::Error, "config: '%s' expects %s, got bool", v->name.c_str(),
            type_name(v->desc.type));
        return false;
    }
    return set_num(*v, value ? 1.0 : 0.0);
}

bool ConfigRegistry::set_from_string(const char *name, const char *value)
{
    Var *v = find(name);
    if (!v) {
        log(LogLevel::Error, "config: unknown variable '%s'", name ? name : "(null)");
        return false;
    }
    if (!value) {
        log(LogLevel::Error, "config: '%s' missing value", v->name.c_str());
        return false;
    }
    switch (v->desc.type) {
        case VarType::String: return set_string(name, value);
        case VarType::Bool: {
            std::string s = value;
            std::transform(s.begin(), s.end(), s.begin(),
                [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (s == "true" || s == "1" || s == "yes" || s == "on") return set_bool(name, true);
            if (s == "false" || s == "0" || s == "no" || s == "off") return set_bool(name, false);
            log(LogLevel::Error, "config: '%s' invalid bool value '%s'", v->name.c_str(), value);
            return false;
        }
        case VarType::Int:
        case VarType::Float: {
            char *end = nullptr;
            f64 d = std::strtod(value, &end);
            while (end && std::isspace(static_cast<unsigned char>(*end))) ++end;
            if (!end || *end != '\0') {
                log(LogLevel::Error, "config: '%s' invalid numeric value '%s'",
                    v->name.c_str(), value);
                return false;
            }
            return set_double(name, d);
        }
    }
    return false;
}

bool ConfigRegistry::validate_from_string(const char *name, const char *value,
                                          std::string &err) const
{
    const Var *v = find(name);
    if (!v) {
        err = "unknown variable";
        return false;
    }
    if (has_flag(v->desc.flags, VarFlags::ReadOnly)) {
        err = "read-only";
        return false;
    }
    if (!value) {
        err = "missing value";
        return false;
    }
    switch (v->desc.type) {
        case VarType::String: return true;
        case VarType::Bool: {
            std::string s = value;
            std::transform(s.begin(), s.end(), s.begin(),
                [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (s == "true" || s == "1" || s == "yes" || s == "on" ||
                s == "false" || s == "0" || s == "no" || s == "off") return true;
            err = "invalid bool value";
            return false;
        }
        case VarType::Int:
        case VarType::Float: {
            char *end = nullptr;
            const f64 d = std::strtod(value, &end);
            while (end && std::isspace(static_cast<unsigned char>(*end))) ++end;
            if (!end || *end != '\0' || !std::isfinite(d)) {
                err = "invalid numeric value";
                return false;
            }
            if (d < v->desc.min_val || d > v->desc.max_val) {
                err = "value out of valid range";
                return false;
            }
            return true;
        }
    }
    err = "invalid type";
    return false;
}

bool ConfigRegistry::get_int(const char *name, i32 &out) const
{
    const Var *v = find(name);
    if (!v || v->desc.type != VarType::Int) return false;
    out = static_cast<i32>(v->num_value);
    return true;
}

bool ConfigRegistry::get_float(const char *name, f32 &out) const
{
    const Var *v = find(name);
    if (!v || v->desc.type != VarType::Float) return false;
    out = static_cast<f32>(v->num_value);
    return true;
}

bool ConfigRegistry::get_double(const char *name, f64 &out) const
{
    const Var *v = find(name);
    if (!v || (v->desc.type != VarType::Float && v->desc.type != VarType::Int)) return false;
    out = v->num_value;
    return true;
}

bool ConfigRegistry::get_string(const char *name, std::string &out) const
{
    const Var *v = find(name);
    if (!v || v->desc.type != VarType::String) return false;
    out = v->str_value;
    return true;
}

bool ConfigRegistry::get_bool(const char *name, bool &out) const
{
    const Var *v = find(name);
    if (!v || v->desc.type != VarType::Bool) return false;
    out = v->num_value != 0.0;
    return true;
}

std::string ConfigRegistry::get_as_string(const char *name) const
{
    const Var *v = find(name);
    return v ? v->str_value : std::string();
}

bool ConfigRegistry::exists(const char *name) const { return find(name) != nullptr; }

VarType ConfigRegistry::type(const char *name) const
{
    const Var *v = find(name);
    return v ? v->desc.type : VarType::Float;
}

VarFlags ConfigRegistry::flags(const char *name) const
{
    const Var *v = find(name);
    return v ? v->desc.flags : VarFlags::None;
}

void ConfigRegistry::push_overrides()
{
    std::vector<std::pair<std::string, std::string>> frame;
    frame.reserve(vars_.size());
    for (const auto &v : vars_) frame.emplace_back(v.name, v.str_value);
    override_stack_.push_back(std::move(frame));
}

bool ConfigRegistry::pop_overrides()
{
    if (override_stack_.empty()) {
        log(LogLevel::Error, "config: override stack underflow");
        return false;
    }
    auto frame = std::move(override_stack_.back());
    override_stack_.pop_back();
    // 恢复快照不经过 ReadOnly/范围校验，也不触发 on_change：只是撤销 override
    for (const auto &kv : frame) {
        Var *v = find(kv.first.c_str());
        if (!v) continue;
        v->str_value = kv.second;
        if (v->desc.type == VarType::String) {
            v->num_value = 0.0;
        } else if (v->desc.type == VarType::Bool) {
            v->num_value = (kv.second == "1" || kv.second == "true") ? 1.0 : 0.0;
        } else {
            v->num_value = std::strtod(kv.second.c_str(), nullptr);
        }
    }
    return true;
}

void ConfigRegistry::set_batch_persist(bool enabled)
{
    if (batch_persist_ == enabled) return;
    batch_persist_ = enabled;
    if (!enabled) {
        for (auto &v : vars_) {
            if (v.dirty && v.desc.on_change) {
                v.desc.on_change(v.name.c_str(), v.desc.user);
                v.dirty = false;
            }
        }
    }
}

bool ConfigRegistry::write_cfg(const char *path, bool include_dynamic) const
{
    if (!path || !*path) return false;
    std::vector<const Var *> persist_vars;
    for (const auto &v : vars_) {
        if (has_flag(v.desc.flags, VarFlags::Persist) ||
            (include_dynamic && has_flag(v.desc.flags, VarFlags::Dynamic))) {
            persist_vars.push_back(&v);
        }
    }
    std::sort(persist_vars.begin(), persist_vars.end(),
        [](const Var *a, const Var *b) { return a->name < b->name; });
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        log(LogLevel::Error, "config: failed to write cfg '%s'", path);
        return false;
    }
    out << "# OctaEngine config\n";
    for (const Var *v : persist_vars) {
        out << v->name << " " << quote_escape(v->str_value) << "\n";
    }
    out.flush();
    if (!out) {
        log(LogLevel::Error, "config: failed flushing cfg '%s'", path);
        return false;
    }
    log(LogLevel::Info, "config: wrote %u persist variable(s) to %s",
        static_cast<u32>(persist_vars.size()), path);
    return true;
}

bool ConfigRegistry::exec_cfg(const char *path)
{
    if (!path || !*path) return false;
    CfgDoc doc;
    return doc.load_file(path) && doc.apply_to(*this, false);
}

bool ConfigRegistry::exec_cfg_text(const char *text, const char *source,
                                   bool allow_dynamic)
{
    if (!text) return false;
    CfgDoc doc;
    return doc.parse_text(text, source) && doc.apply_to(*this, allow_dynamic);
}

bool ConfigRegistry::apply_doc(const CfgDoc &doc, bool allow_dynamic,
                               bool reset_missing)
{
    std::vector<std::pair<std::string, std::string>> saved;
    saved.reserve(vars_.size());
    for (const auto &v : vars_) saved.emplace_back(v.name, v.str_value);

    const bool prev_batch = batch_persist_;
    set_batch_persist(true);
    bool ok = true;
    if (reset_missing) reset_all(false);
    if (!doc.apply_to(*this, allow_dynamic, nullptr)) ok = false;

    if (!ok) {
        for (auto &v : vars_) {
            v.dirty = false;
            v.str_value.clear();
            v.num_value = 0.0;
        }
        for (const auto &kv : saved) {
            Var *v = find(kv.first.c_str());
            if (!v) continue;
            v->str_value = kv.second;
            if (v->desc.type == VarType::String) {
                v->num_value = 0.0;
            } else {
                v->num_value = std::strtod(kv.second.c_str(), nullptr);
            }
        }
    }
    set_batch_persist(prev_batch);
    return ok;
}

std::vector<ConfigRegistry::Snapshot> ConfigRegistry::snapshot() const
{
    std::vector<Snapshot> out;
    out.reserve(vars_.size());
    for (const auto &v : vars_) {
        out.push_back({v.name, v.desc.type, v.str_value, v.desc.flags});
    }
    return out;
}

}  // namespace octa
