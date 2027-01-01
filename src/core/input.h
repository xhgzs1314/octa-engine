#pragma once

#include "core/types.h"

#include <cstring>

namespace octa {

// 帧级输入状态机：事件由平台窗口在 pump_events 中注入，
// begin_frame() 清理单帧瞬态（pressed/released/delta/wheel），reset() 用于失焦。
class InputState {
public:
    static constexpr int kMaxKeys = 256;
    static constexpr int kMaxMouseButtons = 8;

    void begin_frame()
    {
        std::memset(key_pressed_, 0, sizeof(key_pressed_));
        std::memset(key_released_, 0, sizeof(key_released_));
        std::memset(mouse_pressed_, 0, sizeof(mouse_pressed_));
        std::memset(mouse_released_, 0, sizeof(mouse_released_));
        mouse_delta_x_ = 0.0f;
        mouse_delta_y_ = 0.0f;
        wheel_delta_ = 0.0f;
    }

    void reset()
    {
        std::memset(key_down_, 0, sizeof(key_down_));
        std::memset(key_pressed_, 0, sizeof(key_pressed_));
        std::memset(key_released_, 0, sizeof(key_released_));
        std::memset(mouse_down_, 0, sizeof(mouse_down_));
        std::memset(mouse_pressed_, 0, sizeof(mouse_pressed_));
        std::memset(mouse_released_, 0, sizeof(mouse_released_));
        mouse_x_ = 0.0f;
        mouse_y_ = 0.0f;
        mouse_delta_x_ = 0.0f;
        mouse_delta_y_ = 0.0f;
        wheel_delta_ = 0.0f;
        mouse_pos_valid_ = false;
    }

    void on_key_down(int key)
    {
        if (!valid_key(key)) return;
        if (!key_down_[key]) {
            key_down_[key] = true;
            key_pressed_[key] = true;
        }
    }

    void on_key_up(int key)
    {
        if (!valid_key(key)) return;
        if (key_down_[key]) {
            key_down_[key] = false;
            key_released_[key] = true;
        }
    }

    void on_mouse_button_down(int button)
    {
        if (!valid_mouse(button)) return;
        if (!mouse_down_[button]) {
            mouse_down_[button] = true;
            mouse_pressed_[button] = true;
        }
    }

    void on_mouse_button_up(int button)
    {
        if (!valid_mouse(button)) return;
        if (mouse_down_[button]) {
            mouse_down_[button] = false;
            mouse_released_[button] = true;
        }
    }

    void on_mouse_move(f32 x, f32 y)
    {
        if (mouse_pos_valid_) {
            mouse_delta_x_ += x - mouse_x_;
            mouse_delta_y_ += y - mouse_y_;
        }
        mouse_x_ = x;
        mouse_y_ = y;
        mouse_pos_valid_ = true;
    }

    // 指针锁定模式：平台直接注入相对位移（不依赖绝对坐标）
    void on_mouse_delta(f32 dx, f32 dy)
    {
        mouse_delta_x_ += dx;
        mouse_delta_y_ += dy;
    }

    // 切换指针锁定/失焦后使下一次绝对鼠标坐标重新建立基线
    void invalidate_mouse_position() { mouse_pos_valid_ = false; }

    void on_mouse_wheel(f32 delta) { wheel_delta_ += delta; }

    bool key_down(int key) const { return valid_key(key) && key_down_[key]; }
    bool key_pressed(int key) const { return valid_key(key) && key_pressed_[key]; }
    bool key_released(int key) const { return valid_key(key) && key_released_[key]; }

    bool mouse_down(int button) const { return valid_mouse(button) && mouse_down_[button]; }
    bool mouse_pressed(int button) const { return valid_mouse(button) && mouse_pressed_[button]; }
    bool mouse_released(int button) const { return valid_mouse(button) && mouse_released_[button]; }

    f32 mouse_x() const { return mouse_x_; }
    f32 mouse_y() const { return mouse_y_; }
    f32 mouse_delta_x() const { return mouse_delta_x_; }
    f32 mouse_delta_y() const { return mouse_delta_y_; }
    f32 wheel_delta() const { return wheel_delta_; }

private:
    static bool valid_key(int key) { return key >= 0 && key < kMaxKeys; }
    static bool valid_mouse(int button) { return button >= 0 && button < kMaxMouseButtons; }

    bool key_down_[kMaxKeys] = {};
    bool key_pressed_[kMaxKeys] = {};
    bool key_released_[kMaxKeys] = {};
    bool mouse_down_[kMaxMouseButtons] = {};
    bool mouse_pressed_[kMaxMouseButtons] = {};
    bool mouse_released_[kMaxMouseButtons] = {};
    f32 mouse_x_ = 0.0f;
    f32 mouse_y_ = 0.0f;
    f32 mouse_delta_x_ = 0.0f;
    f32 mouse_delta_y_ = 0.0f;
    f32 wheel_delta_ = 0.0f;
    bool mouse_pos_valid_ = false;
};

}  // namespace octa
