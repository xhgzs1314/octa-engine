// OctaEngine qot host bridge DLL（C ABI，供 qot 脚本 ffi_load/ffi_call_v 调用）
#include <stddef.h>
#include <string.h>

// kind: 0=set_number, 1=set_string, 2=log, 3=set_cvar_num, 4=set_cvar_str
typedef void (*OctaBridgeSinkFn)(int kind, const char *key, double num, const char *str, void *user);
typedef double (*OctaBridgeCvarNumFn)(const char *key, void *user);
typedef int (*OctaBridgeCvarStrFn)(const char *key, char *buf, int cap, void *user);
typedef int (*OctaBridgeExecFn)(const char *cmd, void *user);

namespace {

OctaBridgeSinkFn g_sink = nullptr;
void *g_user = nullptr;
OctaBridgeCvarNumFn g_cvar_num = nullptr;
OctaBridgeCvarStrFn g_cvar_str = nullptr;
void *g_cvar_user = nullptr;
OctaBridgeExecFn g_exec = nullptr;
void *g_exec_user = nullptr;

constexpr int kHostEntries = 32;
constexpr int kHostKeyLen = 64;
constexpr int kCvarStrCap = 512;
struct HostNumber {
    char key[kHostKeyLen];
    double value;
    bool used;
};
HostNumber g_host_numbers[kHostEntries] = {};
char g_cvar_str_buf[kCvarStrCap] = {};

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

__declspec(dllexport) void octa_bridge_set_cvar_getters(OctaBridgeCvarNumFn num_fn,
                                                         OctaBridgeCvarStrFn str_fn, void *user)
{
    g_cvar_num = num_fn;
    g_cvar_str = str_fn;
    g_cvar_user = user;
}

__declspec(dllexport) void octa_bridge_set_exec_fn(OctaBridgeExecFn exec_fn, void *user)
{
    g_exec = exec_fn;
    g_exec_user = user;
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

__declspec(dllexport) double octa_bridge_get_number(const char *key)
{
    HostNumber *entry = find_host_number(key);
    return entry ? entry->value : 0.0;
}

// qot → 宿主 cvar 读写 / 白名单命令执行
__declspec(dllexport) void octa_bridge_set_cvar_num(const char *key, double value)
{
    if (g_sink && key) g_sink(3, key, value, nullptr, g_user);
}

__declspec(dllexport) void octa_bridge_set_cvar_str(const char *key, const char *value)
{
    if (g_sink && key) g_sink(4, key, 0.0, value ? value : "", g_user);
}

__declspec(dllexport) double octa_bridge_get_cvar_num(const char *key)
{
    return (g_cvar_num && key) ? g_cvar_num(key, g_cvar_user) : 0.0;
}

__declspec(dllexport) const char *octa_bridge_get_cvar_str(const char *key)
{
    g_cvar_str_buf[0] = '\0';
    if (g_cvar_str && key) g_cvar_str(key, g_cvar_str_buf, kCvarStrCap, g_cvar_user);
    return g_cvar_str_buf;
}

__declspec(dllexport) int octa_bridge_exec(const char *cmd)
{
    return (g_exec && cmd) ? g_exec(cmd, g_exec_user) : -1;
}

}  // extern "C"
