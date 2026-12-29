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

struct Window::Impl {
    HWND hwnd = nullptr;
    HDC hdc = nullptr;
    HGLRC hglrc = nullptr;
    PFNWGLSWAPINTERVALEXTPROC swap_interval = nullptr;
    u32 width = 0;
    u32 height = 0;
    bool vsync = true;
    bool should_close = false;
    InputState input;

    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
    {
        if (msg == WM_NCCREATE) {
            auto *cs = reinterpret_cast<CREATESTRUCTW *>(lparam);
            auto *impl = static_cast<Impl *>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(impl));
            if (impl) {
                impl->hwnd = hwnd;
                impl->should_close = false;
                impl->input.reset();
            }
            return TRUE;
        }

        auto *impl = reinterpret_cast<Impl *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        switch (msg) {
        case WM_CLOSE:
            if (impl) impl->should_close = true;
            return 0;
        case WM_DESTROY:
            if (impl) impl->should_close = true;
            return 0;
        case WM_SIZE:
            if (impl) {
                impl->width = static_cast<u32>(LOWORD(lparam));
                impl->height = static_cast<u32>(HIWORD(lparam));
            }
            return 0;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            if (impl) impl->input.on_key_down(static_cast<int>(wparam & 0xFF));
            return 0;
        case WM_KEYUP:
        case WM_SYSKEYUP:
            if (impl) impl->input.on_key_up(static_cast<int>(wparam & 0xFF));
            return 0;
        case WM_KILLFOCUS:
            if (impl) impl->input.reset();
            return 0;
        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN: {
            if (impl) {
                const int button = (msg == WM_LBUTTONDOWN) ? 0 : ((msg == WM_RBUTTONDOWN) ? 1 : 2);
                impl->input.on_mouse_button_down(button);
                SetFocus(hwnd);
                SetCapture(hwnd);
            }
            return 0;
        }
        case WM_LBUTTONUP:
        case WM_RBUTTONUP:
        case WM_MBUTTONUP: {
            if (impl) {
                const int button = (msg == WM_LBUTTONUP) ? 0 : ((msg == WM_RBUTTONUP) ? 1 : 2);
                impl->input.on_mouse_button_up(button);
                ReleaseCapture();
            }
            return 0;
        }
        case WM_MOUSEMOVE:
            if (impl) {
                const f32 x = static_cast<f32>(static_cast<short>(LOWORD(lparam)));
                const f32 y = static_cast<f32>(static_cast<short>(HIWORD(lparam)));
                impl->input.on_mouse_move(x, y);
            }
            return 0;
        case WM_MOUSEWHEEL:
            if (impl) {
                const f32 delta = static_cast<f32>(static_cast<short>(HIWORD(wparam))) / 120.0f;
                impl->input.on_mouse_wheel(delta);
            }
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wparam, lparam);
        }
    }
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
    wc.lpfnWndProc = &Window::Impl::wnd_proc;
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

bool create_wgl_context(Window::Impl &impl, bool vsync)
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

Window::Window() : impl_(new Impl()) {}

Window::~Window()
{
    destroy();
    delete impl_;
    impl_ = nullptr;
}

bool Window::create(const WindowDesc &desc)
{
    if (!impl_) return false;
    destroy();
    impl_->width = desc.width > 0 ? desc.width : 1;
    impl_->height = desc.height > 0 ? desc.height : 1;

    enable_dpi_awareness_once();
    if (!register_class_with_proc()) {
        log(LogLevel::Error, "failed to register window class");
        return false;
    }

    DWORD style = desc.resizable
        ? (WS_OVERLAPPEDWINDOW)
        : (WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU);
    RECT rect{0, 0, static_cast<LONG>(impl_->width), static_cast<LONG>(impl_->height)};
    AdjustWindowRectEx(&rect, style, FALSE, 0);
    int win_w = rect.right - rect.left;
    int win_h = rect.bottom - rect.top;

    std::wstring title = utf8_to_wide(desc.title);
    HWND hwnd = CreateWindowExW(
        0, kWindowClassName, title.c_str(), style,
        CW_USEDEFAULT, CW_USEDEFAULT, win_w, win_h,
        nullptr, nullptr, GetModuleHandleW(nullptr), impl_);
    if (!hwnd) {
        log_last_error("CreateWindowExW");
        return false;
    }
    impl_->hwnd = hwnd;

    RECT client{};
    GetClientRect(hwnd, &client);
    impl_->width = static_cast<u32>(client.right - client.left);
    impl_->height = static_cast<u32>(client.bottom - client.top);

    impl_->hdc = GetDC(hwnd);
    if (!impl_->hdc) {
        log_last_error("GetDC");
        destroy();
        return false;
    }

    if (!create_wgl_context(*impl_, desc.vsync)) {
        log(LogLevel::Error, "failed to create OpenGL 3.3 Core context");
        destroy();
        return false;
    }

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    log(LogLevel::Info, "window created: %ux%u, OpenGL 3.3 Core context ready",
        impl_->width, impl_->height);
    return true;
}

void Window::destroy()
{
    if (!impl_) return;
    if (impl_->hglrc) {
        wglMakeCurrent(nullptr, nullptr);
        wglDeleteContext(impl_->hglrc);
        impl_->hglrc = nullptr;
    }
    if (impl_->hdc && impl_->hwnd) {
        ReleaseDC(impl_->hwnd, impl_->hdc);
    }
    impl_->hdc = nullptr;
    if (impl_->hwnd) {
        DestroyWindow(impl_->hwnd);
        impl_->hwnd = nullptr;
    }
    impl_->swap_interval = nullptr;
    impl_->width = 0;
    impl_->height = 0;
    impl_->should_close = false;
    impl_->input.reset();
}

bool Window::pump_events()
{
    if (!impl_) return false;
    impl_->input.begin_frame();
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) {
            impl_->should_close = true;
            break;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return !impl_->should_close;
}

void Window::swap_buffers()
{
    if (impl_ && impl_->hdc) {
        SwapBuffers(impl_->hdc);
    }
}

bool Window::make_context_current()
{
    if (!impl_ || !impl_->hdc || !impl_->hglrc) return false;
    if (!wglMakeCurrent(impl_->hdc, impl_->hglrc)) {
        log_last_error("wglMakeCurrent");
        return false;
    }
    return true;
}

bool Window::set_vsync(bool enabled)
{
    if (!impl_) return false;
    impl_->vsync = enabled;
    if (!impl_->swap_interval) return false;
    return impl_->swap_interval(enabled ? 1 : 0) != FALSE;
}

u32 Window::width() const { return impl_ ? impl_->width : 0; }
u32 Window::height() const { return impl_ ? impl_->height : 0; }
bool Window::should_close() const { return impl_ ? impl_->should_close : true; }

void Window::request_close()
{
    if (impl_) impl_->should_close = true;
}

void Window::set_title(const char *title)
{
    if (!impl_ || !impl_->hwnd) return;
    const std::wstring wide = utf8_to_wide(title ? title : "");
    SetWindowTextW(impl_->hwnd, wide.c_str());
}

const InputState &Window::input() const
{
    if (!impl_) {
        static const InputState kEmpty;
        return kEmpty;
    }
    return impl_->input;
}

void *Window::native_handle() const
{
    return impl_ ? static_cast<void *>(impl_->hwnd) : nullptr;
}

}  // namespace octa::platform
