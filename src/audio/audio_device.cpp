#include "audio/audio.h"

#include <algorithm>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>
#endif

namespace octa::audio {

Status NullAudioDevice::open(u32 sample_rate, u16 channels, std::size_t buffer_frames)
{
    if (sample_rate == 0 || channels == 0 || buffer_frames == 0) return Status::InvalidArgument;
    open_ = true;
    submitted_frames_ = 0;
    return Status::Ok;
}

void NullAudioDevice::close()
{
    open_ = false;
}

Status NullAudioDevice::submit(const AudioBuffer &chunk)
{
    if (!open_) return Status::DeviceError;
    submitted_frames_ += chunk.frame_count();
    return Status::Ok;
}

#ifdef _WIN32
namespace {

struct WaveSlot {
    WAVEHDR hdr{};
    std::vector<u8> data;
    bool in_use = false;
};

}  // namespace
#endif

struct WinMmAudioDevice::Impl {
    std::uintptr_t handle = 0;
    u32 sample_rate = 44100;
    u16 channels = 2;
    std::size_t buffer_bytes = 0;
#ifdef _WIN32
    std::vector<WaveSlot> slots;
#endif
};

WinMmAudioDevice::WinMmAudioDevice() : impl_(new Impl()) {}

WinMmAudioDevice::~WinMmAudioDevice()
{
    close();
}

bool WinMmAudioDevice::is_open() const
{
    return impl_ && impl_->handle != 0;
}

Status WinMmAudioDevice::open(u32 sample_rate, u16 channels, std::size_t buffer_frames)
{
    close();
    if (sample_rate == 0 || sample_rate > 192000 || channels == 0 || channels > 2 ||
        buffer_frames == 0 || buffer_frames > 65536)
        return Status::InvalidArgument;
#ifdef _WIN32
    WAVEFORMATEX wfx{};
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nChannels = channels;
    wfx.nSamplesPerSec = sample_rate;
    wfx.wBitsPerSample = 16;
    wfx.nBlockAlign = static_cast<WORD>(channels * 2);
    wfx.nAvgBytesPerSec = sample_rate * channels * 2;
    HWAVEOUT hwo = nullptr;
    if (waveOutOpen(&hwo, WAVE_MAPPER, &wfx, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR)
        return Status::DeviceError;
    impl_->handle = reinterpret_cast<std::uintptr_t>(hwo);
#else
    (void)sample_rate; (void)channels; (void)buffer_frames;
    return Status::Unsupported;
#endif
    impl_->sample_rate = sample_rate;
    impl_->channels = channels;
    impl_->buffer_bytes = buffer_frames * channels * 2;
#ifdef _WIN32
    impl_->slots.resize(4);
    for (auto &s : impl_->slots) s.data.resize(impl_->buffer_bytes);
#endif
    return Status::Ok;
}

Status WinMmAudioDevice::submit(const AudioBuffer &chunk)
{
    if (!is_open()) return Status::DeviceError;
    if (chunk.sample_rate != impl_->sample_rate || chunk.channels != impl_->channels)
        return Status::InvalidArgument;
    const std::size_t bytes = chunk.samples.size() * 2;
    if (bytes == 0 || bytes > impl_->buffer_bytes) return Status::TooLarge;
#ifdef _WIN32
    HWAVEOUT hwo = reinterpret_cast<HWAVEOUT>(impl_->handle);
    WaveSlot *free_slot = nullptr;
    for (auto &s : impl_->slots) {
        if (s.in_use && (s.hdr.dwFlags & WHDR_DONE) != 0) {
            waveOutUnprepareHeader(hwo, &s.hdr, sizeof(s.hdr));
            s.in_use = false;
        }
        if (!s.in_use && !free_slot) free_slot = &s;
    }
    if (!free_slot) return Status::WouldBlock;
    std::memcpy(free_slot->data.data(), chunk.samples.data(), bytes);
    std::memset(&free_slot->hdr, 0, sizeof(free_slot->hdr));
    free_slot->hdr.lpData = reinterpret_cast<LPSTR>(free_slot->data.data());
    free_slot->hdr.dwBufferLength = static_cast<DWORD>(bytes);
    if (waveOutPrepareHeader(hwo, &free_slot->hdr, sizeof(free_slot->hdr)) != MMSYSERR_NOERROR)
        return Status::DeviceError;
    if (waveOutWrite(hwo, &free_slot->hdr, sizeof(free_slot->hdr)) != MMSYSERR_NOERROR) {
        waveOutUnprepareHeader(hwo, &free_slot->hdr, sizeof(free_slot->hdr));
        return Status::DeviceError;
    }
    free_slot->in_use = true;
#endif
    return Status::Ok;
}

void WinMmAudioDevice::close()
{
    if (!impl_) return;
    if (impl_->handle != 0) {
#ifdef _WIN32
        HWAVEOUT hwo = reinterpret_cast<HWAVEOUT>(impl_->handle);
        waveOutReset(hwo);
        for (auto &s : impl_->slots) {
            if (s.in_use) {
                for (int i = 0; i < 50 && (s.hdr.dwFlags & WHDR_DONE) == 0; ++i)
                    Sleep(2);
                waveOutUnprepareHeader(hwo, &s.hdr, sizeof(s.hdr));
                s.in_use = false;
            }
        }
        waveOutClose(hwo);
#endif
        impl_->handle = 0;
    }
#ifdef _WIN32
    impl_->slots.clear();
#endif
}

AudioEngine::~AudioEngine()
{
    close();
}

Status AudioEngine::open(AudioDevice *device, u32 sample_rate, u16 channels,
                         std::size_t buffer_frames)
{
    close();
    if (sample_rate == 0 || channels == 0 || channels > 2 || buffer_frames == 0)
        return Status::InvalidArgument;
    audio::Status st = Status::Ok;
    if (device) {
        device_ = device;
        st = device_->open(sample_rate, channels, buffer_frames);
    } else {
        auto winmm = std::make_unique<WinMmAudioDevice>();
        st = winmm->open(sample_rate, channels, buffer_frames);
        if (st == Status::Ok) {
            owned_device_ = std::move(winmm);
            device_ = owned_device_.get();
        } else {
            auto null_dev = std::make_unique<NullAudioDevice>();
            st = null_dev->open(sample_rate, channels, buffer_frames);
            owned_device_ = std::move(null_dev);
            device_ = owned_device_.get();
        }
    }
    if (st != Status::Ok) {
        owned_device_.reset();
        device_ = nullptr;
        return st;
    }
    sample_rate_ = sample_rate;
    channels_ = channels;
    buffer_frames_ = buffer_frames;
    scratch_.sample_rate = sample_rate;
    scratch_.channels = channels;
    scratch_.samples.assign(buffer_frames * channels, 0);
    mixer_.clear();
    open_ = true;
    return Status::Ok;
}

void AudioEngine::close()
{
    open_ = false;
    mixer_.clear();
    if (device_) device_->close();
    device_ = nullptr;
    owned_device_.reset();
    scratch_.clear();
}

Status AudioEngine::load(const std::string &path, AudioBuffer &out) const
{
    return mixer_.decode(path, out);
}

u32 AudioEngine::play(const AudioBuffer &buf, f32 volume, f32 pan, bool loop)
{
    return open_ ? mixer_.play(buf, volume, pan, loop) : 0;
}

u32 AudioEngine::play_2d(const AudioBuffer &buf, f32 lx, f32 ly, f32 sx, f32 sy, f32 rolloff)
{
    return open_ ? mixer_.play_2d(buf, lx, ly, sx, sy, rolloff) : 0;
}

Status AudioEngine::stop(u32 voice_id)
{
    return open_ ? mixer_.stop(voice_id) : Status::DeviceError;
}

Status AudioEngine::update()
{
    if (!open_) return Status::DeviceError;
    std::fill(scratch_.samples.begin(), scratch_.samples.end(), 0);
    mixer_.mix(scratch_);
    return device_ ? device_->submit(scratch_) : Status::Ok;
}

}  // namespace octa::audio
