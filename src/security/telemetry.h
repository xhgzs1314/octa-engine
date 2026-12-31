#pragma once

#include "core/types.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace octa::security {

enum class EventKind : u32 {
    IntegrityMismatch = 1u << 0,
    GuardPageHit = 1u << 1,
    HardwareBreakpoint = 1u << 2,
    DebuggerAttached = 1u << 3,
    SuspiciousModule = 1u << 4,
    SuspiciousWindow = 1u << 5,
    DecoyTouched = 1u << 6,
    SealedTamper = 1u << 7,
    ShadowStackMismatch = 1u << 8,
    TimingAnomaly = 1u << 9,
    ExecutablePrivatePage = 1u << 10,
};

enum class Severity : u32 { Info = 0, Warn = 1, High = 2, Critical = 3 };

// 处置建议：本模块只给原语与策略提示，绝不自行终止进程或踢出玩家
enum class PolicyHint : u32 { SilentMark = 0, Throttle = 1, Alert = 2, Terminate = 3 };

struct SecurityEvent {
    EventKind kind = EventKind::IntegrityMismatch;
    Severity severity = Severity::Info;
    u64 timestamp_ms = 0;
    u64 address = 0;
    u64 detail = 0;
    u32 weight = 0;
    const char *tag = "";
};

class SecurityMonitor {
public:
    SecurityMonitor();
    ~SecurityMonitor();
    SecurityMonitor(const SecurityMonitor &) = delete;
    SecurityMonitor &operator=(const SecurityMonitor &) = delete;

    bool report(EventKind kind, Severity severity, const char *tag, u64 address = 0,
                u64 detail = 0);
    std::size_t event_count() const;
    std::vector<SecurityEvent> events(std::size_t max_count = 64) const;
    u32 count_of(EventKind kind) const;
    u32 flags() const;
    u32 trust_score() const;  // 100 起，按事件权重扣减至 0
    PolicyHint policy() const;
    void reset();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// 稳健时序异常探针：中位数 + MAD（平均绝对偏差），捕捉单步/断点造成的耗时尖峰
class TimingProbe {
public:
    void push(double micros);
    bool anomalous(double &median, double &mad) const;
    std::size_t sample_count() const;
    void reset();
    static double now_micros();

private:
    std::vector<double> samples_;
};

enum class Assessment : u32 { Clean = 0, Observation = 1, Suspicious = 2, HighConfidence = 3 };

// 启发式策略：白名单排除已知可信目标，基线排除进程固有对象，加权阈值避免单特征误报
struct HeuristicPolicy {
    std::vector<std::string> whitelist_modules;
    std::vector<std::string> whitelist_windows;
    u32 score_threshold = 60;
    u32 high_threshold = 100;
    u32 module_weight = 25;
    u32 window_weight = 20;
    u32 debugger_weight = 50;
    u32 dr_weight = 45;
    u32 rwx_weight = 25;
};

struct EnvironmentReport {
    bool debugger_present = false;
    bool hardware_breakpoints = false;
    u32 active_debug_slots = 0;
    u32 suspicious_modules = 0;
    u32 suspicious_windows = 0;
    u32 executable_private_pages = 0;
    u32 baseline_rwx_pages = 0;
    u32 new_rwx_pages = 0;
    u32 whitelisted_hits = 0;
    u32 scanned_modules = 0;
    u32 scanned_pages = 0;
    u32 assessment_score = 0;
    Assessment assessment = Assessment::Clean;
    std::vector<std::string> findings;
};

// 只读用户态环境探针：白名单 + 基线快照差值 + 多维加权置信度分级
class EnvironmentProbe {
public:
    static void set_policy(const HeuristicPolicy &policy);
    static const HeuristicPolicy &policy();
    static void capture_baseline();
    static bool has_baseline();
    static EnvironmentReport scan();
    static u32 process_id();

    // 纯函数，便于对评分/白名单/分级逻辑做独立测试
    static bool is_whitelisted(const std::string &text,
                               const std::vector<std::string> &list);
    static u32 evaluate_score(const HeuristicPolicy &pol, bool debugger, bool hardware_bp,
                              u32 suspicious_modules, u32 suspicious_windows, u32 new_rwx);
    static Assessment classify(const HeuristicPolicy &pol, u32 score);
};

}  // namespace octa::security
