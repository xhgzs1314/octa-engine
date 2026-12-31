#pragma once

#include "core/types.h"

#include <string>

namespace octa::platform {

// 同步启动子进程并等待退出（Win32 CreateProcessA）；失败返回 false
bool run_process(const std::string &executable, const std::string &command_line,
                 u32 &exit_code);
// 给子进程参数加引号并转义内部双引号/反斜杠（Windows CommandLineToArgvW 规则）
std::string quote_arg(const std::string &arg);

// 非阻塞子进程原语：启动后可由 poll/wait 轮询退出码，RAII 关闭句柄
class AsyncProcess {
public:
    AsyncProcess() = default;
    ~AsyncProcess();
    AsyncProcess(const AsyncProcess &) = delete;
    AsyncProcess &operator=(const AsyncProcess &) = delete;
    AsyncProcess(AsyncProcess &&other) noexcept;
    AsyncProcess &operator=(AsyncProcess &&other) noexcept;

    bool start(const std::string &executable, const std::string &command_line);
    bool is_running() const;
    // 已退出返回 true 并写入 exit_code；仍在运行返回 false
    bool poll(u32 &exit_code);
    // 等待最多 timeout_sec；超时返回 false
    bool wait(f64 timeout_sec, u32 &exit_code);
    bool terminate();
    void close();

private:
    std::uintptr_t process_ = 0;
    std::uintptr_t thread_ = 0;
};

}  // namespace octa::platform
