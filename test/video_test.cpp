#include "video/video.h"
#include "resource/image.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <wincodec.h>

using namespace octa;
using namespace octa::video;

struct Px {
    u8 r, g, b, a;
    bool operator==(const Px &o) const
    {
        return r == o.r && g == o.g && b == o.b && a == o.a;
    }
    bool operator!=(const Px &o) const { return !(*this == o); }
};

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

static Px pixel_at(const VideoFrame &f, u32 x, u32 y)
{
    const u8 *row = f.plane_data(0) + static_cast<std::size_t>(y) * f.linesize[0];
    return Px{row[x * 4 + 0], row[x * 4 + 1], row[x * 4 + 2], row[x * 4 + 3]};
}

static void append_str(std::vector<u8> &v, const char *s)
{
    while (*s) v.push_back(static_cast<u8>(*s++));
}

static std::vector<u8> make_test_jpeg(u32 w, u32 h, u8 r, u8 g, u8 b)
{
    namespace fs = std::filesystem;
    const fs::path tmp = fs::temp_directory_path() / "octa_video_test_frame.jpg";
    std::error_code ec;
    fs::remove(tmp, ec);
    std::vector<u8> bgr(static_cast<std::size_t>(w) * h * 3);
    for (u32 i = 0; i < w * h; ++i) {
        bgr[i * 3 + 0] = b;
        bgr[i * 3 + 1] = g;
        bgr[i * 3 + 2] = r;
    }
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWICImagingFactory *factory = nullptr;
    IWICStream *stream = nullptr;
    IWICBitmapEncoder *enc = nullptr;
    IWICBitmapFrameEncode *frame = nullptr;
    bool ok = false;
    do {
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&factory)))) {
            break;
        }
        if (FAILED(factory->CreateStream(&stream))) break;
        if (FAILED(stream->InitializeFromFilename(tmp.wstring().c_str(), GENERIC_WRITE))) break;
        if (FAILED(factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &enc))) break;
        if (FAILED(enc->Initialize(stream, WICBitmapEncoderNoCache))) break;
        if (FAILED(enc->CreateNewFrame(&frame, nullptr))) break;
        if (FAILED(frame->Initialize(nullptr))) break;
        if (FAILED(frame->SetSize(w, h))) break;
        WICPixelFormatGUID pf = GUID_WICPixelFormat24bppBGR;
        if (FAILED(frame->SetPixelFormat(&pf))) break;
        if (FAILED(frame->WritePixels(h, w * 3, static_cast<UINT>(bgr.size()), bgr.data()))) {
            break;
        }
        if (FAILED(frame->Commit())) break;
        if (FAILED(enc->Commit())) break;
        ok = true;
    } while (false);
    if (frame) frame->Release();
    if (enc) enc->Release();
    if (stream) stream->Release();
    if (factory) factory->Release();
    std::vector<u8> out;
    if (ok) {
        std::ifstream f(tmp, std::ios::binary);
        if (f) {
            f.seekg(0, std::ios::end);
            const std::streamoff sz = f.tellg();
            f.seekg(0, std::ios::beg);
            if (sz > 0) {
                out.resize(static_cast<std::size_t>(sz));
                f.read(reinterpret_cast<char *>(out.data()), sz);
            }
        }
    }
    fs::remove(tmp, ec);
    return out;
}

static void avi_put_u32(std::vector<u8> &v, std::size_t off, u32 val)
{
    v[off + 0] = static_cast<u8>(val & 255);
    v[off + 1] = static_cast<u8>((val >> 8) & 255);
    v[off + 2] = static_cast<u8>((val >> 16) & 255);
    v[off + 3] = static_cast<u8>((val >> 24) & 255);
}

static void avi_append_u32(std::vector<u8> &v, u32 val)
{
    v.push_back(static_cast<u8>(val & 255));
    v.push_back(static_cast<u8>((val >> 8) & 255));
    v.push_back(static_cast<u8>((val >> 16) & 255));
    v.push_back(static_cast<u8>((val >> 24) & 255));
}

static void avi_append_cc(std::vector<u8> &v, const char *s)
{
    for (int i = 0; i < 4; ++i) v.push_back(static_cast<u8>(s[i]));
}

static void avi_append_chunk(std::vector<u8> &v, const char *id, const std::vector<u8> &payload)
{
    avi_append_cc(v, id);
    avi_append_u32(v, static_cast<u32>(payload.size()));
    v.insert(v.end(), payload.begin(), payload.end());
    if (payload.size() & 1u) v.push_back(0);
}

static void avi_append_list(std::vector<u8> &v, const char *type, const std::vector<u8> &payload)
{
    avi_append_cc(v, "LIST");
    avi_append_u32(v, static_cast<u32>(4 + payload.size()));
    avi_append_cc(v, type);
    v.insert(v.end(), payload.begin(), payload.end());
    if ((4 + payload.size()) & 1u) v.push_back(0);
}

static std::vector<u8> build_mjpeg_avi(u32 w, u32 h, u32 fps_num, u32 fps_den,
                                       const std::vector<std::vector<u8>> &frames)
{
    std::vector<u8> avih(56, 0);
    avi_put_u32(avih, 0, static_cast<u32>(1000000ull * fps_den / fps_num));
    avi_put_u32(avih, 16, static_cast<u32>(frames.size()));
    avi_put_u32(avih, 32, w);
    avi_put_u32(avih, 36, h);
    std::vector<u8> strh(56, 0);
    std::memcpy(strh.data(), "vids", 4);
    std::memcpy(strh.data() + 4, "MJPG", 4);
    avi_put_u32(strh, 20, fps_den);
    avi_put_u32(strh, 24, fps_num);
    avi_put_u32(strh, 32, static_cast<u32>(frames.size()));
    std::vector<u8> strf(40, 0);
    avi_put_u32(strf, 0, 40);
    avi_put_u32(strf, 4, w);
    avi_put_u32(strf, 8, h);
    strf[12] = 1;
    strf[14] = 24;
    std::memcpy(strf.data() + 16, "MJPG", 4);
    avi_put_u32(strf, 20, w * h * 3);
    std::vector<u8> strl;
    avi_append_chunk(strl, "strh", strh);
    avi_append_chunk(strl, "strf", strf);
    std::vector<u8> hdrl;
    avi_append_chunk(hdrl, "avih", avih);
    avi_append_list(hdrl, "strl", strl);
    std::vector<u8> movi;
    for (const auto &fr : frames) avi_append_chunk(movi, "00dc", fr);
    std::vector<u8> body;
    avi_append_cc(body, "AVI ");
    avi_append_list(body, "hdrl", hdrl);
    avi_append_list(body, "movi", movi);
    std::vector<u8> out;
    avi_append_cc(out, "RIFF");
    avi_append_u32(out, static_cast<u32>(body.size()));
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

static void test_meta_and_frame()
{
    CHECK(std::string(pixel_format_name(PixelFormat::RGBA8)) == "RGBA8");
    CHECK(std::string(pixel_format_name(PixelFormat::RGB24)) == "RGB24");
    CHECK(std::string(pixel_format_name(PixelFormat::YUV420P)) == "YUV420P");
    CHECK(std::string(pixel_format_name(PixelFormat::YUV422P)) == "YUV422P");
    CHECK(std::string(pixel_format_name(PixelFormat::YUV444P)) == "YUV444P");
    CHECK(std::string(pixel_format_name(PixelFormat::NV12)) == "NV12");
    CHECK(std::string(frame_status_name(FrameStatus::Ok)) == "ok");
    CHECK(std::string(frame_status_name(FrameStatus::EndOfStream)) == "end_of_stream");
    CHECK(pixel_format_channels(PixelFormat::RGBA8) == 4);
    CHECK(pixel_format_channels(PixelFormat::RGB24) == 3);
    CHECK(pixel_format_channels(PixelFormat::NV12) == 3);
    CHECK(pixel_format_bytes_per_pixel(PixelFormat::RGBA8) == 4);
    CHECK(pixel_format_bytes_per_pixel(PixelFormat::RGB24) == 3);
    CHECK(pixel_format_bytes_per_pixel(PixelFormat::NV12) == 0);
    CHECK(pixel_format_is_yuv(PixelFormat::YUV420P));
    CHECK(pixel_format_is_yuv(PixelFormat::YUV422P));
    CHECK(pixel_format_is_yuv(PixelFormat::YUV444P));
    CHECK(pixel_format_is_yuv(PixelFormat::NV12));
    CHECK(!pixel_format_is_yuv(PixelFormat::RGBA8));
    u32 ssx = 0, ssy = 0;
    CHECK(pixel_format_subsampling(PixelFormat::YUV420P, ssx, ssy) && ssx == 2 && ssy == 2);
    CHECK(pixel_format_subsampling(PixelFormat::YUV422P, ssx, ssy) && ssx == 2 && ssy == 1);
    CHECK(pixel_format_subsampling(PixelFormat::YUV444P, ssx, ssy) && ssx == 1 && ssy == 1);
    CHECK(pixel_format_subsampling(PixelFormat::NV12, ssx, ssy) && ssx == 2 && ssy == 2);
    CHECK(!pixel_format_subsampling(PixelFormat::RGBA8, ssx, ssy));

    VideoFrame f;
    CHECK(!f.valid());
    CHECK(allocate_frame(0, 4, PixelFormat::RGBA8, f) == FrameStatus::InvalidArgument);
    CHECK(allocate_frame(40000, 4, PixelFormat::RGBA8, f) == FrameStatus::InvalidArgument);
    CHECK(allocate_frame(5, 3, PixelFormat::RGBA8, f) == FrameStatus::Ok);
    CHECK(f.valid());
    CHECK(f.width == 5 && f.height == 3 && f.linesize[0] == 20);
    CHECK(f.data.size() == 60);
    CHECK(f.plane_count() == 1);
    CHECK(f.plane_data(0) != nullptr);
    CHECK(f.plane_data(1) == nullptr);
    CHECK(f.plane_width(0) == 5 && f.plane_height(0) == 3);

    CHECK(allocate_frame(4, 4, PixelFormat::RGB24, f) == FrameStatus::Ok);
    CHECK(f.valid() && f.linesize[0] == 12 && f.data.size() == 48);

    CHECK(allocate_frame(5, 3, PixelFormat::YUV420P, f) == FrameStatus::Ok);
    CHECK(f.valid());
    CHECK(f.plane_count() == 3);
    CHECK(f.linesize[0] == 5 && f.linesize[1] == 3 && f.linesize[2] == 3);
    CHECK(f.plane_offset[0] == 0 && f.plane_offset[1] == 15 && f.plane_offset[2] == 15 + 6);
    CHECK(f.data.size() == 15 + 12);
    CHECK(f.plane_width(1) == 3 && f.plane_height(1) == 2);
    CHECK(f.plane_data(0) != nullptr && f.plane_data(1) != nullptr && f.plane_data(2) != nullptr);

    CHECK(allocate_frame(5, 3, PixelFormat::YUV422P, f) == FrameStatus::Ok);
    CHECK(f.valid() && f.plane_count() == 3);
    CHECK(f.linesize[0] == 5 && f.linesize[1] == 3 && f.linesize[2] == 3);
    CHECK(f.plane_height(1) == 3 && f.data.size() == 15 + 9 * 2);

    CHECK(allocate_frame(5, 3, PixelFormat::YUV444P, f) == FrameStatus::Ok);
    CHECK(f.valid() && f.plane_count() == 3);
    CHECK(f.linesize[0] == 5 && f.linesize[1] == 5 && f.linesize[2] == 5);
    CHECK(f.plane_width(1) == 5 && f.plane_height(1) == 3 && f.data.size() == 45);

    CHECK(allocate_frame(5, 3, PixelFormat::NV12, f) == FrameStatus::Ok);
    CHECK(f.valid() && f.plane_count() == 2);
    CHECK(f.linesize[0] == 5 && f.linesize[1] == 6);
    CHECK(f.plane_offset[0] == 0 && f.plane_offset[1] == 15 && f.data.size() == 15 + 12);
    CHECK(f.plane_width(1) == 3 && f.plane_height(1) == 2);
    CHECK(f.plane_data(0) != nullptr && f.plane_data(1) != nullptr && f.plane_data(2) == nullptr);

    // 手工构造带 padding 的行距帧
    VideoFrame padded;
    padded.width = 2;
    padded.height = 2;
    padded.format = PixelFormat::RGB24;
    padded.linesize[0] = 8;
    padded.data.resize(16);
    CHECK(padded.valid());
    padded.linesize[0] = 4;
    CHECK(!padded.valid());
    padded.linesize[0] = 8;
    padded.data.resize(4);
    CHECK(!padded.valid());
    f.clear();
    CHECK(!f.valid() && f.data.empty() && f.width == 0);
}

static VideoFrame make_yuv_solid(u32 w, u32 h, u8 y, u8 u, u8 v)
{
    VideoFrame f;
    allocate_frame(w, h, PixelFormat::YUV420P, f);
    u8 *yp = f.plane_data(0);
    u8 *up = f.plane_data(1);
    u8 *vp = f.plane_data(2);
    for (u32 r = 0; r < h; ++r)
        for (u32 c = 0; c < w; ++c) yp[r * f.linesize[0] + c] = y;
    const u32 cw = (w + 1) / 2, ch = (h + 1) / 2;
    for (u32 r = 0; r < ch; ++r)
        for (u32 c = 0; c < cw; ++c) {
            up[r * f.linesize[1] + c] = u;
            vp[r * f.linesize[2] + c] = v;
        }
    return f;
}

static void test_converters()
{
    VideoFrame yuv, rgba;
    // BT.601 limited 端点：黑/白/红/绿/蓝
    yuv = make_yuv_solid(4, 4, 16, 128, 128);
    CHECK(yuv420p_to_rgba8(yuv, rgba) == FrameStatus::Ok);
    CHECK(rgba.valid() && rgba.format == PixelFormat::RGBA8);
    Px c = pixel_at(rgba, 1, 1);
    CHECK(c.r == 0 && c.g == 0 && c.b == 0 && c.a == 255);

    yuv = make_yuv_solid(4, 4, 235, 128, 128);
    CHECK(yuv420p_to_rgba8(yuv, rgba) == FrameStatus::Ok);
    c = pixel_at(rgba, 0, 0);
    CHECK(c.r >= 254 && c.g >= 254 && c.b >= 254);

    yuv = make_yuv_solid(4, 4, 81, 90, 240);  // 红
    CHECK(yuv420p_to_rgba8(yuv, rgba) == FrameStatus::Ok);
    c = pixel_at(rgba, 2, 3);
    CHECK(c.r >= 253 && c.g <= 2 && c.b <= 2);

    yuv = make_yuv_solid(4, 4, 145, 54, 34);  // 绿
    CHECK(yuv420p_to_rgba8(yuv, rgba) == FrameStatus::Ok);
    c = pixel_at(rgba, 3, 1);
    CHECK(c.r <= 2 && c.g >= 253 && c.b <= 2);

    yuv = make_yuv_solid(4, 4, 41, 240, 110);  // 蓝
    CHECK(yuv420p_to_rgba8(yuv, rgba) == FrameStatus::Ok);
    c = pixel_at(rgba, 0, 0);
    CHECK(c.r <= 2 && c.g <= 2 && c.b >= 253);

    // Full range BT.601
    ConvertOptions full;
    full.range = ColorRange::Full;
    yuv = make_yuv_solid(4, 4, 0, 128, 128);
    CHECK(yuv420p_to_rgba8(yuv, rgba, full) == FrameStatus::Ok);
    CHECK(pixel_at(rgba, 0, 0).r == 0);
    yuv = make_yuv_solid(4, 4, 255, 128, 128);
    CHECK(yuv420p_to_rgba8(yuv, rgba, full) == FrameStatus::Ok);
    CHECK(pixel_at(rgba, 0, 0).r == 255);
    yuv = make_yuv_solid(4, 4, 76, 85, 255);
    CHECK(yuv420p_to_rgba8(yuv, rgba, full) == FrameStatus::Ok);
    c = pixel_at(rgba, 0, 0);
    CHECK(c.r >= 252 && c.g <= 2 && c.b <= 2);

    // BT.709 limited 红
    ConvertOptions bt709;
    bt709.matrix = ColorMatrix::BT709;
    yuv = make_yuv_solid(4, 4, 63, 102, 240);
    CHECK(yuv420p_to_rgba8(yuv, rgba, bt709) == FrameStatus::Ok);
    c = pixel_at(rgba, 1, 1);
    CHECK(c.r >= 253 && c.g <= 3 && c.b <= 3);

    // 线性色度上采样
    VideoFrame chyuv;
    CHECK(allocate_frame(4, 4, PixelFormat::YUV420P, chyuv) == FrameStatus::Ok);
    for (u32 r = 0; r < 4; ++r)
        for (u32 cc = 0; cc < 4; ++cc) chyuv.plane_data(0)[r * chyuv.linesize[0] + cc] = 128;
    for (u32 r = 0; r < 2; ++r)
        for (u32 cc = 0; cc < 2; ++cc) {
            chyuv.plane_data(1)[r * chyuv.linesize[1] + cc] = (cc == 0) ? 64 : 192;
            chyuv.plane_data(2)[r * chyuv.linesize[2] + cc] = 128;
        }
    VideoFrame nearest_out, bilinear_out;
    CHECK(yuv420p_to_rgba8(chyuv, nearest_out) == FrameStatus::Ok);
    ConvertOptions bil;
    bil.bilinear_chroma = true;
    CHECK(yuv420p_to_rgba8(chyuv, bilinear_out, bil) == FrameStatus::Ok);
    // x=0 处最近邻与双线性一致（边缘夹取）；x=1 处双线性混合 0.75*64+0.25*192=96
    CHECK(pixel_at(nearest_out, 0, 0).b == pixel_at(bilinear_out, 0, 0).b);
    const int nb = pixel_at(nearest_out, 1, 0).b;
    const int bb = pixel_at(bilinear_out, 1, 0).b;
    CHECK(nb <= 2);
    CHECK(bb >= 63 && bb <= 70);

    CHECK(yuv420p_to_rgba8(rgba, rgba) == FrameStatus::InvalidArgument);

    // RGB24 带行距 padding 转 RGBA8 与回写
    VideoFrame rgb;
    rgb.width = 2;
    rgb.height = 2;
    rgb.format = PixelFormat::RGB24;
    rgb.linesize[0] = 8;
    rgb.plane_offset[0] = 0;
    rgb.data.assign(16, 0xAA);
    for (u32 r = 0; r < 2; ++r) {
        u8 *row = rgb.plane_data(0) + r * 8;
        row[0] = 10; row[1] = 20; row[2] = 30;
        row[3] = 40; row[4] = 50; row[5] = 60;
    }
    VideoFrame to_rgba;
    CHECK(rgb24_to_rgba8(rgb, to_rgba) == FrameStatus::Ok);
    CHECK(to_rgba.width == 2 && to_rgba.height == 2);
    CHECK(pixel_at(to_rgba, 0, 0) == Px{10, 20, 30, 255});
    CHECK(pixel_at(to_rgba, 1, 1) == Px{40, 50, 60, 255});
    VideoFrame back24;
    CHECK(rgba8_to_rgb24(to_rgba, back24) == FrameStatus::Ok);
    CHECK(back24.format == PixelFormat::RGB24 && back24.valid());
    CHECK(back24.plane_data(0)[0] == 10 && back24.plane_data(0)[5] == 60);
    CHECK(convert_frame(to_rgba, PixelFormat::RGB24, back24) == FrameStatus::Ok);
    CHECK(convert_frame(rgb, PixelFormat::RGBA8, to_rgba) == FrameStatus::Ok);
    CHECK(convert_frame(rgba, PixelFormat::RGBA8, back24) == FrameStatus::Ok);
    CHECK(back24.format == PixelFormat::RGBA8);

    // 多 YUV 布局（420P/422P/444P/NV12）实色转换
    auto make_yuv_solid_fmt = [&](PixelFormat fmt, u32 w, u32 h, u8 yy, u8 uu, u8 vv) {
        VideoFrame fr;
        allocate_frame(w, h, fmt, fr);
        for (u32 r = 0; r < h; ++r)
            for (u32 c = 0; c < w; ++c) fr.plane_data(0)[r * fr.linesize[0] + c] = yy;
        u32 sx = 1, sy = 1;
        pixel_format_subsampling(fmt, sx, sy);
        const u32 cw = (w + sx - 1) / sx;
        const u32 ch = (h + sy - 1) / sy;
        for (u32 r = 0; r < ch; ++r)
            for (u32 c = 0; c < cw; ++c) {
                if (fmt == PixelFormat::NV12) {
                    u8 *row = fr.plane_data(1) + r * fr.linesize[1];
                    row[c * 2 + 0] = uu;
                    row[c * 2 + 1] = vv;
                } else {
                    fr.plane_data(1)[r * fr.linesize[1] + c] = uu;
                    fr.plane_data(2)[r * fr.linesize[2] + c] = vv;
                }
            }
        return fr;
    };
    const PixelFormat yuv_fmts[4] = {PixelFormat::YUV420P, PixelFormat::YUV422P,
                                     PixelFormat::YUV444P, PixelFormat::NV12};
    for (PixelFormat fmt : yuv_fmts) {
        VideoFrame src = make_yuv_solid_fmt(fmt, 4, 4, 81, 90, 240);  // 红
        VideoFrame out;
        CHECK(yuv_to_rgba8(src, out) == FrameStatus::Ok);
        CHECK(out.valid() && out.format == PixelFormat::RGBA8);
        const Px px = pixel_at(out, 2, 2);
        CHECK(px.r >= 253 && px.g <= 2 && px.b <= 2);
        CHECK(convert_frame(src, PixelFormat::RGB24, out) == FrameStatus::Ok);
        CHECK(out.format == PixelFormat::RGB24 && out.valid());
        CHECK(out.plane_data(0)[0] >= 250 && out.plane_data(0)[1] <= 3);
        // 反向 RGBA8 → YUV 布局并回转
        VideoFrame solid = make_yuv_solid_fmt(PixelFormat::YUV444P, 4, 4, 81, 90, 240);
        VideoFrame srgba;
        CHECK(yuv_to_rgba8(solid, srgba) == FrameStatus::Ok);
        VideoFrame enc, back;
        CHECK(rgba8_to_yuv(srgba, fmt, enc) == FrameStatus::Ok);
        CHECK(enc.valid() && enc.format == fmt);
        CHECK(convert_frame(enc, PixelFormat::RGBA8, back) == FrameStatus::Ok);
        const Px bp = pixel_at(back, 1, 1);
        CHECK(bp.r >= 245 && bp.g <= 10 && bp.b <= 10);
        CHECK(convert_frame(srgba, fmt, enc) == FrameStatus::Ok);
    }
    // YUV 布局互转与非法输入
    {
        VideoFrame src = make_yuv_solid_fmt(PixelFormat::NV12, 4, 4, 120, 140, 160);
        VideoFrame out;
        CHECK(convert_frame(src, PixelFormat::YUV444P, out) == FrameStatus::Ok);
        CHECK(out.format == PixelFormat::YUV444P && out.valid());
        CHECK(yuv420p_to_rgba8(src, out) == FrameStatus::InvalidArgument);
        CHECK(rgba8_to_yuv(to_rgba, PixelFormat::RGBA8, out) == FrameStatus::Unsupported);
        CHECK(convert_frame(src, PixelFormat::RGBA8, out) == FrameStatus::Ok);
        CHECK(out.format == PixelFormat::RGBA8);
    }
}

static void test_resize_crop()
{
    VideoFrame src;
    CHECK(allocate_frame(2, 2, PixelFormat::RGBA8, src) == FrameStatus::Ok);
    u8 *row0 = src.plane_data(0);
    u8 *row1 = src.plane_data(0) + src.linesize[0];
    const Px q[4] = {{255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 0, 128}};
    for (int k = 0; k < 2; ++k) {
        std::memcpy(row0 + k * 4, &q[k], 4);
        std::memcpy(row1 + k * 4, &q[2 + k], 4);
    }
    VideoFrame n4;
    CHECK(resize_frame(src, 4, 4, ScaleFilter::Nearest, n4) == FrameStatus::Ok);
    CHECK(n4.valid() && n4.width == 4 && n4.height == 4);
    CHECK(pixel_at(n4, 0, 0) == q[0] && pixel_at(n4, 1, 1) == q[0]);
    CHECK(pixel_at(n4, 2, 0) == q[1] && pixel_at(n4, 3, 1) == q[1]);
    CHECK(pixel_at(n4, 0, 3) == q[2] && pixel_at(n4, 3, 3) == q[3]);

    VideoFrame b3;
    CHECK(resize_frame(src, 3, 3, ScaleFilter::Bilinear, b3) == FrameStatus::Ok);
    CHECK(b3.valid() && b3.width == 3 && b3.height == 3);
    const Px center = pixel_at(b3, 1, 1);
    CHECK(center.r >= 126 && center.r <= 130);
    CHECK(center.g >= 126 && center.g <= 130);
    CHECK(center.b >= 62 && center.b <= 66);
    CHECK(center.a >= 221 && center.a <= 225);
    CHECK(pixel_at(b3, 0, 0).r > 250 && pixel_at(b3, 0, 0).g < 5);

    VideoFrame same;
    CHECK(resize_frame(src, 2, 2, ScaleFilter::Bilinear, same) == FrameStatus::Ok);
    CHECK(same.width == 2 && pixel_at(same, 0, 0) == q[0]);
    CHECK(resize_frame(src, 0, 2, ScaleFilter::Nearest, n4) == FrameStatus::InvalidArgument);
    VideoFrame yuv;
    CHECK(allocate_frame(4, 4, PixelFormat::YUV420P, yuv) == FrameStatus::Ok);
    for (u32 r = 0; r < 4; ++r)
        for (u32 c = 0; c < 4; ++c) yuv.plane_data(0)[r * yuv.linesize[0] + c] = 81;
    for (u32 r = 0; r < 2; ++r)
        for (u32 c = 0; c < 2; ++c) {
            yuv.plane_data(1)[r * yuv.linesize[1] + c] = 90;
            yuv.plane_data(2)[r * yuv.linesize[2] + c] = 240;
        }
    VideoFrame ysmall, yrgb;
    CHECK(resize_frame(yuv, 2, 2, ScaleFilter::Bilinear, ysmall) == FrameStatus::Ok);
    CHECK(ysmall.valid() && ysmall.format == PixelFormat::YUV420P && ysmall.width == 2 &&
          ysmall.height == 2);
    CHECK(convert_frame(ysmall, PixelFormat::RGBA8, yrgb) == FrameStatus::Ok);
    CHECK(pixel_at(yrgb, 1, 1).r >= 250 && pixel_at(yrgb, 1, 1).g <= 5);
    // NV12 缩放
    VideoFrame nv, nvsmall;
    CHECK(allocate_frame(4, 4, PixelFormat::NV12, nv) == FrameStatus::Ok);
    for (u32 r = 0; r < 4; ++r)
        for (u32 c = 0; c < 4; ++c) nv.plane_data(0)[r * nv.linesize[0] + c] = 81;
    for (u32 r = 0; r < 2; ++r)
        for (u32 c = 0; c < 2; ++c) {
            nv.plane_data(1)[r * nv.linesize[1] + c * 2 + 0] = 90;
            nv.plane_data(1)[r * nv.linesize[1] + c * 2 + 1] = 240;
        }
    CHECK(resize_frame(nv, 2, 2, ScaleFilter::Nearest, nvsmall) == FrameStatus::Ok);
    CHECK(nvsmall.valid() && nvsmall.format == PixelFormat::NV12);
    CHECK(convert_frame(nvsmall, PixelFormat::RGBA8, yrgb) == FrameStatus::Ok);
    CHECK(pixel_at(yrgb, 0, 0).r >= 250 && pixel_at(yrgb, 0, 0).g <= 5);

    // 裁剪：RGBA8
    VideoFrame big;
    CHECK(allocate_frame(4, 4, PixelFormat::RGBA8, big) == FrameStatus::Ok);
    for (u32 y = 0; y < 4; ++y) {
        u8 *row = big.plane_data(0) + y * big.linesize[0];
        for (u32 x = 0; x < 4; ++x) {
            row[x * 4 + 0] = static_cast<u8>(y * 60);
            row[x * 4 + 1] = static_cast<u8>(x * 60);
            row[x * 4 + 2] = 7;
            row[x * 4 + 3] = 255;
        }
    }
    VideoFrame cropped;
    CHECK(crop_frame(big, 1, 2, 2, 2, cropped) == FrameStatus::Ok);
    CHECK(cropped.width == 2 && cropped.height == 2);
    CHECK(pixel_at(cropped, 0, 0) == Px{120, 60, 7, 255});
    CHECK(pixel_at(cropped, 1, 1) == Px{180, 120, 7, 255});
    CHECK(crop_frame(big, 3, 3, 2, 2, cropped) == FrameStatus::InvalidArgument);
    CHECK(crop_frame(big, 0, 0, 0, 2, cropped) == FrameStatus::InvalidArgument);
    // 裁剪：YUV420P（任意坐标/尺寸，色度最近样本映射）
    VideoFrame yb;
    CHECK(allocate_frame(4, 4, PixelFormat::YUV420P, yb) == FrameStatus::Ok);
    for (u32 r = 0; r < 4; ++r)
        for (u32 cc = 0; cc < 4; ++cc) yb.plane_data(0)[r * yb.linesize[0] + cc] = static_cast<u8>(r * 10 + cc);
    for (u32 r = 0; r < 2; ++r)
        for (u32 cc = 0; cc < 2; ++cc) {
            yb.plane_data(1)[r * yb.linesize[1] + cc] = static_cast<u8>(100 + cc);
            yb.plane_data(2)[r * yb.linesize[2] + cc] = static_cast<u8>(200 + r);
        }
    VideoFrame ycrop;
    CHECK(crop_frame(yb, 2, 2, 2, 2, ycrop) == FrameStatus::Ok);
    CHECK(ycrop.valid() && ycrop.format == PixelFormat::YUV420P && ycrop.width == 2 && ycrop.height == 2);
    CHECK(ycrop.plane_data(0)[0] == 22);
    CHECK(ycrop.plane_data(0)[1] == 23);
    CHECK(ycrop.plane_data(0)[2] == 32);
    CHECK(ycrop.plane_data(1)[0] == 101);
    CHECK(ycrop.plane_data(2)[0] == 201);
    CHECK(crop_frame(yb, 1, 0, 2, 2, ycrop) == FrameStatus::Ok);
    CHECK(ycrop.valid() && ycrop.width == 2 && ycrop.height == 2);
    CHECK(ycrop.plane_data(0)[0] == 1 && ycrop.plane_data(0)[1] == 2);
    CHECK(ycrop.plane_data(0)[2] == 11 && ycrop.plane_data(0)[3] == 12);
    CHECK(ycrop.plane_data(1)[0] == 100);
    CHECK(ycrop.plane_data(2)[0] == 200);
    CHECK(crop_frame(yb, 1, 1, 2, 2, ycrop) == FrameStatus::Ok);
    CHECK(ycrop.plane_data(0)[0] == 11 && ycrop.plane_data(0)[3] == 22);
    CHECK(ycrop.plane_data(1)[0] == 100 && ycrop.plane_data(2)[0] == 200);
    // 裁剪：NV12 任意坐标
    VideoFrame nvb;
    CHECK(allocate_frame(4, 4, PixelFormat::NV12, nvb) == FrameStatus::Ok);
    for (u32 r = 0; r < 4; ++r)
        for (u32 c = 0; c < 4; ++c) nvb.plane_data(0)[r * nvb.linesize[0] + c] = static_cast<u8>(r * 10 + c);
    for (u32 r = 0; r < 2; ++r)
        for (u32 c = 0; c < 2; ++c) {
            nvb.plane_data(1)[r * nvb.linesize[1] + c * 2 + 0] = static_cast<u8>(100 + c);
            nvb.plane_data(1)[r * nvb.linesize[1] + c * 2 + 1] = static_cast<u8>(200 + r);
        }
    VideoFrame nvc;
    CHECK(crop_frame(nvb, 1, 1, 3, 3, nvc) == FrameStatus::Ok);
    CHECK(nvc.valid() && nvc.format == PixelFormat::NV12 && nvc.width == 3 && nvc.height == 3);
    CHECK(nvc.plane_data(0)[0] == 11 && nvc.plane_data(0)[2] == 13);
    CHECK(nvc.plane_data(1)[0] == 100 && nvc.plane_data(1)[1] == 200);
}

static void test_synthetic_source()
{
    SyntheticDesc desc;
    desc.width = 16;
    desc.height = 8;
    desc.frame_rate = 10.0;
    desc.frame_count = 4;
    desc.format = PixelFormat::RGBA8;
    SyntheticFrameSource src(desc);
    CHECK(src.width() == 16 && src.height() == 8);
    CHECK(src.frame_rate() == 10.0);
    CHECK(std::abs(src.duration() - 0.4) < 1e-9);
    CHECK(src.frame_count() == 4);

    VideoFrame f0, f1, f0b;
    CHECK(src.next_frame(f0) == FrameStatus::Ok);
    CHECK(f0.valid() && f0.width == 16 && f0.height == 8);
    CHECK(f0.pts == 0 && std::abs(f0.timestamp_sec) < 1e-9);
    CHECK(src.render_frame(0, f0b) == FrameStatus::Ok);
    CHECK(f0.data == f0b.data);
    CHECK(src.next_frame(f1) == FrameStatus::Ok);
    CHECK(f1.pts == 1 && std::abs(f1.timestamp_sec - 0.1) < 1e-9);
    CHECK(f0.data != f1.data);
    CHECK(src.current_index() == 2);
    VideoFrame f2, f3;
    CHECK(src.next_frame(f2) == FrameStatus::Ok);
    CHECK(src.next_frame(f3) == FrameStatus::Ok);
    CHECK(src.next_frame(f2) == FrameStatus::EndOfStream);
    CHECK(src.render_frame(4, f2) == FrameStatus::InvalidArgument);

    CHECK(src.seek(0.2));
    CHECK(src.current_index() == 2);
    VideoFrame s;
    CHECK(src.next_frame(s) == FrameStatus::Ok);
    CHECK(s.pts == 2);
    CHECK(!src.seek(std::nan("")));
    CHECK(src.seek(-1.0));
    CHECK(src.current_index() == 0);
    CHECK(src.seek(100.0));
    CHECK(src.current_index() == 3);
    src.reset();
    CHECK(src.current_index() == 0);

    desc.loop = true;
    SyntheticFrameSource loop_src(desc);
    VideoFrame tmp;
    for (int i = 0; i < 4; ++i) CHECK(loop_src.next_frame(tmp) == FrameStatus::Ok);
    CHECK(loop_src.next_frame(tmp) == FrameStatus::Ok && tmp.pts == 4);
    CHECK(tmp.timestamp_sec > 0.399 && tmp.timestamp_sec < 0.401);
    CHECK(tmp.data == f0.data);

    desc.format = PixelFormat::RGB24;
    desc.width = 5;
    desc.height = 3;
    SyntheticFrameSource rgb_src(desc);
    CHECK(rgb_src.next_frame(tmp) == FrameStatus::Ok);
    CHECK(tmp.format == PixelFormat::RGB24 && tmp.valid());

    desc.format = PixelFormat::YUV420P;
    desc.width = 12;
    desc.height = 6;
    SyntheticFrameSource yuv_src(desc);
    CHECK(yuv_src.next_frame(tmp) == FrameStatus::Ok);
    CHECK(tmp.format == PixelFormat::YUV420P && tmp.valid());
    VideoFrame conv;
    CHECK(yuv420p_to_rgba8(tmp, conv) == FrameStatus::Ok);
    CHECK(conv.valid() && conv.width == 12 && conv.height == 6);

    desc.format = PixelFormat::NV12;
    SyntheticFrameSource nv_src(desc);
    CHECK(nv_src.next_frame(tmp) == FrameStatus::Ok);
    CHECK(tmp.format == PixelFormat::NV12 && tmp.valid());
    CHECK(yuv_to_rgba8(tmp, conv) == FrameStatus::Ok);
    CHECK(conv.valid() && conv.width == 12 && conv.height == 6);

    SyntheticDesc empty = desc;
    empty.frame_count = 0;
    SyntheticFrameSource empty_src(empty);
    CHECK(empty_src.next_frame(tmp) == FrameStatus::EndOfStream);

    SyntheticDesc bad = desc;
    bad.frame_rate = 0.0;
    CHECK(!empty_src.configure(bad));
    CHECK(empty_src.next_frame(tmp) == FrameStatus::Error);
    bad = desc;
    bad.width = 0;
    CHECK(!empty_src.configure(bad));
    bad = desc;
    bad.frame_rate = std::nan("");
    CHECK(!empty_src.configure(bad));
}

static void test_image_sequence()
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "octa_video_test_tmp";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    CHECK(!ec);

    auto write_frame_file = [&](const std::string &name, u8 top_r, u8 other_r) {
        resource::ImageData img;
        img.width = 4;
        img.height = 4;
        img.channels = 4;
        img.pitch = 16;
        img.data.assign(64, 0);
        // ImageData 行序自底向上：最后一行是顶部
        for (u32 y = 0; y < 4; ++y) {
            const bool is_top_image_row = (y == 3);
            for (u32 x = 0; x < 4; ++x) {
                u8 *px = img.data.data() + y * img.pitch + x * 4;
                px[0] = is_top_image_row ? top_r : other_r;
                px[1] = 10;
                px[2] = 20;
                px[3] = 255;
            }
        }
        std::vector<u8> tga;
        CHECK(resource::encode_tga(img, tga));
        std::ofstream f((dir / name).string(), std::ios::binary);
        f.write(reinterpret_cast<const char *>(tga.data()), static_cast<std::streamsize>(tga.size()));
    };
    write_frame_file("frame_0000.tga", 200, 20);
    write_frame_file("frame_0001.tga", 220, 40);

    std::vector<std::string> paths;
    CHECK(expand_sequence_paths("frame_", 0, 2, 4, ".tga", paths));
    CHECK(paths.size() == 2 && paths[0] == "frame_0000.tga" && paths[1] == "frame_0001.tga");
    CHECK(!expand_sequence_paths("x", 0, -1, 4, ".tga", paths));
    CHECK(!expand_sequence_paths("x", 0, 1, 10, ".tga", paths));

    resource::Vfs vfs;
    CHECK(vfs.add_dir(dir.string()));
    ImageSequenceDesc desc;
    desc.vfs = &vfs;
    desc.frames = paths;
    desc.frame_rate = 10.0;
    ImageSequenceSource src;
    CHECK(src.open(desc));
    CHECK(src.frame_count() == 2);
    CHECK(src.frame_rate() == 10.0);
    CHECK(std::abs(src.duration() - 0.2) < 1e-9);

    VideoFrame f0;
    CHECK(src.next_frame(f0) == FrameStatus::Ok);
    CHECK(f0.valid() && f0.width == 4 && f0.height == 4 && f0.format == PixelFormat::RGBA8);
    // 顶行应为 top_r（验证自底向上 ImageData -> 顶向下视频帧）
    CHECK(pixel_at(f0, 0, 0).r == 200);
    CHECK(pixel_at(f0, 0, 3).r == 20);
    CHECK(pixel_at(f0, 0, 0).g == 10 && pixel_at(f0, 0, 0).b == 20 && pixel_at(f0, 0, 0).a == 255);
    CHECK(f0.pts == 0 && std::abs(f0.timestamp_sec) < 1e-9);
    CHECK(src.width() == 4 && src.height() == 4);

    VideoFrame f1;
    CHECK(src.next_frame(f1) == FrameStatus::Ok);
    CHECK(pixel_at(f1, 0, 0).r == 220);
    CHECK(f1.pts == 1 && std::abs(f1.timestamp_sec - 0.1) < 1e-9);
    CHECK(src.next_frame(f1) == FrameStatus::EndOfStream);
    CHECK(src.current_index() == 2);

    CHECK(src.seek(0.1));
    CHECK(src.current_index() == 1);
    CHECK(src.next_frame(f1) == FrameStatus::Ok && f1.pts == 1);
    CHECK(src.seek(-5.0));
    CHECK(src.current_index() == 0);
    CHECK(src.seek(10.0));
    CHECK(src.current_index() == 1);
    CHECK(!src.seek(std::nan("")));
    src.reset();
    CHECK(src.current_index() == 0);

    // 直接本地文件路径
    ImageSequenceDesc local = desc;
    local.vfs = nullptr;
    std::vector<std::string> local_paths;
    CHECK(expand_sequence_paths((dir / "frame_").string(), 0, 2, 4, ".tga", local_paths));
    local.frames = local_paths;
    ImageSequenceSource local_src(local);
    CHECK(local_src.next_frame(f0) == FrameStatus::Ok);
    CHECK(pixel_at(f0, 0, 0).r == 200);

    // 自定义 decode_override 钩子接管
    int hook_calls = 0;
    VideoHooks hooks;
    hooks.decode_override = [&](const std::vector<u8> &bytes, const std::string &,
                                VideoFrame &out) {
        ++hook_calls;
        if (bytes.empty()) return false;
        if (allocate_frame(2, 2, PixelFormat::RGB24, out) != FrameStatus::Ok) return false;
        for (u32 y = 0; y < 2; ++y)
            for (u32 x = 0; x < 2; ++x) {
                u8 *p = out.plane_data(0) + y * out.linesize[0] + x * 3;
                p[0] = 77;
                p[1] = 88;
                p[2] = 99;
            }
        return true;
    };
    ImageSequenceSource hook_src(desc, &hooks);
    CHECK(hook_src.next_frame(f0) == FrameStatus::Ok);
    CHECK(hook_calls == 1);
    CHECK(f0.format == PixelFormat::RGB24 && f0.width == 2 && f0.height == 2);
    CHECK(f0.plane_data(0)[0] == 77 && f0.plane_data(0)[2] == 99);
    CHECK(f0.plane_data(0)[3] == 77);
    hooks.decode_override = [&](const std::vector<u8> &, const std::string &, VideoFrame &) {
        return false;
    };
    hook_src.reset();
    CHECK(hook_src.next_frame(f0) == FrameStatus::Error);

    // 缺失文件与非法参数
    ImageSequenceDesc missing = desc;
    missing.frames = {"nope_0000.tga"};
    ImageSequenceSource miss_src;
    CHECK(miss_src.open(missing));
    CHECK(miss_src.next_frame(f0) == FrameStatus::Error);
    ImageSequenceDesc invalid = desc;
    invalid.frames.clear();
    CHECK(!miss_src.open(invalid));
    CHECK(miss_src.next_frame(f0) == FrameStatus::Error);
    invalid = desc;
    invalid.frame_rate = 0.0;
    CHECK(!miss_src.open(invalid));

    fs::remove_all(dir, ec);
}

static void test_file_sources_and_output()
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "octa_video_test_files";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    CHECK(!ec);

    // ---- Y4M C420 ----
    std::vector<u8> y4m;
    append_str(y4m, "YUV4MPEG2 W4 H4 F10:1 Ip A1:1 C420\n");
    append_str(y4m, "FRAME\n");
    for (int i = 0; i < 16; ++i) y4m.push_back(235);
    for (int i = 0; i < 4; ++i) y4m.push_back(128);
    for (int i = 0; i < 4; ++i) y4m.push_back(128);
    append_str(y4m, "FRAME\n");
    for (int i = 0; i < 16; ++i) y4m.push_back(81);
    for (int i = 0; i < 4; ++i) y4m.push_back(90);
    for (int i = 0; i < 4; ++i) y4m.push_back(240);

    Y4mSource src;
    CHECK(src.open_memory(y4m));
    CHECK(src.width() == 4 && src.height() == 4 && src.format() == PixelFormat::YUV420P);
    CHECK(src.frame_rate() == 10.0 && src.frame_count() == 2);
    CHECK(std::abs(src.duration() - 0.2) < 1e-9);
    VideoFrame f, rgba;
    CHECK(src.next_frame(f) == FrameStatus::Ok);
    CHECK(f.valid() && f.format == PixelFormat::YUV420P && f.width == 4 && f.height == 4);
    CHECK(f.pts == 0 && f.timestamp_sec == 0.0);
    CHECK(f.plane_data(0)[0] == 235);
    CHECK(f.plane_data(1)[0] == 128 && f.plane_data(2)[0] == 128);
    CHECK(convert_frame(f, PixelFormat::RGBA8, rgba) == FrameStatus::Ok);
    CHECK(pixel_at(rgba, 1, 1).r >= 254 && pixel_at(rgba, 1, 1).g >= 254 &&
          pixel_at(rgba, 1, 1).b >= 254);
    CHECK(src.current_index() == 1);
    CHECK(src.next_frame(f) == FrameStatus::Ok);
    CHECK(f.pts == 1 && std::abs(f.timestamp_sec - 0.1) < 1e-9);
    CHECK(f.plane_data(0)[0] == 81 && f.plane_data(1)[0] == 90 && f.plane_data(2)[0] == 240);
    CHECK(src.next_frame(f) == FrameStatus::EndOfStream);
    CHECK(src.seek(0.1) && src.current_index() == 1);
    CHECK(src.next_frame(f) == FrameStatus::Ok && f.pts == 1);
    CHECK(src.seek(-1.0) && src.current_index() == 0);
    CHECK(src.seek(100.0) && src.current_index() == 1);
    CHECK(!src.seek(std::nan("")));
    src.reset();
    CHECK(src.current_index() == 0);

    // 默认 colorspace、C420jpeg 别名、C422、C444
    {
        std::vector<u8> d;
        append_str(d, "YUV4MPEG2 W2 H2 F24:1\nFRAME\n");
        for (int i = 0; i < 4; ++i) d.push_back(100);
        d.push_back(128);
        d.push_back(128);
        Y4mSource s;
        CHECK(s.open_memory(d));
        CHECK(s.format() == PixelFormat::YUV420P && s.frame_count() == 1);
        CHECK(s.next_frame(f) == FrameStatus::Ok && f.valid());
    }
    {
        std::vector<u8> d;
        append_str(d, "YUV4MPEG2 W2 H2 F24:1 C420jpeg\nFRAME\n");
        for (int i = 0; i < 4; ++i) d.push_back(100);
        d.push_back(128);
        d.push_back(128);
        Y4mSource s;
        CHECK(s.open_memory(d));
        CHECK(s.format() == PixelFormat::YUV420P && s.next_frame(f) == FrameStatus::Ok);
    }
    {
        std::vector<u8> d;
        append_str(d, "YUV4MPEG2 W4 H2 F5:1 C422\nFRAME\n");
        for (int i = 0; i < 8; ++i) d.push_back(static_cast<u8>(10 + i));
        for (int i = 0; i < 4; ++i) d.push_back(static_cast<u8>(20 + i));
        for (int i = 0; i < 4; ++i) d.push_back(static_cast<u8>(30 + i));
        Y4mSource s;
        CHECK(s.open_memory(d));
        CHECK(s.format() == PixelFormat::YUV422P && s.width() == 4 && s.height() == 2);
        CHECK(s.frame_rate() == 5.0 && s.frame_count() == 1);
        CHECK(s.next_frame(f) == FrameStatus::Ok);
        CHECK(f.valid() && f.format == PixelFormat::YUV422P);
        CHECK(f.plane_data(0)[0] == 10 && f.plane_data(0)[7] == 17);
        CHECK(f.plane_data(1)[0] == 20 && f.plane_data(2)[0] == 30);
        CHECK(f.plane_height(1) == 2 && f.plane_width(1) == 2);
    }
    {
        std::vector<u8> d;
        append_str(d, "YUV4MPEG2 W2 H2 F1:1 C444\nFRAME\n");
        for (int i = 0; i < 4; ++i) d.push_back(static_cast<u8>(1 + i));
        for (int i = 0; i < 4; ++i) d.push_back(static_cast<u8>(11 + i));
        for (int i = 0; i < 4; ++i) d.push_back(static_cast<u8>(21 + i));
        Y4mSource s;
        CHECK(s.open_memory(d));
        CHECK(s.format() == PixelFormat::YUV444P && s.width() == 2 && s.height() == 2);
        CHECK(s.next_frame(f) == FrameStatus::Ok);
        CHECK(f.valid() && f.format == PixelFormat::YUV444P);
        CHECK(f.plane_data(0)[3] == 4 && f.plane_data(1)[1] == 12 && f.plane_data(2)[3] == 24);
        CHECK(f.plane_width(1) == 2 && f.plane_height(1) == 2);
    }
    // 本地文件与 VFS
    {
        std::ofstream of((dir / "test.y4m").string(), std::ios::binary);
        of.write(reinterpret_cast<const char *>(y4m.data()), static_cast<std::streamsize>(y4m.size()));
    }
    resource::Vfs vfs;
    CHECK(vfs.add_dir(dir.string()));
    {
        Y4mSource s;
        CHECK(s.open("test.y4m", &vfs));
        CHECK(s.width() == 4 && s.frame_count() == 2);
        CHECK(s.next_frame(f) == FrameStatus::Ok && f.valid());
        Y4mSource l;
        CHECK(l.open((dir / "test.y4m").string()));
        CHECK(l.next_frame(f) == FrameStatus::Ok && f.pts == 0);
    }
    // Y4M 非法输入
    {
        Y4mSource s;
        CHECK(!s.open_memory({}));
        CHECK(s.next_frame(f) == FrameStatus::Error);
        CHECK(!s.seek(0.0));
        std::vector<u8> bad = y4m;
        bad[0] = 'X';
        CHECK(!s.open_memory(bad));
        bad = y4m;
        for (std::size_t i = 0; i + 4 <= bad.size(); ++i) {
            if (std::memcmp(&bad[i], "C420", 4) == 0) {
                std::memcpy(&bad[i], "C411", 4);
                break;
            }
        }
        CHECK(!s.open_memory(bad));
        std::vector<u8> odd;
        append_str(odd, "YUV4MPEG2 W3 H4 F10:1 C420\nFRAME\n");
        CHECK(!s.open_memory(odd));
        std::vector<u8> trunc(y4m.begin(), y4m.end() - 2);
        CHECK(!s.open_memory(trunc));
        std::vector<u8> noframe;
        append_str(noframe, "YUV4MPEG2 W2 H2 F10:1 C420\nNOTFRAME\n");
        CHECK(!s.open_memory(noframe));
    }

    // ---- MJPEG AVI ----
    const std::vector<u8> jpg1 = make_test_jpeg(8, 8, 220, 30, 30);
    const std::vector<u8> jpg2 = make_test_jpeg(8, 8, 30, 40, 220);
    CHECK(!jpg1.empty());
    CHECK(!jpg2.empty());
    const std::vector<u8> avi = build_mjpeg_avi(8, 8, 10, 1, {jpg1, jpg2});
    MjpegAviSource avi_src;
    CHECK(avi_src.open_memory(avi));
    CHECK(avi_src.width() == 8 && avi_src.height() == 8);
    CHECK(std::abs(avi_src.frame_rate() - 10.0) < 1e-9);
    CHECK(avi_src.frame_count() == 2 && std::abs(avi_src.duration() - 0.2) < 1e-9);
    CHECK(avi_src.next_frame(f) == FrameStatus::Ok);
    CHECK(f.valid() && f.format == PixelFormat::RGBA8 && f.width == 8 && f.height == 8);
    CHECK(f.pts == 0 && f.timestamp_sec == 0.0);
    {
        const Px p = pixel_at(f, 4, 4);
        CHECK(p.r >= 160 && p.g <= 110 && p.b <= 110);
    }
    CHECK(avi_src.next_frame(f) == FrameStatus::Ok);
    CHECK(f.pts == 1 && std::abs(f.timestamp_sec - 0.1) < 1e-9);
    {
        const Px p = pixel_at(f, 4, 4);
        CHECK(p.b >= 160 && p.r <= 110 && p.g <= 110);
    }
    CHECK(avi_src.next_frame(f) == FrameStatus::EndOfStream);
    CHECK(avi_src.seek(0.1) && avi_src.current_index() == 1);
    CHECK(avi_src.next_frame(f) == FrameStatus::Ok && f.pts == 1);
    CHECK(avi_src.seek(-1.0) && avi_src.current_index() == 0);
    CHECK(!avi_src.seek(std::nan("")));
    avi_src.reset();
    CHECK(avi_src.current_index() == 0);
    // 本地文件与 VFS
    {
        std::ofstream of((dir / "test.avi").string(), std::ios::binary);
        of.write(reinterpret_cast<const char *>(avi.data()), static_cast<std::streamsize>(avi.size()));
    }
    {
        MjpegAviSource s;
        CHECK(s.open("test.avi", &vfs));
        CHECK(s.width() == 8 && s.frame_count() == 2);
        CHECK(s.next_frame(f) == FrameStatus::Ok && f.width == 8);
        MjpegAviSource l;
        CHECK(l.open((dir / "test.avi").string()));
        CHECK(l.next_frame(f) == FrameStatus::Ok && f.pts == 0);
    }
    // decode_override 接管 AVI 帧解码
    {
        const std::vector<u8> fake_avi =
            build_mjpeg_avi(2, 2, 10, 1, {{'A', 'B', 'C'}, {'D', 'E'}});
        int calls = 0;
        VideoHooks hooks;
        hooks.decode_override = [&](const std::vector<u8> &bytes, const std::string &,
                                    VideoFrame &out) {
            ++calls;
            if (bytes.empty()) return false;
            if (allocate_frame(2, 2, PixelFormat::RGB24, out) != FrameStatus::Ok) return false;
            for (int i = 0; i < 4; ++i) {
                u8 *p = out.plane_data(0) + (i / 2) * out.linesize[0] + (i % 2) * 3;
                p[0] = 0;
                p[1] = 200;
                p[2] = 0;
            }
            return true;
        };
        MjpegAviSource s;
        CHECK(s.open_memory(fake_avi, &hooks));
        CHECK(s.next_frame(f) == FrameStatus::Ok);
        CHECK(calls == 1 && f.format == PixelFormat::RGB24 && f.width == 2);
        CHECK(f.plane_data(0)[0] == 0 && f.plane_data(0)[1] == 200 && f.plane_data(0)[2] == 0);
        hooks.decode_override = [&](const std::vector<u8> &, const std::string &, VideoFrame &) {
            return false;
        };
        s.reset();
        CHECK(s.next_frame(f) == FrameStatus::Error);
    }
    // AVI 非法输入
    {
        MjpegAviSource s;
        CHECK(!s.open_memory({}));
        CHECK(s.next_frame(f) == FrameStatus::Error);
        CHECK(!s.seek(0.0));
        std::vector<u8> trunc(avi.begin(), avi.begin() + static_cast<std::ptrdiff_t>(avi.size() / 2));
        CHECK(!s.open_memory(trunc));
        std::vector<u8> bad = avi;
        for (std::size_t i = 0; i + 4 <= bad.size(); ++i) {
            if (std::memcmp(&bad[i], "MJPG", 4) == 0) std::memcpy(&bad[i], "DIB ", 4);
        }
        CHECK(!s.open_memory(bad));
        const std::vector<u8> noframes = build_mjpeg_avi(8, 8, 10, 1, {});
        CHECK(!s.open_memory(noframes));
    }

    // ---- CallbackVideoOutput ----
    {
        SyntheticDesc sd;
        sd.width = 4;
        sd.height = 4;
        sd.frame_count = 1;
        SyntheticFrameSource ss(sd);
        VideoFrame one;
        CHECK(ss.next_frame(one) == FrameStatus::Ok);
        int out_calls = 0;
        CallbackVideoOutput co;
        co.set_callback([&](const VideoFrame &fr) {
            ++out_calls;
            return fr.width == 4;
        });
        CHECK(co.present(one));
        CHECK(out_calls == 1 && co.presented() == 1);
        co.set_callback([&](const VideoFrame &) { return false; });
        CHECK(!co.present(one));
        CHECK(co.presented() == 1);
        CallbackVideoOutput empty_out;
        CHECK(empty_out.present(one));
        CHECK(empty_out.presented() == 1);
        VideoFrame invalid;
        CHECK(!empty_out.present(invalid));
        CHECK(empty_out.presented() == 1);
    }

    fs::remove_all(dir, ec);
}

static void test_player()
{
    SyntheticDesc sd;
    sd.width = 8;
    sd.height = 8;
    sd.frame_rate = 10.0;
    sd.frame_count = 5;
    SyntheticFrameSource src(sd);
    NullVideoOutput out;
    double clock = 100.0;
    VideoHooks hooks;
    hooks.clock_override = [&]() { return clock; };
    VideoPlayer player;
    CHECK(player.set_source(&src));
    player.set_output(&out);
    player.set_hooks(&hooks);
    player.configure(PlayerDesc{});
    CHECK(player.state() == PlayerState::Stopped);
    CHECK(player.update(clock) == FrameStatus::Ok);
    CHECK(player.stats().frames_presented == 0);

    player.play();
    CHECK(player.state() == PlayerState::Playing);
    CHECK(player.update(clock) == FrameStatus::Ok);
    CHECK(player.stats().frames_presented == 1);
    CHECK(out.presented() == 1);
    CHECK(out.last_timestamp() == 0.0 && out.last_width() == 8 && out.last_height() == 8);
    CHECK(player.update(clock + 0.05) == FrameStatus::Ok);
    CHECK(player.stats().frames_presented == 1);
    CHECK(player.update(clock + 0.1) == FrameStatus::Ok);
    CHECK(player.stats().frames_presented == 2);
    CHECK(out.last_timestamp() > 0.099 && out.last_timestamp() < 0.101);
    CHECK(player.current_time() > 0.099 && player.current_time() < 0.101);

    // 暂停期间不推进
    player.pause();
    CHECK(player.state() == PlayerState::Paused);
    CHECK(player.update(clock + 10.0) == FrameStatus::Ok);
    CHECK(player.stats().frames_presented == 2);

    // 拖动与继续播放
    CHECK(player.seek(0.3));
    CHECK(std::abs(player.current_time() - 0.3) < 1e-9);
    player.play();
    CHECK(player.update(clock) == FrameStatus::Ok);
    CHECK(player.stats().frames_presented == 3);
    CHECK(out.last_timestamp() > 0.299 && out.last_timestamp() < 0.301);

    // 播完触发 EndOfStream
    FrameStatus st = FrameStatus::Ok;
    for (int i = 0; i < 4 && st == FrameStatus::Ok; ++i) st = player.update(clock + 1.0);
    CHECK(st == FrameStatus::EndOfStream);
    CHECK(player.stats().ended);
    CHECK(player.stats().frames_presented == 4);
    CHECK(player.state() == PlayerState::Paused);

    // stop 复位
    player.stop();
    CHECK(player.state() == PlayerState::Stopped);
    CHECK(player.stats().frames_presented == 0);
    CHECK(src.current_index() == 0);

    // 丢帧策略：落后超过 1.5 帧丢弃
    player.configure(PlayerDesc{false, true, 1.0});
    clock = 200.0;
    out.reset();
    player.play();
    CHECK(player.update(200.36) == FrameStatus::Ok);
    CHECK(player.stats().frames_presented == 1);
    CHECK(player.stats().frames_dropped == 3);
    CHECK(player.current_time() > 0.299 && player.current_time() < 0.301);
    CHECK(player.update(200.4) == FrameStatus::EndOfStream);
    CHECK(player.stats().frames_presented == 2);
    CHECK(player.stats().ended);

    // 循环播放
    SyntheticDesc ld = sd;
    ld.frame_count = 3;
    ld.loop = false;
    SyntheticFrameSource lsrc(ld);
    NullVideoOutput lout;
    VideoPlayer lp;
    lp.set_source(&lsrc);
    lp.set_output(&lout);
    lp.set_hooks(&hooks);
    PlayerDesc ldesc;
    ldesc.loop = true;
    lp.configure(ldesc);
    clock = 0.0;
    lp.play();
    CHECK(lp.update(0.0) == FrameStatus::Ok);
    CHECK(lp.stats().frames_presented == 1);
    CHECK(lp.update(0.1) == FrameStatus::Ok);
    CHECK(lp.stats().frames_presented == 2);
    CHECK(lp.update(0.2) == FrameStatus::Ok);
    CHECK(lp.stats().frames_presented == 4);
    CHECK(lout.last_timestamp() == 0.0);

    // 倍速播放
    SyntheticFrameSource fsrc(sd);
    NullVideoOutput fout;
    VideoPlayer fp;
    fp.set_source(&fsrc);
    fp.set_output(&fout);
    fp.set_hooks(&hooks);
    fp.configure(PlayerDesc{false, false, 2.0});
    clock = 0.0;
    fp.play();
    CHECK(fp.update(0.0) == FrameStatus::Ok);
    CHECK(fp.stats().frames_presented == 1);
    CHECK(fp.update(0.05) == FrameStatus::Ok);
    CHECK(fp.stats().frames_presented == 2);

    // post_process 钩子：拒绝第 1 帧并修改第 0 帧
    SyntheticFrameSource hsrc(sd);
    NullVideoOutput hout;
    VideoPlayer hp;
    int post_calls = 0;
    VideoHooks phooks;
    phooks.clock_override = [&]() { return clock; };
    phooks.post_process = [&](VideoFrame &frame) {
        ++post_calls;
        if (frame.pts == 1) return false;
        frame.pts += 100;
        return true;
    };
    clock = 0.0;
    hp.set_source(&hsrc);
    hp.set_output(&hout);
    hp.set_hooks(&phooks);
    hp.play();
    CHECK(hp.update(0.0) == FrameStatus::Ok);
    CHECK(post_calls == 1);
    CHECK(hp.stats().frames_presented == 1);
    CHECK(hp.stats().frames_dropped == 0);
    CHECK(hp.update(0.1) == FrameStatus::Ok);
    CHECK(post_calls == 2);
    CHECK(hp.stats().frames_presented == 1);
    CHECK(hp.stats().frames_dropped == 1);

    // 非法参数与缺失依赖
    CHECK(player.update(std::nan("")) == FrameStatus::InvalidArgument);
    VideoPlayer badp;
    CHECK(badp.update(0.0) == FrameStatus::Ok);
    badp.set_source(&src);
    badp.play();
    CHECK(badp.update(0.0) == FrameStatus::InvalidArgument);
    CHECK(!badp.seek(std::nan("")));
    CHECK(badp.seek(0.0));
    PlayerDesc weird;
    weird.speed = -3.0;
    badp.configure(weird);
    badp.set_output(&out);
    badp.stop();
    badp.play();
    CHECK(badp.update(0.0) == FrameStatus::Ok);
}

int main()
{
    test_meta_and_frame();
    test_converters();
    test_resize_crop();
    test_synthetic_source();
    test_image_sequence();
    test_file_sources_and_output();
    test_player();
    std::printf("[video-test] RESULT: %d passed, %d failed\n", g_total - g_failed, g_failed);
    return g_failed ? 1 : 0;
}
