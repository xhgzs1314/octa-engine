#pragma once

#include "core/types.h"

#include <cstddef>
#include <cstdint>

#if defined(__GNUC__)
#define OCTA_NO_INSTR __attribute__((no_instrument_function))
#else
#define OCTA_NO_INSTR
#endif

namespace octa::security {

// 软件近似 Intel CET 影子栈：线程局部影子栈 + 站点 cookie + 栈锚点 + 深度校验。
// 用于发现返回地址/栈展开异常；不能替代硬件 CET 或编译期插桩。
class ShadowCall {
public:
    struct Frame {
        u64 site_cookie = 0;
        u64 stack_anchor = 0;
        u32 depth = 0;
        u32 guard = 0;
    };

    static constexpr std::size_t kMaxDepth = 64;

    static u64 make_cookie(const void *site);
    static void enter(u64 site_cookie, const void *stack_anchor);
    static bool leave(u64 site_cookie, const void *stack_anchor);
    static bool verify_top(u64 site_cookie, const void *stack_anchor);
    static std::size_t depth();
    static u32 mismatch_count();
    static void reset();

private:
    static Frame *frames();
    static std::size_t &cursor();
    static u32 &mismatches();
};

class ShadowCallGuard {
public:
    explicit ShadowCallGuard(u64 site_cookie);
    ~ShadowCallGuard();
    ShadowCallGuard(const ShadowCallGuard &) = delete;
    ShadowCallGuard &operator=(const ShadowCallGuard &) = delete;

    bool valid() const { return valid_; }
    u64 cookie() const { return cookie_; }

private:
    u64 cookie_ = 0;
    const void *anchor_ = nullptr;
    bool valid_ = false;
};

// 编译期自动插桩（-finstrument-functions）的独立线程局部影子栈状态。
// 开发者无需在源码中写 OCTA_SHADOW_CALL()：给目标 TU 加 -finstrument-functions
// （或整体构建 OCTA_SHADOW_AUTO=1）即可由 __cyg_profile_func_enter/exit 自动覆盖。
class AutoShadow {
public:
    static constexpr std::size_t kMaxDepth = 128;

    OCTA_NO_INSTR static std::size_t depth();
    OCTA_NO_INSTR static u32 calls();
    OCTA_NO_INSTR static u32 mismatch_count();
    OCTA_NO_INSTR static void reset();
};

// 基于运行时熵的轻量不透明谓词试验（volatile 阻止编译期常量折叠）
class OpaquePredicate {
public:
    static bool always_true(u64 salt);
    static u32 dispatch(u32 count, u64 salt);
};

}  // namespace octa::security

#if defined(__GNUC__)
extern "C" {
__attribute__((no_instrument_function))
void __cyg_profile_func_enter(void *this_fn, void *call_site);
__attribute__((no_instrument_function))
void __cyg_profile_func_exit(void *this_fn, void *call_site);
}  // extern "C"
#endif

#define OCTA_SHADOW_SITE_COOKIE() \
    ::octa::security::ShadowCall::make_cookie( \
        reinterpret_cast<const void *>(static_cast<std::uintptr_t>(__LINE__)))

#define OCTA_SHADOW_CONCAT_IMPL(a, b) a##b
#define OCTA_SHADOW_CONCAT(a, b) OCTA_SHADOW_CONCAT_IMPL(a, b)

#define OCTA_SHADOW_CALL() \
    ::octa::security::ShadowCallGuard OCTA_SHADOW_CONCAT(octa_shadow_guard_, __LINE__)( \
        OCTA_SHADOW_SITE_COOKIE())
