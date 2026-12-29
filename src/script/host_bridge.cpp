// OctaEngine qot host bridge DLL（C ABI，供 qot 脚本 ffi_load/ffi_call_v 调用）
#include <stddef.h>

typedef void (*OctaBridgeSinkFn)(int kind, const char *key, double num, const char *str, void *user);

namespace {

OctaBridgeSinkFn g_sink = nullptr;
void *g_user = nullptr;

}  // namespace

extern "C" {

__declspec(dllexport) void octa_bridge_set_sink(OctaBridgeSinkFn sink, void *user)
{
    g_sink = sink;
    g_user = user;
}

__declspec(dllexport) void octa_bridge_set_number(const char *key, double value)
{
    if (g_sink && key) {
        g_sink(0, key, value, nullptr, g_user);
    }
}

__declspec(dllexport) void octa_bridge_set_string(const char *key, const char *value)
{
    if (g_sink && key) {
        g_sink(1, key, 0.0, value ? value : "", g_user);
    }
}

__declspec(dllexport) void octa_bridge_log(const char *message)
{
    if (g_sink && message) {
        g_sink(2, nullptr, 0.0, message, g_user);
    }
}

}  // extern "C"
