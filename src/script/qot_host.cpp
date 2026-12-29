#include "script/qot_host.h"

#include "core/log.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace octa::script {

namespace {

// 与 qot AOT 运行时 ABI 一致的值布局（V16: type byte + 7 pad + 8-byte payload）
struct QotV16 {
    u8 type;
    u8 pad[7];
    union {
        double d;
        i64 i;
        void *p;
    } u;
};
static_assert(sizeof(QotV16) == 16, "QotV16 layout must match qot runtime V16");

// qot QClosure: int32 fn + QEnv *env
struct QotClosure {
    i32 fn;
    i32 pad;
    void *env;
};
static_assert(sizeof(QotClosure) == 16, "QotClosure layout must match qot runtime");

constexpr u8 kQotTypeNull = 1;
constexpr u8 kQotTypeNum = 3;
constexpr u8 kQotTypeClosure = 7;
constexpr u8 kQotTypeInt = 11;

}  // namespace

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
    init_ = nullptr;
    run_main_ = nullptr;
    clo_count_ = nullptr;
    call_ = nullptr;
    clo_table_ = nullptr;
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

bool QotHost::resolve_exports()
{
    if (!module_) {
        octa::log(LogLevel::Error, "QotHost: no qot module loaded");
        return false;
    }
    if (!init_) {
        init_ = reinterpret_cast<InitFn>(symbol("qot_dll_init"));
        run_main_ = reinterpret_cast<RunFn>(symbol("qot_dll_run_main"));
        clo_count_ = reinterpret_cast<CloCountFn>(symbol("qot_dll_clo_count"));
        call_ = reinterpret_cast<CallFn>(symbol("qot_dll_call"));
        clo_table_ = reinterpret_cast<CloTableFn>(symbol("qot_dll_clo_table"));
    }
    if (!init_ || !run_main_) {
        octa::log(LogLevel::Error,
            "QotHost: module missing exports qot_dll_init / qot_dll_run_main");
        return false;
    }
    if (!clo_count_ || !call_ || !clo_table_) {
        octa::log(LogLevel::Error,
            "QotHost: module missing exports qot_dll_clo_count / qot_dll_call / qot_dll_clo_table");
        return false;
    }
    return true;
}

bool QotHost::run()
{
    if (!resolve_exports()) return false;
    init_(0, nullptr);
    run_main_();
    return true;
}

int QotHost::closure_count() const
{
    if (!module_ || !clo_count_) return -1;
    return clo_count_();
}

bool QotHost::call_closure(u32 index, const double *args, u32 argc, double &result_out)
{
    if (!resolve_exports()) return false;
    const int count = clo_count_();
    if (count <= 0 || static_cast<u32>(count) <= index) {
        octa::log(LogLevel::Error, "QotHost::call_closure: closure index %u out of range (count=%d)",
            static_cast<unsigned>(index), count);
        return false;
    }
    if (argc > 8 || (argc > 0 && !args)) {
        octa::log(LogLevel::Error, "QotHost::call_closure: invalid args (argc=%u)",
            static_cast<unsigned>(argc));
        return false;
    }
    QotClosure closure{static_cast<i32>(index), 0, nullptr};
    QotV16 closure_value{};
    closure_value.type = kQotTypeClosure;
    closure_value.u.p = &closure;

    QotV16 argv[8] = {};
    for (u32 i = 0; i < argc; ++i) {
        argv[i].type = kQotTypeNum;
        argv[i].u.d = args[i];
    }
    QotV16 ret{};
    ret.type = kQotTypeNull;
    call_(&closure_value, argv, static_cast<int>(argc), &ret);

    if (ret.type == kQotTypeNum) {
        result_out = ret.u.d;
        return true;
    }
    if (ret.type == kQotTypeInt) {
        result_out = static_cast<double>(ret.u.i);
        return true;
    }
    octa::log(LogLevel::Error,
        "QotHost::call_closure: closure returned unsupported type tag %u (expected number)",
        static_cast<unsigned>(ret.type));
    return false;
}

}  // namespace octa::script
