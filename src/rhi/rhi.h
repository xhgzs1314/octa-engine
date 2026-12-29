#pragma once

#include "core/types.h"

namespace octa::rhi {

// 后端无关的资源句柄；具体实现层映射到 GLuint / VkHandle 等
using BufferHandle = Handle;
using ShaderHandle = Handle;
using TextureHandle = Handle;
using PipelineHandle = Handle;
using FramebufferHandle = Handle;

enum class BufferType : u32 { Vertex, Index, Uniform };
enum class BufferUsage : u32 { Static, Dynamic, Stream };

struct BufferDesc {
    BufferType type = BufferType::Vertex;
    BufferUsage usage = BufferUsage::Static;
    u32 size_bytes = 0;
};

enum class IndexType : u32 { U16, U32 };

enum class TextureFormat : u32 { RGB8, RGBA8 };
enum class TextureFilter : u32 { Nearest, Linear };
enum class TextureWrap : u32 { Repeat, ClampToEdge };

struct TextureDesc {
    u32 width = 0;
    u32 height = 0;
    TextureFormat format = TextureFormat::RGBA8;
    TextureFilter min_filter = TextureFilter::Linear;
    TextureFilter mag_filter = TextureFilter::Linear;
    TextureWrap wrap_u = TextureWrap::Repeat;
    TextureWrap wrap_v = TextureWrap::Repeat;
    bool generate_mipmaps = false;
    // 行主序像素数据；允许为空表示未初始化内容
    const void *data = nullptr;
};

struct FramebufferDesc {
    u32 width = 0;
    u32 height = 0;
    TextureFormat color_format = TextureFormat::RGBA8;
    bool depth = true;
};

enum class ShaderStage : u32 { Vertex, Fragment, Compute };

struct ShaderDesc {
    ShaderStage stage = ShaderStage::Vertex;
    const char *source = nullptr;
};

struct VertexAttribute {
    u32 location = 0;
    u32 components = 3;  // 1..4，当前仅 f32
    u32 offset_bytes = 0;
};

struct UniformBlockBinding {
    const char *name = nullptr;
    u32 binding = 0;
};

struct PipelineDesc {
    ShaderHandle vertex_shader = kInvalidHandle;
    ShaderHandle fragment_shader = kInvalidHandle;
    const VertexAttribute *attributes = nullptr;
    u32 attribute_count = 0;
    u32 stride_bytes = 0;
    bool depth_test = true;
    bool depth_write = true;
    bool cull_back = false;
    bool blend = false;
    // 可选：把 shader uniform block 绑定到指定 binding point
    const UniformBlockBinding *uniform_blocks = nullptr;
    u32 uniform_block_count = 0;
};

enum class PrimitiveType : u32 { Triangles, TriangleStrip, Lines, Points };

// OpenGL 3.3 Core 为首个实现；接口不暴露 GL/Win32 类型，保留后续接 Vulkan 的余地
class Device {
public:
    virtual ~Device() = default;

    virtual bool init() = 0;
    virtual void shutdown() = 0;
    virtual const char *backend_name() const = 0;

    virtual BufferHandle create_buffer(const BufferDesc &desc, const void *data) = 0;
    // 在 offset_bytes 处更新 size_bytes 字节，要求不越界；data 非空
    virtual bool update_buffer(BufferHandle h, const void *data, u32 size_bytes, u32 offset_bytes) = 0;
    virtual void destroy_buffer(BufferHandle h) = 0;

    virtual ShaderHandle create_shader(const ShaderDesc &desc) = 0;
    virtual void destroy_shader(ShaderHandle h) = 0;

    virtual PipelineHandle create_pipeline(const PipelineDesc &desc) = 0;
    virtual void destroy_pipeline(PipelineHandle h) = 0;

    virtual TextureHandle create_texture(const TextureDesc &desc) = 0;
    virtual void destroy_texture(TextureHandle h) = 0;

    // 离屏帧缓冲：颜色附件为内部拥有的纹理，可选深度 renderbuffer
    virtual FramebufferHandle create_framebuffer(const FramebufferDesc &desc) = 0;
    virtual void destroy_framebuffer(FramebufferHandle h) = 0;
    // 绑定帧缓冲（kInvalidHandle 绑定默认帧缓冲）；viewport 由调用方设置
    virtual void bind_framebuffer(FramebufferHandle h) = 0;
    // 返回颜色附件纹理句柄，可用于 bind_texture；destroy_framebuffer 后失效
    virtual TextureHandle framebuffer_color_texture(FramebufferHandle h) = 0;

    virtual void set_viewport(u32 x, u32 y, u32 width, u32 height) = 0;
    virtual void clear(f32 r, f32 g, f32 b, f32 a) = 0;

    virtual void bind_pipeline(PipelineHandle h) = 0;
    virtual void bind_vertex_buffer(BufferHandle h) = 0;
    virtual void bind_index_buffer(BufferHandle h) = 0;
    // slot 从 0 开始；h 为 kInvalidHandle 时解绑该纹理单元
    virtual void bind_texture(u32 slot, TextureHandle h) = 0;
    // 绑定 uniform buffer 到指定 binding point；h 必须为 BufferType::Uniform，invalid 解绑
    virtual void bind_uniform_buffer(u32 binding, BufferHandle h) = 0;

    // 以下 uniform 设置接口均要求 h 为当前已绑定 pipeline
    virtual void set_uniform_i32(PipelineHandle h, const char *name, i32 value) = 0;
    virtual void set_uniform_f32(PipelineHandle h, const char *name, f32 value) = 0;
    virtual void set_uniform_vec3(PipelineHandle h, const char *name, f32 x, f32 y, f32 z) = 0;
    virtual void set_uniform_vec4(PipelineHandle h, const char *name, f32 x, f32 y, f32 z, f32 w) = 0;
    // 列主序 mat4
    virtual void set_uniform_mat4(PipelineHandle h, const char *name, const f32 *mat4_col_major) = 0;

    virtual void draw(PrimitiveType type, u32 vertex_count) = 0;
    virtual void draw_indexed(PrimitiveType type, u32 index_count, IndexType index_type) = 0;

    // 从当前绑定的 framebuffer 读取 RGBA8 像素（左下原点）；out_size 必须 >= width*height*4
    virtual bool read_pixels(u32 x, u32 y, u32 width, u32 height, u8 *rgba_out, u32 out_size) = 0;
};

}  // namespace octa::rhi
