#pragma once

#include "core/types.h"

#if defined(_WIN32)
#define OCTA_API extern "C" __declspec(dllexport)
#else
#define OCTA_API extern "C"
#endif

namespace octa::script {

// 引擎向 qot 暴露的 C ABI 服务（qot 侧用 ffi_load / ffi_sym / ffi_call_v 调用）
OCTA_API i32 octa_version();
OCTA_API void octa_log_info(const char *msg);

// qot 脚本宿主：加载 qotc --emit=cpp --dll 产出的模块并解析入口
class QotHost {
public:
    ~QotHost();

    bool load_module(const char *path);
    void unload_module();
    void *symbol(const char *name) const;
    bool loaded() const { return module_ != nullptr; }

    // 解析导出桥并调用 qot 导出桥执行脚本主块：qot_dll_init(0, nullptr) + qot_dll_run_main()
    bool run();

    // 模块闭包入口数量（qot_dll_clo_count）；未加载/缺导出返回 -1
    int closure_count() const;
    // 调用 qot 模块闭包入口（宿主 → qot 逐帧回调）；args 为数值参数，结果支持 number/i64 返回
    bool call_closure(u32 index, const double *args, u32 argc, double &result_out);

private:
    bool resolve_exports();

    using InitFn = void (*)(int, char **);
    using RunFn = void (*)();
    using CloCountFn = int (*)();
    using CallFn = void (*)(void *, void *, int, void *);
    using CloTableFn = void **(*);

    void *module_ = nullptr;
    InitFn init_ = nullptr;
    RunFn run_main_ = nullptr;
    CloCountFn clo_count_ = nullptr;
    CallFn call_ = nullptr;
    CloTableFn clo_table_ = nullptr;
};

}  // namespace octa::script
