#include "script/qot_host.h"

#include "core/log.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace octa::script {

OCTA_API i32 octa_version()
{
    return 1;
}

OCTA_API void octa_log_info(const char *msg)
{
    octa::log(LogLevel::Info, "[qot] %s", msg ? msg : "(null)");
}

QotHost::~QotHost()
{
    unload_module();
}

bool QotHost::load_module(const char *path)
{
    unload_module();
#if defined(_WIN32)
    module_ = static_cast<void *>(LoadLibraryA(path));
#else
    module_ = dlopen(path, RTLD_NOW);
#endif
    if (!module_) {
        octa::log(LogLevel::Error, "failed to load qot module: %s", path ? path : "(null)");
        return false;
    }
    octa::log(LogLevel::Info, "loaded qot module: %s", path);
    return true;
}

void QotHost::unload_module()
{
    if (!module_) return;
#if defined(_WIN32)
    FreeLibrary(static_cast<HMODULE>(module_));
#else
    dlclose(module_);
#endif
    module_ = nullptr;
}

void *QotHost::symbol(const char *name) const
{
    if (!module_ || !name) return nullptr;
#if defined(_WIN32)
    return reinterpret_cast<void *>(GetProcAddress(static_cast<HMODULE>(module_), name));
#else
    return dlsym(module_, name);
#endif
}

bool QotHost::run()
{
    if (!module_) {
        octa::log(LogLevel::Error, "QotHost::run: no qot module loaded");
        return false;
    }
    using InitFn = void (*)(int, char **);
    using RunFn = void (*)();
    auto init = reinterpret_cast<InitFn>(symbol("qot_dll_init"));
    auto run_main = reinterpret_cast<RunFn>(symbol("qot_dll_run_main"));
    if (!init || !run_main) {
        octa::log(LogLevel::Error,
            "QotHost::run: module missing exports qot_dll_init / qot_dll_run_main");
        return false;
    }
    init(0, nullptr);
    run_main();
    return true;
}

}  // namespace octa::script
