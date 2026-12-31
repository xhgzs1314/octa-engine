#include "particle/particle_gpu.h"

#include "particle/particle_point_shaders.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace octa::particle {

namespace {

constexpr u32 kSimUniformFloatCount = 72;  // 18 vec4：grav/drag、misc、4 个力场 x 4 vec4

const char *kSimVertexShader = R"GLSL(
#version 330 core
layout(location = 0) in vec4 a0;
layout(location = 1) in vec4 a1;
layout(location = 2) in vec4 a2;
layout(location = 3) in vec4 a3;
layout(location = 4) in vec4 a4;
layout(std140) uniform GpuSimParams {
    vec4 uGravDrag;
    vec4 uMisc;
    vec4 uFields[16];
};
out vec4 v0;
out vec4 v1;
out vec4 v2;
out vec4 v3;
out vec4 v4;
vec3 eval_field(vec4 f0, vec4 f1, vec4 f2, vec4 f3, vec3 pos)
{
    float type = f0.w;
    float strength = f0.x;
    float radius = f0.y;
    float falloff = f0.z;
    vec3 origin = f1.xyz;
    vec3 vector = f2.xyz;
    vec3 axis = f3.xyz;
    float weight = 1.0;
    vec3 delta = pos - origin;
    float dist = length(delta);
    bool limited = radius > 0.0;
    if (limited) {
        if (!(dist < radius)) return vec3(0.0);
        if (falloff > 0.0) {
            float ratio = max(0.0, 1.0 - dist / radius);
            weight = pow(ratio, falloff);
        }
    }
    if (type < 0.5) {
        return vector * weight;
    } else if (type < 1.5) {
        if (dist < 1e-8) return vec3(0.0);
        return (delta / dist) * (strength * weight);
    }
    vec3 ax = length(axis) > 1e-8 ? normalize(axis) : vec3(0.0, 1.0, 0.0);
    return cross(ax, delta) * (strength * weight);
}
void main()
{
    vec3 pos = a0.xyz;
    float life = a0.w;
    vec3 vel = a1.xyz;
    float age = a1.w;
    if (life > 0.0 && age < life) {
        float h = uMisc.x;
        vec3 accel = uGravDrag.xyz * a4.y;
        int count = int(uMisc.z + 0.5);
        if (count > 0) accel += eval_field(uFields[0], uFields[1], uFields[2], uFields[3], pos);
        if (count > 1) accel += eval_field(uFields[4], uFields[5], uFields[6], uFields[7], pos);
        if (count > 2) accel += eval_field(uFields[8], uFields[9], uFields[10], uFields[11], pos);
        if (count > 3) accel += eval_field(uFields[12], uFields[13], uFields[14], uFields[15], pos);
        vel += accel * h;
        float drag = a4.x + uGravDrag.w;
        if (drag > 0.0) vel *= exp(-drag * h);
        float max_speed = uMisc.y;
        if (max_speed > 0.0) {
            float sp = length(vel);
            if (sp > max_speed) vel *= max_speed / sp;
        }
        pos += vel * h;
        age += h;
    }
    v0 = vec4(pos, life);
    v1 = vec4(vel, age);
    v2 = a2;
    v3 = a3;
    v4 = a4;
}
)GLSL";

const char *kSimFragmentShader = R"GLSL(
#version 330 core
out vec4 FragColor;
void main()
{
    FragColor = vec4(0.0);
}
)GLSL";

bool finite_vec3(const vec3 &v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool field_valid(const ForceField &f)
{
    if (static_cast<u32>(f.type) > static_cast<u32>(ForceFieldType::Vortex)) return false;
    if (!finite_vec3(f.origin) || !finite_vec3(f.vector) || !finite_vec3(f.axis)) return false;
    if (!std::isfinite(f.strength) || !std::isfinite(f.radius) || !std::isfinite(f.falloff))
        return false;
    return f.falloff >= 0.0f;
}

rhi::BlendMode to_rhi_blend(ParticleBlendMode mode)
{
    switch (mode) {
    case ParticleBlendMode::Alpha:
        return rhi::BlendMode::Alpha;
    case ParticleBlendMode::Additive:
        return rhi::BlendMode::Additive;
    case ParticleBlendMode::Premultiplied:
        return rhi::BlendMode::Premultiplied;
    case ParticleBlendMode::Multiply:
        return rhi::BlendMode::Multiply;
    }
    return rhi::BlendMode::Alpha;
}

struct SimUniforms {
    f32 values[kSimUniformFloatCount];
};

void fill_sim_uniforms(SimUniforms &u, const GpuSimParams &p, f32 h)
{
    for (f32 &v : u.values) v = 0.0f;
    u.values[0] = p.gravity.x;
    u.values[1] = p.gravity.y;
    u.values[2] = p.gravity.z;
    u.values[3] = p.global_drag;
    u.values[4] = h;
    u.values[5] = p.max_speed;
    const u32 field_count = std::min<u32>(p.field_count, 4u);
    u.values[6] = static_cast<f32>(field_count);
    u.values[7] = 0.0f;
    for (u32 i = 0; i < field_count; ++i) {
        const ForceField &f = p.fields[i];
        const u32 base = 8 + i * 16;
        u.values[base + 0] = f.strength;
        u.values[base + 1] = f.radius;
        u.values[base + 2] = f.falloff;
        u.values[base + 3] = static_cast<f32>(static_cast<u32>(f.type));
        u.values[base + 4] = f.origin.x;
        u.values[base + 5] = f.origin.y;
        u.values[base + 6] = f.origin.z;
        u.values[base + 7] = 0.0f;
        u.values[base + 8] = f.vector.x;
        u.values[base + 9] = f.vector.y;
        u.values[base + 10] = f.vector.z;
        u.values[base + 11] = 0.0f;
        u.values[base + 12] = f.axis.x;
        u.values[base + 13] = f.axis.y;
        u.values[base + 14] = f.axis.z;
        u.values[base + 15] = 0.0f;
    }
}

}  // namespace

bool gpu_particle_state_valid(const GpuParticleState &s)
{
    const f32 values[] = {s.x,    s.y,    s.z,    s.life, s.vx,   s.vy,  s.vz,
                          s.age,  s.size_start, s.size_end, s.rotation, s.spin,
                          s.r,    s.g,    s.b,    s.a,    s.drag, s.gravity_scale,
                          s.user, s.flags};
    for (f32 v : values) {
        if (!std::isfinite(v)) return false;
    }
    if (s.life < 0.0f || s.age < 0.0f) return false;
    if (s.size_start < 0.0f || s.size_end < 0.0f) return false;
    if (s.drag < 0.0f) return false;
    return true;
}

GpuParticleState gpu_particle_state_from_particle(const Particle &p)
{
    GpuParticleState s{};
    s.x = p.pos.x;
    s.y = p.pos.y;
    s.z = p.pos.z;
    s.life = p.life;
    s.vx = p.vel.x;
    s.vy = p.vel.y;
    s.vz = p.vel.z;
    s.age = p.age;
    s.size_start = p.size_start;
    s.size_end = p.size_end;
    s.rotation = p.rotation;
    s.spin = p.spin;
    s.r = p.color_start.r;
    s.g = p.color_start.g;
    s.b = p.color_start.b;
    s.a = p.color_start.a;
    s.drag = p.drag;
    s.gravity_scale = p.gravity_scale;
    s.user = 0.0f;
    s.flags = static_cast<f32>(p.user_flags);
    return s;
}

bool gpu_particle_state_to_particle(const GpuParticleState &s, Particle &out)
{
    if (!gpu_particle_state_valid(s) || !(s.life > 0.0f)) return false;
    Particle p{};
    p.pos = {s.x, s.y, s.z};
    p.vel = {s.vx, s.vy, s.vz};
    p.age = s.age;
    p.life = s.life;
    p.size_start = s.size_start;
    p.size_end = s.size_end;
    p.color_start = {s.r, s.g, s.b, s.a};
    p.color_end = {s.r, s.g, s.b, 0.0f};
    p.rotation = s.rotation + s.spin * s.age;
    if (!std::isfinite(p.rotation)) p.rotation = s.rotation;
    p.spin = s.spin;
    p.drag = s.drag;
    p.gravity_scale = s.gravity_scale;
    p.user_flags = s.flags > 0.0f
        ? static_cast<u32>(std::min(s.flags, 4294967040.0f))
        : 0u;
    if (!particle_params_valid(p)) return false;
    out = p;
    return true;
}

bool GpuParticleSystem::init(rhi::Device &device, u32 max_particles)
{
    if (max_particles == 0) return false;
    if (static_cast<u64>(max_particles) * sizeof(GpuParticleState) > 0xFFFFFFFFull) return false;
    if (initialized_) shutdown(device);

    rhi::ShaderDesc vs_desc{};
    vs_desc.stage = rhi::ShaderStage::Vertex;
    vs_desc.source = kSimVertexShader;
    rhi::ShaderDesc fs_desc{};
    fs_desc.stage = rhi::ShaderStage::Fragment;
    fs_desc.source = kSimFragmentShader;
    const rhi::ShaderHandle vs = device.create_shader(vs_desc);
    const rhi::ShaderHandle fs = device.create_shader(fs_desc);
    rhi::PipelineHandle sim_pipeline = kInvalidHandle;
    if (vs != kInvalidHandle && fs != kInvalidHandle) {
        const rhi::VertexAttribute attrs[5] = {
            {0, 4, 0, rhi::VertexAttribType::Float, 0},
            {1, 4, 16, rhi::VertexAttribType::Float, 0},
            {2, 4, 32, rhi::VertexAttribType::Float, 0},
            {3, 4, 48, rhi::VertexAttribType::Float, 0},
            {4, 4, 64, rhi::VertexAttribType::Float, 0},
        };
        const char *const varyings[5] = {"v0", "v1", "v2", "v3", "v4"};
        const rhi::UniformBlockBinding ub{"GpuSimParams", 0};
        rhi::PipelineDesc pd{};
        pd.vertex_shader = vs;
        pd.fragment_shader = fs;
        pd.attributes = attrs;
        pd.attribute_count = 5;
        pd.stride_bytes = static_cast<u32>(sizeof(GpuParticleState));
        pd.depth_test = false;
        pd.depth_write = false;
        pd.cull_back = false;
        pd.blend = false;
        pd.transform_feedback_varyings = varyings;
        pd.transform_feedback_varying_count = 5;
        pd.transform_feedback_interleaved = true;
        pd.uniform_blocks = &ub;
        pd.uniform_block_count = 1;
        sim_pipeline = device.create_pipeline(pd);
    }
    if (vs != kInvalidHandle) device.destroy_shader(vs);
    if (fs != kInvalidHandle) device.destroy_shader(fs);
    if (sim_pipeline == kInvalidHandle) return false;

    rhi::ShaderDesc pvs_desc{};
    pvs_desc.stage = rhi::ShaderStage::Vertex;
    pvs_desc.source = detail::kStatePointVertexShader;
    rhi::ShaderDesc pfs_desc{};
    pfs_desc.stage = rhi::ShaderStage::Fragment;
    pfs_desc.source = detail::kPointFragmentShader;
    const rhi::ShaderHandle pvs = device.create_shader(pvs_desc);
    const rhi::ShaderHandle pfs = device.create_shader(pfs_desc);
    rhi::PipelineHandle point_pipes[4] = {kInvalidHandle, kInvalidHandle, kInvalidHandle,
                                          kInvalidHandle};
    if (pvs != kInvalidHandle && pfs != kInvalidHandle) {
        const rhi::VertexAttribute pattrs[5] = {
            {0, 4, 0, rhi::VertexAttribType::Float, 0},
            {1, 4, 16, rhi::VertexAttribType::Float, 0},
            {2, 4, 32, rhi::VertexAttribType::Float, 0},
            {3, 4, 48, rhi::VertexAttribType::Float, 0},
            {4, 4, 64, rhi::VertexAttribType::Float, 0},
        };
        const ParticleBlendMode modes[4] = {ParticleBlendMode::Alpha,
                                            ParticleBlendMode::Additive,
                                            ParticleBlendMode::Premultiplied,
                                            ParticleBlendMode::Multiply};
        for (int i = 0; i < 4; ++i) {
            rhi::PipelineDesc pd{};
            pd.vertex_shader = pvs;
            pd.fragment_shader = pfs;
            pd.attributes = pattrs;
            pd.attribute_count = 5;
            pd.stride_bytes = static_cast<u32>(sizeof(GpuParticleState));
            pd.depth_test = true;
            pd.depth_write = false;
            pd.cull_back = false;
            pd.blend = true;
            pd.blend_mode = to_rhi_blend(modes[i]);
            pd.point_size_from_shader = true;
            point_pipes[i] = device.create_pipeline(pd);
        }
    }
    if (pvs != kInvalidHandle) device.destroy_shader(pvs);
    if (pfs != kInvalidHandle) device.destroy_shader(pfs);
    bool points_ok = true;
    for (int i = 0; i < 4; ++i) {
        if (point_pipes[i] == kInvalidHandle) points_ok = false;
    }
    if (!points_ok) {
        for (int i = 0; i < 4; ++i) {
            if (point_pipes[i] != kInvalidHandle) device.destroy_pipeline(point_pipes[i]);
        }
        device.destroy_pipeline(sim_pipeline);
        return false;
    }

    const u32 state_bytes = max_particles * static_cast<u32>(sizeof(GpuParticleState));
    std::vector<u8> zeros(state_bytes, 0);
    rhi::BufferDesc buffer_desc{};
    buffer_desc.type = rhi::BufferType::Vertex;
    buffer_desc.usage = rhi::BufferUsage::Stream;
    buffer_desc.size_bytes = state_bytes;
    const rhi::BufferHandle vbo0 = device.create_buffer(buffer_desc, zeros.data());
    const rhi::BufferHandle vbo1 = device.create_buffer(buffer_desc, zeros.data());
    SimUniforms zero_uniforms{};
    for (f32 &v : zero_uniforms.values) v = 0.0f;
    rhi::BufferDesc ubo_desc{};
    ubo_desc.type = rhi::BufferType::Uniform;
    ubo_desc.usage = rhi::BufferUsage::Dynamic;
    ubo_desc.size_bytes = static_cast<u32>(sizeof(SimUniforms));
    const rhi::BufferHandle ubo = device.create_buffer(ubo_desc, &zero_uniforms);
    if (vbo0 == kInvalidHandle || vbo1 == kInvalidHandle || ubo == kInvalidHandle) {
        if (vbo0 != kInvalidHandle) device.destroy_buffer(vbo0);
        if (vbo1 != kInvalidHandle) device.destroy_buffer(vbo1);
        if (ubo != kInvalidHandle) device.destroy_buffer(ubo);
        for (int i = 0; i < 4; ++i) device.destroy_pipeline(point_pipes[i]);
        device.destroy_pipeline(sim_pipeline);
        return false;
    }

    sim_pipeline_ = sim_pipeline;
    for (int i = 0; i < 4; ++i) point_pipeline_[i] = point_pipes[i];
    state_vbo_[0] = vbo0;
    state_vbo_[1] = vbo1;
    sim_ubo_ = ubo;
    const f32 mps = device.max_point_size();
    max_point_size_ = (std::isfinite(mps) && mps >= 1.0f) ? mps : 1.0f;
    capacity_ = max_particles;
    active_ = 0;
    source_ = 0;
    initialized_ = true;
    return true;
}

void GpuParticleSystem::shutdown(rhi::Device &device)
{
    if (sim_pipeline_ != kInvalidHandle) {
        device.destroy_pipeline(sim_pipeline_);
        sim_pipeline_ = kInvalidHandle;
    }
    for (int i = 0; i < 4; ++i) {
        if (point_pipeline_[i] != kInvalidHandle) {
            device.destroy_pipeline(point_pipeline_[i]);
            point_pipeline_[i] = kInvalidHandle;
        }
    }
    for (int i = 0; i < 2; ++i) {
        if (state_vbo_[i] != kInvalidHandle) {
            device.destroy_buffer(state_vbo_[i]);
            state_vbo_[i] = kInvalidHandle;
        }
    }
    if (sim_ubo_ != kInvalidHandle) {
        device.destroy_buffer(sim_ubo_);
        sim_ubo_ = kInvalidHandle;
    }
    max_point_size_ = 1.0f;
    capacity_ = 0;
    active_ = 0;
    source_ = 0;
    initialized_ = false;
}

bool GpuParticleSystem::upload(rhi::Device &device, const GpuParticleState *states, u32 count)
{
    if (!initialized_ || count > capacity_) return false;
    if (count > 0) {
        if (!states) return false;
        for (u32 i = 0; i < count; ++i) {
            if (!gpu_particle_state_valid(states[i])) return false;
        }
        if (!device.update_buffer(state_vbo_[source_], states,
                                  count * static_cast<u32>(sizeof(GpuParticleState)), 0))
            return false;
    }
    active_ = count;
    return true;
}

bool GpuParticleSystem::upload_range(rhi::Device &device, u32 start,
                                     const GpuParticleState *states, u32 count)
{
    if (!initialized_ || start > capacity_ || count > capacity_ - start) return false;
    if (count == 0) return true;
    if (!states) return false;
    for (u32 i = 0; i < count; ++i) {
        if (!gpu_particle_state_valid(states[i])) return false;
    }
    if (!device.update_buffer(state_vbo_[source_], states,
                              count * static_cast<u32>(sizeof(GpuParticleState)),
                              start * static_cast<u32>(sizeof(GpuParticleState))))
        return false;
    if (start + count > active_) active_ = start + count;
    return true;
}

bool GpuParticleSystem::set_active_count(u32 count)
{
    if (!initialized_ || count > capacity_) return false;
    active_ = count;
    return true;
}

u32 GpuParticleSystem::simulate(rhi::Device &device, const GpuSimParams &params, f32 dt)
{
    if (!initialized_) return 0;
    if (!(dt > 0.0f) || !std::isfinite(dt)) return 0;
    if (!(params.fixed_dt > 0.0f) || !std::isfinite(params.fixed_dt)) return 0;
    if (!finite_vec3(params.gravity)) return 0;
    if (!std::isfinite(params.global_drag) || params.global_drag < 0.0f) return 0;
    if (!std::isfinite(params.max_speed) || params.max_speed < 0.0f) return 0;
    if (params.field_count > 4) return 0;
    for (u32 i = 0; i < params.field_count; ++i) {
        if (!field_valid(params.fields[i])) return 0;
    }
    if (active_ == 0) return 0;

    const u32 max_sub = params.max_substeps > 0 ? params.max_substeps : 1u;
    u32 steps = 0;
    f32 remaining = dt;
    while (remaining > 1e-6f && steps < max_sub) {
        const f32 h = remaining < params.fixed_dt ? remaining : params.fixed_dt;
        SimUniforms uniforms{};
        fill_sim_uniforms(uniforms, params, h);
        if (!device.update_buffer(sim_ubo_, uniforms.values, sizeof(uniforms.values), 0))
            return steps;
        const u32 dst = source_ ^ 1u;
        device.bind_pipeline(sim_pipeline_);
        device.bind_vertex_buffer(state_vbo_[source_]);
        device.bind_uniform_buffer(0, sim_ubo_);
        device.set_rasterizer_discard(true);
        const bool begun = device.begin_transform_feedback(
            state_vbo_[dst], rhi::TransformFeedbackPrimitive::Points);
        if (begun) {
            device.draw(rhi::PrimitiveType::Points, active_);
            device.end_transform_feedback();
        }
        device.set_rasterizer_discard(false);
        if (!begun) return steps;
        source_ = dst;
        remaining -= h;
        ++steps;
    }
    return steps;
}

bool GpuParticleSystem::readback(rhi::Device &device, GpuParticleState *out, u32 start, u32 count)
{
    if (!initialized_) return false;
    if (count == 0) return true;
    if (!out) return false;
    if (start > capacity_ || count > capacity_ - start) return false;
    return device.read_buffer(state_vbo_[source_], out,
                              count * static_cast<u32>(sizeof(GpuParticleState)),
                              start * static_cast<u32>(sizeof(GpuParticleState)));
}

u32 GpuParticleSystem::readback_to_pool(rhi::Device &device, ParticlePool &pool, u32 start,
                                        u32 count)
{
    if (!initialized_ || count == 0) return 0;
    if (start > capacity_ || count > capacity_ - start) return 0;
    std::vector<GpuParticleState> temp(count);
    if (!readback(device, temp.data(), start, count)) return 0;
    u32 added = 0;
    for (const GpuParticleState &s : temp) {
        if (!gpu_particle_state_valid(s)) continue;
        if (!(s.life > 0.0f) || s.age >= s.life) continue;
        Particle p{};
        if (!gpu_particle_state_to_particle(s, p)) continue;
        if (pool.spawn(p).valid()) ++added;
    }
    return added;
}

bool GpuParticleSystem::render_points(rhi::Device &device,
                                      const GpuParticleRenderParams &params,
                                      GpuParticleSystemStats *stats)
{
    GpuParticleSystemStats local{};
    local.capacity = capacity_;
    local.active = active_;
    if (stats) *stats = local;
    if (!initialized_) return false;
    const u32 blend_index = static_cast<u32>(params.blend);
    if (blend_index >= 4) return false;
    if (params.view_proj == nullptr || params.view == nullptr || params.projection == nullptr ||
        params.viewport_height == 0)
        return false;
    for (int i = 0; i < 16; ++i) {
        if (!std::isfinite(params.view_proj->m[i]) || !std::isfinite(params.view->m[i]) ||
            !std::isfinite(params.projection->m[i]))
            return false;
    }
    const f32 py = params.projection->m[5];
    if (!(std::fabs(py) > 1e-6f)) return false;
    if (!std::isfinite(params.softness) || !std::isfinite(params.intensity) ||
        params.intensity < 0.0f)
        return false;
    if (params.use_texture && params.texture == kInvalidHandle) return false;
    if (active_ == 0) return true;

    const rhi::PipelineHandle pipe = point_pipeline_[blend_index];
    const bool modulate = params.blend == ParticleBlendMode::Premultiplied ||
                          params.blend == ParticleBlendMode::Multiply;
    device.bind_pipeline(pipe);
    device.bind_vertex_buffer(state_vbo_[source_]);
    device.set_uniform_mat4(pipe, "uViewProj", params.view_proj->m);
    device.set_uniform_mat4(pipe, "uView", params.view->m);
    device.set_uniform_f32(pipe, "uProjScale",
                           py * static_cast<f32>(params.viewport_height) * 0.5f);
    device.set_uniform_f32(pipe, "uMaxPointSize", max_point_size_);
    device.set_uniform_i32(pipe, "uTexture", 0);
    device.set_uniform_i32(pipe, "uUseTexture", params.use_texture ? 1 : 0);
    device.set_uniform_i32(pipe, "uSoftCircle", params.soft_circle ? 1 : 0);
    device.set_uniform_f32(pipe, "uSoftness", clampf(params.softness, 0.0f, 1.0f));
    device.set_uniform_f32(pipe, "uIntensity", params.intensity);
    device.set_uniform_i32(pipe, "uModulateColor", modulate ? 1 : 0);
    device.bind_texture(0, params.use_texture ? params.texture : kInvalidHandle);
    device.draw(rhi::PrimitiveType::Points, active_);
    local.draw_points = active_;
    if (stats) *stats = local;
    return true;
}

}  // namespace octa::particle
