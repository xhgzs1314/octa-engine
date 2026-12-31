#include "audio/audio.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace octa::audio {

namespace {

constexpr i16 clamp_i16(i64 v)
{
    return static_cast<i16>(v < -32768 ? -32768 : (v > 32767 ? 32767 : v));
}

f32 clamp_f32(f32 v, f32 lo, f32 hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

u16 le_u16(const u8 *p)
{
    return static_cast<u16>(static_cast<u16>(p[0]) | (static_cast<u16>(p[1]) << 8));
}

u32 le_u32(const u8 *p)
{
    return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
           (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
}

void put_le16(std::vector<u8> &out, u16 v)
{
    out.push_back(static_cast<u8>(v & 0xFF));
    out.push_back(static_cast<u8>((v >> 8) & 0xFF));
}

void put_le32(std::vector<u8> &out, u32 v)
{
    out.push_back(static_cast<u8>(v & 0xFF));
    out.push_back(static_cast<u8>((v >> 8) & 0xFF));
    out.push_back(static_cast<u8>((v >> 16) & 0xFF));
    out.push_back(static_cast<u8>((v >> 24) & 0xFF));
}

}  // namespace

const char *status_name(Status s)
{
    switch (s) {
        case Status::Ok: return "ok";
        case Status::InvalidArgument: return "invalid_argument";
        case Status::TooLarge: return "too_large";
        case Status::Unsupported: return "unsupported";
        case Status::DeviceError: return "device_error";
        case Status::WouldBlock: return "would_block";
        case Status::NoVoice: return "no_voice";
    }
    return "unknown";
}

namespace {

f64 sample_channel(const AudioBuffer &src, std::size_t frame, u16 ch)
{
    if (src.channels == 1) return static_cast<f64>(src.samples[frame]);
    return static_cast<f64>(src.samples[frame * 2 + ch]);
}

}  // namespace

Status resample(const AudioBuffer &src, u32 target_rate, AudioBuffer &out, u16 target_channels)
{
    if (target_rate == 0 || target_rate > 384000 || src.sample_rate == 0 ||
        src.channels == 0 || src.channels > 2 || src.samples.empty())
        return Status::InvalidArgument;
    const u16 dst_ch = target_channels ? target_channels : src.channels;
    if (dst_ch == 0 || dst_ch > 2) return Status::InvalidArgument;
    if (target_rate == src.sample_rate && dst_ch == src.channels) {
        out = src;
        return Status::Ok;
    }
    const std::size_t src_frames = src.frame_count();
    const f64 ratio = static_cast<f64>(src.sample_rate) / static_cast<f64>(target_rate);
    const std::size_t out_frames = std::max<std::size_t>(
        1, static_cast<std::size_t>(static_cast<f64>(src_frames) / ratio + 0.5));
    out.sample_rate = target_rate;
    out.channels = dst_ch;
    out.samples.assign(out_frames * dst_ch, 0);
    for (std::size_t i = 0; i < out_frames; ++i) {
        f64 pos = static_cast<f64>(i) * ratio;
        std::size_t a = static_cast<std::size_t>(pos);
        if (a >= src_frames) a = src_frames - 1;
        std::size_t b = std::min(a + 1, src_frames - 1);
        f64 t = pos - static_cast<f64>(a);
        for (u16 c = 0; c < dst_ch; ++c) {
            f64 v = 0.0;
            if (dst_ch == 1 && src.channels == 2) {
                v = ((sample_channel(src, a, 0) * (1.0 - t) + sample_channel(src, b, 0) * t) +
                     (sample_channel(src, a, 1) * (1.0 - t) + sample_channel(src, b, 1) * t)) * 0.5;
            } else {
                u16 sc = (src.channels == 1) ? 0 : c;
                v = sample_channel(src, a, sc) * (1.0 - t) + sample_channel(src, b, sc) * t;
            }
            out.samples[i * dst_ch + c] = clamp_i16(static_cast<i64>(v));
        }
    }
    return Status::Ok;
}

Status load_wav(const u8 *data, std::size_t len, AudioBuffer &out)
{
    if (!data || len < 44) return Status::InvalidArgument;
    if (std::memcmp(data, "RIFF", 4) != 0 || std::memcmp(data + 8, "WAVE", 4) != 0)
        return Status::InvalidArgument;
    const u32 riff_size = le_u32(data + 4);
    if (static_cast<u64>(riff_size) + 8ull > static_cast<u64>(len))
        return Status::InvalidArgument;
    const std::size_t riff_end = static_cast<std::size_t>(riff_size) + 8;
    u16 format = 0, channels = 0, bits = 0, block_align = 0;
    u32 sample_rate = 0, byte_rate = 0;
    const u8 *pcm = nullptr;
    std::size_t pcm_len = 0;
    std::size_t pos = 12;
    while (pos + 8 <= riff_end) {
        const char *id = reinterpret_cast<const char *>(data + pos);
        u32 size = le_u32(data + pos + 4);
        std::size_t body = pos + 8;
        if (static_cast<u64>(body) + size > riff_end) return Status::InvalidArgument;
        if (std::memcmp(id, "fmt ", 4) == 0) {
            if (size < 16) return Status::InvalidArgument;
            format = le_u16(data + body);
            channels = le_u16(data + body + 2);
            sample_rate = le_u32(data + body + 4);
            byte_rate = le_u32(data + body + 8);
            block_align = le_u16(data + body + 12);
            bits = le_u16(data + body + 14);
        } else if (std::memcmp(id, "data", 4) == 0) {
            pcm = data + body;
            pcm_len = size;
        }
        std::size_t step = body + size;
        if (step < riff_end && (size & 1u)) ++step;
        pos = step;
    }
    if (format != 1) return Status::Unsupported;
    if (channels == 0 || channels > 2 || sample_rate == 0 || sample_rate > 384000)
        return Status::InvalidArgument;
    if (bits != 8 && bits != 16) return Status::Unsupported;
    if (block_align != channels * (bits / 8) || byte_rate != sample_rate * block_align)
        return Status::InvalidArgument;
    if (!pcm || pcm_len == 0) return Status::InvalidArgument;
    const std::size_t frames = pcm_len / block_align;
    if (frames == 0) return Status::InvalidArgument;
    out.sample_rate = sample_rate;
    out.channels = channels;
    out.samples.assign(frames * channels, 0);
    for (std::size_t i = 0; i < frames * channels; ++i) {
        if (bits == 8) {
            out.samples[i] = static_cast<i16>((static_cast<int>(pcm[i]) - 128) * 256);
        } else {
            out.samples[i] = static_cast<i16>(
                static_cast<u16>(static_cast<u16>(pcm[i * 2]) | (static_cast<u16>(pcm[i * 2 + 1]) << 8)));
        }
    }
    return Status::Ok;
}

Status load_wav_file(const std::string &path, AudioBuffer &out)
{
    std::FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) return Status::InvalidArgument;
    if (std::fseek(f, 0, SEEK_END) != 0) { std::fclose(f); return Status::InvalidArgument; }
    long size = std::ftell(f);
    if (size <= 0 || size > 64 * 1024 * 1024) { std::fclose(f); return Status::TooLarge; }
    std::rewind(f);
    std::vector<u8> raw(static_cast<std::size_t>(size));
    std::size_t got = std::fread(raw.data(), 1, raw.size(), f);
    std::fclose(f);
    if (got != raw.size()) return Status::InvalidArgument;
    return load_wav(raw.data(), raw.size(), out);
}

Status write_wav(const AudioBuffer &buf, std::vector<u8> &out)
{
    if (buf.sample_rate == 0 || buf.channels == 0 || buf.channels > 2 ||
        buf.samples.empty() || buf.samples.size() % buf.channels != 0)
        return Status::InvalidArgument;
    const u32 data_bytes = static_cast<u32>(buf.samples.size() * 2);
    out.clear();
    out.reserve(44 + data_bytes);
    out.insert(out.end(), {'R', 'I', 'F', 'F'});
    put_le32(out, 36 + data_bytes);
    out.insert(out.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    put_le32(out, 16);
    put_le16(out, 1);
    put_le16(out, buf.channels);
    put_le32(out, buf.sample_rate);
    put_le32(out, buf.sample_rate * buf.channels * 2);
    put_le16(out, static_cast<u16>(buf.channels * 2));
    put_le16(out, 16);
    out.insert(out.end(), {'d', 'a', 't', 'a'});
    put_le32(out, data_bytes);
    for (i16 s : buf.samples) put_le16(out, static_cast<u16>(s));
    return Status::Ok;
}

AudioBuffer synth_tone(Waveform wf, f64 freq_hz, f64 duration_sec, u32 sample_rate,
                       u16 channels, Adsr env)
{
    AudioBuffer out;
    if (sample_rate == 0 || channels == 0 || channels > 2 || duration_sec <= 0) return out;
    out.sample_rate = sample_rate;
    out.channels = channels;
    const std::size_t frames = static_cast<std::size_t>(duration_sec * sample_rate + 0.5);
    out.samples.assign(frames * channels, 0);
    const f64 attack = std::max(0.0, env.attack);
    const f64 decay = std::max(0.0, env.decay);
    const f64 release = std::max(0.0, std::min(env.release, duration_sec));
    const f32 sustain = clamp_f32(env.sustain, 0.0f, 1.0f);
    u32 rng = 0x12345678u;
    for (std::size_t i = 0; i < frames; ++i) {
        f64 t = static_cast<f64>(i) / sample_rate;
        f64 phase = freq_hz * t;
        phase -= std::floor(phase);
        f64 wave = 0.0;
        switch (wf) {
            case Waveform::Sine: wave = std::sin(6.283185307179586 * phase); break;
            case Waveform::Square: wave = phase < 0.5 ? 1.0 : -1.0; break;
            case Waveform::Saw: wave = 2.0 * phase - 1.0; break;
            case Waveform::Triangle: wave = 1.0 - 4.0 * std::abs(phase - 0.5); break;
            case Waveform::Noise:
                rng = rng * 1664525u + 1013904223u;
                wave = (static_cast<f64>(rng >> 8) / 8388608.0) - 1.0;
                break;
        }
        f64 gain = 1.0;
        if (t < attack && attack > 0) gain = t / attack;
        else if (t < attack + decay && decay > 0)
            gain = 1.0 + (sustain - 1.0) * (t - attack) / decay;
        else gain = sustain;
        if (t > duration_sec - release && release > 0)
            gain *= std::max(0.0, (duration_sec - t) / release);
        i16 v = clamp_i16(static_cast<i64>(wave * gain * 30000.0));
        for (u16 c = 0; c < channels; ++c) out.samples[i * channels + c] = v;
    }
    return out;
}

AudioMixer::AudioMixer(std::size_t max_voices)
{
    voices_.resize(std::max<std::size_t>(1, std::min<std::size_t>(max_voices, 256)));
}

AudioMixer::Voice *AudioMixer::find(u32 id)
{
    if (id == 0) return nullptr;
    for (auto &v : voices_) if (v.active && v.id == id) return &v;
    return nullptr;
}

const AudioMixer::Voice *AudioMixer::find(u32 id) const
{
    if (id == 0) return nullptr;
    for (const auto &v : voices_) if (v.active && v.id == id) return &v;
    return nullptr;
}

Status AudioMixer::decode(const std::string &path, AudioBuffer &out) const
{
    if (path.empty()) return Status::InvalidArgument;
    if (hooks.decode_override) return hooks.decode_override(path, out);
    return load_wav_file(path, out);
}

u32 AudioMixer::play(const AudioBuffer &buf, f32 volume, f32 pan, bool loop)
{
    if (buf.sample_rate == 0 || buf.channels == 0 || buf.samples.empty()) return 0;
    Voice *slot = nullptr;
    for (auto &v : voices_) {
        if (!v.active) { slot = &v; break; }
    }
    if (!slot) return 0;
    slot->id = next_id_++;
    slot->source = buf;
    slot->prepared.clear();
    slot->prepared_rate = 0;
    slot->prepared_channels = 0;
    slot->pos = 0.0;
    slot->volume = clamp_f32(volume, 0.0f, 4.0f);
    slot->pan = clamp_f32(pan, -1.0f, 1.0f);
    slot->loop = loop;
    slot->active = true;
    slot->fade_in = 0.0;
    slot->fade_out = 0.0;
    return slot->id;
}

u32 AudioMixer::play_2d(const AudioBuffer &buf, f32 lx, f32 ly, f32 sx, f32 sy, f32 rolloff)
{
    f32 dx = sx - lx, dy = sy - ly;
    f32 dist = std::sqrt(dx * dx + dy * dy);
    f32 gain = hooks.distance_gain
        ? hooks.distance_gain(dist, rolloff)
        : 1.0f / (1.0f + std::max(0.0f, rolloff) * dist * dist);
    f32 pan = clamp_f32(dx * 0.5f, -1.0f, 1.0f);
    return play(buf, clamp_f32(gain, 0.0f, 4.0f), pan, false);
}

Status AudioMixer::stop(u32 voice_id)
{
    Voice *v = find(voice_id);
    if (!v) return Status::NoVoice;
    v->active = false;
    v->id = 0;
    return Status::Ok;
}

Status AudioMixer::set_gain(u32 voice_id, f32 volume, f32 pan)
{
    Voice *v = find(voice_id);
    if (!v) return Status::NoVoice;
    v->volume = clamp_f32(volume, 0.0f, 4.0f);
    v->pan = clamp_f32(pan, -1.0f, 1.0f);
    return Status::Ok;
}

Status AudioMixer::set_fade(u32 voice_id, f32 fade_in_sec, f32 fade_out_sec)
{
    Voice *v = find(voice_id);
    if (!v) return Status::NoVoice;
    v->fade_in = std::max(0.0, static_cast<f64>(fade_in_sec));
    v->fade_out = std::max(0.0, static_cast<f64>(fade_out_sec));
    return Status::Ok;
}

bool AudioMixer::is_playing(u32 voice_id) const { return find(voice_id) != nullptr; }

u32 AudioMixer::active_voices() const
{
    u32 n = 0;
    for (const auto &v : voices_) if (v.active) ++n;
    return n;
}

void AudioMixer::clear()
{
    for (auto &v : voices_) {
        v.active = false;
        v.id = 0;
    }
}

void AudioMixer::mix(AudioBuffer &out)
{
    if (out.sample_rate == 0 || out.channels == 0 || out.samples.empty()) return;
    const std::size_t out_frames = out.frame_count();
    const std::size_t total = out.samples.size();
    std::vector<i64> acc(total, 0);
    for (auto &v : voices_) {
        if (!v.active) continue;
        if (v.prepared_rate != out.sample_rate || v.prepared_channels != out.channels) {
            if (resample(v.source, out.sample_rate, v.prepared, out.channels) != Status::Ok) {
                v.active = false;
                continue;
            }
            v.prepared_rate = out.sample_rate;
            v.prepared_channels = out.channels;
            v.pos = 0.0;
        }
        const std::size_t n = v.prepared.frame_count();
        if (n == 0) { v.active = false; continue; }
        const f64 duration = static_cast<f64>(n) / out.sample_rate;
        for (std::size_t i = 0; i < out_frames; ++i) {
            if (v.pos >= static_cast<f64>(n)) {
                if (v.loop) v.pos -= static_cast<f64>(n);
                else { v.active = false; break; }
            }
            std::size_t f = static_cast<std::size_t>(v.pos);
            f64 t = v.pos / out.sample_rate;
            f64 fade = 1.0;
            if (v.fade_in > 0 && t < v.fade_in) fade *= t / v.fade_in;
            if (v.fade_out > 0 && t > duration - v.fade_out)
                fade *= std::max(0.0, (duration - t) / v.fade_out);
            for (u16 c = 0; c < out.channels; ++c) {
                u16 src_ch = std::min(c, v.prepared.channels);
                f32 pan_gain = v.pan < 0 ? (c == 0 ? 1.0f : 1.0f + v.pan)
                                         : (c == 1 ? 1.0f : 1.0f - v.pan);
                f64 g = fade * static_cast<f64>(v.volume) * pan_gain;
                acc[i * out.channels + c] += static_cast<i64>(
                    static_cast<f64>(v.prepared.samples[f * v.prepared.channels + src_ch]) * g);
            }
            v.pos += 1.0;
        }
    }
    for (std::size_t i = 0; i < total; ++i) out.samples[i] = clamp_i16(acc[i]);
    if (hooks.post_mix) hooks.post_mix(out);
}

}  // namespace octa::audio
