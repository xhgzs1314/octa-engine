#include "resource/resource_registry.h"
#include "core/log.h"

#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <fstream>

namespace octa::resource {

namespace fs = std::filesystem;

namespace {

u64 fnv1a(const u8 *data, std::size_t size)
{
    u64 h = 1469598103934665603ull;
    for (std::size_t i = 0; i < size; ++i) {
        h ^= static_cast<u64>(data[i]);
        h *= 1099511628211ull;
    }
    return h;
}

bool read_disk_file(const std::string &path, std::vector<u8> &out)
{
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const std::streamoff sz = f.tellg();
    if (sz < 0) return false;
    out.resize(static_cast<std::size_t>(sz));
    f.seekg(0, std::ios::beg);
    if (sz > 0 && !f.read(reinterpret_cast<char *>(out.data()), sz)) return false;
    return true;
}

struct DiskStat {
    u64 size = 0;
    i64 mtime = 0;
    bool valid = false;
};

DiskStat stat_disk(const std::string &path)
{
    DiskStat st;
    if (path.empty()) return st;
    std::error_code ec;
    const fs::path p(path);
    if (!fs::is_regular_file(p, ec)) return st;
    const u64 size = fs::file_size(p, ec);
    if (ec) return st;
    const i64 mtime = static_cast<i64>(
        fs::last_write_time(p, ec).time_since_epoch().count());
    if (ec) return st;
    st.size = size;
    st.mtime = mtime;
    st.valid = true;
    return st;
}

u64 fingerprint_bytes_stat(const std::vector<u8> &bytes, const DiskStat &st)
{
    u64 h = fnv1a(bytes.data(), bytes.size());
    h ^= st.size * 1099511628211ull;
    h ^= static_cast<u64>(st.mtime) * 1099511628211ull;
    return h;
}

}  // namespace

ResourceRegistry::ResourceRegistry(rhi::Device &device, Vfs &vfs)
    : device_(device), vfs_(vfs)
{
    ensure_placeholder();
}

ResourceRegistry::~ResourceRegistry()
{
    clear();
}

void ResourceRegistry::ensure_placeholder()
{
    if (placeholder_ != kInvalidHandle) return;
    ImageData img;
    img.width = 8;
    img.height = 8;
    img.channels = 4;
    img.pitch = 32;
    img.data.resize(8 * 32);
    for (u32 y = 0; y < 8; ++y) {
        for (u32 x = 0; x < 8; ++x) {
            const bool on = ((x / 2) + (y / 2)) % 2 == 0;
            u8 *p = img.data.data() + y * 32 + x * 4;
            p[0] = on ? 220 : 32;
            p[1] = on ? 40 : 32;
            p[2] = on ? 220 : 32;
            p[3] = 255;
        }
    }
    rhi::TextureDesc desc;
    desc.width = img.width;
    desc.height = img.height;
    desc.format = rhi::TextureFormat::RGBA8;
    desc.data = img.data.data();
    placeholder_ = device_.create_texture(desc);
    if (placeholder_ == kInvalidHandle) {
        log(LogLevel::Error, "resource: failed to create placeholder texture");
    }
}

u64 ResourceRegistry::file_fingerprint(const std::string &disk_path) const
{
    if (disk_path.empty()) return 0;
    std::vector<u8> bytes;
    if (!read_disk_file(disk_path, bytes)) return 0;
    const DiskStat st = stat_disk(disk_path);
    if (!st.valid) return 0;
    return fingerprint_bytes_stat(bytes, st);
}

bool ResourceRegistry::resolve_mesh_key(const std::string &name, std::string &key) const
{
    if (meshes_.find(name) != meshes_.end()) {
        key = name;
        return true;
    }
    auto alias = mesh_aliases_.find(name);
    if (alias != mesh_aliases_.end() && meshes_.find(alias->second) != meshes_.end()) {
        key = alias->second;
        return true;
    }
    return false;
}

bool ResourceRegistry::load_texture_bytes(TextureResource &res, const std::vector<u8> &bytes,
                                           rhi::TextureHandle &new_handle)
{
    new_handle = kInvalidHandle;
    ImageData img;
    if (!decode_image(bytes, res.vfs_path, img)) {
        log(LogLevel::Error, "resource: failed to decode texture '%s'", res.vfs_path.c_str());
        return false;
    }
    rhi::TextureDesc desc;
    desc.width = img.width;
    desc.height = img.height;
    desc.format = rhi::TextureFormat::RGBA8;
    desc.min_filter = res.min_filter;
    desc.mag_filter = res.mag_filter;
    desc.wrap_u = res.wrap_u;
    desc.wrap_v = res.wrap_v;
    desc.generate_mipmaps = true;
    desc.data = img.data.data();
    new_handle = device_.create_texture(desc);
    if (new_handle == kInvalidHandle) return false;
    res.image = std::move(img);
    res.format = rhi::TextureFormat::RGBA8;
    return true;
}

bool ResourceRegistry::load_mesh_bytes(MeshResource &res, const std::vector<u8> &bytes,
                                       rhi::BufferHandle &new_vbo, rhi::BufferHandle &new_ibo)
{
    new_vbo = kInvalidHandle;
    new_ibo = kInvalidHandle;
    MeshData cpu;
    std::shared_ptr<const BspData> bsp;
    const bool is_bsp = res.vfs_path.size() >= 4 &&
                        res.vfs_path.compare(res.vfs_path.size() - 4, 4, ".bsp") == 0;
    if (is_bsp) {
        std::unique_ptr<BspData> parsed(new BspData());
        std::string err;
        if (!load_bsp(bytes.data(), bytes.size(), *parsed, err)) {
            log(LogLevel::Error, "resource: failed to parse bsp '%s': %s", res.vfs_path.c_str(),
                err.c_str());
            return false;
        }
        cpu = std::move(parsed->geometry);
        bsp = std::move(parsed);
    } else if (!load_obj(bytes, cpu)) {
        log(LogLevel::Error, "resource: failed to parse mesh '%s'", res.vfs_path.c_str());
        return false;
    }
    if (!cpu.valid()) {
        log(LogLevel::Error, "resource: mesh '%s' has no geometry", res.vfs_path.c_str());
        return false;
    }
    rhi::BufferDesc vbo_desc;
    vbo_desc.type = rhi::BufferType::Vertex;
    vbo_desc.usage = rhi::BufferUsage::Static;
    vbo_desc.size_bytes = static_cast<u32>(cpu.vertices.size() * sizeof(ObjVertex));
    new_vbo = device_.create_buffer(vbo_desc, cpu.vertices.data());
    if (new_vbo == kInvalidHandle) return false;

    rhi::BufferDesc ibo_desc;
    ibo_desc.type = rhi::BufferType::Index;
    ibo_desc.usage = rhi::BufferUsage::Static;
    ibo_desc.size_bytes = static_cast<u32>(cpu.indices.size() * sizeof(u32));
    new_ibo = device_.create_buffer(ibo_desc, cpu.indices.data());
    if (new_ibo == kInvalidHandle) {
        device_.destroy_buffer(new_vbo);
        new_vbo = kInvalidHandle;
        return false;
    }
    world::BihMeshView view;
    view.vertices = reinterpret_cast<const u8 *>(cpu.vertices.data());
    view.vertex_stride = sizeof(ObjVertex);
    view.pos_offset = static_cast<u32>(offsetof(ObjVertex, pos));
    view.indices = cpu.indices.data();
    view.tri_count = static_cast<u32>(cpu.indices.size() / 3);
    world::Bih bih;
    if (!bih.build(view)) {
        device_.destroy_buffer(new_ibo);
        device_.destroy_buffer(new_vbo);
        new_ibo = kInvalidHandle;
        new_vbo = kInvalidHandle;
        return false;
    }
    res.cpu = std::move(cpu);
    res.bih = std::move(bih);
    res.bsp = std::move(bsp);
    return true;
}

bool ResourceRegistry::register_texture_pixels(const std::string &name, const ImageData &image,
                                               rhi::TextureFilter min_filter,
                                               rhi::TextureFilter mag_filter,
                                               rhi::TextureWrap wrap_u, rhi::TextureWrap wrap_v)
{
    ensure_placeholder();
    if (name.empty() || !image.valid()) return false;
    auto it = textures_.find(name);
    if (it != textures_.end() && !it->second.placeholder && it->second.handle != kInvalidHandle) {
        return true;  // 已有有效纹理
    }
    rhi::TextureDesc desc;
    desc.width = image.width;
    desc.height = image.height;
    desc.format = rhi::TextureFormat::RGBA8;
    desc.min_filter = min_filter;
    desc.mag_filter = mag_filter;
    desc.wrap_u = wrap_u;
    desc.wrap_v = wrap_v;
    desc.generate_mipmaps = true;
    desc.data = image.data.data();
    const rhi::TextureHandle handle = device_.create_texture(desc);
    if (handle == kInvalidHandle) {
        log(LogLevel::Error, "resource: failed to upload pixels for texture '%s'", name.c_str());
        return false;
    }
    TextureResource res;
    res.name = name;
    res.vfs_path = name;
    res.handle = handle;
    res.image = image;
    res.min_filter = min_filter;
    res.mag_filter = mag_filter;
    res.wrap_u = wrap_u;
    res.wrap_v = wrap_v;
    if (it != textures_.end() && it->second.handle != kInvalidHandle &&
        it->second.handle != placeholder_) {
        device_.destroy_texture(it->second.handle);
    }
    textures_[name] = std::move(res);
    return true;
}

const TextureResource *ResourceRegistry::get_or_load_texture(
    const std::string &name, const std::string &vfs_path,
    rhi::TextureFilter min_filter, rhi::TextureFilter mag_filter,
    rhi::TextureWrap wrap_u, rhi::TextureWrap wrap_v)
{
    ensure_placeholder();
    auto it = textures_.find(name);
    if (it != textures_.end() && !it->second.placeholder) return &it->second;

    std::vector<u8> bytes;
    std::string resolved;
    if (!vfs_.read_file(vfs_path, bytes, &resolved)) {
        log(LogLevel::Warn, "resource: texture '%s' (%s) missing, using placeholder",
            name.c_str(), vfs_path.c_str());
        const auto pit = textures_.find(name);
        if (pit != textures_.end() && pit->second.handle != kInvalidHandle &&
            pit->second.handle != placeholder_) {
            device_.destroy_texture(pit->second.handle);
        }
        TextureResource res;
        res.name = name;
        res.vfs_path = vfs_path;
        res.handle = placeholder_;
        res.placeholder = true;
        textures_[name] = std::move(res);
        return &textures_[name];
    }
    TextureResource res;
    res.name = name;
    res.vfs_path = vfs_path;
    res.disk_path = resolved.find('!') == std::string::npos ? resolved : std::string();
    res.min_filter = min_filter;
    res.mag_filter = mag_filter;
    res.wrap_u = wrap_u;
    res.wrap_v = wrap_v;
    const DiskStat tex_stat = stat_disk(res.disk_path);
    res.fingerprint = fingerprint_bytes_stat(bytes, tex_stat);
    rhi::TextureHandle new_handle = kInvalidHandle;
    if (!load_texture_bytes(res, bytes, new_handle)) {
        log(LogLevel::Warn, "resource: texture '%s' decode failed, using placeholder",
            name.c_str());
        if (it != textures_.end() && it->second.handle != kInvalidHandle &&
            it->second.handle != placeholder_) {
            device_.destroy_texture(it->second.handle);
        }
        res.image.clear();
        res.handle = placeholder_;
        res.placeholder = true;
        textures_[name] = std::move(res);
        return &textures_[name];
    }
    res.handle = new_handle;
    if (it != textures_.end() && it->second.handle != kInvalidHandle &&
        it->second.handle != placeholder_) {
        device_.destroy_texture(it->second.handle);
    }
    textures_[name] = std::move(res);
    return &textures_[name];
}

const MeshResource *ResourceRegistry::get_or_load_mesh(const std::string &name,
                                                        const std::string &vfs_path)
{
    // 1) 同名/别名命中：仅 stat 一致即直接复用，不重复读盘、解析或上传
    std::string key;
    if (resolve_mesh_key(name, key)) {
        MeshResource &res = meshes_[key];
        if (res.disk_path.empty()) return &res;
        const DiskStat st = stat_disk(res.disk_path);
        if (!st.valid) return &res;
        if (st.size == res.file_size && st.mtime == res.file_mtime) return &res;
        if (!reload_mesh(key)) return &res;
        return &res;
    }

    // 2) 不同请求名但同一 VFS 路径：解析到规范资源并建立别名
    std::string resolved;
    if (!vfs_.resolve(vfs_path, resolved)) {
        log(LogLevel::Error, "resource: mesh '%s' (%s) not found", name.c_str(),
            vfs_path.c_str());
        return nullptr;
    }
    const bool packed = resolved.find('!') != std::string::npos;
    const std::string disk_path = packed ? std::string() : resolved;
    auto path_it = mesh_paths_.find(resolved);
    if (path_it != mesh_paths_.end()) {
        auto canon_it = meshes_.find(path_it->second);
        if (canon_it != meshes_.end()) {
            MeshResource &canon = canon_it->second;
            if (!disk_path.empty()) {
                const DiskStat st = stat_disk(disk_path);
                if (st.valid && (st.size != canon.file_size || st.mtime != canon.file_mtime)) {
                    if (!reload_mesh(path_it->second)) return nullptr;
                }
            }
            mesh_aliases_[name] = path_it->second;
            return &canon;
        }
    }

    // 3) 首次载入：单次读盘 + 与 stat 合并的指纹
    std::vector<u8> bytes;
    std::string read_resolved;
    if (!vfs_.read_file(vfs_path, bytes, &read_resolved)) {
        log(LogLevel::Error, "resource: mesh '%s' (%s) not found", name.c_str(),
            vfs_path.c_str());
        return nullptr;
    }
    const std::string disk = read_resolved.find('!') == std::string::npos
        ? read_resolved : std::string();
    const DiskStat st = stat_disk(disk);
    const u64 fp = fingerprint_bytes_stat(bytes, st);
    MeshResource res;
    res.name = name;
    res.vfs_path = vfs_path;
    res.disk_path = disk;
    res.fingerprint = fp;
    res.file_size = st.size;
    res.file_mtime = st.mtime;
    rhi::BufferHandle vbo = kInvalidHandle, ibo = kInvalidHandle;
    if (!load_mesh_bytes(res, bytes, vbo, ibo)) return nullptr;
    res.vbo = vbo;
    res.ibo = ibo;
    meshes_[name] = std::move(res);
    mesh_paths_[read_resolved] = name;
    return &meshes_[name];
}

const MaterialResource *ResourceRegistry::get_or_load_material(const std::string &name,
                                                                const VSlot &slot)
{
    MaterialResource res;
    res.name = name;
    res.slot = slot;
    res.texture_name = slot.texture;
    if (!slot.texture.empty()) {
        const TextureResource *tex = get_or_load_texture(slot.texture, slot.texture,
            rhi::TextureFilter::Linear, rhi::TextureFilter::Linear,
            slot.wrap_u, slot.wrap_v);
        res.texture = tex ? tex->handle : placeholder_;
    }
    res.normal_map_name = slot.normal_map;
    if (!slot.normal_map.empty()) {
        const TextureResource *ntex = get_or_load_texture(slot.normal_map, slot.normal_map,
            rhi::TextureFilter::Linear, rhi::TextureFilter::Linear,
            rhi::TextureWrap::Repeat, rhi::TextureWrap::ClampToEdge);
        res.normal_texture = ntex ? ntex->handle : kInvalidHandle;
    }
    materials_[name] = std::move(res);
    return &materials_[name];
}

bool ResourceRegistry::upload_dynamic_mesh(const std::string &name, const MeshData &frame)
{
    if (!frame.valid()) return false;
    auto it = meshes_.find(name);
    const u32 vbo_bytes = static_cast<u32>(frame.vertices.size() * sizeof(ObjVertex));
    const u32 ibo_bytes = static_cast<u32>(frame.indices.size() * sizeof(u32));
    rhi::BufferHandle vbo = kInvalidHandle, ibo = kInvalidHandle;
    bool reuse = false;
    if (it != meshes_.end() && it->second.vbo != kInvalidHandle &&
        it->second.ibo != kInvalidHandle &&
        it->second.cpu.vertices.size() == frame.vertices.size() &&
        it->second.cpu.indices.size() == frame.indices.size()) {
        vbo = it->second.vbo;
        ibo = it->second.ibo;
        if (!device_.update_buffer(vbo, frame.vertices.data(), vbo_bytes, 0)) return false;
        if (!device_.update_buffer(ibo, frame.indices.data(), ibo_bytes, 0)) return false;
        reuse = true;
    } else {
        rhi::BufferDesc vd;
        vd.type = rhi::BufferType::Vertex;
        vd.usage = rhi::BufferUsage::Dynamic;
        vd.size_bytes = vbo_bytes;
        vbo = device_.create_buffer(vd, frame.vertices.data());
        if (vbo == kInvalidHandle) return false;
        rhi::BufferDesc id;
        id.type = rhi::BufferType::Index;
        id.usage = rhi::BufferUsage::Static;
        id.size_bytes = ibo_bytes;
        ibo = device_.create_buffer(id, frame.indices.data());
        if (ibo == kInvalidHandle) {
            device_.destroy_buffer(vbo);
            return false;
        }
    }
    world::Bih bih;
    if (!bih.build(frame.view())) {
        if (!reuse) {
            device_.destroy_buffer(ibo);
            device_.destroy_buffer(vbo);
        }
        return false;
    }
    if (it != meshes_.end() && !reuse) {
        device_.destroy_buffer(it->second.ibo);
        device_.destroy_buffer(it->second.vbo);
    }
    MeshResource &res = meshes_[name];
    res.name = name;
    res.cpu = frame;
    res.vbo = vbo;
    res.ibo = ibo;
    res.bih = std::move(bih);
    return true;
}

const AnimatedMeshResource *ResourceRegistry::get_or_load_animated_mesh(
    const std::string &name, const std::string &vfs_path)
{
    auto cached = animated_meshes_.find(name);
    if (cached != animated_meshes_.end()) return &cached->second;
    std::vector<u8> bytes;
    std::string resolved;
    if (!vfs_.read_file(vfs_path, bytes, &resolved)) {
        log(LogLevel::Error, "resource: animated mesh '%s' (%s) not found", name.c_str(),
            vfs_path.c_str());
        return nullptr;
    }
    AnimFormat fmt = detect_anim_format(bytes, vfs_path);
    if (fmt == AnimFormat::Md5 && vfs_path.size() > 8 &&
        vfs_path.compare(vfs_path.size() - 8, 8, ".md5mesh") == 0) {
        const std::string anim_path = vfs_path.substr(0, vfs_path.size() - 8) + ".md5anim";
        std::vector<u8> anim_bytes;
        if (vfs_.read_file(anim_path, anim_bytes)) {
            bytes.push_back('\n');
            bytes.insert(bytes.end(), anim_bytes.begin(), anim_bytes.end());
        }
    }
    AnimatedMeshData data;
    if (!load_animated_mesh(fmt, bytes, data)) {
        log(LogLevel::Error, "resource: failed to parse animated mesh '%s' (%s)",
            name.c_str(), vfs_path.c_str());
        return nullptr;
    }
    MeshData frame;
    if (!sample_animated_mesh(data, "", 0.0f, frame) ||
        !upload_dynamic_mesh(name, frame)) {
        log(LogLevel::Error, "resource: failed to upload animated mesh '%s'", name.c_str());
        return nullptr;
    }
    AnimatedMeshResource res;
    res.name = name;
    res.vfs_path = vfs_path;
    res.disk_path = resolved.find('!') == std::string::npos ? resolved : std::string();
    res.fingerprint = file_fingerprint(res.disk_path);
    res.data = std::move(data);
    animated_meshes_[name] = std::move(res);
    return &animated_meshes_[name];
}

bool ResourceRegistry::update_animated_mesh(const std::string &name, const std::string &clip,
                                            f32 time, bool dual_quat)
{
    auto it = animated_meshes_.find(name);
    if (it == animated_meshes_.end()) return false;
    MeshData frame;
    if (!sample_animated_mesh(it->second.data, clip, time, frame, dual_quat)) return false;
    return upload_dynamic_mesh(name, frame);
}

const AnimatedMeshResource *ResourceRegistry::find_animated_mesh(const std::string &name) const
{
    auto it = animated_meshes_.find(name);
    return it == animated_meshes_.end() ? nullptr : &it->second;
}

const TextureResource *ResourceRegistry::find_texture(const std::string &name) const
{
    auto it = textures_.find(name);
    return it == textures_.end() ? nullptr : &it->second;
}

const MeshResource *ResourceRegistry::find_mesh(const std::string &name) const
{
    std::string key;
    if (!resolve_mesh_key(name, key)) return nullptr;
    auto it = meshes_.find(key);
    return it == meshes_.end() ? nullptr : &it->second;
}

const MaterialResource *ResourceRegistry::find_material(const std::string &name) const
{
    auto it = materials_.find(name);
    return it == materials_.end() ? nullptr : &it->second;
}

bool ResourceRegistry::reload_texture(const std::string &name)
{
    auto it = textures_.find(name);
    if (it == textures_.end()) return false;
    TextureResource &res = it->second;
    if (res.disk_path.empty()) {
        log(LogLevel::Warn, "resource: texture '%s' has no disk source (packed read-only)",
            name.c_str());
        return false;
    }
    std::vector<u8> bytes;
    if (!read_disk_file(res.disk_path, bytes)) {
        log(LogLevel::Error, "resource: reload texture '%s' failed to read '%s'",
            name.c_str(), res.disk_path.c_str());
        return false;
    }
    const u64 new_fp = fingerprint_bytes_stat(bytes, stat_disk(res.disk_path));
    rhi::TextureHandle new_handle = kInvalidHandle;
    TextureResource candidate = res;
    if (!load_texture_bytes(candidate, bytes, new_handle)) {
        log(LogLevel::Error, "resource: reload texture '%s' failed; keeping previous handle",
            name.c_str());
        if (new_handle != kInvalidHandle) device_.destroy_texture(new_handle);
        return false;
    }
    const rhi::TextureHandle old_handle = res.handle;
    res = std::move(candidate);
    res.handle = new_handle;
    res.fingerprint = new_fp;
    res.placeholder = false;
    if (old_handle != kInvalidHandle && old_handle != placeholder_ &&
        old_handle != new_handle) {
        device_.destroy_texture(old_handle);
    }
    ++reload_count_;
    log(LogLevel::Info, "resource: reloaded texture '%s' (%ux%u)",
        name.c_str(), res.image.width, res.image.height);
    // 同步引用该纹理的材质句柄
    for (auto &kv : materials_) {
        if (kv.second.texture_name == name) kv.second.texture = new_handle;
        if (kv.second.normal_map_name == name) kv.second.normal_texture = new_handle;
    }
    return true;
}

bool ResourceRegistry::reload_mesh(const std::string &name)
{
    std::string key;
    if (!resolve_mesh_key(name, key)) return false;
    auto it = meshes_.find(key);
    if (it == meshes_.end()) return false;
    MeshResource &res = it->second;
    if (res.disk_path.empty()) return false;
    std::vector<u8> bytes;
    if (!read_disk_file(res.disk_path, bytes)) return false;
    const DiskStat st = stat_disk(res.disk_path);
    const u64 new_fp = fingerprint_bytes_stat(bytes, st);
    MeshResource candidate = res;
    rhi::BufferHandle vbo = kInvalidHandle, ibo = kInvalidHandle;
    if (!load_mesh_bytes(candidate, bytes, vbo, ibo)) {
        log(LogLevel::Error, "resource: reload mesh '%s' failed; keeping previous buffers",
            name.c_str());
        if (ibo != kInvalidHandle) device_.destroy_buffer(ibo);
        if (vbo != kInvalidHandle) device_.destroy_buffer(vbo);
        return false;
    }
    const rhi::BufferHandle old_vbo = res.vbo, old_ibo = res.ibo;
    res = std::move(candidate);
    res.vbo = vbo;
    res.ibo = ibo;
    res.fingerprint = new_fp;
    res.file_size = st.size;
    res.file_mtime = st.mtime;
    if (old_ibo != kInvalidHandle && old_ibo != ibo) device_.destroy_buffer(old_ibo);
    if (old_vbo != kInvalidHandle && old_vbo != vbo) device_.destroy_buffer(old_vbo);
    ++reload_count_;
    log(LogLevel::Info, "resource: reloaded mesh '%s' (%zu verts, %zu tris)",
        res.name.c_str(), res.cpu.vertices.size(), res.cpu.indices.size() / 3);
    return true;
}

bool ResourceRegistry::poll_changes()
{
    bool any = false;
    for (auto &kv : textures_) {
        TextureResource &res = kv.second;
        if (res.placeholder || res.disk_path.empty()) continue;
        const u64 fp = file_fingerprint(res.disk_path);
        if (fp == 0 || fp == res.fingerprint) continue;
        if (reload_texture(kv.first)) any = true;
        else res.fingerprint = fp;  // 避免每帧重试坏文件
    }
    for (auto &kv : meshes_) {
        MeshResource &res = kv.second;
        if (res.disk_path.empty()) continue;
        const u64 fp = file_fingerprint(res.disk_path);
        if (fp == 0 || fp == res.fingerprint) continue;
        if (reload_mesh(kv.first)) any = true;
        else res.fingerprint = fp;
    }
    return any;
}

void ResourceRegistry::clear()
{
    materials_.clear();
    for (auto &kv : meshes_) {
        if (kv.second.ibo != kInvalidHandle) device_.destroy_buffer(kv.second.ibo);
        if (kv.second.vbo != kInvalidHandle) device_.destroy_buffer(kv.second.vbo);
    }
    meshes_.clear();
    mesh_aliases_.clear();
    mesh_paths_.clear();
    animated_meshes_.clear();
    for (auto &kv : textures_) {
        if (kv.second.handle != kInvalidHandle && kv.second.handle != placeholder_) {
            device_.destroy_texture(kv.second.handle);
        }
    }
    textures_.clear();
    if (placeholder_ != kInvalidHandle) {
        device_.destroy_texture(placeholder_);
        placeholder_ = kInvalidHandle;
    }
}

}  // namespace octa::resource
