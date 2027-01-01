#include "resource/bsp_loader.h"

#include "resource/binary_reader.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace octa::resource {

namespace {

// GoldSrc BSP v30 lump 表
enum BspLump {
    kLumpEntities = 0,
    kLumpPlanes = 1,
    kLumpTextures = 2,
    kLumpVertices = 3,
    kLumpTexInfo = 6,
    kLumpFaces = 7,
    kLumpEdges = 12,
    kLumpSurfEdges = 13,
};
constexpr u32 kBspLumpCount = 15;
constexpr i32 kBspVersion = 30;
constexpr u32 kMaxVertices = 1u << 21;
constexpr u32 kMaxFaces = 1u << 20;
constexpr u32 kMaxEdges = 1u << 21;
constexpr u32 kMaxTextures = 1u << 14;
constexpr u32 kMaxEntities = 4096;
constexpr u32 kMaxEntityProps = 96;
constexpr u32 kMaxTokenLength = 4096;
constexpr u32 kMaxTexDim = 1024;

struct Lump {
    i32 offset = 0;
    i32 length = 0;
};

std::string ascii_lower(const std::string &s)
{
    std::string out(s);
    for (char &c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

// miptex 名归一化为材质槽名：去动画帧前缀 "+0A"/"-0A" 与发光前缀 "~"，小写
std::string texture_slot_name(const std::string &raw)
{
    std::string s = raw;
    if (s.size() > 2 && (s[0] == '+' || s[0] == '-')) s = s.substr(2);
    else if (!s.empty() && s[0] == '~') s = s.substr(1);
    return ascii_lower(s);
}

bool parse_entities(const char *s, std::size_t n, std::vector<BspEntity> &out)
{
    std::size_t i = 0;
    while (i < n && out.size() < kMaxEntities) {
        while (i < n && s[i] != '{') ++i;
        if (i >= n) break;
        ++i;
        BspEntity e;
        std::string key;
        bool have_key = false;
        while (i < n) {
            while (i < n && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
            if (i >= n) break;
            if (s[i] == '}') {
                ++i;
                break;
            }
            if (s[i] == '{') break;
            std::string tok;
            if (s[i] == '"') {
                ++i;
                while (i < n && s[i] != '"') {
                    if (s[i] == '\\' && i + 1 < n &&
                        (s[i + 1] == '"' || s[i + 1] == '\\')) {
                        tok += s[i + 1];
                        i += 2;
                    } else {
                        tok += s[i++];
                    }
                    if (tok.size() > kMaxTokenLength) return false;
                }
                if (i < n) ++i;
            } else {
                while (i < n && !std::isspace(static_cast<unsigned char>(s[i])) &&
                       s[i] != '"' && s[i] != '}') {
                    tok += s[i++];
                    if (tok.size() > kMaxTokenLength) return false;
                }
            }
            if (!have_key) {
                key = tok;
                have_key = true;
            } else {
                if (e.props.size() >= kMaxEntityProps) return false;
                e.props.emplace_back(key, tok);
                have_key = false;
            }
        }
        if (e.props.empty()) continue;
        for (const auto &kv : e.props) {
            if (kv.first == "classname") {
                e.classname = kv.second;
                break;
            }
        }
        out.push_back(std::move(e));
    }
    return true;
}

struct MipTexInfo {
    std::string name;
    std::string slot;
    u32 width = 0;
    u32 height = 0;
    bool embedded = false;
    ImageData decoded;  // embedded 时解码后的 RGBA8（自底向上）
};

void decode_miptex(MipTexInfo &tex, const u8 *pixels, const u8 *palette)
{
    const u32 w = tex.width, h = tex.height;
    ImageData img;
    img.width = w;
    img.height = h;
    img.channels = 4;
    img.pitch = w * 4;
    img.data.resize(static_cast<std::size_t>(w) * h * 4);
    for (u32 y = 0; y < h; ++y) {
        const u32 src_y = h - 1 - y;  // miptex 自顶向下 → 规范化为自底向上
        const u8 *src = pixels + static_cast<std::size_t>(src_y) * w;
        u8 *dst = img.data.data() + static_cast<std::size_t>(y) * img.pitch;
        for (u32 x = 0; x < w; ++x) {
            const u8 idx = src[x];
            const u8 *pal = palette + static_cast<std::size_t>(idx) * 3;
            dst[x * 4 + 0] = pal[0];
            dst[x * 4 + 1] = pal[1];
            dst[x * 4 + 2] = pal[2];
            dst[x * 4 + 3] = idx == 255 ? 0 : 255;
        }
    }
    tex.decoded = std::move(img);
}

u32 le32(const u8 *p)
{
    return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
           (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
}

}  // namespace

const std::string *BspEntity::find(const char *key) const
{
    for (const auto &kv : props) {
        if (kv.first == key) return &kv.second;
    }
    return nullptr;
}

bool BspEntity::find_float(const char *key, f32 &out) const
{
    const std::string *v = find(key);
    if (!v || v->empty()) return false;
    char *end = nullptr;
    const f32 val = std::strtof(v->c_str(), &end);
    if (end == v->c_str()) return false;
    out = val;
    return true;
}

bool BspEntity::find_vec3(const char *key, vec3 &out) const
{
    const std::string *v = find(key);
    if (!v) return false;
    f32 vals[3] = {0.0f, 0.0f, 0.0f};
    std::size_t count = 0;
    const char *p = v->c_str();
    char *end = nullptr;
    while (count < 3) {
        const f32 val = std::strtof(p, &end);
        if (end == p) break;
        vals[count++] = val;
        p = end;
    }
    if (count != 3) return false;
    out = {vals[0], vals[1], vals[2]};
    return true;
}

bool load_bsp(const u8 *data, std::size_t size, BspData &out, std::string &error)
{
    out = BspData{};
    error.clear();
    if (!data || size < 4 + kBspLumpCount * 8) {
        error = "file too small for bsp header";
        return false;
    }
    BinaryReader r(data, size);
    i32 version = 0;
    if (!r.read_i32(version)) {
        error = "cannot read version";
        return false;
    }
    if (version != kBspVersion) {
        error = "unsupported bsp version (need 30, got " + std::to_string(version) + ")";
        return false;
    }
    Lump lumps[kBspLumpCount];
    for (u32 i = 0; i < kBspLumpCount; ++i) {
        i32 off = 0, len = 0;
        if (!r.read_i32(off) || !r.read_i32(len) || off < 0 || len < 0 ||
            static_cast<std::size_t>(off) + static_cast<std::size_t>(len) > size) {
            error = "invalid lump table entry " + std::to_string(i);
            return false;
        }
        lumps[i].offset = off;
        lumps[i].length = len;
    }
    const auto lump_end = [&](u32 idx) {
        return static_cast<std::size_t>(lumps[idx].offset) +
               static_cast<std::size_t>(lumps[idx].length);
    };

    // ---- 实体表 ----
    if (lumps[kLumpEntities].length > 0) {
        if (!parse_entities(reinterpret_cast<const char *>(data) + lumps[kLumpEntities].offset,
                            static_cast<std::size_t>(lumps[kLumpEntities].length),
                            out.entities)) {
            error = "malformed entity lump";
            return false;
        }
    }

    // ---- miptex 表 ----
    std::vector<MipTexInfo> mips;
    if (lumps[kLumpTextures].length >= 4) {
        const std::size_t tex_base = static_cast<std::size_t>(lumps[kLumpTextures].offset);
        const std::size_t tex_end = lump_end(kLumpTextures);
        BinaryReader tr(data + tex_base, static_cast<std::size_t>(lumps[kLumpTextures].length));
        i32 numtex = 0;
        if (!tr.read_i32(numtex) || numtex < 0 ||
            static_cast<u32>(numtex) > kMaxTextures ||
            4 + static_cast<std::size_t>(numtex) * 4 >
                static_cast<std::size_t>(lumps[kLumpTextures].length)) {
            error = "invalid texture lump";
            return false;
        }
        std::vector<i32> rels(static_cast<std::size_t>(numtex));
        for (i32 i = 0; i < numtex; ++i) {
            if (!tr.read_i32(rels[static_cast<std::size_t>(i)])) {
                error = "truncated texture offset table";
                return false;
            }
        }
        mips.resize(static_cast<std::size_t>(numtex));
        for (i32 i = 0; i < numtex; ++i) {
            const i32 rel = rels[static_cast<std::size_t>(i)];
            if (rel <= 0) continue;  // 外部 WAD 引用，无内嵌数据
            const std::size_t base = tex_base + static_cast<std::size_t>(rel);
            if (base + 40 > tex_end) continue;  // miptex 头 16+4+4+16 字节
            MipTexInfo &tex = mips[static_cast<std::size_t>(i)];
            char name[17] = {};
            std::memcpy(name, data + base, 16);
            tex.name.assign(name);
            tex.slot = texture_slot_name(tex.name);
            const u32 w = le32(data + base + 16);
            const u32 h = le32(data + base + 20);
            if (w == 0 || h == 0 || w > kMaxTexDim || h > kMaxTexDim) {
                // 尺寸不可靠时用 256 兜底（特殊 "!"/水体贴图惯例），UV 分母仍可用
                if (!tex.name.empty() && tex.name[0] == '!') {
                    tex.width = 256;
                    tex.height = 256;
                }
                continue;
            }
            tex.width = w;
            tex.height = h;
            const u32 mip0 = le32(data + base + 24);
            const u32 mip3 = le32(data + base + 36);
            const std::size_t pix = base + mip0;
            const std::size_t pal = base + mip3 +
                                    static_cast<std::size_t>(std::max(1u, w >> 3)) *
                                        static_cast<std::size_t>(std::max(1u, h >> 3));
            if (mip0 > 0 && pix + static_cast<std::size_t>(w) * h <= tex_end &&
                pal + 768 <= tex_end) {
                tex.embedded = true;
                decode_miptex(tex, data + pix, data + pal);
            }
        }
    }
    // 归并唯一槽名：首个 miptex 决定像素与尺寸；后遇 embedded 补齐缺像素
    {
        std::unordered_map<std::string, u32> slot_index;
        for (const MipTexInfo &m : mips) {
            if (m.slot.empty()) continue;
            auto it = slot_index.find(m.slot);
            if (it != slot_index.end()) {
                BspTexture &dst = out.textures[it->second];
                if (!dst.embedded && m.embedded && !m.decoded.data.empty()) {
                    dst.embedded = true;
                    dst.pixels = m.decoded;
                }
                continue;
            }
            BspTexture t;
            t.name = m.name;
            t.slot_name = m.slot;
            t.width = m.width ? m.width : 256u;
            t.height = m.height ? m.height : 256u;
            t.embedded = m.embedded && !m.decoded.data.empty();
            if (t.embedded) t.pixels = m.decoded;
            slot_index.emplace(m.slot, static_cast<u32>(out.textures.size()));
            out.textures.push_back(std::move(t));
        }
    }

    // ---- 几何 ----
    const u32 vert_count = static_cast<u32>(lumps[kLumpVertices].length / 12);
    const u32 plane_count = static_cast<u32>(lumps[kLumpPlanes].length / 20);
    const u32 texinfo_count = static_cast<u32>(lumps[kLumpTexInfo].length / 40);
    const u32 face_count = static_cast<u32>(lumps[kLumpFaces].length / 20);
    const u32 edge_count = static_cast<u32>(lumps[kLumpEdges].length / 4);
    const u32 surfedge_count = static_cast<u32>(lumps[kLumpSurfEdges].length / 4);
    if (vert_count == 0 || vert_count > kMaxVertices || face_count > kMaxFaces ||
        edge_count > kMaxEdges) {
        error = "unreasonable geometry counts";
        return false;
    }
    std::vector<vec3> verts(vert_count);
    for (u32 i = 0; i < vert_count; ++i) {
        BinaryReader vr(data + lumps[kLumpVertices].offset + static_cast<std::size_t>(i) * 12, 12);
        f32 x = 0, y = 0, z = 0;
        if (!vr.read_f32(x) || !vr.read_f32(y) || !vr.read_f32(z)) {
            error = "truncated vertex lump";
            return false;
        }
        verts[i] = {x, y, z};
    }
    std::vector<vec3> plane_normals(plane_count);
    for (u32 i = 0; i < plane_count; ++i) {
        BinaryReader pr(data + lumps[kLumpPlanes].offset + static_cast<std::size_t>(i) * 20, 20);
        f32 nx = 0, ny = 0, nz = 0, dist = 0;
        i32 type = 0;
        if (!pr.read_f32(nx) || !pr.read_f32(ny) || !pr.read_f32(nz) ||
            !pr.read_f32(dist) || !pr.read_i32(type)) {
            plane_normals[i] = {0.0f, 0.0f, 1.0f};
            continue;
        }
        plane_normals[i] = {nx, ny, nz};
    }
    struct TexInfo {
        f32 vecs[2][4];
        i32 miptex;
    };
    std::vector<TexInfo> tinfos(texinfo_count);
    for (u32 i = 0; i < texinfo_count; ++i) {
        BinaryReader tr2(data + lumps[kLumpTexInfo].offset + static_cast<std::size_t>(i) * 40, 40);
        TexInfo ti{};
        bool ok = true;
        for (int k = 0; k < 8; ++k) ok = tr2.read_f32(ti.vecs[k / 4][k % 4]) && ok;
        i32 flags = 0;
        if (!tr2.read_i32(ti.miptex) || !tr2.read_i32(flags)) ok = false;
        if (!ok) {
            error = "truncated texinfo lump";
            return false;
        }
        tinfos[i] = ti;
    }
    struct FaceInfo {
        u16 plane;
        u16 side;
        i32 first_edge;
        i16 num_edges;
        i16 texinfo;
    };
    std::vector<FaceInfo> faces(face_count);
    for (u32 i = 0; i < face_count; ++i) {
        BinaryReader fr(data + lumps[kLumpFaces].offset + static_cast<std::size_t>(i) * 20, 20);
        FaceInfo f{};
        u8 styles[4] = {};
        i32 lightofs = 0;
        if (!(fr.read_u16(f.plane) && fr.read_u16(f.side) && fr.read_i32(f.first_edge) &&
              fr.read_i16(f.num_edges) && fr.read_i16(f.texinfo) &&
              fr.read_bytes(styles, 4) && fr.read_i32(lightofs))) {
            error = "truncated face lump";
            return false;
        }
        faces[i] = f;
    }
    std::vector<u16> edge_verts(static_cast<std::size_t>(edge_count) * 2);
    for (u32 i = 0; i < edge_count; ++i) {
        BinaryReader er(data + lumps[kLumpEdges].offset + static_cast<std::size_t>(i) * 4, 4);
        u16 a = 0, b = 0;
        if (!er.read_u16(a) || !er.read_u16(b)) {
            error = "truncated edge lump";
            return false;
        }
        edge_verts[static_cast<std::size_t>(i) * 2] = a;
        edge_verts[static_cast<std::size_t>(i) * 2 + 1] = b;
    }
    std::vector<i32> surfedges(surfedge_count);
    for (u32 i = 0; i < surfedge_count; ++i) {
        BinaryReader sr(data + lumps[kLumpSurfEdges].offset + static_cast<std::size_t>(i) * 4, 4);
        if (!sr.read_i32(surfedges[i])) {
            error = "truncated surfedge lump";
            return false;
        }
    }

    // 逐面展开：轴变换 (x,z,-y)，UV = texinfo 点积 / 贴图尺寸，plane 法线，fan 三角化
    struct SlotBucket {
        std::string slot;
        std::vector<u32> indices;
    };
    std::vector<SlotBucket> buckets;
    std::unordered_map<std::string, u32> bucket_of;
    MeshData &mesh = out.geometry;
    mesh.vertices.reserve(static_cast<std::size_t>(vert_count) * 2);
    u32 emitted_faces = 0;
    for (const FaceInfo &f : faces) {
        if (f.num_edges < 3 || f.texinfo < 0 ||
            static_cast<u32>(f.texinfo) >= texinfo_count) {
            continue;
        }
        if (f.first_edge < 0 ||
            static_cast<u32>(f.first_edge) + static_cast<u32>(f.num_edges) > surfedge_count) {
            continue;
        }
        const TexInfo &ti = tinfos[static_cast<u32>(f.texinfo)];
        std::string slot = "default";
        f32 tw = 256.0f, th = 256.0f;
        if (ti.miptex >= 0 && static_cast<u32>(ti.miptex) < mips.size()) {
            const MipTexInfo &m = mips[static_cast<std::size_t>(ti.miptex)];
            if (!m.slot.empty()) slot = m.slot;
            if (m.width) tw = static_cast<f32>(m.width);
            if (m.height) th = static_cast<f32>(m.height);
        }
        vec3 normal{0.0f, 0.0f, 1.0f};
        if (f.plane < plane_count) {
            normal = plane_normals[f.plane];
            if (f.side) normal = -normal;
        }
        u32 bucket = 0;
        auto bit = bucket_of.find(slot);
        if (bit != bucket_of.end()) {
            bucket = bit->second;
        } else {
            bucket = static_cast<u32>(buckets.size());
            bucket_of.emplace(slot, bucket);
            buckets.push_back(SlotBucket{slot, {}});
        }
        SlotBucket &bk = buckets[bucket];
        const u32 base = static_cast<u32>(mesh.vertices.size());
        bool bad = false;
        for (i16 k = 0; k < f.num_edges && !bad; ++k) {
            const i32 se = surfedges[static_cast<u32>(f.first_edge + k)];
            const u32 ei = static_cast<u32>(se < 0 ? -se : se);
            if (ei >= edge_count) {
                bad = true;
                break;
            }
            // 符号位表示反向：se >= 0 沿 edge v[0]→v[1] 正向取起点
            const u32 vi = se >= 0 ? edge_verts[static_cast<std::size_t>(ei) * 2]
                                   : edge_verts[static_cast<std::size_t>(ei) * 2 + 1];
            if (vi >= vert_count) {
                bad = true;
                break;
            }
            const vec3 &v = verts[vi];
            ObjVertex out_v;
            out_v.pos = {v.x, v.z, -v.y};
            out_v.normal = {normal.x, normal.z, -normal.y};
            out_v.uv = {(v.x * ti.vecs[0][0] + v.y * ti.vecs[0][1] + v.z * ti.vecs[0][2] +
                         ti.vecs[0][3]) / tw,
                        (v.x * ti.vecs[1][0] + v.y * ti.vecs[1][1] + v.z * ti.vecs[1][2] +
                         ti.vecs[1][3]) / th};
            mesh.vertices.push_back(out_v);
        }
        if (bad) {
            mesh.vertices.resize(base);
            continue;
        }
        // 面环保持源顺序：实测 de_railroad 面环从可见侧看为逆时针（GL 正面），
        // 与 dplane_t 法线方向相反属 GoldSrc 约定（法线指向实体侧），不可按法线翻绕向
        const u32 poly = static_cast<u32>(f.num_edges);
        for (u32 k = 1; k + 1 < poly; ++k) {
            bk.indices.push_back(base);
            bk.indices.push_back(base + k);
            bk.indices.push_back(base + k + 1);
        }
        ++emitted_faces;
    }
    if (emitted_faces == 0) {
        error = "no renderable faces";
        return false;
    }
    mesh.indices.reserve(mesh.vertices.size());
    for (const SlotBucket &bk : buckets) {
        if (bk.indices.empty()) continue;
        VSlot slot;
        slot.name = bk.slot;
        slot.texture = bk.slot;
        slot.pipeline = "textured";
        slot.wrap_u = rhi::TextureWrap::Repeat;
        slot.wrap_v = rhi::TextureWrap::Repeat;
        mesh.vslots.push_back(std::move(slot));
        Submesh sub;
        sub.vslot_name = bk.slot;
        sub.index_offset = static_cast<u32>(mesh.indices.size());
        sub.index_count = static_cast<u32>(bk.indices.size());
        mesh.indices.insert(mesh.indices.end(), bk.indices.begin(), bk.indices.end());
        mesh.submeshes.push_back(sub);
    }
    // 包围盒
    mesh.bounds = Aabb{};
    if (!mesh.vertices.empty()) {
        vec3 lo = mesh.vertices[0].pos;
        vec3 hi = mesh.vertices[0].pos;
        for (const ObjVertex &v : mesh.vertices) {
            lo.x = std::min(lo.x, v.pos.x);
            lo.y = std::min(lo.y, v.pos.y);
            lo.z = std::min(lo.z, v.pos.z);
            hi.x = std::max(hi.x, v.pos.x);
            hi.y = std::max(hi.y, v.pos.y);
            hi.z = std::max(hi.z, v.pos.z);
        }
        mesh.bounds.lo = lo;
        mesh.bounds.hi = hi;
    }
    return mesh.valid();
}

}  // namespace octa::resource
