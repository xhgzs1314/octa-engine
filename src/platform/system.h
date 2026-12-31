#pragma once

#include "core/types.h"

#include <string>

namespace octa::platform {

struct CpuInfo {
    std::string brand;
    u32 logical_cores = 0;
    u32 physical_cores = 0;
    bool sse2 = false;
    bool ssse3 = false;
    bool sse41 = false;
    bool sse42 = false;
    bool avx = false;
    bool avx2 = false;
};

struct SystemInfo {
    std::string os_name;
    u32 os_major = 0;
    u32 os_minor = 0;
    u32 os_build = 0;
    u64 physical_memory_bytes = 0;
    CpuInfo cpu;
};

SystemInfo query_system_info();
const SystemInfo &system_info();

// 单调高精度计时原语；无全局可变状态
class SteadyClock {
public:
    SteadyClock();
    u64 now_ns() const;
    u64 now_us() const { return now_ns() / 1000ull; }
    f64 now_sec() const { return static_cast<f64>(now_ns()) * 1e-9; }
    u64 elapsed_ns(u64 start) const;
    f64 elapsed_sec(u64 start) const { return static_cast<f64>(elapsed_ns(start)) * 1e-9; }

private:
    f64 ticks_per_sec_ = 1e9;
    bool use_qpc_ = false;
};

}  // namespace octa::platform
