#pragma once

#include "core/types.h"

#include <string>
#include <vector>

namespace octa::resource {

// 统一解码后的 RGBA8 图像，行序为自底向上（与 GL 纹理上传约定一致）
struct ImageData {
    u32 width = 0;
    u32 height = 0;
    u32 channels = 4;
    u32 pitch = 0;
    std::vector<u8> data;

    bool valid() const
    {
        return width > 0 && height > 0 && channels == 4 && pitch == width * 4 &&
               data.size() >= static_cast<std::size_t>(pitch) * height;
    }
    void clear()
    {
        width = 0;
        height = 0;
        channels = 0;
        pitch = 0;
        data.clear();
    }
};

enum class ImageFormat : u32 { Unknown, PNG, JPEG, BMP, GIF, TIFF, TGA };

ImageFormat detect_image_format(const std::string &name_or_ext, const std::vector<u8> &bytes);
// WIC 解 PNG/JPEG/BMP/GIF/TIFF；自写 TGA（未压缩/RLE，8/24/32 位）兜底。
// 统一格式规范化：灰度/BGR/BGRA → RGBA8，行序自底向上；上限 4096。
bool decode_image(const std::vector<u8> &bytes, const std::string &name_or_ext, ImageData &out);
// 编码为顶向下 32-bit BGRA TGA（供资源生成与热重载测试）
bool encode_tga(const ImageData &img, std::vector<u8> &out);

}  // namespace octa::resource
