#include "resource/iqm_loader.h"

#include "resource/binary_reader.h"

#include <algorithm>
#include <cmath>

namespace octa::resource {

namespace {

constexpr u32 kIqmVersion = 2u;
constexpr u32 kIqmHeaderSize = 128u;
constexpr u32 kIqmMeshSize = 24u;
constexpr u32 kIqmVertexArraySize = 16u;
constexpr u32 kIqmJointSize = 48u;
constexpr u32 kIqmPoseSize = 44u;
constexpr u32 kIqmAnimSize = 20u;

struct IqmHeader {
    u32 filesize = 0, flags = 0;
    u32 num_text = 0, ofs_text = 0;
    u32 num_meshes = 0, ofs_meshes = 0;
    u32 num_vertexarrays = 0, num_vertexes = 0, ofs_vertexarrays = 0;
    u32 num_triangles = 0, ofs_triangles = 0, ofs_adjacency = 0;
    u32 num_joints = 0, ofs_joints = 0;
    u32 num_poses = 0, ofs_poses = 0;
    u32 num_anims = 0, ofs_anims = 0;
    u32 num_frames = 0, num_framechannels = 0, ofs_frames = 0;
    u32 num_bounds = 0, ofs_bounds = 0;
    u32 num_comment = 0, ofs_comment = 0;
    u32 num_extensions = 0, ofs_extensions = 0;
};

bool read_iqm_header(BinaryReader &r, IqmHeader &h)
{
    char magic[16];
    if (!r.seek(0) || !r.read_bytes(magic, sizeof(magic))) return false;
    if (std::string(magic, 15) != "INTERQUAKEMODEL") return false;
    u32 version = 0;
    if (!r.read_u32(version) || version != kIqmVersion) return false;
    u32 vals[27];
    for (u32 &v : vals) {
        if (!r.read_u32(v)) return false;
    }
    h.filesize = vals[0];
    h.flags = vals[1];
    h.num_text = vals[2]; h.ofs_text = vals[3];
    h.num_meshes = vals[4]; h.ofs_meshes = vals[5];
    h.num_vertexarrays = vals[6]; h.num_vertexes = vals[7]; h.ofs_vertexarrays = vals[8];
    h.num_triangles = vals[9]; h.ofs_triangles = vals[10]; h.ofs_adjacency = vals[11];
    h.num_joints = vals[12]; h.ofs_joints = vals[13];
    h.num_poses = vals[14]; h.ofs_poses = vals[15];
    h.num_anims = vals[16]; h.ofs_anims = vals[17];
    h.num_frames = vals[18]; h.num_framechannels = vals[19]; h.ofs_frames = vals[20];
    h.num_bounds = vals[21]; h.ofs_bounds = vals[22];
    h.num_comment = vals[23]; h.ofs_comment = vals[24];
    h.num_extensions = vals[25]; h.ofs_extensions = vals[26];
    if (h.num_vertexes == 0 || h.num_triangles == 0 || h.num_vertexarrays == 0) return false;
    const u64 va_end = static_cast<u64>(h.ofs_vertexarrays) +
                       static_cast<u64>(h.num_vertexarrays) * kIqmVertexArraySize;
    const u64 tri_end = static_cast<u64>(h.ofs_triangles) +
                        static_cast<u64>(h.num_triangles) * 12u;
    if (h.ofs_meshes < kIqmHeaderSize || h.ofs_vertexarrays < kIqmHeaderSize ||
        h.ofs_triangles < kIqmHeaderSize || va_end > r.size() || tri_end > r.size() ||
        h.filesize > r.size()) {
        return false;
    }
    return true;
}

std::string text_at(const std::vector<u8> &bytes, u32 ofs_text, u32 num_text, u32 name_ofs)
{
    if (name_ofs >= num_text) return {};
    const std::size_t start = static_cast<std::size_t>(ofs_text) + name_ofs;
    if (start >= bytes.size()) return {};
    std::size_t end = start;
    while (end < bytes.size() && end - static_cast<std::size_t>(ofs_text) < num_text &&
           bytes[end] != 0) {
        ++end;
    }
    return std::string(reinterpret_cast<const char *>(bytes.data() + start), end - start);
}

bool read_vertex_array(BinaryReader &r, const IqmHeader &h, u32 type,
                       std::vector<f32> &out, u32 &components)
{
    components = 0;
    for (u32 i = 0; i < h.num_vertexarrays; ++i) {
        u32 va_type = 0, flags = 0, offset = 0, size = 0;
        if (!r.seek(static_cast<std::size_t>(h.ofs_vertexarrays +
                                             i * kIqmVertexArraySize)) ||
            !r.read_u32(va_type) || !r.read_u32(flags) ||
            !r.read_u32(offset) || !r.read_u32(size)) {
            return false;
        }
        if (va_type != type) continue;
        components = size;
        if (size == 0 || size > 4) return false;
        if (offset < kIqmHeaderSize) return false;
        out.assign(static_cast<std::size_t>(h.num_vertexes) * size, 0.0f);
        if (!r.seek(offset)) return false;
        const u32 fmt = flags & 3u;
        const bool uns = (flags & 4u) != 0;
        const bool norm = (flags & 8u) != 0;
        for (std::size_t k = 0; k < out.size(); ++k) {
            f32 v = 0.0f;
            if (fmt == 0) {
                if (!r.read_f32(v)) return false;
            } else if (fmt == 1) {
                if (uns) {
                    u8 b = 0;
                    if (!r.read_u8(b)) return false;
                    v = norm ? static_cast<f32>(b) / 255.0f : static_cast<f32>(b);
                } else {
                    i8 b = 0;
                    if (!r.read_i8(b)) return false;
                    v = norm ? static_cast<f32>(b) / 127.0f : static_cast<f32>(b);
                }
            } else if (fmt == 2) {
                if (uns) {
                    u16 s = 0;
                    if (!r.read_u16(s)) return false;
                    v = norm ? static_cast<f32>(s) / 65535.0f : static_cast<f32>(s);
                } else {
                    i16 s = 0;
                    if (!r.read_i16(s)) return false;
                    v = norm ? static_cast<f32>(s) / 32767.0f : static_cast<f32>(s);
                }
            } else {
                if (uns) {
                    u32 n = 0;
                    if (!r.read_u32(n)) return false;
                    v = norm ? static_cast<f32>(n) / 4294967295.0f : static_cast<f32>(n);
                } else {
                    i32 n = 0;
                    if (!r.read_i32(n)) return false;
                    v = norm ? static_cast<f32>(n) / 2147483647.0f : static_cast<f32>(n);
                }
            }
            out[k] = v;
        }
        return true;
    }
    return false;
}

Quat iqm_quat(f32 x, f32 y, f32 z, f32 w)
{
    return Quat{x, y, z, w}.normalize();
}

}  // namespace

bool load_iqm(const std::vector<u8> &bytes, MeshData &out,
              std::vector<SkinWeight> &weights, Skeleton &skeleton,
              std::vector<AnimationClip> &clips)
{
    BinaryReader r(bytes.data(), bytes.size());
    IqmHeader h;
    if (!read_iqm_header(r, h)) return false;
    out = MeshData{};
    weights.clear();
    skeleton = Skeleton{};
    clips.clear();

    std::vector<f32> positions, normals, uvs, blend_indices, blend_weights;
    u32 pos_comp = 0, norm_comp = 0, uv_comp = 0, bi_comp = 0, bw_comp = 0;
    if (!read_vertex_array(r, h, 0, positions, pos_comp) || pos_comp != 3) return false;
    const bool has_normals = read_vertex_array(r, h, 2, normals, norm_comp) && norm_comp == 3;
    const bool has_uvs = read_vertex_array(r, h, 1, uvs, uv_comp) && uv_comp == 2;
    const bool has_bi = read_vertex_array(r, h, 6, blend_indices, bi_comp) && bi_comp == 4;
    const bool has_bw = read_vertex_array(r, h, 7, blend_weights, bw_comp) && bw_comp == 4;

    struct IqmMesh {
        u32 name_ofs = 0, material_ofs = 0, first_vertex = 0, num_vertexes = 0;
        u32 first_triangle = 0, num_triangles = 0;
    };
    std::vector<IqmMesh> meshes(h.num_meshes);
    for (u32 i = 0; i < h.num_meshes; ++i) {
        if (!r.seek(static_cast<std::size_t>(h.ofs_meshes + i * kIqmMeshSize)) ||
            !r.read_u32(meshes[i].name_ofs) || !r.read_u32(meshes[i].material_ofs) ||
            !r.read_u32(meshes[i].first_vertex) || !r.read_u32(meshes[i].num_vertexes) ||
            !r.read_u32(meshes[i].first_triangle) || !r.read_u32(meshes[i].num_triangles)) {
            return false;
        }
    }
    std::vector<u32> triangles(h.num_triangles * 3);
    if (!r.seek(h.ofs_triangles)) return false;
    for (u32 &v : triangles) {
        if (!r.read_u32(v) || v >= h.num_vertexes) return false;
    }

    // 骨架：优先使用 poses（动画姿态基准），名称取 joints
    const u32 joint_count = std::max(h.num_joints, h.num_poses);
    if (joint_count == 0) return false;
    struct PoseInfo { i32 parent = -1; vec3 t{}; Quat q{}; vec3 s{1,1,1}; std::string name; };
    std::vector<PoseInfo> poses(joint_count);
    for (u32 i = 0; i < h.num_joints; ++i) {
        if (!r.seek(static_cast<std::size_t>(h.ofs_joints + i * kIqmJointSize))) return false;
        u32 name_ofs = 0;
        i32 parent = -1;
        f32 t[3], q[4], s[3];
        if (!r.read_u32(name_ofs) || !r.read_i32(parent)) return false;
        for (int k = 0; k < 3; ++k) if (!r.read_f32(t[k])) return false;
        for (int k = 0; k < 4; ++k) if (!r.read_f32(q[k])) return false;
        for (int k = 0; k < 3; ++k) if (!r.read_f32(s[k])) return false;
        poses[i] = {parent, {t[0], t[1], t[2]}, iqm_quat(q[0], q[1], q[2], q[3]),
                    {s[0], s[1], s[2]}, text_at(bytes, h.ofs_text, h.num_text, name_ofs)};
    }
    if (h.num_poses > 0) {
        for (u32 i = 0; i < h.num_poses; ++i) {
            if (!r.seek(static_cast<std::size_t>(h.ofs_poses + i * kIqmPoseSize))) return false;
            i32 parent = -1;
            f32 t[3], q[4], s[3];
            if (!r.read_i32(parent)) return false;
            for (int k = 0; k < 3; ++k) if (!r.read_f32(t[k])) return false;
            for (int k = 0; k < 4; ++k) if (!r.read_f32(q[k])) return false;
            for (int k = 0; k < 3; ++k) if (!r.read_f32(s[k])) return false;
            poses[i].parent = parent;
            poses[i].t = {t[0], t[1], t[2]};
            poses[i].q = iqm_quat(q[0], q[1], q[2], q[3]);
            poses[i].s = {s[0], s[1], s[2]};
        }
    }
    skeleton.joints.resize(joint_count);
    for (u32 i = 0; i < joint_count; ++i) {
        Joint &j = skeleton.joints[i];
        j.name = poses[i].name.empty() ? ("joint" + std::to_string(i)) : poses[i].name;
        j.parent = poses[i].parent;
        j.bind_translation = poses[i].t;
        j.bind_rotation = poses[i].q;
        j.bind_scale = poses[i].s;
    }
    skeleton.rebuild_index();
    std::vector<mat4> bind_world(joint_count);
    for (u32 i = 0; i < joint_count; ++i) {
        const mat4 local = mat4::translate(poses[i].t) * poses[i].q.to_mat4() *
                           mat4::scale(poses[i].s);
        bind_world[i] = poses[i].parent >= 0 ? bind_world[poses[i].parent] * local : local;
        skeleton.joints[i].bind_inverse = bind_world[i].invert();
    }
    // 读取动画帧（每帧每 pose 6 个 i16：tx,ty,tz,qx,qy,qz）
    const u64 frame_data_count = static_cast<u64>(h.num_frames) * h.num_framechannels;
    std::vector<i16> frame_data;
    if (h.num_frames > 0 && h.num_framechannels > 0) {
        if (static_cast<u64>(h.ofs_frames) + frame_data_count * 2u > r.size()) return false;
        frame_data.resize(static_cast<std::size_t>(frame_data_count));
        if (!r.seek(h.ofs_frames)) return false;
        for (i16 &v : frame_data) {
            if (!r.read_i16(v)) return false;
        }
    }
    struct IqmAnim {
        u32 name_ofs = 0, first_frame = 0, num_frames = 0, flags = 0;
        f32 framerate = 24.0f;
    };
    std::vector<IqmAnim> anims(h.num_anims);
    for (u32 i = 0; i < h.num_anims; ++i) {
        if (!r.seek(static_cast<std::size_t>(h.ofs_anims + i * kIqmAnimSize)) ||
            !r.read_u32(anims[i].name_ofs) || !r.read_u32(anims[i].first_frame) ||
            !r.read_u32(anims[i].num_frames) || !r.read_f32(anims[i].framerate) ||
            !r.read_u32(anims[i].flags)) {
            return false;
        }
        if (anims[i].framerate <= 0.0f ||
            static_cast<u64>(anims[i].first_frame) + anims[i].num_frames > h.num_frames) {
            return false;
        }
    }

    // 组装输出网格与权重
    if (meshes.empty()) {
        IqmMesh m{};
        m.num_vertexes = h.num_vertexes;
        m.num_triangles = h.num_triangles;
        meshes.push_back(m);
    }
    for (const IqmMesh &m : meshes) {
        if (m.first_triangle + m.num_triangles > h.num_triangles) return false;
        const u32 idx_start = static_cast<u32>(out.indices.size());
        for (u32 t = m.first_triangle; t < m.first_triangle + m.num_triangles; ++t) {
            for (int k = 0; k < 3; ++k) {
                const u32 vi = triangles[t * 3 + k];
                if (vi + 1 > h.num_vertexes) return false;
                ObjVertex ov;
                ov.pos = {positions[vi * 3 + 0], positions[vi * 3 + 1],
                          positions[vi * 3 + 2]};
                ov.normal = has_normals ? vec3{normals[vi * 3 + 0], normals[vi * 3 + 1],
                                               normals[vi * 3 + 2]}.normalized()
                                        : vec3{0, 0, 1};
                ov.uv = has_uvs ? vec2{uvs[vi * 2 + 0], uvs[vi * 2 + 1]} : vec2{};
                SkinWeight sw{};
                if (has_bi && has_bw) {
                    for (int b = 0; b < 4; ++b) {
                        const u32 j = static_cast<u32>(blend_indices[vi * 4 + b]);
                        sw.joint[b] = j < joint_count ? j : 0;
                        sw.weight[b] = std::max(blend_weights[vi * 4 + b], 0.0f);
                    }
                } else {
                    sw.weight[0] = 1.0f;
                }
                weights.push_back(sw);
                out.indices.push_back(static_cast<u32>(out.vertices.size()));
                out.vertices.push_back(ov);
                out.bounds.expand(ov.pos);
            }
        }
        const std::string shader = text_at(bytes, h.ofs_text, h.num_text, m.material_ofs);
        const std::string mesh_name = text_at(bytes, h.ofs_text, h.num_text, m.name_ofs);
        VSlot slot;
        slot.name = shader.empty() ? (mesh_name.empty() ? "iqm" : mesh_name) : shader;
        slot.pipeline = "textured";
        out.vslots.push_back(slot);
        out.submeshes.push_back(
            {slot.name, idx_start, static_cast<u32>(out.indices.size()) - idx_start});
    }
    if (out.vertices.empty()) return false;

    const u32 channels_per_frame = std::min(h.num_framechannels, joint_count * 6u);
    for (const IqmAnim &a : anims) {
        AnimationClip clip;
        clip.name = text_at(bytes, h.ofs_text, h.num_text, a.name_ofs);
        if (clip.name.empty()) clip.name = "iqm_anim" + std::to_string(clips.size());
        clip.fps = a.framerate;
        clip.duration = a.num_frames > 1 ? (a.num_frames - 1) / a.framerate : 0.0f;
        clip.loop = false;
        clip.tracks.assign(joint_count, AnimTrack{});
        for (u32 f = 0; f < a.num_frames; ++f) {
            const u32 frame = a.first_frame + f;
            const f32 time = f / a.framerate;
            const std::size_t base = static_cast<std::size_t>(frame) * h.num_framechannels;
            for (u32 j = 0; j < joint_count; ++j) {
                if (channels_per_frame < (j + 1) * 6u) {
                    clip.tracks[j].translations.push_back({time, poses[j].t});
                    clip.tracks[j].rotations.push_back({time, poses[j].q});
                    continue;
                }
                const f32 inv = 1.0f / 32767.0f;
                const f32 tx = frame_data[base + j * 6 + 0] * inv;
                const f32 ty = frame_data[base + j * 6 + 1] * inv;
                const f32 tz = frame_data[base + j * 6 + 2] * inv;
                const f32 qx = frame_data[base + j * 6 + 3] * inv;
                const f32 qy = frame_data[base + j * 6 + 4] * inv;
                const f32 qz = frame_data[base + j * 6 + 5] * inv;
                clip.tracks[j].translations.push_back({time, {tx, ty, tz}});
                clip.tracks[j].rotations.push_back({time, iqm_quat(qx, qy, qz, 0.0f)});
            }
        }
        clips.push_back(clip);
    }
    return true;
}

}  // namespace octa::resource
