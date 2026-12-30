#include "resource/obj_loader.h"
#include "resource/vfs.h"
#include "core/log.h"

#include <cctype>
#include <cstdlib>
#include <map>
#include <sstream>
#include <tuple>

namespace octa::resource {

namespace {

struct FaceCorner {
    i32 vi = 0, ti = 0, ni = 0;
};

bool parse_corner(const std::string &token, i32 v_count, i32 vt_count, i32 vn_count,
                  FaceCorner &out)
{
    int parts[3] = {0, 0, 0};
    int idx = 0;
    std::size_t start = 0;
    for (std::size_t i = 0; i <= token.size(); ++i) {
        if (i == token.size() || token[i] == '/') {
            if (i > start) {
                const std::string s = token.substr(start, i - start);
                char *end = nullptr;
                const long v = std::strtol(s.c_str(), &end, 10);
                if (!end || *end != '\0') return false;
                parts[idx] = static_cast<int>(v);
            }
            ++idx;
            start = i + 1;
            if (idx > 3) return false;
        }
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
    return has_v && out.vi >= 0 && (!has_vt || out.ti >= 0) && (!has_vn || out.ni >= 0);
}

}  // namespace

bool load_obj(const std::vector<u8> &bytes, MeshData &out)
{
    out = MeshData{};
    std::vector<vec3> vp;
    std::vector<vec2> vt;
    std::vector<vec3> vn;
    std::map<std::tuple<i32, i32, i32>, u32> vertex_cache;
    std::map<std::string, u32> slot_lookup;
    std::vector<std::vector<u32>> slot_indices;
    std::string current_slot = "default";

    auto get_slot = [&](const std::string &name) -> u32 {
        auto it = slot_lookup.find(name);
        if (it != slot_lookup.end()) return it->second;
        const u32 idx = static_cast<u32>(out.vslots.size());
        VSlot s;
        s.name = name;
        out.vslots.push_back(std::move(s));
        slot_indices.emplace_back();
        slot_lookup[name] = idx;
        return idx;
    };
    std::istringstream in(std::string(reinterpret_cast<const char *>(bytes.data()), bytes.size()));
    std::string line;
    u32 line_no = 0;
    while (std::getline(in, line)) {
        ++line_no;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::istringstream ls(line);
        std::string key;
        ls >> key;
        if (key.empty() || key[0] == '#') continue;
        if (key == "v") {
            vec3 p;
            if (!(ls >> p.x >> p.y >> p.z)) {
                log(LogLevel::Error, "obj: bad 'v' at line %u", line_no);
                return false;
            }
            vp.push_back(p);
        } else if (key == "vt") {
            vec2 uv;
            if (!(ls >> uv.x >> uv.y)) {
                log(LogLevel::Error, "obj: bad 'vt' at line %u", line_no);
                return false;
            }
            vt.push_back(uv);
        } else if (key == "vn") {
            vec3 n;
            if (!(ls >> n.x >> n.y >> n.z)) {
                log(LogLevel::Error, "obj: bad 'vn' at line %u", line_no);
                return false;
            }
            vn.push_back(n.normalized());
        } else if (key == "o" || key == "g") {
            std::string name;
            ls >> name;
            if (!name.empty()) current_slot = name;
        } else if (key == "usemtl") {
            std::string name;
            std::getline(ls >> std::ws, name);
            if (!name.empty()) {
                while (!name.empty() && std::isspace(static_cast<unsigned char>(name.back())))
                    name.pop_back();
                current_slot = name;
            }
        } else if (key == "f") {
            std::vector<FaceCorner> face;
            std::string tok;
            while (ls >> tok) {
                FaceCorner c;
                if (!parse_corner(tok, static_cast<i32>(vp.size()),
                                  static_cast<i32>(vt.size()), static_cast<i32>(vn.size()), c)) {
                    log(LogLevel::Error, "obj: bad face corner '%s' at line %u", tok.c_str(),
                        line_no);
                    return false;
                }
                face.push_back(c);
            }
            if (face.size() < 3) {
                log(LogLevel::Error, "obj: face with < 3 corners at line %u", line_no);
                return false;
            }
            bool any_normal = false;
            for (const auto &c : face) if (c.ni >= 0) any_normal = true;
            if (!any_normal) {
                const vec3 a = vp[face[0].vi], b = vp[face[1].vi], c = vp[face[2].vi];
                vec3 n = (b - a).cross(c - a).normalized();
                if (n.length() < 0.5f) n = {0.0f, 1.0f, 0.0f};
                vn.push_back(n);
                for (auto &corner : face) corner.ni = static_cast<i32>(vn.size() - 1);
            } else {
                for (auto &corner : face) {
                    if (corner.ni < 0) {
                        const vec3 a = vp[face[0].vi], b = vp[face[1].vi], c = vp[face[2].vi];
                        vec3 n = (b - a).cross(c - a).normalized();
                        if (n.length() < 0.5f) n = {0.0f, 1.0f, 0.0f};
                        vn.push_back(n);
                        corner.ni = static_cast<i32>(vn.size() - 1);
                    }
                }
            }
            auto emit_vertex = [&](const FaceCorner &c) -> u32 {
                const auto key3 = std::make_tuple(c.vi, c.ti, c.ni);
                auto it = vertex_cache.find(key3);
                if (it != vertex_cache.end()) return it->second;
                ObjVertex v;
                v.pos = vp[c.vi];
                v.normal = vn[c.ni];
                v.uv = c.ti >= 0 ? vt[c.ti] : vec2{0.0f, 0.0f};
                const u32 idx = static_cast<u32>(out.vertices.size());
                out.vertices.push_back(v);
                out.bounds.expand(v.pos);
                vertex_cache[key3] = idx;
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
