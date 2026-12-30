#include "resource/image.h"
#include "core/log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincodec.h>
#include <objbase.h>

#include <algorithm>
#include <cctype>
#include <cstring>

namespace octa::resource {

namespace {

constexpr u32 kMaxDimension = 4096;

template <typename T>
struct ComPtr {
    T *ptr = nullptr;
    ~ComPtr() { reset(); }
    void reset()
    {
        if (ptr) {
            ptr->Release();
            ptr = nullptr;
        }
    }
    T **address_of() { return &ptr; }
    T *operator->() const { return ptr; }
    explicit operator bool() const { return ptr != nullptr; }
};

std::string lower_ext(const std::string &name)
{
    std::size_t dot = name.find_last_of('.');
    std::string ext = dot == std::string::npos ? name : name.substr(dot + 1);
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext;
}

bool decode_tga(const std::vector<u8> &bytes, ImageData &out)
{
    if (bytes.size() < 18) return false;
    const u8 id_len = bytes[0];
    const u8 cmap_type = bytes[1];
    const u8 img_type = bytes[2];
    const u16 width = static_cast<u16>(bytes[12]) | (static_cast<u16>(bytes[13]) << 8);
    const u16 height = static_cast<u16>(bytes[14]) | (static_cast<u16>(bytes[15]) << 8);
    const u8 bpp = bytes[16];
    const u8 desc = bytes[17];
    const bool rle = (img_type == 10 || img_type == 11);
    const bool gray = (img_type == 3 || img_type == 11);
    if (cmap_type != 0 || width == 0 || height == 0 || width > kMaxDimension ||
        height > kMaxDimension) {
        log(LogLevel::Error, "image: invalid TGA header (cmap=%u %ux%u)", cmap_type,
            width, height);
        return false;
    }
    if (gray) {
        if (bpp != 8 || (img_type != 3 && img_type != 11)) return false;
    } else {
        if (img_type != 2 && img_type != 10) return false;
        if (bpp != 24 && bpp != 32) return false;
    }
    const std::size_t bpp_bytes = bpp / 8;
    const std::size_t pixel_count = static_cast<std::size_t>(width) * height;
    std::vector<u8> top_down(pixel_count * 4);
    std::size_t pos = 18 + id_len;
    const bool top_origin = (desc & 0x20) != 0;

    auto set_pixel = [&](std::size_t idx, u8 b, u8 g, u8 r, u8 a) {
        top_down[idx * 4 + 0] = r;
        top_down[idx * 4 + 1] = g;
        top_down[idx * 4 + 2] = b;
        top_down[idx * 4 + 3] = a;
    };
    auto write_pixel = [&](std::size_t idx, const u8 *p) {
        if (gray) {
            set_pixel(idx, p[0], p[0], p[0], 255);
        } else {
            set_pixel(idx, p[0], p[1], p[2], bpp_bytes == 4 ? p[3] : 255);
        }
    };

    std::vector<u8> run_pixel(bpp_bytes);
    for (std::size_t i = 0; i < pixel_count;) {
        if (rle) {
            if (pos >= bytes.size()) return false;
            const u8 packet = bytes[pos++];
            const std::size_t count = (packet & 0x7Fu) + 1;
            if (i + count > pixel_count) return false;
            if (packet & 0x80u) {
                if (pos + bpp_bytes > bytes.size()) return false;
                std::memcpy(run_pixel.data(), bytes.data() + pos, bpp_bytes);
                pos += bpp_bytes;
                for (std::size_t k = 0; k < count; ++k) write_pixel(i++, run_pixel.data());
            } else {
                if (pos + count * bpp_bytes > bytes.size()) return false;
                for (std::size_t k = 0; k < count; ++k) {
                    write_pixel(i++, bytes.data() + pos);
                    pos += bpp_bytes;
                }
            }
        } else {
            if (pos + bpp_bytes > bytes.size()) return false;
            write_pixel(i++, bytes.data() + pos);
            pos += bpp_bytes;
        }
    }

    out.width = width;
    out.height = height;
    out.channels = 4;
    out.pitch = width * 4;
    out.data.resize(out.pitch * height);
    for (u32 y = 0; y < height; ++y) {
        const u32 dst_y = top_origin ? (height - 1 - y) : y;
        std::memcpy(out.data.data() + static_cast<std::size_t>(dst_y) * out.pitch,
                    top_down.data() + static_cast<std::size_t>(y) * out.pitch,
                    out.pitch);
    }
    return true;
}

bool decode_wic(const std::vector<u8> &bytes, ImageData &out)
{
    const HRESULT co_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(co_hr)) {
        log(LogLevel::Error, "image: CoInitializeEx failed (0x%08lx)",
            static_cast<unsigned long>(co_hr));
        return false;
    }
    bool ok = false;
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converter;

    do {
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(factory.address_of())))) {
            log(LogLevel::Error, "image: failed to create WIC factory");
            break;
        }
        if (FAILED(factory->CreateStream(stream.address_of())) ||
            FAILED(stream->InitializeFromMemory(
                const_cast<BYTE *>(reinterpret_cast<const BYTE *>(bytes.data())),
                static_cast<DWORD>(bytes.size()))) ||
            FAILED(factory->CreateDecoderFromStream(
                stream.ptr, nullptr, WICDecodeMetadataCacheOnLoad, decoder.address_of())) ||
            FAILED(decoder->GetFrame(0, frame.address_of()))) {
            log(LogLevel::Error, "image: WIC decode failed");
            break;
        }
        UINT w = 0, h = 0;
        if (FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0 ||
            w > kMaxDimension || h > kMaxDimension) {
            log(LogLevel::Error, "image: WIC dimensions invalid or > %u (%ux%u)",
                kMaxDimension, w, h);
            break;
        }
        if (FAILED(factory->CreateFormatConverter(converter.address_of())) ||
            FAILED(converter->Initialize(frame.ptr, GUID_WICPixelFormat32bppBGRA,
                                         WICBitmapDitherTypeNone, nullptr, 0.0,
                                         WICBitmapPaletteTypeCustom))) {
            log(LogLevel::Error, "image: WIC format conversion to BGRA failed");
            break;
        }
        const std::size_t pitch = static_cast<std::size_t>(w) * 4;
        std::vector<u8> top_down(pitch * h);
        if (FAILED(converter->CopyPixels(nullptr, static_cast<UINT>(pitch),
                                         static_cast<UINT>(top_down.size()),
                                         top_down.data()))) {
            log(LogLevel::Error, "image: WIC CopyPixels failed");
            break;
        }
        out.width = w;
        out.height = h;
        out.channels = 4;
        out.pitch = static_cast<u32>(pitch);
        out.data.resize(top_down.size());
        for (UINT y = 0; y < h; ++y) {
            const u8 *src = top_down.data() + static_cast<std::size_t>(y) * pitch;
            u8 *dst = out.data.data() + static_cast<std::size_t>(h - 1 - y) * pitch;
            for (UINT x = 0; x < w; ++x) {
                dst[x * 4 + 0] = src[x * 4 + 2];  // R <- B
                dst[x * 4 + 1] = src[x * 4 + 1];
                dst[x * 4 + 2] = src[x * 4 + 0];  // B <- R
                dst[x * 4 + 3] = src[x * 4 + 3];
            }
        }
        ok = true;
    } while (false);

    converter.reset();
    frame.reset();
    decoder.reset();
    stream.reset();
    factory.reset();
    CoUninitialize();
    return ok;
}

}  // namespace

ImageFormat detect_image_format(const std::string &name_or_ext, const std::vector<u8> &bytes)
{
    const std::string ext = lower_ext(name_or_ext);
    if (ext == "tga") return ImageFormat::TGA;
    if (ext == "png" || (bytes.size() >= 8 &&
                         std::memcmp(bytes.data(), "\x89PNG\r\n\x1a\n", 8) == 0)) {
        return ImageFormat::PNG;
    }
    if (ext == "jpg" || ext == "jpeg" ||
        (bytes.size() >= 3 && bytes[0] == 0xFF && bytes[1] == 0xD8 && bytes[2] == 0xFF)) {
        return ImageFormat::JPEG;
    }
    if (ext == "bmp" || (bytes.size() >= 2 && bytes[0] == 'B' && bytes[1] == 'M')) {
        return ImageFormat::BMP;
    }
    if (ext == "gif" || (bytes.size() >= 6 &&
                         std::memcmp(bytes.data(), "GIF8", 4) == 0)) {
        return ImageFormat::GIF;
    }
    if (ext == "tif" || ext == "tiff" ||
        (bytes.size() >= 4 &&
         ((bytes[0] == 'I' && bytes[1] == 'I' && bytes[2] == 42 && bytes[3] == 0) ||
          (bytes[0] == 'M' && bytes[1] == 'M' && bytes[2] == 0 && bytes[3] == 42)))) {
        return ImageFormat::TIFF;
    }
    return ImageFormat::Unknown;
}

bool decode_image(const std::vector<u8> &bytes, const std::string &name_or_ext, ImageData &out)
{
    out.clear();
    if (bytes.empty()) {
        log(LogLevel::Error, "image: empty data for '%s'", name_or_ext.c_str());
        return false;
    }
    const ImageFormat fmt = detect_image_format(name_or_ext, bytes);
    if (fmt == ImageFormat::TGA) return decode_tga(bytes, out);
    if (fmt == ImageFormat::Unknown) {
        log(LogLevel::Error, "image: unsupported format for '%s'", name_or_ext.c_str());
        return false;
    }
    return decode_wic(bytes, out);
}

bool encode_tga(const ImageData &img, std::vector<u8> &out)
{
    if (!img.valid() || img.width > kMaxDimension || img.height > kMaxDimension) return false;
    out.assign(18 + static_cast<std::size_t>(img.width) * img.height * 4, 0);
    out[2] = 2;     // uncompressed truecolor
    out[12] = static_cast<u8>(img.width & 0xFF);
    out[13] = static_cast<u8>((img.width >> 8) & 0xFF);
    out[14] = static_cast<u8>(img.height & 0xFF);
    out[15] = static_cast<u8>((img.height >> 8) & 0xFF);
    out[16] = 32;
    out[17] = 0x20;  // top-left origin
    std::size_t pos = 18;
    for (u32 y = 0; y < img.height; ++y) {
        const u8 *src = img.data.data() +
                        static_cast<std::size_t>(img.height - 1 - y) * img.pitch;
        for (u32 x = 0; x < img.width; ++x) {
            out[pos++] = src[x * 4 + 2];  // B
            out[pos++] = src[x * 4 + 1];  // G
            out[pos++] = src[x * 4 + 0];  // R
            out[pos++] = src[x * 4 + 3];  // A
        }
    }
    return true;
}

}  // namespace octa::resource
