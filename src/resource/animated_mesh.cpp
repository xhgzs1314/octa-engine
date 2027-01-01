#include "resource/animated_mesh.h"

#include "resource/iqm_loader.h"
#include "resource/md5_loader.h"
#include "resource/smd_loader.h"

#include <algorithm>
#include <cctype>

namespace octa::resource {

namespace {

std::string lower_ext(const std::string &path)
{
    const std::size_t dot = path.find_last_of('.');
    if (dot == std::string::npos) return {};
    std::string ext = path.substr(dot + 1);
    for (char &c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext;
}

}  // namespace

AnimFormat detect_anim_format(const std::vector<u8> &bytes, const std::string &extension)
{
    if (bytes.size() >= 16 &&
        std::string(reinterpret_cast<const char *>(bytes.data()), 15) == "INTERQUAKEMODEL") {
        return AnimFormat::Iqm;
    }
    if (bytes.size() >= 4) {
        u32 magic = static_cast<u32>(bytes[0]) | (static_cast<u32>(bytes[1]) << 8) |
                    (static_cast<u32>(bytes[2]) << 16) | (static_cast<u32>(bytes[3]) << 24);
        if (magic == 0x32504449u) return AnimFormat::Md2;
        if (magic == 0x33504449u) return AnimFormat::Md3;
    }
    const std::string head(reinterpret_cast<const char *>(bytes.data()),
                           std::min<std::size_t>(bytes.size(), 4096));
    if (head.find("MD5Version") != std::string::npos) return AnimFormat::Md5;
    if (head.find("version 1") != std::string::npos &&
        head.find("nodes") != std::string::npos) {
        return AnimFormat::Smd;
    }
    const std::string ext = lower_ext(extension);
    if (ext == "md2") return AnimFormat::Md2;
    if (ext == "md3") return AnimFormat::Md3;
    if (ext == "md5mesh" || ext == "md5anim") return AnimFormat::Md5;
    if (ext == "iqm") return AnimFormat::Iqm;
    if (ext == "smd") return AnimFormat::Smd;
    return AnimFormat::None;
}

bool load_animated_mesh(AnimFormat fmt, const std::vector<u8> &bytes, AnimatedMeshData &out)
{
    AnimatedMeshData tmp;
    tmp.format = fmt;
    tmp.bytes = bytes;
    switch (fmt) {
    case AnimFormat::Md2: {
        u32 frames = 0, verts = 0, tris = 0;
        if (!md2_info(bytes, frames, verts, tris)) return false;
        if (!load_md2(bytes, 0.0f, tmp.rest_mesh)) return false;
        md2_clips(bytes, tmp.frame_clips);
        tmp.frame_count = frames;
        tmp.frame_fps = 10.0f;
        break;
    }
    case AnimFormat::Md3: {
        u32 frames = 0, surfaces = 0, tris = 0;
        if (!md3_info(bytes, frames, surfaces, tris)) return false;
        if (!load_md3(bytes, 0.0f, tmp.rest_mesh)) return false;
        tmp.frame_count = frames;
        tmp.frame_fps = 24.0f;
        break;
    }
    case AnimFormat::Md5:
        if (!load_md5(bytes, tmp.rest_mesh, tmp.weights, tmp.skeleton, tmp.clips)) {
            return false;
        }
        tmp.has_skeleton = true;
        break;
    case AnimFormat::Iqm:
        if (!load_iqm(bytes, tmp.rest_mesh, tmp.weights, tmp.skeleton, tmp.clips)) {
            return false;
        }
        tmp.has_skeleton = true;
        break;
    case AnimFormat::Smd:
        if (!load_smd(bytes, tmp.rest_mesh, tmp.weights, tmp.skeleton, tmp.clips)) {
            return false;
        }
        tmp.has_skeleton = true;
        break;
    default:
        return false;
    }
    if (!tmp.valid()) return false;
    out = std::move(tmp);
    return true;
}

bool sample_animated_mesh(const AnimatedMeshData &anim, const std::string &clip_name,
                          f32 time, MeshData &out, bool dual_quat)
{
    if (!anim.valid() || !std::isfinite(time)) return false;
    if (anim.format == AnimFormat::Md2) {
        const std::string vslot = anim.rest_mesh.vslots.empty()
            ? "md2" : anim.rest_mesh.vslots[0].name;
        if (!anim.frame_clips.empty()) {
            const FrameClip *clip = nullptr;
            if (!clip_name.empty()) {
                for (const FrameClip &c : anim.frame_clips) {
                    if (c.name == clip_name) { clip = &c; break; }
                }
                if (!clip) return false;
            } else {
                clip = &anim.frame_clips.front();
            }
            return load_md2_clip(anim.bytes, *clip, time, out, vslot);
        }
        return load_md2(anim.bytes, time, out, vslot);
    }
    if (anim.format == AnimFormat::Md3) {
        return load_md3(anim.bytes, time, out);
    }

    if (anim.weights.size() != anim.rest_mesh.vertices.size()) return false;
    const AnimationClip *clip = nullptr;
    if (!clip_name.empty()) {
        for (const AnimationClip &c : anim.clips) {
            if (c.name == clip_name) { clip = &c; break; }
        }
        if (!clip) return false;
    } else if (!anim.clips.empty()) {
        clip = &anim.clips.front();
    }

    std::vector<vec3> rest_positions, rest_normals;
    rest_positions.reserve(anim.rest_mesh.vertices.size());
    rest_normals.reserve(anim.rest_mesh.vertices.size());
    for (const ObjVertex &v : anim.rest_mesh.vertices) {
        rest_positions.push_back(v.pos);
        rest_normals.push_back(v.normal);
    }

    std::vector<vec3> out_positions, out_normals;
    if (dual_quat) {
        Pose pose;
        if (clip) {
            pose = AnimationSampler::sample(anim.skeleton, *clip, time, clip->loop);
        } else {
            pose.joints.resize(anim.skeleton.joints.size());
            for (std::size_t i = 0; i < anim.skeleton.joints.size(); ++i) {
                pose.joints[i] = {anim.skeleton.joints[i].bind_translation,
                                  anim.skeleton.joints[i].bind_rotation,
                                  anim.skeleton.joints[i].bind_scale};
            }
        }
        const std::vector<DualQuat> dqs =
            AnimationSampler::evaluate_dual_quats(anim.skeleton, pose);
        if (!skin_dual_quat(rest_positions, rest_normals, anim.weights, dqs,
                            out_positions, out_normals)) {
            return false;
        }
    } else {
        const std::vector<mat4> locals =
            clip ? AnimationSampler::local_matrices(
                       AnimationSampler::sample(anim.skeleton, *clip, time, clip->loop),
                       anim.skeleton)
                 : std::vector<mat4>(anim.skeleton.joints.size());
        std::vector<mat4> world(anim.skeleton.joints.size());
        for (std::size_t i = 0; i < world.size(); ++i) {
            world[i] = anim.skeleton.joints[i].parent >= 0
                           ? world[anim.skeleton.joints[i].parent] * locals[i] : locals[i];
        }
        std::vector<mat4> bone_matrices(anim.skeleton.joints.size());
        for (std::size_t i = 0; i < bone_matrices.size(); ++i) {
            bone_matrices[i] = world[i] * anim.skeleton.joints[i].bind_inverse;
        }
        if (!skin_linear(rest_positions, rest_normals, anim.weights, bone_matrices,
                         out_positions, out_normals)) {
            return false;
        }
    }

    MeshData result = anim.rest_mesh;
    result.bounds.reset();
    for (std::size_t i = 0; i < result.vertices.size(); ++i) {
        result.vertices[i].pos = out_positions[i];
        result.vertices[i].normal = out_normals[i];
        result.bounds.expand(result.vertices[i].pos);
    }
    out = std::move(result);
    return true;
}

}  // namespace octa::resource
