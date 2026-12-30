#include "platform/process.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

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
    std::vector<char> cmd(command_line.begin(), command_line.end());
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

}  // namespace octa::platform
