#include "video/video.h"

#include <chrono>
#include <cmath>

namespace octa::video {

VideoPlayer::VideoPlayer() = default;
VideoPlayer::~VideoPlayer() = default;

bool VideoPlayer::clock_now(double &out)
{
    const auto tp = std::chrono::steady_clock::now().time_since_epoch();
    out = std::chrono::duration<double>(tp).count();
    return true;
}

double VideoPlayer::now() const
{
    if (hooks_ && hooks_->clock_override) {
        const double t = hooks_->clock_override();
        if (std::isfinite(t)) return t;
    }
    double t = 0.0;
    if (clock_now(t)) return t;
    return 0.0;
}

bool VideoPlayer::set_source(FrameSource *src)
{
    source_ = src;
    has_pending_ = false;
    pending_.clear();
    state_ = PlayerState::Stopped;
    stats_ = PlayerStats{};
    base_clock_ = 0.0;
    base_media_ = 0.0;
    return src != nullptr;
}

void VideoPlayer::set_output(VideoOutput *out)
{
    output_ = out;
}

void VideoPlayer::set_hooks(const VideoHooks *hooks)
{
    hooks_ = hooks;
}

void VideoPlayer::configure(const PlayerDesc &desc)
{
    desc_ = desc;
    if (!std::isfinite(desc_.speed) || desc_.speed <= 0.0) desc_.speed = 1.0;
    if (desc_.speed > 100.0) desc_.speed = 100.0;
}

void VideoPlayer::play()
{
    if (!source_) return;
    const double t = now();
    base_clock_ = std::isfinite(t) ? t : 0.0;
    base_media_ = stats_.current_time;
    state_ = PlayerState::Playing;
}

void VideoPlayer::pause()
{
    if (state_ == PlayerState::Playing) state_ = PlayerState::Paused;
}

void VideoPlayer::stop()
{
    if (source_) source_->reset();
    has_pending_ = false;
    pending_.clear();
    state_ = PlayerState::Stopped;
    stats_ = PlayerStats{};
    base_clock_ = 0.0;
    base_media_ = 0.0;
}

bool VideoPlayer::seek(double seconds)
{
    if (!source_ || !std::isfinite(seconds)) return false;
    if (seconds < 0.0) seconds = 0.0;
    const double dur = source_->duration();
    if (std::isfinite(dur) && dur > 0.0 && seconds > dur) seconds = dur;
    if (!source_->seek(seconds)) return false;
    has_pending_ = false;
    pending_.clear();
    stats_.current_time = seconds;
    stats_.ended = false;
    base_media_ = seconds;
    base_clock_ = state_ == PlayerState::Playing ? now() : 0.0;
    return true;
}

FrameStatus VideoPlayer::update(double now_sec)
{
    if (!std::isfinite(now_sec)) return FrameStatus::InvalidArgument;
    if (state_ != PlayerState::Playing) return FrameStatus::Ok;
    if (!source_ || !output_) return FrameStatus::InvalidArgument;

    const double speed = (std::isfinite(desc_.speed) && desc_.speed > 0.0) ? desc_.speed : 1.0;
    constexpr int kMaxSteps = 8;
    int resets = 0;

    for (int step = 0; step < kMaxSteps; ++step) {
        if (!has_pending_) {
            const FrameStatus st = source_->next_frame(pending_);
            if (st == FrameStatus::EndOfStream) {
                if (desc_.loop && resets < 1) {
                    source_->reset();
                    ++resets;
                    stats_.current_time = 0.0;
                    base_media_ = 0.0;
                    base_clock_ = now_sec;
                    continue;
                }
                stats_.ended = true;
                state_ = PlayerState::Paused;
                return FrameStatus::EndOfStream;
            }
            if (st != FrameStatus::Ok) return st;
            if (!pending_.valid()) return FrameStatus::Error;
            ++stats_.frames_decoded;
            has_pending_ = true;
        }

        const double ts = pending_.timestamp_sec;
        const double due = base_clock_ + (ts - base_media_) / speed;
        if (!std::isfinite(due)) return FrameStatus::Error;
        if (due > now_sec + 1e-9) return FrameStatus::Ok;

        const double fps = source_->frame_rate();
        const double frame_dur = (std::isfinite(fps) && fps > 0.0) ? (1.0 / fps) / speed : 0.0;
        const double late = now_sec - due;
        const bool drop = desc_.drop_late_frames && frame_dur > 0.0 && late > frame_dur * 1.5;
        if (drop) {
            ++stats_.frames_dropped;
            stats_.current_time = ts;
            has_pending_ = false;
            pending_.clear();
            continue;
        }

        VideoFrame frame = std::move(pending_);
        has_pending_ = false;
        pending_.clear();
        stats_.current_time = ts;

        if (hooks_ && hooks_->post_process) {
            if (!hooks_->post_process(frame) || !frame.valid()) {
                ++stats_.frames_dropped;
                continue;
            }
        }
        if (!output_->present(frame)) {
            ++stats_.frames_dropped;
            return FrameStatus::Error;
        }
        ++stats_.frames_presented;
    }
    return FrameStatus::Ok;
}

}  // namespace octa::video
