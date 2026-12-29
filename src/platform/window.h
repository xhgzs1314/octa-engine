#pragma once

#include "core/input.h"
#include "core/types.h"

namespace octa::platform {

struct WindowDesc {
    const char *title = "OctaEngine";
    u32 width = 1280;
    u32 height = 720;
    bool resizable = true;
    bool vsync = true;
};

// 平台无关窗口接口；Win32/WGL 细节在 win32_window.cpp 内封装
class Window {
public:
    Window();
    ~Window();
    Window(const Window &) = delete;
    Window &operator=(const Window &) = delete;

    bool create(const WindowDesc &desc);
    void destroy();

    // 处理消息队列；返回 false 表示窗口请求关闭
    bool pump_events();
    void swap_buffers();
    bool make_context_current();
    bool set_vsync(bool enabled);

    u32 width() const;
    u32 height() const;
    bool should_close() const;
    void request_close();
    void set_title(const char *title);

    // 每帧输入状态（pump_events() 开始时清理瞬态并注入本帧消息）
    const InputState &input() const;

    void *native_handle() const;

    struct Impl;

private:
    Impl *impl_ = nullptr;
};

}  // namespace octa::platform
