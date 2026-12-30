#include "resource/md3_loader.h"

#include "resource/animation.h"
#include "resource/binary_reader.h"

#include <algorithm>
#include <cmath>

namespace octa::resource {

namespace {

constexpr u32 kMd3Ident = 0x33504449u;  // "IDP3"
constexpr u32 kMd3Version = 15u;
constexpr u32 kMd3HeaderSize = 100u;
constexpr u32 kMd3SurfaceHeaderSize = 104u;
constexpr u32 kMd3TagSize = 100u;
constexpr f32 kMd3CoordScale = 1.0f / 64.0f;

struct Md3Header {
    u32 num_surfaces = 0, num_tags = 0, num_frames = 0, num_skins = 0;
    u32 ofs_surfaces = 0, ofs_tags = 0, ofs_end = 0;
};

struct Md3SurfaceHeader {
    std::string name;
    u32 num_frames = 0, num_shaders = 0, num_verts = 0, num_tris = 0;
    u32 ofs_indexes = 0, ofs_shaders = 0, ofs_uv = 0, ofs_verts = 0, ofs_end = 0;
};

bool read_md3_header(BinaryReader &r, Md3Header &h)
{
    u32 ident = 0, version = 0;
    char name[64];
    if (!r.seek(0) || !r.read_u32(ident) || !r.read_u32(version) ||
        !r.read_fixed_string(name, sizeof(name))) {
        return false;
    }
    if (ident != kMd3Ident || version != kMd3Version) return false;
    if (!r.read_u32(h.num_surfaces) || !r.read_u32(h.num_tags) ||
        !r.read_u32(h.num_frames) || !r.read_u32(h.num_skins) ||
        !r.read_u32(h.ofs_surfaces) || !r.read_u32(h.ofs_tags) ||
        !r.read_u32(h.ofs_end)) {
        return false;
    }
    if (h.num_frames == 0 || h.ofs_surfaces < kMd3HeaderSize) return false;
    const u64 surf_end = static_cast<u64>(h.ofs_surfaces) +
                         static_cast<u64>(h.num_surfaces) * kMd3SurfaceHeaderSize;
    const u64 tag_end = static_cast<u64>(h.ofs_tags) +
                        static_cast<u64>(h.num_frames) * h.num_tags * kMd3TagSize;
    if (surf_end > r.size() || tag_end > r.size() || h.ofs_end > r.size()) return false;
    return true;
}

bool read_surface_header(BinaryReader &r, u32 ofs, Md3SurfaceHeader &s)
{
    u32 ident = 0;
    char name[64];
    if (!r.seek(ofs) || !r.read_u32(ident) || !r.read_fixed_string(name, sizeof(name))) {
        return false;
    }
    if (ident != kMd3Ident) return false;
    s.name = name;
    if (!r.read_u32(s.num_frames) || !r.read_u32(s.num_shaders) ||
        !r.read_u32(s.num_verts) || !r.read_u32(s.num_tris) ||
        !r.read_u32(s.ofs_indexes) || !r.read_u32(s.ofs_shaders) ||
        !r.read_u32(s.ofs_uv) || !r.read_u32(s.ofs_verts) ||
        !r.read_u32(s.ofs_end)) {
        return false;
    }
    if (s.num_frames == 0 || s.num_verts == 0 || s.num_tris == 0 ||
        s.ofs_end <= s.ofs_verts ||
        s.ofs_indexes >= s.ofs_end || s.ofs_shaders >= s.ofs_end ||
        s.ofs_uv >= s.ofs_end || s.ofs_verts >= s.ofs_end) {
        return false;
    }
    const u64 idx_end = static_cast<u64>(s.ofs_indexes) + static_cast<u64>(s.num_tris) * 12u;
    const u64 uvs_end = static_cast<u64>(s.ofs_uv) + static_cast<u64>(s.num_verts) * 8u;
    const u64 verts_end = static_cast<u64>(s.ofs_verts) +
                          static_cast<u64>(s.num_frames) * s.num_verts * 8u;
    if (idx_end > s.ofs_end || uvs_end > s.ofs_end || verts_end > s.ofs_end) return false;
    return true;
}

vec3 decode_md3_normal(i16 packed)
{
    const u32 p = static_cast<u16>(packed);
    const f32 lat = static_cast<f32>((p >> 8) & 0xFFu) * (kPi / 128.0f);
    const f32 lng = static_cast<f32>(p & 0xFFu) * (kPi / 128.0f);
    return {std::cos(lat) * std::sin(lng), std::sin(lat) * std::sin(lng), std::cos(lng)};
}

}  // namespace

bool md3_info(const std::vector<u8> &bytes, u32 &frame_count, u32 &surface_count,
              u32 &triangle_count)
{
    BinaryReader r(bytes.data(), bytes.size());
    Md3Header h;
    if (!read_md3_header(r, h)) return false;
    frame_count = h.num_frames;
    surface_count = h.num_surfaces;
    u32 tris = 0;
    u32 data_ofs = h.ofs_surfaces + h.num_surfaces * kMd3SurfaceHeaderSize;
    for (u32 s = 0; s < h.num_surfaces; ++s) {
        Md3SurfaceHeader sh;
        if (!read_surface_header(r, h.ofs_surfaces + s * kMd3SurfaceHeaderSize, sh) ||
            static_cast<u64>(data_ofs) + sh.ofs_end > r.size()) {
            return false;
        }
        tris += sh.num_tris;
        data_ofs += sh.ofs_end;
    }
    triangle_count = tris;
    return true;
}

bool load_md3(const std::vector<u8> &bytes, f32 frame, MeshData &out,
              std::vector<Md3Tag> *tags)
{
    BinaryReader r(bytes.data(), bytes.size());
    Md3Header h;
    if (!read_md3_header(r, h) || !std::isfinite(frame)) return false;

    const i32 f = static_cast<i32>(std::floor(frame));
    const u32 f0 = static_cast<u32>(((f % static_cast<i32>(h.num_frames)) +
                                     static_cast<i32>(h.num_frames)) %
                                    static_cast<i32>(h.num_frames));
    const u32 f1 = h.num_frames > 1 ? (f0 + 1) % h.num_frames : f0;
    const f32 t = h.num_frames > 1 ? clampf(frame - std::floor(frame), 0.0f, 1.0f) : 0.0f;

    MeshData result;
    u32 data_ofs = h.ofs_surfaces + h.num_surfaces * kMd3SurfaceHeaderSize;
    for (u32 s = 0; s < h.num_surfaces; ++s) {
        Md3SurfaceHeader sh;
        if (!read_surface_header(r, h.ofs_surfaces + s * kMd3SurfaceHeaderSize, sh) ||
            static_cast<u64>(data_ofs) + sh.ofs_end > r.size()) {
            return false;
        }

        std::vector<vec2> uvs(sh.num_verts);
        if (!r.seek(data_ofs + sh.ofs_uv)) return false;
        for (u32 i = 0; i < sh.num_verts; ++i) {
            f32 u = 0, v = 0;
            if (!r.read_f32(u) || !r.read_f32(v)) return false;
            uvs[i] = {u, v};
        }

        std::vector<i32> tris(sh.num_tris * 3);
        if (!r.seek(data_ofs + sh.ofs_indexes)) return false;
        for (u32 i = 0; i < sh.num_tris * 3; ++i) {
            if (!r.read_i32(tris[i]) || tris[i] < 0 ||
                static_cast<u32>(tris[i]) >= sh.num_verts) {
                return false;
            }
        }

        std::string shader_name;
        if (sh.num_shaders > 0) {
            if (!r.seek(data_ofs + sh.ofs_shaders)) return false;
            shader_name = r.read_fixed_std_string(64);
        }
        const std::string vslot_name = shader_name.empty() ? sh.name : shader_name;

        const u32 idx_start = static_cast<u32>(result.indices.size());
        for (u32 i = 0; i < sh.num_tris * 3; ++i) {
            const u32 vi = static_cast<u32>(tris[i]);
            if (!r.seek(static_cast<std::size_t>(
                    data_ofs + sh.ofs_verts +
                    static_cast<u64>(f0) * sh.num_verts * 8u + vi * 8u))) {
                return false;
            }
            i16 x0 = 0, y0 = 0, z0 = 0, n0 = 0;
            if (!r.read_i16(x0) || !r.read_i16(y0) || !r.read_i16(z0) ||
                !r.read_i16(n0)) {
                return false;
            }
            vec3 p0{x0 * kMd3CoordScale, y0 * kMd3CoordScale, z0 * kMd3CoordScale};
            vec3 n = decode_md3_normal(n0);
            if (f1 != f0) {
                if (!r.seek(static_cast<std::size_t>(
                        data_ofs + sh.ofs_verts +
                        static_cast<u64>(f1) * sh.num_verts * 8u + vi * 8u))) {
                    return false;
                }
                i16 x1 = 0, y1 = 0, z1 = 0, n1 = 0;
                if (!r.read_i16(x1) || !r.read_i16(y1) || !r.read_i16(z1) ||
                    !r.read_i16(n1)) {
                    return false;
                }
                const vec3 p1{x1 * kMd3CoordScale, y1 * kMd3CoordScale, z1 * kMd3CoordScale};
                p0 = lerp_vec3(p0, p1, t);
                n = lerp_vec3(n, decode_md3_normal(n1), t).normalized();
            }
            ObjVertex ov;
            ov.pos = p0;
            ov.normal = n;
            ov.uv = uvs[vi];
            result.indices.push_back(static_cast<u32>(result.vertices.size()));
            result.vertices.push_back(ov);
            result.bounds.expand(ov.pos);
        }
        VSlot slot;
        slot.name = vslot_name;
        slot.pipeline = "textured";
        result.vslots.push_back(slot);
        result.submeshes.push_back(
            {vslot_name, idx_start, static_cast<u32>(result.indices.size()) - idx_start});
        data_ofs += sh.ofs_end;
    }

    if (tags) {
        tags->clear();
        auto read_tag = [&](u32 fi, u32 ti, Md3Tag &tag) -> bool {
            const u64 ofs = static_cast<u64>(h.ofs_tags) +
                            (static_cast<u64>(fi) * h.num_tags + ti) * kMd3TagSize;
            if (!r.seek(static_cast<std::size_t>(ofs))) return false;
            tag.name = r.read_fixed_std_string(64);
            f32 v[9];
            for (int k = 0; k < 9; ++k) {
                if (!r.read_f32(v[k])) return false;
            }
            tag.origin = {v[0], v[1], v[2]};
            tag.x_axis = {v[3], v[4], v[5]};
            tag.y_axis = {v[6], v[7], v[8]};
            tag.z_axis = tag.x_axis.cross(tag.y_axis).normalized();
            return true;
        };
        for (u32 ti = 0; ti < h.num_tags; ++ti) {
            Md3Tag a, b;
            if (!read_tag(f0, ti, a)) return false;
            if (f1 != f0) {
                if (!read_tag(f1, ti, b)) return false;
                a.origin = lerp_vec3(a.origin, b.origin, t);
                a.x_axis = lerp_vec3(a.x_axis, b.x_axis, t).normalized();
                a.y_axis = lerp_vec3(a.y_axis, b.y_axis, t).normalized();
                a.z_axis = a.x_axis.cross(a.y_axis).normalized();
            }
            tags->push_back(a);
        }
    }

    out = std::move(result);
    return true;
}

}  // namespace octa::resource
