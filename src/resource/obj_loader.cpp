#include "resource/obj_loader.h"
#include "resource/vfs.h"
#include "core/log.h"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace octa::resource {

namespace {

struct FaceCorner {
    i32 vi = 0, ti = 0, ni = 0;
};

struct CornerKey {
    i32 vi = 0, ti = 0, ni = 0;
    bool operator==(const CornerKey &o) const
    {
        return vi == o.vi && ti == o.ti && ni == o.ni;
    }
};

struct CornerKeyHash {
    std::size_t operator()(const CornerKey &k) const
    {
        u64 h = static_cast<u64>(static_cast<u32>(k.vi));
        h = (h * 0x9E3779B97F4A7C15ull) ^ static_cast<u64>(static_cast<u32>(k.ti + 1));
        h = (h * 0x9E3779B97F4A7C15ull) ^ static_cast<u64>(static_cast<u32>(k.ni + 1));
        h ^= h >> 29;
        return static_cast<std::size_t>(h);
    }
};

inline const char *skip_ws(const char *p, const char *end)
{
    while (p < end && (*p == ' ' || *p == '\t')) ++p;
    return p;
}

bool parse_float_token(const char *&p, const char *end, f32 &out)
{
    p = skip_ws(p, end);
    if (p >= end) return false;
    const char *s = p;
    while (p < end && *p != ' ' && *p != '\t') ++p;
    const std::size_t len = static_cast<std::size_t>(p - s);
    if (len == 0 || len >= 64) return false;
    char buf[64];
    std::memcpy(buf, s, len);
    buf[len] = '\0';
    char *e = nullptr;
    const f32 v = std::strtof(buf, &e);
    if (!e || e != buf + len || !std::isfinite(v)) return false;
    out = v;
    return true;
}

bool parse_int_token(const char *s, const char *e, int &out)
{
    if (s >= e) {
        out = 0;
        return true;
    }
    const std::size_t len = static_cast<std::size_t>(e - s);
    if (len >= 24) return false;
    char buf[24];
    std::memcpy(buf, s, len);
    buf[len] = '\0';
    char *endp = nullptr;
    const long v = std::strtol(buf, &endp, 10);
    if (!endp || *endp != '\0') return false;
    out = static_cast<int>(v);
    return true;
}

bool parse_corner_range(const char *s, const char *e, i32 v_count, i32 vt_count,
                        i32 vn_count, FaceCorner &out)
{
    int parts[3] = {0, 0, 0};
    const char *starts[3] = {nullptr, nullptr, nullptr};
    const char *ends[3] = {nullptr, nullptr, nullptr};
    int idx = 0;
    const char *start = s;
    for (const char *p = s; p <= e; ++p) {
        if (p == e || *p == '/') {
            if (idx >= 3) return false;
            starts[idx] = start;
            ends[idx] = p;
            ++idx;
            start = p + 1;
        }
    }
    if (idx > 3) return false;
    for (int i = 0; i < idx; ++i) {
        if (!parse_int_token(starts[i], ends[i], parts[i])) return false;
    }
    auto resolve = [](int raw, i32 count, bool &present) -> i32 {
        if (raw == 0) {
            present = false;
            return 0;
        }
        present = true;
        const i32 base = raw > 0 ? raw - 1 : count + raw;
        return base >= 0 && base < count ? base : -1;
    };
    bool has_v = false, has_vt = false, has_vn = false;
    out.vi = resolve(parts[0], v_count, has_v);
    out.ti = resolve(parts[1], vt_count, has_vt);
    out.ni = resolve(parts[2], vn_count, has_vn);
    if (!has_vt) out.ti = -1;
    if (!has_vn) out.ni = -1;
    return has_v && out.vi >= 0 && (!has_vt || out.ti >= 0) && (!has_vn || out.ni >= 0);
}

u64 normal_cache_key(const vec3 &n)
{
    auto q = [](f32 v) -> u64 {
        i64 qv = static_cast<i64>(std::llround(static_cast<f64>(v) * 32767.0));
        return static_cast<u64>(static_cast<u16>(qv & 0xFFFF));
    };
    return q(n.x) | (q(n.y) << 16) | (q(n.z) << 32);
}

}  // namespace

bool load_obj(const std::vector<u8> &bytes, MeshData &out)
{
    out = MeshData{};
    if (bytes.empty()) {
        log(LogLevel::Error, "obj: no geometry loaded");
        return false;
    }
    const std::size_t est = bytes.size();
    std::vector<vec3> vp;
    std::vector<vec2> vt;
    std::vector<vec3> vn;
    vp.reserve(est / 28 + 16);
    vt.reserve(est / 36 + 16);
    vn.reserve(est / 36 + 16);
    out.vertices.reserve(est / 28 + 16);
    out.indices.reserve(est / 20 + 16);
    out.vslots.reserve(16);
    std::unordered_map<CornerKey, u32, CornerKeyHash> vertex_cache;
    vertex_cache.reserve(est / 24 + 16);
    std::unordered_map<std::string, u32> slot_lookup;
    std::vector<std::vector<u32>> slot_indices;
    std::unordered_map<u64, i32> generated_normal_cache;
    generated_normal_cache.reserve(256);
    std::string current_slot = "default";

    auto get_slot = [&](const std::string &name) -> u32 {
        auto it = slot_lookup.find(name);
        if (it != slot_lookup.end()) return it->second;
        const u32 idx = static_cast<u32>(out.vslots.size());
        VSlot s;
        s.name = name;
        out.vslots.push_back(std::move(s));
        slot_indices.emplace_back();
        slot_lookup.emplace(name, idx);
        return idx;
    };
    auto get_generated_normal = [&](const vec3 &n) -> i32 {
        const u64 key = normal_cache_key(n);
        auto it = generated_normal_cache.find(key);
        if (it != generated_normal_cache.end()) return it->second;
        const i32 index = static_cast<i32>(vn.size());
        vn.push_back(n);
        generated_normal_cache.emplace(key, index);
        return index;
    };

    const std::string text(reinterpret_cast<const char *>(bytes.data()), bytes.size());
    const char *base = text.data();
    const char *end_all = base + text.size();
    const char *p = base;
    u32 line_no = 0;
    std::vector<FaceCorner> face;
    face.reserve(8);

    while (p < end_all) {
        ++line_no;
        const char *line_end = p;
        while (line_end < end_all && *line_end != '\n') ++line_end;
        const char *next = line_end < end_all ? line_end + 1 : end_all;
        if (line_end > p && line_end[-1] == '\r') --line_end;
        const char *c = skip_ws(p, line_end);
        p = next;
        if (c >= line_end || *c == '#') continue;

        const char *key = c;
        while (c < line_end && *c != ' ' && *c != '\t') ++c;
        const std::size_t key_len = static_cast<std::size_t>(c - key);
        auto key_is = [&](const char *lit) -> bool {
            const std::size_t len = std::strlen(lit);
            return key_len == len && std::memcmp(key, lit, len) == 0;
        };
        const char *rest = c;

        if (key_is("v")) {
            vec3 pos;
            if (!parse_float_token(rest, line_end, pos.x) ||
                !parse_float_token(rest, line_end, pos.y) ||
                !parse_float_token(rest, line_end, pos.z)) {
                log(LogLevel::Error, "obj: bad 'v' at line %u", line_no);
                return false;
            }
            vp.push_back(pos);
        } else if (key_is("vt")) {
            vec2 uv;
            if (!parse_float_token(rest, line_end, uv.x) ||
                !parse_float_token(rest, line_end, uv.y)) {
                log(LogLevel::Error, "obj: bad 'vt' at line %u", line_no);
                return false;
            }
            vt.push_back(uv);
        } else if (key_is("vn")) {
            vec3 n;
            if (!parse_float_token(rest, line_end, n.x) ||
                !parse_float_token(rest, line_end, n.y) ||
                !parse_float_token(rest, line_end, n.z)) {
                log(LogLevel::Error, "obj: bad 'vn' at line %u", line_no);
                return false;
            }
            vn.push_back(n.normalized());
        } else if (key_is("o") || key_is("g")) {
            rest = skip_ws(rest, line_end);
            const char *name_end = rest;
            while (name_end < line_end && *name_end != ' ' && *name_end != '\t') ++name_end;
            if (name_end > rest) current_slot.assign(rest, name_end);
        } else if (key_is("usemtl")) {
            const char *name_begin = skip_ws(rest, line_end);
            const char *name_end = line_end;
            while (name_end > name_begin &&
                   (name_end[-1] == ' ' || name_end[-1] == '\t' || name_end[-1] == '\r')) {
                --name_end;
            }
            if (name_end > name_begin) current_slot.assign(name_begin, name_end);
        } else if (key_is("f")) {
            face.clear();
            while (true) {
                const char *tok = skip_ws(rest, line_end);
                if (tok >= line_end) break;
                const char *tok_end = tok;
                while (tok_end < line_end && *tok_end != ' ' && *tok_end != '\t') ++tok_end;
                FaceCorner fc;
                if (!parse_corner_range(tok, tok_end, static_cast<i32>(vp.size()),
                                        static_cast<i32>(vt.size()),
                                        static_cast<i32>(vn.size()), fc)) {
                    const std::string token(tok, tok_end);
                    log(LogLevel::Error, "obj: bad face corner '%s' at line %u",
                        token.c_str(), line_no);
                    return false;
                }
                face.push_back(fc);
                rest = tok_end;
            }
            if (face.size() < 3) {
                log(LogLevel::Error, "obj: face with < 3 corners at line %u", line_no);
                return false;
            }
            const vec3 a = vp[static_cast<std::size_t>(face[0].vi)];
            const vec3 b = vp[static_cast<std::size_t>(face[1].vi)];
            const vec3 c2 = vp[static_cast<std::size_t>(face[2].vi)];
            vec3 face_n = (b - a).cross(c2 - a).normalized();
            if (face_n.length() < 0.5f) face_n = {0.0f, 1.0f, 0.0f};
            bool any_normal = false;
            for (const auto &fc : face) {
                if (fc.ni >= 0) {
                    any_normal = true;
                    break;
                }
            }
            if (!any_normal) {
                const i32 ni_gen = get_generated_normal(face_n);
                for (auto &fc : face) fc.ni = ni_gen;
            } else {
                for (auto &fc : face) {
                    if (fc.ni < 0) fc.ni = get_generated_normal(face_n);
                }
            }
            auto emit_vertex = [&](const FaceCorner &fc) -> u32 {
                const CornerKey k{fc.vi, fc.ti, fc.ni};
                auto it = vertex_cache.find(k);
                if (it != vertex_cache.end()) return it->second;
                ObjVertex v;
                v.pos = vp[static_cast<std::size_t>(fc.vi)];
                v.normal = vn[static_cast<std::size_t>(fc.ni)];
                v.uv = fc.ti >= 0 ? vt[static_cast<std::size_t>(fc.ti)] : vec2{0.0f, 0.0f};
                const u32 idx = static_cast<u32>(out.vertices.size());
                out.vertices.push_back(v);
                out.bounds.expand(v.pos);
                vertex_cache.emplace(k, idx);
                return idx;
            };
            const u32 slot = get_slot(current_slot);
            for (std::size_t i = 1; i + 1 < face.size(); ++i) {
                slot_indices[slot].push_back(emit_vertex(face[0]));
                slot_indices[slot].push_back(emit_vertex(face[i]));
                slot_indices[slot].push_back(emit_vertex(face[i + 1]));
            }
        }
    }
    if (out.vertices.empty() || out.vslots.empty()) {
        log(LogLevel::Error, "obj: no geometry loaded");
        return false;
    }
    for (u32 s = 0; s < out.vslots.size(); ++s) {
        if (slot_indices[s].empty()) continue;
        Submesh sub;
        sub.vslot_name = out.vslots[s].name;
        sub.index_offset = static_cast<u32>(out.indices.size());
        sub.index_count = static_cast<u32>(slot_indices[s].size());
        out.indices.insert(out.indices.end(), slot_indices[s].begin(), slot_indices[s].end());
        out.submeshes.push_back(std::move(sub));
    }
    if (out.indices.empty()) {
        log(LogLevel::Error, "obj: no triangles generated");
        return false;
    }
    log(LogLevel::Info, "obj: loaded %zu vertices, %zu triangles, %zu vslots",
        out.vertices.size(), out.indices.size() / 3, out.submeshes.size());
    return true;
}

bool load_obj_file(const std::string &vfs_path, Vfs &vfs, MeshData &out)
{
    std::vector<u8> bytes;
    std::string resolved;
    if (!vfs.read_file(vfs_path, bytes, &resolved)) return false;
    return load_obj(bytes, out);
}

}  // namespace octa::resource
