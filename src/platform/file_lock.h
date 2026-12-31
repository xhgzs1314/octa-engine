#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace octa::platform {

// 平台无关的跨进程独占文件锁（RAII；不暴露 OS 句柄类型）。
// 用于服务端持久化文件的单写入者互斥；不同进程/实例对同一路径只能有一个持有者。
class FileLock {
public:
    FileLock() = default;
    ~FileLock();
    FileLock(const FileLock &) = delete;
    FileLock &operator=(const FileLock &) = delete;
    FileLock(FileLock &&other) noexcept;
    FileLock &operator=(FileLock &&other) noexcept;

    bool lock(const std::string &path);
    void unlock();
    bool is_locked() const { return locked_; }

private:
    std::uintptr_t handle_ = 0;
    bool locked_ = false;
};

}  // namespace octa::platform
