#include "core/frame_clock.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace octa {

namespace {
constexpr f64 kMaxFrameMs = 200.0;
}

FrameClock::FrameClock(f64 fixed_step, i32 max_fps)
    : fixed_step_(fixed_step > 0.0 ? fixed_step : 1.0 / 60.0), max_fps_(max_fps)
{
}

f64 FrameClock::now_sec()
{
    using clock = std::chrono::steady_clock;
    const auto t = clock::now().time_since_epoch();
    return static_cast<f64>(std::chrono::duration_cast<std::chrono::nanoseconds>(t).count()) *
           1e-9;
}

void FrameClock::reset()
{
    accumulator_ = 0.0;
    time_sec_ = 0.0;
    has_last_ = false;
    frame_index_ = 0;
    fixed_steps_total_ = 0;
    limit_error_us_ = 0;
    has_limit_frame_ = false;
    fps_history_.fill(0.0f);
    history_head_ = 0;
    history_count_ = 0;
}

void FrameClock::set_fixed_step(f64 step)
{
    if (step > 0.0) fixed_step_ = step;
}

void FrameClock::set_max_fps(i32 fps)
{
    max_fps_ = fps > 0 ? fps : 0;
    has_limit_frame_ = false;
    limit_error_us_ = 0;
}

f32 FrameClock::average_fps() const
{
    if (history_count_ == 0) return 0.0f;
    f64 sum = 0.0;
    for (u32 i = 0; i < history_count_; ++i) sum += fps_history_[i];
    return static_cast<f32>(sum / history_count_);
}

FrameClock::State FrameClock::feed(f64 elapsed_ms)
{
    State st;
    if (elapsed_ms < 0.0) elapsed_ms = 0.0;
    if (elapsed_ms > kMaxFrameMs) elapsed_ms = kMaxFrameMs;
    const f64 dt_real = elapsed_ms * 0.001;
    accumulator_ += dt_real;
    const u32 steps = static_cast<u32>(std::floor(accumulator_ / fixed_step_));
    accumulator_ -= static_cast<f64>(steps) * fixed_step_;
    st.fixed_steps = steps;
    st.dt_sec = static_cast<f64>(steps) * fixed_step_;
    time_sec_ += st.dt_sec;
    st.time_sec = time_sec_;
    st.frame_index = ++frame_index_;
    fixed_steps_total_ += steps;
    const f32 inst_fps = dt_real > 0.0 ? static_cast<f32>(1.0 / dt_real) : 0.0f;
    fps_history_[history_head_] = inst_fps;
    history_head_ = (history_head_ + 1) % fps_history_.size();
    if (history_count_ < fps_history_.size()) ++history_count_;
    st.fps = average_fps();
    return st;
}

FrameClock::State FrameClock::tick()
{
    const f64 now = now_sec();
    f64 elapsed_ms = 0.0;
    if (has_last_) elapsed_ms = (now - last_now_sec_) * 1000.0;
    last_now_sec_ = now;
    has_last_ = true;
    return feed(elapsed_ms);
}

bool FrameClock::limit_frame(f64 &wait_us_out)
{
    wait_us_out = 0.0;
    if (max_fps_ <= 0) return true;
    const i64 now_us = static_cast<i64>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    if (!has_limit_frame_) {
        has_limit_frame_ = true;
        last_frame_us_ = now_us;
        return true;
    }
    const i64 target_us = 1000000LL / max_fps_;
    const i64 elapsed_us = now_us - last_frame_us_;
    // 整数误差累积：this error keeps long-run frame pacing from drifting
    const i64 remaining_us = target_us - elapsed_us - limit_error_us_;
    if (remaining_us > 0) {
        wait_us_out = static_cast<f64>(remaining_us);
        return false;
    }
    limit_error_us_ += -remaining_us;
    last_frame_us_ = now_us;
    return true;
}

}  // namespace octa
