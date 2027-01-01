#include "world/ogz_loader.h"

#include "resource/binary_reader.h"

#include <cstdio>
#include <fstream>
#include <zlib.h>

namespace octa::world {

using resource::BinaryReader;

namespace {

constexpr u32 kMaxNodes = 2000000u;
constexpr u32 kMaxStoredLightmaps = 16u;
constexpr u32 kOgzLightmapW = 512u;
constexpr u32 kOgzLightmapH = 512u;
enum : u32 {
    kOctChildren = 0,
    kOctEmpty = 1,
    kOctSolid = 2,
    kOctNormal = 3,
    kOctLod = 4,
};

bool gunzip(const std::vector<u8> &in, std::vector<u8> &out)
{
    if (in.size() < 18 || in[0] != 0x1Fu || in[1] != 0x8Bu) return false;
    z_stream zs{};
    if (inflateInit2(&zs, 16 + MAX_WBITS) != Z_OK) return false;
    out.clear();
    u8 chunk[65536];
    int ret = Z_OK;
    while (ret == Z_OK) {
        zs.next_in = const_cast<Bytef *>(in.data() + zs.total_in);
        zs.avail_in = static_cast<uInt>(in.size() - zs.total_in);
        if (zs.avail_in == 0) break;
        zs.next_out = chunk;
        zs.avail_out = sizeof(chunk);
        ret = inflate(&zs, Z_NO_FLUSH);
        if (ret != Z_OK && ret != Z_STREAM_END) break;
        const u32 produced = static_cast<u32>(zs.total_out - out.size());
        if (produced > 0 && out.size() + produced <= 512u * 1024u * 1024u) {
            out.insert(out.end(), chunk, chunk + produced);
        } else if (produced > 0) {
            ret = Z_MEM_ERROR;
            break;
        }
    }
    inflateEnd(&zs);
    return ret == Z_STREAM_END && !out.empty();
}

u32 log2_floor(u32 v)
{
    u32 r = 0;
    while (v > 1) { v >>= 1; ++r; }
    return r;
}

bool load_children(BinaryReader &r, OgzMap &out, u32 level,
                   i32 ox, i32 oy, i32 oz, u32 size, u32 &nodes_read);

bool load_cube(BinaryReader &r, OgzMap &out, u32 level,
               i32 ox, i32 oy, i32 oz, u32 size, u32 &nodes_read)
{
    if (++nodes_read > kMaxNodes) return false;
    u8 octsav = 0;
    if (!r.read_u8(octsav)) return false;
    const u32 kind_bits = octsav & 0x7u;
    CubeNode node;
    if (kind_bits == kOctChildren) {
        node.children = 0xFFu;
        if (!out.world.set_node(level, ox, oy, oz, node)) return false;
        return size > 1 &&
               load_children(r, out, level + 1, ox, oy, oz, size >> 1, nodes_read);
    }
    if (kind_bits == kOctNormal) {  // 12 字节变形边
        if (!r.skip(12)) return false;
    }
    u16 tex[6];
    for (int i = 0; i < 6; ++i) {
        if (!r.read_u16(tex[i])) return false;
    }
    u16 material = 0;
    if (out.version <= 31) {
        // 旧版 cube 曲面兼容格式（surfacecompat 16B / normalscompat 12B / mergecompat 8B）
        if (out.version < 7) {
            if (!r.skip(3)) return false;
        } else {
            u8 mask = 0;
            if (!r.read_u8(mask)) return false;
            if (mask & 0x80) {
                u8 mat = 0;
                if (!r.read_u8(mat)) return false;
                material = mat;
            }
            if (mask & 0x3F) {
                int numsurfs = 6;
                for (int i = 0; i < numsurfs; ++i) {
                    if (i >= 6 || (mask & (1 << i))) {
                        u8 surf[16];
                        if (!r.read_bytes(surf, sizeof(surf))) return false;
                        if (i < 6) {
                            if ((mask & 0x40) && !r.skip(12)) return false;
                            if (surf[15] & 2) ++numsurfs;
                        }
                    }
                }
            }
            if (out.version <= 8 && !r.skip(3)) return false;
            if (out.version >= 20 && (octsav & 0x80)) {
                u8 merged = 0;
                if (!r.read_u8(merged)) return false;
                if (merged & 0x80) {
                    u8 m = 0;
                    if (!r.read_u8(m)) return false;
                    for (int f = 0; f < 6; ++f) {
                        if ((m & (1 << f)) && !r.skip(8)) return false;
                    }
                }
            }
        }
    } else {
        if (octsav & 0x40) {
            // v32: 1 字节旧 material（convertoldmaterial）；v33+: 2 字节
            if (out.version <= 32) {
                u8 m = 0;
                if (!r.read_u8(m)) return false;
                material = m;
            } else {
                if (!r.read_u16(material)) return false;
            }
        }
        if (octsav & 0x80) {
            u8 merged = 0;
            if (!r.read_u8(merged)) return false;
        }
        if (octsav & 0x20) {  // 曲面/细分顶点数据：按字段长度跳过
            u8 surfmask = 0, totalverts = 0;
            if (!r.read_u8(surfmask) || !r.read_u8(totalverts)) return false;
            (void)totalverts;
            for (int f = 0; f < 6; ++f) {
                if (!(surfmask & (1 << f))) continue;
                u8 lmid0 = 0, lmid1 = 0, vertmask = 0, numverts_field = 0;
                if (!r.read_u8(lmid0) || !r.read_u8(lmid1) ||
                    !r.read_u8(vertmask) || !r.read_u8(numverts_field)) {
                    return false;
                }
                const int layerverts = numverts_field & 15;
                const int numverts = (numverts_field & 0x80) ? layerverts * 2 : layerverts;
                if (numverts == 0) continue;
                bool hasxyz = (vertmask & 0x04) != 0;
                bool hasuv = (vertmask & 0x40) != 0;
                bool hasnorm = (vertmask & 0x80) != 0;
                if (layerverts == 4) {
                    if (hasxyz && (vertmask & 0x01)) {
                        if (!r.skip(8)) return false;
                        hasxyz = false;
                    }
                    if (hasuv && (vertmask & 0x02)) {
                        if (!r.skip(8)) return false;
                        hasuv = false;
                    }
                    if (hasnorm && (vertmask & 0x08)) {
                        if (!r.skip(2)) return false;
                        hasnorm = false;
                    }
                }
                if (hasxyz && !r.skip(static_cast<std::size_t>(layerverts) * 4)) return false;
                if (hasuv && layerverts == 4 && f < 6) {
                    u16 raw[8];
                    if (!r.read_bytes(raw, sizeof(raw))) return false;
                    node.face_lm_id[f] = lmid0;
                    node.face_has_uv[f] = true;
                    for (int k = 0; k < 4; ++k) {
                        node.face_corner_uv[f][k] = {
                            static_cast<f32>(raw[k * 2]) / 65535.0f,
                            static_cast<f32>(raw[k * 2 + 1]) / 65535.0f};
                    }
                    (void)lmid1;
                } else if (hasuv && !r.skip(static_cast<std::size_t>(layerverts) * 4)) {
                    return false;
                }
                if (hasnorm && !r.skip(static_cast<std::size_t>(layerverts) * 2)) return false;
                if ((numverts_field & 0x80) && hasuv &&
                    !r.skip(static_cast<std::size_t>(layerverts) * 4)) return false;
                if ((numverts_field & 0x80) && hasnorm &&
                    !r.skip(static_cast<std::size_t>(layerverts) * 2)) return false;
            }
        }
    }
    const bool has_children = (kind_bits == kOctLod);
    if (has_children &&
        !(size > 1 && load_children(r, out, level + 1, ox, oy, oz, size >> 1, nodes_read))) {
        return false;
    }
    node.children = has_children ? 0xFFu : 0;
    if (kind_bits == kOctEmpty || has_children) {
        node.kind = CubeKind::Empty;
    } else {
        const u32 volume = material & 7u;
        if (volume == 1) node.kind = CubeKind::Water;
        else if (volume == 5) node.kind = CubeKind::Water;  // 熔岩近似为发光液体
        else node.kind = CubeKind::Solid;
    }
    node.material = tex[0];
    // ogz 为 Z-up，引擎 CubeWorld 为 Y-up：刚体旋转 (x,y,z)->(x,z,E-1-y)
    // 面索引同步重排：+Y<=-Z(+Z ogz), -Y<=-Z(-Z ogz), +Z<=-Y, -Z<=+Y
    {
        const int remap[6] = {0, 1, 4, 5, 3, 2};  // engine face -> ogz face
        std::array<u32, 6> lm_id = node.face_lm_id;
        std::array<std::array<vec2, 4>, 6> cuv = node.face_corner_uv;
        std::array<bool, 6> has = node.face_has_uv;
        for (int f = 0; f < 6; ++f) {
            node.face_lm_id[f] = lm_id[remap[f]];
            node.face_corner_uv[f] = cuv[remap[f]];
            node.face_has_uv[f] = has[remap[f]];
        }
    }
    const i32 z_new = static_cast<i32>(out.world.extent()) - oy - static_cast<i32>(size);
    if (!out.world.set_node(level, ox, oz, z_new, node)) return false;
    if (node.kind == CubeKind::Solid) ++out.solid_cubes;
    else if (node.kind == CubeKind::Water) ++out.water_cubes;
    return true;
}

bool load_children(BinaryReader &r, OgzMap &out, u32 level,
                   i32 ox, i32 oy, i32 oz, u32 size, u32 &nodes_read)
{
    for (u32 i = 0; i < 8; ++i) {
        const i32 cx = ox + ((i & 1u) ? static_cast<i32>(size) : 0);
        const i32 cy = oy + ((i & 2u) ? static_cast<i32>(size) : 0);
        const i32 cz = oz + ((i & 4u) ? static_cast<i32>(size) : 0);
        if (!load_cube(r, out, level, cx, cy, cz, size, nodes_read)) return false;
    }
    return true;
}

bool load_vslots(BinaryReader &r, u32 num_slots, std::vector<OgzVSlot> &out)
{
    out.clear();
    u32 remaining = num_slots;
    while (remaining > 0) {
        i32 changed = 0;
        if (!r.read_i32(changed)) return false;
        if (changed < 0) {
            const u32 skip = static_cast<u32>(-changed);
            if (skip > remaining) return false;
            out.resize(out.size() + skip);
            remaining -= skip;
            continue;
        }
        OgzVSlot vs;
        vs.changed = static_cast<u32>(changed);
        if (!r.read_i32(vs.prev)) return false;
        if (vs.changed & (1u << 0)) {  // VSLOT_SHPARAM
            u16 numparams = 0;
            if (!r.read_u16(numparams)) return false;
            for (u16 p = 0; p < numparams; ++p) {
                u16 nlen = 0;
                if (!r.read_u16(nlen) || !r.skip(nlen) || !r.skip(16)) return false;
            }
        }
        if (vs.changed & (1u << 1)) { if (!r.read_f32(vs.scale)) return false; }
        if (vs.changed & (1u << 2)) { if (!r.read_i32(vs.rotation)) return false; }
        if (vs.changed & (1u << 3)) {
            i32 ox = 0, oy = 0;
            if (!r.read_i32(ox) || !r.read_i32(oy)) return false;
            vs.offset = {static_cast<f32>(ox), static_cast<f32>(oy)};
        }
        if (vs.changed & (1u << 4)) {
            if (!r.read_f32(vs.scroll.x) || !r.read_f32(vs.scroll.y)) return false;
        }
        if (vs.changed & (1u << 5)) { if (!r.read_i32(vs.layer)) return false; }
        if (vs.changed & (1u << 6)) {
            if (!r.read_f32(vs.alpha_front) || !r.read_f32(vs.alpha_back)) return false;
        }
        if (vs.changed & (1u << 7)) {
            if (!r.read_f32(vs.color_scale.x) || !r.read_f32(vs.color_scale.y) ||
                !r.read_f32(vs.color_scale.z)) {
                return false;
            }
        }
        out.push_back(vs);
        --remaining;
    }
    return true;
}

}  // namespace

bool load_ogz(const std::vector<u8> &bytes, OgzMap &out)
{
    out = OgzMap();
    std::vector<u8> plain;
    if (bytes.size() >= 2 && bytes[0] == 0x1Fu && bytes[1] == 0x8Bu) {
        if (!gunzip(bytes, plain)) return false;
    } else {
        plain = bytes;
    }
    BinaryReader r(plain.data(), plain.size());
    char magic[4];
    if (!r.read_bytes(magic, 4) || std::string(magic, 4) != "OCTA") return false;
    i32 version = 0, headersize = 0, worldsize = 0, numents = 0;
    i32 numpvs = 0, lightmaps = 0, blendmap = 0, numvars = 0, numvslots = 0;
    if (!r.read_i32(version) || !r.read_i32(headersize) || !r.read_i32(worldsize) ||
        !r.read_i32(numents) || !r.read_i32(numpvs) || !r.read_i32(lightmaps)) {
        return false;
    }
    if (version < 24 || version > 33 || worldsize <= 0 || (worldsize & (worldsize - 1)) != 0 ||
        worldsize > 4096 || numents < 0 || lightmaps < 0 ||
        (version >= 29 && numpvs < 0)) {
        return false;
    }
    out.version = static_cast<u32>(version);
    out.world_size = static_cast<u32>(worldsize);
    out.num_pvs = version >= 29 && numpvs > 0 ? static_cast<u32>(numpvs) : 0u;
    out.world = CubeWorld(log2_floor(out.world_size));
    if (!out.world.valid()) return false;

    if (headersize < 28) return false;
    if (version <= 28) {
        if (!r.skip(static_cast<std::size_t>(headersize) - 28)) return false;
        numvars = 0;
        numvslots = 0;
        blendmap = 0;
    } else {
        const std::size_t rest = static_cast<std::size_t>(headersize) - 28;
        if (rest < 8 || !r.read_i32(blendmap) || !r.read_i32(numvars)) return false;
        if (version > 29) {
            if (rest < 12 || !r.read_i32(numvslots)) return false;
            if (rest > 12 && !r.skip(rest - 12)) return false;
        } else {
            numvslots = 0;
            if (rest > 8 && !r.skip(rest - 8)) return false;
        }
    }
    (void)blendmap;
    if (numvars < 0 || numvslots < 0) return false;

    for (i32 i = 0; i < numvars; ++i) {
        u8 type = 0;
        u16 name_len = 0;
        if (!r.read_u8(type) || !r.read_u16(name_len) || !r.skip(name_len)) return false;
        if (type == 0) { if (!r.skip(4)) return false; }
        else if (type == 1) { if (!r.skip(4)) return false; }
        else if (type == 2) {
            u16 val_len = 0;
            if (!r.read_u16(val_len) || !r.skip(val_len)) return false;
        } else {
            return false;
        }
    }

    std::string gametype = "fps";
    u16 eif = 0;
    if (version >= 16) {
        u8 len = 0;
        if (!r.read_u8(len)) return false;
        std::string gt;
        for (u8 k = 0; k < len; ++k) {
            u8 c = 0;
            if (!r.read_u8(c)) return false;
            if (c != 0) gt.push_back(static_cast<char>(c));
        }
        u8 term = 0;
        if (!r.read_u8(term)) return false;
        gametype = gt;
        u16 extrasize = 0;
        if (!r.read_u16(eif) || !r.read_u16(extrasize) || !r.skip(extrasize)) return false;
    }
    const bool samegame = (gametype == "fps");

    if (version < 14) {
        if (!r.skip(256)) return false;
    } else {
        u16 nummru = 0;
        if (!r.read_u16(nummru)) return false;
        out.texture_mru.resize(nummru);
        for (u16 &v : out.texture_mru) {
            if (!r.read_u16(v)) return false;
        }
    }

    for (i32 i = 0; i < numents; ++i) {
        OgzEntity e;
        f32 px = 0, py = 0, pz = 0;
        if (!r.read_f32(px) || !r.read_f32(py) || !r.read_f32(pz)) return false;
        e.position = {px, pz, static_cast<f32>(out.world.extent()) - 1.0f - py};
        for (int k = 0; k < 5; ++k) {
            i16 a = 0;
            if (!r.read_i16(a)) return false;
            e.attr[k] = a;
        }
        u8 type = 0, reserved = 0;
        if (!r.read_u8(type) || !r.read_u8(reserved)) return false;
        e.type = type;
        if (!samegame && eif > 0 && !r.skip(static_cast<std::size_t>(eif))) return false;
        out.entities.push_back(e);
    }
    if (!load_vslots(r, static_cast<u32>(numvslots), out.vslots)) return false;

    u32 nodes_read = 0;
    if (!load_children(r, out, 1, 0, 0, 0, out.world_size >> 1, nodes_read)) return false;
    CubeNode root;
    root.children = 0xFFu;
    root.kind = CubeKind::Empty;
    if (!out.world.set_node(0, 0, 0, 0, root)) return false;

    if (version >= 7) {
        for (i32 i = 0; i < lightmaps; ++i) {
            u8 type = 0;
            if (!r.read_u8(type)) return false;
            if (version >= 20 && (type & 0x80)) {
                if (!r.skip(4)) return false;  // unlitx/unlity
            }
            const u32 bpp = ((type & 0x10) && ((type & 0x0Fu) != 3)) ? 4u : 3u;
            const std::size_t bytes_per_lm = static_cast<std::size_t>(bpp) *
                                             kOgzLightmapW * kOgzLightmapH;
            if (static_cast<u32>(i) < kMaxStoredLightmaps) {
                LightmapData lm;
                lm.width = kOgzLightmapW;
                lm.height = kOgzLightmapH;
                lm.channels = bpp;
                lm.pixels.resize(bytes_per_lm);
                if (!r.read_bytes(lm.pixels.data(), bytes_per_lm)) return false;
                out.lightmaps.push_back(std::move(lm));
            } else {
                if (!r.skip(bytes_per_lm)) return false;
            }
        }
    }
    return out.valid();
}

bool load_ogz_file(const std::string &path, OgzMap &out)
{
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const std::streamoff sz = f.tellg();
    if (sz <= 0) return false;
    std::vector<u8> bytes(static_cast<std::size_t>(sz));
    f.seekg(0, std::ios::beg);
    if (!f.read(reinterpret_cast<char *>(bytes.data()), sz)) return false;
    return load_ogz(bytes, out);
}

}  // namespace octa::world
