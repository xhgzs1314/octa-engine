#include "core/config.h"
#include "core/log.h"

#include <algorithm>
#include <cctype>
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

bool parse_quoted(const std::string &line, std::string &key, std::string &value, std::string &err)
{
    std::size_t i = 0;
    while (i < line.size() && std::isspace(static_cast<unsigned char>(line[i]))) ++i;
    std::size_t start = i;
    while (i < line.size() && !std::isspace(static_cast<unsigned char>(line[i]))) ++i;
    key = line.substr(start, i - start);
    if (key.empty()) {
        err = "empty key";
        return false;
    }
    while (i < line.size() && std::isspace(static_cast<unsigned char>(line[i]))) ++i;
    if (i >= line.size()) {
        err = "missing value";
        return false;
    }
    value.clear();
    if (line[i] == '"') {
        ++i;
        bool closed = false;
        while (i < line.size()) {
            char c = line[i++];
            if (c == '\\') {
                if (i >= line.size()) {
                    err = "unterminated escape";
                    return false;
                }
                value.push_back(line[i++]);
            } else if (c == '"') {
                closed = true;
                break;
            } else {
                value.push_back(c);
            }
        }
        if (!closed) {
            err = "unterminated quoted string";
            return false;
        }
    } else {
        start = i;
        while (i < line.size() && !std::isspace(static_cast<unsigned char>(line[i]))) ++i;
        value = line.substr(start, i - start);
    }
    while (i < line.size() && std::isspace(static_cast<unsigned char>(line[i]))) ++i;
    if (i < line.size() && line[i] != '#') {
        err = "unexpected trailing characters";
        return false;
    }
    return true;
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
    if (desc.type == VarType::String) {
        v.str_value = desc.default_str ? desc.default_str : "";
        v.num_value = 0.0;
    } else {
        v.num_value = desc.default_num;
        v.str_value = std::to_string(desc.default_num);
    }
    vars_.push_back(std::move(v));
    return true;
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

bool ConfigRegistry::write_cfg(const char *path) const
{
    if (!path || !*path) return false;
    std::vector<const Var *> persist_vars;
    for (const auto &v : vars_) {
        if (has_flag(v.desc.flags, VarFlags::Persist)) persist_vars.push_back(&v);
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
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        log(LogLevel::Error, "config: failed to open cfg '%s'", path);
        return false;
    }
    std::string line;
    u32 line_no = 0;
    bool ok = true;
    while (std::getline(in, line)) {
        ++line_no;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::size_t i = 0;
        while (i < line.size() && std::isspace(static_cast<unsigned char>(line[i]))) ++i;
        if (i >= line.size() || line[i] == '#') continue;
        std::string key, value, err;
        if (!parse_quoted(line, key, value, err)) {
            log(LogLevel::Error, "config: %s:%u: %s", path, line_no, err.c_str());
            ok = false;
            continue;
        }
        if (!set_from_string(key.c_str(), value.c_str())) {
            log(LogLevel::Error, "config: %s:%u: failed to set '%s'", path, line_no, key.c_str());
            ok = false;
        }
    }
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
