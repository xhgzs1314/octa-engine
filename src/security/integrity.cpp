#include "security/integrity.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <numeric>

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

struct Region {
    u32 id = 0;
    const u8 *base = nullptr;
    std::size_t size = 0;
    u32 block_size = 64;
    u64 key = 0;
    std::vector<Digest> digests;
    std::vector<u32> order;
};

u32 enabled_dr_slots(u64 dr7)
{
    u32 count = 0;
    for (int i = 0; i < 4; ++i) {
        if (dr7 & (0x3ull << (2 * i))) ++count;  // L_i 或 G_i
    }
    return count;
}

// VEH 槽位无锁记录，避免在异常回调中引入锁/堆分配
constexpr int kMaxSentinels = 16;
struct SentinelSlot {
    std::atomic<u32> active{0};
    std::atomic<u32> guard_mode{1};
    std::atomic<u64> base{0};
    std::atomic<u64> size{0};
    std::atomic<u32> orig_protect{0};
    std::atomic<u32> code{0};
    std::atomic<u32> flags{0};
    std::atomic<u32> thread_id{0};
    std::atomic<u64> address{0};
    std::atomic<u64> rip{0};
    std::atomic<u32> seq{0};
    std::atomic<u32> hits{0};
};

SentinelSlot g_slots[kMaxSentinels];
std::atomic<u32> g_veh_refs{0};
std::atomic<std::uintptr_t> g_veh_cookie{0};

LONG CALLBACK sentinel_veh(PEXCEPTION_POINTERS info)
{
    if (!info || !info->ExceptionRecord) return EXCEPTION_CONTINUE_SEARCH;
    const EXCEPTION_RECORD *rec = info->ExceptionRecord;
    const u32 code = rec->ExceptionCode;
    if (code != STATUS_GUARD_PAGE_VIOLATION && code != STATUS_ACCESS_VIOLATION) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    const bool has_addr = rec->NumberParameters >= 2;
    const u64 addr = has_addr ? static_cast<u64>(rec->ExceptionInformation[1]) : 0;
    const bool is_write = has_addr && rec->ExceptionInformation[0] == 1;

    for (int i = 0; i < kMaxSentinels; ++i) {
        SentinelSlot &s = g_slots[i];
        if (!s.active.load(std::memory_order_acquire)) continue;
        const u64 base = s.base.load(std::memory_order_relaxed);
        const u64 size = s.size.load(std::memory_order_relaxed);
        if (addr < base || addr >= base + size) continue;

        // PAGE_GUARD 被触发后系统已自动清除 guard 位；此处只记录，不重设 guard，
        // 由 consume_hit/rearm 在异常返回后重新布防，避免同一指令死循环。
        const bool guard_mode = s.guard_mode.load(std::memory_order_relaxed) != 0;
        if (!guard_mode && is_write) {
            // 只读页被写入：临时放行本次写入并在下一次访问重新触发
            DWORD old_protect = 0;
            VirtualProtect(reinterpret_cast<void *>(base), static_cast<SIZE_T>(size),
                           PAGE_READWRITE | PAGE_GUARD, &old_protect);
            s.guard_mode.store(1, std::memory_order_release);
        }
        s.code.store(code, std::memory_order_relaxed);
        s.flags.store(is_write ? 1u : 0u, std::memory_order_relaxed);
        s.thread_id.store(static_cast<u32>(GetCurrentThreadId()), std::memory_order_relaxed);
        s.address.store(addr, std::memory_order_relaxed);
        s.rip.store(static_cast<u64>(reinterpret_cast<std::uintptr_t>(rec->ExceptionAddress)),
                    std::memory_order_relaxed);
        s.hits.fetch_add(1, std::memory_order_relaxed);
        s.seq.fetch_add(1, std::memory_order_release);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

bool query_debug_port()
{
    typedef long(NTAPI * NtQueryInformationProcessFn)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    const HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    if (!ntdll) return false;
    const FARPROC raw = GetProcAddress(ntdll, "NtQueryInformationProcess");
    if (!raw) return false;
    NtQueryInformationProcessFn fn = nullptr;
    static_assert(sizeof(raw) == sizeof(fn), "function pointer size mismatch");
    std::memcpy(&fn, &raw, sizeof(fn));
    // ProcessDebugPort = 7
    std::uintptr_t debug_port = 0;
    const long st = fn(GetCurrentProcess(), 7, &debug_port, sizeof(debug_port), nullptr);
    return st >= 0 && debug_port != 0;
}

bool read_thread_debug_regs(HANDLE thread, DebugProbeResult &out)
{
    alignas(16) CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (!GetThreadContext(thread, &ctx)) return false;
#ifdef _WIN64
    out.dr[0] = static_cast<u64>(ctx.Dr0);
    out.dr[1] = static_cast<u64>(ctx.Dr1);
    out.dr[2] = static_cast<u64>(ctx.Dr2);
    out.dr[3] = static_cast<u64>(ctx.Dr3);
    out.dr7 = static_cast<u64>(ctx.Dr7);
#else
    out.dr[0] = static_cast<u64>(ctx.Dr0);
    out.dr[1] = static_cast<u64>(ctx.Dr1);
    out.dr[2] = static_cast<u64>(ctx.Dr2);
    out.dr[3] = static_cast<u64>(ctx.Dr3);
    out.dr7 = static_cast<u64>(ctx.Dr7);
#endif
    return true;
}

DebugProbeResult base_probe()
{
    DebugProbeResult r;
    r.debugger_present = IsDebuggerPresent() != FALSE;
    BOOL remote = FALSE;
    r.remote_debugger = CheckRemoteDebuggerPresent(GetCurrentProcess(), &remote) && remote;
    r.debug_port = query_debug_port();
    return r;
}

void finalize_probe(DebugProbeResult &r)
{
    const u32 slots = enabled_dr_slots(r.dr7);
    const bool nonzero_dr = r.dr[0] || r.dr[1] || r.dr[2] || r.dr[3];
    r.active_slots = slots;
    r.hardware_breakpoints = slots > 0 || nonzero_dr;
}

}  // namespace

struct IntegrityGuard::Impl {
    std::vector<Region> regions;
    std::size_t cursor = 0;
};

IntegrityGuard::IntegrityGuard() : impl_(new Impl()) {}
IntegrityGuard::~IntegrityGuard() = default;

bool IntegrityGuard::add_region(u32 id, const void *base, std::size_t size, u32 block_size)
{
    if (!base || size == 0) return false;
    if (block_size < 8) block_size = 8;
    if (std::any_of(impl_->regions.begin(), impl_->regions.end(),
                    [id](const Region &r) { return r.id == id; })) {
        return false;
    }
    Region r;
    r.id = id;
    r.base = static_cast<const u8 *>(base);
    r.size = size;
    r.block_size = block_size;
    r.key = Entropy::mix();
    const std::size_t count = (size + block_size - 1) / block_size;
    r.digests.resize(count);
    r.order.resize(count);
    std::iota(r.order.begin(), r.order.end(), 0u);
    u64 seed = Entropy::mix();
    for (std::size_t i = count; i > 1; --i) {
        const std::size_t j = static_cast<std::size_t>(splitmix64(seed) % i);
        std::swap(r.order[i - 1], r.order[j]);
    }
    impl_->regions.push_back(std::move(r));
    return update_region_snapshot(id);
}

bool IntegrityGuard::update_region_snapshot(u32 id)
{
    auto it = std::find_if(impl_->regions.begin(), impl_->regions.end(),
                           [id](const Region &r) { return r.id == id; });
    if (it == impl_->regions.end()) return false;
    Region &r = *it;
    for (std::size_t b = 0; b < r.digests.size(); ++b) {
        const std::size_t off = b * r.block_size;
        const std::size_t len = std::min<std::size_t>(r.block_size, r.size - off);
        r.digests[b] = block_digest(r.base + off, len, static_cast<u32>(b), r.key);
    }
    return true;
}

bool IntegrityGuard::snapshot()
{
    if (impl_->regions.empty()) return false;
    for (const Region &r : impl_->regions) {
        if (!update_region_snapshot(r.id)) return false;
    }
    impl_->cursor = 0;
    return true;
}

bool IntegrityGuard::check_rolling(std::size_t max_blocks, TamperReport &out)
{
    out = TamperReport{};
    if (impl_->regions.empty()) return false;
    if (max_blocks == 0) max_blocks = 1;
    const std::size_t total = total_blocks();
    for (std::size_t step = 0; step < max_blocks; ++step) {
        const std::size_t linear = (impl_->cursor + step) % total;
        std::size_t acc = 0;
        for (const Region &r : impl_->regions) {
            if (linear >= acc && linear < acc + r.digests.size()) {
                const u32 b = r.order[linear - acc];
                const std::size_t off = static_cast<std::size_t>(b) * r.block_size;
                const std::size_t len = std::min<std::size_t>(r.block_size, r.size - off);
                const Digest actual = block_digest(r.base + off, len, b, r.key);
                ++out.checked_blocks;
                if (actual != r.digests[b]) {
                    out.tampered = true;
                    out.region_id = r.id;
                    out.block_index = b;
                    out.byte_offset = off;
                    out.expected = r.digests[b];
                    out.actual = actual;
                    impl_->cursor = (linear + 1) % total;
                    return true;
                }
                break;
            }
            acc += r.digests.size();
        }
    }
    impl_->cursor = (impl_->cursor + max_blocks) % total;
    return true;
}

bool IntegrityGuard::check_all(TamperReport &out) const
{
    out = TamperReport{};
    if (impl_->regions.empty()) return false;
    for (const Region &r : impl_->regions) {
        for (u32 b : r.order) {
            const std::size_t off = static_cast<std::size_t>(b) * r.block_size;
            const std::size_t len = std::min<std::size_t>(r.block_size, r.size - off);
            const Digest actual = block_digest(r.base + off, len, b, r.key);
            ++out.checked_blocks;
            if (actual != r.digests[b]) {
                out.tampered = true;
                out.region_id = r.id;
                out.block_index = b;
                out.byte_offset = off;
                out.expected = r.digests[b];
                out.actual = actual;
                return true;
            }
        }
    }
    return true;
}

std::size_t IntegrityGuard::region_count() const { return impl_->regions.size(); }

std::size_t IntegrityGuard::total_blocks() const
{
    std::size_t n = 0;
    for (const Region &r : impl_->regions) n += r.digests.size();
    return n;
}

void IntegrityGuard::clear()
{
    impl_->regions.clear();
    impl_->cursor = 0;
}

// ---------------------------------------------------------------------------
// PageSentinel
// ---------------------------------------------------------------------------

struct PageSentinel::Impl {
    int slot = -1;
    void *base = nullptr;
    std::size_t size = 0;
    u32 orig_protect = 0;
    u32 last_seq = 0;
};

PageSentinel::PageSentinel() : impl_(new Impl()) {}

PageSentinel::~PageSentinel()
{
    uninstall();
}

bool PageSentinel::install(void *addr, std::size_t size, bool guard_mode)
{
    uninstall();
    if (!addr || size == 0) return false;
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    const std::size_t page = static_cast<std::size_t>(si.dwPageSize);
    const u64 raw = reinterpret_cast<u64>(addr);
    const u64 aligned = raw & ~(static_cast<u64>(page) - 1);
    const std::size_t span = ((raw + size - aligned) + page - 1) & ~(static_cast<u64>(page) - 1);

    int slot = -1;
    for (int i = 0; i < kMaxSentinels; ++i) {
        u32 expected = 0;
        if (g_slots[i].active.compare_exchange_strong(expected, 1,
                                                      std::memory_order_acq_rel)) {
            slot = i;
            break;
        }
    }
    if (slot < 0) return false;

    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<void *>(aligned), &mbi, sizeof(mbi))) {
        g_slots[slot].active.store(0, std::memory_order_release);
        return false;
    }
    const DWORD orig = mbi.Protect;
    const DWORD target = guard_mode ? (orig | PAGE_GUARD) : PAGE_READONLY;
    DWORD old_protect = 0;
    if (!VirtualProtect(reinterpret_cast<void *>(aligned), span, target, &old_protect)) {
        g_slots[slot].active.store(0, std::memory_order_release);
        return false;
    }

    if (g_veh_refs.fetch_add(1, std::memory_order_acq_rel) == 0) {
        PVOID cookie = AddVectoredExceptionHandler(1, sentinel_veh);
        g_veh_cookie.store(reinterpret_cast<std::uintptr_t>(cookie), std::memory_order_release);
    }

    SentinelSlot &s = g_slots[slot];
    s.guard_mode.store(guard_mode ? 1u : 0u, std::memory_order_relaxed);
    s.base.store(aligned, std::memory_order_relaxed);
    s.size.store(span, std::memory_order_relaxed);
    s.orig_protect.store(orig, std::memory_order_relaxed);
    s.code.store(0, std::memory_order_relaxed);
    s.flags.store(0, std::memory_order_relaxed);
    s.thread_id.store(0, std::memory_order_relaxed);
    s.address.store(0, std::memory_order_relaxed);
    s.rip.store(0, std::memory_order_relaxed);
    s.seq.store(0, std::memory_order_relaxed);
    s.hits.store(0, std::memory_order_relaxed);
    s.active.store(1, std::memory_order_release);

    impl_->slot = slot;
    impl_->base = reinterpret_cast<void *>(aligned);
    impl_->size = span;
    impl_->orig_protect = orig;
    impl_->last_seq = 0;
    return true;
}

void PageSentinel::uninstall()
{
    if (impl_->slot < 0) return;
    SentinelSlot &s = g_slots[impl_->slot];
    const DWORD orig = static_cast<DWORD>(s.orig_protect.load(std::memory_order_relaxed));
    DWORD old_protect = 0;
    VirtualProtect(impl_->base, impl_->size, orig, &old_protect);
    s.active.store(0, std::memory_order_release);
    impl_->slot = -1;
    impl_->base = nullptr;
    impl_->size = 0;
    if (g_veh_refs.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        const std::uintptr_t cookie = g_veh_cookie.load(std::memory_order_acquire);
        if (cookie) RemoveVectoredExceptionHandler(reinterpret_cast<PVOID>(cookie));
        g_veh_cookie.store(0, std::memory_order_release);
    }
}

bool PageSentinel::installed() const { return impl_->slot >= 0; }
void *PageSentinel::base() const { return impl_->base; }
std::size_t PageSentinel::size() const { return impl_->size; }

bool PageSentinel::rearm()
{
    if (impl_->slot < 0) return false;
    SentinelSlot &s = g_slots[impl_->slot];
    const bool guard_mode = s.guard_mode.load(std::memory_order_relaxed) != 0;
    const DWORD target = guard_mode
                             ? (static_cast<DWORD>(impl_->orig_protect) | PAGE_GUARD)
                             : PAGE_READONLY;
    DWORD old_protect = 0;
    return VirtualProtect(impl_->base, impl_->size, target, &old_protect) != FALSE;
}

bool PageSentinel::consume_hit(GuardHit &out)
{
    out = GuardHit{};
    if (impl_->slot < 0) return false;
    SentinelSlot &s = g_slots[impl_->slot];
    const u32 seq = s.seq.load(std::memory_order_acquire);
    out.total_hits = s.hits.load(std::memory_order_relaxed);
    if (seq == impl_->last_seq) return false;
    impl_->last_seq = seq;
    out.hit = true;
    out.write_attempt = (s.flags.load(std::memory_order_relaxed) & 1u) != 0;
    out.code = s.code.load(std::memory_order_relaxed);
    out.thread_id = s.thread_id.load(std::memory_order_relaxed);
    out.address = s.address.load(std::memory_order_relaxed);
    out.rip = s.rip.load(std::memory_order_relaxed);
    rearm();
    return true;
}

u32 PageSentinel::hit_count() const
{
    if (impl_->slot < 0) return 0;
    return g_slots[impl_->slot].hits.load(std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------
// DebugRegisterProbe
// ---------------------------------------------------------------------------

bool DebugRegisterProbe::is_debugger_present()
{
    const DebugProbeResult r = base_probe();
    return r.debugger_present || r.remote_debugger || r.debug_port;
}

DebugProbeResult DebugRegisterProbe::scan_current_thread()
{
    DebugProbeResult r = base_probe();
    HANDLE self = GetCurrentThread();
    if (read_thread_debug_regs(self, r)) r.threads_scanned = 1;
    finalize_probe(r);
    return r;
}

DebugProbeResult DebugRegisterProbe::scan_process_threads()
{
    DebugProbeResult r = base_probe();
    const DWORD pid = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, pid);
    if (snap != INVALID_HANDLE_VALUE) {
        THREADENTRY32 te{};
        te.dwSize = sizeof(te);
        if (Thread32First(snap, &te)) {
            do {
                if (te.th32OwnerProcessID != pid) continue;
                HANDLE th = OpenThread(THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION,
                                       FALSE, te.th32ThreadID);
                if (!th) continue;
                if (read_thread_debug_regs(th, r)) ++r.threads_scanned;
                CloseHandle(th);
            } while (Thread32Next(snap, &te));
        }
        CloseHandle(snap);
    }
    if (r.threads_scanned == 0) {
        HANDLE self = GetCurrentThread();
        if (read_thread_debug_regs(self, r)) r.threads_scanned = 1;
    }
    finalize_probe(r);
    return r;
}

}  // namespace octa::security
