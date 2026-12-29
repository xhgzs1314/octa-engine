#pragma once

#include "core/types.h"

namespace octa::rhi {

// 后端无关的资源句柄；具体实现层映射到 GLuint / VkHandle 等
using BufferHandle = Handle;
using ShaderHandle = Handle;
using TextureHandle = Handle;
using SamplerHandle = Handle;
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

// RGB8/RGBA8：8-bit 未压缩；RGBA16F/RGBA32F：浮点纹理（data 按 f32 RGBA 解释）；
// RGTC1_RED/RGTC2_RG：OpenGL 3.3 Core 压缩纹理（4x4 块，8/16 字节，data 为压缩块流）
enum class TextureFormat : u32 { RGB8, RGBA8, RGBA16F, RGBA32F, RGTC1_RED, RGTC2_RG };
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
    // 行主序像素数据；允许为空表示未初始化内容（压缩格式要求非空）
    const void *data = nullptr;
};

// 独立采样器对象：绑定到纹理单元后覆盖纹理自身的过滤/环绕参数
struct SamplerDesc {
    TextureFilter min_filter = TextureFilter::Linear;
    TextureFilter mag_filter = TextureFilter::Linear;
    TextureWrap wrap_u = TextureWrap::Repeat;
    TextureWrap wrap_v = TextureWrap::Repeat;
};

struct FramebufferDesc {
    u32 width = 0;
    u32 height = 0;
    TextureFormat color_format = TextureFormat::RGBA8;
    bool depth = true;
    // 1 = 普通纹理颜色附件；2/4/8 = 多重采样 renderbuffer 颜色附件（需 resolve_framebuffer）
    u32 samples = 1;
    // 测试钩子：故意不挂接附件，强制走 CheckFramebufferStatus != COMPLETE 失败/清理分支
    bool force_incomplete = false;
};

enum class ShaderStage : u32 { Vertex, Fragment, Compute };

struct ShaderDesc {
    ShaderStage stage = ShaderStage::Vertex;
    const char *source = nullptr;
};

// 顶点属性数据类型；*Norm 为归一化整数（shader 中读取为 [0,1] / [-1,1] 浮点）
enum class VertexAttribType : u32 {
    Float,
    Int,
    UInt,
    Byte,
    UByte,
    Short,
    UShort,
    ByteNorm,
    UByteNorm,
    ShortNorm,
    UShortNorm,
    IntNorm,
    UIntNorm,
};

struct VertexAttribute {
    u32 location = 0;
    u32 components = 3;  // 1..4
    u32 offset_bytes = 0;
    VertexAttribType type = VertexAttribType::Float;
    // 0 = 逐顶点（来自 bind_vertex_buffer 流）；>0 = 每 N 个实例推进一次（来自 bind_instance_buffer 流）
    u32 instance_divisor = 0;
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
    // 实例属性流步长；0 表示沿用 stride_bytes
    u32 instance_stride_bytes = 0;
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

    virtual SamplerHandle create_sampler(const SamplerDesc &desc) = 0;
    virtual void destroy_sampler(SamplerHandle h) = 0;

    // 离屏帧缓冲：普通目标颜色附件为内部拥有的纹理，可选深度 renderbuffer；
    // samples>1 时颜色附件为多重采样 renderbuffer（无颜色纹理句柄，需 resolve_framebuffer）
    virtual FramebufferHandle create_framebuffer(const FramebufferDesc &desc) = 0;
    virtual void destroy_framebuffer(FramebufferHandle h) = 0;
    // 绑定帧缓冲（kInvalidHandle 绑定默认帧缓冲）；viewport 由调用方设置
    virtual void bind_framebuffer(FramebufferHandle h) = 0;
    // 返回颜色附件纹理句柄，可用于 bind_texture；destroy_framebuffer 后失效；MSAA 目标返回 invalid
    virtual TextureHandle framebuffer_color_texture(FramebufferHandle h) = 0;
    // 将 MSAA framebuffer 的颜色解析到普通 framebuffer（要求同尺寸/同格式，src.samples>1，dst.samples==1）
    virtual bool resolve_framebuffer(FramebufferHandle src, FramebufferHandle dst) = 0;

    virtual void set_viewport(u32 x, u32 y, u32 width, u32 height) = 0;
    virtual void clear(f32 r, f32 g, f32 b, f32 a) = 0;

    virtual void bind_pipeline(PipelineHandle h) = 0;
    // 配置 pipeline 中 instance_divisor == 0 的顶点属性（顶点流）
    virtual void bind_vertex_buffer(BufferHandle h) = 0;
    // 配置 pipeline 中 instance_divisor > 0 的实例属性（实例流）；kInvalidHandle 解绑
    virtual void bind_instance_buffer(BufferHandle h) = 0;
    virtual void bind_index_buffer(BufferHandle h) = 0;
    // slot 从 0 开始；h 为 kInvalidHandle 时解绑该纹理单元
    virtual void bind_texture(u32 slot, TextureHandle h) = 0;
    // 绑定采样器对象到纹理单元；kInvalidHandle 解绑并回退到纹理自身参数
    virtual void bind_sampler(u32 slot, SamplerHandle h) = 0;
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
    virtual void draw_instanced(PrimitiveType type, u32 vertex_count, u32 instance_count) = 0;
    virtual void draw_indexed_instanced(PrimitiveType type, u32 index_count, IndexType index_type,
                                        u32 instance_count) = 0;

    // 从当前绑定的 framebuffer 读取 RGBA8 像素（左下原点）；out_size 必须 >= width*height*4
    virtual bool read_pixels(u32 x, u32 y, u32 width, u32 height, u8 *rgba_out, u32 out_size) = 0;
    // 读取 RGBA 浮点像素（用于 HDR/浮点 FBO 验证）；out_size_bytes 必须 >= width*height*16
    virtual bool read_pixels_f32(u32 x, u32 y, u32 width, u32 height, f32 *rgba_out,
                                 u32 out_size_bytes) = 0;
};

}  // namespace octa::rhi
