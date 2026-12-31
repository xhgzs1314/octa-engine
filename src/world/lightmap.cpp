#include "world/lightmap.h"
#include "world/ogz_loader.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <tuple>

namespace octa::world {

namespace {

constexpr f32 kEps = 1e-4f;

u32 hash_u32(u32 x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

f32 noise01(i32 x, i32 y, i32 z, u32 tx, u32 ty)
{
    u32 h = hash_u32(static_cast<u32>(x) * 73856093u) ^
            hash_u32(static_cast<u32>(y) * 19349663u) ^
            hash_u32(static_cast<u32>(z) * 83492791u) ^
            hash_u32(tx * 374761393u + ty * 668265263u);
    return static_cast<f32>(h & 0xFFFFFFu) / static_cast<f32>(0x1000000u);
}

u64 hash_pixels(const u8 *data, std::size_t len)
{
    u64 h = 14695981039346656037ull;
    for (std::size_t i = 0; i < len; ++i) {
        h ^= data[i];
        h *= 1099511628211ull;
    }
    return h;
}

struct FaceBasis {
    vec3 origin{};
    vec3 u_axis{1, 0, 0};
    vec3 v_axis{0, 1, 0};
    f32 min_u = 0, max_u = 1, min_v = 0, max_v = 1;
    u32 lw = 2, lh = 2;
    u32 pw = 4, ph = 4;
};

FaceBasis make_basis(const CubeFace &f, const BakeParams &p)
{
    FaceBasis b;
    b.origin = f.corners[0];
    const vec3 du = f.corners[1] - f.corners[0];
    const f32 lu = du.length();
    b.u_axis = lu > kEps ? du * (1.0f / lu) : vec3{1, 0, 0};
    const vec3 dv = f.corners[3] - f.corners[0];
    b.v_axis = f.normal.cross(b.u_axis);
    if (b.v_axis.length() < 0.5f) b.v_axis = dv;
    const f32 lv = b.v_axis.length();
    b.v_axis = lv > kEps ? b.v_axis * (1.0f / lv) : vec3{0, 1, 0};
    b.min_u = b.min_v = 1e30f;
    b.max_u = b.max_v = -1e30f;
    for (int k = 0; k < 4; ++k) {
        const vec3 d = f.corners[k] - b.origin;
        const f32 u = d.dot(b.u_axis);
        const f32 v = d.dot(b.v_axis);
        b.min_u = std::min(b.min_u, u); b.max_u = std::max(b.max_u, u);
        b.min_v = std::min(b.min_v, v); b.max_v = std::max(b.max_v, v);
    }
    if (b.max_u - b.min_u < kEps) b.max_u = b.min_u + 1.0f;
    if (b.max_v - b.min_v < kEps) b.max_v = b.min_v + 1.0f;
    const u32 max_s = std::max<u32>(2, std::min<u32>(128, p.max_surface_size));
    const u32 border = std::min<u32>(2, p.blur_border);
    b.lw = static_cast<u32>(std::clamp(
        std::ceil((b.max_u - b.min_u) * std::max(0.1f, p.texels_per_unit)), 1.0f,
        static_cast<f32>(max_s)));
    b.lh = static_cast<u32>(std::clamp(
        std::ceil((b.max_v - b.min_v) * std::max(0.1f, p.texels_per_unit)), 1.0f,
        static_cast<f32>(max_s)));
    b.pw = b.lw + 2 * border;
    b.ph = b.lh + 2 * border;
    return b;
}

vec3 sky_directions_table(u32 i, u32 count)
{
    const f32 y = (static_cast<f32>(i) + 0.5f) / static_cast<f32>(count);
    const f32 phi = static_cast<f32>(i) * 2.39996323f;
    const f32 r = std::sqrt(std::max(0.0f, 1.0f - y * y));
    return {r * std::cos(phi), y, r * std::sin(phi)};
}

vec3 shade_sample(const CubeWorld &world, const CubeFace &f, const FaceBasis &b,
                  const BakeParams &p, const std::vector<BakeLight> &lights,
                  u32 sky_count, f32 lu, f32 lv, u32 *shadowed,
                  vec3 *out_dir = nullptr, f32 *out_dir_weight = nullptr)
{
    const vec3 pos = b.origin + b.u_axis * (b.min_u + lu * (b.max_u - b.min_u)) +
                     b.v_axis * (b.min_v + lv * (b.max_v - b.min_v)) + f.normal * 0.02f;
    const vec3 n = f.normal;
    vec3 direct{0, 0, 0};
    vec3 dir_sum{0, 0, 0};
    f32 dir_weight = 0.0f;
    for (const BakeLight &l : lights) {
        vec3 L;
        f32 max_dist = 0.0f;
        f32 atten = 1.0f;
        if (l.type == BakeLight::Type::Directional) {
            L = l.dir.length() > kEps ? l.dir * (-1.0f / l.dir.length()) : vec3{0, 1, 0};
            max_dist = 512.0f;
        } else {
            const vec3 to = l.dir - pos;
            const f32 dist = to.length();
            if (dist < kEps || dist > std::max(0.1f, l.radius)) continue;
            L = to * (1.0f / dist);
            max_dist = dist - 0.05f;
            atten = std::max(0.0f, 1.0f - dist / std::max(0.1f, l.radius));
        }
        const f32 ndl = std::max(0.0f, n.dot(L));
        if (ndl <= 0.0f) continue;
        bool shadow = false;
        if (p.shadows) {
            CubeRayHit hit;
            if (world.raycast(Ray{pos, L}, max_dist, hit) && hit.kind == CubeKind::Solid) {
                shadow = true;
            }
        }
        if (shadow) {
            if (shadowed) ++(*shadowed);
        } else {
            const f32 w = l.intensity * atten * ndl;
            direct += l.color * w;
            dir_sum += L * (w * std::max(l.color.x, std::max(l.color.y, l.color.z)));
            dir_weight += w;
        }
    }
    f32 sky_vis = 1.0f;
    if (p.shadows && sky_count > 0) {
        f32 visible = 0.0f;
        for (u32 i = 0; i < sky_count; ++i) {
            const vec3 sd = sky_directions_table(i, sky_count);
            CubeRayHit hit;
            if (!world.raycast(Ray{pos, sd}, 64.0f, hit) || hit.kind != CubeKind::Solid) {
                visible += 1.0f;
            }
        }
        sky_vis = visible / static_cast<f32>(sky_count);
    }
    const f32 up = std::max(0.25f, n.y * 0.5f + 0.5f);
    vec3 lit = direct +
               p.ambient * (1.0f - 0.35f * (1.0f - sky_vis)) +
               p.skylight * (p.bounce * sky_vis * up);
    if (p.color_variation > 0.0f) {
        const f32 v = 1.0f + p.color_variation * (noise01(f.ox, f.oy, f.oz,
                       static_cast<u32>(lu * 1024.0f), static_cast<u32>(lv * 1024.0f)) - 0.5f);
        lit = lit * v;
    }
    if (out_dir) *out_dir = dir_sum;
    if (out_dir_weight) *out_dir_weight = dir_weight;
    return lit;
}

// 半球射线（以面法线为基）
vec3 hemisphere_dir(const vec3 &n, u32 i, u32 count)
{
    const vec3 up = std::fabs(n.y) < 0.9f ? vec3{0, 1, 0} : vec3{1, 0, 0};
    const vec3 t = up.cross(n).normalized();
    const vec3 bt = n.cross(t).normalized();
    const vec3 d = sky_directions_table(i, count);
    return (t * d.x + n * d.y + bt * d.z).normalized();
}

struct PackNode {
    i32 x = 0, y = 0, w = 0, h = 0;
    int child = -1;
};

class AtlasPacker {
public:
    explicit AtlasPacker(u32 size) : size_(size)
    {
        nodes_.push_back({0, 0, static_cast<i32>(size), static_cast<i32>(size), -1});
    }
    bool insert(i32 iw, i32 ih, i32 &ox, i32 &oy)
    {
        return insert_node(0, iw, ih, ox, oy);
    }
    u32 size() const { return size_; }

private:
    bool insert_node(int idx, i32 iw, i32 ih, i32 &ox, i32 &oy)
    {
        const PackNode n = nodes_[idx];
        if (n.child == -2 || n.w < iw || n.h < ih) return false;
        if (n.w == iw && n.h == ih) {
            nodes_[idx].child = -2;
            ox = n.x; oy = n.y;
            return true;
        }
        if (n.child >= 0) {
            return insert_node(n.child, iw, ih, ox, oy) ||
                   insert_node(n.child + 1, iw, ih, ox, oy);
        }
        const bool split_x = (n.w - iw) == 0 ? false
                           : ((n.h - ih) == 0 ? true : (n.w - iw) >= (n.h - ih));
        const int c0 = static_cast<int>(nodes_.size());
        if (split_x) {
            nodes_.push_back({n.x, n.y, iw, n.h, -1});
            nodes_.push_back({n.x + iw, n.y, n.w - iw, n.h, -1});
        } else {
            nodes_.push_back({n.x, n.y, n.w, ih, -1});
            nodes_.push_back({n.x, n.y + ih, n.w, n.h - ih, -1});
        }
        nodes_[idx].child = c0;
        return insert_node(c0, iw, ih, ox, oy) ||
               insert_node(c0 + 1, iw, ih, ox, oy);
    }
    u32 size_;
    std::vector<PackNode> nodes_;
};

struct BakedBlock {
    u32 pw = 0, ph = 0;
    u32 lw = 0, lh = 0;
    u32 border = 0;
    std::vector<u8> pixels;   // RGBA8 光照
    std::vector<u8> dir_pixels;  // RGBA8 主光方向（direction_maps 时有效）
    bool constant = false;
    bool placed = false;
    u64 hash = 0;
    u32 atlas_id = 0;
    i32 ax = 0, ay = 0;
};

}  // namespace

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

vec4 LightmapSet::sample(u32 surface_id, f32 u, f32 v) const
{
    if (surface_id >= surfaces.size()) return {0, 0, 0, 1};
    const SurfaceLightmap &s = surfaces[surface_id];
    if (s.atlas_id >= atlases.size()) return {0, 0, 0, 1};
    const vec4 &r = s.uv_rect;
    return atlases[s.atlas_id].sample(r.x + clampf(u, 0.0f, 1.0f) * r.z,
                                      r.y + clampf(v, 0.0f, 1.0f) * r.w);
}

vec4 LightmapSet::sample_direction(u32 surface_id, f32 u, f32 v) const
{
    if (surface_id >= surfaces.size() || surface_id >= direction_atlases.size() ||
        surfaces[surface_id].atlas_id >= direction_atlases.size()) {
        return {0.5f, 0.5f, 1.0f, 0.0f};
    }
    const SurfaceLightmap &s = surfaces[surface_id];
    const vec4 &r = s.uv_rect;
    return direction_atlases[s.atlas_id].sample(r.x + clampf(u, 0.0f, 1.0f) * r.z,
                                                r.y + clampf(v, 0.0f, 1.0f) * r.w);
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

// ---------------------------------------------------------------------------
// LightmapBaker：全量烘焙与局部增量重烘焙共用同一套打包/采样逻辑
// ---------------------------------------------------------------------------
struct LightmapBaker::Impl {
    const CubeWorld *world = nullptr;
    BakeParams params;
    std::vector<BakeLight> lights;
    std::vector<CubeFace> faces;
    std::vector<FaceBasis> bases;
    std::vector<Aabb> face_bounds;
    std::vector<BakedBlock> blocks;
    std::vector<std::vector<vec3>> irradiance;  // 每面每内部 texel 当前辐照度
    LightmapSet out;
    u32 sky_count = 9;
    u32 last_dirty_faces = 0;
    u32 bounce_texels_total = 0;

    bool prepare(const CubeWorld &w, const std::vector<BakeLight> &ls, const BakeParams &p)
    {
        if (!w.valid() || p.atlas_size < 16 || p.max_atlases == 0) return false;
        world = &w;
        params = p;
        lights = ls;
        bounce_texels_total = 0;
        sky_count = std::min<u32>(32, p.sky_rays);
        faces.clear();
        w.collect_faces(faces);
        if (faces.empty()) return false;
        bases.resize(faces.size());
        face_bounds.resize(faces.size());
        blocks.assign(faces.size(), BakedBlock{});
        const u32 border = std::min<u32>(2, params.blur_border);
        for (std::size_t i = 0; i < faces.size(); ++i) {
            bases[i] = make_basis(faces[i], params);
            face_bounds[i] = faces[i].bounds();
            BakedBlock &blk = blocks[i];
            blk.lw = bases[i].lw; blk.lh = bases[i].lh; blk.border = border;
            blk.pw = bases[i].lw + 2 * border; blk.ph = bases[i].lh + 2 * border;
            blk.pixels.assign(static_cast<std::size_t>(blk.pw) * blk.ph * 4, 0);
            if (params.direction_maps) {
                blk.dir_pixels.assign(static_cast<std::size_t>(blk.pw) * blk.ph * 4, 0);
            }
        }
        return true;
    }

    u32 bake_one(u32 fi, const std::vector<BakeLight> &active_lights, u32 *shadowed)
    {
        const CubeFace &f = faces[fi];
        const FaceBasis &b = bases[fi];
        BakedBlock &blk = blocks[fi];
        std::vector<vec3> irr(static_cast<std::size_t>(b.lw) * b.lh, vec3{0, 0, 0});
        vec3 dir_sum{0, 0, 0};
        f32 dir_weight = 0.0f;
        for (u32 py = 0; py < blk.ph; ++py) {
            for (u32 px = 0; px < blk.pw; ++px) {
                const f32 lu = (static_cast<f32>(static_cast<i32>(px) -
                                static_cast<i32>(blk.border)) + 0.5f) / static_cast<f32>(b.lw);
                const f32 lv = (static_cast<f32>(static_cast<i32>(py) -
                                static_cast<i32>(blk.border)) + 0.5f) / static_cast<f32>(b.lh);
                vec3 col = shade_sample(*world, f, b, params, active_lights,
                                        sky_count, lu, lv, shadowed, &dir_sum, &dir_weight);
                if (params.adaptive_aa) {
                    const f32 du = 0.25f / static_cast<f32>(b.lw);
                    const f32 dv = 0.25f / static_cast<f32>(b.lh);
                    col = col + shade_sample(*world, f, b, params, active_lights,
                                             sky_count, lu - du, lv - dv, nullptr) +
                          shade_sample(*world, f, b, params, active_lights,
                                       sky_count, lu + du, lv - dv, nullptr) +
                          shade_sample(*world, f, b, params, active_lights,
                                       sky_count, lu - du, lv + dv, nullptr) +
                          shade_sample(*world, f, b, params, active_lights,
                                       sky_count, lu + du, lv + dv, nullptr);
                    col = col * 0.2f;
                }
                const std::size_t ofs = (static_cast<std::size_t>(py) * blk.pw + px) * 4;
                blk.pixels[ofs] = static_cast<u8>(clampf(col.x * 255.0f, 0.0f, 255.0f));
                blk.pixels[ofs + 1] = static_cast<u8>(clampf(col.y * 255.0f, 0.0f, 255.0f));
                blk.pixels[ofs + 2] = static_cast<u8>(clampf(col.z * 255.0f, 0.0f, 255.0f));
                blk.pixels[ofs + 3] = 255;
                if (px >= blk.border && px < blk.border + b.lw &&
                    py >= blk.border && py < blk.border + b.lh) {
                    irr[(py - blk.border) * b.lw + (px - blk.border)] = col;
                }
            }
        }
        if (params.direction_maps) {
            const vec3 nd = dir_sum.length() > kEps ? dir_sum.normalized() : vec3{0, 1, 0};
            const u8 r = static_cast<u8>(clampf((nd.x * 0.5f + 0.5f) * 255.0f, 0.0f, 255.0f));
            const u8 g = static_cast<u8>(clampf((nd.y * 0.5f + 0.5f) * 255.0f, 0.0f, 255.0f));
            const u8 bl = static_cast<u8>(clampf((nd.z * 0.5f + 0.5f) * 255.0f, 0.0f, 255.0f));
            const u8 a = static_cast<u8>(clampf(dir_weight, 0.0f, 1.0f) * 255.0f);
            std::fill(blk.dir_pixels.begin(), blk.dir_pixels.end(), 0);
            for (std::size_t k = 0; k < blk.dir_pixels.size(); k += 4) {
                blk.dir_pixels[k] = r; blk.dir_pixels[k + 1] = g;
                blk.dir_pixels[k + 2] = bl; blk.dir_pixels[k + 3] = a;
            }
        }
        // 常量面塌缩（开启方向图时禁用，保证逐 texel 方向不丢）
        bool constant = false;
        if (!params.direction_maps) {
            u32 min_c = 255, max_c = 0;
            u32 sum[3] = {0, 0, 0};
            for (u32 py = blk.border; py < blk.border + b.lh; ++py) {
                for (u32 px = blk.border; px < blk.border + b.lw; ++px) {
                    const std::size_t ofs = (static_cast<std::size_t>(py) * blk.pw + px) * 4;
                    min_c = std::min({min_c, static_cast<u32>(blk.pixels[ofs]),
                                      static_cast<u32>(blk.pixels[ofs + 1]),
                                      static_cast<u32>(blk.pixels[ofs + 2])});
                    max_c = std::max({max_c, static_cast<u32>(blk.pixels[ofs]),
                                      static_cast<u32>(blk.pixels[ofs + 1]),
                                      static_cast<u32>(blk.pixels[ofs + 2])});
                    sum[0] += blk.pixels[ofs]; sum[1] += blk.pixels[ofs + 1];
                    sum[2] += blk.pixels[ofs + 2];
                }
            }
            if (max_c - min_c <= params.lighterror) {
                const u32 n = b.lw * b.lh;
                blk.pixels = {
                    static_cast<u8>(sum[0] / n), static_cast<u8>(sum[1] / n),
                    static_cast<u8>(sum[2] / n), 255};
                blk.pw = blk.ph = 1;
                blk.border = 0;
                constant = true;
            }
        }
        blk.constant = constant;
        blk.hash = hash_pixels(blk.pixels.data(), blk.pixels.size());
        return static_cast<u32>(b.lw * b.lh);
    }

    // 多 pass 漫反射反弹：半球射线命中邻面时读取上一遍辐照度累加间接光
    void apply_bounce(u32 fi, u32 passes)
    {
        if (passes == 0) return;
        const CubeFace &f = faces[fi];
        const FaceBasis &b = bases[fi];
        const u32 rays = std::max<u32>(4, std::min<u32>(16, sky_count));
        const f32 gain = params.bounce * 0.75f / static_cast<f32>(rays);
        for (u32 pass = 0; pass < passes; ++pass) {
            const std::vector<vec3> prev = irradiance[fi];
            std::vector<vec3> next = prev;
            for (u32 ly = 0; ly < b.lh; ++ly) {
                for (u32 lx = 0; lx < b.lw; ++lx) {
                    const f32 lu = (static_cast<f32>(lx) + 0.5f) / static_cast<f32>(b.lw);
                    const f32 lv = (static_cast<f32>(ly) + 0.5f) / static_cast<f32>(b.lh);
                    const vec3 pos = b.origin + b.u_axis * (b.min_u + lu * (b.max_u - b.min_u)) +
                                     b.v_axis * (b.min_v + lv * (b.max_v - b.min_v)) +
                                     f.normal * 0.02f;
                    vec3 indirect{0, 0, 0};
                    for (u32 ri = 0; ri < rays; ++ri) {
                        CubeRayHit hit;
                        if (!world->raycast(Ray{pos, hemisphere_dir(f.normal, ri, rays)},
                                            64.0f, hit) || hit.kind != CubeKind::Solid) {
                            continue;
                        }
                        const vec3 p = hit.point;
                        for (std::size_t fj = 0; fj < faces.size(); ++fj) {
                            const Aabb &fb = face_bounds[fj];
                            if (p.x < fb.lo.x - 0.05f || p.x > fb.hi.x + 0.05f ||
                                p.y < fb.lo.y - 0.05f || p.y > fb.hi.y + 0.05f ||
                                p.z < fb.lo.z - 0.05f || p.z > fb.hi.z + 0.05f) continue;
                            const FaceBasis &bj = bases[fj];
                            if (irradiance[fj].empty()) continue;
                            const vec3 d = p - bj.origin;
                            const f32 u = clampf((d.dot(bj.u_axis) - bj.min_u) /
                                                 (bj.max_u - bj.min_u), 0.0f, 0.99999f);
                            const f32 v = clampf((d.dot(bj.v_axis) - bj.min_v) /
                                                 (bj.max_v - bj.min_v), 0.0f, 0.99999f);
                            const u32 sx = std::min<u32>(bj.lw - 1,
                                static_cast<u32>(u * static_cast<f32>(bj.lw)));
                            const u32 sy = std::min<u32>(bj.lh - 1,
                                static_cast<u32>(v * static_cast<f32>(bj.lh)));
                            indirect += irradiance[fj][sy * bj.lw + sx];
                            ++bounce_texels_total;
                            break;
                        }
                    }
                    const f32 scale = gain * 0.8f *
                                      std::max(0.0f, 1.0f - static_cast<f32>(pass) * 0.35f);
                    next[ly * b.lw + lx] = prev[ly * b.lw + lx] + indirect * scale;
                }
            }
            irradiance[fi] = next;
        }
        // 写回最终辐照度到块像素（含边距复制中心边缘）
        BakedBlock &blk = blocks[fi];
        for (u32 py = blk.border; py < blk.border + b.lh; ++py) {
            for (u32 px = blk.border; px < blk.border + b.lw; ++px) {
                const vec3 &c = irradiance[fi][(py - blk.border) * b.lw + (px - blk.border)];
                const std::size_t ofs = (static_cast<std::size_t>(py) * blk.pw + px) * 4;
                blk.pixels[ofs] = static_cast<u8>(clampf(c.x * 255.0f, 0.0f, 255.0f));
                blk.pixels[ofs + 1] = static_cast<u8>(clampf(c.y * 255.0f, 0.0f, 255.0f));
                blk.pixels[ofs + 2] = static_cast<u8>(clampf(c.z * 255.0f, 0.0f, 255.0f));
            }
        }
        // 常量塌缩与哈希更新
        if (!params.direction_maps) {
            u32 min_c = 255, max_c = 0;
            u32 sum[3] = {0, 0, 0};
            for (u32 py = blk.border; py < blk.border + b.lh; ++py) {
                for (u32 px = blk.border; px < blk.border + b.lw; ++px) {
                    const std::size_t ofs = (static_cast<std::size_t>(py) * blk.pw + px) * 4;
                    min_c = std::min({min_c, static_cast<u32>(blk.pixels[ofs]),
                                      static_cast<u32>(blk.pixels[ofs + 1]),
                                      static_cast<u32>(blk.pixels[ofs + 2])});
                    max_c = std::max({max_c, static_cast<u32>(blk.pixels[ofs]),
                                      static_cast<u32>(blk.pixels[ofs + 1]),
                                      static_cast<u32>(blk.pixels[ofs + 2])});
                    sum[0] += blk.pixels[ofs]; sum[1] += blk.pixels[ofs + 1];
                    sum[2] += blk.pixels[ofs + 2];
                }
            }
            if (max_c - min_c <= params.lighterror) {
                const u32 n = b.lw * b.lh;
                blk.pixels = {static_cast<u8>(sum[0] / n), static_cast<u8>(sum[1] / n),
                              static_cast<u8>(sum[2] / n), 255};
                blk.pw = blk.ph = 1;
                blk.border = 0;
                blk.constant = true;
            }
        }
        blk.hash = hash_pixels(blk.pixels.data(), blk.pixels.size());
    }

    // 打包当前 blocks 到图集；返回发生变化的图集 id
    void pack_and_upload(std::vector<u32> *dirty_atlases)
    {
        out = LightmapSet{};
        out.params = params;
        out.direct_uv = false;
        out.stats.surfaces = static_cast<u32>(faces.size());
        out.stats.bounce_passes = params.bounce_passes;
        out.stats.bounce_texels = bounce_texels_total;

        std::map<std::tuple<u32, u32, u64>, u32> dedup;
        std::vector<u32> order;
        order.reserve(blocks.size());
        const bool can_dedup = !params.direction_maps;
        for (u32 i = 0; i < blocks.size(); ++i) {
            const BakedBlock &blk = blocks[i];
            if (blk.pixels.empty()) continue;
            if (can_dedup) {
                const auto key = std::make_tuple(blk.pw, blk.ph, blk.hash);
                const auto it = dedup.find(key);
                if (it != dedup.end()) {
                    ++out.stats.dedup;
                    continue;
                }
                dedup[key] = i;
            }
            order.push_back(i);
        }
        std::sort(order.begin(), order.end(), [&](u32 a, u32 b) {
            const u32 sa = blocks[a].pw * blocks[a].ph;
            const u32 sb = blocks[b].pw * blocks[b].ph;
            return sa != sb ? sa > sb : a < b;
        });
        const u32 A = params.atlas_size;
        std::vector<AtlasPacker> packers;
        packers.emplace_back(A);
        for (u32 idx : order) {
            BakedBlock &blk = blocks[idx];
            bool placed = false;
            while (!placed) {
                AtlasPacker &pk = packers.back();
                if (pk.insert(static_cast<i32>(blk.pw), static_cast<i32>(blk.ph),
                              blk.ax, blk.ay)) {
                    placed = true;
                    break;
                }
                if (packers.size() >= params.max_atlases) {
                    // 图集溢出：退化为跳过该块（保留安全默认 UV）
                    blk.placed = false;
                    return;
                }
                packers.emplace_back(A);
            }
            blk.atlas_id = static_cast<u32>(packers.size() - 1);
            blk.placed = true;
        }
        for (u32 i = 0; i < blocks.size(); ++i) {
            if (blocks[i].placed || !can_dedup) continue;
            const auto it = dedup.find(std::make_tuple(blocks[i].pw, blocks[i].ph,
                                                       blocks[i].hash));
            if (it != dedup.end()) {
                blocks[i].atlas_id = blocks[it->second].atlas_id;
                blocks[i].ax = blocks[it->second].ax;
                blocks[i].ay = blocks[it->second].ay;
            }
        }
        out.atlases.resize(packers.size());
        if (params.direction_maps) out.direction_atlases.resize(packers.size());
        for (u32 a = 0; a < packers.size(); ++a) {
            out.atlases[a] = {A, A, 4, std::vector<u8>(static_cast<std::size_t>(A) * A * 4, 0)};
            if (params.direction_maps) {
                out.direction_atlases[a] = {A, A, 4,
                    std::vector<u8>(static_cast<std::size_t>(A) * A * 4, 0)};
            }
        }
        for (u32 idx : order) {
            const BakedBlock &blk = blocks[idx];
            LightmapData &atlas = out.atlases[blk.atlas_id];
            for (u32 y = 0; y < blk.ph; ++y) {
                const std::size_t dst = (static_cast<std::size_t>(blk.ay + y) * A + blk.ax) * 4;
                const std::size_t src = static_cast<std::size_t>(y) * blk.pw * 4;
                std::memcpy(atlas.pixels.data() + dst, blk.pixels.data() + src,
                            static_cast<std::size_t>(blk.pw) * 4);
                if (params.direction_maps && !blk.dir_pixels.empty()) {
                    LightmapData &datlas = out.direction_atlases[blk.atlas_id];
                    std::memcpy(datlas.pixels.data() + dst, blk.dir_pixels.data() + src,
                                static_cast<std::size_t>(blk.pw) * 4);
                }
            }
        }
        out.surfaces.resize(faces.size());
        for (std::size_t i = 0; i < faces.size(); ++i) {
            const BakedBlock &blk = blocks[i];
            if (blk.constant) ++out.stats.constant_faces;
            out.stats.texels += bases[i].lw * bases[i].lh;
            SurfaceLightmap &s = out.surfaces[i];
            s.atlas_id = blk.atlas_id;
            s.width = blk.constant ? 1u : blk.lw;
            s.height = blk.constant ? 1u : blk.lh;
            s.constant = blk.constant;
            const f32 fA = static_cast<f32>(A);
            s.uv_rect = {static_cast<f32>(blk.ax + blk.border) / fA,
                         static_cast<f32>(blk.ay + blk.border) / fA,
                         static_cast<f32>(s.width) / fA,
                         static_cast<f32>(s.height) / fA};
        }
        out.stats.atlases = static_cast<u32>(packers.size());
        if (dirty_atlases) {
            dirty_atlases->clear();
            for (u32 a = 0; a < out.atlases.size(); ++a) dirty_atlases->push_back(a);
        }
    }
};

LightmapBaker::LightmapBaker() : impl_(std::make_unique<Impl>()) {}
LightmapBaker::~LightmapBaker() = default;

bool LightmapBaker::init(const CubeWorld &world, const std::vector<BakeLight> &lights,
                         const BakeParams &params)
{
    if (!impl_->prepare(world, lights, params)) return false;
    return rebake(lights);
}

bool LightmapBaker::rebake(const std::vector<BakeLight> &lights)
{
    impl_->lights = lights;
    impl_->out = LightmapSet{};
    impl_->out.stats.bounce_passes = impl_->params.bounce_passes;
    impl_->irradiance.assign(impl_->faces.size(), {});
    const u32 passes = std::min<u32>(4, impl_->params.bounce_passes);
    for (u32 i = 0; i < impl_->faces.size(); ++i) {
        impl_->bake_one(i, lights, &impl_->out.stats.shadowed_texels);
        impl_->irradiance[i].resize(static_cast<std::size_t>(impl_->bases[i].lw) *
                                    impl_->bases[i].lh);
        for (u32 ly = 0; ly < impl_->bases[i].lh; ++ly) {
            for (u32 lx = 0; lx < impl_->bases[i].lw; ++lx) {
                const u32 px = lx + impl_->blocks[i].border;
                const u32 py = ly + impl_->blocks[i].border;
                const std::size_t ofs = (static_cast<std::size_t>(py) * impl_->blocks[i].pw + px) * 4;
                const auto &p = impl_->blocks[i].pixels;
                impl_->irradiance[i][ly * impl_->bases[i].lw + lx] = {
                    p[ofs] / 255.0f, p[ofs + 1] / 255.0f, p[ofs + 2] / 255.0f};
            }
        }
        if (passes > 0) impl_->apply_bounce(i, passes);
    }
    impl_->last_dirty_faces = static_cast<u32>(impl_->faces.size());
    impl_->pack_and_upload(nullptr);
    return impl_->out.valid();
}

bool LightmapBaker::rebuild_dirty(const std::vector<Aabb> &dirty_boxes,
                                  const std::vector<BakeLight> &lights,
                                  std::vector<u32> &dirty_atlases)
{
    dirty_atlases.clear();
    if (!impl_->world || impl_->faces.empty()) return false;
    impl_->lights = lights;
    const u32 passes = std::min<u32>(4, impl_->params.bounce_passes);
    u32 dirty = 0;
    impl_->out.stats.bounce_passes = impl_->params.bounce_passes;
    for (u32 i = 0; i < impl_->faces.size(); ++i) {
        bool affected = dirty_boxes.empty();
        for (const Aabb &d : dirty_boxes) {
            const Aabb &fb = impl_->face_bounds[i];
            if (fb.lo.x <= d.hi.x && fb.hi.x >= d.lo.x &&
                fb.lo.y <= d.hi.y && fb.hi.y >= d.lo.y &&
                fb.lo.z <= d.hi.z && fb.hi.z >= d.lo.z) {
                affected = true;
                break;
            }
        }
        if (!affected) continue;
        impl_->bake_one(i, lights, &impl_->out.stats.shadowed_texels);
        impl_->irradiance[i].resize(static_cast<std::size_t>(impl_->bases[i].lw) *
                                    impl_->bases[i].lh);
        for (u32 ly = 0; ly < impl_->bases[i].lh; ++ly) {
            for (u32 lx = 0; lx < impl_->bases[i].lw; ++lx) {
                const u32 px = lx + impl_->blocks[i].border;
                const u32 py = ly + impl_->blocks[i].border;
                const std::size_t ofs = (static_cast<std::size_t>(py) * impl_->blocks[i].pw + px) * 4;
                const auto &p = impl_->blocks[i].pixels;
                impl_->irradiance[i][ly * impl_->bases[i].lw + lx] = {
                    p[ofs] / 255.0f, p[ofs + 1] / 255.0f, p[ofs + 2] / 255.0f};
            }
        }
        if (passes > 0) impl_->apply_bounce(i, passes);
        ++dirty;
    }
    impl_->last_dirty_faces = dirty;
    impl_->pack_and_upload(&dirty_atlases);
    return impl_->out.valid() && (!dirty_boxes.empty() || dirty > 0);
}

const LightmapSet &LightmapBaker::lightmaps() const { return impl_->out; }
u32 LightmapBaker::last_dirty_faces() const { return impl_->last_dirty_faces; }

bool bake_lightmaps(const CubeWorld &world, const std::vector<BakeLight> &lights,
                    LightmapSet &out, const BakeParams &params, BakeStats *stats)
{
    LightmapBaker baker;
    if (!baker.init(world, lights, params)) return false;
    out = baker.lightmaps();
    if (stats) *stats = out.stats;
    return out.valid();
}

bool build_ogz_lightmap_set(const OgzMap &map, LightmapSet &out)
{
    out = LightmapSet{};
    if (map.lightmaps.empty()) return false;
    out.direct_uv = true;
    out.atlases = map.lightmaps;
    for (LightmapData &a : out.atlases) {
        if (a.channels == 3) {
            std::vector<u8> rgba(static_cast<std::size_t>(a.width) * a.height * 4, 255);
            for (std::size_t i = 0; i < static_cast<std::size_t>(a.width) * a.height; ++i) {
                rgba[i * 4] = a.pixels[i * 3];
                rgba[i * 4 + 1] = a.pixels[i * 3 + 1];
                rgba[i * 4 + 2] = a.pixels[i * 3 + 2];
            }
            a.pixels = std::move(rgba);
            a.channels = 4;
        }
    }
    out.stats.atlases = static_cast<u32>(out.atlases.size());
    return out.valid();
}

bool build_lightmapped_cube_mesh(const CubeWorld &world, const LightmapSet &lm,
                                 LightmappedCubeMesh &out, f32 cube_scale,
                                 const Pvs *pvs, const vec3 &eye)
{
    out = LightmappedCubeMesh{};
    if (!world.valid() || cube_scale <= 0.0f) return false;
    std::vector<CubeFace> faces;
    world.collect_faces(faces, cube_scale);
    if (faces.empty()) return false;
    out.total_faces = static_cast<u32>(faces.size());
    const bool use_pvs = pvs && pvs->valid();
    if (use_pvs) pvs->set_view_cell(eye);
    std::map<std::pair<std::string, u32>, std::vector<u32>> groups;
    std::map<std::pair<std::string, u32>, Aabb> group_bounds;
    for (std::size_t i = 0; i < faces.size(); ++i) {
        const CubeFace &f = faces[i];
        if (use_pvs && pvs->is_occluded(f.bounds())) {
            ++out.culled_faces;
            continue;
        }
        const SurfaceLightmap *s = i < lm.surfaces.size() ? &lm.surfaces[i] : nullptr;
        const FaceBasis b = make_basis(f, lm.params);
        const vec4 rect = s ? s->uv_rect : vec4{0, 0, 1.0f / lm.params.atlas_size,
                                                1.0f / lm.params.atlas_size};
        const u32 atlas_id = lm.direct_uv ? f.lm_id : (s ? s->atlas_id : 0);
        const auto key = std::make_pair(f.vslot_name, atlas_id);
        std::vector<u32> &idx = groups[key];
        Aabb &gb = group_bounds[key];
        const u32 base = static_cast<u32>(out.vertices.size());
        for (int k = 0; k < 4; ++k) {
            CubeVertex v;
            v.pos = f.corners[k];
            v.normal = f.normal;
            v.uv = f.uv[k];
            if (lm.direct_uv && f.has_corner_uv) {
                v.lm_uv = f.corner_uv[k];
            } else {
                const vec3 d = f.corners[k] - b.origin;
                const f32 lu = clampf((d.dot(b.u_axis) - b.min_u) / (b.max_u - b.min_u), 0, 1);
                const f32 lv = clampf((d.dot(b.v_axis) - b.min_v) / (b.max_v - b.min_v), 0, 1);
                v.lm_uv = {rect.x + lu * rect.z, rect.y + lv * rect.w};
            }
            gb.expand(v.pos);
            out.vertices.push_back(v);
        }
        if (f.reverse) {
            idx.push_back(base + 0); idx.push_back(base + 2); idx.push_back(base + 1);
            idx.push_back(base + 0); idx.push_back(base + 3); idx.push_back(base + 2);
        } else {
            idx.push_back(base + 0); idx.push_back(base + 1); idx.push_back(base + 2);
            idx.push_back(base + 0); idx.push_back(base + 2); idx.push_back(base + 3);
        }
    }
    for (const auto &kv : groups) {
        if (kv.second.empty()) continue;
        out.submeshes.push_back({kv.first.first, kv.first.second,
                                 static_cast<u32>(out.indices.size()),
                                 static_cast<u32>(kv.second.size())});
        out.submesh_bounds.push_back(group_bounds[kv.first]);
        out.indices.insert(out.indices.end(), kv.second.begin(), kv.second.end());
    }
    return out.valid();
}

}  // namespace octa::world
