#include "platform/window.h"

#include "core/log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <GL/gl.h>
#include <GL/wglext.h>

#include <cstring>
#include <string>
#include <vector>

namespace octa::platform {

namespace {

constexpr wchar_t kWindowClassName[] = L"OctaEngineWindowClass";

void log_last_error(const char *what)
{
    log(LogLevel::Error, "%s failed (GetLastError=%lu)", what,
        static_cast<unsigned long>(GetLastError()));
}

std::wstring utf8_to_wide(const char *text)
{
    if (!text || !*text) return L"OctaEngine";
    int len = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
    if (len <= 0) return L"OctaEngine";
    std::wstring out(static_cast<std::size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text, -1, out.data(), len);
    // MultiByteToWideChar 包含结尾 NUL，去掉它
    while (!out.empty() && out.back() == L'\0') out.pop_back();
    return out;
}

void enable_dpi_awareness_once()
{
    static bool done = false;
    if (done) return;
    done = true;
    using SetProcessDpiAwarenessFn = BOOL(WINAPI *)();
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return;
    auto fn = reinterpret_cast<SetProcessDpiAwarenessFn>(
        reinterpret_cast<void *>(GetProcAddress(user32, "SetProcessDPIAware")));
    if (fn) fn();
}

}  // namespace

class Win32WindowBackend final : public WindowBackend {
public:
    HWND hwnd = nullptr;
    HDC hdc = nullptr;
    HGLRC hglrc = nullptr;
    PFNWGLSWAPINTERVALEXTPROC swap_interval = nullptr;
    u32 width_ = 0;
    u32 height_ = 0;
    bool vsync = true;
    bool should_close_ = false;
    bool pointer_lock_wanted_ = false;
    bool pointer_lock_engaged_ = false;
    bool cursor_hidden_ = false;
    bool lock_captured_ = false;
    InputState input_;

    void clip_and_center_cursor()
    {
        if (!hwnd) return;
        RECT client{};
        GetClientRect(hwnd, &client);
        if (client.right <= client.left || client.bottom <= client.top) return;
        POINT tl{client.left, client.top};
        POINT br{client.right, client.bottom};
        ClientToScreen(hwnd, &tl);
        ClientToScreen(hwnd, &br);
        RECT clip{tl.x, tl.y, br.x, br.y};
        ClipCursor(&clip);
        POINT center{(tl.x + br.x) / 2, (tl.y + br.y) / 2};
        SetCursorPos(center.x, center.y);
    }

    void engage_pointer_lock()
    {
        if (!hwnd || pointer_lock_engaged_) return;
        if (!cursor_hidden_) {
            ShowCursor(FALSE);
            cursor_hidden_ = true;
        }
        if (GetCapture() != hwnd) {
            SetCapture(hwnd);
        }
        lock_captured_ = true;
        clipboard_skip_first_move_ = true;
        clip_and_center_cursor();
        pointer_lock_engaged_ = true;
    }

    void disengage_pointer_lock()
    {
        if (pointer_lock_engaged_) {
            ClipCursor(nullptr);
            if (lock_captured_ && GetCapture() == hwnd) ReleaseCapture();
            pointer_lock_engaged_ = false;
            lock_captured_ = false;
        }
        if (cursor_hidden_) {
            ShowCursor(TRUE);
            cursor_hidden_ = false;
        }
        clipboard_skip_first_move_ = false;
        input_.invalidate_mouse_position();
    }

    bool clipboard_skip_first_move_ = false;
    void notify_mouse_move_client(int x, int y)
    {
        if (!pointer_lock_engaged_) {
            input_.on_mouse_move(static_cast<f32>(x), static_cast<f32>(y));
            return;
        }
        RECT client{};
        GetClientRect(hwnd, &client);
        const int cx = (client.left + client.right) / 2;
        const int cy = (client.top + client.bottom) / 2;
        const int dx = x - cx;
        const int dy = y - cy;
        if (dx == 0 && dy == 0) return;
        input_.on_mouse_delta(static_cast<f32>(dx), static_cast<f32>(dy));
        clip_and_center_cursor();
    }

    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
    {
        if (msg == WM_NCCREATE) {
            auto *cs = reinterpret_cast<CREATESTRUCTW *>(lparam);
            auto *impl = static_cast<Win32WindowBackend *>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(impl));
            if (impl) {
                impl->hwnd = hwnd;
                impl->should_close_ = false;
                impl->input_.reset();
            }
            return TRUE;
        }

        auto *impl = reinterpret_cast<Win32WindowBackend *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        switch (msg) {
        case WM_CLOSE:
            if (impl) impl->should_close_ = true;
            return 0;
        case WM_DESTROY:
            if (impl) impl->should_close_ = true;
            return 0;
        case WM_SIZE:
            if (impl && wparam != SIZE_MINIMIZED) {
                u32 w = static_cast<u32>(LOWORD(lparam));
                u32 h = static_cast<u32>(HIWORD(lparam));
                if (w > 0 && h > 0) {
                    impl->width_ = w;
                    impl->height_ = h;
                }
                if (impl->pointer_lock_engaged_) impl->clip_and_center_cursor();
            }
            return 0;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            if (impl) impl->input_.on_key_down(static_cast<int>(wparam & 0xFF));
            return 0;
        case WM_KEYUP:
        case WM_SYSKEYUP:
            if (impl) impl->input_.on_key_up(static_cast<int>(wparam & 0xFF));
            return 0;
        case WM_KILLFOCUS:
            if (impl) {
                impl->input_.reset();
                // 失焦时解除硬件锁定，保留意图，重新获焦后恢复
                impl->disengage_pointer_lock();
            }
            return 0;
        case WM_SETFOCUS:
            if (impl && impl->pointer_lock_wanted_) {
                impl->engage_pointer_lock();
            }
            return 0;
        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN: {
            if (impl) {
                const int button = (msg == WM_LBUTTONDOWN) ? 0 : ((msg == WM_RBUTTONDOWN) ? 1 : 2);
                impl->input_.on_mouse_button_down(button);
                SetFocus(hwnd);
                if (!impl->pointer_lock_engaged_) SetCapture(hwnd);
            }
            return 0;
        }
        case WM_LBUTTONUP:
        case WM_RBUTTONUP:
        case WM_MBUTTONUP: {
            if (impl) {
                const int button = (msg == WM_LBUTTONUP) ? 0 : ((msg == WM_RBUTTONUP) ? 1 : 2);
                impl->input_.on_mouse_button_up(button);
                if (!impl->pointer_lock_engaged_) ReleaseCapture();
            }
            return 0;
        }
        case WM_MOUSEMOVE:
            if (impl) {
                const int x = static_cast<int>(static_cast<short>(LOWORD(lparam)));
                const int y = static_cast<int>(static_cast<short>(HIWORD(lparam)));
                impl->notify_mouse_move_client(x, y);
            }
            return 0;
        case WM_MOUSEWHEEL:
            if (impl) {
                const f32 delta = static_cast<f32>(static_cast<short>(HIWORD(wparam))) / 120.0f;
                impl->input_.on_mouse_wheel(delta);
            }
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wparam, lparam);
        }
    }

    bool create(const WindowDesc &desc) override;
    void destroy() override;
    bool pump_events() override;
    void swap_buffers() override;
    bool make_context_current() override;
    bool set_vsync(bool enabled) override;
    bool set_pointer_lock(bool enabled) override;
    bool pointer_locked() const override;
    u32 width() const override;
    u32 height() const override;
    bool should_close() const override;
    void request_close() override;
    void set_title(const char *title) override;
    const InputState &input() const override;
    void *native_handle() const override;
};

namespace {

// 必须在 WndProc 注册前确定；单独写一个注册函数以绑定 Impl::wnd_proc
bool register_class_with_proc()
{
    static bool done = false;
    static bool ok = false;
    if (done) return ok;

    WNDCLASSW wc{};
    wc.style = CS_OWNDC | CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &Win32WindowBackend::wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorA(nullptr, IDC_ARROW);
    wc.lpszClassName = kWindowClassName;

    if (!RegisterClassW(&wc)) {
        DWORD err = GetLastError();
        if (err != ERROR_CLASS_ALREADY_EXISTS) {
            log(LogLevel::Error, "RegisterClassW failed (GetLastError=%lu)",
                static_cast<unsigned long>(err));
            done = true;
            ok = false;
            return false;
        }
    }
    done = true;
    ok = true;
    return ok;
}

bool create_wgl_context(Win32WindowBackend &impl, bool vsync)
{
    PIXELFORMATDESCRIPTOR pfd{};
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cDepthBits = 24;
    pfd.cStencilBits = 8;
    pfd.iLayerType = PFD_MAIN_PLANE;

    int pf = ChoosePixelFormat(impl.hdc, &pfd);
    if (pf == 0) {
        log_last_error("ChoosePixelFormat");
        return false;
    }
    if (!SetPixelFormat(impl.hdc, pf, &pfd)) {
        log_last_error("SetPixelFormat");
        return false;
    }

    HGLRC legacy = wglCreateContext(impl.hdc);
    if (!legacy) {
        log_last_error("wglCreateContext");
        return false;
    }
    if (!wglMakeCurrent(impl.hdc, legacy)) {
        log_last_error("wglMakeCurrent(legacy)");
        wglDeleteContext(legacy);
        return false;
    }

    auto create_attribs = reinterpret_cast<PFNWGLCREATECONTEXTATTRIBSARBPROC>(
        reinterpret_cast<void *>(wglGetProcAddress("wglCreateContextAttribsARB")));
    auto swap_interval = reinterpret_cast<PFNWGLSWAPINTERVALEXTPROC>(
        reinterpret_cast<void *>(wglGetProcAddress("wglSwapIntervalEXT")));

    if (!create_attribs) {
        log(LogLevel::Error, "WGL_ARB_create_context not supported; OpenGL 3.3 Core unavailable");
        wglMakeCurrent(nullptr, nullptr);
        wglDeleteContext(legacy);
        return false;
    }

    const int attribs[] = {
        WGL_CONTEXT_MAJOR_VERSION_ARB, 3,
        WGL_CONTEXT_MINOR_VERSION_ARB, 3,
        WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_CORE_PROFILE_BIT_ARB,
        0
    };
    HGLRC core = create_attribs(impl.hdc, nullptr, attribs);
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(legacy);
    if (!core) {
        log(LogLevel::Error, "wglCreateContextAttribsARB failed; cannot create OpenGL 3.3 Core context");
        return false;
    }
    if (!wglMakeCurrent(impl.hdc, core)) {
        log_last_error("wglMakeCurrent(core)");
        wglDeleteContext(core);
        return false;
    }

    impl.hglrc = core;
    impl.swap_interval = swap_interval;
    impl.vsync = vsync;
    if (impl.swap_interval) {
        impl.swap_interval(vsync ? 1 : 0);
    }
    return true;
}

}  // namespace

bool Win32WindowBackend::create(const WindowDesc &desc)
{
    destroy();
    width_ = desc.width > 0 ? desc.width : 1;
    height_ = desc.height > 0 ? desc.height : 1;

    enable_dpi_awareness_once();
    if (!register_class_with_proc()) {
        log(LogLevel::Error, "failed to register window class");
        return false;
    }

    DWORD style = desc.resizable
        ? (WS_OVERLAPPEDWINDOW)
        : (WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU);
    RECT rect{0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
    AdjustWindowRectEx(&rect, style, FALSE, 0);
    int win_w = rect.right - rect.left;
    int win_h = rect.bottom - rect.top;

    std::wstring title = utf8_to_wide(desc.title);
    HWND hwnd = CreateWindowExW(
        0, kWindowClassName, title.c_str(), style,
        CW_USEDEFAULT, CW_USEDEFAULT, win_w, win_h,
        nullptr, nullptr, GetModuleHandleW(nullptr), this);
    if (!hwnd) {
        log_last_error("CreateWindowExW");
        return false;
    }
    this->hwnd = hwnd;

    RECT client{};
    GetClientRect(hwnd, &client);
    width_ = static_cast<u32>(client.right - client.left);
    height_ = static_cast<u32>(client.bottom - client.top);

    hdc = GetDC(hwnd);
    if (!hdc) {
        log_last_error("GetDC");
        destroy();
        return false;
    }

    if (!create_wgl_context(*this, desc.vsync)) {
        log(LogLevel::Error, "failed to create OpenGL 3.3 Core context");
        destroy();
        return false;
    }

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    log(LogLevel::Info, "window created: %ux%u, OpenGL 3.3 Core context ready",
        width_, height_);
    return true;
}

void Win32WindowBackend::destroy()
{
    disengage_pointer_lock();
    pointer_lock_wanted_ = false;
    if (hglrc) {
        wglMakeCurrent(nullptr, nullptr);
        wglDeleteContext(hglrc);
        hglrc = nullptr;
    }
    if (hdc && hwnd) {
        ReleaseDC(hwnd, hdc);
    }
    hdc = nullptr;
    if (hwnd) {
        DestroyWindow(hwnd);
        hwnd = nullptr;
    }
    swap_interval = nullptr;
    width_ = 0;
    height_ = 0;
    should_close_ = false;
    input_.reset();
}

bool Win32WindowBackend::pump_events()
{
    input_.begin_frame();
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) {
            should_close_ = true;
            break;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return !should_close_;
}

void Win32WindowBackend::swap_buffers()
{
    if (hdc) SwapBuffers(hdc);
}

bool Win32WindowBackend::make_context_current()
{
    if (!hdc || !hglrc) return false;
    if (!wglMakeCurrent(hdc, hglrc)) {
        log_last_error("wglMakeCurrent");
        return false;
    }
    return true;
}

bool Win32WindowBackend::set_vsync(bool enabled)
{
    vsync = enabled;
    if (!swap_interval) return false;
    return swap_interval(enabled ? 1 : 0) != FALSE;
}

bool Win32WindowBackend::set_pointer_lock(bool enabled)
{
    if (!hwnd) return false;
    if (enabled) {
        pointer_lock_wanted_ = true;
        if (!pointer_lock_engaged_) {
            SetFocus(hwnd);
            engage_pointer_lock();
        }
        return pointer_lock_engaged_;
    }
    pointer_lock_wanted_ = false;
    disengage_pointer_lock();
    return true;
}

bool Win32WindowBackend::pointer_locked() const
{
    return pointer_lock_engaged_;
}

u32 Win32WindowBackend::width() const { return width_; }
u32 Win32WindowBackend::height() const { return height_; }
bool Win32WindowBackend::should_close() const { return should_close_; }
void Win32WindowBackend::request_close() { should_close_ = true; }

void Win32WindowBackend::set_title(const char *title)
{
    if (!hwnd) return;
    const std::wstring wide = utf8_to_wide(title ? title : "");
    SetWindowTextW(hwnd, wide.c_str());
}

const InputState &Win32WindowBackend::input() const { return input_; }
void *Win32WindowBackend::native_handle() const { return static_cast<void *>(hwnd); }

WindowBackend *create_default_window_backend()
{
    return new Win32WindowBackend();
}

struct Window::Impl {
    WindowBackend *external = nullptr;
    std::unique_ptr<WindowBackend> owned;

    Impl() : owned(create_default_window_backend()) {}
    WindowBackend *active() { return external ? external : owned.get(); }
    const WindowBackend *active() const { return external ? external : owned.get(); }
};

Window::Window() : impl_(new Impl()) {}

Window::~Window()
{
    destroy();
    delete impl_;
    impl_ = nullptr;
}

bool Window::set_backend(WindowBackend *backend)
{
    if (!impl_) return false;
    impl_->active()->destroy();
    impl_->external = backend;
    if (backend) impl_->owned.reset();
    else impl_->owned.reset(create_default_window_backend());
    return true;
}

bool Window::create(const WindowDesc &desc)
{
    if (!impl_) return false;
    WindowBackend *b = desc.backend ? desc.backend : impl_->active();
    if (desc.backend) {
        impl_->active()->destroy();
        impl_->external = desc.backend;
        impl_->owned.reset();
        b = desc.backend;
    }
    if (!b) return false;
    b->destroy();
    return b->create(desc);
}

void Window::destroy()
{
    if (impl_ && impl_->active()) impl_->active()->destroy();
}

bool Window::pump_events()
{
    return impl_ && impl_->active() ? impl_->active()->pump_events() : false;
}

void Window::swap_buffers()
{
    if (impl_ && impl_->active()) impl_->active()->swap_buffers();
}

bool Window::make_context_current()
{
    return impl_ && impl_->active() ? impl_->active()->make_context_current() : false;
}

bool Window::set_vsync(bool enabled)
{
    return impl_ && impl_->active() ? impl_->active()->set_vsync(enabled) : false;
}

bool Window::set_pointer_lock(bool enabled)
{
    return impl_ && impl_->active() ? impl_->active()->set_pointer_lock(enabled) : false;
}

bool Window::pointer_locked() const
{
    return impl_ && impl_->active() ? impl_->active()->pointer_locked() : false;
}

u32 Window::width() const { return impl_ && impl_->active() ? impl_->active()->width() : 0; }
u32 Window::height() const { return impl_ && impl_->active() ? impl_->active()->height() : 0; }
bool Window::should_close() const { return !impl_ || !impl_->active() || impl_->active()->should_close(); }
void Window::request_close() { if (impl_ && impl_->active()) impl_->active()->request_close(); }
void Window::set_title(const char *title) { if (impl_ && impl_->active()) impl_->active()->set_title(title); }

const InputState &Window::input() const
{
    static const InputState kEmpty;
    return impl_ && impl_->active() ? impl_->active()->input() : kEmpty;
}

void *Window::native_handle() const
{
    return impl_ && impl_->active() ? impl_->active()->native_handle() : nullptr;
}

}  // namespace octa::platform
