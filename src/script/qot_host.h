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

    // 调用 qot 导出桥执行脚本主块：qot_dll_init(0, nullptr) + qot_dll_run_main()
    bool run();

private:
    void *module_ = nullptr;
};

}  // namespace octa::script
