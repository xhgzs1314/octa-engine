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
using OcclusionQueryHandle = Handle;
using GpuTimerHandle = Handle;

enum class BufferType : u32 { Vertex, Index, Uniform };
enum class BufferUsage : u32 { Static, Dynamic, Stream };

struct BufferDesc {
    BufferType type = BufferType::Vertex;
    BufferUsage usage = BufferUsage::Static;
    u32 size_bytes = 0;
};

enum class IndexType : u32 { U16, U32 };

// RGB8/RGBA8：8-bit 未压缩；RGBA16F/RGBA32F：浮点纹理（data 按 f32 RGBA 解释）；
// RGTC1_RED/RGTC2_RG：OpenGL 3.3 Core 压缩纹理（4x4 块，8/16 字节，data 为压缩块流）；
// BC1_RGB/BC3_RGBA：S3TC/DXT1/DXT5 压缩纹理（4x4 块，8/16 字节，可由 texcodec::encode 产出）；
// BC7_RGBA：BPTC 压缩纹理（4x4 块，16 字节）；ASTC_4x4_RGBA：ASTC LDR 4x4（16 字节）；
// Depth24：24 位深度纹理（不可作为颜色附件，可用作可采样深度附件/阴影贴图）
enum class TextureFormat : u32 {
    RGB8, RGBA8, RGBA16F, RGBA32F, RGTC1_RED, RGTC2_RG, BC1_RGB, BC3_RGBA, Depth24,
    BC7_RGBA, ASTC_4x4_RGBA
};
enum class TextureFilter : u32 { Nearest, Linear };
enum class TextureWrap : u32 { Repeat, ClampToEdge };

// 可选：压缩格式在 GL 扩展不可用时的显式 CPU 解码回退（不改变 supports_texture_format 的原生能力结果）。
// 回调把 width*height 个 4x4 压缩块解码为行主序 RGBA8（width*height*4 字节）；返回 false 拒绝。
using CpuTextureDecodeFn = bool (*)(u32 width, u32 height, const u8 *block_data, u8 *rgba_out,
                                    void *user);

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
    // 非空时：压缩格式在驱动不支持时可显式回退为 CPU 解码后的 RGBA8 上传（默认空=明确拒绝）
    CpuTextureDecodeFn cpu_decode = nullptr;
    void *cpu_decode_user = nullptr;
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
    // M9 多渲染目标：颜色附件数量（0=深度专用，1=仅 color_format，2..4=附件 0 用
    // color_format，附件 i 用 color_formats[i]）；MRT 与 MSAA 组合不支持
    u32 color_attachment_count = 1;
    TextureFormat color_formats[4] = {TextureFormat::RGBA8, TextureFormat::RGBA8,
                                      TextureFormat::RGBA8, TextureFormat::RGBA8};
    // M9 深度纹理附件：depth_texture=true 时创建内部 Depth24 纹理并暴露 framebuffer_depth_texture
    bool depth_texture = false;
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

// 混合模式：None=禁用混合；Alpha=SRC_ALPHA/ONE_MINUS_SRC_ALPHA；
// Additive=SRC_ALPHA/ONE；Premultiplied=ONE/ONE_MINUS_SRC_ALPHA；Multiply=DST_COLOR/ZERO
enum class BlendMode : u32 { None, Alpha, Additive, Premultiplied, Multiply };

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
    // 兼容字段：true 等效 Alpha 混合；blend_mode 非 None 时优先按 blend_mode 执行
    bool blend = false;
    BlendMode blend_mode = BlendMode::None;
    // 点精灵：启用后由顶点/几何着色器写 gl_PointSize（GL_PROGRAM_POINT_SIZE）
    bool point_size_from_shader = false;
    // Transform feedback 捕获 varying 名称（必须在 link 前指定）；count>0 时启用捕获
    const char *const *transform_feedback_varyings = nullptr;
    u32 transform_feedback_varying_count = 0;
    // true=交错输出（GL_INTERLEAVED_ATTRIBS）；false=分离输出（GL_SEPARATE_ATTRIBS）
    bool transform_feedback_interleaved = true;
    // 可选：把 shader uniform block 绑定到指定 binding point
    const UniformBlockBinding *uniform_blocks = nullptr;
    u32 uniform_block_count = 0;
};

enum class PrimitiveType : u32 { Triangles, TriangleStrip, Lines, Points };
enum class TransformFeedbackPrimitive : u32 { Points, Lines, Triangles };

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
    // 从 GPU buffer 回读字节到 CPU：offset + size 不得越界；out 非空、size_bytes > 0
    virtual bool read_buffer(BufferHandle h, void *out, u32 size_bytes, u32 offset_bytes) = 0;
    virtual void destroy_buffer(BufferHandle h) = 0;

    virtual ShaderHandle create_shader(const ShaderDesc &desc) = 0;
    virtual void destroy_shader(ShaderHandle h) = 0;

    virtual PipelineHandle create_pipeline(const PipelineDesc &desc) = 0;
    virtual void destroy_pipeline(PipelineHandle h) = 0;

    virtual TextureHandle create_texture(const TextureDesc &desc) = 0;
    virtual void destroy_texture(TextureHandle h) = 0;
    // 查询后端对指定纹理格式（含压缩格式扩展）的支持能力；未初始化为 false
    virtual bool supports_texture_format(TextureFormat format) const = 0;

    virtual SamplerHandle create_sampler(const SamplerDesc &desc) = 0;
    virtual void destroy_sampler(SamplerHandle h) = 0;

    // 离屏帧缓冲：普通目标颜色附件为内部拥有的纹理，可选深度 renderbuffer；
    // samples>1 时颜色附件为多重采样 renderbuffer（无颜色纹理句柄，需 resolve_framebuffer）
    virtual FramebufferHandle create_framebuffer(const FramebufferDesc &desc) = 0;
    virtual void destroy_framebuffer(FramebufferHandle h) = 0;
    // 绑定帧缓冲（kInvalidHandle 绑定默认帧缓冲）；viewport 由调用方设置
    virtual void bind_framebuffer(FramebufferHandle h) = 0;
    // 返回颜色附件纹理句柄，可用于 bind_texture；destroy_framebuffer 后失效；MSAA 目标返回 invalid
    // attachment 为颜色附件索引（MRT：0..color_attachment_count-1）
    virtual TextureHandle framebuffer_color_texture(FramebufferHandle h, u32 attachment = 0) = 0;
    // 返回深度纹理附件句柄（仅 FramebufferDesc::depth_texture=true 时有效）
    virtual TextureHandle framebuffer_depth_texture(FramebufferHandle h) = 0;
    // 将 MSAA framebuffer 的颜色解析到普通 framebuffer（要求同尺寸/同格式，src.samples>1，dst.samples==1）
    virtual bool resolve_framebuffer(FramebufferHandle src, FramebufferHandle dst) = 0;

    virtual void set_viewport(u32 x, u32 y, u32 width, u32 height) = 0;
    virtual void clear(f32 r, f32 g, f32 b, f32 a) = 0;
    // 仅清除深度缓冲（颜色保留）；用于同一 framebuffer 上的二次相机视角叠加
    virtual bool clear_depth() = 0;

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
    // index_offset_bytes 为索引缓冲内字节偏移（供 submesh 分段绘制）
    virtual void draw_indexed(PrimitiveType type, u32 index_count, IndexType index_type,
                              u32 index_offset_bytes = 0) = 0;
    virtual void draw_instanced(PrimitiveType type, u32 vertex_count, u32 instance_count) = 0;
    virtual void draw_indexed_instanced(PrimitiveType type, u32 index_count, IndexType index_type,
                                        u32 instance_count, u32 index_offset_bytes = 0) = 0;

    // Transform feedback：须已绑定声明了捕获 varyings 的 pipeline；capture 须为 Vertex/Stream 缓冲。
    // begin 成功后由后续 draw 系列触发捕获，end 结束并解绑。
    virtual bool begin_transform_feedback(BufferHandle capture,
                                          TransformFeedbackPrimitive primitive) = 0;
    virtual void end_transform_feedback() = 0;
    // 光栅化丢弃开关（Transform Feedback 仅模拟场景）；调用方负责关闭
    virtual void set_rasterizer_discard(bool enabled) = 0;
    // 设备支持的最大点精灵像素尺寸（GL_ALIASED_POINT_SIZE_RANGE 上限）；未初始化返回 0
    virtual f32 max_point_size() const = 0;

    // 从当前绑定的 framebuffer 读取 RGBA8 像素（左下原点）；out_size 必须 >= width*height*4
    virtual bool read_pixels(u32 x, u32 y, u32 width, u32 height, u8 *rgba_out, u32 out_size) = 0;
    // 读取 RGBA 浮点像素（用于 HDR/浮点 FBO 验证）；out_size_bytes 必须 >= width*height*16
    virtual bool read_pixels_f32(u32 x, u32 y, u32 width, u32 height, f32 *rgba_out,
                                 u32 out_size_bytes) = 0;

    // 遮挡查询：统计 begin..end 之间实际通过深度测试的样本数
    virtual OcclusionQueryHandle create_occlusion_query() = 0;
    virtual void destroy_occlusion_query(OcclusionQueryHandle h) = 0;
    virtual bool begin_occlusion_query(OcclusionQueryHandle h) = 0;
    virtual bool end_occlusion_query(OcclusionQueryHandle h) = 0;
    // 查询结果已就绪且句柄有效时返回 true 并写入 samples_out；未就绪返回 false（非错误）
    virtual bool occlusion_query_result(OcclusionQueryHandle h, u32 &samples_out) = 0;

    // GPU 计时查询（GL_TIME_ELAPSED）：begin..end 之间的 GPU 耗时（毫秒，非负）
    virtual GpuTimerHandle create_gpu_timer() = 0;
    virtual void destroy_gpu_timer(GpuTimerHandle h) = 0;
    virtual bool begin_gpu_timer(GpuTimerHandle h) = 0;
    virtual bool end_gpu_timer(GpuTimerHandle h) = 0;
    // 结果就绪返回 true 并写入 ms_out；未结束/未就绪/非法句柄返回 false
    virtual bool gpu_timer_result_ms(GpuTimerHandle h, f32 &ms_out) = 0;
    // 非阻塞查询：结果已就绪返回 true 并写 ms_out；尚未就绪返回 false（不阻塞、不报错）；
    // 非法/未结束/无结果句柄仍返回 false 并记录错误
    virtual bool gpu_timer_result_ms_nonblocking(GpuTimerHandle h, f32 &ms_out) = 0;
};

}  // namespace octa::rhi
