#include "rhi/gl/gl_device.h"

#include "core/log.h"
#include "rhi/gl/gl_loader.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#ifndef GL_COMPRESSED_RGB_S3TC_DXT1_EXT
#define GL_COMPRESSED_RGB_S3TC_DXT1_EXT 0x83F0
#endif
#ifndef GL_COMPRESSED_RGBA_S3TC_DXT5_EXT
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83F3
#endif
#ifndef GL_COMPRESSED_RGBA_BPTC_UNORM
#define GL_COMPRESSED_RGBA_BPTC_UNORM 0x8E8C
#endif
#ifndef GL_COMPRESSED_RGBA_ASTC_4x4_KHR
#define GL_COMPRESSED_RGBA_ASTC_4x4_KHR 0x93B0
#endif
#ifndef GL_PROGRAM_POINT_SIZE
#define GL_PROGRAM_POINT_SIZE 0x8642
#endif
#ifndef GL_RASTERIZER_DISCARD
#define GL_RASTERIZER_DISCARD 0x8C89
#endif
#ifndef GL_TRANSFORM_FEEDBACK_BUFFER
#define GL_TRANSFORM_FEEDBACK_BUFFER 0x8C8E
#endif
#ifndef GL_INTERLEAVED_ATTRIBS
#define GL_INTERLEAVED_ATTRIBS 0x8C8C
#endif
#ifndef GL_SEPARATE_ATTRIBS
#define GL_SEPARATE_ATTRIBS 0x8C8D
#endif
#ifndef GL_ALIASED_POINT_SIZE_RANGE
#define GL_ALIASED_POINT_SIZE_RANGE 0x846D
#endif

namespace octa::rhi {

namespace {

bool check_gl_error(const char *where)
{
    gl::GLFunctions &api = gl::gl();
    GLenum err = api.GetError();
    if (err == GL_NO_ERROR) return true;
    log(LogLevel::Warn, "OpenGL error 0x%04X during %s", static_cast<unsigned>(err), where);
    while (api.GetError() != GL_NO_ERROR) {
    }
    return false;
}

std::string trim_log(std::string s)
{
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) {
        s.pop_back();
    }
    return s;
}

std::string get_shader_info_log(GLuint shader)
{
    gl::GLFunctions &api = gl::gl();
    GLint len = 0;
    api.GetShaderiv(shader, GL_INFO_LOG_LENGTH, &len);
    if (len <= 1) return {};
    std::vector<GLchar> buf(static_cast<std::size_t>(len) + 1, '\0');
    GLsizei written = 0;
    api.GetShaderInfoLog(shader, len, &written, buf.data());
    std::string s(buf.data(), written > 0 ? static_cast<std::size_t>(written) : 0);
    return trim_log(std::move(s));
}

std::string get_program_info_log(GLuint program)
{
    gl::GLFunctions &api = gl::gl();
    GLint len = 0;
    api.GetProgramiv(program, GL_INFO_LOG_LENGTH, &len);
    if (len <= 1) return {};
    std::vector<GLchar> buf(static_cast<std::size_t>(len) + 1, '\0');
    GLsizei written = 0;
    api.GetProgramInfoLog(program, len, &written, buf.data());
    std::string s(buf.data(), written > 0 ? static_cast<std::size_t>(written) : 0);
    return trim_log(std::move(s));
}

GLenum to_gl_buffer_target(BufferType type)
{
    switch (type) {
    case BufferType::Index:
        return GL_ELEMENT_ARRAY_BUFFER;
    case BufferType::Uniform:
        return GL_UNIFORM_BUFFER;
    case BufferType::Vertex:
    default:
        return GL_ARRAY_BUFFER;
    }
}

GLenum to_gl_buffer_usage(BufferUsage usage)
{
    switch (usage) {
    case BufferUsage::Dynamic:
        return GL_DYNAMIC_DRAW;
    case BufferUsage::Stream:
        return GL_STREAM_DRAW;
    case BufferUsage::Static:
    default:
        return GL_STATIC_DRAW;
    }
}

GLenum to_gl_primitive(PrimitiveType type)
{
    switch (type) {
    case PrimitiveType::TriangleStrip:
        return GL_TRIANGLE_STRIP;
    case PrimitiveType::Lines:
        return GL_LINES;
    case PrimitiveType::Points:
        return GL_POINTS;
    case PrimitiveType::Triangles:
    default:
        return GL_TRIANGLES;
    }
}

GLenum to_gl_index_type(IndexType type)
{
    return type == IndexType::U32 ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT;
}

GLint to_gl_filter(TextureFilter filter)
{
    return filter == TextureFilter::Nearest ? GL_NEAREST : GL_LINEAR;
}

GLint to_gl_mip_filter(TextureFilter filter)
{
    return filter == TextureFilter::Nearest ? GL_NEAREST_MIPMAP_NEAREST : GL_LINEAR_MIPMAP_LINEAR;
}

GLint to_gl_wrap(TextureWrap wrap)
{
    return wrap == TextureWrap::ClampToEdge ? GL_CLAMP_TO_EDGE : GL_REPEAT;
}

u32 attrib_type_size(VertexAttribType type)
{
    switch (type) {
    case VertexAttribType::Byte:
    case VertexAttribType::UByte:
    case VertexAttribType::ByteNorm:
    case VertexAttribType::UByteNorm:
        return 1;
    case VertexAttribType::Short:
    case VertexAttribType::UShort:
    case VertexAttribType::ShortNorm:
    case VertexAttribType::UShortNorm:
        return 2;
    case VertexAttribType::Float:
    case VertexAttribType::Int:
    case VertexAttribType::UInt:
    case VertexAttribType::IntNorm:
    case VertexAttribType::UIntNorm:
    default:
        return 4;
    }
}

bool attrib_type_valid(VertexAttribType type)
{
    return static_cast<u32>(type) <= static_cast<u32>(VertexAttribType::UIntNorm);
}

// 返回 false 表示需要 glVertexAttribIPointer（纯整数属性，不做归一化转换）
bool attrib_type_to_gl(VertexAttribType type, GLenum &gl_type, GLboolean &normalized)
{
    normalized = GL_FALSE;
    switch (type) {
    case VertexAttribType::Float:
        gl_type = GL_FLOAT;
        return true;
    case VertexAttribType::Int:
        gl_type = GL_INT;
        return false;
    case VertexAttribType::UInt:
        gl_type = GL_UNSIGNED_INT;
        return false;
    case VertexAttribType::Byte:
        gl_type = GL_BYTE;
        return true;
    case VertexAttribType::UByte:
        gl_type = GL_UNSIGNED_BYTE;
        return true;
    case VertexAttribType::Short:
        gl_type = GL_SHORT;
        return true;
    case VertexAttribType::UShort:
        gl_type = GL_UNSIGNED_SHORT;
        return true;
    case VertexAttribType::ByteNorm:
        gl_type = GL_BYTE;
        normalized = GL_TRUE;
        return true;
    case VertexAttribType::UByteNorm:
        gl_type = GL_UNSIGNED_BYTE;
        normalized = GL_TRUE;
        return true;
    case VertexAttribType::ShortNorm:
        gl_type = GL_SHORT;
        normalized = GL_TRUE;
        return true;
    case VertexAttribType::UShortNorm:
        gl_type = GL_UNSIGNED_SHORT;
        normalized = GL_TRUE;
        return true;
    case VertexAttribType::IntNorm:
        gl_type = GL_INT;
        normalized = GL_TRUE;
        return true;
    case VertexAttribType::UIntNorm:
        gl_type = GL_UNSIGNED_INT;
        normalized = GL_TRUE;
        return true;
    default:
        gl_type = GL_FLOAT;
        return true;
    }
}

bool is_renderable_color_format(TextureFormat format)
{
    switch (format) {
    case TextureFormat::RGB8:
    case TextureFormat::RGBA8:
    case TextureFormat::RGBA16F:
    case TextureFormat::RGBA32F:
        return true;
    default:
        return false;
    }
}

template <typename Slot>
u32 alloc_slot(std::vector<Slot> &slots, std::vector<u32> &free_indices)
{
    if (!free_indices.empty()) {
        u32 idx = free_indices.back();
        free_indices.pop_back();
        return idx + 1;
    }
    slots.emplace_back();
    return static_cast<u32>(slots.size());
}

template <typename Slot>
bool slot_alive(const std::vector<Slot> &slots, Handle h)
{
    return h != kInvalidHandle && static_cast<std::size_t>(h) <= slots.size() &&
           slots[h - 1].alive;
}

class GLDevice final : public Device {
public:
    ~GLDevice() override { shutdown(); }

    bool init() override
    {
        if (initialized_) return true;

        std::string missing;
        if (!gl::load_gl_functions(missing)) {
            log(LogLevel::Error, "failed to load required OpenGL functions: %s", missing.c_str());
            return false;
        }

        gl::GLFunctions &api = gl::gl();
        auto gl_string = [&api](GLenum name) -> const char * {
            const GLubyte *s = api.GetString(name);
            return s ? reinterpret_cast<const char *>(s) : "(null)";
        };

        const char *exts = gl_string(GL_EXTENSIONS);
        s3tc_supported_ = exts && std::strstr(exts, "GL_EXT_texture_compression_s3tc") != nullptr;
        bptc_supported_ = exts &&
            (std::strstr(exts, "GL_ARB_texture_compression_bptc") != nullptr ||
             std::strstr(exts, "GL_EXT_texture_compression_bptc") != nullptr);
        astc_ldr_supported_ = exts &&
            (std::strstr(exts, "GL_KHR_texture_compression_astc_ldr") != nullptr ||
             std::strstr(exts, "GL_OES_texture_compression_astc") != nullptr);

        GLint major = 0;
        GLint minor = 0;
        api.GetIntegerv(GL_MAJOR_VERSION, &major);
        api.GetIntegerv(GL_MINOR_VERSION, &minor);
        if (major < 3 || (major == 3 && minor < 3)) {
            log(LogLevel::Error, "OpenGL 3.3 Core required, got %d.%d (%s)",
                static_cast<int>(major), static_cast<int>(minor), gl_string(GL_VERSION));
            return false;
        }

        GLint max_units = 0;
        GLint max_size = 0;
        GLint max_ubo_bindings = 0;
        GLint max_vertex_attribs = 0;
        GLint max_samples = 0;
        GLint max_color_attachments = 0;
        GLint max_draw_buffers = 0;
        api.GetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &max_units);
        api.GetIntegerv(GL_MAX_TEXTURE_SIZE, &max_size);
        api.GetIntegerv(GL_MAX_UNIFORM_BUFFER_BINDINGS, &max_ubo_bindings);
        api.GetIntegerv(GL_MAX_VERTEX_ATTRIBS, &max_vertex_attribs);
        api.GetIntegerv(GL_MAX_SAMPLES, &max_samples);
        api.GetIntegerv(GL_MAX_COLOR_ATTACHMENTS, &max_color_attachments);
        api.GetIntegerv(GL_MAX_DRAW_BUFFERS, &max_draw_buffers);
        max_texture_units_ = max_units > 0 ? static_cast<u32>(max_units) : 1u;
        max_texture_size_ = max_size > 0 ? static_cast<u32>(max_size) : 2048u;
        max_uniform_buffer_bindings_ =
            max_ubo_bindings > 0 ? static_cast<u32>(max_ubo_bindings) : 1u;
        max_vertex_attribs_ =
            max_vertex_attribs > 0 ? static_cast<u32>(max_vertex_attribs) : 16u;
        max_samples_ = max_samples > 0 ? static_cast<u32>(max_samples) : 1u;
        const u32 ca = max_color_attachments > 0 ? static_cast<u32>(max_color_attachments) : 1u;
        const u32 db = max_draw_buffers > 0 ? static_cast<u32>(max_draw_buffers) : 1u;
        max_color_attachments_ = std::min<u32>(4u, std::min(ca, db));
        bound_samplers_.assign(max_texture_units_, kInvalidHandle);

        GLfloat point_range[2] = {1.0f, 1.0f};
        api.GetFloatv(GL_POINT_SIZE_RANGE, point_range);
        const GLenum point_err = api.GetError();
        if (point_err != GL_NO_ERROR || !(point_range[1] >= 1.0f)) {
            while (api.GetError() != GL_NO_ERROR) {
            }
            GLfloat alt_range[2] = {1.0f, 1.0f};
            api.GetFloatv(GL_ALIASED_POINT_SIZE_RANGE, alt_range);
            if (api.GetError() == GL_NO_ERROR && alt_range[1] >= 1.0f) {
                point_range[1] = alt_range[1];
            }
        }
        max_point_size_ = point_range[1] >= 1.0f ? point_range[1] : 1.0f;
        while (api.GetError() != GL_NO_ERROR) {
        }
        // Core Profile 下必须绑定 VAO 才能安全操作 ELEMENT_ARRAY_BUFFER；
        // scratch VAO 作为未绑定管线时的默认 VAO
        api.GenVertexArrays(1, &scratch_vao_);
        if (scratch_vao_ == 0 || !check_gl_error("init/scratch_vao")) {
            if (scratch_vao_ != 0) {
                api.DeleteVertexArrays(1, &scratch_vao_);
                scratch_vao_ = 0;
            }
            log(LogLevel::Error, "init: failed to create internal VAO");
            return false;
        }
        api.BindVertexArray(scratch_vao_);
        api.Enable(GL_DEPTH_TEST);
        api.DepthFunc(GL_LESS);
        api.DepthMask(GL_TRUE);
        api.Disable(GL_BLEND);
        api.Disable(GL_CULL_FACE);
        api.Disable(GL_RASTERIZER_DISCARD);
        api.Disable(GL_PROGRAM_POINT_SIZE);

        initialized_ = true;
        log(LogLevel::Info, "GL device initialized: %s | %s | GL %s | GLSL %s",
            gl_string(GL_VENDOR), gl_string(GL_RENDERER), gl_string(GL_VERSION),
            gl_string(GL_SHADING_LANGUAGE_VERSION));
        log(LogLevel::Debug,
            "GL limits: max_texture_size=%u max_texture_units=%u max_ubo_bindings=%u max_vertex_attribs=%u max_samples=%u max_color_attachments=%u max_point_size=%.1f",
            static_cast<unsigned>(max_texture_size_), static_cast<unsigned>(max_texture_units_),
            static_cast<unsigned>(max_uniform_buffer_bindings_),
            static_cast<unsigned>(max_vertex_attribs_), static_cast<unsigned>(max_samples_),
            static_cast<unsigned>(max_color_attachments_), static_cast<double>(max_point_size_));
        return true;
    }

    void shutdown() override
    {
        if (!initialized_) return;
        gl::GLFunctions &api = gl::gl();
        if (tf_active_) {
            api.EndTransformFeedback();
            api.BindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, 0);
            tf_active_ = false;
            tf_capture_ = kInvalidHandle;
        }
        api.Disable(GL_RASTERIZER_DISCARD);
        api.Disable(GL_PROGRAM_POINT_SIZE);
        api.UseProgram(0);
        api.BindVertexArray(0);
        api.BindFramebuffer(GL_FRAMEBUFFER, 0);
        for (u32 i = 0; i < max_texture_units_; ++i) {
            api.BindSampler(i, 0);
        }
        if (active_query_ != kInvalidHandle) {
            api.EndQuery(GL_SAMPLES_PASSED);
            active_query_ = kInvalidHandle;
        }
        if (active_timer_ != kInvalidHandle) {
            api.EndQuery(GL_TIME_ELAPSED);
            active_timer_ = kInvalidHandle;
        }
        for (QuerySlot &q : queries_) {
            if (q.alive) {
                api.DeleteQueries(1, &q.id);
                q.active = false;
            }
        }
        for (TimerSlot &t : timers_) {
            if (t.alive) {
                api.DeleteQueries(1, &t.id);
                t.active = false;
            }
        }
        for (PipelineSlot &p : pipelines_) {
            if (p.alive) {
                api.DeleteProgram(p.program);
                api.DeleteVertexArrays(1, &p.vao);
            }
        }
        for (ShaderSlot &s : shaders_) {
            if (s.alive) api.DeleteShader(s.id);
        }
        for (FramebufferSlot &f : framebuffers_) {
            if (f.alive) {
                api.DeleteFramebuffers(1, &f.fbo);
                if (f.rbo != 0) api.DeleteRenderbuffers(1, &f.rbo);
                if (f.color_rbo != 0) api.DeleteRenderbuffers(1, &f.color_rbo);
            }
        }
        for (SamplerSlot &s : samplers_) {
            if (s.alive) api.DeleteSamplers(1, &s.id);
        }
        for (TextureSlot &t : textures_) {
            if (t.alive) api.DeleteTextures(1, &t.id);
        }
        for (BufferSlot &b : buffers_) {
            if (b.alive) api.DeleteBuffers(1, &b.id);
        }
        if (scratch_vao_ != 0) {
            api.DeleteVertexArrays(1, &scratch_vao_);
            scratch_vao_ = 0;
        }
        while (api.GetError() != GL_NO_ERROR) {
        }
        pipelines_.clear();
        pipeline_free_.clear();
        queries_.clear();
        query_free_.clear();
        timers_.clear();
        timer_free_.clear();
        shaders_.clear();
        shader_free_.clear();
        framebuffers_.clear();
        framebuffer_free_.clear();
        samplers_.clear();
        sampler_free_.clear();
        bound_samplers_.clear();
        textures_.clear();
        texture_free_.clear();
        buffers_.clear();
        buffer_free_.clear();
        current_pipeline_ = kInvalidHandle;
        bound_vertex_buffer_ = kInvalidHandle;
        bound_instance_buffer_ = kInvalidHandle;
        bound_index_buffer_ = kInvalidHandle;
        bound_framebuffer_ = kInvalidHandle;
        active_texture_unit_ = 0;
        active_query_ = kInvalidHandle;
        active_timer_ = kInvalidHandle;
        initialized_ = false;
    }

    const char *backend_name() const override { return "OpenGL 3.3 Core"; }

    BufferHandle create_buffer(const BufferDesc &desc, const void *data) override
    {
        if (!initialized_) {
            log(LogLevel::Error, "create_buffer: device not initialized");
            return kInvalidHandle;
        }
        if (desc.size_bytes == 0) {
            log(LogLevel::Error, "create_buffer: size_bytes must be > 0");
            return kInvalidHandle;
        }
        gl::GLFunctions &api = gl::gl();
        GLenum target = to_gl_buffer_target(desc.type);
        GLenum usage = to_gl_buffer_usage(desc.usage);
        const bool is_element = (target == GL_ELEMENT_ARRAY_BUFFER);
        const GLuint prev_vao = is_element ? current_vao() : 0;
        if (is_element) api.BindVertexArray(scratch_vao_);
        GLuint id = 0;
        api.GenBuffers(1, &id);
        if (id == 0) {
            log(LogLevel::Error, "create_buffer: glGenBuffers failed");
            if (is_element) api.BindVertexArray(prev_vao);
            return kInvalidHandle;
        }
        api.BindBuffer(target, id);
        api.BufferData(target, static_cast<GLsizeiptr>(desc.size_bytes), data, usage);
        api.BindBuffer(target, 0);
        if (is_element) api.BindVertexArray(prev_vao);
        if (!check_gl_error("create_buffer")) {
            api.DeleteBuffers(1, &id);
            return kInvalidHandle;
        }
        u32 h = alloc_slot(buffers_, buffer_free_);
        buffers_[h - 1] = BufferSlot{id, desc.type, desc.size_bytes, true};
        return h;
    }

    bool update_buffer(BufferHandle h, const void *data, u32 size_bytes, u32 offset_bytes) override
    {
        if (!initialized_) {
            log(LogLevel::Error, "update_buffer: device not initialized");
            return false;
        }
        if (!slot_alive(buffers_, h)) {
            log(LogLevel::Error, "update_buffer: invalid handle %u", static_cast<unsigned>(h));
            return false;
        }
        if (!data) {
            log(LogLevel::Error, "update_buffer: null data");
            return false;
        }
        if (size_bytes == 0) {
            log(LogLevel::Error, "update_buffer: size_bytes must be > 0");
            return false;
        }
        BufferSlot &slot = buffers_[h - 1];
        if (static_cast<u64>(offset_bytes) + static_cast<u64>(size_bytes) >
            static_cast<u64>(slot.size_bytes)) {
            log(LogLevel::Error, "update_buffer: range [%u, %u) exceeds buffer size %u",
                static_cast<unsigned>(offset_bytes),
                static_cast<unsigned>(offset_bytes + size_bytes),
                static_cast<unsigned>(slot.size_bytes));
            return false;
        }
        gl::GLFunctions &api = gl::gl();
        GLenum target = to_gl_buffer_target(slot.type);
        const bool is_element = (target == GL_ELEMENT_ARRAY_BUFFER);
        // 元素缓冲绑定属于 VAO 状态：用 scratch VAO 承载更新，避免破坏当前管线 VAO
        const GLuint prev_vao = is_element ? current_vao() : 0;
        if (is_element) api.BindVertexArray(scratch_vao_);
        api.BindBuffer(target, slot.id);
        api.BufferSubData(target, static_cast<GLintptr>(offset_bytes),
                          static_cast<GLsizeiptr>(size_bytes), data);
        api.BindBuffer(target, 0);
        if (is_element) api.BindVertexArray(prev_vao);
        return check_gl_error("update_buffer");
    }

    bool read_buffer(BufferHandle h, void *out, u32 size_bytes, u32 offset_bytes) override
    {
        if (!initialized_) {
            log(LogLevel::Error, "read_buffer: device not initialized");
            return false;
        }
        if (!slot_alive(buffers_, h)) {
            log(LogLevel::Error, "read_buffer: invalid handle %u", static_cast<unsigned>(h));
            return false;
        }
        if (!out) {
            log(LogLevel::Error, "read_buffer: null output");
            return false;
        }
        if (size_bytes == 0) {
            log(LogLevel::Error, "read_buffer: size_bytes must be > 0");
            return false;
        }
        BufferSlot &slot = buffers_[h - 1];
        if (static_cast<u64>(offset_bytes) + static_cast<u64>(size_bytes) >
            static_cast<u64>(slot.size_bytes)) {
            log(LogLevel::Error, "read_buffer: range [%u, %u) exceeds buffer size %u",
                static_cast<unsigned>(offset_bytes),
                static_cast<unsigned>(offset_bytes + size_bytes),
                static_cast<unsigned>(slot.size_bytes));
            return false;
        }
        gl::GLFunctions &api = gl::gl();
        const GLenum target = to_gl_buffer_target(slot.type);
        const bool is_element = target == GL_ELEMENT_ARRAY_BUFFER;
        const GLuint prev_vao = is_element ? current_vao() : 0;
        if (is_element) api.BindVertexArray(scratch_vao_);
        api.BindBuffer(target, slot.id);
        api.GetBufferSubData(target, static_cast<GLintptr>(offset_bytes),
                             static_cast<GLsizeiptr>(size_bytes), out);
        api.BindBuffer(target, 0);
        if (is_element) api.BindVertexArray(prev_vao);
        return check_gl_error("read_buffer");
    }

    void destroy_buffer(BufferHandle h) override
    {
        if (!slot_alive(buffers_, h)) {
            log(LogLevel::Warn, "destroy_buffer: invalid handle %u", static_cast<unsigned>(h));
            return;
        }
        BufferSlot &slot = buffers_[h - 1];
        gl::gl().DeleteBuffers(1, &slot.id);
        slot = BufferSlot{};
        buffer_free_.push_back(h - 1);
        if (bound_vertex_buffer_ == h) bound_vertex_buffer_ = kInvalidHandle;
        if (bound_instance_buffer_ == h) bound_instance_buffer_ = kInvalidHandle;
        if (bound_index_buffer_ == h) bound_index_buffer_ = kInvalidHandle;
    }

    ShaderHandle create_shader(const ShaderDesc &desc) override
    {
        if (!initialized_) {
            log(LogLevel::Error, "create_shader: device not initialized");
            return kInvalidHandle;
        }
        if (!desc.source || !*desc.source) {
            log(LogLevel::Error, "create_shader: empty shader source");
            return kInvalidHandle;
        }
        GLenum stage = 0;
        switch (desc.stage) {
        case ShaderStage::Vertex:
            stage = GL_VERTEX_SHADER;
            break;
        case ShaderStage::Fragment:
            stage = GL_FRAGMENT_SHADER;
            break;
        case ShaderStage::Compute:
        default:
            log(LogLevel::Error, "create_shader: compute shader unsupported on OpenGL 3.3 Core backend");
            return kInvalidHandle;
        }

        gl::GLFunctions &api = gl::gl();
        GLuint id = api.CreateShader(stage);
        if (id == 0) {
            log(LogLevel::Error, "create_shader: glCreateShader failed");
            return kInvalidHandle;
        }
        const GLchar *src = desc.source;
        api.ShaderSource(id, 1, &src, nullptr);
        api.CompileShader(id);
        GLint compiled = 0;
        api.GetShaderiv(id, GL_COMPILE_STATUS, &compiled);
        std::string info = get_shader_info_log(id);
        if (!compiled) {
            log(LogLevel::Error, "shader compile failed (%s): %s",
                desc.stage == ShaderStage::Vertex ? "vertex" : "fragment",
                info.empty() ? "(no log)" : info.c_str());
            api.DeleteShader(id);
            check_gl_error("create_shader/compile");
            return kInvalidHandle;
        }
        if (!info.empty()) {
            log(LogLevel::Debug, "shader compile info: %s", info.c_str());
        }
        if (!check_gl_error("create_shader")) {
            api.DeleteShader(id);
            return kInvalidHandle;
        }
        u32 h = alloc_slot(shaders_, shader_free_);
        shaders_[h - 1] = ShaderSlot{id, desc.stage, true};
        return h;
    }

    void destroy_shader(ShaderHandle h) override
    {
        if (!slot_alive(shaders_, h)) {
            log(LogLevel::Warn, "destroy_shader: invalid handle %u", static_cast<unsigned>(h));
            return;
        }
        ShaderSlot &slot = shaders_[h - 1];
        gl::gl().DeleteShader(slot.id);
        slot = ShaderSlot{};
        shader_free_.push_back(h - 1);
    }

    PipelineHandle create_pipeline(const PipelineDesc &desc) override
    {
        if (!initialized_) {
            log(LogLevel::Error, "create_pipeline: device not initialized");
            return kInvalidHandle;
        }
        if (!slot_alive(shaders_, desc.vertex_shader) ||
            shaders_[desc.vertex_shader - 1].stage != ShaderStage::Vertex) {
            log(LogLevel::Error, "create_pipeline: invalid vertex shader handle");
            return kInvalidHandle;
        }
        if (!slot_alive(shaders_, desc.fragment_shader) ||
            shaders_[desc.fragment_shader - 1].stage != ShaderStage::Fragment) {
            log(LogLevel::Error, "create_pipeline: invalid fragment shader handle");
            return kInvalidHandle;
        }
        if (desc.attribute_count > 0) {
            if (!desc.attributes || desc.stride_bytes == 0) {
                log(LogLevel::Error, "create_pipeline: invalid vertex layout");
                return kInvalidHandle;
            }
            for (u32 i = 0; i < desc.attribute_count; ++i) {
                const VertexAttribute &a = desc.attributes[i];
                if (a.location >= max_vertex_attribs_) {
                    log(LogLevel::Error,
                        "create_pipeline: attribute %u location %u exceeds max vertex attribs %u",
                        static_cast<unsigned>(i), static_cast<unsigned>(a.location),
                        static_cast<unsigned>(max_vertex_attribs_));
                    return kInvalidHandle;
                }
                if (!attrib_type_valid(a.type)) {
                    log(LogLevel::Error, "create_pipeline: attribute %u has invalid type",
                        static_cast<unsigned>(i));
                    return kInvalidHandle;
                }
                if (a.components < 1 || a.components > 4) {
                    log(LogLevel::Error, "create_pipeline: attribute %u components out of range [1,4]",
                        static_cast<unsigned>(i));
                    return kInvalidHandle;
                }
                const u32 stride = a.instance_divisor > 0
                    ? (desc.instance_stride_bytes > 0 ? desc.instance_stride_bytes : desc.stride_bytes)
                    : desc.stride_bytes;
                const u64 attr_end = static_cast<u64>(a.offset_bytes) +
                                     static_cast<u64>(attrib_type_size(a.type)) * a.components;
                if (attr_end > static_cast<u64>(stride)) {
                    log(LogLevel::Error,
                        "create_pipeline: attribute %u (type size %u x %u at offset %u) exceeds stride %u",
                        static_cast<unsigned>(i), static_cast<unsigned>(attrib_type_size(a.type)),
                        static_cast<unsigned>(a.components), static_cast<unsigned>(a.offset_bytes),
                        static_cast<unsigned>(stride));
                    return kInvalidHandle;
                }
            }
        }
        if (desc.uniform_block_count > 0) {
            if (!desc.uniform_blocks) {
                log(LogLevel::Error, "create_pipeline: missing uniform block binding array");
                return kInvalidHandle;
            }
            for (u32 i = 0; i < desc.uniform_block_count; ++i) {
                const UniformBlockBinding &ub = desc.uniform_blocks[i];
                if (!ub.name || !*ub.name) {
                    log(LogLevel::Error, "create_pipeline: uniform block %u has empty name",
                        static_cast<unsigned>(i));
                    return kInvalidHandle;
                }
                if (ub.binding >= max_uniform_buffer_bindings_) {
                    log(LogLevel::Error,
                        "create_pipeline: uniform block '%s' binding %u exceeds max %u",
                        ub.name, static_cast<unsigned>(ub.binding),
                        static_cast<unsigned>(max_uniform_buffer_bindings_));
                    return kInvalidHandle;
                }
            }
        }

        const bool has_tf = desc.transform_feedback_varying_count > 0;
        if (has_tf) {
            if (!desc.transform_feedback_varyings) {
                log(LogLevel::Error, "create_pipeline: missing transform feedback varying names");
                return kInvalidHandle;
            }
            for (u32 i = 0; i < desc.transform_feedback_varying_count; ++i) {
                if (!desc.transform_feedback_varyings[i] ||
                    !desc.transform_feedback_varyings[i][0]) {
                    log(LogLevel::Error,
                        "create_pipeline: transform feedback varying %u name is empty",
                        static_cast<unsigned>(i));
                    return kInvalidHandle;
                }
            }
        }

        gl::GLFunctions &api = gl::gl();
        GLuint program = api.CreateProgram();
        if (program == 0) {
            log(LogLevel::Error, "create_pipeline: glCreateProgram failed");
            return kInvalidHandle;
        }
        api.AttachShader(program, shaders_[desc.vertex_shader - 1].id);
        api.AttachShader(program, shaders_[desc.fragment_shader - 1].id);
        if (has_tf) {
            std::vector<const GLchar *> names;
            names.reserve(desc.transform_feedback_varying_count);
            for (u32 i = 0; i < desc.transform_feedback_varying_count; ++i) {
                names.push_back(desc.transform_feedback_varyings[i]);
            }
            api.TransformFeedbackVaryings(
                program, static_cast<GLsizei>(names.size()), names.data(),
                desc.transform_feedback_interleaved ? GL_INTERLEAVED_ATTRIBS
                                                    : GL_SEPARATE_ATTRIBS);
        }
        api.LinkProgram(program);
        GLint linked = 0;
        api.GetProgramiv(program, GL_LINK_STATUS, &linked);
        std::string info = get_program_info_log(program);
        if (!linked) {
            log(LogLevel::Error, "pipeline link failed: %s", info.empty() ? "(no log)" : info.c_str());
            api.DeleteProgram(program);
            check_gl_error("create_pipeline/link");
            return kInvalidHandle;
        }
        if (!info.empty()) {
            log(LogLevel::Debug, "pipeline link info: %s", info.c_str());
        }
        if (!check_gl_error("create_pipeline/link")) {
            api.DeleteProgram(program);
            return kInvalidHandle;
        }

        for (u32 i = 0; i < desc.uniform_block_count; ++i) {
            const UniformBlockBinding &ub = desc.uniform_blocks[i];
            const GLuint block_index = api.GetUniformBlockIndex(program, ub.name);
            if (block_index == GL_INVALID_INDEX) {
                log(LogLevel::Warn, "create_pipeline: uniform block '%s' not active/found in pipeline",
                    ub.name);
                continue;
            }
            api.UniformBlockBinding(program, block_index, static_cast<GLuint>(ub.binding));
        }
        if (!check_gl_error("create_pipeline/uniform_blocks")) {
            api.DeleteProgram(program);
            return kInvalidHandle;
        }

        GLuint vao = 0;
        api.GenVertexArrays(1, &vao);
        if (vao == 0 || !check_gl_error("create_pipeline/vao")) {
            if (vao != 0) api.DeleteVertexArrays(1, &vao);
            api.DeleteProgram(program);
            log(LogLevel::Error, "create_pipeline: glGenVertexArrays failed");
            return kInvalidHandle;
        }

        u32 h = alloc_slot(pipelines_, pipeline_free_);
        PipelineSlot &slot = pipelines_[h - 1];
        slot = PipelineSlot{};
        slot.program = program;
        slot.vao = vao;
        slot.stride_bytes = desc.stride_bytes;
        slot.instance_stride_bytes = desc.instance_stride_bytes;
        slot.depth_test = desc.depth_test;
        slot.depth_write = desc.depth_write;
        slot.cull_back = desc.cull_back;
        slot.blend = desc.blend || desc.blend_mode != BlendMode::None;
        slot.blend_mode = desc.blend_mode != BlendMode::None
            ? desc.blend_mode
            : (desc.blend ? BlendMode::Alpha : BlendMode::None);
        slot.point_size_from_shader = desc.point_size_from_shader;
        slot.has_tf_varyings = has_tf;
        if (desc.attribute_count > 0) {
            slot.attributes.assign(desc.attributes, desc.attributes + desc.attribute_count);
        }
        slot.alive = true;
        return h;
    }

    void destroy_pipeline(PipelineHandle h) override
    {
        if (!slot_alive(pipelines_, h)) {
            log(LogLevel::Warn, "destroy_pipeline: invalid handle %u", static_cast<unsigned>(h));
            return;
        }
        gl::GLFunctions &api = gl::gl();
        PipelineSlot &slot = pipelines_[h - 1];
        api.DeleteProgram(slot.program);
        api.DeleteVertexArrays(1, &slot.vao);
        slot = PipelineSlot{};
        pipeline_free_.push_back(h - 1);
        if (current_pipeline_ == h) {
            api.UseProgram(0);
            api.BindVertexArray(scratch_vao_);
            api.Enable(GL_DEPTH_TEST);
            api.DepthMask(GL_TRUE);
            api.Disable(GL_BLEND);
            api.Disable(GL_CULL_FACE);
            api.Disable(GL_PROGRAM_POINT_SIZE);
            current_pipeline_ = kInvalidHandle;
            bound_vertex_buffer_ = kInvalidHandle;
            bound_instance_buffer_ = kInvalidHandle;
            bound_index_buffer_ = kInvalidHandle;
        }
    }

    TextureHandle create_texture(const TextureDesc &desc) override
    {
        if (!initialized_) {
            log(LogLevel::Error, "create_texture: device not initialized");
            return kInvalidHandle;
        }
        if (desc.width == 0 || desc.height == 0) {
            log(LogLevel::Error, "create_texture: width/height must be > 0");
            return kInvalidHandle;
        }
        if (desc.width > max_texture_size_ || desc.height > max_texture_size_) {
            log(LogLevel::Error, "create_texture: %ux%u exceeds max texture size %u",
                static_cast<unsigned>(desc.width), static_cast<unsigned>(desc.height),
                static_cast<unsigned>(max_texture_size_));
            return kInvalidHandle;
        }
        GLint internal_format = 0;
        GLenum format = 0;
        GLenum type = GL_UNSIGNED_BYTE;
        bool compressed = false;
        bool cpu_decode_fallback = false;
        std::vector<u8> decoded_pixels;
        u32 block_bytes = 0;
        switch (desc.format) {
        case TextureFormat::RGB8:
            internal_format = GL_RGB8;
            format = GL_RGB;
            break;
        case TextureFormat::RGBA8:
            internal_format = GL_RGBA8;
            format = GL_RGBA;
            break;
        case TextureFormat::RGBA16F:
            internal_format = GL_RGBA16F;
            format = GL_RGBA;
            type = GL_FLOAT;
            break;
        case TextureFormat::RGBA32F:
            internal_format = GL_RGBA32F;
            format = GL_RGBA;
            type = GL_FLOAT;
            break;
        case TextureFormat::RGTC1_RED:
            internal_format = GL_COMPRESSED_RED_RGTC1;
            compressed = true;
            block_bytes = 8;
            break;
        case TextureFormat::RGTC2_RG:
            internal_format = GL_COMPRESSED_RG_RGTC2;
            compressed = true;
            block_bytes = 16;
            break;
        case TextureFormat::BC1_RGB:
            if (!s3tc_supported_) {
                log(LogLevel::Error, "create_texture: GL_EXT_texture_compression_s3tc unavailable");
                return kInvalidHandle;
            }
            internal_format = GL_COMPRESSED_RGB_S3TC_DXT1_EXT;
            compressed = true;
            block_bytes = 8;
            break;
        case TextureFormat::BC3_RGBA:
            if (!s3tc_supported_) {
                log(LogLevel::Error, "create_texture: GL_EXT_texture_compression_s3tc unavailable");
                return kInvalidHandle;
            }
            internal_format = GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
            compressed = true;
            block_bytes = 16;
            break;
        case TextureFormat::BC7_RGBA:
            if (!bptc_supported_) {
                if (!desc.cpu_decode) {
                    log(LogLevel::Error,
                        "create_texture: GL_ARB_texture_compression_bptc unavailable");
                    return kInvalidHandle;
                }
                cpu_decode_fallback = true;
                internal_format = GL_RGBA8;
                format = GL_RGBA;
                block_bytes = 16;
                break;
            }
            internal_format = GL_COMPRESSED_RGBA_BPTC_UNORM;
            compressed = true;
            block_bytes = 16;
            break;
        case TextureFormat::ASTC_4x4_RGBA:
            if (!astc_ldr_supported_) {
                if (!desc.cpu_decode) {
                    log(LogLevel::Error,
                        "create_texture: GL_KHR_texture_compression_astc_ldr unavailable");
                    return kInvalidHandle;
                }
                cpu_decode_fallback = true;
                internal_format = GL_RGBA8;
                format = GL_RGBA;
                block_bytes = 16;
                break;
            }
            internal_format = GL_COMPRESSED_RGBA_ASTC_4x4_KHR;
            compressed = true;
            block_bytes = 16;
            break;
        case TextureFormat::Depth24:
            internal_format = GL_DEPTH_COMPONENT24;
            format = GL_DEPTH_COMPONENT;
            type = GL_UNSIGNED_INT;
            break;
        default:
            log(LogLevel::Error, "create_texture: unsupported texture format");
            return kInvalidHandle;
        }
        if (compressed || cpu_decode_fallback) {
            if (!desc.data) {
                log(LogLevel::Error, "create_texture: compressed format requires non-null data");
                return kInvalidHandle;
            }
            if ((desc.width % 4) != 0 || (desc.height % 4) != 0) {
                log(LogLevel::Error,
                    "create_texture: compressed format requires width/height multiples of 4 (got %ux%u)",
                    static_cast<unsigned>(desc.width), static_cast<unsigned>(desc.height));
                return kInvalidHandle;
            }
        }
        if (cpu_decode_fallback) {
            const u64 bytes = static_cast<u64>(desc.width) * desc.height * 4u;
            if (bytes > 0x7FFFFFFFull) {
                log(LogLevel::Error, "create_texture: CPU fallback image size overflow");
                return kInvalidHandle;
            }
            decoded_pixels.resize(static_cast<std::size_t>(bytes));
            if (!desc.cpu_decode(desc.width, desc.height, static_cast<const u8 *>(desc.data),
                                 decoded_pixels.data(), desc.cpu_decode_user)) {
                log(LogLevel::Error, "create_texture: CPU fallback decode callback failed");
                return kInvalidHandle;
            }
        }

        gl::GLFunctions &api = gl::gl();
        GLuint id = 0;
        api.GenTextures(1, &id);
        if (id == 0) {
            log(LogLevel::Error, "create_texture: glGenTextures failed");
            return kInvalidHandle;
        }

        // 保存并恢复活动纹理单元与 unit0 绑定，避免创建纹理破坏已有绑定状态
        api.ActiveTexture(GL_TEXTURE0);
        GLint prev_binding = 0;
        api.GetIntegerv(GL_TEXTURE_BINDING_2D, &prev_binding);
        api.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
        api.BindTexture(GL_TEXTURE_2D, id);
        if (compressed) {
            const u64 blocks = static_cast<u64>(desc.width / 4) * static_cast<u64>(desc.height / 4);
            const u64 image_size = blocks * static_cast<u64>(block_bytes);
            if (image_size > 0x7FFFFFFFull) {
                api.BindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_binding));
                api.PixelStorei(GL_UNPACK_ALIGNMENT, 4);
                api.ActiveTexture(static_cast<GLenum>(GL_TEXTURE0 + static_cast<GLint>(active_texture_unit_)));
                api.DeleteTextures(1, &id);
                log(LogLevel::Error, "create_texture: compressed image size overflow");
                return kInvalidHandle;
            }
            api.CompressedTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLenum>(internal_format),
                                     static_cast<GLsizei>(desc.width),
                                     static_cast<GLsizei>(desc.height), 0,
                                     static_cast<GLsizei>(image_size), desc.data);
        } else {
            const void *upload_data = cpu_decode_fallback
                ? static_cast<const void *>(decoded_pixels.data())
                : desc.data;
            api.TexImage2D(GL_TEXTURE_2D, 0, internal_format,
                           static_cast<GLsizei>(desc.width), static_cast<GLsizei>(desc.height),
                           0, format, type, upload_data);
        }
        const GLint min_filter = desc.generate_mipmaps
            ? to_gl_mip_filter(desc.min_filter)
            : to_gl_filter(desc.min_filter);
        api.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, min_filter);
        api.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, to_gl_filter(desc.mag_filter));
        api.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, to_gl_wrap(desc.wrap_u));
        api.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, to_gl_wrap(desc.wrap_v));
        if (desc.generate_mipmaps) {
            api.GenerateMipmap(GL_TEXTURE_2D);
        }
        api.BindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_binding));
        api.PixelStorei(GL_UNPACK_ALIGNMENT, 4);
        api.ActiveTexture(static_cast<GLenum>(GL_TEXTURE0 + static_cast<GLint>(active_texture_unit_)));

        if (!check_gl_error("create_texture")) {
            api.DeleteTextures(1, &id);
            return kInvalidHandle;
        }
        u32 h = alloc_slot(textures_, texture_free_);
        textures_[h - 1] = TextureSlot{id, desc.width, desc.height, true};
        return h;
    }

    void destroy_texture(TextureHandle h) override
    {
        if (!slot_alive(textures_, h)) {
            log(LogLevel::Warn, "destroy_texture: invalid handle %u", static_cast<unsigned>(h));
            return;
        }
        TextureSlot &slot = textures_[h - 1];
        gl::gl().DeleteTextures(1, &slot.id);
        slot = TextureSlot{};
        texture_free_.push_back(h - 1);
    }

    bool supports_texture_format(TextureFormat format) const override
    {
        if (!initialized_) return false;
        switch (format) {
            case TextureFormat::BC1_RGB:
            case TextureFormat::BC3_RGBA:
                return s3tc_supported_;
            case TextureFormat::BC7_RGBA:
                return bptc_supported_;
            case TextureFormat::ASTC_4x4_RGBA:
                return astc_ldr_supported_;
            default:
                return true;
        }
    }

    SamplerHandle create_sampler(const SamplerDesc &desc) override
    {
        if (!initialized_) {
            log(LogLevel::Error, "create_sampler: device not initialized");
            return kInvalidHandle;
        }
        gl::GLFunctions &api = gl::gl();
        GLuint id = 0;
        api.GenSamplers(1, &id);
        if (id == 0) {
            log(LogLevel::Error, "create_sampler: glGenSamplers failed");
            return kInvalidHandle;
        }
        api.SamplerParameteri(id, GL_TEXTURE_MIN_FILTER, to_gl_filter(desc.min_filter));
        api.SamplerParameteri(id, GL_TEXTURE_MAG_FILTER, to_gl_filter(desc.mag_filter));
        api.SamplerParameteri(id, GL_TEXTURE_WRAP_S, to_gl_wrap(desc.wrap_u));
        api.SamplerParameteri(id, GL_TEXTURE_WRAP_T, to_gl_wrap(desc.wrap_v));
        if (!check_gl_error("create_sampler")) {
            api.DeleteSamplers(1, &id);
            return kInvalidHandle;
        }
        const u32 h = alloc_slot(samplers_, sampler_free_);
        samplers_[h - 1] = SamplerSlot{id, true};
        return h;
    }

    void destroy_sampler(SamplerHandle h) override
    {
        if (!slot_alive(samplers_, h)) {
            log(LogLevel::Warn, "destroy_sampler: invalid handle %u", static_cast<unsigned>(h));
            return;
        }
        gl::GLFunctions &api = gl::gl();
        for (u32 slot = 0; slot < bound_samplers_.size(); ++slot) {
            if (bound_samplers_[slot] == h) {
                api.BindSampler(slot, 0);
                bound_samplers_[slot] = kInvalidHandle;
            }
        }
        SamplerSlot &slot = samplers_[h - 1];
        api.DeleteSamplers(1, &slot.id);
        slot = SamplerSlot{};
        sampler_free_.push_back(h - 1);
    }

    FramebufferHandle create_framebuffer(const FramebufferDesc &desc) override
    {
        if (!initialized_) {
            log(LogLevel::Error, "create_framebuffer: device not initialized");
            return kInvalidHandle;
        }
        if (desc.width == 0 || desc.height == 0) {
            log(LogLevel::Error, "create_framebuffer: width/height must be > 0");
            return kInvalidHandle;
        }
        if (desc.width > max_texture_size_ || desc.height > max_texture_size_) {
            log(LogLevel::Error, "create_framebuffer: %ux%u exceeds max texture size %u",
                static_cast<unsigned>(desc.width), static_cast<unsigned>(desc.height),
                static_cast<unsigned>(max_texture_size_));
            return kInvalidHandle;
        }
        const u32 color_count = desc.color_attachment_count;
        if (color_count > 4 || color_count > max_color_attachments_) {
            log(LogLevel::Error,
                "create_framebuffer: color_attachment_count %u exceeds supported max %u",
                static_cast<unsigned>(color_count),
                static_cast<unsigned>(max_color_attachments_));
            return kInvalidHandle;
        }
        if (color_count == 0 && !desc.depth && !desc.depth_texture) {
            log(LogLevel::Error, "create_framebuffer: framebuffer has no color/depth attachments");
            return kInvalidHandle;
        }
        if (desc.samples > 1 && color_count > 1) {
            log(LogLevel::Error,
                "create_framebuffer: MRT with MSAA unsupported (samples=%u colors=%u)",
                static_cast<unsigned>(desc.samples), static_cast<unsigned>(color_count));
            return kInvalidHandle;
        }
        if (desc.samples > 1 && desc.depth_texture) {
            log(LogLevel::Error, "create_framebuffer: MSAA depth texture attachment unsupported");
            return kInvalidHandle;
        }
        if (color_count > 0) {
            if (!is_renderable_color_format(desc.color_format)) {
                log(LogLevel::Error, "create_framebuffer: unsupported color format");
                return kInvalidHandle;
            }
            for (u32 i = 1; i < color_count; ++i) {
                if (!is_renderable_color_format(desc.color_formats[i])) {
                    log(LogLevel::Error,
                        "create_framebuffer: attachment %u has unsupported color format",
                        static_cast<unsigned>(i));
                    return kInvalidHandle;
                }
            }
        }
        if (desc.samples != 1 && desc.samples != 2 && desc.samples != 4 && desc.samples != 8) {
            log(LogLevel::Error,
                "create_framebuffer: unsupported sample count %u (allowed 1, 2, 4, 8)",
                static_cast<unsigned>(desc.samples));
            return kInvalidHandle;
        }
        if (desc.samples > max_samples_) {
            log(LogLevel::Error, "create_framebuffer: samples %u exceeds max samples %u",
                static_cast<unsigned>(desc.samples), static_cast<unsigned>(max_samples_));
            return kInvalidHandle;
        }

        gl::GLFunctions &api = gl::gl();
        GLint internal_format = GL_RGBA8;
        switch (desc.color_format) {
        case TextureFormat::RGB8:
            internal_format = GL_RGB8;
            break;
        case TextureFormat::RGBA8:
            internal_format = GL_RGBA8;
            break;
        case TextureFormat::RGBA16F:
            internal_format = GL_RGBA16F;
            break;
        case TextureFormat::RGBA32F:
            internal_format = GL_RGBA32F;
            break;
        default:
            break;
        }

        const FramebufferHandle prev = bound_framebuffer_;
        GLuint fbo = 0;
        GLuint rbo = 0;
        GLuint color_rbo = 0;
        TextureHandle color_textures[4] = {kInvalidHandle, kInvalidHandle, kInvalidHandle,
                                           kInvalidHandle};
        TextureHandle depth_tex = kInvalidHandle;

        auto cleanup_textures = [&]() {
            for (u32 i = 0; i < 4; ++i) {
                if (color_textures[i] != kInvalidHandle) destroy_texture(color_textures[i]);
            }
            if (depth_tex != kInvalidHandle) destroy_texture(depth_tex);
        };

        if (desc.samples == 1) {
            for (u32 i = 0; i < color_count; ++i) {
                TextureDesc tex_desc{};
                tex_desc.width = desc.width;
                tex_desc.height = desc.height;
                tex_desc.format = (i == 0) ? desc.color_format : desc.color_formats[i];
                tex_desc.min_filter = TextureFilter::Linear;
                tex_desc.mag_filter = TextureFilter::Linear;
                tex_desc.wrap_u = TextureWrap::ClampToEdge;
                tex_desc.wrap_v = TextureWrap::ClampToEdge;
                tex_desc.generate_mipmaps = false;
                tex_desc.data = nullptr;
                color_textures[i] = create_texture(tex_desc);
                if (color_textures[i] == kInvalidHandle) {
                    log(LogLevel::Error,
                        "create_framebuffer: failed to create color attachment texture %u",
                        static_cast<unsigned>(i));
                    cleanup_textures();
                    return kInvalidHandle;
                }
            }
            if (desc.depth_texture) {
                TextureDesc depth_desc{};
                depth_desc.width = desc.width;
                depth_desc.height = desc.height;
                depth_desc.format = TextureFormat::Depth24;
                depth_desc.min_filter = TextureFilter::Nearest;
                depth_desc.mag_filter = TextureFilter::Nearest;
                depth_desc.wrap_u = TextureWrap::ClampToEdge;
                depth_desc.wrap_v = TextureWrap::ClampToEdge;
                depth_desc.generate_mipmaps = false;
                depth_desc.data = nullptr;
                depth_tex = create_texture(depth_desc);
                if (depth_tex == kInvalidHandle) {
                    log(LogLevel::Error, "create_framebuffer: failed to create depth texture attachment");
                    cleanup_textures();
                    return kInvalidHandle;
                }
            }
        }

        api.GenFramebuffers(1, &fbo);
        if (fbo == 0) {
            log(LogLevel::Error, "create_framebuffer: glGenFramebuffers failed");
            cleanup_textures();
            return kInvalidHandle;
        }
        api.BindFramebuffer(GL_FRAMEBUFFER, fbo);

        if (desc.samples == 1) {
            if (!desc.force_incomplete) {
                for (u32 i = 0; i < color_count; ++i) {
                    api.FramebufferTexture2D(GL_FRAMEBUFFER,
                                             static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + i),
                                             GL_TEXTURE_2D, textures_[color_textures[i] - 1].id, 0);
                }
                if (depth_tex != kInvalidHandle) {
                    api.FramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D,
                                             textures_[depth_tex - 1].id, 0);
                }
            }
        } else {
            api.GenRenderbuffers(1, &color_rbo);
            if (color_rbo == 0) {
                log(LogLevel::Error, "create_framebuffer: glGenRenderbuffers(color) failed");
                restore_framebuffer(prev);
                api.DeleteFramebuffers(1, &fbo);
                return kInvalidHandle;
            }
            api.BindRenderbuffer(GL_RENDERBUFFER, color_rbo);
            api.RenderbufferStorageMultisample(GL_RENDERBUFFER, static_cast<GLsizei>(desc.samples),
                                               static_cast<GLenum>(internal_format),
                                               static_cast<GLsizei>(desc.width),
                                               static_cast<GLsizei>(desc.height));
            if (!desc.force_incomplete) {
                api.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER,
                                            color_rbo);
            }
        }

        const bool need_depth_rbo =
            (desc.samples > 1) ? desc.depth : (desc.depth && !desc.depth_texture);
        if (need_depth_rbo) {
            api.GenRenderbuffers(1, &rbo);
            if (rbo == 0) {
                log(LogLevel::Error, "create_framebuffer: glGenRenderbuffers(depth) failed");
                api.BindRenderbuffer(GL_RENDERBUFFER, 0);
                restore_framebuffer(prev);
                api.DeleteFramebuffers(1, &fbo);
                if (color_rbo != 0) api.DeleteRenderbuffers(1, &color_rbo);
                cleanup_textures();
                return kInvalidHandle;
            }
            api.BindRenderbuffer(GL_RENDERBUFFER, rbo);
            if (desc.samples == 1) {
                api.RenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24,
                                        static_cast<GLsizei>(desc.width),
                                        static_cast<GLsizei>(desc.height));
            } else {
                api.RenderbufferStorageMultisample(GL_RENDERBUFFER,
                                                   static_cast<GLsizei>(desc.samples),
                                                   GL_DEPTH_COMPONENT24,
                                                   static_cast<GLsizei>(desc.width),
                                                   static_cast<GLsizei>(desc.height));
            }
            if (!desc.force_incomplete) {
                api.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rbo);
            }
            api.BindRenderbuffer(GL_RENDERBUFFER, 0);
        }

        if (color_count == 0) {
            api.DrawBuffers(0, nullptr);
            api.ReadBuffer(GL_NONE);
        } else {
            const GLenum draw_buffers[4] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1,
                                            GL_COLOR_ATTACHMENT2, GL_COLOR_ATTACHMENT3};
            api.DrawBuffers(static_cast<GLsizei>(color_count), draw_buffers);
        }
        const GLenum status = api.CheckFramebufferStatus(GL_FRAMEBUFFER);
        restore_framebuffer(prev);

        if (status != GL_FRAMEBUFFER_COMPLETE) {
            log(LogLevel::Error,
                "create_framebuffer: incomplete framebuffer (status=0x%04X, %ux%u, samples=%u, colors=%u%s)",
                static_cast<unsigned>(status), static_cast<unsigned>(desc.width),
                static_cast<unsigned>(desc.height), static_cast<unsigned>(desc.samples),
                static_cast<unsigned>(color_count),
                desc.force_incomplete ? ", forced" : "");
            if (rbo != 0) api.DeleteRenderbuffers(1, &rbo);
            if (color_rbo != 0) api.DeleteRenderbuffers(1, &color_rbo);
            api.DeleteFramebuffers(1, &fbo);
            cleanup_textures();
            check_gl_error("create_framebuffer");
            return kInvalidHandle;
        }
        if (!check_gl_error("create_framebuffer")) {
            if (rbo != 0) api.DeleteRenderbuffers(1, &rbo);
            if (color_rbo != 0) api.DeleteRenderbuffers(1, &color_rbo);
            api.DeleteFramebuffers(1, &fbo);
            cleanup_textures();
            return kInvalidHandle;
        }

        const u32 h = alloc_slot(framebuffers_, framebuffer_free_);
        FramebufferSlot slot{};
        slot.fbo = fbo;
        slot.rbo = rbo;
        slot.color_rbo = color_rbo;
        slot.color_count = color_count;
        for (u32 i = 0; i < 4; ++i) slot.color_textures[i] = color_textures[i];
        slot.depth_texture = depth_tex;
        slot.width = desc.width;
        slot.height = desc.height;
        slot.format = desc.color_format;
        slot.samples = desc.samples;
        slot.alive = true;
        framebuffers_[h - 1] = slot;
        return h;
    }

    void destroy_framebuffer(FramebufferHandle h) override
    {
        if (!slot_alive(framebuffers_, h)) {
            log(LogLevel::Warn, "destroy_framebuffer: invalid handle %u", static_cast<unsigned>(h));
            return;
        }
        gl::GLFunctions &api = gl::gl();
        FramebufferSlot &slot = framebuffers_[h - 1];
        GLuint fbo = slot.fbo;
        GLuint rbo = slot.rbo;
        GLuint color_rbo = slot.color_rbo;
        TextureHandle color_textures[4];
        for (u32 i = 0; i < 4; ++i) color_textures[i] = slot.color_textures[i];
        const TextureHandle depth_tex = slot.depth_texture;
        if (bound_framebuffer_ == h) {
            api.BindFramebuffer(GL_FRAMEBUFFER, 0);
            bound_framebuffer_ = kInvalidHandle;
        }
        api.DeleteFramebuffers(1, &fbo);
        if (rbo != 0) api.DeleteRenderbuffers(1, &rbo);
        if (color_rbo != 0) api.DeleteRenderbuffers(1, &color_rbo);
        slot = FramebufferSlot{};
        framebuffer_free_.push_back(h - 1);
        for (u32 i = 0; i < 4; ++i) {
            if (color_textures[i] != kInvalidHandle) destroy_texture(color_textures[i]);
        }
        if (depth_tex != kInvalidHandle) destroy_texture(depth_tex);
    }

    void bind_framebuffer(FramebufferHandle h) override
    {
        if (!initialized_) return;
        if (h == kInvalidHandle) {
            gl::gl().BindFramebuffer(GL_FRAMEBUFFER, 0);
            bound_framebuffer_ = kInvalidHandle;
            check_gl_error("bind_framebuffer(0)");
            return;
        }
        if (!slot_alive(framebuffers_, h)) {
            log(LogLevel::Error, "bind_framebuffer: invalid handle %u", static_cast<unsigned>(h));
            return;
        }
        gl::gl().BindFramebuffer(GL_FRAMEBUFFER, framebuffers_[h - 1].fbo);
        bound_framebuffer_ = h;
        check_gl_error("bind_framebuffer");
    }

    TextureHandle framebuffer_color_texture(FramebufferHandle h, u32 attachment = 0) override
    {
        if (!slot_alive(framebuffers_, h)) {
            log(LogLevel::Error, "framebuffer_color_texture: invalid handle %u",
                static_cast<unsigned>(h));
            return kInvalidHandle;
        }
        const FramebufferSlot &slot = framebuffers_[h - 1];
        if (slot.samples > 1) {
            log(LogLevel::Error,
                "framebuffer_color_texture: MSAA framebuffer has no color texture (resolve first)");
            return kInvalidHandle;
        }
        if (attachment >= slot.color_count) {
            log(LogLevel::Error,
                "framebuffer_color_texture: attachment %u out of range (count %u)",
                static_cast<unsigned>(attachment), static_cast<unsigned>(slot.color_count));
            return kInvalidHandle;
        }
        return slot.color_textures[attachment];
    }

    TextureHandle framebuffer_depth_texture(FramebufferHandle h) override
    {
        if (!slot_alive(framebuffers_, h)) {
            log(LogLevel::Error, "framebuffer_depth_texture: invalid handle %u",
                static_cast<unsigned>(h));
            return kInvalidHandle;
        }
        const FramebufferSlot &slot = framebuffers_[h - 1];
        if (slot.depth_texture == kInvalidHandle) {
            log(LogLevel::Error,
                "framebuffer_depth_texture: framebuffer has no depth texture attachment");
            return kInvalidHandle;
        }
        return slot.depth_texture;
    }

    bool resolve_framebuffer(FramebufferHandle src, FramebufferHandle dst) override
    {
        if (!initialized_) {
            log(LogLevel::Error, "resolve_framebuffer: device not initialized");
            return false;
        }
        if (!slot_alive(framebuffers_, src) || !slot_alive(framebuffers_, dst)) {
            log(LogLevel::Error, "resolve_framebuffer: invalid handle src=%u dst=%u",
                static_cast<unsigned>(src), static_cast<unsigned>(dst));
            return false;
        }
        const FramebufferSlot &s = framebuffers_[src - 1];
        const FramebufferSlot &d = framebuffers_[dst - 1];
        if (s.samples <= 1) {
            log(LogLevel::Error, "resolve_framebuffer: source framebuffer is not multisampled");
            return false;
        }
        if (d.samples != 1) {
            log(LogLevel::Error, "resolve_framebuffer: destination must be single-sampled");
            return false;
        }
        if (s.width != d.width || s.height != d.height) {
            log(LogLevel::Error, "resolve_framebuffer: size mismatch %ux%u vs %ux%u",
                static_cast<unsigned>(s.width), static_cast<unsigned>(s.height),
                static_cast<unsigned>(d.width), static_cast<unsigned>(d.height));
            return false;
        }
        if (s.color_count == 0 || d.color_count == 0) {
            log(LogLevel::Error, "resolve_framebuffer: depth-only framebuffer cannot be resolved");
            return false;
        }
        if (s.format != d.format) {
            log(LogLevel::Error, "resolve_framebuffer: color format mismatch");
            return false;
        }
        gl::GLFunctions &api = gl::gl();
        api.BindFramebuffer(GL_READ_FRAMEBUFFER, s.fbo);
        api.BindFramebuffer(GL_DRAW_FRAMEBUFFER, d.fbo);
        api.BlitFramebuffer(0, 0, static_cast<GLint>(s.width), static_cast<GLint>(s.height),
                            0, 0, static_cast<GLint>(d.width), static_cast<GLint>(d.height),
                            GL_COLOR_BUFFER_BIT, GL_NEAREST);
        restore_framebuffer(bound_framebuffer_);
        return check_gl_error("resolve_framebuffer");
    }

    void set_viewport(u32 x, u32 y, u32 width, u32 height) override
    {
        if (!initialized_) return;
        gl::gl().Viewport(static_cast<GLint>(x), static_cast<GLint>(y),
                          static_cast<GLsizei>(width), static_cast<GLsizei>(height));
    }

    void clear(f32 r, f32 g, f32 b, f32 a) override
    {
        if (!initialized_) return;
        gl::GLFunctions &api = gl::gl();
        api.ClearColor(r, g, b, a);
        // glClear 受深度写掩码影响；先强制打开，清完恢复当前管线状态
        api.DepthMask(GL_TRUE);
        api.Clear(static_cast<GLbitfield>(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT));
        if (slot_alive(pipelines_, current_pipeline_)) {
            apply_pipeline_state(pipelines_[current_pipeline_ - 1]);
        }
        check_gl_error("clear");
    }

    bool clear_depth() override
    {
        if (!initialized_) return false;
        gl::GLFunctions &api = gl::gl();
        // glClear 受深度写掩码影响；先强制打开，清完恢复当前管线状态
        api.DepthMask(GL_TRUE);
        api.Clear(GL_DEPTH_BUFFER_BIT);
        if (slot_alive(pipelines_, current_pipeline_)) {
            apply_pipeline_state(pipelines_[current_pipeline_ - 1]);
        }
        return check_gl_error("clear_depth");
    }

    void bind_pipeline(PipelineHandle h) override
    {
        if (!initialized_) return;
        gl::GLFunctions &api = gl::gl();
        if (h == kInvalidHandle) {
            api.UseProgram(0);
            api.BindVertexArray(scratch_vao_);
            current_pipeline_ = kInvalidHandle;
            bound_vertex_buffer_ = kInvalidHandle;
            bound_instance_buffer_ = kInvalidHandle;
            bound_index_buffer_ = kInvalidHandle;
            api.Enable(GL_DEPTH_TEST);
            api.DepthMask(GL_TRUE);
            api.Disable(GL_BLEND);
            api.Disable(GL_CULL_FACE);
            api.Disable(GL_PROGRAM_POINT_SIZE);
            check_gl_error("bind_pipeline(unbind)");
            return;
        }
        if (!slot_alive(pipelines_, h)) {
            log(LogLevel::Error, "bind_pipeline: invalid handle %u", static_cast<unsigned>(h));
            return;
        }
        PipelineSlot &p = pipelines_[h - 1];
        api.UseProgram(p.program);
        api.BindVertexArray(p.vao);
        current_pipeline_ = h;
        bound_vertex_buffer_ = kInvalidHandle;
        bound_instance_buffer_ = kInvalidHandle;
        bound_index_buffer_ = kInvalidHandle;
        apply_pipeline_state(p);
        check_gl_error("bind_pipeline");
    }

    void bind_vertex_buffer(BufferHandle h) override
    {
        if (!initialized_) return;
        if (current_pipeline_ == kInvalidHandle) {
            log(LogLevel::Error, "bind_vertex_buffer: no pipeline bound");
            return;
        }
        if (!slot_alive(buffers_, h)) {
            log(LogLevel::Error, "bind_vertex_buffer: invalid handle %u", static_cast<unsigned>(h));
            return;
        }
        BufferSlot &buf = buffers_[h - 1];
        if (buf.type != BufferType::Vertex) {
            log(LogLevel::Error, "bind_vertex_buffer: buffer is not a vertex buffer");
            return;
        }
        PipelineSlot &p = pipelines_[current_pipeline_ - 1];
        gl::GLFunctions &api = gl::gl();
        api.BindVertexArray(p.vao);
        api.BindBuffer(GL_ARRAY_BUFFER, buf.id);
        for (const VertexAttribute &a : p.attributes) {
            if (a.instance_divisor != 0) continue;
            configure_attribute(a, p.stride_bytes);
            api.VertexAttribDivisor(a.location, 0);
        }
        bound_vertex_buffer_ = h;
        check_gl_error("bind_vertex_buffer");
    }

    void bind_instance_buffer(BufferHandle h) override
    {
        if (!initialized_) return;
        if (current_pipeline_ == kInvalidHandle) {
            log(LogLevel::Error, "bind_instance_buffer: no pipeline bound");
            return;
        }
        gl::GLFunctions &api = gl::gl();
        PipelineSlot &p = pipelines_[current_pipeline_ - 1];
        if (h == kInvalidHandle) {
            api.BindVertexArray(p.vao);
            api.BindBuffer(GL_ARRAY_BUFFER, 0);
            bound_instance_buffer_ = kInvalidHandle;
            check_gl_error("bind_instance_buffer(unbind)");
            return;
        }
        if (!slot_alive(buffers_, h)) {
            log(LogLevel::Error, "bind_instance_buffer: invalid handle %u",
                static_cast<unsigned>(h));
            return;
        }
        BufferSlot &buf = buffers_[h - 1];
        if (buf.type != BufferType::Vertex) {
            log(LogLevel::Error, "bind_instance_buffer: buffer is not a vertex buffer");
            return;
        }
        bool has_instanced = false;
        for (const VertexAttribute &a : p.attributes) {
            if (a.instance_divisor != 0) {
                has_instanced = true;
                break;
            }
        }
        if (!has_instanced) {
            log(LogLevel::Error, "bind_instance_buffer: pipeline has no instanced attributes");
            return;
        }
        const u32 stride = p.instance_stride_bytes > 0 ? p.instance_stride_bytes : p.stride_bytes;
        api.BindVertexArray(p.vao);
        api.BindBuffer(GL_ARRAY_BUFFER, buf.id);
        for (const VertexAttribute &a : p.attributes) {
            if (a.instance_divisor == 0) continue;
            configure_attribute(a, stride);
            api.VertexAttribDivisor(a.location, a.instance_divisor);
        }
        bound_instance_buffer_ = h;
        check_gl_error("bind_instance_buffer");
    }

    void bind_index_buffer(BufferHandle h) override
    {
        if (!initialized_) return;
        if (current_pipeline_ == kInvalidHandle) {
            log(LogLevel::Error, "bind_index_buffer: no pipeline bound");
            return;
        }
        gl::GLFunctions &api = gl::gl();
        if (h == kInvalidHandle) {
            api.BindVertexArray(pipelines_[current_pipeline_ - 1].vao);
            api.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
            bound_index_buffer_ = kInvalidHandle;
            check_gl_error("bind_index_buffer(unbind)");
            return;
        }
        if (!slot_alive(buffers_, h)) {
            log(LogLevel::Error, "bind_index_buffer: invalid handle %u", static_cast<unsigned>(h));
            return;
        }
        BufferSlot &buf = buffers_[h - 1];
        if (buf.type != BufferType::Index) {
            log(LogLevel::Error, "bind_index_buffer: buffer is not an index buffer");
            return;
        }
        PipelineSlot &p = pipelines_[current_pipeline_ - 1];
        api.BindVertexArray(p.vao);
        api.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, buf.id);
        bound_index_buffer_ = h;
        check_gl_error("bind_index_buffer");
    }

    void bind_texture(u32 slot, TextureHandle h) override
    {
        if (!initialized_) return;
        if (slot >= max_texture_units_) {
            log(LogLevel::Error, "bind_texture: slot %u exceeds max texture units %u",
                static_cast<unsigned>(slot), static_cast<unsigned>(max_texture_units_));
            return;
        }
        gl::GLFunctions &api = gl::gl();
        api.ActiveTexture(static_cast<GLenum>(GL_TEXTURE0 + static_cast<GLint>(slot)));
        active_texture_unit_ = slot;
        if (h == kInvalidHandle) {
            api.BindTexture(GL_TEXTURE_2D, 0);
            check_gl_error("bind_texture(unbind)");
            return;
        }
        if (!slot_alive(textures_, h)) {
            log(LogLevel::Error, "bind_texture: invalid handle %u", static_cast<unsigned>(h));
            return;
        }
        api.BindTexture(GL_TEXTURE_2D, textures_[h - 1].id);
        check_gl_error("bind_texture");
    }

    void bind_sampler(u32 slot, SamplerHandle h) override
    {
        if (!initialized_) return;
        if (slot >= max_texture_units_) {
            log(LogLevel::Error, "bind_sampler: slot %u exceeds max texture units %u",
                static_cast<unsigned>(slot), static_cast<unsigned>(max_texture_units_));
            return;
        }
        gl::GLFunctions &api = gl::gl();
        if (h == kInvalidHandle) {
            api.BindSampler(slot, 0);
            bound_samplers_[slot] = kInvalidHandle;
            check_gl_error("bind_sampler(unbind)");
            return;
        }
        if (!slot_alive(samplers_, h)) {
            log(LogLevel::Error, "bind_sampler: invalid handle %u", static_cast<unsigned>(h));
            return;
        }
        api.BindSampler(slot, samplers_[h - 1].id);
        bound_samplers_[slot] = h;
        check_gl_error("bind_sampler");
    }

    void bind_uniform_buffer(u32 binding, BufferHandle h) override
    {
        if (!initialized_) return;
        if (binding >= max_uniform_buffer_bindings_) {
            log(LogLevel::Error, "bind_uniform_buffer: binding %u exceeds max uniform buffer bindings %u",
                static_cast<unsigned>(binding), static_cast<unsigned>(max_uniform_buffer_bindings_));
            return;
        }
        GLuint id = 0;
        if (h != kInvalidHandle) {
            if (!slot_alive(buffers_, h)) {
                log(LogLevel::Error, "bind_uniform_buffer: invalid handle %u",
                    static_cast<unsigned>(h));
                return;
            }
            BufferSlot &buf = buffers_[h - 1];
            if (buf.type != BufferType::Uniform) {
                log(LogLevel::Error, "bind_uniform_buffer: buffer is not a uniform buffer");
                return;
            }
            id = buf.id;
        }
        gl::gl().BindBufferBase(GL_UNIFORM_BUFFER, binding, id);
        check_gl_error("bind_uniform_buffer");
    }

    void set_uniform_i32(PipelineHandle h, const char *name, i32 value) override
    {
        const GLint loc = locate_uniform(h, name, "set_uniform_i32");
        if (loc < 0) return;
        gl::gl().Uniform1i(loc, static_cast<GLint>(value));
        check_gl_error("set_uniform_i32");
    }

    void set_uniform_f32(PipelineHandle h, const char *name, f32 value) override
    {
        const GLint loc = locate_uniform(h, name, "set_uniform_f32");
        if (loc < 0) return;
        gl::gl().Uniform1f(loc, value);
        check_gl_error("set_uniform_f32");
    }

    void set_uniform_vec3(PipelineHandle h, const char *name, f32 x, f32 y, f32 z) override
    {
        const GLint loc = locate_uniform(h, name, "set_uniform_vec3");
        if (loc < 0) return;
        gl::gl().Uniform3f(loc, x, y, z);
        check_gl_error("set_uniform_vec3");
    }

    void set_uniform_vec4(PipelineHandle h, const char *name, f32 x, f32 y, f32 z, f32 w) override
    {
        const GLint loc = locate_uniform(h, name, "set_uniform_vec4");
        if (loc < 0) return;
        gl::gl().Uniform4f(loc, x, y, z, w);
        check_gl_error("set_uniform_vec4");
    }

    void set_uniform_mat4(PipelineHandle h, const char *name, const f32 *mat4_col_major) override
    {
        if (mat4_col_major == nullptr) {
            log(LogLevel::Error, "set_uniform_mat4: null matrix");
            return;
        }
        const GLint loc = locate_uniform(h, name, "set_uniform_mat4");
        if (loc < 0) return;
        gl::gl().UniformMatrix4fv(loc, 1, GL_FALSE, mat4_col_major);
        check_gl_error("set_uniform_mat4");
    }

    void draw(PrimitiveType type, u32 vertex_count) override
    {
        if (!initialized_) return;
        if (current_pipeline_ == kInvalidHandle || bound_vertex_buffer_ == kInvalidHandle) {
            log(LogLevel::Error, "draw: pipeline/vertex buffer not bound");
            return;
        }
        if (vertex_count == 0) return;
        gl::gl().DrawArrays(to_gl_primitive(type), 0, static_cast<GLsizei>(vertex_count));
        check_gl_error("draw");
    }

    void draw_indexed(PrimitiveType type, u32 index_count, IndexType index_type,
                      u32 index_offset_bytes = 0) override
    {
        if (!initialized_) return;
        if (current_pipeline_ == kInvalidHandle || bound_vertex_buffer_ == kInvalidHandle ||
            bound_index_buffer_ == kInvalidHandle) {
            log(LogLevel::Error, "draw_indexed: pipeline/vertex/index buffer not bound");
            return;
        }
        if (index_count == 0) return;
        gl::gl().DrawElements(to_gl_primitive(type), static_cast<GLsizei>(index_count),
                              to_gl_index_type(index_type),
                              reinterpret_cast<const void *>(static_cast<std::uintptr_t>(
                                  index_offset_bytes)));
        check_gl_error("draw_indexed");
    }

    void draw_instanced(PrimitiveType type, u32 vertex_count, u32 instance_count) override
    {
        if (!initialized_) return;
        if (current_pipeline_ == kInvalidHandle || bound_vertex_buffer_ == kInvalidHandle) {
            log(LogLevel::Error, "draw_instanced: pipeline/vertex buffer not bound");
            return;
        }
        if (pipeline_has_instanced_attributes() && bound_instance_buffer_ == kInvalidHandle) {
            log(LogLevel::Error, "draw_instanced: pipeline has instanced attributes but no instance buffer bound");
            return;
        }
        if (vertex_count == 0 || instance_count == 0) return;
        gl::gl().DrawArraysInstanced(to_gl_primitive(type), 0, static_cast<GLsizei>(vertex_count),
                                     static_cast<GLsizei>(instance_count));
        check_gl_error("draw_instanced");
    }

    void draw_indexed_instanced(PrimitiveType type, u32 index_count, IndexType index_type,
                                u32 instance_count, u32 index_offset_bytes = 0) override
    {
        if (!initialized_) return;
        if (current_pipeline_ == kInvalidHandle || bound_vertex_buffer_ == kInvalidHandle ||
            bound_index_buffer_ == kInvalidHandle) {
            log(LogLevel::Error,
                "draw_indexed_instanced: pipeline/vertex/index buffer not bound");
            return;
        }
        if (pipeline_has_instanced_attributes() && bound_instance_buffer_ == kInvalidHandle) {
            log(LogLevel::Error,
                "draw_indexed_instanced: pipeline has instanced attributes but no instance buffer bound");
            return;
        }
        if (index_count == 0 || instance_count == 0) return;
        gl::gl().DrawElementsInstanced(to_gl_primitive(type), static_cast<GLsizei>(index_count),
                                       to_gl_index_type(index_type),
                                       reinterpret_cast<const void *>(static_cast<std::uintptr_t>(
                                           index_offset_bytes)),
                                       static_cast<GLsizei>(instance_count));
        check_gl_error("draw_indexed_instanced");
    }

    bool begin_transform_feedback(BufferHandle capture,
                                  TransformFeedbackPrimitive primitive) override
    {
        if (!initialized_) {
            log(LogLevel::Error, "begin_transform_feedback: device not initialized");
            return false;
        }
        if (tf_active_) {
            log(LogLevel::Error, "begin_transform_feedback: already active");
            return false;
        }
        if (current_pipeline_ == kInvalidHandle) {
            log(LogLevel::Error, "begin_transform_feedback: no pipeline bound");
            return false;
        }
        const PipelineSlot &p = pipelines_[current_pipeline_ - 1];
        if (!p.has_tf_varyings) {
            log(LogLevel::Error,
                "begin_transform_feedback: pipeline has no transform feedback varyings");
            return false;
        }
        if (!slot_alive(buffers_, capture)) {
            log(LogLevel::Error, "begin_transform_feedback: invalid capture buffer %u",
                static_cast<unsigned>(capture));
            return false;
        }
        const BufferSlot &buf = buffers_[capture - 1];
        if (buf.type != BufferType::Vertex) {
            log(LogLevel::Error,
                "begin_transform_feedback: capture buffer must be a vertex/stream buffer");
            return false;
        }
        GLenum mode = GL_POINTS;
        switch (primitive) {
        case TransformFeedbackPrimitive::Lines:
            mode = GL_LINES;
            break;
        case TransformFeedbackPrimitive::Triangles:
            mode = GL_TRIANGLES;
            break;
        case TransformFeedbackPrimitive::Points:
        default:
            mode = GL_POINTS;
            break;
        }
        gl::GLFunctions &api = gl::gl();
        api.BindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, buf.id);
        api.BeginTransformFeedback(mode);
        if (!check_gl_error("begin_transform_feedback")) {
            api.BindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, 0);
            return false;
        }
        tf_active_ = true;
        tf_capture_ = capture;
        return true;
    }

    void end_transform_feedback() override
    {
        if (!initialized_ || !tf_active_) return;
        gl::GLFunctions &api = gl::gl();
        api.EndTransformFeedback();
        api.BindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, 0);
        tf_active_ = false;
        tf_capture_ = kInvalidHandle;
        check_gl_error("end_transform_feedback");
    }

    void set_rasterizer_discard(bool enabled) override
    {
        if (!initialized_) return;
        if (enabled) {
            gl::gl().Enable(GL_RASTERIZER_DISCARD);
        } else {
            gl::gl().Disable(GL_RASTERIZER_DISCARD);
        }
        check_gl_error("set_rasterizer_discard");
    }

    f32 max_point_size() const override
    {
        if (!initialized_) return 0.0f;
        return max_point_size_;
    }

    bool read_pixels(u32 x, u32 y, u32 width, u32 height, u8 *rgba_out, u32 out_size) override
    {
        if (!initialized_) {
            log(LogLevel::Error, "read_pixels: device not initialized");
            return false;
        }
        if (!rgba_out) {
            log(LogLevel::Error, "read_pixels: null output buffer");
            return false;
        }
        if (width == 0 || height == 0) {
            log(LogLevel::Error, "read_pixels: width/height must be > 0");
            return false;
        }
        const u64 needed = static_cast<u64>(width) * static_cast<u64>(height) * 4u;
        if (static_cast<u64>(out_size) < needed) {
            log(LogLevel::Error, "read_pixels: output buffer too small (need %llu bytes, got %u)",
                static_cast<unsigned long long>(needed), static_cast<unsigned>(out_size));
            return false;
        }
        gl::GLFunctions &api = gl::gl();
        api.PixelStorei(GL_PACK_ALIGNMENT, 1);
        api.ReadPixels(static_cast<GLint>(x), static_cast<GLint>(y),
                       static_cast<GLsizei>(width), static_cast<GLsizei>(height),
                       GL_RGBA, GL_UNSIGNED_BYTE, rgba_out);
        api.PixelStorei(GL_PACK_ALIGNMENT, 4);
        return check_gl_error("read_pixels");
    }

    bool read_pixels_f32(u32 x, u32 y, u32 width, u32 height, f32 *rgba_out,
                         u32 out_size_bytes) override
    {
        if (!initialized_) {
            log(LogLevel::Error, "read_pixels_f32: device not initialized");
            return false;
        }
        if (!rgba_out) {
            log(LogLevel::Error, "read_pixels_f32: null output buffer");
            return false;
        }
        if (width == 0 || height == 0) {
            log(LogLevel::Error, "read_pixels_f32: width/height must be > 0");
            return false;
        }
        const u64 needed = static_cast<u64>(width) * static_cast<u64>(height) * 16u;
        if (static_cast<u64>(out_size_bytes) < needed) {
            log(LogLevel::Error,
                "read_pixels_f32: output buffer too small (need %llu bytes, got %u)",
                static_cast<unsigned long long>(needed), static_cast<unsigned>(out_size_bytes));
            return false;
        }
        gl::GLFunctions &api = gl::gl();
        api.PixelStorei(GL_PACK_ALIGNMENT, 1);
        api.ReadPixels(static_cast<GLint>(x), static_cast<GLint>(y),
                       static_cast<GLsizei>(width), static_cast<GLsizei>(height),
                       GL_RGBA, GL_FLOAT, rgba_out);
        api.PixelStorei(GL_PACK_ALIGNMENT, 4);
        return check_gl_error("read_pixels_f32");
    }

    OcclusionQueryHandle create_occlusion_query() override
    {
        if (!initialized_) {
            log(LogLevel::Error, "create_occlusion_query: device not initialized");
            return kInvalidHandle;
        }
        gl::GLFunctions &api = gl::gl();
        GLuint id = 0;
        api.GenQueries(1, &id);
        if (id == 0 || !check_gl_error("create_occlusion_query")) {
            if (id != 0) api.DeleteQueries(1, &id);
            while (api.GetError() != GL_NO_ERROR) {
            }
            return kInvalidHandle;
        }
        const u32 idx = alloc_slot(queries_, query_free_);
        queries_[idx - 1].id = id;
        queries_[idx - 1].alive = true;
        return idx;
    }

    void destroy_occlusion_query(OcclusionQueryHandle h) override
    {
        if (!initialized_ || !slot_alive(queries_, h)) return;
        gl::GLFunctions &api = gl::gl();
        QuerySlot &q = queries_[h - 1];
        if (q.active) {
            api.EndQuery(GL_SAMPLES_PASSED);
            active_query_ = kInvalidHandle;
            q.active = false;
        }
        api.DeleteQueries(1, &q.id);
        q.id = 0;
        q.alive = false;
        query_free_.push_back(h - 1);
        check_gl_error("destroy_occlusion_query");
    }

    bool begin_occlusion_query(OcclusionQueryHandle h) override
    {
        if (!initialized_ || !slot_alive(queries_, h)) {
            log(LogLevel::Error, "begin_occlusion_query: invalid query handle %u",
                static_cast<unsigned>(h));
            return false;
        }
        if (active_query_ != kInvalidHandle || queries_[h - 1].active) {
            log(LogLevel::Error, "begin_occlusion_query: another query is already active");
            return false;
        }
        gl::gl().BeginQuery(GL_SAMPLES_PASSED, queries_[h - 1].id);
        if (!check_gl_error("begin_occlusion_query")) return false;
        queries_[h - 1].active = true;
        active_query_ = h;
        return true;
    }

    bool end_occlusion_query(OcclusionQueryHandle h) override
    {
        if (!initialized_ || !slot_alive(queries_, h) || active_query_ != h) {
            log(LogLevel::Error, "end_occlusion_query: query %u is not active",
                static_cast<unsigned>(h));
            return false;
        }
        gl::gl().EndQuery(GL_SAMPLES_PASSED);
        if (!check_gl_error("end_occlusion_query")) return false;
        queries_[h - 1].active = false;
        active_query_ = kInvalidHandle;
        return true;
    }

    bool occlusion_query_result(OcclusionQueryHandle h, u32 &samples_out) override
    {
        samples_out = 0;
        if (!initialized_ || !slot_alive(queries_, h)) {
            log(LogLevel::Error, "occlusion_query_result: invalid query handle %u",
                static_cast<unsigned>(h));
            return false;
        }
        if (queries_[h - 1].active || active_query_ == h) {
            log(LogLevel::Error, "occlusion_query_result: query still active");
            return false;
        }
        gl::GLFunctions &api = gl::gl();
        GLuint available = 0;
        api.GetQueryObjectuiv(queries_[h - 1].id, GL_QUERY_RESULT_AVAILABLE, &available);
        if (!check_gl_error("occlusion_query_result/available")) return false;
        if (available == 0) {
            api.Finish();  // 部分驱动需 Finish 才会将 occlusion 查询标记为可用
            api.GetQueryObjectuiv(queries_[h - 1].id, GL_QUERY_RESULT_AVAILABLE, &available);
            if (!check_gl_error("occlusion_query_result/available")) return false;
        }
        if (available == 0) return false;
        GLuint samples = 0;
        api.GetQueryObjectuiv(queries_[h - 1].id, GL_QUERY_RESULT, &samples);
        if (!check_gl_error("occlusion_query_result/result")) return false;
        samples_out = samples;
        return true;
    }

    GpuTimerHandle create_gpu_timer() override
    {
        if (!initialized_) {
            log(LogLevel::Error, "create_gpu_timer: device not initialized");
            return kInvalidHandle;
        }
        gl::GLFunctions &api = gl::gl();
        GLuint id = 0;
        api.GenQueries(1, &id);
        if (id == 0 || !check_gl_error("create_gpu_timer")) {
            if (id != 0) api.DeleteQueries(1, &id);
            while (api.GetError() != GL_NO_ERROR) {
            }
            return kInvalidHandle;
        }
        const u32 idx = alloc_slot(timers_, timer_free_);
        timers_[idx - 1] = TimerSlot{id, false, false, true};
        return idx;
    }

    void destroy_gpu_timer(GpuTimerHandle h) override
    {
        if (!initialized_ || !slot_alive(timers_, h)) {
            log(LogLevel::Warn, "destroy_gpu_timer: invalid handle %u", static_cast<unsigned>(h));
            return;
        }
        gl::GLFunctions &api = gl::gl();
        TimerSlot &t = timers_[h - 1];
        if (t.active || active_timer_ == h) {
            api.EndQuery(GL_TIME_ELAPSED);
            active_timer_ = kInvalidHandle;
            t.active = false;
        }
        api.DeleteQueries(1, &t.id);
        t = TimerSlot{};
        timer_free_.push_back(h - 1);
        check_gl_error("destroy_gpu_timer");
    }

    bool begin_gpu_timer(GpuTimerHandle h) override
    {
        if (!initialized_ || !slot_alive(timers_, h)) {
            log(LogLevel::Error, "begin_gpu_timer: invalid timer handle %u",
                static_cast<unsigned>(h));
            return false;
        }
        if (active_timer_ != kInvalidHandle || timers_[h - 1].active) {
            log(LogLevel::Error, "begin_gpu_timer: another gpu timer is already active");
            return false;
        }
        gl::gl().BeginQuery(GL_TIME_ELAPSED, timers_[h - 1].id);
        if (!check_gl_error("begin_gpu_timer")) return false;
        timers_[h - 1].active = true;
        timers_[h - 1].has_result = false;
        active_timer_ = h;
        return true;
    }

    bool end_gpu_timer(GpuTimerHandle h) override
    {
        if (!initialized_ || !slot_alive(timers_, h) || active_timer_ != h) {
            log(LogLevel::Error, "end_gpu_timer: timer %u is not active", static_cast<unsigned>(h));
            return false;
        }
        gl::gl().EndQuery(GL_TIME_ELAPSED);
        if (!check_gl_error("end_gpu_timer")) return false;
        timers_[h - 1].active = false;
        timers_[h - 1].has_result = true;
        active_timer_ = kInvalidHandle;
        return true;
    }

    bool gpu_timer_result_ms(GpuTimerHandle h, f32 &ms_out) override
    {
        ms_out = 0.0f;
        if (!initialized_ || !slot_alive(timers_, h)) {
            log(LogLevel::Error, "gpu_timer_result_ms: invalid timer handle %u",
                static_cast<unsigned>(h));
            return false;
        }
        TimerSlot &t = timers_[h - 1];
        if (t.active || active_timer_ == h) {
            log(LogLevel::Error, "gpu_timer_result_ms: timer %u is still active",
                static_cast<unsigned>(h));
            return false;
        }
        if (!t.has_result) {
            log(LogLevel::Error, "gpu_timer_result_ms: timer %u has no completed result",
                static_cast<unsigned>(h));
            return false;
        }
        gl::GLFunctions &api = gl::gl();
        GLuint available = 0;
        api.GetQueryObjectuiv(t.id, GL_QUERY_RESULT_AVAILABLE, &available);
        if (!check_gl_error("gpu_timer_result_ms/available")) return false;
        if (available == 0) {
            api.Finish();  // 部分驱动需 Finish 才将计时结果标记为可用
            api.GetQueryObjectuiv(t.id, GL_QUERY_RESULT_AVAILABLE, &available);
            if (!check_gl_error("gpu_timer_result_ms/available")) return false;
        }
        if (available == 0) return false;
        GLuint64 ns = 0;
        api.GetQueryObjectui64v(t.id, GL_QUERY_RESULT, &ns);
        if (!check_gl_error("gpu_timer_result_ms/result")) return false;
        ms_out = static_cast<f32>(static_cast<f64>(ns) / 1.0e6);
        return true;
    }

    bool gpu_timer_result_ms_nonblocking(GpuTimerHandle h, f32 &ms_out) override
    {
        ms_out = 0.0f;
        if (!initialized_ || !slot_alive(timers_, h)) {
            log(LogLevel::Error, "gpu_timer_result_ms_nonblocking: invalid timer handle %u",
                static_cast<unsigned>(h));
            return false;
        }
        TimerSlot &t = timers_[h - 1];
        if (t.active || active_timer_ == h) {
            log(LogLevel::Error, "gpu_timer_result_ms_nonblocking: timer %u is still active",
                static_cast<unsigned>(h));
            return false;
        }
        if (!t.has_result) {
            log(LogLevel::Error,
                "gpu_timer_result_ms_nonblocking: timer %u has no completed result",
                static_cast<unsigned>(h));
            return false;
        }
        gl::GLFunctions &api = gl::gl();
        GLuint available = 0;
        api.GetQueryObjectuiv(t.id, GL_QUERY_RESULT_AVAILABLE, &available);
        if (!check_gl_error("gpu_timer_result_ms_nonblocking/available")) return false;
        if (available == 0) return false;  // 未就绪：不调用 Finish，留给后续帧再查
        GLuint64 ns = 0;
        api.GetQueryObjectui64v(t.id, GL_QUERY_RESULT, &ns);
        if (!check_gl_error("gpu_timer_result_ms_nonblocking/result")) return false;
        ms_out = static_cast<f32>(static_cast<f64>(ns) / 1.0e6);
        return true;
    }

private:
    struct BufferSlot {
        GLuint id = 0;
        BufferType type = BufferType::Vertex;
        u32 size_bytes = 0;
        bool alive = false;
    };

    struct ShaderSlot {
        GLuint id = 0;
        ShaderStage stage = ShaderStage::Vertex;
        bool alive = false;
    };

    struct TextureSlot {
        GLuint id = 0;
        u32 width = 0;
        u32 height = 0;
        bool alive = false;
    };

    struct SamplerSlot {
        GLuint id = 0;
        bool alive = false;
    };

    struct FramebufferSlot {
        GLuint fbo = 0;
        GLuint rbo = 0;
        GLuint color_rbo = 0;
        TextureHandle color_textures[4] = {kInvalidHandle, kInvalidHandle, kInvalidHandle,
                                           kInvalidHandle};
        u32 color_count = 0;
        TextureHandle depth_texture = kInvalidHandle;
        u32 width = 0;
        u32 height = 0;
        TextureFormat format = TextureFormat::RGBA8;
        u32 samples = 1;
        bool alive = false;
    };

    struct QuerySlot {
        GLuint id = 0;
        bool active = false;
        bool alive = false;
    };

    struct TimerSlot {
        GLuint id = 0;
        bool active = false;
        bool has_result = false;
        bool alive = false;
    };

    struct PipelineSlot {
        GLuint program = 0;
        GLuint vao = 0;
        u32 stride_bytes = 0;
        u32 instance_stride_bytes = 0;
        std::vector<VertexAttribute> attributes;
        std::unordered_map<std::string, GLint> uniform_cache;
        bool depth_test = true;
        bool depth_write = true;
        bool cull_back = false;
        bool blend = false;
        BlendMode blend_mode = BlendMode::None;
        bool point_size_from_shader = false;
        bool has_tf_varyings = false;
        bool alive = false;
    };

    GLuint current_vao() const
    {
        if (slot_alive(pipelines_, current_pipeline_)) {
            return pipelines_[current_pipeline_ - 1].vao;
        }
        return scratch_vao_;
    }

    void configure_attribute(const VertexAttribute &a, u32 stride)
    {
        gl::GLFunctions &api = gl::gl();
        GLenum gl_type = GL_FLOAT;
        GLboolean normalized = GL_FALSE;
        const bool float_pointer = attrib_type_to_gl(a.type, gl_type, normalized);
        const void *offset =
            reinterpret_cast<const void *>(static_cast<std::uintptr_t>(a.offset_bytes));
        api.EnableVertexAttribArray(a.location);
        if (float_pointer) {
            api.VertexAttribPointer(a.location, static_cast<GLint>(a.components), gl_type,
                                    normalized, static_cast<GLsizei>(stride), offset);
        } else {
            api.VertexAttribIPointer(a.location, static_cast<GLint>(a.components), gl_type,
                                     static_cast<GLsizei>(stride), offset);
        }
    }

    bool pipeline_has_instanced_attributes() const
    {
        if (!slot_alive(pipelines_, current_pipeline_)) return false;
        for (const VertexAttribute &a : pipelines_[current_pipeline_ - 1].attributes) {
            if (a.instance_divisor != 0) return true;
        }
        return false;
    }

    void restore_framebuffer(FramebufferHandle tracked)
    {
        GLuint id = 0;
        if (slot_alive(framebuffers_, tracked)) {
            id = framebuffers_[tracked - 1].fbo;
        }
        gl::gl().BindFramebuffer(GL_FRAMEBUFFER, id);
        bound_framebuffer_ = tracked;
    }

    void apply_pipeline_state(const PipelineSlot &p)
    {
        gl::GLFunctions &api = gl::gl();
        if (p.depth_test) {
            api.Enable(GL_DEPTH_TEST);
        } else {
            api.Disable(GL_DEPTH_TEST);
        }
        api.DepthMask(p.depth_write ? GL_TRUE : GL_FALSE);
        if (p.cull_back) {
            api.Enable(GL_CULL_FACE);
            api.CullFace(GL_BACK);
        } else {
            api.Disable(GL_CULL_FACE);
        }
        switch (p.blend_mode) {
        case BlendMode::None:
            api.Disable(GL_BLEND);
            break;
        case BlendMode::Alpha:
            api.Enable(GL_BLEND);
            api.BlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            break;
        case BlendMode::Additive:
            api.Enable(GL_BLEND);
            api.BlendFunc(GL_SRC_ALPHA, GL_ONE);
            break;
        case BlendMode::Premultiplied:
            api.Enable(GL_BLEND);
            api.BlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            break;
        case BlendMode::Multiply:
            api.Enable(GL_BLEND);
            api.BlendFunc(GL_DST_COLOR, GL_ZERO);
            break;
        default:
            api.Disable(GL_BLEND);
            break;
        }
        if (p.point_size_from_shader) {
            api.Enable(GL_PROGRAM_POINT_SIZE);
        } else {
            api.Disable(GL_PROGRAM_POINT_SIZE);
        }
    }

    GLint locate_uniform(PipelineHandle h, const char *name, const char *fn_name)
    {
        if (!initialized_) return -1;
        if (!slot_alive(pipelines_, h)) {
            log(LogLevel::Error, "%s: invalid pipeline handle %u", fn_name, static_cast<unsigned>(h));
            return -1;
        }
        if (h != current_pipeline_) {
            log(LogLevel::Error, "%s: pipeline %u is not bound (current=%u)", fn_name,
                static_cast<unsigned>(h), static_cast<unsigned>(current_pipeline_));
            return -1;
        }
        if (!name) {
            log(LogLevel::Error, "%s: null uniform name", fn_name);
            return -1;
        }
        PipelineSlot &p = pipelines_[h - 1];
        auto it = p.uniform_cache.find(name);
        if (it != p.uniform_cache.end()) {
            return it->second;
        }
        const GLint loc = gl::gl().GetUniformLocation(p.program, name);
        p.uniform_cache.emplace(name, loc);
        if (loc < 0) {
            log(LogLevel::Warn, "%s: uniform '%s' not found/unused", fn_name, name);
        }
        return loc;
    }

    bool initialized_ = false;
    bool tf_active_ = false;
    BufferHandle tf_capture_ = kInvalidHandle;
    f32 max_point_size_ = 1.0f;
    GLuint scratch_vao_ = 0;
    std::vector<BufferSlot> buffers_;
    std::vector<u32> buffer_free_;
    std::vector<ShaderSlot> shaders_;
    std::vector<u32> shader_free_;
    std::vector<TextureSlot> textures_;
    std::vector<u32> texture_free_;
    std::vector<SamplerSlot> samplers_;
    std::vector<u32> sampler_free_;
    std::vector<SamplerHandle> bound_samplers_;
    std::vector<FramebufferSlot> framebuffers_;
    std::vector<u32> framebuffer_free_;
    std::vector<PipelineSlot> pipelines_;
    std::vector<u32> pipeline_free_;
    std::vector<QuerySlot> queries_;
    std::vector<u32> query_free_;
    std::vector<TimerSlot> timers_;
    std::vector<u32> timer_free_;
    OcclusionQueryHandle active_query_ = kInvalidHandle;
    GpuTimerHandle active_timer_ = kInvalidHandle;
    PipelineHandle current_pipeline_ = kInvalidHandle;
    BufferHandle bound_vertex_buffer_ = kInvalidHandle;
    BufferHandle bound_instance_buffer_ = kInvalidHandle;
    BufferHandle bound_index_buffer_ = kInvalidHandle;
    FramebufferHandle bound_framebuffer_ = kInvalidHandle;
    u32 active_texture_unit_ = 0;
    u32 max_texture_units_ = 1;
    u32 max_texture_size_ = 2048;
    bool s3tc_supported_ = false;
    bool bptc_supported_ = false;
    bool astc_ldr_supported_ = false;
    u32 max_uniform_buffer_bindings_ = 1;
    u32 max_vertex_attribs_ = 16;
    u32 max_samples_ = 1;
    u32 max_color_attachments_ = 1;
};

}  // namespace

Device *create_gl_device()
{
    return new GLDevice();
}

}  // namespace octa::rhi
