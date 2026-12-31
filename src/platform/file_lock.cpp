#include "platform/file_lock.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

#include <filesystem>
#include <utility>

namespace octa::platform {

FileLock::~FileLock()
{
    unlock();
}

FileLock::FileLock(FileLock &&other) noexcept
    : handle_(other.handle_), locked_(other.locked_)
{
    other.handle_ = 0;
    other.locked_ = false;
}

FileLock &FileLock::operator=(FileLock &&other) noexcept
{
    if (this != &other) {
        unlock();
        handle_ = other.handle_;
        locked_ = other.locked_;
        other.handle_ = 0;
        other.locked_ = false;
    }
    return *this;
}

bool FileLock::lock(const std::string &path)
{
    unlock();
    if (path.empty()) return false;
#ifdef _WIN32
    std::error_code ec;
    const std::filesystem::path full = std::filesystem::absolute(std::filesystem::path(path), ec);
    if (ec) return false;
    if (full.has_parent_path()) std::filesystem::create_directories(full.parent_path(), ec);
    HANDLE h = ::CreateFileW(full.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                             OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    handle_ = reinterpret_cast<std::uintptr_t>(h);
    locked_ = true;
    return true;
#else
    int fd = ::open(path.c_str(), O_RDWR | O_CREAT, 0644);
    if (fd < 0) return false;
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        ::close(fd);
        return false;
    }
    handle_ = static_cast<std::uintptr_t>(fd);
    locked_ = true;
    return true;
#endif
}

void FileLock::unlock()
{
    if (!locked_) return;
#ifdef _WIN32
    ::CloseHandle(reinterpret_cast<HANDLE>(handle_));
#else
    ::flock(static_cast<int>(handle_), LOCK_UN);
    ::close(static_cast<int>(handle_));
#endif
    handle_ = 0;
    locked_ = false;
}

}  // namespace octa::platform
