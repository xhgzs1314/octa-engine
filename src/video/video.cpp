#include "video/video.h"

#include "resource/image.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <utility>

namespace octa::video {

namespace {

constexpr u32 kMaxFrameDim = 16384;
constexpr u64 kMaxFrameBytes = 1ull << 31;

struct Color4 {
    u8 r = 0, g = 0, b = 0, a = 255;
};

inline int clamp_int(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

inline u8 clamp_u8(int v)
{
    return static_cast<u8>(clamp_int(v, 0, 255));
}

inline int clamp_index(int v, int n)
{
    return v < 0 ? 0 : (v >= n ? n - 1 : v);
}

inline u32 ceil_div(u32 a, u32 b)
{
    return (a + b - 1u) / b;
}

inline u32 rd_u32le(const u8 *p)
{
    return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
           (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
}

inline u16 rd_u16le(const u8 *p)
{
    return static_cast<u16>(p[0] | (static_cast<u16>(p[1]) << 8));
}

inline bool fourcc_eq(const u8 *p, const char *s)
{
    return std::memcmp(p, s, 4) == 0;
}

inline char ascii_lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

inline bool fourcc_ieq(const u8 *p, const char *s)
{
    for (int i = 0; i < 4; ++i) {
        if (ascii_lower(static_cast<char>(p[i])) != ascii_lower(s[i])) return false;
    }
    return true;
}

bool read_local_file(const std::string &path, std::vector<u8> &out)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    f.seekg(0, std::ios::end);
    const std::streamoff size = f.tellg();
    if (size < 0) return false;
    f.seekg(0, std::ios::beg);
    out.resize(static_cast<std::size_t>(size));
    if (size > 0 && !f.read(reinterpret_cast<char *>(out.data()), size)) return false;
    return true;
}

bool read_source_bytes(const std::string &path, resource::Vfs *vfs, std::vector<u8> &out)
{
    if (vfs) return vfs->read_file(path, out) && !out.empty();
    return read_local_file(path, out) && !out.empty();
}

inline void get_subsampling(PixelFormat f, u32 &sx, u32 &sy)
{
    switch (f) {
        case PixelFormat::YUV420P:
        case PixelFormat::NV12:
            sx = 2;
            sy = 2;
            break;
        case PixelFormat::YUV422P:
            sx = 2;
            sy = 1;
            break;
        default:
            sx = 1;
            sy = 1;
            break;
    }
}

inline bool is_yuv_format(PixelFormat f)
{
    return f == PixelFormat::YUV420P || f == PixelFormat::YUV422P || f == PixelFormat::YUV444P ||
           f == PixelFormat::NV12;
}

struct YuvCoeffs {
    double yscale;
    double yoffset;
    double crv;
    double cgu;
    double cgv;
    double cbu;
};

YuvCoeffs make_yuv_coeffs(ColorMatrix matrix, ColorRange range)
{
    const bool limited = range == ColorRange::Limited;
    YuvCoeffs c{};
    c.yscale = limited ? 255.0 / 219.0 : 1.0;
    c.yoffset = limited ? 16.0 : 0.0;
    if (matrix == ColorMatrix::BT601) {
        if (limited) {
            c.crv = 1.59602678;
            c.cgu = 0.39176229;
            c.cgv = 0.81296765;
            c.cbu = 2.01723214;
        } else {
            c.crv = 1.402;
            c.cgu = 0.344136;
            c.cgv = 0.714136;
            c.cbu = 1.772;
        }
    } else {
        if (limited) {
            c.crv = 1.79274107;
            c.cgu = 0.21324861;
            c.cgv = 0.53290933;
            c.cbu = 2.11240179;
        } else {
            c.crv = 1.5748;
            c.cgu = 0.187324;
            c.cgv = 0.468124;
            c.cbu = 1.8556;
        }
    }
    return c;
}

struct AxisTaps {
    int i0;
    int i1;
    u32 w0;
    u32 w1;
};

// 色度双线性坐标映射（权重和为 4）：子采样 1 → 单点；2 → 像素中心落在相邻色度样本间 1:3
AxisTaps axis_taps(int pos, u32 sub, int count)
{
    if (sub == 1) {
        const int i = clamp_index(pos, count);
        return AxisTaps{i, i, 4, 0};
    }
    const int c = pos >> 1;
    if (pos & 1) {
        return AxisTaps{clamp_index(c, count), clamp_index(c + 1, count), 3, 1};
    }
    return AxisTaps{clamp_index(c - 1, count), clamp_index(c, count), 1, 3};
}

u8 sample_chroma(const u8 *plane, u32 stride, u32 comp_offset, u32 comp_step, int cw, int ch,
                 int x, int y, u32 sub_x, u32 sub_y, bool bilinear)
{
    if (!bilinear) {
        const int cx = clamp_index(sub_x == 1 ? x : (x >> 1), cw);
        const int cy = clamp_index(sub_y == 1 ? y : (y >> 1), ch);
        return plane[static_cast<std::size_t>(cy) * stride +
                     static_cast<std::size_t>(cx) * comp_step + comp_offset];
    }
    const AxisTaps tx = axis_taps(x, sub_x, cw);
    const AxisTaps ty = axis_taps(y, sub_y, ch);
    auto at = [&](int i, int j) -> u32 {
        return plane[static_cast<std::size_t>(j) * stride +
                     static_cast<std::size_t>(i) * comp_step + comp_offset];
    };
    const u32 s = tx.w0 * ty.w0 * at(tx.i0, ty.i0) + tx.w1 * ty.w0 * at(tx.i1, ty.i0) +
                  tx.w0 * ty.w1 * at(tx.i0, ty.i1) + tx.w1 * ty.w1 * at(tx.i1, ty.i1);
    return static_cast<u8>((s + 8u) >> 4);
}

inline void yuv_to_rgb(const YuvCoeffs &c, int y, int u, int v, Color4 &out)
{
    const double yf = (static_cast<double>(y) - c.yoffset) * c.yscale;
    const double uf = static_cast<double>(u) - 128.0;
    const double vf = static_cast<double>(v) - 128.0;
    const double r = yf + c.crv * vf;
    const double g = yf - c.cgu * uf - c.cgv * vf;
    const double b = yf + c.cbu * uf;
    out.r = clamp_u8(static_cast<int>(std::floor(r + 0.5)));
    out.g = clamp_u8(static_cast<int>(std::floor(g + 0.5)));
    out.b = clamp_u8(static_cast<int>(std::floor(b + 0.5)));
    out.a = 255;
}

struct RgbToYuvCoeffs {
    double kr;
    double kg;
    double kb;
    double y_offset;
    double y_scale;
    double c_scale;
};

RgbToYuvCoeffs make_rgb_to_yuv_coeffs(ColorMatrix matrix, ColorRange range)
{
    RgbToYuvCoeffs c{};
    if (matrix == ColorMatrix::BT601) {
        c.kr = 0.299;
        c.kg = 0.587;
        c.kb = 0.114;
    } else {
        c.kr = 0.2126;
        c.kg = 0.7152;
        c.kb = 0.0722;
    }
    if (range == ColorRange::Limited) {
        c.y_offset = 16.0;
        c.y_scale = 219.0 / 255.0;
        c.c_scale = 224.0 / 255.0;
    } else {
        c.y_offset = 0.0;
        c.y_scale = 1.0;
        c.c_scale = 1.0;
    }
    return c;
}

Color4 synthetic_pixel(u32 x, u32 y, u32 w, u32 h, u32 frame)
{
    int r = w > 1 ? static_cast<int>(x * 255u / (w - 1)) : 0;
    int g = h > 1 ? static_cast<int>(y * 255u / (h - 1)) : 0;
    int b = static_cast<int>((frame * 16u + ((x ^ y) & 63u)) & 255u);
    if (w > 0) {
        const u32 bar_w = std::max(1u, w / 8u);
        const u32 bar = (frame * 3u) % w;
        if (x >= bar && x < bar + bar_w) {
            r = 255;
            g = 255;
            b = 255;
        }
    }
    return Color4{clamp_u8(r), clamp_u8(g), clamp_u8(b), 255};
}

// 通用单平面重采样：每样本 comps 字节（packed bpp 或 YUV 平面 1 / NV12 UV 2）
void resample_plane(const u8 *src, u32 src_stride, u32 sw, u32 sh, u32 comps, u8 *dst,
                    u32 dst_stride, u32 dw, u32 dh, ScaleFilter filter)
{
    const double sx_scale = static_cast<double>(sw) / dw;
    const double sy_scale = static_cast<double>(sh) / dh;
    for (u32 dy = 0; dy < dh; ++dy) {
        u8 *drow = dst + static_cast<std::size_t>(dy) * dst_stride;
        if (filter == ScaleFilter::Nearest) {
            const int sy = clamp_index(static_cast<int>(std::floor((dy + 0.5) * sy_scale)),
                                       static_cast<int>(sh));
            const u8 *srow = src + static_cast<std::size_t>(sy) * src_stride;
            for (u32 dx = 0; dx < dw; ++dx) {
                const int sx = clamp_index(static_cast<int>(std::floor((dx + 0.5) * sx_scale)),
                                           static_cast<int>(sw));
                std::memcpy(drow + static_cast<std::size_t>(dx) * comps,
                            srow + static_cast<std::size_t>(sx) * comps, comps);
            }
            continue;
        }
        const double fy = (dy + 0.5) * sy_scale - 0.5;
        const int y0 = static_cast<int>(std::floor(fy));
        const double ty = fy - y0;
        const int iy0 = clamp_index(y0, static_cast<int>(sh));
        const int iy1 = clamp_index(y0 + 1, static_cast<int>(sh));
        const u8 *srow0 = src + static_cast<std::size_t>(iy0) * src_stride;
        const u8 *srow1 = src + static_cast<std::size_t>(iy1) * src_stride;
        for (u32 dx = 0; dx < dw; ++dx) {
            const double fx = (dx + 0.5) * sx_scale - 0.5;
            const int x0 = static_cast<int>(std::floor(fx));
            const double tx = fx - x0;
            const int ix0 = clamp_index(x0, static_cast<int>(sw));
            const int ix1 = clamp_index(x0 + 1, static_cast<int>(sw));
            for (u32 k = 0; k < comps; ++k) {
                const double top = srow0[static_cast<std::size_t>(ix0) * comps + k] * (1.0 - tx) +
                                   srow0[static_cast<std::size_t>(ix1) * comps + k] * tx;
                const double bot = srow1[static_cast<std::size_t>(ix0) * comps + k] * (1.0 - tx) +
                                   srow1[static_cast<std::size_t>(ix1) * comps + k] * tx;
                const double v = top * (1.0 - ty) + bot * ty;
                drow[static_cast<std::size_t>(dx) * comps + k] = clamp_u8(
                    static_cast<int>(std::floor(v + 0.5)));
            }
        }
    }
}

bool split_rate_token(const std::string &tok, double &out)
{
    const std::size_t colon = tok.find(':');
    if (colon == std::string::npos) return false;
    try {
        const double a = std::stod(tok.substr(0, colon));
        const double b = std::stod(tok.substr(colon + 1));
        if (!(a > 0.0) || !(b > 0.0) || !std::isfinite(a) || !std::isfinite(b)) return false;
        out = a / b;
        return out > 0.0;
    } catch (...) {
        return false;
    }
}

bool parse_y4m_file(const std::vector<u8> &data, u32 &w, u32 &h, PixelFormat &fmt, double &fps,
                    std::size_t &frame_bytes, std::vector<std::size_t> &offsets)
{
    offsets.clear();
    if (data.size() < 10) return false;
    std::size_t nl = 0;
    while (nl < data.size() && data[nl] != '\n') ++nl;
    if (nl >= data.size() || nl > 4096) return false;
    std::string line(reinterpret_cast<const char *>(data.data()), nl);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::size_t p = 0;
    bool first = true;
    bool have_w = false, have_h = false;
    w = h = 0;
    fmt = PixelFormat::YUV420P;
    fps = 25.0;
    while (p < line.size()) {
        while (p < line.size() && (line[p] == ' ' || line[p] == '\t')) ++p;
        if (p >= line.size()) break;
        const std::size_t q = line.find_first_of(" \t", p);
        const std::string tok = line.substr(p, q == std::string::npos ? std::string::npos : q - p);
        p = (q == std::string::npos) ? line.size() : q;
        if (first) {
            if (tok != "YUV4MPEG2") return false;
            first = false;
            continue;
        }
        if (tok.size() < 2) return false;
        const char key = tok[0];
        const std::string val = tok.substr(1);
        if (key == 'W') {
            try {
                const long v = std::stol(val);
                if (v <= 0 || v > static_cast<long>(kMaxFrameDim)) return false;
                w = static_cast<u32>(v);
                have_w = true;
            } catch (...) {
                return false;
            }
        } else if (key == 'H') {
            try {
                const long v = std::stol(val);
                if (v <= 0 || v > static_cast<long>(kMaxFrameDim)) return false;
                h = static_cast<u32>(v);
                have_h = true;
            } catch (...) {
                return false;
            }
        } else if (key == 'F') {
            if (!split_rate_token(val, fps)) return false;
        } else if (key == 'C') {
            std::string c;
            for (char ch : val) c += ascii_lower(ch);
            if (c == "420" || c == "420jpeg" || c == "420mpeg2" || c == "420paldv") {
                fmt = PixelFormat::YUV420P;
            } else if (c == "422") {
                fmt = PixelFormat::YUV422P;
            } else if (c == "444") {
                fmt = PixelFormat::YUV444P;
            } else {
                return false;
            }
        }
    }
    if (!have_w || !have_h) return false;
    u32 sx = 1, sy = 1;
    get_subsampling(fmt, sx, sy);
    if ((w % sx) != 0 || (h % sy) != 0) return false;
    const u64 y_size = static_cast<u64>(w) * h;
    const u64 c_size = static_cast<u64>(w / sx) * (h / sy) * 2u;
    if (y_size + c_size > kMaxFrameBytes) return false;
    frame_bytes = static_cast<std::size_t>(y_size + c_size);
    std::size_t pos = nl + 1;
    while (pos < data.size()) {
        if (data.size() - pos < 5 || std::memcmp(data.data() + pos, "FRAME", 5) != 0) {
            return false;
        }
        std::size_t e = pos;
        while (e < data.size() && data[e] != '\n') ++e;
        if (e >= data.size()) return false;
        if (e > pos + 5) {
            const char c = static_cast<char>(data[pos + 5]);
            if (c != ' ' && c != '\r' && c != '\t') return false;
        }
        const std::size_t payload = e + 1;
        if (payload + frame_bytes > data.size()) return false;
        offsets.push_back(payload);
        pos = payload + frame_bytes;
    }
    return !offsets.empty();
}

// ---- MJPEG-in-AVI parser ----
struct AviState {
    u32 width = 0;
    u32 height = 0;
    u32 microsec_per_frame = 0;
    double fps = 0.0;
    int video_stream_index = -1;
    std::vector<std::pair<std::size_t, std::size_t>> frames;
};

struct AviStreamState {
    bool is_video = false;
    bool mjpeg = false;
    u32 scale = 0;
    u32 rate = 0;
    u32 width = 0;
    u32 height = 0;
};

bool parse_avi_strl(const std::vector<u8> &d, std::size_t begin, std::size_t end,
                    AviStreamState &st)
{
    std::size_t pos = begin;
    while (pos + 8 <= end) {
        const u8 *id = d.data() + pos;
        const u32 size = rd_u32le(d.data() + pos + 4);
        const std::size_t data_start = pos + 8;
        if (static_cast<u64>(data_start) + size > end) return false;
        if (fourcc_eq(id, "strh") && size >= 48) {
            const u8 *p = d.data() + data_start;
            st.is_video = fourcc_ieq(p, "vids");
            const u8 *handler = p + 4;
            st.mjpeg = fourcc_ieq(handler, "mjpg") || fourcc_ieq(handler, "jpeg") ||
                       fourcc_ieq(handler, "dmb1");
            st.scale = rd_u32le(p + 20);
            st.rate = rd_u32le(p + 24);
        } else if (fourcc_eq(id, "strf") && size >= 40) {
            const u8 *p = d.data() + data_start;
            const u32 w = rd_u32le(p + 4);
            const i32 h = static_cast<i32>(rd_u32le(p + 8));
            if (w > 0 && w <= kMaxFrameDim) st.width = w;
            const u32 ah = static_cast<u32>(h < 0 ? -h : h);
            if (ah > 0 && ah <= kMaxFrameDim) st.height = ah;
            if (fourcc_ieq(p + 16, "mjpg") || fourcc_ieq(p + 16, "jpeg") ||
                fourcc_ieq(p + 16, "dmb1")) {
                st.mjpeg = true;
            }
        }
        pos = data_start + size + (size & 1u);
    }
    return true;
}

bool parse_avi_hdrl(const std::vector<u8> &d, std::size_t begin, std::size_t end, AviState &out)
{
    std::size_t pos = begin;
    int stream_counter = 0;
    while (pos + 8 <= end) {
        const u8 *id = d.data() + pos;
        const u32 size = rd_u32le(d.data() + pos + 4);
        const std::size_t data_start = pos + 8;
        if (static_cast<u64>(data_start) + size > end) return false;
        if (fourcc_eq(id, "avih") && size >= 40) {
            const u8 *p = d.data() + data_start;
            out.microsec_per_frame = rd_u32le(p);
            const u32 w = rd_u32le(p + 32);
            const u32 h = rd_u32le(p + 36);
            if (w > 0 && w <= kMaxFrameDim) out.width = w;
            if (h > 0 && h <= kMaxFrameDim) out.height = h;
        } else if (fourcc_eq(id, "LIST") && size >= 4) {
            const u8 *type = d.data() + data_start;
            if (fourcc_eq(type, "strl")) {
                AviStreamState st;
                if (!parse_avi_strl(d, data_start + 4, data_start + size, st)) return false;
                if (st.is_video && st.mjpeg && out.video_stream_index < 0) {
                    out.video_stream_index = stream_counter;
                    if (st.width > 0) out.width = st.width;
                    if (st.height > 0) out.height = st.height;
                    if (st.scale > 0 && st.rate > 0) out.fps = static_cast<double>(st.rate) / st.scale;
                }
                ++stream_counter;
            }
        }
        pos = data_start + size + (size & 1u);
    }
    return true;
}

bool is_avi_frame_chunk(const u8 *id, int stream_index)
{
    if (id[0] < '0' || id[0] > '9' || id[1] < '0' || id[1] > '9') return false;
    const int sid = (id[0] - '0') * 10 + (id[1] - '0');
    if (sid != stream_index) return false;
    const char c2 = ascii_lower(static_cast<char>(id[2]));
    const char c3 = ascii_lower(static_cast<char>(id[3]));
    return c2 == 'd' && (c3 == 'c' || c3 == 'b');
}

bool parse_avi_movi(const std::vector<u8> &d, std::size_t begin, std::size_t end, AviState &out)
{
    std::size_t pos = begin;
    while (pos + 8 <= end) {
        const u8 *id = d.data() + pos;
        const u32 size = rd_u32le(d.data() + pos + 4);
        const std::size_t data_start = pos + 8;
        if (static_cast<u64>(data_start) + size > end) return false;
        if (fourcc_eq(id, "LIST") && size >= 4) {
            const u8 *type = d.data() + data_start;
            if (fourcc_eq(type, "rec ")) {
                if (!parse_avi_movi(d, data_start + 4, data_start + size, out)) return false;
            }
        } else if (out.video_stream_index >= 0 && is_avi_frame_chunk(id, out.video_stream_index)) {
            if (size > 0) out.frames.emplace_back(data_start, size);
        }
        pos = data_start + size + (size & 1u);
    }
    return true;
}

bool parse_avi_file(const std::vector<u8> &d, AviState &out)
{
    if (d.size() < 12) return false;
    if (!fourcc_eq(d.data(), "RIFF") || !fourcc_eq(d.data() + 8, "AVI ")) return false;
    const u32 riff_size = rd_u32le(d.data() + 4);
    if (riff_size < 4) return false;
    const u64 total = 8ull + riff_size;
    const std::size_t end = total < d.size() ? static_cast<std::size_t>(total) : d.size();
    std::size_t pos = 12;
    while (pos + 8 <= end) {
        const u8 *id = d.data() + pos;
        const u32 size = rd_u32le(d.data() + pos + 4);
        const std::size_t data_start = pos + 8;
        if (static_cast<u64>(data_start) + size > end) return false;
        if (fourcc_eq(id, "LIST") && size >= 4) {
            const u8 *type = d.data() + data_start;
            if (fourcc_eq(type, "hdrl")) {
                if (!parse_avi_hdrl(d, data_start + 4, data_start + size, out)) return false;
            } else if (fourcc_eq(type, "movi")) {
                if (!parse_avi_movi(d, data_start + 4, data_start + size, out)) return false;
            }
        }
        pos = data_start + size + (size & 1u);
    }
    if (out.video_stream_index < 0 || out.frames.empty()) return false;
    if (out.width == 0 || out.height == 0) return false;
    if (!(out.fps > 0.0) && out.microsec_per_frame > 0) {
        out.fps = 1000000.0 / out.microsec_per_frame;
    }
    if (!(out.fps > 0.0) || !std::isfinite(out.fps)) out.fps = 25.0;
    return true;
}

}  // namespace

const char *pixel_format_name(PixelFormat f)
{
    switch (f) {
        case PixelFormat::RGBA8: return "RGBA8";
        case PixelFormat::RGB24: return "RGB24";
        case PixelFormat::YUV420P: return "YUV420P";
        case PixelFormat::YUV422P: return "YUV422P";
        case PixelFormat::YUV444P: return "YUV444P";
        case PixelFormat::NV12: return "NV12";
    }
    return "unknown";
}

const char *frame_status_name(FrameStatus s)
{
    switch (s) {
        case FrameStatus::Ok: return "ok";
        case FrameStatus::EndOfStream: return "end_of_stream";
        case FrameStatus::Error: return "error";
        case FrameStatus::InvalidArgument: return "invalid_argument";
        case FrameStatus::Unsupported: return "unsupported";
    }
    return "unknown";
}

u32 pixel_format_channels(PixelFormat f)
{
    switch (f) {
        case PixelFormat::RGBA8: return 4;
        case PixelFormat::RGB24: return 3;
        case PixelFormat::YUV420P:
        case PixelFormat::YUV422P:
        case PixelFormat::YUV444P:
        case PixelFormat::NV12:
            return 3;
    }
    return 0;
}

u32 pixel_format_bytes_per_pixel(PixelFormat f)
{
    switch (f) {
        case PixelFormat::RGBA8: return 4;
        case PixelFormat::RGB24: return 3;
        case PixelFormat::YUV420P:
        case PixelFormat::YUV422P:
        case PixelFormat::YUV444P:
        case PixelFormat::NV12:
            return 0;
    }
    return 0;
}

bool pixel_format_is_yuv(PixelFormat f)
{
    return is_yuv_format(f);
}

bool pixel_format_subsampling(PixelFormat f, u32 &sub_x, u32 &sub_y)
{
    if (!is_yuv_format(f)) return false;
    get_subsampling(f, sub_x, sub_y);
    return true;
}

u32 VideoFrame::plane_count() const
{
    if (format == PixelFormat::NV12) return 2;
    if (format == PixelFormat::YUV420P || format == PixelFormat::YUV422P ||
        format == PixelFormat::YUV444P) {
        return 3;
    }
    if (format == PixelFormat::RGBA8 || format == PixelFormat::RGB24) return 1;
    return 0;
}

u32 VideoFrame::plane_width(int plane) const
{
    if (plane < 0 || plane >= static_cast<int>(plane_count())) return 0;
    if (plane == 0) return width;
    u32 sx = 1, sy = 1;
    get_subsampling(format, sx, sy);
    (void)sy;
    return ceil_div(width, sx);
}

u32 VideoFrame::plane_height(int plane) const
{
    if (plane < 0 || plane >= static_cast<int>(plane_count())) return 0;
    if (plane == 0) return height;
    u32 sx = 1, sy = 1;
    get_subsampling(format, sx, sy);
    (void)sx;
    return ceil_div(height, sy);
}

const u8 *VideoFrame::plane_data(int plane) const
{
    if (plane < 0 || plane >= static_cast<int>(plane_count())) return nullptr;
    if (plane_offset[plane] >= data.size()) return nullptr;
    return data.data() + plane_offset[plane];
}

u8 *VideoFrame::plane_data(int plane)
{
    if (plane < 0 || plane >= static_cast<int>(plane_count())) return nullptr;
    if (plane_offset[plane] >= data.size()) return nullptr;
    return data.data() + plane_offset[plane];
}

void VideoFrame::clear()
{
    width = 0;
    height = 0;
    format = PixelFormat::RGBA8;
    linesize = {};
    plane_offset = {};
    data.clear();
    pts = 0;
    timestamp_sec = 0.0;
}

bool VideoFrame::valid() const
{
    if (width == 0 || height == 0 || width > kMaxFrameDim || height > kMaxFrameDim) return false;
    if (data.empty()) return false;
    switch (format) {
        case PixelFormat::RGBA8:
        case PixelFormat::RGB24: {
            const u64 bpp = pixel_format_bytes_per_pixel(format);
            if (linesize[0] < static_cast<u64>(width) * bpp) return false;
            const u64 need = plane_offset[0] + static_cast<u64>(linesize[0]) * height;
            return need <= data.size();
        }
        case PixelFormat::YUV420P:
        case PixelFormat::YUV422P:
        case PixelFormat::YUV444P: {
            u32 sx = 1, sy = 1;
            get_subsampling(format, sx, sy);
            const u32 cw = ceil_div(width, sx);
            const u32 ch = ceil_div(height, sy);
            if (linesize[0] < width || linesize[1] < cw || linesize[2] < cw) return false;
            const u64 yend = plane_offset[0] + static_cast<u64>(linesize[0]) * height;
            const u64 uend = plane_offset[1] + static_cast<u64>(linesize[1]) * ch;
            const u64 vend = plane_offset[2] + static_cast<u64>(linesize[2]) * ch;
            return yend <= data.size() && uend <= data.size() && vend <= data.size();
        }
        case PixelFormat::NV12: {
            const u32 cw = ceil_div(width, 2);
            const u32 ch = ceil_div(height, 2);
            if (linesize[0] < width || linesize[1] < cw * 2) return false;
            const u64 yend = plane_offset[0] + static_cast<u64>(linesize[0]) * height;
            const u64 uvend = plane_offset[1] + static_cast<u64>(linesize[1]) * ch;
            return yend <= data.size() && uvend <= data.size();
        }
    }
    return false;
}

FrameStatus allocate_frame(u32 width, u32 height, PixelFormat format, VideoFrame &out)
{
    if (width == 0 || height == 0 || width > kMaxFrameDim || height > kMaxFrameDim) {
        return FrameStatus::InvalidArgument;
    }
    VideoFrame f;
    f.width = width;
    f.height = height;
    f.format = format;
    u64 total = 0;
    switch (format) {
        case PixelFormat::RGBA8:
        case PixelFormat::RGB24: {
            const u32 bpp = pixel_format_bytes_per_pixel(format);
            const u64 stride = static_cast<u64>(width) * bpp;
            total = stride * height;
            f.linesize[0] = static_cast<u32>(stride);
            f.plane_offset[0] = 0;
            break;
        }
        case PixelFormat::YUV420P:
        case PixelFormat::YUV422P:
        case PixelFormat::YUV444P: {
            u32 sx = 1, sy = 1;
            get_subsampling(format, sx, sy);
            const u64 cw = ceil_div(width, sx);
            const u64 ch = ceil_div(height, sy);
            const u64 ysize = static_cast<u64>(width) * height;
            const u64 csize = cw * ch;
            total = ysize + csize * 2;
            if (cw > 0xFFFFFFFFull) return FrameStatus::InvalidArgument;
            f.linesize[0] = width;
            f.linesize[1] = static_cast<u32>(cw);
            f.linesize[2] = static_cast<u32>(cw);
            f.plane_offset[0] = 0;
            f.plane_offset[1] = static_cast<std::size_t>(ysize);
            f.plane_offset[2] = static_cast<std::size_t>(ysize + csize);
            break;
        }
        case PixelFormat::NV12: {
            const u64 cw = ceil_div(width, 2);
            const u64 ch = ceil_div(height, 2);
            const u64 ysize = static_cast<u64>(width) * height;
            const u64 csize = cw * ch * 2;
            total = ysize + csize;
            if (cw * 2 > 0xFFFFFFFFull) return FrameStatus::InvalidArgument;
            f.linesize[0] = width;
            f.linesize[1] = static_cast<u32>(cw * 2);
            f.plane_offset[0] = 0;
            f.plane_offset[1] = static_cast<std::size_t>(ysize);
            break;
        }
        default:
            return FrameStatus::Unsupported;
    }
    if (total > kMaxFrameBytes || total > std::numeric_limits<std::size_t>::max()) {
        return FrameStatus::InvalidArgument;
    }
    f.data.resize(static_cast<std::size_t>(total));
    out = std::move(f);
    return FrameStatus::Ok;
}

namespace {

FrameStatus yuv_to_rgba_impl(const VideoFrame &src, VideoFrame &dst, const ConvertOptions &opt)
{
    if (!src.valid() || !is_yuv_format(src.format)) return FrameStatus::InvalidArgument;
    VideoFrame out;
    const FrameStatus st = allocate_frame(src.width, src.height, PixelFormat::RGBA8, out);
    if (st != FrameStatus::Ok) return st;
    const YuvCoeffs co = make_yuv_coeffs(opt.matrix, opt.range);
    u32 sub_x = 1, sub_y = 1;
    get_subsampling(src.format, sub_x, sub_y);
    const int cw = static_cast<int>(ceil_div(src.width, sub_x));
    const int ch = static_cast<int>(ceil_div(src.height, sub_y));
    const u8 *yp = src.plane_data(0);
    const u8 *up = nullptr;
    const u8 *vp = nullptr;
    u32 u_stride = 0, v_stride = 0;
    u32 u_off = 0, v_off = 0, u_step = 1, v_step = 1;
    if (src.format == PixelFormat::NV12) {
        up = src.plane_data(1);
        vp = up;
        u_stride = src.linesize[1];
        v_stride = src.linesize[1];
        u_step = 2;
        v_step = 2;
        u_off = 0;
        v_off = 1;
    } else {
        up = src.plane_data(1);
        vp = src.plane_data(2);
        u_stride = src.linesize[1];
        v_stride = src.linesize[2];
    }
    if (!yp || !up || !vp) return FrameStatus::InvalidArgument;
    for (u32 y = 0; y < src.height; ++y) {
        const u8 *yrow = yp + static_cast<std::size_t>(y) * src.linesize[0];
        u8 *drow = out.data.data() + static_cast<std::size_t>(y) * out.linesize[0];
        for (u32 x = 0; x < src.width; ++x) {
            const int yy = yrow[x];
            const int u = sample_chroma(up, u_stride, u_off, u_step, cw, ch, static_cast<int>(x),
                                        static_cast<int>(y), sub_x, sub_y, opt.bilinear_chroma);
            const int v = sample_chroma(vp, v_stride, v_off, v_step, cw, ch, static_cast<int>(x),
                                        static_cast<int>(y), sub_x, sub_y, opt.bilinear_chroma);
            Color4 c{};
            yuv_to_rgb(co, yy, u, v, c);
            drow[x * 4 + 0] = c.r;
            drow[x * 4 + 1] = c.g;
            drow[x * 4 + 2] = c.b;
            drow[x * 4 + 3] = 255;
        }
    }
    out.pts = src.pts;
    out.timestamp_sec = src.timestamp_sec;
    dst = std::move(out);
    return FrameStatus::Ok;
}

}  // namespace

FrameStatus yuv_to_rgba8(const VideoFrame &src, VideoFrame &dst, const ConvertOptions &opt)
{
    return yuv_to_rgba_impl(src, dst, opt);
}

FrameStatus yuv420p_to_rgba8(const VideoFrame &src, VideoFrame &dst, const ConvertOptions &opt)
{
    if (src.format != PixelFormat::YUV420P) return FrameStatus::InvalidArgument;
    return yuv_to_rgba_impl(src, dst, opt);
}

FrameStatus rgb24_to_rgba8(const VideoFrame &src, VideoFrame &dst)
{
    if (!src.valid() || src.format != PixelFormat::RGB24) return FrameStatus::InvalidArgument;
    VideoFrame out;
    const FrameStatus st = allocate_frame(src.width, src.height, PixelFormat::RGBA8, out);
    if (st != FrameStatus::Ok) return st;
    for (u32 y = 0; y < src.height; ++y) {
        const u8 *srow = src.plane_data(0) + static_cast<std::size_t>(y) * src.linesize[0];
        u8 *drow = out.data.data() + static_cast<std::size_t>(y) * out.linesize[0];
        for (u32 x = 0; x < src.width; ++x) {
            drow[x * 4 + 0] = srow[x * 3 + 0];
            drow[x * 4 + 1] = srow[x * 3 + 1];
            drow[x * 4 + 2] = srow[x * 3 + 2];
            drow[x * 4 + 3] = 255;
        }
    }
    out.pts = src.pts;
    out.timestamp_sec = src.timestamp_sec;
    dst = std::move(out);
    return FrameStatus::Ok;
}

FrameStatus rgba8_to_rgb24(const VideoFrame &src, VideoFrame &dst)
{
    if (!src.valid() || src.format != PixelFormat::RGBA8) return FrameStatus::InvalidArgument;
    VideoFrame out;
    const FrameStatus st = allocate_frame(src.width, src.height, PixelFormat::RGB24, out);
    if (st != FrameStatus::Ok) return st;
    for (u32 y = 0; y < src.height; ++y) {
        const u8 *srow = src.plane_data(0) + static_cast<std::size_t>(y) * src.linesize[0];
        u8 *drow = out.data.data() + static_cast<std::size_t>(y) * out.linesize[0];
        for (u32 x = 0; x < src.width; ++x) {
            drow[x * 3 + 0] = srow[x * 4 + 0];
            drow[x * 3 + 1] = srow[x * 4 + 1];
            drow[x * 3 + 2] = srow[x * 4 + 2];
        }
    }
    out.pts = src.pts;
    out.timestamp_sec = src.timestamp_sec;
    dst = std::move(out);
    return FrameStatus::Ok;
}

FrameStatus rgba8_to_yuv(const VideoFrame &src, PixelFormat dst_format, VideoFrame &dst,
                         const ConvertOptions &opt)
{
    if (!src.valid() || src.format != PixelFormat::RGBA8) return FrameStatus::InvalidArgument;
    if (!is_yuv_format(dst_format)) return FrameStatus::Unsupported;
    VideoFrame out;
    const FrameStatus st = allocate_frame(src.width, src.height, dst_format, out);
    if (st != FrameStatus::Ok) return st;
    const RgbToYuvCoeffs co = make_rgb_to_yuv_coeffs(opt.matrix, opt.range);
    u32 sub_x = 1, sub_y = 1;
    get_subsampling(dst_format, sub_x, sub_y);
    const u32 cw = ceil_div(src.width, sub_x);
    const u32 ch = ceil_div(src.height, sub_y);
    const double kr = co.kr;
    const double kg = co.kg;
    const double kb = co.kb;
    const double denom_u = 2.0 * (1.0 - kb);
    const double denom_v = 2.0 * (1.0 - kr);
    auto sample_rgb = [&](u32 x, u32 y, double &r, double &g, double &b) {
        const u8 *row = src.plane_data(0) + static_cast<std::size_t>(y) * src.linesize[0];
        r = row[x * 4 + 0];
        g = row[x * 4 + 1];
        b = row[x * 4 + 2];
    };
    auto encode_y = [&](double r, double g, double b) -> u8 {
        const double v = co.y_offset + co.y_scale * (kr * r + kg * g + kb * b);
        return clamp_u8(static_cast<int>(std::floor(v + 0.5)));
    };
    auto encode_u = [&](double r, double g, double b) -> u8 {
        const double v = 128.0 + co.c_scale * (-kr / denom_u * r - kg / denom_u * g + 0.5 * b);
        return clamp_u8(static_cast<int>(std::floor(v + 0.5)));
    };
    auto encode_v = [&](double r, double g, double b) -> u8 {
        const double v = 128.0 + co.c_scale * (0.5 * r - kg / denom_v * g - kb / denom_v * b);
        return clamp_u8(static_cast<int>(std::floor(v + 0.5)));
    };
    u8 *yp = out.plane_data(0);
    for (u32 y = 0; y < src.height; ++y) {
        u8 *row = yp + static_cast<std::size_t>(y) * out.linesize[0];
        for (u32 x = 0; x < src.width; ++x) {
            double r = 0, g = 0, b = 0;
            sample_rgb(x, y, r, g, b);
            row[x] = encode_y(r, g, b);
        }
    }
    const bool nv12 = dst_format == PixelFormat::NV12;
    u8 *up = out.plane_data(1);
    u8 *vp = nv12 ? up : out.plane_data(2);
    for (u32 cy = 0; cy < ch; ++cy) {
        u8 *urow = up + static_cast<std::size_t>(cy) * out.linesize[1];
        u8 *vrow = nv12 ? urow : (vp + static_cast<std::size_t>(cy) * out.linesize[2]);
        for (u32 cx = 0; cx < cw; ++cx) {
            double sr = 0, sg = 0, sb = 0;
            int n = 0;
            for (u32 dy = 0; dy < sub_y; ++dy) {
                const u32 py = std::min(cy * sub_y + dy, src.height - 1);
                for (u32 dx = 0; dx < sub_x; ++dx) {
                    const u32 px = std::min(cx * sub_x + dx, src.width - 1);
                    double r = 0, g = 0, b = 0;
                    sample_rgb(px, py, r, g, b);
                    sr += r;
                    sg += g;
                    sb += b;
                    ++n;
                }
            }
            sr /= n;
            sg /= n;
            sb /= n;
            if (nv12) {
                urow[cx * 2 + 0] = encode_u(sr, sg, sb);
                urow[cx * 2 + 1] = encode_v(sr, sg, sb);
            } else {
                urow[cx] = encode_u(sr, sg, sb);
                vrow[cx] = encode_v(sr, sg, sb);
            }
        }
    }
    out.pts = src.pts;
    out.timestamp_sec = src.timestamp_sec;
    dst = std::move(out);
    return FrameStatus::Ok;
}

FrameStatus convert_frame(const VideoFrame &src, PixelFormat dst_format, VideoFrame &dst,
                          const ConvertOptions &opt)
{
    if (!src.valid()) return FrameStatus::InvalidArgument;
    if (src.format == dst_format) {
        dst = src;
        return FrameStatus::Ok;
    }
    switch (dst_format) {
        case PixelFormat::RGBA8:
            if (is_yuv_format(src.format)) return yuv_to_rgba_impl(src, dst, opt);
            if (src.format == PixelFormat::RGB24) return rgb24_to_rgba8(src, dst);
            return FrameStatus::Unsupported;
        case PixelFormat::RGB24:
            if (src.format == PixelFormat::RGBA8) return rgba8_to_rgb24(src, dst);
            if (is_yuv_format(src.format)) {
                VideoFrame tmp;
                FrameStatus st = yuv_to_rgba_impl(src, tmp, opt);
                if (st != FrameStatus::Ok) return st;
                return rgba8_to_rgb24(tmp, dst);
            }
            return FrameStatus::Unsupported;
        case PixelFormat::YUV420P:
        case PixelFormat::YUV422P:
        case PixelFormat::YUV444P:
        case PixelFormat::NV12: {
            VideoFrame tmp;
            if (src.format == PixelFormat::RGBA8) return rgba8_to_yuv(src, dst_format, dst, opt);
            if (src.format == PixelFormat::RGB24) {
                FrameStatus st = rgb24_to_rgba8(src, tmp);
                if (st != FrameStatus::Ok) return st;
                return rgba8_to_yuv(tmp, dst_format, dst, opt);
            }
            if (is_yuv_format(src.format)) {
                FrameStatus st = yuv_to_rgba_impl(src, tmp, opt);
                if (st != FrameStatus::Ok) return st;
                return rgba8_to_yuv(tmp, dst_format, dst, opt);
            }
            return FrameStatus::Unsupported;
        }
    }
    return FrameStatus::Unsupported;
}

FrameStatus resize_frame(const VideoFrame &src, u32 dst_w, u32 dst_h, ScaleFilter filter,
                         VideoFrame &dst)
{
    if (!src.valid()) return FrameStatus::InvalidArgument;
    if (dst_w == 0 || dst_h == 0 || dst_w > kMaxFrameDim || dst_h > kMaxFrameDim) {
        return FrameStatus::InvalidArgument;
    }
    if (dst_w == src.width && dst_h == src.height) {
        dst = src;
        return FrameStatus::Ok;
    }
    VideoFrame out;
    const FrameStatus st = allocate_frame(dst_w, dst_h, src.format, out);
    if (st != FrameStatus::Ok) return st;
    if (src.format == PixelFormat::RGBA8 || src.format == PixelFormat::RGB24) {
        const u32 comps = pixel_format_bytes_per_pixel(src.format);
        resample_plane(src.plane_data(0), src.linesize[0], src.width, src.height, comps,
                       out.plane_data(0), out.linesize[0], dst_w, dst_h, filter);
    } else if (src.format == PixelFormat::NV12) {
        resample_plane(src.plane_data(0), src.linesize[0], src.width, src.height, 1,
                       out.plane_data(0), out.linesize[0], dst_w, dst_h, filter);
        const u32 sw = ceil_div(src.width, 2);
        const u32 sh = ceil_div(src.height, 2);
        const u32 dw = ceil_div(dst_w, 2);
        const u32 dh = ceil_div(dst_h, 2);
        resample_plane(src.plane_data(1), src.linesize[1], sw, sh, 2, out.plane_data(1),
                       out.linesize[1], dw, dh, filter);
    } else {
        u32 sx = 1, sy = 1;
        get_subsampling(src.format, sx, sy);
        resample_plane(src.plane_data(0), src.linesize[0], src.width, src.height, 1,
                       out.plane_data(0), out.linesize[0], dst_w, dst_h, filter);
        const u32 sw = ceil_div(src.width, sx);
        const u32 sh = ceil_div(src.height, sy);
        const u32 dw = ceil_div(dst_w, sx);
        const u32 dh = ceil_div(dst_h, sy);
        resample_plane(src.plane_data(1), src.linesize[1], sw, sh, 1, out.plane_data(1),
                       out.linesize[1], dw, dh, filter);
        resample_plane(src.plane_data(2), src.linesize[2], sw, sh, 1, out.plane_data(2),
                       out.linesize[2], dw, dh, filter);
    }
    out.pts = src.pts;
    out.timestamp_sec = src.timestamp_sec;
    dst = std::move(out);
    return FrameStatus::Ok;
}

FrameStatus crop_frame(const VideoFrame &src, u32 x, u32 y, u32 w, u32 h, VideoFrame &dst)
{
    if (!src.valid() || w == 0 || h == 0) return FrameStatus::InvalidArgument;
    if (static_cast<u64>(x) + w > src.width || static_cast<u64>(y) + h > src.height) {
        return FrameStatus::InvalidArgument;
    }
    if (src.format == PixelFormat::RGBA8 || src.format == PixelFormat::RGB24) {
        VideoFrame out;
        FrameStatus st = allocate_frame(w, h, src.format, out);
        if (st != FrameStatus::Ok) return st;
        const u32 bpp = pixel_format_bytes_per_pixel(src.format);
        for (u32 row = 0; row < h; ++row) {
            const u8 *srow = src.plane_data(0) + static_cast<std::size_t>(y + row) * src.linesize[0] +
                             static_cast<std::size_t>(x) * bpp;
            u8 *drow = out.plane_data(0) + static_cast<std::size_t>(row) * out.linesize[0];
            std::memcpy(drow, srow, static_cast<std::size_t>(w) * bpp);
        }
        out.pts = src.pts;
        out.timestamp_sec = src.timestamp_sec;
        dst = std::move(out);
        return FrameStatus::Ok;
    }
    if (!is_yuv_format(src.format)) return FrameStatus::Unsupported;
    VideoFrame out;
    FrameStatus st = allocate_frame(w, h, src.format, out);
    if (st != FrameStatus::Ok) return st;
    u32 sx = 1, sy = 1;
    get_subsampling(src.format, sx, sy);
    const u8 *sy0 = src.plane_data(0);
    u8 *dy0 = out.plane_data(0);
    for (u32 row = 0; row < h; ++row) {
        std::memcpy(dy0 + static_cast<std::size_t>(row) * out.linesize[0],
                    sy0 + static_cast<std::size_t>(y + row) * src.linesize[0] + x, w);
    }
    const u32 scw = ceil_div(src.width, sx);
    const u32 sch = ceil_div(src.height, sy);
    const u32 dcw = ceil_div(w, sx);
    const u32 dch = ceil_div(h, sy);
    const u32 off_x = x / sx;
    const u32 off_y = y / sy;
    if (src.format == PixelFormat::NV12) {
        const u8 *sp = src.plane_data(1);
        u8 *dp = out.plane_data(1);
        for (u32 cy = 0; cy < dch; ++cy) {
            const u32 s_y = std::min(cy + off_y, sch - 1);
            const u8 *srow = sp + static_cast<std::size_t>(s_y) * src.linesize[1];
            u8 *drow = dp + static_cast<std::size_t>(cy) * out.linesize[1];
            for (u32 cx = 0; cx < dcw; ++cx) {
                const u32 s_x = std::min(cx + off_x, scw - 1);
                drow[cx * 2 + 0] = srow[s_x * 2 + 0];
                drow[cx * 2 + 1] = srow[s_x * 2 + 1];
            }
        }
    } else {
        for (int plane = 1; plane < 3; ++plane) {
            const u8 *sp = src.plane_data(plane);
            u8 *dp = out.plane_data(plane);
            for (u32 cy = 0; cy < dch; ++cy) {
                const u32 s_y = std::min(cy + off_y, sch - 1);
                const u8 *srow = sp + static_cast<std::size_t>(s_y) * src.linesize[plane];
                u8 *drow = dp + static_cast<std::size_t>(cy) * out.linesize[plane];
                for (u32 cx = 0; cx < dcw; ++cx) {
                    const u32 s_x = std::min(cx + off_x, scw - 1);
                    drow[cx] = srow[s_x];
                }
            }
        }
    }
    out.pts = src.pts;
    out.timestamp_sec = src.timestamp_sec;
    dst = std::move(out);
    return FrameStatus::Ok;
}

bool expand_sequence_paths(const std::string &prefix, int first, int count, int digits,
                           const std::string &ext, std::vector<std::string> &out)
{
    if (count < 0 || digits < 0 || digits > 9 || first < 0) return false;
    out.clear();
    out.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        char num[32];
        if (digits == 0) {
            std::snprintf(num, sizeof(num), "%d", first + i);
        } else {
            std::snprintf(num, sizeof(num), "%0*d", digits, first + i);
        }
        out.push_back(prefix + num + ext);
    }
    return true;
}

ImageSequenceSource::ImageSequenceSource() = default;

ImageSequenceSource::ImageSequenceSource(const ImageSequenceDesc &desc, VideoHooks *hooks)
{
    open(desc, hooks);
}

bool ImageSequenceSource::open(const ImageSequenceDesc &desc, VideoHooks *hooks)
{
    desc_.frames.clear();
    index_ = 0;
    width_ = 0;
    height_ = 0;
    hooks_ = hooks;
    if (desc.frames.empty() || !std::isfinite(desc.frame_rate) || desc.frame_rate <= 0.0) {
        desc_.frame_rate = 0.0;
        return false;
    }
    desc_ = desc;
    return true;
}

FrameStatus ImageSequenceSource::next_frame(VideoFrame &out)
{
    if (desc_.frames.empty() || desc_.frame_rate <= 0.0) return FrameStatus::Error;
    if (index_ < 0 || index_ >= static_cast<int>(desc_.frames.size())) {
        return FrameStatus::EndOfStream;
    }
    const std::string &path = desc_.frames[static_cast<std::size_t>(index_)];
    std::vector<u8> bytes;
    if (!read_source_bytes(path, desc_.vfs, bytes)) return FrameStatus::Error;

    VideoFrame frame;
    bool decoded = false;
    if (hooks_ && hooks_->decode_override) {
        decoded = hooks_->decode_override(bytes, path, frame);
        if (decoded && !frame.valid()) decoded = false;
    } else {
        resource::ImageData img;
        if (resource::decode_image(bytes, path, img) && img.valid()) {
            if (allocate_frame(img.width, img.height, PixelFormat::RGBA8, frame) !=
                FrameStatus::Ok) {
                return FrameStatus::Error;
            }
            for (u32 row = 0; row < img.height; ++row) {
                const u8 *srow = img.data.data() +
                                 static_cast<std::size_t>(img.height - 1 - row) * img.pitch;
                u8 *drow = frame.plane_data(0) +
                           static_cast<std::size_t>(row) * frame.linesize[0];
                std::memcpy(drow, srow, static_cast<std::size_t>(img.width) * 4);
            }
            decoded = frame.valid();
        }
    }
    if (!decoded) return FrameStatus::Error;
    frame.pts = index_;
    frame.timestamp_sec = static_cast<double>(index_) / desc_.frame_rate;
    width_ = frame.width;
    height_ = frame.height;
    ++index_;
    out = std::move(frame);
    return FrameStatus::Ok;
}

bool ImageSequenceSource::seek(double seconds)
{
    if (desc_.frames.empty() || desc_.frame_rate <= 0.0) return false;
    if (!std::isfinite(seconds)) return false;
    if (seconds < 0.0) seconds = 0.0;
    const double total = duration();
    if (seconds > total) seconds = total;
    int target = static_cast<int>(std::floor(seconds * desc_.frame_rate + 0.5));
    if (target < 0) target = 0;
    if (target >= static_cast<int>(desc_.frames.size())) {
        target = static_cast<int>(desc_.frames.size()) - 1;
    }
    index_ = target;
    return true;
}

void ImageSequenceSource::reset()
{
    index_ = 0;
}

double ImageSequenceSource::duration() const
{
    if (desc_.frames.empty() || desc_.frame_rate <= 0.0) return 0.0;
    return static_cast<double>(desc_.frames.size()) / desc_.frame_rate;
}

double ImageSequenceSource::frame_rate() const
{
    return desc_.frame_rate;
}

u32 ImageSequenceSource::width() const
{
    return width_;
}

u32 ImageSequenceSource::height() const
{
    return height_;
}

int ImageSequenceSource::frame_count() const
{
    return static_cast<int>(desc_.frames.size());
}

int ImageSequenceSource::current_index() const
{
    return index_;
}

// ---- Y4M ----

Y4mSource::Y4mSource() = default;

bool Y4mSource::open(const std::string &path, resource::Vfs *vfs)
{
    std::vector<u8> bytes;
    if (!read_source_bytes(path, vfs, bytes)) return false;
    return open_memory(bytes);
}

bool Y4mSource::open_memory(const std::vector<u8> &data)
{
    data_ = data;
    frame_offsets_.clear();
    opened_ = false;
    index_ = 0;
    if (!parse_y4m_file(data_, width_, height_, format_, frame_rate_, frame_bytes_,
                        frame_offsets_)) {
        data_.clear();
        frame_offsets_.clear();
        width_ = height_ = 0;
        return false;
    }
    opened_ = true;
    return true;
}

FrameStatus Y4mSource::next_frame(VideoFrame &out)
{
    if (!opened_) return FrameStatus::Error;
    if (index_ < 0 || index_ >= static_cast<int>(frame_offsets_.size())) {
        return FrameStatus::EndOfStream;
    }
    VideoFrame frame;
    const FrameStatus st = allocate_frame(width_, height_, format_, frame);
    if (st != FrameStatus::Ok) return st;
    const u8 *payload = data_.data() + frame_offsets_[static_cast<std::size_t>(index_)];
    u32 sx = 1, sy = 1;
    get_subsampling(format_, sx, sy);
    const u32 cw = width_ / sx;
    const u32 ch = height_ / sy;
    const u8 *y_src = payload;
    for (u32 row = 0; row < height_; ++row) {
        std::memcpy(frame.plane_data(0) + static_cast<std::size_t>(row) * frame.linesize[0],
                    y_src + static_cast<std::size_t>(row) * width_, width_);
    }
    const u8 *u_src = y_src + static_cast<std::size_t>(width_) * height_;
    const u8 *v_src = u_src + static_cast<std::size_t>(cw) * ch;
    for (u32 row = 0; row < ch; ++row) {
        std::memcpy(frame.plane_data(1) + static_cast<std::size_t>(row) * frame.linesize[1],
                    u_src + static_cast<std::size_t>(row) * cw, cw);
        std::memcpy(frame.plane_data(2) + static_cast<std::size_t>(row) * frame.linesize[2],
                    v_src + static_cast<std::size_t>(row) * cw, cw);
    }
    frame.pts = index_;
    frame.timestamp_sec = static_cast<double>(index_) / frame_rate_;
    ++index_;
    out = std::move(frame);
    return FrameStatus::Ok;
}

bool Y4mSource::seek(double seconds)
{
    if (!opened_ || frame_offsets_.empty() || !std::isfinite(seconds)) return false;
    if (seconds < 0.0) seconds = 0.0;
    const double total = duration();
    if (seconds > total) seconds = total;
    int target = static_cast<int>(std::floor(seconds * frame_rate_ + 0.5));
    if (target < 0) target = 0;
    if (target >= static_cast<int>(frame_offsets_.size())) {
        target = static_cast<int>(frame_offsets_.size()) - 1;
    }
    index_ = target;
    return true;
}

void Y4mSource::reset()
{
    index_ = 0;
}

double Y4mSource::duration() const
{
    if (!opened_ || frame_offsets_.empty()) return 0.0;
    return static_cast<double>(frame_offsets_.size()) / frame_rate_;
}

double Y4mSource::frame_rate() const
{
    return frame_rate_;
}

u32 Y4mSource::width() const
{
    return width_;
}

u32 Y4mSource::height() const
{
    return height_;
}

PixelFormat Y4mSource::format() const
{
    return format_;
}

u32 Y4mSource::frame_count() const
{
    return static_cast<u32>(frame_offsets_.size());
}

int Y4mSource::current_index() const
{
    return index_;
}

// ---- MJPEG AVI ----

MjpegAviSource::MjpegAviSource() = default;

bool MjpegAviSource::open(const std::string &path, resource::Vfs *vfs, VideoHooks *hooks)
{
    std::vector<u8> bytes;
    if (!read_source_bytes(path, vfs, bytes)) return false;
    return open_memory(bytes, hooks);
}

bool MjpegAviSource::open_memory(const std::vector<u8> &data, VideoHooks *hooks)
{
    data_ = data;
    frames_.clear();
    hooks_ = hooks;
    opened_ = false;
    index_ = 0;
    width_ = height_ = 0;
    AviState st;
    if (!parse_avi_file(data_, st)) {
        data_.clear();
        return false;
    }
    width_ = st.width;
    height_ = st.height;
    frame_rate_ = st.fps;
    frames_.reserve(st.frames.size());
    for (const auto &f : st.frames) frames_.push_back(FrameSlice{f.first, f.second});
    opened_ = true;
    return true;
}

FrameStatus MjpegAviSource::next_frame(VideoFrame &out)
{
    if (!opened_) return FrameStatus::Error;
    if (index_ < 0 || index_ >= static_cast<int>(frames_.size())) {
        return FrameStatus::EndOfStream;
    }
    const FrameSlice &sl = frames_[static_cast<std::size_t>(index_)];
    std::vector<u8> bytes(data_.begin() + static_cast<std::ptrdiff_t>(sl.offset),
                          data_.begin() + static_cast<std::ptrdiff_t>(sl.offset + sl.size));
    VideoFrame frame;
    bool decoded = false;
    if (hooks_ && hooks_->decode_override) {
        decoded = hooks_->decode_override(bytes, "mjpeg.jpg", frame);
        if (decoded && !frame.valid()) decoded = false;
    } else {
        resource::ImageData img;
        if (resource::decode_image(bytes, "mjpeg.jpg", img) && img.valid()) {
            if (allocate_frame(img.width, img.height, PixelFormat::RGBA8, frame) !=
                FrameStatus::Ok) {
                return FrameStatus::Error;
            }
            for (u32 row = 0; row < img.height; ++row) {
                const u8 *srow = img.data.data() +
                                 static_cast<std::size_t>(img.height - 1 - row) * img.pitch;
                u8 *drow = frame.plane_data(0) +
                           static_cast<std::size_t>(row) * frame.linesize[0];
                std::memcpy(drow, srow, static_cast<std::size_t>(img.width) * 4);
            }
            decoded = frame.valid();
        }
    }
    if (!decoded) return FrameStatus::Error;
    frame.pts = index_;
    frame.timestamp_sec = static_cast<double>(index_) / frame_rate_;
    width_ = frame.width;
    height_ = frame.height;
    ++index_;
    out = std::move(frame);
    return FrameStatus::Ok;
}

bool MjpegAviSource::seek(double seconds)
{
    if (!opened_ || frames_.empty() || !std::isfinite(seconds)) return false;
    if (seconds < 0.0) seconds = 0.0;
    const double total = duration();
    if (seconds > total) seconds = total;
    int target = static_cast<int>(std::floor(seconds * frame_rate_ + 0.5));
    if (target < 0) target = 0;
    if (target >= static_cast<int>(frames_.size())) {
        target = static_cast<int>(frames_.size()) - 1;
    }
    index_ = target;
    return true;
}

void MjpegAviSource::reset()
{
    index_ = 0;
}

double MjpegAviSource::duration() const
{
    if (!opened_ || frames_.empty()) return 0.0;
    return static_cast<double>(frames_.size()) / frame_rate_;
}

double MjpegAviSource::frame_rate() const
{
    return frame_rate_;
}

u32 MjpegAviSource::width() const
{
    return width_;
}

u32 MjpegAviSource::height() const
{
    return height_;
}

u32 MjpegAviSource::frame_count() const
{
    return static_cast<u32>(frames_.size());
}

int MjpegAviSource::current_index() const
{
    return index_;
}

SyntheticFrameSource::SyntheticFrameSource(const SyntheticDesc &desc)
{
    configure(desc);
}

bool SyntheticFrameSource::configure(const SyntheticDesc &desc)
{
    desc_ = desc;
    next_ = 0;
    emitted_ = 0;
    bool ok = true;
    if (desc.width == 0 || desc.height == 0 || desc.width > kMaxFrameDim ||
        desc.height > kMaxFrameDim) {
        ok = false;
    }
    if (!std::isfinite(desc.frame_rate) || desc.frame_rate <= 0.0 || desc.frame_rate > 10000.0) {
        ok = false;
    }
    if (desc.frame_count > 1000000u) ok = false;
    if (desc.format != PixelFormat::RGBA8 && desc.format != PixelFormat::RGB24 &&
        desc.format != PixelFormat::YUV420P && desc.format != PixelFormat::YUV422P &&
        desc.format != PixelFormat::YUV444P && desc.format != PixelFormat::NV12) {
        ok = false;
    }
    if (!ok) {
        desc_.frame_rate = 0.0;
        valid_ = false;
        return false;
    }
    valid_ = true;
    return true;
}

FrameStatus SyntheticFrameSource::render_frame(u32 frame, VideoFrame &out) const
{
    if (!valid_) return FrameStatus::InvalidArgument;
    if (frame >= desc_.frame_count) return FrameStatus::InvalidArgument;
    const u32 w = desc_.width;
    const u32 h = desc_.height;
    if (desc_.format != PixelFormat::RGBA8 && desc_.format != PixelFormat::RGB24 &&
        desc_.format != PixelFormat::YUV420P) {
        VideoFrame rgba;
        FrameStatus st = allocate_frame(w, h, PixelFormat::RGBA8, rgba);
        if (st != FrameStatus::Ok) return st;
        for (u32 y = 0; y < h; ++y) {
            u8 *row = rgba.plane_data(0) + static_cast<std::size_t>(y) * rgba.linesize[0];
            for (u32 x = 0; x < w; ++x) {
                const Color4 c = synthetic_pixel(x, y, w, h, frame);
                row[x * 4 + 0] = c.r;
                row[x * 4 + 1] = c.g;
                row[x * 4 + 2] = c.b;
                row[x * 4 + 3] = c.a;
            }
        }
        FrameStatus st2 = convert_frame(rgba, desc_.format, out);
        if (st2 != FrameStatus::Ok) return st2;
        out.pts = static_cast<i64>(frame);
        out.timestamp_sec = static_cast<double>(frame) / desc_.frame_rate;
        return FrameStatus::Ok;
    }
    VideoFrame f;
    FrameStatus st = allocate_frame(w, h, desc_.format, f);
    if (st != FrameStatus::Ok) return st;
    if (desc_.format == PixelFormat::RGBA8) {
        for (u32 y = 0; y < h; ++y) {
            u8 *row = f.plane_data(0) + static_cast<std::size_t>(y) * f.linesize[0];
            for (u32 x = 0; x < w; ++x) {
                const Color4 c = synthetic_pixel(x, y, w, h, frame);
                row[x * 4 + 0] = c.r;
                row[x * 4 + 1] = c.g;
                row[x * 4 + 2] = c.b;
                row[x * 4 + 3] = c.a;
            }
        }
    } else if (desc_.format == PixelFormat::RGB24) {
        for (u32 y = 0; y < h; ++y) {
            u8 *row = f.plane_data(0) + static_cast<std::size_t>(y) * f.linesize[0];
            for (u32 x = 0; x < w; ++x) {
                const Color4 c = synthetic_pixel(x, y, w, h, frame);
                row[x * 3 + 0] = c.r;
                row[x * 3 + 1] = c.g;
                row[x * 3 + 2] = c.b;
            }
        }
    } else {
        u8 *yp = f.plane_data(0);
        u8 *up = f.plane_data(1);
        u8 *vp = f.plane_data(2);
        const u32 cw = (w + 1) / 2;
        const u32 ch = (h + 1) / 2;
        for (u32 y = 0; y < h; ++y) {
            u8 *row = yp + static_cast<std::size_t>(y) * f.linesize[0];
            for (u32 x = 0; x < w; ++x) {
                const Color4 c = synthetic_pixel(x, y, w, h, frame);
                const double luma = 0.299 * c.r + 0.587 * c.g + 0.114 * c.b;
                row[x] = clamp_u8(static_cast<int>(std::floor(16.0 + (219.0 / 255.0) * luma + 0.5)));
            }
        }
        for (u32 cy = 0; cy < ch; ++cy) {
            u8 *urow = up + static_cast<std::size_t>(cy) * f.linesize[1];
            u8 *vrow = vp + static_cast<std::size_t>(cy) * f.linesize[2];
            for (u32 cx = 0; cx < cw; ++cx) {
                double sr = 0.0, sg = 0.0, sb = 0.0;
                int n = 0;
                for (u32 dy = 0; dy < 2; ++dy) {
                    const u32 py = std::min(cy * 2 + dy, h - 1);
                    for (u32 dx = 0; dx < 2; ++dx) {
                        const u32 px = std::min(cx * 2 + dx, w - 1);
                        const Color4 c = synthetic_pixel(px, py, w, h, frame);
                        sr += c.r;
                        sg += c.g;
                        sb += c.b;
                        ++n;
                    }
                }
                sr /= n;
                sg /= n;
                sb /= n;
                const double uf = -0.168736 * sr - 0.331264 * sg + 0.5 * sb;
                const double vf = 0.5 * sr - 0.418688 * sg - 0.081312 * sb;
                urow[cx] = clamp_u8(static_cast<int>(std::floor(128.0 + (224.0 / 255.0) * uf + 0.5)));
                vrow[cx] = clamp_u8(static_cast<int>(std::floor(128.0 + (224.0 / 255.0) * vf + 0.5)));
            }
        }
    }
    f.pts = static_cast<i64>(frame);
    f.timestamp_sec = static_cast<double>(frame) / desc_.frame_rate;
    out = std::move(f);
    return FrameStatus::Ok;
}

FrameStatus SyntheticFrameSource::next_frame(VideoFrame &out)
{
    if (!valid_) return FrameStatus::Error;
    if (desc_.frame_count == 0) return FrameStatus::EndOfStream;
    if (next_ >= desc_.frame_count) {
        if (desc_.loop) next_ = 0;
        else return FrameStatus::EndOfStream;
    }
    FrameStatus st = render_frame(next_, out);
    if (st != FrameStatus::Ok) return st;
    out.pts = static_cast<i64>(emitted_);
    out.timestamp_sec = static_cast<double>(emitted_) / desc_.frame_rate;
    ++emitted_;
    ++next_;
    return FrameStatus::Ok;
}

bool SyntheticFrameSource::seek(double seconds)
{
    if (!valid_ || desc_.frame_count == 0 || !std::isfinite(seconds)) return false;
    if (seconds < 0.0) seconds = 0.0;
    double t = std::floor(seconds * desc_.frame_rate + 0.5);
    if (t < 0.0) t = 0.0;
    if (t >= static_cast<double>(desc_.frame_count)) t = static_cast<double>(desc_.frame_count - 1);
    next_ = static_cast<u32>(t);
    emitted_ = next_;
    return true;
}

void SyntheticFrameSource::reset()
{
    next_ = 0;
    emitted_ = 0;
}

double SyntheticFrameSource::duration() const
{
    if (!valid_ || desc_.frame_rate <= 0.0) return 0.0;
    return static_cast<double>(desc_.frame_count) / desc_.frame_rate;
}

double SyntheticFrameSource::frame_rate() const
{
    return desc_.frame_rate;
}

u32 SyntheticFrameSource::width() const
{
    return desc_.width;
}

u32 SyntheticFrameSource::height() const
{
    return desc_.height;
}

u32 SyntheticFrameSource::frame_count() const
{
    return desc_.frame_count;
}

int SyntheticFrameSource::current_index() const
{
    return static_cast<int>(next_);
}

bool NullVideoOutput::present(const VideoFrame &frame)
{
    if (!frame.valid()) return false;
    ++presented_;
    width_ = frame.width;
    height_ = frame.height;
    format_ = frame.format;
    timestamp_ = frame.timestamp_sec;
    return true;
}

void NullVideoOutput::close() {}

void NullVideoOutput::reset()
{
    presented_ = 0;
    width_ = 0;
    height_ = 0;
    format_ = PixelFormat::RGBA8;
    timestamp_ = 0.0;
}

}  // namespace octa::video
