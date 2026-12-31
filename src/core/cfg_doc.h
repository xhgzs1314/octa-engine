#pragma once

#include "core/config.h"
#include "core/math.h"
#include "core/types.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace octa {

struct CfgDiag {
    u32 line = 0;
    u32 column = 0;
    std::string message;
};

struct CfgValue {
    enum class Type : u8 { Null, Bool, Int, Float, String, Array, Table };

    Type type = Type::Null;
    bool b = false;
    i64 i = 0;
    f64 f = 0.0;
    std::string s;
    std::vector<CfgValue> arr;
    std::vector<std::pair<std::string, CfgValue>> table;
    bool _local = false;         // 解析簿记：本文件内定义的键
    bool _from_include = false;  // 解析簿记：来自 @include 的键

    static CfgValue make_bool(bool v) { CfgValue c; c.type = Type::Bool; c.b = v; return c; }
    static CfgValue make_int(i64 v) { CfgValue c; c.type = Type::Int; c.i = v; return c; }
    static CfgValue make_float(f64 v) { CfgValue c; c.type = Type::Float; c.f = v; return c; }
    static CfgValue make_string(std::string v)
    {
        CfgValue c; c.type = Type::String; c.s = std::move(v); return c;
    }
    static CfgValue make_array() { CfgValue c; c.type = Type::Array; return c; }
    static CfgValue make_table() { CfgValue c; c.type = Type::Table; return c; }

    const CfgValue *find(const std::string &key) const;
    CfgValue *find(const std::string &key);
    bool set(const std::string &key, CfgValue v);
    std::string as_string() const;
    bool as_bool(bool fallback = false) const;
    i64 as_int(i64 fallback = 0) const;
    f64 as_float(f64 fallback = 0.0) const;
    vec2 as_vec2(vec2 fallback = {}) const;
    vec3 as_vec3(vec3 fallback = {}) const;
    vec4 as_vec4(vec4 fallback = {}) const;
    const std::vector<CfgValue> *as_array() const
    {
        return type == Type::Array ? &arr : nullptr;
    }
    const std::vector<std::pair<std::string, CfgValue>> *as_table() const
    {
        return type == Type::Table ? &table : nullptr;
    }
    u32 numeric_count() const;
    bool numeric_array(f64 *out, u32 count) const;
    bool color_hex(f32 rgba[4]) const;
};

struct CfgParseOptions {
    u32 max_depth = 12;
    u32 max_lines = 20000;
    u32 max_diag = 64;
    u32 max_include_depth = 8;
    bool allow_legacy_space = true;
    bool allow_includes = true;
};

// 人类可编辑的 TOML 风格配置文档：section / array-of-tables / 行内表 / 数组 /
// 注释 / @include / 兼容旧 key value 行；解析无异常，失败收集行列诊断。
class CfgDoc {
public:
    CfgDoc() = default;

    void clear();
    bool parse_text(const std::string &text, const std::string &source = "<memory>",
                    const CfgParseOptions &opt = {});
    bool load_file(const std::string &path, const CfgParseOptions &opt = {});
    bool save_file(const std::string &path) const;
    std::string serialize() const;

    bool ok() const { return !failed_; }
    void add_diag(u32 line, u32 column, const std::string &msg);
    void add_include(const std::string &path) { includes_.push_back(path); }
    bool parse_impl(const std::string &text, const std::string &source,
                    const CfgParseOptions &opt, u32 include_depth,
                    std::vector<std::string> &include_stack);
    const std::vector<CfgDiag> &diags() const { return diags_; }
    const std::string &source_path() const { return source_path_; }
    const std::vector<std::string> &includes() const { return includes_; }
    u64 fingerprint() const { return fingerprint_; }
    const CfgValue &root() const { return root_; }
    CfgValue &root() { return root_; }

    const CfgValue *get(const std::string &path) const;
    bool get_bool(const std::string &path, bool fallback = false) const;
    i64 get_int(const std::string &path, i64 fallback = 0) const;
    f64 get_float(const std::string &path, f64 fallback = 0.0) const;
    std::string get_string(const std::string &path, std::string fallback = {}) const;
    vec2 get_vec2(const std::string &path, vec2 fallback = {}) const;
    vec3 get_vec3(const std::string &path, vec3 fallback = {}) const;
    vec4 get_vec4(const std::string &path, vec4 fallback = {}) const;
    const std::vector<CfgValue> *get_array(const std::string &path) const;
    const std::vector<std::pair<std::string, CfgValue>> *get_table(const std::string &path) const;
    u32 array_table_count(const std::string &name) const;
    const CfgValue *array_table(const std::string &name, u32 index) const;

    bool set(const std::string &path, CfgValue v);
    void merge(const CfgDoc &other);

    // 将标量键两阶段事务提交到 ConfigRegistry；[section] 前缀映射为 section.key。
    // allow_dynamic=true 时未知键按值推断类型并注册为 Dynamic 变量；任何失败不改旧值。
    bool apply_to(ConfigRegistry &cfg, bool allow_dynamic = false,
                  std::vector<std::string> *applied = nullptr) const;

    static u64 hash_bytes(const u8 *data, std::size_t size);

private:
    CfgValue root_ = CfgValue::make_table();
    std::string source_path_;
    std::vector<std::string> includes_;
    std::vector<CfgDiag> diags_;
    u64 fingerprint_ = 0;
    bool failed_ = false;

    static bool split_path(const std::string &path, std::vector<std::string> &out);
};

}  // namespace octa
