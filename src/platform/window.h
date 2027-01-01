#pragma once

#include "core/input.h"
#include "core/types.h"

#include <memory>

namespace octa::platform {

// 平台无关窗口/上下文后端接口；开发者可注入自定义实现，无需改动引擎源码
class WindowBackend {
public:
    virtual ~WindowBackend() = default;
    virtual bool create(const struct WindowDesc &desc) = 0;
    virtual void destroy() = 0;
    virtual bool pump_events() = 0;
    virtual void swap_buffers() = 0;
    virtual bool make_context_current() = 0;
    virtual bool set_vsync(bool enabled) = 0;
    // 指针锁定（相对鼠标位移）；默认不支持，由平台后端覆盖
    virtual bool set_pointer_lock(bool enabled) { (void)enabled; return false; }
    virtual bool pointer_locked() const { return false; }
    virtual u32 width() const = 0;
    virtual u32 height() const = 0;
    virtual bool should_close() const = 0;
    virtual void request_close() = 0;
    virtual void set_title(const char *title) = 0;
    virtual const InputState &input() const = 0;
    virtual void *native_handle() const = 0;
};

struct WindowDesc {
    const char *title = "OctaEngine";
    u32 width = 1280;
    u32 height = 720;
    bool resizable = true;
    bool vsync = true;
    // 为空时使用默认 Win32/WGL 后端；非空时由调用方保证其生命周期长于 Window
    WindowBackend *backend = nullptr;
};

// 默认后端工厂（Win32/WGL）；返回堆分配对象，由 Window 拥有
WindowBackend *create_default_window_backend();

// 平台无关窗口门面；Win32/WGL 细节在 win32_window.cpp 内封装
class Window {
public:
    Window();
    ~Window();
    Window(const Window &) = delete;
    Window &operator=(const Window &) = delete;

    // 注入自定义后端（nullptr 恢复默认后端）；须在 create() 之前调用
    bool set_backend(WindowBackend *backend);

    bool create(const WindowDesc &desc);
    void destroy();

    // 处理消息队列；返回 false 表示窗口请求关闭
    bool pump_events();
    void swap_buffers();
    bool make_context_current();
    bool set_vsync(bool enabled);
    // 指针锁定：隐藏光标、裁剪到客户区、鼠标回绕为相对位移；幂等
    bool set_pointer_lock(bool enabled);
    bool pointer_locked() const;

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
