#include "world/lightmap.h"

#include "world/cube_world.h"

#include <algorithm>
#include <cmath>

namespace octa::world {

vec4 LightmapData::sample(f32 u, f32 v) const
{
    if (!valid()) return {0, 0, 0, 1};
    const f32 x = clampf(u, 0.0f, 0.999999f) * static_cast<f32>(width);
    const f32 y = clampf(v, 0.0f, 0.999999f) * static_cast<f32>(height);
    const u32 ix = static_cast<u32>(x);
    const u32 iy = static_cast<u32>(y);
    const std::size_t ofs = (static_cast<std::size_t>(iy) * width + ix) * channels;
    return {pixels[ofs] / 255.0f, pixels[ofs + 1] / 255.0f,
            pixels[ofs + 2] / 255.0f, channels == 4 ? pixels[ofs + 3] / 255.0f : 1.0f};
}

bool bake_simple_lightmap(const CubeWorld &world, LightmapData &out, u32 resolution)
{
    if (!world.valid() || resolution == 0 || resolution > 512) return false;
    out = LightmapData{};
    out.width = resolution;
    out.height = resolution;
    out.channels = 4;
    out.pixels.assign(static_cast<std::size_t>(resolution) * resolution * 4, 0);
    const i32 ext = static_cast<i32>(world.extent());
    const vec3 light_dir = vec3{0.4f, 0.85f, 0.3f}.normalized();
    auto surface_height = [&](i32 x, i32 z) -> i32 {
        for (i32 y = ext - 1; y >= 0; --y) {
            CubeNode node;
            if (world.get_cube(x, y, z, node) && node.kind == CubeKind::Solid) {
                return y + 1;
            }
        }
        return 0;
    };
    for (u32 py = 0; py < resolution; ++py) {
        for (u32 px = 0; px < resolution; ++px) {
            const i32 x = std::clamp(static_cast<i32>(px * ext / resolution), 0, ext - 1);
            const i32 z = std::clamp(static_cast<i32>(py * ext / resolution), 0, ext - 1);
            const i32 h = surface_height(x, z);
            const i32 hx = surface_height(std::clamp(x + 1, 0, ext - 1), z);
            const i32 hz = surface_height(x, std::clamp(z + 1, 0, ext - 1));
            f32 lum = h > 0 ? std::max(0.25f, light_dir.y) : 0.12f;
            lum *= std::clamp(1.0f - 0.12f * std::abs(h - hx) - 0.12f * std::abs(h - hz),
                              0.35f, 1.0f);
            const std::size_t ofs = (static_cast<std::size_t>(py) * resolution + px) * 4;
            out.pixels[ofs + 0] = static_cast<u8>(clampf(lum * 255.0f, 0.0f, 255.0f));
            out.pixels[ofs + 1] = static_cast<u8>(clampf(lum * 245.0f, 0.0f, 255.0f));
            out.pixels[ofs + 2] = static_cast<u8>(clampf(lum * 230.0f, 0.0f, 255.0f));
            out.pixels[ofs + 3] = 255;
        }
    }
    return out.valid();
}

}  // namespace octa::world
