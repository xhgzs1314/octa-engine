#pragma once

#include "core/types.h"

#include <functional>
#include <string>
#include <vector>

namespace octa {

class CfgDoc;

enum class VarType : u32 { Int, Float, String, Bool };
enum class VarFlags : u32 {
    None = 0,
    ReadOnly = 1u << 0,
    Persist = 1u << 1,
    Dynamic = 1u << 2,
};
constexpr VarFlags operator|(VarFlags a, VarFlags b)
{
    return static_cast<VarFlags>(static_cast<u32>(a) | static_cast<u32>(b));
}
constexpr bool has_flag(VarFlags f, VarFlags bit)
{
    return (static_cast<u32>(f) & static_cast<u32>(bit)) != 0;
}

struct VarDesc {
    const char *name = nullptr;
    VarType type = VarType::Float;
    f64 default_num = 0.0;
    const char *default_str = "";
    f64 min_val = 0.0;
    f64 max_val = 0.0;
    VarFlags flags = VarFlags::None;
    std::function<void(const char *, void *)> on_change;
    void *user = nullptr;
};

// 单一事实源配置表：替代旧 SceneConfig 扁平校验；qot 桥与 C++ API 共用同一注册表。
// 非线程安全，由引擎主线程使用。
class ConfigRegistry {
public:
    bool register_var(const VarDesc &desc);
    // 运行时按文本推断类型注册动态键（已存在时不覆盖）；用于游戏自有配置项免改引擎源码
    bool register_dynamic(const char *name, const char *value,
                          VarFlags flags = VarFlags::Dynamic);
    // 显式声明类型的动态键；同名动态键可在类型/范围不同时升级并保留兼容的当前值
    bool register_dynamic(const char *name, VarType type, const char *default_value,
                          f64 min_val = -1e30, f64 max_val = 1e30,
                          VarFlags flags = VarFlags::Dynamic);
    bool is_dynamic(const char *name) const;
    bool exists(const char *name) const;
    VarType type(const char *name) const;
    VarFlags flags(const char *name) const;
    u32 count() const { return static_cast<u32>(vars_.size()); }

    bool get_int(const char *name, i32 &out) const;
    bool get_float(const char *name, f32 &out) const;
    bool get_double(const char *name, f64 &out) const;
    bool get_string(const char *name, std::string &out) const;
    bool get_bool(const char *name, bool &out) const;
    std::string get_as_string(const char *name) const;

    bool set_int(const char *name, i32 value);
    bool set_float(const char *name, f32 value);
    bool set_double(const char *name, f64 value);
    bool set_string(const char *name, const char *value);
    bool set_bool(const char *name, bool value);
    // 从文本解析并做类型/范围校验（用于 exec_cfg、命令与桥）
    bool set_from_string(const char *name, const char *value);
    // 只校验不修改，供两阶段事务提交使用
    bool validate_from_string(const char *name, const char *value, std::string &err) const;
    // 恢复默认（ReadOnly 拒绝）；reset_all 批量恢复并返回实际变更数
    bool reset_to_default(const char *name);
    u32 reset_all(bool dynamic_only = false);

    // Override 栈：逐帧或临时覆盖；只改当前值，不参与 write_cfg；pop 恢复快照
    void push_overrides();
    bool pop_overrides();
    u32 override_depth() const { return static_cast<u32>(override_stack_.size()); }

    // 批量提交窗口：窗口内抑制 on_change，退出时每个变更键回调一次
    void set_batch_persist(bool enabled);
    bool batch_persist() const { return batch_persist_; }

    // include_dynamic=true 时同时写出全部 Dynamic 变量（含未标 Persist 的）
    bool write_cfg(const char *path, bool include_dynamic = false) const;
    // 两阶段提交：全量解析与校验通过后才写入，任一错误不留半更新状态
    bool exec_cfg(const char *path);
    bool exec_cfg_text(const char *text, const char *source = "<memory>",
                       bool allow_dynamic = false);
    // 事务化应用 CfgDoc：reset_missing=true 时未出现的键恢复默认；失败完整回滚旧值与回调
    bool apply_doc(const CfgDoc &doc, bool allow_dynamic = false,
                   bool reset_missing = false);

    // 方便遍历（按注册顺序），用于测试与调试导出
    struct Snapshot {
        std::string name;
        VarType type = VarType::Float;
        std::string value;
        VarFlags flags = VarFlags::None;
    };
    std::vector<Snapshot> snapshot() const;

private:
    struct Var {
        VarDesc desc;
        std::string name;
        std::string default_str;
        std::string str_value;
        f64 num_value = 0.0;
        bool dirty = false;
    };

    Var *find(const char *name);
    const Var *find(const char *name) const;
    bool set_num(Var &v, f64 value);
    void notify_change(Var &v);
    bool register_dynamic_desc(VarDesc desc, const std::string &default_text);

    std::vector<Var> vars_;
    std::vector<std::vector<std::pair<std::string, std::string>>> override_stack_;
    bool batch_persist_ = false;
};

}  // namespace octa
