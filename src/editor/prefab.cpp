#include "editor/prefab.h"

#include "core/log.h"
#include "resource/vfs.h"

#include <cstring>
#include <fstream>
#include <unordered_map>

namespace octa::editor {

namespace {

constexpr u32 kPrefabMagic = 0x5054434Fu;  // "OCTP" little-endian
constexpr u32 kPrefabVersion = 2;          // v2: Animation/InstanceGroup/自定义组件
constexpr u32 kPrefabMinVersion = 1;
constexpr u32 kMaxPrefabEntities = 4096;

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
        if (!ok || n > size || pos + n > size) {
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
};

std::vector<u8> encode_payload(const Prefab &prefab)
{
    std::vector<u8> b;
    wrstr(b, prefab.name);
    wr32(b, static_cast<u32>(prefab.entities.size()));
    for (const PrefabEntity &e : prefab.entities) {
        wrstr(b, e.name);
        wrvec3(b, e.position);
        wrvec3(b, e.rotation_deg);
        wrvec3(b, e.scale);
        u32 flags = 0;
        if (e.has_mesh) flags |= 1u;
        if (e.has_camera) flags |= 2u;
        if (e.has_light) flags |= 4u;
        if (e.has_animation) flags |= 8u;
        if (e.has_instance_group) flags |= 16u;
        wr32(b, flags);
        wr32(b, static_cast<u32>(e.parent_index));
        if (e.has_mesh) {
            wrstr(b, e.mesh.mesh_name);
            wr32(b, static_cast<u32>(e.mesh.slot_overrides.size()));
            for (const auto &kv : e.mesh.slot_overrides) {
                wrstr(b, kv.first);
                wrstr(b, kv.second);
            }
            wr32(b, e.mesh.emissive ? 1u : 0u);
            wrf32(b, e.mesh.emissive_scale);
            wrvec4(b, e.mesh.tint);
        }
        if (e.has_camera) {
            wrf32(b, e.camera.fov_deg);
            wr32(b, e.camera.active ? 1u : 0u);
        }
        if (e.has_light) {
            wrvec3(b, e.light.color);
            wrf32(b, e.light.intensity);
            wrf32(b, e.light.radius);
        }
        // v2 追加字段
        if (e.has_animation) {
            wrstr(b, e.animation.mesh_name);
            wrstr(b, e.animation.clip);
            wrf32(b, e.animation.time);
            wrf32(b, e.animation.speed);
            wr32(b, e.animation.loop ? 1u : 0u);
            wr32(b, e.animation.dual_quat ? 1u : 0u);
        }
        if (e.has_instance_group) {
            wrstr(b, e.instance_group.mesh_name);
            wr32(b, static_cast<u32>(e.instance_group.transforms.size()));
            for (const auto &m : e.instance_group.transforms) {
                for (int k = 0; k < 16; ++k) wrf32(b, m.m[k]);
            }
        }
        wr32(b, static_cast<u32>(e.custom_components.size()));
        for (const auto &blob : e.custom_components) {
            wrstr(b, blob.name);
            wrbytes(b, blob.bytes);
        }
    }
    return b;
}

bool decode_payload(const std::vector<u8> &payload, u32 version, Prefab &out)
{
    Reader r{payload.data(), payload.size(), 0, true};
    Prefab prefab;
    prefab.name = r.strv();
    const u32 count = r.u32v();
    if (!r.ok || count == 0 || count > kMaxPrefabEntities) return false;
    const u32 allowed_flags = version >= 2 ? 31u : 7u;
    prefab.entities.resize(count);
    for (u32 i = 0; i < count && r.ok; ++i) {
        PrefabEntity &e = prefab.entities[i];
        e.name = r.strv();
        e.position = r.vec3v();
        e.rotation_deg = r.vec3v();
        e.scale = r.vec3v();
        const u32 flags = r.u32v();
        if ((flags & ~allowed_flags) != 0) return false;
        const u32 parent = r.u32v();
        if (parent != 0xFFFFFFFFu) {
            if (parent >= count || parent == i) return false;
            e.parent_index = static_cast<i32>(parent);
        }
        e.has_mesh = (flags & 1u) != 0;
        e.has_camera = (flags & 2u) != 0;
        e.has_light = (flags & 4u) != 0;
        e.has_animation = (flags & 8u) != 0;
        e.has_instance_group = (flags & 16u) != 0;
        if (e.has_mesh) {
            e.mesh.mesh_name = r.strv();
            const u32 overrides = r.u32v();
            if (overrides > 1024) return false;
            for (u32 k = 0; k < overrides && r.ok; ++k) {
                const std::string key = r.strv();
                const std::string value = r.strv();
                e.mesh.slot_overrides[key] = value;
            }
            e.mesh.emissive = r.u32v() != 0;
            e.mesh.emissive_scale = r.f32v();
            e.mesh.tint = r.vec4v();
        }
        if (e.has_camera) {
            e.camera.fov_deg = r.f32v();
            e.camera.active = r.u32v() != 0;
        }
        if (e.has_light) {
            e.light.color = r.vec3v();
            e.light.intensity = r.f32v();
            e.light.radius = r.f32v();
        }
        if (version >= 2) {
            if (e.has_animation) {
                e.animation.mesh_name = r.strv();
                e.animation.clip = r.strv();
                e.animation.time = r.f32v();
                e.animation.speed = r.f32v();
                e.animation.loop = r.u32v() != 0;
                e.animation.dual_quat = r.u32v() != 0;
            }
            if (e.has_instance_group) {
                e.instance_group.mesh_name = r.strv();
                const u32 icount = r.u32v();
                if (!r.ok || icount > 100000) return false;
                e.instance_group.transforms.resize(icount);
                for (u32 k = 0; k < icount && r.ok; ++k) {
                    for (int j = 0; j < 16; ++j) e.instance_group.transforms[k].m[j] = r.f32v();
                }
            }
            const u32 custom_count = r.u32v();
            if (!r.ok || custom_count > 1024) return false;
            e.custom_components.reserve(custom_count);
            for (u32 k = 0; k < custom_count && r.ok; ++k) {
                scene::CustomComponentBlob blob;
                blob.name = r.strv();
                blob.bytes = r.bytesv();
                e.custom_components.push_back(std::move(blob));
            }
        }
    }
    if (!r.ok || r.pos != r.size) return false;
    out = std::move(prefab);
    return true;
}

}  // namespace

bool encode_prefab(const Prefab &prefab, std::vector<u8> &out)
{
    out.clear();
    if (!prefab.valid() || prefab.entities.size() > kMaxPrefabEntities) return false;
    const std::vector<u8> payload = encode_payload(prefab);
    wr32(out, kPrefabMagic);
    wr32(out, kPrefabVersion);
    wr32(out, static_cast<u32>(payload.size()));
    wr32(out, resource::crc32_bytes(payload.data(), payload.size()));
    out.insert(out.end(), payload.begin(), payload.end());
    return true;
}

bool decode_prefab(const std::vector<u8> &bytes, Prefab &out)
{
    if (bytes.size() < 16) return false;
    Reader r{bytes.data(), bytes.size(), 0, true};
    const u32 magic = r.u32v();
    const u32 version = r.u32v();
    const u32 payload_size = r.u32v();
    const u32 crc = r.u32v();
    if (!r.ok || magic != kPrefabMagic || version < kPrefabMinVersion ||
        version > kPrefabVersion) {
        return false;
    }
    if (payload_size == 0 || static_cast<std::size_t>(payload_size) != bytes.size() - 16) {
        return false;
    }
    const std::vector<u8> payload(bytes.begin() + 16, bytes.end());
    if (resource::crc32_bytes(payload.data(), payload.size()) != crc) return false;
    return decode_payload(payload, version, out);
}

bool save_prefab(const std::string &path, const Prefab &prefab)
{
    std::vector<u8> bytes;
    if (!encode_prefab(prefab, bytes)) {
        log(LogLevel::Error, "prefab: failed to encode '%s'", path.c_str());
        return false;
    }
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) {
        log(LogLevel::Error, "prefab: failed to open '%s' for writing", path.c_str());
        return false;
    }
    f.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    f.flush();
    if (!f) return false;
    log(LogLevel::Info, "prefab: saved '%s' (%zu bytes, %zu entities)", path.c_str(), bytes.size(),
        prefab.entities.size());
    return true;
}

bool load_prefab(const std::string &path, Prefab &out)
{
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) {
        log(LogLevel::Error, "prefab: failed to open '%s'", path.c_str());
        return false;
    }
    const std::streamoff sz = f.tellg();
    if (sz <= 0) return false;
    std::vector<u8> bytes(static_cast<std::size_t>(sz));
    f.seekg(0, std::ios::beg);
    if (!f.read(reinterpret_cast<char *>(bytes.data()), sz)) return false;
    if (!decode_prefab(bytes, out)) {
        log(LogLevel::Error, "prefab: invalid or corrupt prefab '%s'", path.c_str());
        return false;
    }
    return true;
}

Prefab capture_prefab(const scene::Scene &scene, const std::vector<scene::EntityId> &ids,
                      const std::string &name)
{
    Prefab prefab;
    prefab.name = name;
    if (ids.empty()) return prefab;
    std::unordered_map<scene::EntityId, i32> index_of;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        if (scene.valid(ids[i]) && index_of.find(ids[i]) == index_of.end()) {
            index_of.emplace(ids[i], static_cast<i32>(i));
        }
    }
    if (index_of.empty()) return prefab;
    // 保持输入顺序，但过滤无效/重复 id
    std::vector<scene::EntityId> unique_ids;
    for (scene::EntityId id : ids) {
        if (!scene.valid(id)) continue;
        bool dup = false;
        for (scene::EntityId prev : unique_ids) {
            if (prev == id) {
                dup = true;
                break;
            }
        }
        if (dup) continue;
        unique_ids.push_back(id);
    }
    if (unique_ids.empty()) return prefab;
    index_of.clear();
    for (std::size_t i = 0; i < unique_ids.size(); ++i) {
        index_of.emplace(unique_ids[i], static_cast<i32>(i));
    }
    const ecs::World &w = scene.world();
    const scene::Transform *root_tr = w.get<scene::Transform>(unique_ids[0]);
    const vec3 root_pos = root_tr ? root_tr->position : vec3{};
    for (scene::EntityId id : unique_ids) {
        PrefabEntity e;
        if (const auto *n = w.get<scene::NameComponent>(id)) e.name = n->name;
        const scene::EntityId parent = w.parent_of(id);
        auto pit = index_of.find(parent);
        const bool has_parent_in_prefab = pit != index_of.end();
        if (has_parent_in_prefab) e.parent_index = pit->second;
        if (const auto *t = w.get<scene::Transform>(id)) {
            vec3 base = root_pos;
            if (has_parent_in_prefab) {
                if (const auto *pt = w.get<scene::Transform>(parent)) base = pt->position;
            }
            e.position = t->position - base;
            e.rotation_deg = t->rotation_deg;
            e.scale = t->scale;
        }
        if (const auto *m = w.get<scene::MeshRendererComponent>(id)) {
            e.has_mesh = true;
            e.mesh = *m;
        }
        if (const auto *c = w.get<scene::CameraComponent>(id)) {
            e.has_camera = true;
            e.camera = *c;
        }
        if (const auto *l = w.get<scene::PointLightComponent>(id)) {
            e.has_light = true;
            e.light = *l;
        }
        if (const auto *a = w.get<scene::AnimationComponent>(id)) {
            e.has_animation = true;
            e.animation = *a;
        }
        if (const auto *g = w.get<scene::InstanceGroupComponent>(id)) {
            e.has_instance_group = true;
            e.instance_group = *g;
        }
        scene.encode_custom_components(w, id, e.custom_components);
        prefab.entities.push_back(std::move(e));
    }
    return prefab;
}

std::vector<scene::EntityId> instantiate_prefab(scene::Scene &scene, const Prefab &prefab,
                                                const vec3 &offset,
                                                std::vector<scene::EntityId> *out_ids)
{
    std::vector<scene::EntityId> created;
    if (!prefab.valid()) {
        if (out_ids) out_ids->clear();
        return created;
    }
    created.reserve(prefab.entities.size());
    for (const PrefabEntity &e : prefab.entities) {
        const scene::EntityId id = scene.create_entity(e.name.c_str());
        if (id == scene::kInvalidEntity) continue;
        if (auto *tr = scene.get_transform(id)) {
            // 根实体平移到 offset；子实体位置为相对父实体的本地偏移，不叠加 offset
            tr->position = e.parent_index >= 0 ? e.position : e.position + offset;
            tr->rotation_deg = e.rotation_deg;
            tr->scale = e.scale;
        }
        if (e.has_mesh) *scene.get_mesh_renderer(id) = e.mesh;
        if (e.has_camera) *scene.get_camera(id) = e.camera;
        if (e.has_light) *scene.get_light(id) = e.light;
        if (e.has_animation) *scene.get_animation(id) = e.animation;
        if (e.has_instance_group) *scene.get_instance_group(id) = e.instance_group;
        if (!e.custom_components.empty()) {
            scene.decode_custom_components(scene.world(), id, e.custom_components);
        }
        created.push_back(id);
    }
    for (std::size_t i = 0; i < prefab.entities.size() && i < created.size(); ++i) {
        const i32 p = prefab.entities[i].parent_index;
        if (p >= 0 && static_cast<std::size_t>(p) < created.size()) {
            scene.set_parent(created[i], created[static_cast<std::size_t>(p)]);
        }
    }
    if (out_ids) *out_ids = created;
    log(LogLevel::Info, "prefab: instantiated '%s' (%zu entities) at (%.2f, %.2f, %.2f)",
        prefab.name.c_str(), created.size(), offset.x, offset.y, offset.z);
    return created;
}

}  // namespace octa::editor
