#include "world/cube_world.h"

#include "resource/obj_loader.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <tuple>
#include <unordered_map>

namespace octa::world {

namespace {

constexpr f32 kInf = 1e30f;

struct FaceDef {
    i32 dx, dy, dz;
    vec3 normal;
    std::array<vec3, 4> corners;  // 单位立方体 [0,1]^3，CCW
    std::array<vec2, 4> uvs;
};

const std::array<FaceDef, 6> &faces()
{
    static const std::array<FaceDef, 6> kFaces = {{
        {1, 0, 0, {1, 0, 0}, {{{1, 0, 0}, {1, 1, 0}, {1, 1, 1}, {1, 0, 1}}},
         {{{0, 0}, {0, 1}, {1, 1}, {1, 0}}}},
        {-1, 0, 0, {-1, 0, 0}, {{{0, 0, 1}, {0, 1, 1}, {0, 1, 0}, {0, 0, 0}}},
         {{{0, 0}, {0, 1}, {1, 1}, {1, 0}}}},
        {0, 1, 0, {0, 1, 0}, {{{0, 1, 1}, {1, 1, 1}, {1, 1, 0}, {0, 1, 0}}},
         {{{0, 0}, {1, 0}, {1, 1}, {0, 1}}}},
        {0, -1, 0, {0, -1, 0}, {{{0, 0, 0}, {1, 0, 0}, {1, 0, 1}, {0, 0, 1}}},
         {{{0, 0}, {1, 0}, {1, 1}, {0, 1}}}},
        {0, 0, 1, {0, 0, 1}, {{{0, 0, 1}, {1, 0, 1}, {1, 1, 1}, {0, 1, 1}}},
         {{{0, 0}, {1, 0}, {1, 1}, {0, 1}}}},
        {0, 0, -1, {0, 0, -1}, {{{1, 0, 0}, {0, 0, 0}, {0, 1, 0}, {1, 1, 0}}},
         {{{0, 0}, {1, 0}, {1, 1}, {0, 1}}}},
    }};
    return kFaces;
}

std::string vslot_for(CubeKind kind, u32 material)
{
    switch (kind) {
    case CubeKind::Water: return "cube_water";
    case CubeKind::Grass: return "cube_grass";
    case CubeKind::Sky: return "cube_sky";
    case CubeKind::Solid: return "cube_mat_" + std::to_string(material);
    default: return "cube_empty";
    }
}

}  // namespace

CubeWorld::CubeWorld(u32 size) : size_(size)
{
    if (valid()) nodes_.emplace(make_key(0, 0, 0, 0), CubeNode{});
}

u64 CubeWorld::make_key(u32 level, i32 x, i32 y, i32 z)
{
    const u64 lx = static_cast<u64>(x) & 0xFFFu;
    const u64 ly = static_cast<u64>(y) & 0xFFFu;
    const u64 lz = static_cast<u64>(z) & 0xFFFu;
    return (static_cast<u64>(level & 0xFu) << 36) | (lx << 24) | (ly << 12) | lz;
}

u32 CubeWorld::octant_of(i32 x, i32 y, i32 z, i32 step)
{
    return ((x & step) ? 1u : 0u) | ((y & step) ? 2u : 0u) |
           ((z & step) ? 4u : 0u);
}

bool CubeWorld::within(i32 x, i32 y, i32 z) const
{
    if (!valid()) return false;
    const i32 e = static_cast<i32>(extent());
    return x >= 0 && y >= 0 && z >= 0 && x < e && y < e && z < e;
}

CubeLeaf CubeWorld::find_leaf(i32 x, i32 y, i32 z) const
{
    CubeLeaf out;
    if (!valid() || !within(x, y, z)) return out;
    i32 ox = 0, oy = 0, oz = 0;
    for (u32 level = 0; level < size_; ++level) {
        auto it = nodes_.find(make_key(level, ox, oy, oz));
        if (it == nodes_.end()) return out;
        const i32 step = 1 << (size_ - level - 1);
        const u32 oct = octant_of(x, y, z, step);
        if ((it->second.children & (1u << oct)) == 0) {
            out = {level, ox, oy, oz, 1 << (size_ - level), it->second};
            return out;
        }
        if (x & step) ox += step;
        if (y & step) oy += step;
        if (z & step) oz += step;
    }
    auto it = nodes_.find(make_key(size_, ox, oy, oz));
    if (it != nodes_.end()) {
        out = {size_, ox, oy, oz, 1, it->second};
    }
    return out;
}

bool CubeWorld::ensure_path(i32 x, i32 y, i32 z, CubeNode *&leaf_out)
{
    if (!valid() || !within(x, y, z)) return false;
    i32 ox = 0, oy = 0, oz = 0;
    nodes_.emplace(make_key(0, 0, 0, 0), CubeNode{});
    for (u32 level = 0; level < size_; ++level) {
        const i32 step = 1 << (size_ - level - 1);
        const u32 oct = octant_of(x, y, z, step);
        CubeNode &n = nodes_[make_key(level, ox, oy, oz)];
        n.children = static_cast<u8>(n.children | (1u << oct));
        if (x & step) ox += step;
        if (y & step) oy += step;
        if (z & step) oz += step;
        const u64 child_key = make_key(level + 1, ox, oy, oz);
        if (nodes_.find(child_key) == nodes_.end()) {
            CubeNode child;
            child.kind = n.kind;
            child.material = n.material;
            nodes_.emplace(child_key, child);
        }
    }
    leaf_out = &nodes_[make_key(size_, ox, oy, oz)];
    return true;
}

bool CubeWorld::set_cube(i32 x, i32 y, i32 z, CubeKind kind, u32 material)
{
    CubeNode *leaf = nullptr;
    if (!ensure_path(x, y, z, leaf)) return false;
    leaf->kind = kind;
    leaf->material = material;
    leaf->children = 0;
    return true;
}

bool CubeWorld::get_cube(i32 x, i32 y, i32 z, CubeNode &out) const
{
    const CubeLeaf leaf = find_leaf(x, y, z);
    if (!within(x, y, z)) return false;
    out = leaf.node;
    return true;
}

bool CubeWorld::set_node(u32 level, i32 x, i32 y, i32 z, const CubeNode &node)
{
    if (!valid() || level > size_) return false;
    const i32 mask = (1 << (size_ - level)) - 1;
    if ((x & mask) != 0 || (y & mask) != 0 || (z & mask) != 0) return false;
    nodes_[make_key(level, x, y, z)] = node;
    return true;
}

bool CubeWorld::subdivide(i32 x, i32 y, i32 z)
{
    CubeLeaf leaf = find_leaf(x, y, z);
    if (!valid() || !within(x, y, z) || leaf.level >= size_) return false;
    const u64 key = make_key(leaf.level, leaf.ox, leaf.oy, leaf.oz);
    auto it = nodes_.find(key);
    if (it == nodes_.end()) return false;
    const CubeNode parent = it->second;
    it->second.children = 0xFFu;
    const u32 child_level = leaf.level + 1;
    const i32 step = leaf.side / 2;
    for (u32 oct = 0; oct < 8; ++oct) {
        CubeNode child;
        child.kind = parent.kind;
        child.material = parent.material;
        const i32 cx = leaf.ox + ((oct & 1u) ? step : 0);
        const i32 cy = leaf.oy + ((oct & 2u) ? step : 0);
        const i32 cz = leaf.oz + ((oct & 4u) ? step : 0);
        nodes_[make_key(child_level, cx, cy, cz)] = child;
    }
    return true;
}

void CubeWorld::erase_descendants(u32 level, i32 x, i32 y, i32 z)
{
    if (!valid() || level >= size_) return;
    const i32 span = 1 << (size_ - level);
    for (auto it = nodes_.begin(); it != nodes_.end();) {
        const u64 k = it->first;
        const u32 lv = static_cast<u32>(k >> 36);
        if (lv <= level) {
            ++it;
            continue;
        }
        const i32 nx = static_cast<i32>((k >> 24) & 0xFFFu);
        const i32 ny = static_cast<i32>((k >> 12) & 0xFFFu);
        const i32 nz = static_cast<i32>(k & 0xFFFu);
        if (nx >= x && nx < x + span && ny >= y && ny < y + span &&
            nz >= z && nz < z + span) {
            it = nodes_.erase(it);
        } else {
            ++it;
        }
    }
}

bool CubeWorld::collapse(i32 x, i32 y, i32 z, CubeKind kind)
{
    CubeLeaf leaf = find_leaf(x, y, z);
    if (!valid() || !within(x, y, z) || leaf.level == 0) return false;
    const u32 parent_level = leaf.level - 1;
    const i32 parent_side = leaf.side * 2;
    const i32 px = leaf.ox & ~(parent_side - 1);
    const i32 py = leaf.oy & ~(parent_side - 1);
    const i32 pz = leaf.oz & ~(parent_side - 1);
    erase_descendants(parent_level, px, py, pz);
    CubeNode &parent = nodes_[make_key(parent_level, px, py, pz)];
    parent.children = 0;
    parent.kind = kind;
    return true;
}

void CubeWorld::clear(CubeKind kind, u32 material)
{
    nodes_.clear();
    if (valid()) {
        CubeNode root;
        root.kind = kind;
        root.material = material;
        nodes_.emplace(make_key(0, 0, 0, 0), root);
    }
}

void CubeWorld::collect_leaves(std::vector<CubeLeaf> &out) const
{
    out.clear();
    if (!valid()) return;
    for (const auto &kv : nodes_) {
        const u32 level = static_cast<u32>(kv.first >> 36);
        if (kv.second.children != 0 || kv.second.kind == CubeKind::Empty) continue;
        const i32 x = static_cast<i32>((kv.first >> 24) & 0xFFFu);
        const i32 y = static_cast<i32>((kv.first >> 12) & 0xFFFu);
        const i32 z = static_cast<i32>(kv.first & 0xFFFu);
        out.push_back({level, x, y, z, 1 << (size_ - level), kv.second});
    }
}

bool CubeWorld::raycast(const Ray &ray, f32 max_dist, CubeRayHit &out) const
{
    out = CubeRayHit{};
    if (!valid() || max_dist <= 0.0f) return false;
    const i32 e = static_cast<i32>(extent());
    const Aabb bounds{{0, 0, 0}, {static_cast<f32>(e), static_cast<f32>(e),
                                  static_cast<f32>(e)}};
    f32 t_enter = 0.0f;
    if (!ray_box_intersect(ray, bounds, 0.0f, max_dist, t_enter)) return false;
    const f32 t_offset = std::max(t_enter, 0.0f);
    f32 t = 0.0f;
    const vec3 start = ray.origin + ray.dir * t_offset;
    i32 ix = std::clamp(static_cast<i32>(std::floor(start.x)), 0, e - 1);
    i32 iy = std::clamp(static_cast<i32>(std::floor(start.y)), 0, e - 1);
    i32 iz = std::clamp(static_cast<i32>(std::floor(start.z)), 0, e - 1);
    const i32 sx = ray.dir.x > 0.0f ? 1 : (ray.dir.x < 0.0f ? -1 : 0);
    const i32 sy = ray.dir.y > 0.0f ? 1 : (ray.dir.y < 0.0f ? -1 : 0);
    const i32 sz = ray.dir.z > 0.0f ? 1 : (ray.dir.z < 0.0f ? -1 : 0);
    const f32 dx = std::fabs(ray.dir.x) > 1e-8f ? std::fabs(1.0f / ray.dir.x) : kInf;
    const f32 dy = std::fabs(ray.dir.y) > 1e-8f ? std::fabs(1.0f / ray.dir.y) : kInf;
    const f32 dz = std::fabs(ray.dir.z) > 1e-8f ? std::fabs(1.0f / ray.dir.z) : kInf;
    f32 tx = kInf, ty = kInf, tz = kInf;
    if (sx > 0) tx = ((ix + 1) - start.x) * dx;
    else if (sx < 0) tx = (start.x - ix) * dx;
    if (sy > 0) ty = ((iy + 1) - start.y) * dy;
    else if (sy < 0) ty = (start.y - iy) * dy;
    if (sz > 0) tz = ((iz + 1) - start.z) * dz;
    else if (sz < 0) tz = (start.z - iz) * dz;
    vec3 normal{};
    for (int step = 0; step <= e * 3; ++step) {
        CubeNode node;
        if (get_cube(ix, iy, iz, node) &&
            node.kind != CubeKind::Empty && node.kind != CubeKind::Sky) {
            out.x = ix;
            out.y = iy;
            out.z = iz;
            out.kind = node.kind;
            out.material = node.material;
            out.dist = t_offset + t;
            out.point = ray.origin + ray.dir * out.dist;
            out.normal = normal;
            return true;
        }
        const f32 limit = max_dist - t_offset;
        if (tx <= ty && tx <= tz) {
            if (tx > limit) break;
            t = tx;
            tx += dx;
            ix += sx;
            normal = {-static_cast<f32>(sx), 0, 0};
        } else if (ty <= tz) {
            if (ty > limit) break;
            t = ty;
            ty += dy;
            iy += sy;
            normal = {0, -static_cast<f32>(sy), 0};
        } else {
            if (tz > limit) break;
            t = tz;
            tz += dz;
            iz += sz;
            normal = {0, 0, -static_cast<f32>(sz)};
        }
        if (ix < 0 || iy < 0 || iz < 0 || ix >= e || iy >= e || iz >= e) break;
    }
    return false;
}

void CubeWorld::collect_faces(std::vector<CubeFace> &out, f32 cube_scale) const
{
    out.clear();
    if (!valid() || cube_scale <= 0.0f) return;
    std::vector<CubeLeaf> leaves;
    collect_leaves(leaves);
    std::sort(leaves.begin(), leaves.end(), [](const CubeLeaf &a, const CubeLeaf &b) {
        return std::tie(a.level, a.ox, a.oy, a.oz) <
               std::tie(b.level, b.ox, b.oy, b.oz);
    });
    const auto &face_defs = faces();
    for (const CubeLeaf &leaf : leaves) {
        const f32 s = static_cast<f32>(leaf.side) * cube_scale;
        const vec3 origin{static_cast<f32>(leaf.ox) * cube_scale,
                          static_cast<f32>(leaf.oy) * cube_scale,
                          static_cast<f32>(leaf.oz) * cube_scale};
        const std::string vslot = vslot_for(leaf.node.kind, leaf.node.material);
        auto push = [&](const std::array<vec3, 4> &p, const vec3 &normal,
                        const std::array<vec2, 4> &uv, bool reverse, int face_index = -1) {
            CubeFace f;
            f.vslot_name = vslot;
            f.kind = leaf.node.kind;
            f.material = leaf.node.material;
            f.ox = leaf.ox; f.oy = leaf.oy; f.oz = leaf.oz;
            f.side = leaf.side;
            f.corners = p;
            f.normal = normal;
            f.uv = uv;
            f.reverse = reverse;
            if (face_index >= 0 && face_index < 6 && leaf.node.face_has_uv[face_index]) {
                f.lm_id = leaf.node.face_lm_id[face_index];
                f.corner_uv = leaf.node.face_corner_uv[face_index];
                f.has_corner_uv = true;
            }
            out.push_back(std::move(f));
        };
        if (leaf.node.kind == CubeKind::Solid) {
            for (int fi = 0; fi < 6; ++fi) {
                const FaceDef &fd = face_defs[fi];
                const i32 nx = fd.dx > 0 ? leaf.ox + leaf.side
                             : (fd.dx < 0 ? leaf.ox - 1 : leaf.ox + leaf.side / 2);
                const i32 ny = fd.dy > 0 ? leaf.oy + leaf.side
                             : (fd.dy < 0 ? leaf.oy - 1 : leaf.oy + leaf.side / 2);
                const i32 nz = fd.dz > 0 ? leaf.oz + leaf.side
                             : (fd.dz < 0 ? leaf.oz - 1 : leaf.oz + leaf.side / 2);
                CubeNode nb;
                if (get_cube(nx, ny, nz, nb) && nb.kind == CubeKind::Solid) continue;
                std::array<vec3, 4> p;
                for (int k = 0; k < 4; ++k) p[k] = origin + fd.corners[k] * s;
                push(p, fd.normal, fd.uvs, false, fi);
            }
        } else if (leaf.node.kind == CubeKind::Water) {
            const FaceDef &fd = face_defs[2];
            std::array<vec3, 4> p;
            for (int k = 0; k < 4; ++k) {
                p[k] = origin + fd.corners[k] * s;
                p[k].y -= s * 0.1f;
            }
            push(p, fd.normal, fd.uvs, false, 2);
        } else if (leaf.node.kind == CubeKind::Grass) {
            const vec3 b0 = origin;
            const vec3 b1 = origin + vec3{s, 0, s};
            const vec3 t0 = origin + vec3{0, s, 0};
            const vec3 t1 = origin + vec3{s, s, s};
            push({b0, b1, t1, t0}, vec3{1, 0, -1}.normalized(),
                 {{{0, 0}, {1, 0}, {1, 1}, {0, 1}}}, false);
            const vec3 b2 = origin + vec3{0, 0, s};
            const vec3 b3 = origin + vec3{s, 0, 0};
            const vec3 t2 = origin + vec3{s, s, 0};
            const vec3 t3 = origin + vec3{0, s, s};
            push({b2, b3, t2, t3}, vec3{1, 0, 1}.normalized(),
                 {{{0, 0}, {1, 0}, {1, 1}, {0, 1}}}, false);
        } else if (leaf.node.kind == CubeKind::Sky) {
            for (const FaceDef &fd : face_defs) {
                std::array<vec3, 4> p;
                for (int k = 0; k < 4; ++k) p[k] = origin + fd.corners[k] * s;
                push(p, -fd.normal, fd.uvs, true);
            }
        }
    }
}

bool CubeWorld::build_mesh(resource::MeshData &out, f32 cube_scale) const
{
    out = resource::MeshData{};
    if (!valid() || cube_scale <= 0.0f) return false;
    std::vector<CubeFace> faces_list;
    collect_faces(faces_list, cube_scale);
    std::unordered_map<std::string, std::vector<u32>> groups;
    for (const CubeFace &f : faces_list) {
        std::vector<u32> &idx = groups[f.vslot_name];
        const u32 base = static_cast<u32>(out.vertices.size());
        for (int k = 0; k < 4; ++k) {
            resource::ObjVertex v;
            v.pos = f.corners[k];
            v.normal = f.normal;
            v.uv = f.uv[k];
            out.vertices.push_back(v);
            out.bounds.expand(v.pos);
        }
        if (f.reverse) {
            idx.push_back(base + 0); idx.push_back(base + 2); idx.push_back(base + 1);
            idx.push_back(base + 0); idx.push_back(base + 3); idx.push_back(base + 2);
        } else {
            idx.push_back(base + 0); idx.push_back(base + 1); idx.push_back(base + 2);
            idx.push_back(base + 0); idx.push_back(base + 2); idx.push_back(base + 3);
        }
    }
    if (out.vertices.empty()) return false;
    for (const auto &kv : groups) {
        if (kv.second.empty()) continue;
        resource::VSlot slot;
        slot.name = kv.first;
        slot.pipeline = kv.first == "cube_water" ? "water"
                      : kv.first == "cube_grass" ? "grass"
                      : kv.first == "cube_sky" ? "sky" : "textured";
        out.vslots.push_back(slot);
        out.submeshes.push_back({slot.name, static_cast<u32>(out.indices.size()),
                                 static_cast<u32>(kv.second.size())});
        out.indices.insert(out.indices.end(), kv.second.begin(), kv.second.end());
    }
    return true;
}

}  // namespace octa::world
