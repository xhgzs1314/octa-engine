#include "platform/system.h"

#include <chrono>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winnt.h>
#endif
#if defined(_MSC_VER)
#include <intrin.h>
#endif

namespace octa::platform {

namespace {

void cpuid(u32 leaf, u32 subleaf, u32 regs[4])
{
    regs[0] = regs[1] = regs[2] = regs[3] = 0;
#if defined(_MSC_VER) || defined(__INTEL_COMPILER)
    int r[4] = {};
    __cpuidex(r, static_cast<int>(leaf), static_cast<int>(subleaf));
    for (int i = 0; i < 4; ++i) regs[i] = static_cast<u32>(r[i]);
#elif defined(__i386__) || defined(__x86_64__)
    __asm__ __volatile__("cpuid"
                         : "=a"(regs[0]), "=b"(regs[1]), "=c"(regs[2]), "=d"(regs[3])
                         : "a"(leaf), "c"(subleaf));
#else
    (void)leaf;
    (void)subleaf;
#endif
}

std::string cpu_brand_string()
{
    u32 regs[4] = {};
    std::string brand;
    for (u32 leaf = 0x80000002u; leaf <= 0x80000004u; ++leaf) {
        cpuid(leaf, 0, regs);
        char chunk[17] = {};
        std::memcpy(chunk, regs, 16);
        brand += chunk;
    }
    while (!brand.empty() && (brand.back() == ' ' || brand.back() == '\0')) brand.pop_back();
    return brand;
}

CpuInfo query_cpu()
{
    CpuInfo info;
    u32 regs[4] = {};
    cpuid(0, 0, regs);
    u32 max_leaf = regs[0];
    if (max_leaf >= 1) {
        cpuid(1, 0, regs);
        info.logical_cores = (regs[1] >> 16) & 0xFFu;
        info.sse2 = (regs[3] & (1u << 26)) != 0;
        info.ssse3 = (regs[2] & (1u << 9)) != 0;
        info.sse41 = (regs[2] & (1u << 19)) != 0;
        info.sse42 = (regs[2] & (1u << 20)) != 0;
        info.avx = (regs[2] & (1u << 28)) != 0;
        bool osxsave = (regs[2] & (1u << 27)) != 0;
        if (osxsave && max_leaf >= 7) {
            u32 xcr0 = 0;
#if defined(_MSC_VER)
            xcr0 = static_cast<u32>(_xgetbv(0));
#elif defined(__i386__) || defined(__x86_64__)
            __asm__ __volatile__("xgetbv" : "=a"(xcr0) : "c"(0));
#endif
            if ((xcr0 & 6u) == 6u) {
                u32 r7[4] = {};
                cpuid(7, 0, r7);
                info.avx2 = (r7[1] & (1u << 5)) != 0;
            }
        }
    }
    if (max_leaf >= 4) {
        u32 r4[4] = {};
        cpuid(4, 0, r4);
        u32 cores_per_pkg = ((r4[1] >> 26) & 0x3Fu) + 1u;
        if (cores_per_pkg > 0 && info.logical_cores >= cores_per_pkg)
            info.physical_cores = info.logical_cores / cores_per_pkg;
    }
    u32 ext[4] = {};
    cpuid(0x80000000u, 0, ext);
    if (ext[0] >= 0x80000008u) {
        u32 r8[4] = {};
        cpuid(0x80000008u, 0, r8);
        u32 cores = (r8[1] & 0xFFu) + 1u;
        if (cores > 0) info.physical_cores = cores;
    }
    if (info.physical_cores == 0) info.physical_cores = info.logical_cores;
    if (ext[0] >= 0x80000004u) info.brand = cpu_brand_string();
    return info;
}

}  // namespace

SystemInfo query_system_info()
{
    SystemInfo info;
    info.cpu = query_cpu();
#ifdef _WIN32
    MEMORYSTATUSEX mem{};
    mem.dwLength = sizeof(mem);
    if (GlobalMemoryStatusEx(&mem)) info.physical_memory_bytes = mem.ullTotalPhys;
    if (info.cpu.logical_cores == 0) {
        SYSTEM_INFO sys{};
        GetSystemInfo(&sys);
        info.cpu.logical_cores = sys.dwNumberOfProcessors;
    }
    if (info.cpu.physical_cores == 0) info.cpu.physical_cores = info.cpu.logical_cores;

    using RtlGetVersionFn = LONG(WINAPI *)(PRTL_OSVERSIONINFOW);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    RTL_OSVERSIONINFOW ov{};
    ov.dwOSVersionInfoSize = sizeof(ov);
    if (ntdll) {
        auto fn = reinterpret_cast<RtlGetVersionFn>(reinterpret_cast<void *>(GetProcAddress(ntdll, "RtlGetVersion")));
        if (fn && fn(&ov) == 0) {
            info.os_major = ov.dwMajorVersion;
            info.os_minor = ov.dwMinorVersion;
            info.os_build = ov.dwBuildNumber;
        }
    }
    if (info.os_major == 0) {
        OSVERSIONINFOEXW ex{};
        ex.dwOSVersionInfoSize = sizeof(ex);
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
        if (GetVersionExW(reinterpret_cast<OSVERSIONINFOW *>(&ex))) {
            info.os_major = ex.dwMajorVersion;
            info.os_minor = ex.dwMinorVersion;
            info.os_build = ex.dwBuildNumber;
        }
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
    }
    info.os_name = "Windows";
#else
    info.os_name = "POSIX";
    info.cpu.logical_cores = info.cpu.logical_cores ? info.cpu.logical_cores : 1;
    info.cpu.physical_cores = info.cpu.physical_cores ? info.cpu.physical_cores : 1;
#endif
    return info;
}

const SystemInfo &system_info()
{
    static const SystemInfo cached = query_system_info();
    return cached;
}

SteadyClock::SteadyClock()
{
#ifdef _WIN32
    LARGE_INTEGER freq{};
    if (QueryPerformanceFrequency(&freq) && freq.QuadPart > 0) {
        ticks_per_sec_ = static_cast<f64>(freq.QuadPart);
        use_qpc_ = true;
    }
#endif
}

u64 SteadyClock::now_ns() const
{
#ifdef _WIN32
    if (use_qpc_) {
        LARGE_INTEGER ticks{};
        if (QueryPerformanceCounter(&ticks))
            return static_cast<u64>(static_cast<f64>(ticks.QuadPart) / ticks_per_sec_ * 1e9);
    }
#endif
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

u64 SteadyClock::elapsed_ns(u64 start) const
{
    u64 now = now_ns();
    return now >= start ? now - start : 0;
}

}  // namespace octa::platform
