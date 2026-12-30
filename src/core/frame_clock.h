#pragma once

#include "core/types.h"

#include <array>

namespace octa {

// 单调时钟 + 固定步长累积 + 整数误差限帧 + 60 帧 FPS 历史环
class FrameClock {
public:
    struct State {
        f64 time_sec = 0.0;
        f64 dt_sec = 0.0;
        u32 frame_index = 0;
        f32 fps = 0.0;
        u32 fixed_steps = 0;
    };

    explicit FrameClock(f64 fixed_step = 1.0 / 60.0, i32 max_fps = 0);

    static f64 now_sec();

    // 由单调时钟自动采样 elapsed_ms 并推进固定步长/FPS 统计
    State tick();
    // 纯逻辑推进（供 self-test 用确定性时间序列驱动）
    State feed(f64 elapsed_ms);

    // 整数误差累积限帧：返回本次是否到达目标帧时刻，并输出应等待的微秒数
    bool limit_frame(f64 &wait_us_out);
    void reset();

    void set_fixed_step(f64 step);
    void set_max_fps(i32 fps);
    i32 max_fps() const { return max_fps_; }
    f32 average_fps() const;
    f64 accumulator() const { return accumulator_; }
    f64 time_sec() const { return time_sec_; }
    u32 frame_index() const { return frame_index_; }
    u32 history_count() const { return history_count_; }

private:
    f64 fixed_step_ = 1.0 / 60.0;
    f64 accumulator_ = 0.0;
    f64 time_sec_ = 0.0;
    f64 last_now_sec_ = 0.0;
    bool has_last_ = false;
    i32 max_fps_ = 0;
    u32 frame_index_ = 0;
    u32 fixed_steps_total_ = 0;

    i64 limit_error_us_ = 0;
    i64 last_frame_us_ = 0;
    bool has_limit_frame_ = false;

    std::array<f32, 60> fps_history_{};
    u32 history_head_ = 0;
    u32 history_count_ = 0;
};

}  // namespace octa
