#include "resource/smd_loader.h"

#include "resource/animation.h"

#include <algorithm>
#include <sstream>

namespace octa::resource {

namespace {

std::string trim(const std::string &s)
{
    const std::size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    const std::size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

std::vector<std::string> split_ws(const std::string &s)
{
    std::vector<std::string> out;
    std::istringstream iss(s);
    std::string tok;
    while (iss >> tok) out.push_back(tok);
    return out;
}

bool parse_f32(const std::string &s, f32 &v)
{
    try {
        std::size_t end = 0;
        v = std::stof(s, &end);
        return end == s.size();
    } catch (...) {
        return false;
    }
}

bool parse_i32(const std::string &s, i32 &v)
{
    try {
        std::size_t end = 0;
        v = std::stoi(s, &end);
        return end == s.size();
    } catch (...) {
        return false;
    }
}

struct SmdFrame {
    f32 time = 0.0f;
    std::vector<JointPose> poses;
};

}  // namespace

bool load_smd(const std::vector<u8> &bytes, MeshData &out,
              std::vector<SkinWeight> &weights, Skeleton &skeleton,
              std::vector<AnimationClip> &clips)
{
    const std::string text(reinterpret_cast<const char *>(bytes.data()), bytes.size());
    std::istringstream iss(text);
    std::string line;
    bool got_version = false;
    std::vector<std::pair<std::string, i32>> node_defs;
    std::vector<SmdFrame> frames;
    std::string texture;
    struct SmdVertex {
        u32 id = 0;
        vec2 uv{};
        ObjVertex ov;
        SkinWeight weight{};
    };
    std::vector<SmdVertex> verts;
    std::vector<u32> tris;

    enum class Block { None, Nodes, Skeleton, Triangles, Vertices };
    Block block = Block::None;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto slash = line.find("//");
        if (slash != std::string::npos) line = line.substr(0, slash);
        const std::string t = trim(line);
        if (t.empty()) continue;
        if (t == "nodes" || t == "skeleton" || t == "triangles" || t == "vertices") {
            block = t == "nodes" ? Block::Nodes
                    : t == "skeleton" ? Block::Skeleton
                    : t == "triangles" ? Block::Triangles : Block::Vertices;
            continue;
        }
        if (t == "end") {
            block = Block::None;
            continue;
        }
        if (block == Block::None) {
            if (t.rfind("version", 0) == 0) {
                auto tok = split_ws(t);
                i32 v = 0;
                if (tok.size() < 2 || !parse_i32(tok[1], v) || v != 1) return false;
                got_version = true;
            }
            continue;
        }
        if (block == Block::Nodes) {
            const std::size_t a = t.find('"');
            const std::size_t b = a == std::string::npos ? std::string::npos
                                                         : t.find('"', a + 1);
            if (b == std::string::npos) return false;
            i32 id = 0, parent = -1;
            if (!parse_i32(trim(t.substr(0, a)), id) ||
                !parse_i32(trim(t.substr(b + 1)), parent)) {
                return false;
            }
            if (id < 0 || static_cast<std::size_t>(id) != node_defs.size()) return false;
            node_defs.push_back({t.substr(a + 1, b - a - 1), parent});
            continue;
        }
        if (block == Block::Skeleton) {
            auto tok = split_ws(t);
            if (tok[0] == "time") {
                f32 time = 0;
                if (tok.size() < 2 || !parse_f32(tok[1], time)) return false;
                SmdFrame f;
                f.time = time;
                frames.push_back(f);
                continue;
            }
            if (frames.empty()) return false;
            i32 id = 0;
            f32 vals[6];
            if (tok.size() < 7 || !parse_i32(tok[0], id) || id < 0) return false;
            for (int k = 0; k < 6; ++k) {
                if (!parse_f32(tok[1 + k], vals[k])) return false;
            }
            JointPose p;
            p.translation = {vals[0], vals[1], vals[2]};
            p.rotation = Quat::from_euler_deg({vals[3] * 180.0f / kPi,
                                               vals[4] * 180.0f / kPi,
                                               vals[5] * 180.0f / kPi});
            frames.back().poses.push_back(p);
            continue;
        }
        if (block == Block::Triangles) {
            auto tok = split_ws(t);
            if (texture.empty()) {
                texture = t;
                continue;
            }
            if (tok.size() == 1) {
                i32 tri_id = 0;
                if (!parse_i32(tok[0], tri_id)) return false;
                continue;
            }
            if (tok.size() < 10) return false;
            SmdVertex v;
            i32 vid = 0;
            if (!parse_i32(tok[0], vid) || vid < 0 ||
                !parse_f32(tok[1], v.uv.x) || !parse_f32(tok[2], v.uv.y)) {
                return false;
            }
            v.id = static_cast<u32>(vid);
            f32 xyz[3], nxyz[3];
            for (int k = 0; k < 3; ++k) {
                if (!parse_f32(tok[3 + k], xyz[k]) ||
                    !parse_f32(tok[6 + k], nxyz[k])) {
                    return false;
                }
            }
            v.ov.pos = {xyz[0], xyz[1], xyz[2]};
            v.ov.normal = {nxyz[0], nxyz[1], nxyz[2]};
            if (tok.size() >= 12) {
                i32 wc = 0;
                if (!parse_i32(tok[9], wc) || wc < 1 || wc > 4 ||
                    tok.size() < static_cast<std::size_t>(10 + wc * 2)) {
                    return false;
                }
                for (int k = 0; k < wc; ++k) {
                    i32 b = 0;
                    f32 w = 0;
                    if (!parse_i32(tok[10 + k * 2], b) ||
                        !parse_f32(tok[11 + k * 2], w)) {
                        return false;
                    }
                    v.weight.joint[k] = static_cast<u32>(std::max(b, 0));
                    v.weight.weight[k] = std::max(w, 0.0f);
                }
            } else if (tok.size() == 10) {
                i32 bone = 0;
                if (!parse_i32(tok[9], bone)) return false;
                v.weight.joint[0] = static_cast<u32>(std::max(bone, 0));
                v.weight.weight[0] = 1.0f;
            } else {
                return false;
            }
            verts.push_back(v);
            tris.push_back(static_cast<u32>(verts.size() - 1));
            continue;
        }
        if (block == Block::Vertices) {
            if (texture.empty()) {
                texture = t;
                continue;
            }
            auto tok = split_ws(t);
            if (tok.size() < 10) return false;
            SmdVertex v;
            i32 vid = 0;
            if (!parse_i32(tok[0], vid) || vid < 0 ||
                !parse_f32(tok[1], v.uv.x) || !parse_f32(tok[2], v.uv.y)) {
                return false;
            }
            v.id = static_cast<u32>(vid);
            f32 xyz[3], nxyz[3];
            for (int k = 0; k < 3; ++k) {
                if (!parse_f32(tok[3 + k], xyz[k]) ||
                    !parse_f32(tok[6 + k], nxyz[k])) {
                    return false;
                }
            }
            v.ov.pos = {xyz[0], xyz[1], xyz[2]};
            v.ov.normal = {nxyz[0], nxyz[1], nxyz[2]};
            verts.push_back(v);
        }
    }
    if (!got_version || node_defs.empty() || verts.empty() || tris.size() < 3 ||
        tris.size() % 3 != 0) {
        return false;
    }
    for (const SmdFrame &f : frames) {
        if (f.poses.size() != node_defs.size()) return false;
    }

    skeleton = Skeleton{};
    skeleton.joints.resize(node_defs.size());
    for (std::size_t i = 0; i < node_defs.size(); ++i) {
        skeleton.joints[i].name = node_defs[i].first;
        skeleton.joints[i].parent = node_defs[i].second;
    }
    skeleton.rebuild_index();
    std::vector<mat4> bind_world(node_defs.size());
    for (std::size_t i = 0; i < node_defs.size(); ++i) {
        const JointPose &p = frames.empty() ? JointPose{} : frames.front().poses[i];
        skeleton.joints[i].bind_translation = p.translation;
        skeleton.joints[i].bind_rotation = p.rotation;
        skeleton.joints[i].bind_scale = p.scale;
        const mat4 local = p.matrix();
        bind_world[i] = skeleton.joints[i].parent >= 0
                            ? bind_world[skeleton.joints[i].parent] * local : local;
        skeleton.joints[i].bind_inverse = bind_world[i].invert();
    }

    out = MeshData{};
    weights.clear();
    for (u32 idx : tris) {
        const SmdVertex &v = verts[idx];
        SkinWeight sw = v.weight;
        f32 sum = sw.weight[0] + sw.weight[1] + sw.weight[2] + sw.weight[3];
        if (sum <= 1e-8f) {
            // SMD 常见约定：无显式权重时按顶点号刚性绑定同名骨骼
            sw.joint[0] = v.id < node_defs.size() ? v.id : 0;
            sw.weight[0] = 1.0f;
            sw.weight[1] = sw.weight[2] = sw.weight[3] = 0.0f;
        }
        out.indices.push_back(static_cast<u32>(out.vertices.size()));
        out.vertices.push_back(v.ov);
        out.bounds.expand(v.ov.pos);
        weights.push_back(sw);
    }
    VSlot slot;
    slot.name = texture.empty() ? "smd" : texture;
    slot.pipeline = "textured";
    out.vslots.push_back(slot);
    out.submeshes.push_back({slot.name, 0, static_cast<u32>(out.indices.size())});

    clips.clear();
    if (!frames.empty()) {
        AnimationClip clip;
        clip.name = "smd_anim";
        clip.fps = frames.size() > 1 ? 1.0f / std::max(frames[1].time - frames[0].time, 1e-4f)
                                     : 24.0f;
        clip.duration = frames.back().time - frames.front().time;
        clip.loop = false;
        clip.tracks.assign(node_defs.size(), AnimTrack{});
        for (const SmdFrame &f : frames) {
            const f32 t = f.time - frames.front().time;
            for (std::size_t j = 0; j < node_defs.size(); ++j) {
                clip.tracks[j].translations.push_back({t, f.poses[j].translation});
                clip.tracks[j].rotations.push_back({t, f.poses[j].rotation});
            }
        }
        clips.push_back(clip);
    }
    return true;
}

}  // namespace octa::resource
