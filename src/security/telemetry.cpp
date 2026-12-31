#include "security/telemetry.h"
#include "security/integrity.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <mutex>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>

namespace octa::security {

namespace {

u32 event_weight(Severity s)
{
    switch (s) {
        case Severity::Info: return 2;
        case Severity::Warn: return 8;
        case Severity::High: return 22;
        case Severity::Critical: return 45;
    }
    return 2;
}

u64 now_ms()
{
    return static_cast<u64>(
        std::chrono::steady_clock::now().time_since_epoch().count() / 1000000);
}

std::string to_lower(const char *s)
{
    std::string out;
    if (!s) return out;
    for (; *s; ++s) {
        const unsigned char c = static_cast<unsigned char>(*s);
        out.push_back(static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c));
    }
    return out;
}

std::string to_lower(const wchar_t *s)
{
    std::string out;
    if (!s) return out;
    for (; *s; ++s) {
        const unsigned int c = static_cast<unsigned int>(*s);
        if (c >= 128) {
            out.push_back('?');
            continue;
        }
        out.push_back(static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c));
    }
    return out;
}

bool contains_any(const std::string &haystack, const char *const *needles)
{
    for (int i = 0; needles[i]; ++i) {
        if (haystack.find(needles[i]) != std::string::npos) return true;
    }
    return false;
}

struct RawScan {
    EnvironmentReport report;
    std::vector<std::string> modules;  // 小写模块名 + 路径
    std::vector<std::string> windows;  // 原始 "class|title"
    std::vector<std::string> windows_lower;
};

struct Baseline {
    u32 rwx_pages = 0;
    std::vector<std::string> modules;
    std::vector<std::string> windows;
    bool valid = false;
};

std::mutex &env_mutex()
{
    static std::mutex m;
    return m;
}

HeuristicPolicy &env_policy()
{
    static HeuristicPolicy p;
    return p;
}

Baseline &env_baseline()
{
    static Baseline b;
    return b;
}

BOOL CALLBACK enum_window_cb(HWND hwnd, LPARAM lparam)
{
    RawScan *raw = reinterpret_cast<RawScan *>(lparam);
    if (!raw || !IsWindow(hwnd)) return TRUE;
    char cls[128] = {};
    char title[256] = {};
    GetClassNameA(hwnd, cls, sizeof(cls));
    GetWindowTextA(hwnd, title, sizeof(title));
    if (raw->windows.size() < 256) {
        raw->windows.push_back(std::string(cls) + "|" + title);
        raw->windows_lower.push_back(to_lower(cls) + "|" + to_lower(title));
    }
    return TRUE;
}

RawScan scan_raw()
{
    RawScan raw;
    EnvironmentReport &r = raw.report;
    const DebugProbeResult dbg = DebugRegisterProbe::scan_process_threads();
    r.debugger_present = dbg.debugger_present || dbg.remote_debugger || dbg.debug_port;
    r.hardware_breakpoints = dbg.hardware_breakpoints;
    r.active_debug_slots = dbg.active_slots;

    const DWORD pid = GetCurrentProcessId();
    HANDLE mod_snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (mod_snap != INVALID_HANDLE_VALUE) {
        MODULEENTRY32W me{};
        me.dwSize = sizeof(me);
        if (Module32FirstW(mod_snap, &me)) {
            do {
                ++r.scanned_modules;
                raw.modules.push_back(to_lower(me.szModule) + "|" + to_lower(me.szExePath));
            } while (Module32NextW(mod_snap, &me));
        }
        CloseHandle(mod_snap);
    }

    EnumWindows(enum_window_cb, reinterpret_cast<LPARAM>(&raw));

    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    const u8 *addr = static_cast<const u8 *>(si.lpMinimumApplicationAddress);
    const u8 *limit = static_cast<const u8 *>(si.lpMaximumApplicationAddress);
    constexpr u32 kMaxRegions = 4096;
    while (addr < limit && r.scanned_pages < kMaxRegions) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(addr, &mbi, sizeof(mbi))) break;
        ++r.scanned_pages;
        const std::size_t region = mbi.RegionSize ? mbi.RegionSize : 4096;
        if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE &&
            mbi.Protect == PAGE_EXECUTE_READWRITE) {
            ++r.executable_private_pages;
        }
        const u8 *next = static_cast<const u8 *>(mbi.BaseAddress) + region;
        if (next <= addr) break;
        addr = next;
    }
    return raw;
}

}  // namespace

struct SecurityMonitor::Impl {
    mutable std::mutex mutex;
    std::vector<SecurityEvent> log;
    u32 score = 100;
    u32 flags_mask = 0;
    u32 counts[32] = {};
};

SecurityMonitor::SecurityMonitor() : impl_(new Impl()) {}
SecurityMonitor::~SecurityMonitor() = default;

bool SecurityMonitor::report(EventKind kind, Severity severity, const char *tag, u64 address,
                             u64 detail)
{
    const u32 bit = static_cast<u32>(kind);
    if (bit == 0 || (bit & (bit - 1)) != 0) return false;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    SecurityEvent ev;
    ev.kind = kind;
    ev.severity = severity;
    ev.timestamp_ms = now_ms();
    ev.address = address;
    ev.detail = detail;
    ev.weight = event_weight(severity);
    ev.tag = tag ? tag : "";
    if (impl_->log.size() < 512) impl_->log.push_back(ev);
    else impl_->log[impl_->log.size() - 1] = ev;
    impl_->flags_mask |= bit;
    for (unsigned i = 0; i < 32; ++i) {
        if (bit & (1u << i)) { impl_->counts[i]++; break; }
    }
    const int new_score = static_cast<int>(impl_->score) - static_cast<int>(ev.weight);
    impl_->score = new_score > 0 ? static_cast<u32>(new_score) : 0;
    return true;
}

std::size_t SecurityMonitor::event_count() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->log.size();
}

std::vector<SecurityEvent> SecurityMonitor::events(std::size_t max_count) const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const std::size_t n = std::min(max_count, impl_->log.size());
    std::vector<SecurityEvent> out;
    out.reserve(n);
    for (std::size_t i = impl_->log.size() - n; i < impl_->log.size(); ++i) {
        out.push_back(impl_->log[i]);
    }
    return out;
}

u32 SecurityMonitor::count_of(EventKind kind) const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const u32 bit = static_cast<u32>(kind);
    for (unsigned i = 0; i < 32; ++i) {
        if (bit & (1u << i)) return impl_->counts[i];
    }
    return 0;
}

u32 SecurityMonitor::flags() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->flags_mask;
}

u32 SecurityMonitor::trust_score() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->score;
}

PolicyHint SecurityMonitor::policy() const
{
    const u32 score = trust_score();
    const u32 fl = flags();
    if (score == 0 || (fl & (static_cast<u32>(EventKind::DebuggerAttached) |
                             static_cast<u32>(EventKind::GuardPageHit)))) {
        return PolicyHint::Terminate;
    }
    if (score <= 45) return PolicyHint::Alert;
    if (score <= 75) return PolicyHint::Throttle;
    return PolicyHint::SilentMark;
}

void SecurityMonitor::reset()
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->log.clear();
    impl_->score = 100;
    impl_->flags_mask = 0;
    for (u32 &c : impl_->counts) c = 0;
}

// ---------------------------------------------------------------------------
// TimingProbe
// ---------------------------------------------------------------------------

double TimingProbe::now_micros()
{
    LARGE_INTEGER freq{}, counter{};
    if (QueryPerformanceFrequency(&freq) && QueryPerformanceCounter(&counter) &&
        freq.QuadPart > 0) {
        return static_cast<double>(counter.QuadPart) * 1000000.0 /
               static_cast<double>(freq.QuadPart);
    }
    return static_cast<double>(
        std::chrono::steady_clock::now().time_since_epoch().count()) / 1000.0;
}

void TimingProbe::push(double micros)
{
    samples_.push_back(micros);
    if (samples_.size() > 256) samples_.erase(samples_.begin());
}

bool TimingProbe::anomalous(double &median, double &mad) const
{
    median = 0.0;
    mad = 0.0;
    if (samples_.size() < 8) return false;
    std::vector<double> sorted(samples_.begin(), samples_.end());
    std::sort(sorted.begin(), sorted.end());
    const std::size_t n = sorted.size();
    median = (n & 1) ? sorted[n / 2] : (sorted[n / 2 - 1] + sorted[n / 2]) * 0.5;
    std::vector<double> dev;
    dev.reserve(n);
    for (double x : sorted) dev.push_back(std::fabs(x - median));
    std::sort(dev.begin(), dev.end());
    mad = (n & 1) ? dev[n / 2] : (dev[n / 2 - 1] + dev[n / 2]) * 0.5;
    const double threshold = median + std::max({6.0 * mad, median * 0.5, 50.0});
    return samples_.back() > threshold;
}

std::size_t TimingProbe::sample_count() const { return samples_.size(); }
void TimingProbe::reset() { samples_.clear(); }

// ---------------------------------------------------------------------------
// EnvironmentProbe：白名单 + 基线差值 + 多维加权置信度
// ---------------------------------------------------------------------------

namespace {

bool contains_exact(const std::vector<std::string> &list, const std::string &value)
{
    return std::find(list.begin(), list.end(), value) != list.end();
}

}  // namespace

u32 EnvironmentProbe::process_id() { return static_cast<u32>(GetCurrentProcessId()); }

void EnvironmentProbe::set_policy(const HeuristicPolicy &p)
{
    std::lock_guard<std::mutex> lock(env_mutex());
    env_policy() = p;
}

const HeuristicPolicy &EnvironmentProbe::policy() { return env_policy(); }

void EnvironmentProbe::capture_baseline()
{
    std::lock_guard<std::mutex> lock(env_mutex());
    const RawScan raw = scan_raw();
    Baseline &b = env_baseline();
    b.rwx_pages = raw.report.executable_private_pages;
    b.modules = raw.modules;
    b.windows = raw.windows_lower;
    b.valid = true;
}

bool EnvironmentProbe::has_baseline()
{
    std::lock_guard<std::mutex> lock(env_mutex());
    return env_baseline().valid;
}

bool EnvironmentProbe::is_whitelisted(const std::string &text,
                                      const std::vector<std::string> &list)
{
    if (text.empty()) return false;
    const std::string low = to_lower(text.c_str());
    for (const std::string &entry : list) {
        if (entry.empty()) continue;
        if (low.find(to_lower(entry.c_str())) != std::string::npos) return true;
    }
    return false;
}

u32 EnvironmentProbe::evaluate_score(const HeuristicPolicy &pol, bool debugger,
                                     bool hardware_bp, u32 sus_mod, u32 sus_win, u32 new_rwx)
{
    u32 score = 0;
    if (debugger) score += pol.debugger_weight;
    if (hardware_bp) score += pol.dr_weight;
    score += std::min<u32>(sus_mod, 3) * pol.module_weight;
    score += std::min<u32>(sus_win, 3) * pol.window_weight;
    if (new_rwx > 0) score += pol.rwx_weight;
    return score;
}

Assessment EnvironmentProbe::classify(const HeuristicPolicy &pol, u32 score)
{
    if (score >= pol.high_threshold) return Assessment::HighConfidence;
    if (score >= pol.score_threshold) return Assessment::Suspicious;
    if (score > 0) return Assessment::Observation;
    return Assessment::Clean;
}

EnvironmentReport EnvironmentProbe::scan()
{
    HeuristicPolicy pol;
    Baseline base;
    {
        std::lock_guard<std::mutex> lock(env_mutex());
        pol = env_policy();
        base = env_baseline();
    }

    RawScan raw = scan_raw();
    EnvironmentReport &r = raw.report;
    static const char *const kModuleMarks[] = {
        "vehdebug", "cheatengine", "dbk64", "x64dbg", "ollydbg", "frida",
        "detours", nullptr
    };
    static const char *const kWindowMarks[] = {
        "tcebody", "tmemorybrowser", "taddresslist", "ce_mainwindow",
        "cheat engine", "x64dbg", "ollydbg", "ida", nullptr
    };

    for (const std::string &m : raw.modules) {
        if (!contains_any(m, kModuleMarks)) continue;
        if (is_whitelisted(m, pol.whitelist_modules) ||
            (base.valid && contains_exact(base.modules, m))) {
            ++r.whitelisted_hits;
            continue;
        }
        ++r.suspicious_modules;
        if (r.findings.size() < 24) {
            const std::size_t sep = m.find('|');
            r.findings.push_back("module:" + (sep == std::string::npos ? m : m.substr(0, sep)));
        }
    }

    for (std::size_t i = 0; i < raw.windows_lower.size(); ++i) {
        const std::string &w = raw.windows_lower[i];
        if (!contains_any(w, kWindowMarks)) continue;
        if (is_whitelisted(w, pol.whitelist_windows) ||
            (base.valid && contains_exact(base.windows, w))) {
            ++r.whitelisted_hits;
            continue;
        }
        ++r.suspicious_windows;
        if (r.findings.size() < 24) r.findings.push_back("window:" + raw.windows[i]);
    }

    r.baseline_rwx_pages = base.valid ? base.rwx_pages : 0;
    r.new_rwx_pages = base.valid
                          ? (r.executable_private_pages > base.rwx_pages
                                 ? r.executable_private_pages - base.rwx_pages : 0u)
                          : r.executable_private_pages;
    if (r.debugger_present) r.findings.push_back("debugger: present");
    if (r.hardware_breakpoints) r.findings.push_back("debug-registers: active");
    if (r.new_rwx_pages > 0) {
        r.findings.push_back("rwx_delta:" + std::to_string(r.new_rwx_pages));
    }

    r.assessment_score = evaluate_score(pol, r.debugger_present, r.hardware_breakpoints,
                                        r.suspicious_modules, r.suspicious_windows,
                                        r.new_rwx_pages);
    r.assessment = classify(pol, r.assessment_score);
    return r;
}

}  // namespace octa::security
