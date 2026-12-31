#pragma once

#include "core/types.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace octa::audio {

enum class Status : u8 { Ok, InvalidArgument, TooLarge, Unsupported, DeviceError, WouldBlock, NoVoice };
const char *status_name(Status s);

struct AudioBuffer {
    u32 sample_rate = 44100;
    u16 channels = 1;
    std::vector<i16> samples;

    std::size_t frame_count() const { return channels ? samples.size() / channels : 0; }
    f64 duration_sec() const { return sample_rate ? static_cast<f64>(frame_count()) / sample_rate : 0.0; }
    void clear() { samples.clear(); }
};

// 线性插值重采样（纯函数）；target_channels=0 沿用源声道，支持 1<->2 声道转换
Status resample(const AudioBuffer &src, u32 target_rate, AudioBuffer &out,
                u16 target_channels = 0);

// RIFF/WAVE PCM8/PCM16 解析与写入
Status load_wav(const u8 *data, std::size_t len, AudioBuffer &out);
Status load_wav_file(const std::string &path, AudioBuffer &out);
Status write_wav(const AudioBuffer &buf, std::vector<u8> &out);

enum class Waveform : u8 { Sine, Square, Saw, Triangle, Noise };
struct Adsr {
    f64 attack = 0.005;
    f64 decay = 0.05;
    f32 sustain = 0.7f;
    f64 release = 0.1;
};
AudioBuffer synth_tone(Waveform wf, f64 freq_hz, f64 duration_sec, u32 sample_rate,
                       u16 channels = 1, Adsr env = {});

struct AudioHooks {
    std::function<void(AudioBuffer &)> post_mix;
    std::function<f32(f32 distance, f32 rolloff)> distance_gain;
    std::function<Status(const std::string &, AudioBuffer &)> decode_override;
};

constexpr u32 kMaxVoices = 64;

class AudioMixer {
public:
    explicit AudioMixer(std::size_t max_voices = kMaxVoices);
    AudioHooks hooks;

    Status decode(const std::string &path, AudioBuffer &out) const;
    u32 play(const AudioBuffer &buf, f32 volume = 1.0f, f32 pan = 0.0f, bool loop = false);
    u32 play_2d(const AudioBuffer &buf, f32 listener_x, f32 listener_y,
                f32 source_x, f32 source_y, f32 rolloff = 1.0f);
    Status stop(u32 voice_id);
    Status set_gain(u32 voice_id, f32 volume, f32 pan);
    Status set_fade(u32 voice_id, f32 fade_in_sec, f32 fade_out_sec);
    bool is_playing(u32 voice_id) const;
    u32 active_voices() const;
    void clear();

    // 把全部活动 voice 混音累加到 out（out 的 sample_rate/channels 决定目标格式）
    void mix(AudioBuffer &out);

private:
    struct Voice {
        u32 id = 0;
        AudioBuffer source;
        AudioBuffer prepared;
        u32 prepared_rate = 0;
        u16 prepared_channels = 0;
        f64 pos = 0.0;
        f32 volume = 1.0f;
        f32 pan = 0.0f;
        bool loop = false;
        bool active = false;
        f64 fade_in = 0.0;
        f64 fade_out = 0.0;
    };
    Voice *find(u32 id);
    const Voice *find(u32 id) const;

    std::vector<Voice> voices_;
    u32 next_id_ = 1;
};

class AudioDevice {
public:
    virtual ~AudioDevice() = default;
    virtual Status open(u32 sample_rate, u16 channels, std::size_t buffer_frames) = 0;
    virtual void close() = 0;
    virtual Status submit(const AudioBuffer &chunk) = 0;
    virtual bool is_open() const = 0;
};

class NullAudioDevice final : public AudioDevice {
public:
    Status open(u32 sample_rate, u16 channels, std::size_t buffer_frames) override;
    void close() override;
    Status submit(const AudioBuffer &chunk) override;
    bool is_open() const override { return open_; }
    u64 submitted_frames() const { return submitted_frames_; }

private:
    bool open_ = false;
    u64 submitted_frames_ = 0;
};

class WinMmAudioDevice final : public AudioDevice {
public:
    WinMmAudioDevice();
    ~WinMmAudioDevice() override;
    Status open(u32 sample_rate, u16 channels, std::size_t buffer_frames) override;
    void close() override;
    Status submit(const AudioBuffer &chunk) override;
    bool is_open() const override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class AudioEngine {
public:
    AudioEngine() = default;
    ~AudioEngine();
    AudioEngine(const AudioEngine &) = delete;
    AudioEngine &operator=(const AudioEngine &) = delete;

    // device 非空时由调用方拥有；为空时内部创建 WinMM 设备（不可用时回退 NullAudioDevice）
    Status open(AudioDevice *device = nullptr, u32 sample_rate = 44100, u16 channels = 2,
                std::size_t buffer_frames = 2048);
    void close();
    bool is_open() const { return open_; }
    Status load(const std::string &path, AudioBuffer &out) const;
    u32 play(const AudioBuffer &buf, f32 volume = 1.0f, f32 pan = 0.0f, bool loop = false);
    u32 play_2d(const AudioBuffer &buf, f32 listener_x, f32 listener_y,
                f32 source_x, f32 source_y, f32 rolloff = 1.0f);
    Status stop(u32 voice_id);
    // 推进一个缓冲块：清空 scratch、混音、交设备；无设备时仅推进混音器
    Status update();
    AudioMixer &mixer() { return mixer_; }
    AudioDevice *device() { return device_; }
    u32 sample_rate() const { return sample_rate_; }
    u16 channels() const { return channels_; }

private:
    std::unique_ptr<AudioDevice> owned_device_;
    AudioDevice *device_ = nullptr;
    AudioMixer mixer_;
    AudioBuffer scratch_;
    u32 sample_rate_ = 44100;
    u16 channels_ = 2;
    std::size_t buffer_frames_ = 2048;
    bool open_ = false;
};

}  // namespace octa::audio
