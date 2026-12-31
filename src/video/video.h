#pragma once

#include "core/types.h"
#include "resource/vfs.h"

#include <array>
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace octa::video {

// YUV420P/YUV422P/YUV444P：三平面 Y/U/V；NV12：两平面 Y + 交错 UV（linesize[1] 为字节行距）
enum class PixelFormat : u8 {
    RGBA8 = 0,
    RGB24 = 1,
    YUV420P = 2,
    YUV422P = 3,
    YUV444P = 4,
    NV12 = 5
};
enum class FrameStatus : u8 { Ok = 0, EndOfStream, Error, InvalidArgument, Unsupported };
enum class ColorMatrix : u8 { BT601 = 0, BT709 = 1 };
enum class ColorRange : u8 { Limited = 0, Full = 1 };
enum class ScaleFilter : u8 { Nearest = 0, Bilinear = 1 };

const char *pixel_format_name(PixelFormat f);
const char *frame_status_name(FrameStatus s);
u32 pixel_format_channels(PixelFormat f);
u32 pixel_format_bytes_per_pixel(PixelFormat f);
bool pixel_format_is_yuv(PixelFormat f);
// 色度子采样因子：420→(2,2)，422→(2,1)，444→(1,1)，NV12→(2,2)；非 YUV 返回 false
bool pixel_format_subsampling(PixelFormat f, u32 &sub_x, u32 &sub_y);

// 帧数据：packed 格式单平面（stride=linesize[0]）；YUV 多平面连续存放（见各格式说明）
struct VideoFrame {
    u32 width = 0;
    u32 height = 0;
    PixelFormat format = PixelFormat::RGBA8;
    std::array<u32, 3> linesize{};
    std::array<std::size_t, 3> plane_offset{};
    std::vector<u8> data;
    i64 pts = 0;
    double timestamp_sec = 0.0;

    bool valid() const;
    u32 plane_count() const;
    u32 plane_width(int plane) const;
    u32 plane_height(int plane) const;
    const u8 *plane_data(int plane) const;
    u8 *plane_data(int plane);
    void clear();
};

FrameStatus allocate_frame(u32 width, u32 height, PixelFormat format, VideoFrame &out);

struct ConvertOptions {
    ColorMatrix matrix = ColorMatrix::BT601;
    ColorRange range = ColorRange::Limited;
    bool bilinear_chroma = false;
};

// 任意 YUV 布局（YUV420P/422P/444P/NV12）→ RGBA8；yuv420p_to_rgba8 为 YUV420P 版本
FrameStatus yuv_to_rgba8(const VideoFrame &src, VideoFrame &dst, const ConvertOptions &opt = {});
FrameStatus yuv420p_to_rgba8(const VideoFrame &src, VideoFrame &dst, const ConvertOptions &opt = {});
FrameStatus rgb24_to_rgba8(const VideoFrame &src, VideoFrame &dst);
FrameStatus rgba8_to_rgb24(const VideoFrame &src, VideoFrame &dst);
// RGBA8 → 指定 YUV 布局（BT.601/709 × Limited/Full，按目标子采样块平均色度）
FrameStatus rgba8_to_yuv(const VideoFrame &src, PixelFormat dst_format, VideoFrame &dst,
                         const ConvertOptions &opt = {});
FrameStatus convert_frame(const VideoFrame &src, PixelFormat dst_format, VideoFrame &dst,
                          const ConvertOptions &opt = {});
// 缩放：支持 packed 与全部 YUV 布局（YUV 各平面独立重采样，NV12 交错 UV 双分量插值）
FrameStatus resize_frame(const VideoFrame &src, u32 dst_w, u32 dst_h, ScaleFilter filter,
                         VideoFrame &dst);
// 裁剪：packed 与全部 YUV 布局（任意坐标/尺寸，YUV 色度按最近样本映射）
FrameStatus crop_frame(const VideoFrame &src, u32 x, u32 y, u32 w, u32 h, VideoFrame &dst);

struct VideoHooks {
    // 自定义解码（ImageSequenceSource 读取字节后调用）；返回 false 拒绝
    std::function<bool(const std::vector<u8> &, const std::string &, VideoFrame &)> decode_override;
    // 输出前后处理（VideoPlayer 调用）；返回 false 丢弃该帧
    std::function<bool(VideoFrame &)> post_process;
    // 时钟时间源（秒）；默认 std::chrono::steady_clock
    std::function<double()> clock_override;
};

class FrameSource {
public:
    virtual ~FrameSource() = default;
    virtual FrameStatus next_frame(VideoFrame &out) = 0;
    virtual bool seek(double seconds) = 0;
    virtual void reset() = 0;
    virtual double duration() const = 0;
    virtual double frame_rate() const = 0;
    virtual u32 width() const = 0;
    virtual u32 height() const = 0;
};

struct ImageSequenceDesc {
    resource::Vfs *vfs = nullptr;
    std::vector<std::string> frames;
    double frame_rate = 24.0;
};

bool expand_sequence_paths(const std::string &prefix, int first, int count, int digits,
                           const std::string &ext, std::vector<std::string> &out);

class ImageSequenceSource : public FrameSource {
public:
    ImageSequenceSource();
    explicit ImageSequenceSource(const ImageSequenceDesc &desc, VideoHooks *hooks = nullptr);

    bool open(const ImageSequenceDesc &desc, VideoHooks *hooks = nullptr);
    FrameStatus next_frame(VideoFrame &out) override;
    bool seek(double seconds) override;
    void reset() override;
    double duration() const override;
    double frame_rate() const override;
    u32 width() const override;
    u32 height() const override;

    int frame_count() const;
    int current_index() const;

private:
    ImageSequenceDesc desc_;
    VideoHooks *hooks_ = nullptr;
    int index_ = 0;
    u32 width_ = 0;
    u32 height_ = 0;
};

// YUV4MPEG2 (.y4m) 无压缩视频源：支持 C420/C420jpeg/C420mpeg2/C420paldv/C422/C444 8-bit
class Y4mSource : public FrameSource {
public:
    Y4mSource();
    // VFS 非空走 VFS 读取；为空按本地文件路径
    bool open(const std::string &path, resource::Vfs *vfs = nullptr);
    bool open_memory(const std::vector<u8> &data);
    FrameStatus next_frame(VideoFrame &out) override;
    bool seek(double seconds) override;
    void reset() override;
    double duration() const override;
    double frame_rate() const override;
    u32 width() const override;
    u32 height() const override;
    PixelFormat format() const;
    u32 frame_count() const;
    int current_index() const;

private:
    std::vector<u8> data_;
    std::vector<std::size_t> frame_offsets_;
    std::size_t frame_bytes_ = 0;
    u32 width_ = 0;
    u32 height_ = 0;
    PixelFormat format_ = PixelFormat::YUV420P;
    double frame_rate_ = 25.0;
    int index_ = 0;
    bool opened_ = false;
};

// MJPEG-in-AVI (RIFF AVI, MJPG 视频流) 视频源：JPEG 帧经 hooks->decode_override 或资源解码器（WIC）解码为 RGBA8
class MjpegAviSource : public FrameSource {
public:
    MjpegAviSource();
    bool open(const std::string &path, resource::Vfs *vfs = nullptr, VideoHooks *hooks = nullptr);
    bool open_memory(const std::vector<u8> &data, VideoHooks *hooks = nullptr);
    FrameStatus next_frame(VideoFrame &out) override;
    bool seek(double seconds) override;
    void reset() override;
    double duration() const override;
    double frame_rate() const override;
    u32 width() const override;
    u32 height() const override;
    u32 frame_count() const;
    int current_index() const;

private:
    struct FrameSlice {
        std::size_t offset = 0;
        std::size_t size = 0;
    };
    std::vector<u8> data_;
    std::vector<FrameSlice> frames_;
    VideoHooks *hooks_ = nullptr;
    u32 width_ = 0;
    u32 height_ = 0;
    double frame_rate_ = 25.0;
    int index_ = 0;
    bool opened_ = false;
};

struct SyntheticDesc {
    u32 width = 64;
    u32 height = 36;
    double frame_rate = 30.0;
    u32 frame_count = 30;
    PixelFormat format = PixelFormat::RGBA8;
    bool loop = false;
};

class SyntheticFrameSource : public FrameSource {
public:
    explicit SyntheticFrameSource(const SyntheticDesc &desc = SyntheticDesc());

    bool configure(const SyntheticDesc &desc);
    FrameStatus render_frame(u32 frame, VideoFrame &out) const;
    FrameStatus next_frame(VideoFrame &out) override;
    bool seek(double seconds) override;
    void reset() override;
    double duration() const override;
    double frame_rate() const override;
    u32 width() const override;
    u32 height() const override;
    u32 frame_count() const;
    int current_index() const;

private:
    SyntheticDesc desc_;
    u32 next_ = 0;
    u64 emitted_ = 0;
    bool valid_ = true;
};

class VideoOutput {
public:
    virtual ~VideoOutput() = default;
    virtual bool present(const VideoFrame &frame) = 0;
    virtual void close() {}
};

// 回调输出：把帧交给调用方函数（上屏/上传纹理/编码等由回调实现，不引入 RHI 依赖）
class CallbackVideoOutput : public VideoOutput {
public:
    using Callback = std::function<bool(const VideoFrame &)>;
    CallbackVideoOutput() = default;
    explicit CallbackVideoOutput(Callback cb) : callback_(std::move(cb)) {}
    void set_callback(Callback cb) { callback_ = std::move(cb); }
    bool present(const VideoFrame &frame) override
    {
        if (!frame.valid()) return false;
        if (callback_ && !callback_(frame)) return false;
        ++presented_;
        return true;
    }
    u64 presented() const { return presented_; }

private:
    Callback callback_;
    u64 presented_ = 0;
};

class NullVideoOutput : public VideoOutput {
public:
    bool present(const VideoFrame &frame) override;
    void close() override;
    void reset();

    u64 presented() const { return presented_; }
    u32 last_width() const { return width_; }
    u32 last_height() const { return height_; }
    PixelFormat last_format() const { return format_; }
    double last_timestamp() const { return timestamp_; }

private:
    u64 presented_ = 0;
    u32 width_ = 0;
    u32 height_ = 0;
    PixelFormat format_ = PixelFormat::RGBA8;
    double timestamp_ = 0.0;
};

enum class PlayerState : u8 { Stopped = 0, Playing = 1, Paused = 2 };

struct PlayerDesc {
    bool loop = false;
    bool drop_late_frames = false;
    double speed = 1.0;
};

struct PlayerStats {
    u64 frames_presented = 0;
    u64 frames_dropped = 0;
    u64 frames_decoded = 0;
    double current_time = 0.0;
    bool ended = false;
};

class VideoPlayer {
public:
    VideoPlayer();
    ~VideoPlayer();
    VideoPlayer(const VideoPlayer &) = delete;
    VideoPlayer &operator=(const VideoPlayer &) = delete;

    bool set_source(FrameSource *src);
    void set_output(VideoOutput *out);
    void set_hooks(const VideoHooks *hooks);
    void configure(const PlayerDesc &desc);

    void play();
    void pause();
    void stop();
    bool seek(double seconds);
    FrameStatus update(double now_sec);

    PlayerState state() const { return state_; }
    double current_time() const { return stats_.current_time; }
    const PlayerStats &stats() const { return stats_; }

private:
    double now() const;
    static bool clock_now(double &out);

    FrameSource *source_ = nullptr;
    VideoOutput *output_ = nullptr;
    const VideoHooks *hooks_ = nullptr;
    PlayerDesc desc_;
    PlayerState state_ = PlayerState::Stopped;
    PlayerStats stats_;
    double base_clock_ = 0.0;
    double base_media_ = 0.0;
    VideoFrame pending_;
    bool has_pending_ = false;
};

}  // namespace octa::video
