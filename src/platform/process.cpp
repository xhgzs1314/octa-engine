#include "platform/process.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cmath>
#include <vector>

namespace octa::platform {

std::string quote_arg(const std::string &arg)
{
    if (arg.empty()) return "\"\"";
    bool needs_quotes = false;
    for (char c : arg) {
        if (c == ' ' || c == '\t' || c == '"' || c == '\n' || c == '\v') {
            needs_quotes = true;
            break;
        }
    }
    if (!needs_quotes) return arg;
    std::string out;
    out.push_back('"');
    std::size_t backslashes = 0;
    for (char c : arg) {
        if (c == '\\') {
            ++backslashes;
            continue;
        }
        if (c == '"') {
            out.append(backslashes * 2 + 1, '\\');
            out.push_back('"');
        } else {
            out.append(backslashes, '\\');
            out.push_back(c);
        }
        backslashes = 0;
    }
    out.append(backslashes * 2, '\\');
    out.push_back('"');
    return out;
}

bool run_process(const std::string &executable, const std::string &command_line,
                 u32 &exit_code)
{
    exit_code = 1;
    if (executable.empty()) return false;
    const std::string &effective = command_line.empty() ? executable : command_line;
    std::vector<char> cmd(effective.begin(), effective.end());
    cmd.push_back('\0');
    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessA(executable.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                                   CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    if (!ok) return false;
    const DWORD wait = WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    if (wait == WAIT_OBJECT_0) {
        if (!GetExitCodeProcess(pi.hProcess, &code)) code = 1;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    exit_code = static_cast<u32>(code);
    return wait == WAIT_OBJECT_0;
}

AsyncProcess::~AsyncProcess()
{
    close();
}

AsyncProcess::AsyncProcess(AsyncProcess &&other) noexcept
    : process_(other.process_), thread_(other.thread_)
{
    other.process_ = 0;
    other.thread_ = 0;
}

AsyncProcess &AsyncProcess::operator=(AsyncProcess &&other) noexcept
{
    if (this != &other) {
        close();
        process_ = other.process_;
        thread_ = other.thread_;
        other.process_ = 0;
        other.thread_ = 0;
    }
    return *this;
}

void AsyncProcess::close()
{
    if (thread_) {
        CloseHandle(reinterpret_cast<HANDLE>(thread_));
        thread_ = 0;
    }
    if (process_) {
        CloseHandle(reinterpret_cast<HANDLE>(process_));
        process_ = 0;
    }
}

bool AsyncProcess::start(const std::string &executable, const std::string &command_line)
{
    close();
    if (executable.empty()) return false;
    const std::string &effective = command_line.empty() ? executable : command_line;
    std::vector<char> cmd(effective.begin(), effective.end());
    cmd.push_back('\0');
    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessA(executable.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return false;
    process_ = reinterpret_cast<std::uintptr_t>(pi.hProcess);
    thread_ = reinterpret_cast<std::uintptr_t>(pi.hThread);
    return true;
}

bool AsyncProcess::is_running() const
{
    if (!process_) return false;
    DWORD code = 0;
    return GetExitCodeProcess(reinterpret_cast<HANDLE>(process_), &code) && code == STILL_ACTIVE;
}

bool AsyncProcess::poll(u32 &exit_code)
{
    exit_code = 1;
    if (!process_) return false;
    DWORD code = 0;
    if (!GetExitCodeProcess(reinterpret_cast<HANDLE>(process_), &code)) return false;
    if (code == STILL_ACTIVE) return false;
    exit_code = static_cast<u32>(code);
    return true;
}

bool AsyncProcess::wait(f64 timeout_sec, u32 &exit_code)
{
    exit_code = 1;
    if (!process_) return false;
    DWORD ms = INFINITE;
    if (timeout_sec >= 0.0 && std::isfinite(timeout_sec)) {
        f64 scaled = timeout_sec * 1000.0;
        ms = scaled > 4294967294.0 ? INFINITE : static_cast<DWORD>(scaled + 0.5);
    }
    if (WaitForSingleObject(reinterpret_cast<HANDLE>(process_), ms) != WAIT_OBJECT_0)
        return false;
    DWORD code = 1;
    if (!GetExitCodeProcess(reinterpret_cast<HANDLE>(process_), &code)) code = 1;
    exit_code = static_cast<u32>(code);
    return true;
}

bool AsyncProcess::terminate()
{
    if (!process_) return false;
    return TerminateProcess(reinterpret_cast<HANDLE>(process_), 1) != FALSE;
}

}  // namespace octa::platform
