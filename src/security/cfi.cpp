#include "security/cfi.h"
#include "security/hash.h"

using octa::u32;
using octa::u64;

namespace octa::security {

ShadowCall::Frame *ShadowCall::frames()
{
    static thread_local Frame table[kMaxDepth];
    return table;
}

std::size_t &ShadowCall::cursor()
{
    static thread_local std::size_t depth = 0;
    return depth;
}

u32 &ShadowCall::mismatches()
{
    static thread_local u32 count = 0;
    return count;
}

u64 ShadowCall::make_cookie(const void *site)
{
    const u64 addr = reinterpret_cast<u64>(site);
    return combine64(Entropy::mix() ^ addr, 0x9e3779b97f4a7c15ull);
}

void ShadowCall::enter(u64 site_cookie, const void *stack_anchor)
{
    const std::size_t d = cursor();
    if (d >= kMaxDepth) {
        ++mismatches();
        return;
    }
    Frame &f = frames()[d];
    f.site_cookie = site_cookie;
    f.stack_anchor = reinterpret_cast<u64>(stack_anchor);
    f.depth = static_cast<u32>(d);
    f.guard = static_cast<u32>(mac64(&site_cookie, sizeof(site_cookie), 0x517cc1b727220a95ull));
    cursor() = d + 1;
}

bool ShadowCall::verify_top(u64 site_cookie, const void *stack_anchor)
{
    const std::size_t d = cursor();
    if (d == 0) {
        ++mismatches();
        return false;
    }
    const Frame &f = frames()[d - 1];
    const u64 expect_guard =
        static_cast<u32>(mac64(&site_cookie, sizeof(site_cookie), 0x517cc1b727220a95ull));
    const bool ok = f.site_cookie == site_cookie &&
                    f.stack_anchor == reinterpret_cast<u64>(stack_anchor) &&
                    f.depth == static_cast<u32>(d - 1) && f.guard == expect_guard;
    if (!ok) ++mismatches();
    return ok;
}

bool ShadowCall::leave(u64 site_cookie, const void *stack_anchor)
{
    const bool ok = verify_top(site_cookie, stack_anchor);
    --cursor();
    return ok;
}

std::size_t ShadowCall::depth() { return cursor(); }
u32 ShadowCall::mismatch_count() { return mismatches(); }

void ShadowCall::reset()
{
    cursor() = 0;
    mismatches() = 0;
    Frame *f = frames();
    for (std::size_t i = 0; i < kMaxDepth; ++i) f[i] = Frame{};
}

ShadowCallGuard::ShadowCallGuard(u64 site_cookie) : cookie_(site_cookie), anchor_(&cookie_)
{
    ShadowCall::enter(cookie_, anchor_);
    valid_ = true;
}

ShadowCallGuard::~ShadowCallGuard()
{
    if (valid_ && !ShadowCall::leave(cookie_, anchor_)) valid_ = false;
}

bool OpaquePredicate::always_true(u64 salt)
{
    volatile u64 v = Entropy::mix() ^ salt ^ reinterpret_cast<u64>(&v);
    const u64 a = v % 9ull;
    const u64 b = 8ull - a;
    return (a + b) == 8ull;
}

u32 OpaquePredicate::dispatch(u32 count, u64 salt)
{
    if (count == 0) return 0;
    volatile u64 v = Entropy::mix() ^ salt ^ reinterpret_cast<u64>(&v);
    const u32 idx = static_cast<u32>(v % count);
    // 恒真边界钳制，避免静态分析直接消去分支
    return idx < count ? idx : count - 1;
}

}  // namespace octa::security

// ---------------------------------------------------------------------------
// 编译期自动插桩（-finstrument-functions）影子栈：
// 钩子自身与主链只用内联位运算与 thread_local 状态，绝不调用可被插桩的函数，
// 以免进入/退出钩子递归压栈。
// ---------------------------------------------------------------------------

namespace {

struct AutoFrame {
    const void *callee = nullptr;
    const void *call_site = nullptr;
    u64 cookie = 0;
    u32 depth = 0;
    u32 guard = 0;
};

thread_local AutoFrame g_auto_frames[octa::security::AutoShadow::kMaxDepth];
thread_local std::size_t g_auto_depth = 0;
thread_local u32 g_auto_calls = 0;
thread_local u32 g_auto_mismatches = 0;
thread_local u64 g_auto_seed = reinterpret_cast<u64>(&g_auto_seed) ^ 0x9e3779b97f4a7c15ull;

inline u64 auto_hash(const void *a, const void *b, u64 seed)
{
    u64 x = reinterpret_cast<u64>(a) ^ (reinterpret_cast<u64>(b) << 1) ^ seed;
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdull;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ull;
    return x ^ (x >> 33);
}

}  // namespace

std::size_t octa::security::AutoShadow::depth() { return g_auto_depth; }
u32 octa::security::AutoShadow::calls() { return g_auto_calls; }
u32 octa::security::AutoShadow::mismatch_count() { return g_auto_mismatches; }

void octa::security::AutoShadow::reset()
{
    g_auto_depth = 0;
    g_auto_calls = 0;
    g_auto_mismatches = 0;
    for (std::size_t i = 0; i < kMaxDepth; ++i) g_auto_frames[i] = AutoFrame{};
}

extern "C" __attribute__((no_instrument_function))
void __cyg_profile_func_enter(void *this_fn, void *call_site)
{
    ++g_auto_calls;
    const std::size_t d = g_auto_depth;
    if (d >= octa::security::AutoShadow::kMaxDepth) {
        ++g_auto_mismatches;
        return;
    }
    const u64 cookie = auto_hash(this_fn, call_site, g_auto_seed);
    AutoFrame &f = g_auto_frames[d];
    f.callee = this_fn;
    f.call_site = call_site;
    f.cookie = cookie;
    f.depth = static_cast<u32>(d);
    f.guard = static_cast<u32>(auto_hash(this_fn, &f, cookie));
    g_auto_depth = d + 1;
}

extern "C" __attribute__((no_instrument_function))
void __cyg_profile_func_exit(void *this_fn, void *call_site)
{
    if (g_auto_depth == 0) {
        ++g_auto_mismatches;
        return;
    }
    const AutoFrame &f = g_auto_frames[g_auto_depth - 1];
    const u32 expect_guard = static_cast<u32>(auto_hash(this_fn, &f, f.cookie));
    if (f.callee != this_fn || f.call_site != call_site ||
        f.depth != static_cast<u32>(g_auto_depth - 1) || f.guard != expect_guard) {
        ++g_auto_mismatches;
    }
    --g_auto_depth;
}
