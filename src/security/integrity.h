#pragma once

#include "core/types.h"
#include "security/hash.h"

#include <cstddef>
#include <memory>
#include <vector>

namespace octa::security {

// 单次增量校验结果：精确定位到区域与块偏移
struct TamperReport {
    bool tampered = false;
    u32 region_id = 0;
    u32 block_index = 0;
    std::size_t byte_offset = 0;
    Digest expected = 0;
    Digest actual = 0;
    u32 checked_blocks = 0;
};

// 分块滚动哈希 + 打乱扫描表：对关键代码/数据区域做低开销完整性校验。
// 不修改被保护内存，也不自行处置；检测结果交由 SecurityMonitor 记录。
class IntegrityGuard {
public:
    IntegrityGuard();
    ~IntegrityGuard();
    IntegrityGuard(const IntegrityGuard &) = delete;
    IntegrityGuard &operator=(const IntegrityGuard &) = delete;

    bool add_region(u32 id, const void *base, std::size_t size, u32 block_size = 64);
    bool snapshot();
    bool check_rolling(std::size_t max_blocks, TamperReport &out);
    bool check_all(TamperReport &out) const;
    bool update_region_snapshot(u32 id);

    std::size_t region_count() const;
    std::size_t total_blocks() const;
    void clear();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// 页哨兵：PAGE_GUARD / PAGE_READONLY + VEH 捕获访问，记录触发指令地址与线程。
// 仅作用于开发者显式传入的可写数据页；RAII 恢复原保护属性并注销 VEH。
struct GuardHit {
    bool hit = false;
    bool write_attempt = false;
    u64 address = 0;
    u64 rip = 0;
    u32 thread_id = 0;
    u32 code = 0;
    u32 total_hits = 0;
};

class PageSentinel {
public:
    PageSentinel();
    ~PageSentinel();
    PageSentinel(const PageSentinel &) = delete;
    PageSentinel &operator=(const PageSentinel &) = delete;

    bool install(void *addr, std::size_t size, bool guard_mode = true);
    void uninstall();
    bool installed() const;
    void *base() const;
    std::size_t size() const;
    bool rearm();
    bool consume_hit(GuardHit &out);
    u32 hit_count() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// 用户态调试器与硬件断点探针（DR0-DR3 / DR7）
struct DebugProbeResult {
    bool debugger_present = false;
    bool remote_debugger = false;
    bool debug_port = false;
    bool hardware_breakpoints = false;
    u64 dr[4] = {0, 0, 0, 0};
    u64 dr7 = 0;
    u32 active_slots = 0;
    u32 threads_scanned = 0;
};

class DebugRegisterProbe {
public:
    static DebugProbeResult scan_current_thread();
    static DebugProbeResult scan_process_threads();
    static bool is_debugger_present();
};

}  // namespace octa::security
