// OctaEngine qot host bridge DLL（C ABI，供 qot 脚本 ffi_load/ffi_call_v 调用）
#include <stddef.h>
#include <string.h>

typedef void (*OctaBridgeSinkFn)(int kind, const char *key, double num, const char *str, void *user);

namespace {

OctaBridgeSinkFn g_sink = nullptr;
void *g_user = nullptr;

constexpr int kHostEntries = 32;
constexpr int kHostKeyLen = 64;
struct HostNumber {
    char key[kHostKeyLen];
    double value;
    bool used;
};
HostNumber g_host_numbers[kHostEntries] = {};

HostNumber *find_host_number(const char *key)
{
    if (!key || !*key) return nullptr;
    for (int i = 0; i < kHostEntries; ++i) {
        if (g_host_numbers[i].used && strncmp(g_host_numbers[i].key, key, kHostKeyLen) == 0) {
            return &g_host_numbers[i];
        }
    }
    return nullptr;
}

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

// 宿主 → qot：引擎每帧调用，把宿主侧状态写入桥；脚本用 octa_bridge_get_number 读取。
__declspec(dllexport) void octa_bridge_set_host_number(const char *key, double value)
{
    if (!key || !*key) return;
    HostNumber *entry = find_host_number(key);
    if (!entry) {
        for (int i = 0; i < kHostEntries; ++i) {
            if (!g_host_numbers[i].used) {
                entry = &g_host_numbers[i];
                strncpy(entry->key, key, kHostKeyLen - 1);
                entry->key[kHostKeyLen - 1] = '\0';
                entry->used = true;
                break;
            }
        }
    }
    if (entry) entry->value = value;
}

// qot → 宿主读取：脚本通过 ffi_call_v 调用；未设置的键返回 0。
__declspec(dllexport) double octa_bridge_get_number(const char *key)
{
    HostNumber *entry = find_host_number(key);
    return entry ? entry->value : 0.0;
}

}  // extern "C"
