#pragma once

#include "core/types.h"

#include <functional>
#include <string>
#include <vector>

namespace octa {

enum class VarType : u32 { Int, Float, String, Bool };
enum class VarFlags : u32 {
    None = 0,
    ReadOnly = 1u << 0,
    Persist = 1u << 1,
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

    // Override 栈：逐帧或临时覆盖；只改当前值，不参与 write_cfg；pop 恢复快照
    void push_overrides();
    bool pop_overrides();
    u32 override_depth() const { return static_cast<u32>(override_stack_.size()); }

    // 批量提交窗口：窗口内抑制 on_change，退出时每个变更键回调一次
    void set_batch_persist(bool enabled);
    bool batch_persist() const { return batch_persist_; }

    bool write_cfg(const char *path) const;
    bool exec_cfg(const char *path);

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
        std::string str_value;
        f64 num_value = 0.0;
        bool dirty = false;
    };

    Var *find(const char *name);
    const Var *find(const char *name) const;
    bool set_num(Var &v, f64 value);
    void notify_change(Var &v);

    std::vector<Var> vars_;
    std::vector<std::vector<std::pair<std::string, std::string>>> override_stack_;
    bool batch_persist_ = false;
};

}  // namespace octa
