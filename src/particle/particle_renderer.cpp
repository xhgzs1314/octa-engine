#include "particle/particle_renderer.h"

#include "particle/particle_point_shaders.h"

#include <cmath>
#include <cstdint>

namespace octa::particle {

namespace {

const char *kParticleVertexShader = R"GLSL(
#version 330 core
layout(location = 0) in vec2 aCorner;
layout(location = 1) in vec3 aPos;
layout(location = 2) in vec4 aColor;
layout(location = 3) in vec2 aSizeRot;
uniform mat4 uViewProj;
uniform vec3 uCamRight;
uniform vec3 uCamUp;
out vec4 vColor;
out vec2 vCorner;
out vec3 vWorldPos;
void main()
{
    float s = sin(aSizeRot.y);
    float c = cos(aSizeRot.y);
    vec2 rc = vec2(aCorner.x * c - aCorner.y * s, aCorner.x * s + aCorner.y * c);
    vec3 world = aPos + (uCamRight * rc.x + uCamUp * rc.y) * (aSizeRot.x * 0.5);
    vColor = aColor;
    vCorner = aCorner;
    vWorldPos = world;
    gl_Position = uViewProj * vec4(world, 1.0);
}
)GLSL";

const char *kParticleFragmentShader = R"GLSL(
#version 330 core
in vec4 vColor;
in vec2 vCorner;
in vec3 vWorldPos;
uniform sampler2D uTexture;
uniform int uUseTexture;
uniform int uSoftCircle;
uniform float uSoftness;
uniform float uIntensity;
uniform vec3 uCamRight;
uniform vec3 uCamUp;
uniform int uLit;
uniform vec3 uLightDir;
uniform vec3 uLightColor;
uniform vec3 uAmbient;
uniform int uShadowOn;
uniform mat4 uLightVP;
uniform sampler2D uShadowMap;
uniform float uShadowBias;
uniform float uShadowStrength;
uniform int uModulateColor;
out vec4 FragColor;
void main()
{
    float falloff = 1.0;
    if (uSoftCircle != 0) {
        float r = length(vCorner);
        if (r > 1.0) discard;
        float edge0 = clamp(1.0 - uSoftness, 0.0, 0.999);
        falloff = 1.0 - smoothstep(edge0, 1.0, r);
    }
    vec4 col = vColor;
    if (uUseTexture != 0) {
        col *= texture(uTexture, vCorner * 0.5 + 0.5);
    }
    float a = clamp(col.a * falloff, 0.0, 1.0);
    if (a <= 0.0) discard;
    vec3 rgb = col.rgb * uIntensity;
    if (uLit != 0) {
        vec2 q = clamp(vCorner, vec2(-1.0), vec2(1.0));
        float z = sqrt(max(0.0, 1.0 - dot(q, q)));
        vec3 n = vec3(q, z);
        vec3 fwd = normalize(cross(uCamRight, uCamUp));
        vec3 l = vec3(dot(uLightDir, uCamRight), dot(uLightDir, uCamUp),
                      dot(uLightDir, fwd));
        float ndl = max(dot(n, normalize(l)), 0.0);
        rgb *= (uAmbient + uLightColor * ndl);
    }
    if (uShadowOn != 0) {
        vec4 lp = uLightVP * vec4(vWorldPos, 1.0);
        float shaded = 1.0;
        if (lp.w > 0.0) {
            vec3 sp = lp.xyz / lp.w * 0.5 + 0.5;
            if (sp.x >= 0.0 && sp.x <= 1.0 && sp.y >= 0.0 && sp.y <= 1.0 &&
                sp.z >= 0.0 && sp.z <= 1.0) {
                float d = texture(uShadowMap, sp.xy).r;
                if (sp.z > d + uShadowBias) {
                    shaded = 1.0 - clamp(uShadowStrength, 0.0, 1.0);
                }
            }
        }
        rgb *= shaded;
    }
    if (uModulateColor != 0) rgb *= a;
    FragColor = vec4(rgb, a);
}
)GLSL";

bool finite_vec3(const vec3 &v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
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

}  // namespace

bool ParticleRenderer::init(rhi::Device &device, u32 max_instances)
{
    if (max_instances == 0) return false;
    if (static_cast<u64>(max_instances) * sizeof(ParticleInstance) > 0xFFFFFFFFull) return false;
    if (initialized_) shutdown(device);

    rhi::ShaderDesc vs_desc{};
    vs_desc.stage = rhi::ShaderStage::Vertex;
    vs_desc.source = kParticleVertexShader;
    rhi::ShaderDesc fs_desc{};
    fs_desc.stage = rhi::ShaderStage::Fragment;
    fs_desc.source = kParticleFragmentShader;
    rhi::ShaderDesc pvs_desc{};
    pvs_desc.stage = rhi::ShaderStage::Vertex;
    pvs_desc.source = detail::kInstancePointVertexShader;
    rhi::ShaderDesc pfs_desc{};
    pfs_desc.stage = rhi::ShaderStage::Fragment;
    pfs_desc.source = detail::kPointFragmentShader;

    const rhi::ShaderHandle vs = device.create_shader(vs_desc);
    const rhi::ShaderHandle fs = device.create_shader(fs_desc);
    const rhi::ShaderHandle pvs = device.create_shader(pvs_desc);
    const rhi::ShaderHandle pfs = device.create_shader(pfs_desc);
    rhi::PipelineHandle pipes[4] = {kInvalidHandle, kInvalidHandle, kInvalidHandle, kInvalidHandle};
    rhi::PipelineHandle point_pipes[4] = {kInvalidHandle, kInvalidHandle, kInvalidHandle,
                                          kInvalidHandle};
    const ParticleBlendMode modes[4] = {ParticleBlendMode::Alpha,
                                        ParticleBlendMode::Additive,
                                        ParticleBlendMode::Premultiplied,
                                        ParticleBlendMode::Multiply};
    if (vs != kInvalidHandle && fs != kInvalidHandle) {
        const rhi::VertexAttribute attrs[4] = {
            {0, 2, 0, rhi::VertexAttribType::Float, 0},
            {1, 3, 0, rhi::VertexAttribType::Float, 1},
            {2, 4, 20, rhi::VertexAttribType::Float, 1},
            {3, 2, 12, rhi::VertexAttribType::Float, 1},
        };
        for (int i = 0; i < 4; ++i) {
            rhi::PipelineDesc desc{};
            desc.vertex_shader = vs;
            desc.fragment_shader = fs;
            desc.attributes = attrs;
            desc.attribute_count = 4;
            desc.stride_bytes = 8;
            desc.instance_stride_bytes = static_cast<u32>(sizeof(ParticleInstance));
            desc.depth_test = true;
            desc.depth_write = false;
            desc.cull_back = false;
            desc.blend = true;
            desc.blend_mode = to_rhi_blend(modes[i]);
            pipes[i] = device.create_pipeline(desc);
        }
    }
    if (pvs != kInvalidHandle && pfs != kInvalidHandle) {
        const rhi::VertexAttribute pattrs[3] = {
            {1, 3, 0, rhi::VertexAttribType::Float, 1},
            {2, 4, 20, rhi::VertexAttribType::Float, 1},
            {3, 2, 12, rhi::VertexAttribType::Float, 1},
        };
        for (int i = 0; i < 4; ++i) {
            rhi::PipelineDesc desc{};
            desc.vertex_shader = pvs;
            desc.fragment_shader = pfs;
            desc.attributes = pattrs;
            desc.attribute_count = 3;
            desc.stride_bytes = 8;
            desc.instance_stride_bytes = static_cast<u32>(sizeof(ParticleInstance));
            desc.depth_test = true;
            desc.depth_write = false;
            desc.cull_back = false;
            desc.blend = true;
            desc.blend_mode = to_rhi_blend(modes[i]);
            desc.point_size_from_shader = true;
            point_pipes[i] = device.create_pipeline(desc);
        }
    }
    if (vs != kInvalidHandle) device.destroy_shader(vs);
    if (fs != kInvalidHandle) device.destroy_shader(fs);
    if (pvs != kInvalidHandle) device.destroy_shader(pvs);
    if (pfs != kInvalidHandle) device.destroy_shader(pfs);
    bool pipes_ok = true;
    for (int i = 0; i < 4; ++i) {
        if (pipes[i] == kInvalidHandle || point_pipes[i] == kInvalidHandle) pipes_ok = false;
    }
    if (!pipes_ok) {
        for (int i = 0; i < 4; ++i) {
            if (pipes[i] != kInvalidHandle) device.destroy_pipeline(pipes[i]);
            if (point_pipes[i] != kInvalidHandle) device.destroy_pipeline(point_pipes[i]);
        }
        return false;
    }

    const f32 quad[12] = {
        -1.0f, -1.0f, 1.0f, -1.0f, 1.0f, 1.0f,
        -1.0f, -1.0f, 1.0f, 1.0f, -1.0f, 1.0f,
    };
    rhi::BufferDesc quad_desc{};
    quad_desc.type = rhi::BufferType::Vertex;
    quad_desc.usage = rhi::BufferUsage::Static;
    quad_desc.size_bytes = static_cast<u32>(sizeof(quad));
    const rhi::BufferHandle quad_vbo = device.create_buffer(quad_desc, quad);

    rhi::BufferDesc inst_desc{};
    inst_desc.type = rhi::BufferType::Vertex;
    inst_desc.usage = rhi::BufferUsage::Stream;
    inst_desc.size_bytes = max_instances * static_cast<u32>(sizeof(ParticleInstance));
    const rhi::BufferHandle inst_vbo = device.create_buffer(inst_desc, nullptr);

    if (quad_vbo == kInvalidHandle || inst_vbo == kInvalidHandle) {
        if (quad_vbo != kInvalidHandle) device.destroy_buffer(quad_vbo);
        if (inst_vbo != kInvalidHandle) device.destroy_buffer(inst_vbo);
        for (int i = 0; i < 4; ++i) {
            device.destroy_pipeline(pipes[i]);
            device.destroy_pipeline(point_pipes[i]);
        }
        return false;
    }

    for (int i = 0; i < 4; ++i) {
        pipeline_[i] = pipes[i];
        point_pipeline_[i] = point_pipes[i];
    }
    quad_vbo_ = quad_vbo;
    instance_vbo_ = inst_vbo;
    const f32 mps = device.max_point_size();
    max_point_size_ = (std::isfinite(mps) && mps >= 1.0f) ? mps : 1.0f;
    capacity_ = max_instances;
    initialized_ = true;
    return true;
}

void ParticleRenderer::shutdown(rhi::Device &device)
{
    for (int i = 0; i < 4; ++i) {
        if (pipeline_[i] != kInvalidHandle) {
            device.destroy_pipeline(pipeline_[i]);
            pipeline_[i] = kInvalidHandle;
        }
        if (point_pipeline_[i] != kInvalidHandle) {
            device.destroy_pipeline(point_pipeline_[i]);
            point_pipeline_[i] = kInvalidHandle;
        }
    }
    if (quad_vbo_ != kInvalidHandle) {
        device.destroy_buffer(quad_vbo_);
        quad_vbo_ = kInvalidHandle;
    }
    if (instance_vbo_ != kInvalidHandle) {
        device.destroy_buffer(instance_vbo_);
        instance_vbo_ = kInvalidHandle;
    }
    capacity_ = 0;
    initialized_ = false;
}

bool ParticleRenderer::render(rhi::Device &device, const ParticleInstance *instances, u32 count,
                              const ParticleRenderParams &params, ParticleRenderStats *stats,
                              const ParticleRenderHooks *hooks)
{
    ParticleRenderStats local{};
    if (stats) *stats = local;
    if (!initialized_) return false;
    const u32 blend_index = static_cast<u32>(params.blend);
    if (blend_index >= 4) return false;
    if (params.view_proj == nullptr) return false;
    for (int i = 0; i < 16; ++i) {
        if (!std::isfinite(params.view_proj[i])) return false;
    }
    if (!finite_vec3(params.camera_right) || !finite_vec3(params.camera_up)) return false;
    if (!std::isfinite(params.softness) || !std::isfinite(params.intensity) ||
        params.intensity < 0.0f)
        return false;
    if (count > 0 && instances == nullptr) return false;
    if (count > capacity_) return false;
    if (params.use_texture && params.texture == kInvalidHandle) return false;

    const bool shadow_on =
        params.shadow_depth != kInvalidHandle || params.light_view_proj != nullptr;
    if (shadow_on) {
        if (params.shadow_depth == kInvalidHandle || params.light_view_proj == nullptr)
            return false;
        for (int i = 0; i < 16; ++i) {
            if (!std::isfinite(params.light_view_proj[i])) return false;
        }
        if (!std::isfinite(params.shadow_bias) || !std::isfinite(params.shadow_strength))
            return false;
    }
    if (params.lit) {
        if (!finite_vec3(params.light_dir) || !finite_vec3(params.light_color) ||
            !finite_vec3(params.ambient))
            return false;
        if (params.light_dir.length() < 1e-6f) return false;
    }
    if (params.point_sprites) {
        if (params.view == nullptr || params.projection == nullptr ||
            params.viewport_height == 0)
            return false;
        for (int i = 0; i < 16; ++i) {
            if (!std::isfinite(params.view->m[i]) || !std::isfinite(params.projection->m[i]))
                return false;
        }
        if (!(std::fabs(params.projection->m[5]) > 1e-6f)) return false;
    }

    local.submitted = count;
    if (hooks && hooks->pre_render) {
        if (!hooks->pre_render(hooks->ctx, device, params)) return false;
    }

    bool ok = true;
    if (hooks && hooks->render_instances) {
        ok = count == 0 ? true
                        : hooks->render_instances(hooks->ctx, device, instances, count, params);
        local.custom_draw = true;
        local.draw_calls = (ok && count > 0) ? 1u : 0u;
        local.drawn = ok ? count : 0u;
    } else if (count > 0) {
        const u64 bytes = static_cast<u64>(count) * sizeof(ParticleInstance);
        if (bytes > 0xFFFFFFFFull) {
            ok = false;
        } else if (!device.update_buffer(instance_vbo_, instances, static_cast<u32>(bytes), 0)) {
            ok = false;
        } else {
            const bool point_mode = params.point_sprites;
            const rhi::PipelineHandle pipe = point_mode ? point_pipeline_[blend_index]
                                                        : pipeline_[blend_index];
            const bool modulate = params.blend == ParticleBlendMode::Premultiplied ||
                                  params.blend == ParticleBlendMode::Multiply;
            device.bind_pipeline(pipe);
            device.bind_vertex_buffer(quad_vbo_);
            device.bind_instance_buffer(instance_vbo_);
            device.set_uniform_mat4(pipe, "uViewProj", params.view_proj);
            device.set_uniform_i32(pipe, "uTexture", 0);
            device.set_uniform_i32(pipe, "uUseTexture", params.use_texture ? 1 : 0);
            device.set_uniform_i32(pipe, "uSoftCircle", params.soft_circle ? 1 : 0);
            device.set_uniform_f32(pipe, "uSoftness", clampf(params.softness, 0.0f, 1.0f));
            device.set_uniform_f32(pipe, "uIntensity", params.intensity);
            device.set_uniform_i32(pipe, "uModulateColor", modulate ? 1 : 0);
            device.bind_texture(0, params.use_texture ? params.texture : kInvalidHandle);
            if (point_mode) {
                const f32 proj_scale =
                    params.projection->m[5] * static_cast<f32>(params.viewport_height) * 0.5f;
                device.set_uniform_mat4(pipe, "uView", params.view->m);
                device.set_uniform_f32(pipe, "uProjScale", proj_scale);
                device.set_uniform_f32(pipe, "uMaxPointSize", max_point_size_);
                device.draw_instanced(rhi::PrimitiveType::Points, 1, count);
            } else {
                device.set_uniform_vec3(pipe, "uCamRight", params.camera_right.x,
                                        params.camera_right.y, params.camera_right.z);
                device.set_uniform_vec3(pipe, "uCamUp", params.camera_up.x, params.camera_up.y,
                                        params.camera_up.z);
                device.set_uniform_i32(pipe, "uLit", params.lit ? 1 : 0);
                device.set_uniform_vec3(pipe, "uLightDir", params.light_dir.x, params.light_dir.y,
                                        params.light_dir.z);
                device.set_uniform_vec3(pipe, "uLightColor", params.light_color.x,
                                        params.light_color.y, params.light_color.z);
                device.set_uniform_vec3(pipe, "uAmbient", params.ambient.x, params.ambient.y,
                                        params.ambient.z);
                device.set_uniform_i32(pipe, "uShadowOn", shadow_on ? 1 : 0);
                if (shadow_on) {
                    device.set_uniform_mat4(pipe, "uLightVP", params.light_view_proj);
                    device.set_uniform_f32(pipe, "uShadowBias", params.shadow_bias);
                    device.set_uniform_f32(pipe, "uShadowStrength",
                                           clampf(params.shadow_strength, 0.0f, 1.0f));
                }
                device.set_uniform_i32(pipe, "uShadowMap", 1);
                device.bind_texture(1, shadow_on ? params.shadow_depth : kInvalidHandle);
                device.draw_instanced(rhi::PrimitiveType::Triangles, 6, count);
            }
            local.drawn = count;
            local.draw_calls = 1;
        }
    }

    if (hooks && hooks->post_render) hooks->post_render(hooks->ctx, device, params);
    if (stats) *stats = local;
    return ok;
}

}  // namespace octa::particle
