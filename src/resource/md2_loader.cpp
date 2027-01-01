#include "resource/md2_loader.h"

#include "resource/animation.h"
#include "resource/binary_reader.h"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace octa::resource {

namespace {

constexpr u32 kMd2Ident = 0x32504449u;  // "IDP2"
constexpr u32 kMd2Version = 8u;
constexpr u32 kMd2HeaderSize = 68u;
constexpr u32 kMd2FrameHeaderSize = 40u;
constexpr u32 kMd2NormalCount = 162u;

struct Md2Header {
    u32 skinwidth = 0, skinheight = 0, framesize = 0;
    u32 num_skins = 0, num_xyz = 0, num_tris = 0, num_frames = 0;
    u32 num_st = 0, ofs_skins = 0, ofs_st = 0, ofs_tris = 0, ofs_frames = 0;
    u32 ofs_end = 0;
};

bool read_md2_header(BinaryReader &r, Md2Header &h)
{
    u32 ident = 0, version = 0;
    if (!r.seek(0) || !r.read_u32(ident) || !r.read_u32(version)) return false;
    if (ident != kMd2Ident || version != kMd2Version) return false;
    if (!r.read_u32(h.skinwidth) || !r.read_u32(h.skinheight) ||
        !r.read_u32(h.framesize) || !r.read_u32(h.num_skins) ||
        !r.read_u32(h.num_xyz) || !r.read_u32(h.num_tris) ||
        !r.read_u32(h.num_frames)) {
        return false;
    }
    if (!r.skip(8)) return false;  // num_glcmds, num_lightframes
    if (!r.read_u32(h.ofs_skins) || !r.read_u32(h.ofs_st) ||
        !r.read_u32(h.ofs_tris) || !r.read_u32(h.ofs_frames) ||
        !r.skip(4) || !r.read_u32(h.ofs_end)) {  // ofs_glcmds
        return false;
    }
    if (h.skinwidth == 0 || h.skinheight == 0 || h.num_xyz == 0 ||
        h.num_tris == 0 || h.num_frames == 0) {
        return false;
    }
    const u64 expected_frame = kMd2FrameHeaderSize + static_cast<u64>(h.num_xyz) * 4u;
    if (h.framesize != expected_frame) return false;
    const u64 st_end = static_cast<u64>(h.ofs_st) + static_cast<u64>(h.num_xyz) * 4u;
    const u64 tri_end = static_cast<u64>(h.ofs_tris) + static_cast<u64>(h.num_tris) * 12u;
    const u64 frame_end = static_cast<u64>(h.ofs_frames) +
                          static_cast<u64>(h.num_frames) * h.framesize;
    if (h.ofs_skins < kMd2HeaderSize || h.ofs_st < kMd2HeaderSize ||
        h.ofs_tris < kMd2HeaderSize || h.ofs_frames < kMd2HeaderSize ||
        st_end > r.size() || tri_end > r.size() || frame_end > r.size() ||
        h.ofs_end > r.size()) {
        return false;
    }
    return true;
}

bool read_md2_frame(BinaryReader &r, const Md2Header &h, u32 frame_index,
                    std::vector<vec3> &positions, std::vector<u8> &normal_indices)
{
    const u64 ofs = static_cast<u64>(h.ofs_frames) +
                    static_cast<u64>(frame_index) * h.framesize;
    if (!r.seek(static_cast<std::size_t>(ofs))) return false;
    f32 scale[3], translate[3];
    for (int i = 0; i < 3; ++i) {
        if (!r.read_f32(scale[i])) return false;
    }
    for (int i = 0; i < 3; ++i) {
        if (!r.read_f32(translate[i])) return false;
    }
    if (!r.skip(16)) return false;  // frame name
    positions.resize(h.num_xyz);
    normal_indices.resize(h.num_xyz);
    for (u32 i = 0; i < h.num_xyz; ++i) {
        u8 v[4];
        if (!r.read_bytes(v, 4)) return false;
        positions[i] = {v[0] * scale[0] + translate[0],
                        v[1] * scale[1] + translate[1],
                        v[2] * scale[2] + translate[2]};
        normal_indices[i] = v[3];
    }
    return true;
}

std::string clip_name_from_frame(const char *name, std::size_t max_len)
{
    std::size_t len = 0;
    while (len < max_len && name[len] != '\0') ++len;
    while (len > 0 && std::isspace(static_cast<unsigned char>(name[len - 1]))) --len;
    std::size_t start = 0;
    while (start < len && std::isspace(static_cast<unsigned char>(name[start]))) ++start;
    const std::string raw(name + start, len - start);
    if (raw.empty()) return "default";
    std::size_t cut = raw.size();
    while (cut > 0 && std::isdigit(static_cast<unsigned char>(raw[cut - 1]))) --cut;
    while (cut > 0 && (raw[cut - 1] == '_' || raw[cut - 1] == '-' || raw[cut - 1] == '.' ||
                       std::isspace(static_cast<unsigned char>(raw[cut - 1])))) {
        --cut;
    }
    if (cut == 0) return raw;
    return raw.substr(0, cut);
}

bool load_md2_impl(const std::vector<u8> &bytes, f32 frame, u32 wrap_begin, u32 wrap_count,
                   MeshData &out, const std::string &vslot_name)
{
    BinaryReader r(bytes.data(), bytes.size());
    Md2Header h;
    if (!read_md2_header(r, h)) return false;
    if (!std::isfinite(frame)) return false;
    if (wrap_count == 0 || wrap_begin >= h.num_frames ||
        wrap_count > h.num_frames - wrap_begin) {
        return false;
    }

    // frame 为区间内相对帧号：floor 后按 wrap_count 循环，片段之间插值限制在同一区间
    const f64 local = static_cast<f64>(frame);
    const f64 floored = std::floor(local);
    const f32 t = wrap_count > 1 ? clampf(static_cast<f32>(local - floored), 0.0f, 1.0f) : 0.0f;
    const i64 fi = static_cast<i64>(floored);
    auto wrap_index = [&](i64 v) -> u32 {
        const i64 m = v % static_cast<i64>(wrap_count);
        return wrap_begin + static_cast<u32>(m < 0 ? m + wrap_count : m);
    };
    const u32 f0 = wrap_index(fi);
    const u32 f1 = wrap_count > 1 ? wrap_index(fi + 1) : f0;

    std::vector<vec3> pos0, pos1, normals;
    std::vector<u8> ni0, ni1;
    if (!read_md2_frame(r, h, f0, pos0, ni0) || !read_md2_frame(r, h, f1, pos1, ni1)) {
        return false;
    }
    const u64 normal_table_bytes = static_cast<u64>(kMd2NormalCount) * 12u;
    const bool has_normals = h.ofs_end + normal_table_bytes <= r.size();
    if (has_normals) {
        normals.resize(kMd2NormalCount);
        if (!r.seek(static_cast<std::size_t>(h.ofs_end))) return false;
        for (u32 i = 0; i < kMd2NormalCount; ++i) {
            f32 x = 0, y = 0, z = 0;
            if (!r.read_f32(x) || !r.read_f32(y) || !r.read_f32(z)) return false;
            normals[i] = {x, y, z};
        }
    }

    std::vector<vec2> st(h.num_xyz);
    if (!r.seek(h.ofs_st)) return false;
    for (u32 i = 0; i < h.num_xyz; ++i) {
        u16 s = 0, tt = 0;
        if (!r.read_u16(s) || !r.read_u16(tt)) return false;
        st[i] = {static_cast<f32>(s) / static_cast<f32>(h.skinwidth),
                 1.0f - static_cast<f32>(tt) / static_cast<f32>(h.skinheight)};
    }

    struct Md2Triangle {
        u16 v[3];
        u16 st[3];
    };
    std::vector<Md2Triangle> tris(h.num_tris);
    if (!r.seek(h.ofs_tris)) return false;
    for (u32 i = 0; i < h.num_tris; ++i) {
        for (int k = 0; k < 3; ++k) {
            if (!r.read_u16(tris[i].v[k]) || tris[i].v[k] >= h.num_xyz) return false;
        }
        for (int k = 0; k < 3; ++k) {
            if (!r.read_u16(tris[i].st[k])) return false;
        }
    }

    MeshData result;
    result.vertices.reserve(static_cast<std::size_t>(h.num_tris) * 3u);
    result.indices.reserve(static_cast<std::size_t>(h.num_tris) * 3u);
    for (u32 i = 0; i < h.num_tris; ++i) {
        const Md2Triangle &tri = tris[i];
        vec3 face_n{};
        if (!has_normals) {
            const vec3 a = lerp_vec3(pos0[tri.v[0]], pos1[tri.v[0]], t);
            const vec3 b = lerp_vec3(pos0[tri.v[1]], pos1[tri.v[1]], t);
            const vec3 c = lerp_vec3(pos0[tri.v[2]], pos1[tri.v[2]], t);
            face_n = (b - a).cross(c - a).normalized();
        }
        for (int k = 0; k < 3; ++k) {
            const u32 vi = tri.v[k];
            const u32 si = tri.st[k];
            vec3 n = face_n;
            if (has_normals) {
                const u32 n0 = ni0[vi] % kMd2NormalCount;
                const u32 n1 = ni1[vi] % kMd2NormalCount;
                n = lerp_vec3(normals[n0], normals[n1], t).normalized();
            }
            ObjVertex ov;
            ov.pos = lerp_vec3(pos0[vi], pos1[vi], t);
            ov.normal = n;
            ov.uv = si < h.num_xyz ? st[si] : st[vi];
            result.indices.push_back(static_cast<u32>(result.vertices.size()));
            result.vertices.push_back(ov);
            result.bounds.expand(ov.pos);
        }
    }
    VSlot slot;
    slot.name = vslot_name;
    slot.pipeline = "textured";
    result.vslots.push_back(slot);
    result.submeshes.push_back({vslot_name, 0, static_cast<u32>(result.indices.size())});
    out = std::move(result);
    return true;
}

}  // namespace

bool md2_info(const std::vector<u8> &bytes, u32 &frame_count, u32 &vertex_count,
              u32 &triangle_count)
{
    BinaryReader r(bytes.data(), bytes.size());
    Md2Header h;
    if (!read_md2_header(r, h)) return false;
    frame_count = h.num_frames;
    vertex_count = h.num_xyz;
    triangle_count = h.num_tris;
    return true;
}

bool md2_clips(const std::vector<u8> &bytes, std::vector<FrameClip> &out)
{
    out.clear();
    BinaryReader r(bytes.data(), bytes.size());
    Md2Header h;
    if (!read_md2_header(r, h)) return false;
    std::string current;
    for (u32 f = 0; f < h.num_frames; ++f) {
        const u64 ofs = static_cast<u64>(h.ofs_frames) + static_cast<u64>(f) * h.framesize;
        if (!r.seek(static_cast<std::size_t>(ofs))) {
            out.clear();
            return false;
        }
        f32 scale[3], translate[3];
        for (int i = 0; i < 3; ++i) if (!r.read_f32(scale[i])) { out.clear(); return false; }
        for (int i = 0; i < 3; ++i) if (!r.read_f32(translate[i])) { out.clear(); return false; }
        u8 raw_name[16];
        if (!r.read_bytes(raw_name, 16)) {
            out.clear();
            return false;
        }
        const std::string clip = clip_name_from_frame(reinterpret_cast<const char *>(raw_name), 16);
        if (!out.empty() && clip == current) {
            ++out.back().frame_count;
        } else {
            current = clip;
            out.push_back(FrameClip{clip, f, 1});
        }
    }
    return !out.empty();
}

bool load_md2(const std::vector<u8> &bytes, f32 frame, MeshData &out,
              const std::string &vslot_name)
{
    BinaryReader r(bytes.data(), bytes.size());
    Md2Header h;
    if (!read_md2_header(r, h)) return false;
    return load_md2_impl(bytes, frame, 0, h.num_frames, out, vslot_name);
}

bool load_md2_clip(const std::vector<u8> &bytes, const FrameClip &clip, f32 frame,
                   MeshData &out, const std::string &vslot_name)
{
    if (clip.frame_count == 0) return false;
    return load_md2_impl(bytes, frame, clip.start_frame, clip.frame_count, out, vslot_name);
}

}  // namespace octa::resource
