#pragma once

#include "resource/animated_mesh.h"
#include "resource/bsp_loader.h"
#include "resource/image.h"
#include "resource/obj_loader.h"
#include "resource/vfs.h"
#include "rhi/rhi.h"
#include "world/bih.h"

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace octa::resource {

struct TextureResource {
    std::string name;
    std::string vfs_path;
    std::string disk_path;
    rhi::TextureHandle handle = kInvalidHandle;
    ImageData image;
    rhi::TextureFormat format = rhi::TextureFormat::RGBA8;
    rhi::TextureFilter min_filter = rhi::TextureFilter::Linear;
    rhi::TextureFilter mag_filter = rhi::TextureFilter::Linear;
    rhi::TextureWrap wrap_u = rhi::TextureWrap::Repeat;
    rhi::TextureWrap wrap_v = rhi::TextureWrap::ClampToEdge;
    bool placeholder = false;
    u64 fingerprint = 0;
};

struct MeshResource {
    std::string name;
    std::string vfs_path;
    std::string disk_path;
    MeshData cpu;
    rhi::BufferHandle vbo = kInvalidHandle;
    rhi::BufferHandle ibo = kInvalidHandle;
    world::Bih bih;
    // .bsp 网格附带的解析数据（实体表/内嵌贴图）；其他格式为空
    std::shared_ptr<const BspData> bsp;
    u64 fingerprint = 0;
    u64 file_size = 0;
    i64 file_mtime = 0;
};

struct MaterialResource {
    std::string name;
    VSlot slot;
    std::string texture_name;   // 空表示无纹理
    rhi::TextureHandle texture = kInvalidHandle;
    // M9：可选法线贴图（延迟 G-buffer 法线映射）
    std::string normal_map_name;
    rhi::TextureHandle normal_texture = kInvalidHandle;
};

struct AnimatedMeshResource {
    std::string name;
    std::string vfs_path;
    std::string disk_path;
    AnimatedMeshData data;
    u64 fingerprint = 0;
};

// 单一所有权资源缓存：VFS + 图像解码 + OBJ + GPU 上传 + BIH + 占位回退 + 重载回滚。
// Scene 只保存资源名，不拥有 GPU 句柄。
class ResourceRegistry {
public:
    ResourceRegistry(rhi::Device &device, Vfs &vfs);
    ~ResourceRegistry();
    ResourceRegistry(const ResourceRegistry &) = delete;
    ResourceRegistry &operator=(const ResourceRegistry &) = delete;

    const TextureResource *get_or_load_texture(
        const std::string &name, const std::string &vfs_path,
        rhi::TextureFilter min_filter = rhi::TextureFilter::Linear,
        rhi::TextureFilter mag_filter = rhi::TextureFilter::Linear,
        rhi::TextureWrap wrap_u = rhi::TextureWrap::Repeat,
        rhi::TextureWrap wrap_v = rhi::TextureWrap::ClampToEdge);
    // 内存像素注册纹理原语（程序化纹理/BSP 内嵌贴图等无文件来源纹理）
    bool register_texture_pixels(
        const std::string &name, const ImageData &image,
        rhi::TextureFilter min_filter = rhi::TextureFilter::Linear,
        rhi::TextureFilter mag_filter = rhi::TextureFilter::Linear,
        rhi::TextureWrap wrap_u = rhi::TextureWrap::Repeat,
        rhi::TextureWrap wrap_v = rhi::TextureWrap::Repeat);
    const MeshResource *get_or_load_mesh(const std::string &name, const std::string &vfs_path);
    const MaterialResource *get_or_load_material(const std::string &name, const VSlot &slot);
    // 动画网格（MD2/MD3/MD5/IQM/SMD）：加载后同时注册为同名动态 MeshResource
    const AnimatedMeshResource *get_or_load_animated_mesh(const std::string &name,
                                                          const std::string &vfs_path);
    // 采样一帧并更新同名动态网格的 CPU 数据与 GPU 缓冲。
    // time：骨骼格式为秒；MD2 等顶点关键帧格式为帧号（给了 clip 时为 clip 内相对帧号）
    bool update_animated_mesh(const std::string &name, const std::string &clip,
                              f32 time, bool dual_quat = true);

    const TextureResource *find_texture(const std::string &name) const;
    const MeshResource *find_mesh(const std::string &name) const;
    const MaterialResource *find_material(const std::string &name) const;
    const AnimatedMeshResource *find_animated_mesh(const std::string &name) const;
    rhi::TextureHandle placeholder_texture() const { return placeholder_; }

    bool reload_texture(const std::string &name);
    bool reload_mesh(const std::string &name);
    // 基于 mtime+size+FNV-1a 轮询磁盘上的纹理/网格文件；返回是否发生成功重载
    bool poll_changes();
    u32 reload_count() const { return reload_count_; }
    u32 texture_count() const { return static_cast<u32>(textures_.size()); }
    u32 mesh_count() const { return static_cast<u32>(meshes_.size()); }
    u32 material_count() const { return static_cast<u32>(materials_.size()); }
    u32 animated_mesh_count() const { return static_cast<u32>(animated_meshes_.size()); }
    void clear();

private:
    bool load_texture_bytes(TextureResource &res, const std::vector<u8> &bytes,
                            rhi::TextureHandle &new_handle);
    bool load_mesh_bytes(MeshResource &res, const std::vector<u8> &bytes,
                         rhi::BufferHandle &new_vbo, rhi::BufferHandle &new_ibo);
    bool upload_dynamic_mesh(const std::string &name, const MeshData &frame);
    void ensure_placeholder();
    u64 file_fingerprint(const std::string &disk_path) const;
    bool resolve_mesh_key(const std::string &name, std::string &key) const;

    rhi::Device &device_;
    Vfs &vfs_;
    std::unordered_map<std::string, TextureResource> textures_;
    std::unordered_map<std::string, MeshResource> meshes_;
    // 同一 VFS 路径的别名：请求名 -> meshes_ 中的规范名（共享 CPU/GPU/BIH）
    std::unordered_map<std::string, std::string> mesh_aliases_;
    std::unordered_map<std::string, std::string> mesh_paths_;
    std::unordered_map<std::string, MaterialResource> materials_;
    std::unordered_map<std::string, AnimatedMeshResource> animated_meshes_;
    rhi::TextureHandle placeholder_ = kInvalidHandle;
    u32 reload_count_ = 0;
};

}  // namespace octa::resource
