#include "audio/audio.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace octa;
using namespace octa::audio;

static int g_total = 0;
static int g_failed = 0;
#define CHECK(...)                                                                       \
    do {                                                                                 \
        ++g_total;                                                                       \
        if (!(__VA_ARGS__)) {                                                            \
            ++g_failed;                                                                  \
            std::printf("  FAIL line %d: %s\n", __LINE__, #__VA_ARGS__);                 \
        }                                                                                \
    } while (0)

static void put16(std::vector<u8> &v, u16 x)
{
    v.push_back(static_cast<u8>(x & 0xFF));
    v.push_back(static_cast<u8>((x >> 8) & 0xFF));
}
static void put32(std::vector<u8> &v, u32 x)
{
    v.push_back(static_cast<u8>(x & 0xFF));
    v.push_back(static_cast<u8>((x >> 8) & 0xFF));
    v.push_back(static_cast<u8>((x >> 16) & 0xFF));
    v.push_back(static_cast<u8>((x >> 24) & 0xFF));
}

static std::vector<u8> make_wav(u16 channels, u16 bits, u32 rate, const std::vector<u8> &pcm)
{
    std::vector<u8> w;
    w.insert(w.end(), {'R', 'I', 'F', 'F'});
    put32(w, 36 + static_cast<u32>(pcm.size()));
    w.insert(w.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    put32(w, 16);
    put16(w, 1);
    put16(w, channels);
    put32(w, rate);
    put32(w, rate * channels * (bits / 8));
    put16(w, static_cast<u16>(channels * (bits / 8)));
    put16(w, bits);
    w.insert(w.end(), {'d', 'a', 't', 'a'});
    put32(w, static_cast<u32>(pcm.size()));
    w.insert(w.end(), pcm.begin(), pcm.end());
    return w;
}

static int peak(const AudioBuffer &b)
{
    int p = 0;
    for (i16 s : b.samples) p = std::max(p, std::abs(static_cast<int>(s)));
    return p;
}

static void test_wav_and_resample()
{
    CHECK(std::string(status_name(Status::Ok)) == "ok");
    CHECK(std::string(status_name(Status::WouldBlock)) == "would_block");

    AudioBuffer src;
    src.sample_rate = 22050;
    src.channels = 2;
    for (int i = 0; i < 128; ++i) {
        src.samples.push_back(static_cast<i16>(i * 200 - 12800));
        src.samples.push_back(static_cast<i16>(12800 - i * 200));
    }
    std::vector<u8> wav;
    CHECK(write_wav(src, wav) == Status::Ok);
    AudioBuffer decoded;
    CHECK(load_wav(wav.data(), wav.size(), decoded) == Status::Ok);
    CHECK(decoded.sample_rate == 22050 && decoded.channels == 2);
    CHECK(decoded.samples == src.samples);
    CHECK(decoded.frame_count() == 128);
    CHECK(std::abs(decoded.duration_sec() - 128.0 / 22050.0) < 1e-6);

    std::string path = "octa_audio_test.wav";
    std::FILE *f = std::fopen(path.c_str(), "wb");
    CHECK(f != nullptr);
    if (f) { std::fwrite(wav.data(), 1, wav.size(), f); std::fclose(f); }
    AudioBuffer from_file;
    CHECK(load_wav_file(path, from_file) == Status::Ok);
    CHECK(from_file.samples == src.samples);
    std::remove(path.c_str());
    CHECK(load_wav_file("octa_nonexistent_audio.wav", from_file) == Status::InvalidArgument);

    std::vector<u8> pcm8(8);
    for (int i = 0; i < 8; ++i) pcm8[i] = static_cast<u8>(128 + i * 16);
    auto w8 = make_wav(1, 8, 8000, pcm8);
    AudioBuffer d8;
    CHECK(load_wav(w8.data(), w8.size(), d8) == Status::Ok);
    CHECK(d8.samples[0] == 0 && d8.samples[7] == 7 * 16 * 256);

    std::vector<u8> bad = wav;
    bad[0] = 'X';
    CHECK(load_wav(bad.data(), bad.size(), decoded) == Status::InvalidArgument);
    auto w24 = make_wav(1, 24, 44100, std::vector<u8>(12, 0));
    CHECK(load_wav(w24.data(), w24.size(), decoded) == Status::Unsupported);
    auto wfloat = make_wav(1, 16, 44100, std::vector<u8>(8, 0));
    wfloat[20] = 3;
    CHECK(load_wav(wfloat.data(), wfloat.size(), decoded) == Status::Unsupported);
    CHECK(load_wav(nullptr, 0, decoded) == Status::InvalidArgument);
    CHECK(write_wav(AudioBuffer{}, wav) == Status::InvalidArgument);

    AudioBuffer r;
    CHECK(resample(src, 22050, r) == Status::Ok);
    CHECK(r.samples == src.samples);
    CHECK(resample(src, 44100, r) == Status::Ok);
    CHECK(r.sample_rate == 44100 && r.channels == 2 && r.frame_count() >= 255);
    CHECK(resample(src, 11025, r) == Status::Ok);
    CHECK(r.sample_rate == 11025 && r.frame_count() <= 65);
    CHECK(resample(src, 0, r) == Status::InvalidArgument);

    AudioBuffer mono;
    mono.sample_rate = 8000;
    mono.channels = 1;
    mono.samples = {1000, 2000, -1000};
    CHECK(resample(mono, 8000, r, 2) == Status::Ok);
    CHECK(r.channels == 2 && r.samples.size() == 6);
    CHECK(r.samples[0] == 1000 && r.samples[1] == 1000 && r.samples[5] == -1000);
    AudioBuffer stereo;
    stereo.sample_rate = 8000;
    stereo.channels = 2;
    stereo.samples = {1000, 3000, -1000, 1000, 2000, -2000};
    CHECK(resample(stereo, 8000, r, 1) == Status::Ok);
    CHECK(r.channels == 1 && r.samples.size() == 3);
    CHECK(r.samples[0] == 2000 && r.samples[1] == 0 && r.samples[2] == 0);
    CHECK(resample(stereo, 8000, r, 3) == Status::InvalidArgument);

    // WAV 加固：RIFF 声明长度截断、fmt 缺失、block_align/byte_rate 非法
    std::vector<u8> truncated = wav;
    truncated[4] = static_cast<u8>((truncated.size() + 100) & 0xFF);
    CHECK(load_wav(truncated.data(), truncated.size(), decoded) == Status::InvalidArgument);
    auto no_fmt = make_wav(1, 16, 8000, std::vector<u8>(8, 0));
    std::memcpy(no_fmt.data() + 12, "junk", 4);
    CHECK(load_wav(no_fmt.data(), no_fmt.size(), decoded) == Status::Unsupported);
    auto bad_align = make_wav(2, 16, 8000, std::vector<u8>(16, 0));
    bad_align[32] = 1;  // block_align = 1 != 4
    CHECK(load_wav(bad_align.data(), bad_align.size(), decoded) == Status::InvalidArgument);
    auto bad_rate = make_wav(1, 16, 8000, std::vector<u8>(8, 0));
    bad_rate[28] = 1;  // byte_rate = 1 != 16000
    CHECK(load_wav(bad_rate.data(), bad_rate.size(), decoded) == Status::InvalidArgument);
}

static void test_decode_hook()
{
    AudioMixer mixer;
    AudioBuffer out;
    CHECK(mixer.decode("", out) == Status::InvalidArgument);

    std::string path = "octa_audio_hook.wav";
    AudioBuffer tone = synth_tone(Waveform::Sine, 440.0, 0.02, 8000, 1, {0, 0, 1, 0});
    std::vector<u8> wav;
    CHECK(write_wav(tone, wav) == Status::Ok);
    std::FILE *f = std::fopen(path.c_str(), "wb");
    CHECK(f != nullptr);
    if (f) { std::fwrite(wav.data(), 1, wav.size(), f); std::fclose(f); }
    CHECK(mixer.decode(path, out) == Status::Ok);
    CHECK(out.samples == tone.samples);

    int calls = 0;
    mixer.hooks.decode_override = [&](const std::string &p, AudioBuffer &dst) -> Status {
        ++calls;
        if (p == "reject") return Status::Unsupported;
        dst = synth_tone(Waveform::Square, 220.0, 0.01, 8000, 1, {0, 0, 1, 0});
        return Status::Ok;
    };
    CHECK(mixer.decode(path, out) == Status::Ok && calls == 1);
    CHECK(out.samples == synth_tone(Waveform::Square, 220.0, 0.01, 8000, 1, {0, 0, 1, 0}).samples);
    CHECK(mixer.decode("reject", out) == Status::Unsupported && calls == 2);
    std::remove(path.c_str());

    AudioEngine engine;
    CHECK(engine.load("", out) == Status::InvalidArgument);
    engine.mixer().hooks.decode_override = [&](const std::string &, AudioBuffer &dst) -> Status {
        dst = tone;
        return Status::Ok;
    };
    CHECK(engine.load("virtual://tone", out) == Status::Ok);
    CHECK(out.samples == tone.samples);
}

static void test_synth()
{
    for (Waveform wf : {Waveform::Sine, Waveform::Square, Waveform::Saw,
                        Waveform::Triangle, Waveform::Noise}) {
        AudioBuffer b = synth_tone(wf, 440.0, 0.1, 44100, 1);
        CHECK(b.sample_rate == 44100 && b.channels == 1 && b.frame_count() == 4410);
        CHECK(peak(b) > 3000 && peak(b) <= 30000);
        CHECK(std::abs(static_cast<int>(b.samples[0])) < 3000);
    }
    AudioBuffer stereo = synth_tone(Waveform::Sine, 220.0, 0.02, 8000, 2, {0, 0, 1, 0});
    CHECK(stereo.channels == 2 && stereo.frame_count() == 160);
    CHECK(stereo.samples[0] == stereo.samples[1]);
    AudioBuffer bad = synth_tone(Waveform::Sine, 440.0, 0.1, 0);
    CHECK(bad.samples.empty());
}

static void test_mixer()
{
    AudioMixer mixer(2);
    AudioBuffer tone = synth_tone(Waveform::Sine, 440.0, 0.2, 8000, 2, {0, 0, 1, 0});
    u32 v1 = mixer.play(tone, 1.0f, 0.0f, false);
    u32 v2 = mixer.play(tone, 0.5f, 0.0f, false);
    CHECK(v1 != 0 && v2 != 0 && mixer.active_voices() == 2);
    CHECK(mixer.play(tone) == 0);

    AudioBuffer block;
    block.sample_rate = 8000;
    block.channels = 2;
    block.samples.assign(200 * 2, 0);
    mixer.mix(block);
    int p_both = peak(block);
    CHECK(p_both > 10000);
    CHECK(mixer.stop(v2) == Status::Ok);
    CHECK(mixer.stop(v2) == Status::NoVoice);
    CHECK(!mixer.is_playing(v2));
    std::fill(block.samples.begin(), block.samples.end(), 0);
    mixer.mix(block);
    CHECK(peak(block) > 0 && peak(block) < p_both);

    CHECK(mixer.set_gain(v1, 0.0f, 0.0f) == Status::Ok);
    std::fill(block.samples.begin(), block.samples.end(), 0);
    mixer.mix(block);
    CHECK(peak(block) == 0);
    CHECK(mixer.set_gain(v1, 1.0f, -1.0f) == Status::Ok);
    std::fill(block.samples.begin(), block.samples.end(), 0);
    mixer.mix(block);
    CHECK(block.samples[2] != 0 && block.samples[1] == 0 && block.samples[3] == 0);

    CHECK(mixer.set_fade(v1, 0.05f, 0.0f) == Status::Ok);
    CHECK(mixer.set_fade(999, 0, 0) == Status::NoVoice);
    mixer.clear();
    CHECK(mixer.active_voices() == 0);

    u32 vl = mixer.play(tone, 1.0f, -1.0f, false);
    std::fill(block.samples.begin(), block.samples.end(), 0);
    mixer.mix(block);
    i64 left = 0, right = 0;
    for (std::size_t i = 0; i < block.samples.size(); i += 2) {
        left += std::abs(block.samples[i]);
        right += std::abs(block.samples[i + 1]);
    }
    CHECK(left > 0 && right == 0);
    mixer.stop(vl);

    u32 looped = mixer.play(tone, 1.0f, 0.0f, true);
    CHECK(mixer.is_playing(looped));
    for (int i = 0; i < 10; ++i) {
        std::fill(block.samples.begin(), block.samples.end(), 0);
        mixer.mix(block);
    }
    CHECK(mixer.is_playing(looped));
    mixer.clear();

    int post_calls = 0;
    mixer.hooks.post_mix = [&](AudioBuffer &) { ++post_calls; };
    mixer.hooks.distance_gain = [](f32 d, f32 r) { return 1.0f / (1.0f + r * d); };
    u32 near_v = mixer.play_2d(tone, 0, 0, 1, 0, 1.0f);
    u32 far_v = mixer.play_2d(tone, 0, 0, 100, 0, 1.0f);
    CHECK(near_v != 0 && far_v != 0);
    std::fill(block.samples.begin(), block.samples.end(), 0);
    mixer.mix(block);
    CHECK(post_calls == 1 && peak(block) > 1000);
    AudioBuffer only_far = synth_tone(Waveform::Sine, 440.0, 0.05, 8000, 2, {0, 0, 1, 0});
    mixer.clear();
    mixer.play_2d(only_far, 0, 0, 100, 0, 1.0f);
    std::fill(block.samples.begin(), block.samples.end(), 0);
    mixer.mix(block);
    CHECK(peak(block) < 2000);
    mixer.clear();
}

static void test_devices_and_engine()
{
    NullAudioDevice null_dev;
    CHECK(null_dev.open(8000, 2, 256) == Status::Ok);
    CHECK(null_dev.is_open());
    AudioBuffer chunk = synth_tone(Waveform::Sine, 440.0, 256.0 / 8000.0, 8000, 2, {0, 0, 1, 0});
    CHECK(null_dev.submit(chunk) == Status::Ok);
    CHECK(null_dev.submitted_frames() == 256);
    null_dev.close();
    CHECK(!null_dev.is_open());
    CHECK(null_dev.submit(chunk) == Status::DeviceError);

    WinMmAudioDevice winmm;
    Status st = winmm.open(44100, 2, 1024);
    if (st == Status::Ok) {
        CHECK(winmm.is_open());
        AudioBuffer wchunk = synth_tone(Waveform::Sine, 440.0, 1024.0 / 44100.0, 44100, 2, {0, 0, 1, 0});
        int accepted = 0;
        for (int i = 0; i < 8; ++i) {
            Status sr = winmm.submit(wchunk);
            if (sr == Status::Ok) ++accepted;
            else { CHECK(sr == Status::WouldBlock); break; }
        }
        CHECK(accepted >= 1 && accepted <= 4);
        winmm.close();
        CHECK(!winmm.is_open());
    } else {
        CHECK(st == Status::DeviceError || st == Status::Unsupported);
    }

    AudioEngine engine;
    CHECK(engine.open(&null_dev, 8000, 2, 256) == Status::Ok);
    CHECK(engine.is_open() && engine.sample_rate() == 8000);
    AudioBuffer tone = synth_tone(Waveform::Triangle, 440.0, 0.1, 8000, 2, {0, 0, 1, 0});
    u32 id = engine.play(tone);
    CHECK(id != 0);
    CHECK(engine.update() == Status::Ok);
    CHECK(null_dev.submitted_frames() == 256);
    CHECK(engine.update() == Status::Ok);
    CHECK(null_dev.submitted_frames() == 512);
    CHECK(engine.stop(id) == Status::Ok);
    engine.close();
    CHECK(!engine.is_open());
    CHECK(engine.update() == Status::DeviceError);
}

int main()
{
    test_wav_and_resample();
    test_decode_hook();
    test_synth();
    test_mixer();
    test_devices_and_engine();
    std::printf("[audio-test] RESULT: %d passed, %d failed\n", g_total - g_failed, g_failed);
    return g_failed ? 1 : 0;
}
