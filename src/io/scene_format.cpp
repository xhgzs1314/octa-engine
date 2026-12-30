#include "io/scene_format.h"
#include "core/log.h"
#include "resource/vfs.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <unordered_map>
#include <vector>

namespace octa::io {

namespace {

constexpr u32 kMagic = 0x4154434Fu;  // "OCTA" little-endian
constexpr u32 kVersion = 2;          // v2: ENTITIES 追加 parent / Animation / 自定义组件
constexpr u32 kMinVersion = 1;       // 兼容读取 v1
constexpr u32 kHeaderSize = 32;
constexpr u32 kSecMeta = 1;
constexpr u32 kSecEntities = 2;
constexpr u32 kSecMaterials = 3;

void wr32(std::vector<u8> &b, u32 v)
{
    b.push_back(static_cast<u8>(v & 0xFF));
    b.push_back(static_cast<u8>((v >> 8) & 0xFF));
    b.push_back(static_cast<u8>((v >> 16) & 0xFF));
    b.push_back(static_cast<u8>((v >> 24) & 0xFF));
}

void wrf32(std::vector<u8> &b, f32 v)
{
    u32 raw = 0;
    std::memcpy(&raw, &v, sizeof(raw));
    wr32(b, raw);
}

void wrstr(std::vector<u8> &b, const std::string &s)
{
    wr32(b, static_cast<u32>(s.size()));
    b.insert(b.end(), s.begin(), s.end());
}

void wrbytes(std::vector<u8> &b, const std::vector<u8> &data)
{
    wr32(b, static_cast<u32>(data.size()));
    b.insert(b.end(), data.begin(), data.end());
}

void wrvec3(std::vector<u8> &b, const vec3 &v)
{
    wrf32(b, v.x);
    wrf32(b, v.y);
    wrf32(b, v.z);
}

void wrvec4(std::vector<u8> &b, const vec4 &v)
{
    wrf32(b, v.x);
    wrf32(b, v.y);
    wrf32(b, v.z);
    wrf32(b, v.w);
}

struct Reader {
    const u8 *data = nullptr;
    std::size_t size = 0;
    std::size_t pos = 0;
    bool ok = true;

    bool read(void *dst, std::size_t n)
    {
        if (!ok || pos + n > size) {
            ok = false;
            return false;
        }
        if (n) std::memcpy(dst, data + pos, n);
        pos += n;
        return true;
    }
    u32 u32v()
    {
        u8 b[4] = {};
        if (!read(b, 4)) return 0;
        return static_cast<u32>(b[0]) | (static_cast<u32>(b[1]) << 8) |
               (static_cast<u32>(b[2]) << 16) | (static_cast<u32>(b[3]) << 24);
    }
    f32 f32v()
    {
        const u32 r = u32v();
        f32 v = 0;
        std::memcpy(&v, &r, sizeof(v));
        return v;
    }
    vec3 vec3v() { return {f32v(), f32v(), f32v()}; }
    vec4 vec4v() { return {f32v(), f32v(), f32v(), f32v()}; }
    std::string strv()
    {
        const u32 n = u32v();
        if (!ok || pos + n > size) {
            ok = false;
            return {};
        }
        std::string s(reinterpret_cast<const char *>(data + pos), n);
        pos += n;
        return s;
    }
    std::vector<u8> bytesv()
    {
        const u32 n = u32v();
        if (!ok || static_cast<unsigned long long>(pos) + n > size) {
            ok = false;
            return {};
        }
        std::vector<u8> out(data + pos, data + pos + n);
        pos += n;
        return out;
    }
    void finish() { ok = ok && pos == size; }
};

struct Section {
    u32 id = 0;
    std::vector<u8> bytes;
};

std::vector<u8> encode_meta(const SceneMeta &meta)
{
    std::vector<u8> b;
    wrstr(b, meta.name);
    wrvec3(b, meta.camera_eye);
    wrvec3(b, meta.camera_target);
    wrf32(b, meta.camera_fov_deg);
    wrvec4(b, meta.clear_color);
    return b;
}

bool decode_meta(const std::vector<u8> &bytes, SceneMeta &meta)
{
    Reader r{bytes.data(), bytes.size(), 0, true};
    meta.name = r.strv();
    meta.camera_eye = r.vec3v();
    meta.camera_target = r.vec3v();
    meta.camera_fov_deg = r.f32v();
    meta.clear_color = r.vec4v();
    r.finish();
    return r.ok && meta.camera_fov_deg > 1.0f && meta.camera_fov_deg < 179.0f;
}

std::vector<u8> encode_entities(const scene::Scene &scene)
{
    std::vector<u8> b;
    const auto ids = scene.entities();
    wr32(b, static_cast<u32>(ids.size()));
    std::unordered_map<scene::EntityId, u32> index_of;
    index_of.reserve(ids.size());
    for (u32 i = 0; i < ids.size(); ++i) index_of.emplace(ids[i], i);
    for (scene::EntityId id : ids) {
        const auto *name = scene.get_name(id);
        const auto *tr = scene.get_transform(id);
        const auto *mr = scene.get_mesh_renderer(id);
        const auto *cam = scene.get_camera(id);
        const auto *light = scene.get_light(id);
        const auto *inst = scene.get_instance_group(id);
        const auto *anim = scene.get_animation(id);
        u32 flags = 0;
        if (mr) flags |= 1u << 0;
        if (cam) flags |= 1u << 1;
        if (light) flags |= 1u << 2;
        if (inst) flags |= 1u << 3;
        if (anim) flags |= 1u << 4;
        wrstr(b, name ? name->name : "");
        wrvec3(b, tr ? tr->position : vec3{});
        wrvec3(b, tr ? tr->rotation_deg : vec3{});
        wrvec3(b, tr ? tr->scale : vec3{1, 1, 1});
        wr32(b, flags);
        if (mr) {
            wrstr(b, mr->mesh_name);
            wr32(b, static_cast<u32>(mr->slot_overrides.size()));
            for (const auto &kv : mr->slot_overrides) {
                wrstr(b, kv.first);
                wrstr(b, kv.second);
            }
            wr32(b, mr->emissive ? 1u : 0u);
            wrf32(b, mr->emissive_scale);
            wrvec4(b, mr->tint);
        }
        if (cam) {
            wrf32(b, cam->fov_deg);
            wr32(b, cam->active ? 1u : 0u);
        }
        if (light) {
            wrvec3(b, light->color);
            wrf32(b, light->intensity);
            wrf32(b, light->radius);
        }
        if (inst) {
            wrstr(b, inst->mesh_name);
            wr32(b, static_cast<u32>(inst->transforms.size()));
            for (const auto &m : inst->transforms) {
                for (int i = 0; i < 16; ++i) wrf32(b, m.m[i]);
            }
        }
        // ---- v2 追加字段：parent index + Animation + 自定义组件 ----
        const scene::EntityId parent = scene.world().parent_of(id);
        auto pit = parent != scene::kInvalidEntity ? index_of.find(parent) : index_of.end();
        wr32(b, pit != index_of.end() ? pit->second : 0xFFFFFFFFu);
        if (anim) {
            wrstr(b, anim->mesh_name);
            wrstr(b, anim->clip);
            wrf32(b, anim->time);
            wrf32(b, anim->speed);
            wr32(b, anim->loop ? 1u : 0u);
            wr32(b, anim->dual_quat ? 1u : 0u);
        }
        std::vector<scene::CustomComponentBlob> customs;
        scene.encode_custom_components(scene.world(), id, customs);
        wr32(b, static_cast<u32>(customs.size()));
        for (const auto &blob : customs) {
            wrstr(b, blob.name);
            wrbytes(b, blob.bytes);
        }
    }
    return b;
}

bool decode_entities(const std::vector<u8> &bytes, u32 version, scene::Scene &scene)
{
    Reader r{bytes.data(), bytes.size(), 0, true};
    const u32 count = r.u32v();
    if (!r.ok || count > 100000) return false;
    const u32 allowed_flags = version >= 2 ? 0x1Fu : 0x0Fu;
    std::vector<scene::EntityId> created;
    std::vector<u32> parent_indices;
    created.reserve(count);
    parent_indices.reserve(count);
    for (u32 i = 0; i < count && r.ok; ++i) {
        const std::string name = r.strv();
        const vec3 pos = r.vec3v();
        const vec3 rot = r.vec3v();
        const vec3 scl = r.vec3v();
        const u32 flags = r.u32v();
        if (!r.ok || (flags & ~allowed_flags) != 0) return false;
        const scene::EntityId id = scene.create_entity(name.c_str());
        if (id == scene::kInvalidEntity) return false;
        created.push_back(id);
        auto *tr = scene.get_transform(id);
        if (tr) {
            tr->position = pos;
            tr->rotation_deg = rot;
            tr->scale = scl;
        }
        if (flags & 1u) {
            auto *mr = scene.get_mesh_renderer(id);
            if (!mr) return false;
            mr->mesh_name = r.strv();
            const u32 overrides = r.u32v();
            if (overrides > 1024) return false;
            for (u32 k = 0; k < overrides && r.ok; ++k) {
                const std::string key = r.strv();
                mr->slot_overrides[key] = r.strv();
            }
            mr->emissive = r.u32v() != 0;
            mr->emissive_scale = r.f32v();
            mr->tint = r.vec4v();
        }
        if (flags & 2u) {
            auto *cam = scene.get_camera(id);
            if (!cam) return false;
            cam->fov_deg = r.f32v();
            cam->active = r.u32v() != 0;
        }
        if (flags & 4u) {
            auto *light = scene.get_light(id);
            if (!light) return false;
            light->color = r.vec3v();
            light->intensity = r.f32v();
            light->radius = r.f32v();
        }
        if (flags & 8u) {
            auto *inst = scene.get_instance_group(id);
            if (!inst) return false;
            inst->mesh_name = r.strv();
            const u32 icount = r.u32v();
            if (icount > 100000) return false;
            inst->transforms.resize(icount);
            for (u32 k = 0; k < icount && r.ok; ++k) {
                for (int j = 0; j < 16; ++j) inst->transforms[k].m[j] = r.f32v();
            }
        }
        if (version >= 2) {
            const u32 parent_index = r.u32v();
            if (!r.ok) return false;
            parent_indices.push_back(parent_index);
            if (flags & 16u) {
                auto *anim = scene.get_animation(id);
                if (!anim) return false;
                anim->mesh_name = r.strv();
                anim->clip = r.strv();
                anim->time = r.f32v();
                anim->speed = r.f32v();
                anim->loop = r.u32v() != 0;
                anim->dual_quat = r.u32v() != 0;
            }
            const u32 custom_count = r.u32v();
            if (!r.ok || custom_count > 1024) return false;
            std::vector<scene::CustomComponentBlob> blobs;
            blobs.reserve(custom_count);
            for (u32 k = 0; k < custom_count && r.ok; ++k) {
                scene::CustomComponentBlob blob;
                blob.name = r.strv();
                blob.bytes = r.bytesv();
                blobs.push_back(std::move(blob));
            }
            if (!r.ok) return false;
            if (!blobs.empty() && scene.world().valid(id)) {
                if (!scene.decode_custom_components(scene.world(), id, blobs)) return false;
            }
        } else {
            parent_indices.push_back(0xFFFFFFFFu);
        }
    }
    r.finish();
    if (!r.ok) return false;
    if (version >= 2) {
        for (std::size_t i = 0; i < parent_indices.size(); ++i) {
            const u32 p = parent_indices[i];
            if (p == 0xFFFFFFFFu) continue;
            if (p >= created.size() || p == i) return false;
            if (!scene.set_parent(created[i], created[p])) return false;
        }
    }
    return true;
}

std::vector<u8> encode_materials(const scene::Scene &scene)
{
    std::vector<u8> b;
    const auto &reg = scene.registry();
    // 收集场景中实体引用到的材质名（有序）
    std::vector<std::string> names;
    for (scene::EntityId id : scene.entities()) {
        const auto *mr = scene.get_mesh_renderer(id);
        if (!mr) continue;
        const auto *mesh = reg.find_mesh(mr->mesh_name);
        if (!mesh) continue;
        for (const auto &sub : mesh->cpu.submeshes) {
            auto it = mr->slot_overrides.find(sub.vslot_name);
            const std::string &mn = it != mr->slot_overrides.end() ? it->second : sub.vslot_name;
            if (std::find(names.begin(), names.end(), mn) == names.end()) names.push_back(mn);
        }
    }
    wr32(b, static_cast<u32>(names.size()));
    for (const auto &name : names) {
        const auto *mat = reg.find_material(name);
        wrstr(b, name);
        wrstr(b, mat ? mat->slot.name : name);
        wrstr(b, mat ? mat->slot.texture : "");
        wrstr(b, mat ? mat->slot.pipeline : "textured");
        wrf32(b, mat ? mat->slot.emissive : 1.0f);
        wrvec4(b, mat ? mat->slot.tint : vec4{1, 1, 1, 1});
    }
    return b;
}

bool decode_materials(const std::vector<u8> &bytes, scene::Scene &scene)
{
    Reader r{bytes.data(), bytes.size(), 0, true};
    const u32 count = r.u32v();
    if (!r.ok || count > 100000) return false;
    for (u32 i = 0; i < count && r.ok; ++i) {
        resource::VSlot slot;
        const std::string name = r.strv();
        slot.name = r.strv();
        slot.texture = r.strv();
        slot.pipeline = r.strv();
        slot.emissive = r.f32v();
        slot.tint = r.vec4v();
        scene.registry().get_or_load_material(name, slot);
    }
    r.finish();
    return r.ok;
}

}  // namespace

bool save_scene(const std::string &path, const scene::Scene &scene, const SceneMeta &meta)
{
    std::vector<Section> sections;
    sections.push_back({kSecMeta, encode_meta(meta)});
    sections.push_back({kSecEntities, encode_entities(scene)});
    sections.push_back({kSecMaterials, encode_materials(scene)});

    std::vector<u8> out;
    out.reserve(kHeaderSize + sections.size() * 16 + 1024);
    for (int i = 0; i < 4; ++i) out.push_back(0);  // magic 占位
    wr32(out, kVersion);
    wr32(out, kHeaderSize);
    wr32(out, 0);     // flags
    wr32(out, static_cast<u32>(sections.size()));
    wr32(out, 0);     // total_size 占位
    wr32(out, 0);     // header_crc 占位
    wr32(out, 0);  // reserved（头总长 32 字节）

    u32 data_offset = kHeaderSize + static_cast<u32>(sections.size()) * 16;
    for (const auto &s : sections) {
        wr32(out, s.id);
        wr32(out, data_offset);
        wr32(out, static_cast<u32>(s.bytes.size()));
        wr32(out, resource::crc32_bytes(s.bytes.data(), s.bytes.size()));
        data_offset += static_cast<u32>(s.bytes.size());
    }
    for (const auto &s : sections) {
        out.insert(out.end(), s.bytes.begin(), s.bytes.end());
    }
    out[0] = 'O';
    out[1] = 'C';
    out[2] = 'T';
    out[3] = 'A';
    const u32 total = static_cast<u32>(out.size());
    out[20] = static_cast<u8>(total & 0xFF);
    out[21] = static_cast<u8>((total >> 8) & 0xFF);
    out[22] = static_cast<u8>((total >> 16) & 0xFF);
    out[23] = static_cast<u8>((total >> 24) & 0xFF);
    const u32 hcrc = resource::crc32_bytes(out.data() + 4, 20);
    out[24] = static_cast<u8>(hcrc & 0xFF);
    out[25] = static_cast<u8>((hcrc >> 8) & 0xFF);
    out[26] = static_cast<u8>((hcrc >> 16) & 0xFF);
    out[27] = static_cast<u8>((hcrc >> 24) & 0xFF);

    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) {
        log(LogLevel::Error, "octascene: failed to write '%s'", path.c_str());
        return false;
    }
    f.write(reinterpret_cast<const char *>(out.data()),
            static_cast<std::streamsize>(out.size()));
    f.flush();
    if (!f) return false;
    log(LogLevel::Info, "octascene: saved '%s' (%u bytes, %zu sections)", path.c_str(),
        total, sections.size());
    return true;
}

bool load_scene(const std::string &path, scene::Scene &scene, SceneMeta &meta)
{
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) {
        log(LogLevel::Error, "octascene: failed to open '%s'", path.c_str());
        return false;
    }
    const std::streamoff sz = f.tellg();
    if (sz < static_cast<std::streamoff>(kHeaderSize)) {
        log(LogLevel::Error, "octascene: truncated header in '%s'", path.c_str());
        return false;
    }
    std::vector<u8> bytes(static_cast<std::size_t>(sz));
    f.seekg(0, std::ios::beg);
    if (!f.read(reinterpret_cast<char *>(bytes.data()), sz)) return false;

    Reader hr{bytes.data(), bytes.size(), 0, true};
    const u32 magic = hr.u32v();
    const u32 version = hr.u32v();
    const u32 header_size = hr.u32v();
    hr.u32v();  // flags
    const u32 section_count = hr.u32v();
    const u32 total_size = hr.u32v();
    const u32 header_crc = hr.u32v();
    hr.u32v();  // reserved
    const u32 computed_crc = resource::crc32_bytes(bytes.data() + 4, 20);
    if (magic != kMagic || version < kMinVersion || version > kVersion ||
        header_size != kHeaderSize || section_count > 8 || total_size != bytes.size() ||
        computed_crc != header_crc) {
        log(LogLevel::Error,
            "octascene: invalid header in '%s' (magic=%08x version=%u header=%u count=%u size=%u/%zu crc=%08x/%08x)",
            path.c_str(), magic, version, header_size, section_count, total_size,
            bytes.size(), header_crc, computed_crc);
        return false;
    }
    struct SecRef {
        u32 id, offset, size, crc;
    };
    std::vector<SecRef> refs;
    for (u32 i = 0; i < section_count; ++i) {
        SecRef s{hr.u32v(), hr.u32v(), hr.u32v(), hr.u32v()};
        if (!hr.ok || s.id < kSecMeta || s.id > kSecMaterials ||
            static_cast<u64>(s.offset) + s.size > bytes.size()) {
            log(LogLevel::Error, "octascene: bad section table at index %u", i);
            return false;
        }
        refs.push_back(s);
    }
    std::vector<Section> sections;
    for (const auto &s : refs) {
        const u8 *p = bytes.data() + s.offset;
        if (resource::crc32_bytes(p, s.size) != s.crc) {
            log(LogLevel::Error, "octascene: CRC mismatch for section %u", s.id);
            return false;
        }
        sections.push_back({s.id, std::vector<u8>(p, p + s.size)});
    }
    SceneMeta loaded_meta;
    scene::Scene tmp(scene.registry());
    for (const auto &codec : scene.custom_components()) {
        tmp.register_custom_component(codec.name, codec.encode, codec.decode);
    }
    bool meta_ok = false, ent_ok = false, mat_ok = false;
    for (const auto &s : sections) {
        if (s.id == kSecMeta) meta_ok = decode_meta(s.bytes, loaded_meta);
        else if (s.id == kSecEntities) ent_ok = decode_entities(s.bytes, version, tmp);
        else if (s.id == kSecMaterials) mat_ok = decode_materials(s.bytes, tmp);
    }
    if (!meta_ok || !ent_ok || !mat_ok) {
        log(LogLevel::Error, "octascene: failed to decode sections (meta=%d entities=%d materials=%d)",
            meta_ok ? 1 : 0, ent_ok ? 1 : 0, mat_ok ? 1 : 0);
        return false;
    }
    scene.clear();
    // 实体在 Scene 内存储；将其逐个搬到目标 Scene（保持 ResourceRegistry 引用一致）
    // 以 const 视图读取组件，避免非 const getter 自动补建空组件
    const scene::Scene &tmp_view = tmp;
    std::unordered_map<scene::EntityId, scene::EntityId> id_map;
    std::vector<std::pair<scene::EntityId, scene::EntityId>> parents;
    for (scene::EntityId id : tmp_view.entities()) {
        const auto *n = tmp_view.get_name(id);
        const auto *t = tmp_view.get_transform(id);
        const auto *m = tmp_view.get_mesh_renderer(id);
        const auto *c = tmp_view.get_camera(id);
        const auto *l = tmp_view.get_light(id);
        const auto *g = tmp_view.get_instance_group(id);
        const auto *a = tmp_view.get_animation(id);
        const scene::EntityId nid = scene.create_entity(n ? n->name.c_str() : nullptr);
        if (nid == scene::kInvalidEntity) return false;
        id_map[id] = nid;
        if (t) *scene.get_transform(nid) = *t;
        if (m) *scene.get_mesh_renderer(nid) = *m;
        if (c) *scene.get_camera(nid) = *c;
        if (l) *scene.get_light(nid) = *l;
        if (g) *scene.get_instance_group(nid) = *g;
        if (a) *scene.get_animation(nid) = *a;
        std::vector<scene::CustomComponentBlob> blobs;
        tmp.encode_custom_components(tmp.world(), id, blobs);
        if (!blobs.empty() && !scene.decode_custom_components(scene.world(), nid, blobs)) {
            return false;
        }
        const scene::EntityId parent = tmp.world().parent_of(id);
        if (parent != scene::kInvalidEntity) parents.emplace_back(nid, parent);
    }
    for (const auto &pr : parents) {
        auto it = id_map.find(pr.second);
        if (it != id_map.end()) scene.set_parent(pr.first, it->second);
    }
    meta = loaded_meta;
    log(LogLevel::Info, "octascene: loaded '%s' (name='%s', entities=%u)", path.c_str(),
        meta.name.c_str(), scene.entity_count());
    return true;
}

}  // namespace octa::io
