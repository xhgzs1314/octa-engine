#include "resource/md5_loader.h"

#include "resource/animation.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <sstream>

namespace octa::resource {

namespace {

template <typename T>
bool parse_key_value(const std::string &line, const char *key, T &out)
{
    if (line.rfind(key, 0) != 0) return false;
    std::istringstream iss(line.substr(std::strlen(key)));
    return static_cast<bool>(iss >> out);
}

std::string as_text(const std::vector<u8> &bytes)
{
    return std::string(reinterpret_cast<const char *>(bytes.data()), bytes.size());
}

std::vector<std::string> split_lines(const std::string &text)
{
    std::vector<std::string> lines;
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        auto slash = line.find("//");
        if (slash != std::string::npos) line = line.substr(0, slash);
        lines.push_back(line);
    }
    return lines;
}

std::string trim(const std::string &s)
{
    const std::size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    const std::size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

bool parse_paren_floats(const std::string &line, int expected, f32 *out)
{
    int found = 0;
    std::size_t pos = 0;
    while (found < expected) {
        const std::size_t a = line.find('(', pos);
        if (a == std::string::npos) break;
        const std::size_t b = line.find(')', a + 1);
        if (b == std::string::npos) break;
        std::istringstream iss(line.substr(a + 1, b - a - 1));
        int count = 0;
        f32 v = 0;
        while (iss >> v && count < expected - found) out[found + count++] = v;
        if (count == 0) return false;
        found += count;
        pos = b + 1;
    }
    return found == expected;
}

bool parse_joint_line(const std::string &line, Joint &j, vec3 &pos, Quat &rot)
{
    const std::size_t a = line.find('"');
    const std::size_t b = a == std::string::npos ? std::string::npos : line.find('"', a + 1);
    if (b == std::string::npos) return false;
    j.name = line.substr(a + 1, b - a - 1);
    std::istringstream iss(line.substr(b + 1));
    if (!(iss >> j.parent)) return false;
    f32 vals[7];
    if (parse_paren_floats(line, 7, vals)) {
        pos = {vals[0], vals[1], vals[2]};
        rot = Quat{vals[3], vals[4], vals[5], vals[6]}.normalize();
        return true;
    }
    // 标准 MD5：joint 旋转仅存 xyz，w 由单位四元数推导
    if (parse_paren_floats(line, 6, vals)) {
        const f32 sq = vals[3] * vals[3] + vals[4] * vals[4] + vals[5] * vals[5];
        const f32 w = sq < 1.0f ? std::sqrt(1.0f - sq) : 0.0f;
        pos = {vals[0], vals[1], vals[2]};
        rot = Quat{vals[3], vals[4], vals[5], w}.normalize();
        return true;
    }
    return false;
}

std::vector<mat4> compute_bind_world(const Skeleton &skeleton, const std::vector<vec3> &pos,
                                     const std::vector<Quat> &rot)
{
    std::vector<mat4> world(skeleton.joints.size());
    for (std::size_t i = 0; i < skeleton.joints.size(); ++i) {
        const mat4 local = mat4::translate(pos[i]) * rot[i].to_mat4();
        world[i] = skeleton.joints[i].parent >= 0 ? world[skeleton.joints[i].parent] * local
                                                   : local;
    }
    return world;
}

Quat quat_from_xyz(f32 x, f32 y, f32 z)
{
    const f32 sq = x * x + y * y + z * z;
    const f32 w = sq < 1.0f ? std::sqrt(1.0f - sq) : 0.0f;
    return Quat{x, y, z, w}.normalize();
}

bool parse_md5_mesh_block(const std::vector<std::string> &lines, std::size_t start,
                          std::size_t end, MeshData &out, std::vector<SkinWeight> &weights,
                          Skeleton &skeleton)
{
    std::vector<vec3> bind_pos;
    std::vector<Quat> bind_rot;
    u32 num_joints = 0, num_meshes = 0;
    std::size_t i = start;
    for (; i < end; ++i) {
        const std::string line = trim(lines[i]);
        if (parse_key_value(line, "numJoints", num_joints)) {
        } else if (parse_key_value(line, "numMeshes", num_meshes)) {
        } else if (line == "joints {") {
            ++i;
            for (; i < end && trim(lines[i]) != "}"; ++i) {
                Joint j;
                vec3 p;
                Quat r;
                if (!parse_joint_line(lines[i], j, p, r)) return false;
                skeleton.joints.push_back(j);
                bind_pos.push_back(p);
                bind_rot.push_back(r);
            }
            if (i >= end) return false;
        } else if (line == "mesh {") {
            struct Md5Vert {
                vec2 uv;
                u32 first_weight = 0, weight_count = 0;
            };
            struct Md5Weight {
                u32 joint = 0;
                f32 bias = 0;
                vec3 pos{};
            };
            std::string shader;
            std::vector<Md5Vert> md5_verts;
            std::vector<Md5Weight> md5_weights;
            std::vector<u32> tris;
            ++i;
            for (; i < end && trim(lines[i]) != "}"; ++i) {
                const std::string ml = trim(lines[i]);
                if (ml.rfind("shader", 0) == 0) {
                    const std::size_t a = ml.find('"');
                    const std::size_t b = a == std::string::npos ? std::string::npos
                                                                 : ml.find('"', a + 1);
                    if (b == std::string::npos) return false;
                    shader = ml.substr(a + 1, b - a - 1);
                } else if (ml.rfind("vert ", 0) == 0) {
                    f32 uv[2];
                    if (!parse_paren_floats(ml, 2, uv)) return false;
                    const std::size_t close = ml.rfind(')');
                    if (close == std::string::npos) return false;
                    std::istringstream tail(ml.substr(close + 1));
                    Md5Vert v;
                    if (!(tail >> v.first_weight >> v.weight_count)) return false;
                    v.uv = {uv[0], uv[1]};
                    md5_verts.push_back(v);
                } else if (ml.rfind("tri ", 0) == 0) {
                    std::istringstream iss(ml);
                    std::string kw;
                    u32 idx = 0, a = 0, b = 0, c = 0;
                    if (!(iss >> kw >> idx >> a >> b >> c)) return false;
                    tris.push_back(a);
                    tris.push_back(b);
                    tris.push_back(c);
                } else if (ml.rfind("weight ", 0) == 0) {
                    std::istringstream iss(ml);
                    std::string kw;
                    u32 idx = 0, joint = 0;
                    f32 bias = 0, p[3];
                    if (!(iss >> kw >> idx >> joint >> bias) ||
                        !parse_paren_floats(ml, 3, p)) {
                        return false;
                    }
                    md5_weights.push_back({joint, bias, {p[0], p[1], p[2]}});
                }
            }
            if (i >= end || md5_verts.empty() || tris.empty() || md5_weights.empty()) {
                return false;
            }
            const u32 idx_start = static_cast<u32>(out.indices.size());
            for (u32 ti = 0; ti < tris.size(); ti += 3) {
                vec3 tri_pos[3];
                for (int k = 0; k < 3; ++k) {
                    const Md5Vert &v = md5_verts[tris[ti + k]];
                    if (v.first_weight + v.weight_count > md5_weights.size()) return false;
                    vec3 sum{};
                    SkinWeight sw{};
                    f32 wsum = 0.0f;
                    for (u32 k2 = 0; k2 < v.weight_count && k2 < 4; ++k2) {
                        const Md5Weight &mw = md5_weights[v.first_weight + k2];
                        if (mw.joint >= skeleton.joints.size()) return false;
                        const vec3 local = skeleton.joints[mw.joint].bind_inverse.transform_point(
                            mw.pos);
                        sum = sum + local * mw.bias;
                        sw.joint[k2] = mw.joint;
                        sw.weight[k2] = mw.bias;
                        wsum += mw.bias;
                    }
                    if (wsum <= 1e-8f) return false;
                    for (u32 k2 = 0; k2 < 4; ++k2) sw.weight[k2] /= wsum;
                    tri_pos[k] = sum;
                    ObjVertex ov;
                    ov.pos = sum;
                    ov.uv = v.uv;
                    weights.push_back(sw);
                    out.indices.push_back(static_cast<u32>(out.vertices.size()));
                    out.vertices.push_back(ov);
                    out.bounds.expand(sum);
                }
                const vec3 n = (tri_pos[1] - tri_pos[0]).cross(tri_pos[2] - tri_pos[0]).normalized();
                for (int k = 0; k < 3; ++k) {
                    out.vertices[out.vertices.size() - 3 + k].normal = n;
                }
            }
            VSlot slot;
            slot.name = shader.empty() ? "md5" : shader;
            slot.pipeline = "textured";
            out.vslots.push_back(slot);
            out.submeshes.push_back(
                {slot.name, idx_start, static_cast<u32>(out.indices.size()) - idx_start});
        }
    }
    if (num_joints == 0 || skeleton.joints.size() != num_joints ||
        skeleton.joints.size() != bind_pos.size() || out.vertices.empty()) {
        return false;
    }
    skeleton.rebuild_index();
    const std::vector<mat4> bind_world = compute_bind_world(skeleton, bind_pos, bind_rot);
    for (std::size_t j = 0; j < skeleton.joints.size(); ++j) {
        skeleton.joints[j].bind_translation = bind_pos[j];
        skeleton.joints[j].bind_rotation = bind_rot[j];
        skeleton.joints[j].bind_scale = {1.0f, 1.0f, 1.0f};
        skeleton.joints[j].bind_inverse = bind_world[j].invert();
    }
    (void)num_meshes;
    return true;
}

bool parse_md5_anim_block(const std::vector<std::string> &lines, std::size_t start,
                          std::size_t end, const Skeleton &skeleton, AnimationClip &clip)
{
    u32 num_frames = 0, num_joints = 0, num_components = 0;
    f32 frame_rate = 24.0f;
    struct Hierarchy {
        std::string name;
        i32 parent = -1;
        u32 flags = 0;
        u32 start = 0;
    };
    std::vector<Hierarchy> hier;
    std::vector<vec3> base_t;
    std::vector<Quat> base_r;
    std::vector<std::vector<f32>> frames;

    std::size_t i = start;
    for (; i < end; ++i) {
        const std::string line = trim(lines[i]);
        if (parse_key_value(line, "numFrames", num_frames)) {
        } else if (parse_key_value(line, "numJoints", num_joints)) {
        } else if (parse_key_value(line, "frameRate", frame_rate)) {
        } else if (parse_key_value(line, "numAnimatedComponents", num_components)) {
        } else if (line == "hierarchy {") {
            ++i;
            for (; i < end && trim(lines[i]) != "}"; ++i) {
                const std::string hl = trim(lines[i]);
                const std::size_t a = hl.find('"');
                const std::size_t b = a == std::string::npos ? std::string::npos
                                                             : hl.find('"', a + 1);
                if (b == std::string::npos) return false;
                Hierarchy h;
                h.name = hl.substr(a + 1, b - a - 1);
                std::istringstream iss(hl.substr(b + 1));
                if (!(iss >> h.parent >> h.flags >> h.start)) return false;
                hier.push_back(h);
            }
        } else if (line == "baseframe {") {
            ++i;
            for (; i < end && trim(lines[i]) != "}"; ++i) {
                f32 vals[7];
                base_t.push_back({0.0f, 0.0f, 0.0f});
                if (parse_paren_floats(lines[i], 7, vals)) {
                    base_r.push_back({vals[3], vals[4], vals[5], vals[6]});
                } else if (parse_paren_floats(lines[i], 6, vals)) {
                    const f32 sq = vals[3] * vals[3] + vals[4] * vals[4] + vals[5] * vals[5];
                    base_r.push_back({vals[3], vals[4], vals[5],
                                      sq < 1.0f ? std::sqrt(1.0f - sq) : 0.0f});
                } else {
                    return false;
                }
                base_t.back() = {vals[0], vals[1], vals[2]};
            }
        } else if (line.rfind("frame ", 0) == 0) {
            if (i + 1 < end && trim(lines[i + 1]) == "{") ++i;
            std::vector<f32> comps;
            for (; i < end && trim(lines[i]) != "}"; ++i) {
                std::istringstream iss(trim(lines[i]));
                f32 v = 0;
                while (iss >> v) comps.push_back(v);
            }
            frames.push_back(comps);
        }
    }
    if (num_frames == 0 || num_joints != skeleton.joints.size() ||
        hier.size() != num_joints || base_t.size() != num_joints ||
        frames.size() != num_frames) {
        return false;
    }
    clip.name = "md5_anim";
    clip.duration = (num_frames - 1) / std::max(frame_rate, 1.0f);
    clip.fps = frame_rate;
    clip.loop = false;
    clip.tracks.assign(num_joints, AnimTrack{});
    for (u32 fi = 0; fi < num_frames; ++fi) {
        const std::vector<f32> &comps = frames[fi];
        const f32 t = fi / std::max(frame_rate, 1.0f);
        for (u32 j = 0; j < num_joints; ++j) {
            const Hierarchy &h = hier[j];
            u32 bits = h.flags & 0x3Fu;
            u32 needed = 0;
            while (bits) { needed += bits & 1u; bits >>= 1; }
            if (h.start + needed > comps.size()) return false;
            vec3 tr = base_t[j];
            Quat rot = base_r[j];
            u32 c = h.start;
            if (h.flags & 1u) tr.x = comps[c++];
            if (h.flags & 2u) tr.y = comps[c++];
            if (h.flags & 4u) tr.z = comps[c++];
            f32 qx = 0, qy = 0, qz = 0;
            bool has_q = false;
            if (h.flags & 8u) { qx = comps[c++]; has_q = true; }
            if (h.flags & 16u) { qy = comps[c++]; has_q = true; }
            if (h.flags & 32u) { qz = comps[c++]; has_q = true; }
            if (has_q) rot = quat_from_xyz(qx, qy, qz);
            clip.tracks[j].translations.push_back({t, tr});
            clip.tracks[j].rotations.push_back({t, rot.normalize()});
        }
    }
    return true;
}

}  // namespace

bool load_md5_mesh(const std::vector<u8> &bytes, MeshData &out,
                   std::vector<SkinWeight> &weights, Skeleton &skeleton)
{
    const auto lines = split_lines(as_text(bytes));
    skeleton = Skeleton{};
    out = MeshData{};
    weights.clear();
    return parse_md5_mesh_block(lines, 0, lines.size(), out, weights, skeleton);
}

bool load_md5_anim(const std::vector<u8> &bytes, const Skeleton &skeleton, AnimationClip &clip)
{
    const auto lines = split_lines(as_text(bytes));
    return parse_md5_anim_block(lines, 0, lines.size(), skeleton, clip);
}

bool load_md5(const std::vector<u8> &bytes, MeshData &out,
              std::vector<SkinWeight> &weights, Skeleton &skeleton,
              std::vector<AnimationClip> &clips)
{
    const auto lines = split_lines(as_text(bytes));
    std::vector<std::size_t> starts;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (trim(lines[i]).rfind("MD5Version", 0) == 0) starts.push_back(i);
    }
    if (starts.empty()) return false;
    starts.push_back(lines.size());
    skeleton = Skeleton{};
    out = MeshData{};
    weights.clear();
    clips.clear();
    bool got_mesh = false;
    for (std::size_t s = 0; s + 1 < starts.size(); ++s) {
        const std::size_t a = starts[s], b = starts[s + 1];
        bool is_anim = false;
        for (std::size_t i = a; i < b; ++i) {
            if (trim(lines[i]) == "hierarchy {") { is_anim = true; break; }
        }
        if (is_anim) {
            if (!got_mesh) return false;
            AnimationClip clip;
            if (!parse_md5_anim_block(lines, a, b, skeleton, clip)) return false;
            clips.push_back(clip);
        } else {
            if (!parse_md5_mesh_block(lines, a, b, out, weights, skeleton)) return false;
            got_mesh = true;
        }
    }
    return got_mesh;
}

}  // namespace octa::resource
