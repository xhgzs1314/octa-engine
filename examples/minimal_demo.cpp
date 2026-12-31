// 最小模块构建演示：仅依赖 core + platform + rhi，不 include 其它引擎模块。
#include "core/log.h"
#include "platform/window.h"
#include "rhi/gl/gl_device.h"
#include "rhi/rhi.h"

#include <cstdlib>
#include <cstring>
#include <memory>

using namespace octa;

namespace {

const char *kVert = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aColor;
out vec3 vColor;
void main()
{
    vColor = aColor;
    gl_Position = vec4(aPos, 1.0);
}
)GLSL";

const char *kFrag = R"GLSL(
#version 330 core
in vec3 vColor;
out vec4 FragColor;
void main() { FragColor = vec4(vColor, 1.0); }
)GLSL";

struct Vertex { f32 x, y, z, r, g, b; };

}  // namespace

int main(int argc, char **argv)
{
    int frames = 0;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            frames = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--help") == 0) {
            std::printf("usage: octa_minimal [--frames N]\n");
            return 0;
        }
    }

    platform::WindowDesc wd;
    wd.title = "OctaEngine Minimal (core+platform+rhi)";
    wd.width = 640;
    wd.height = 360;
    platform::Window window;
    if (!window.create(wd) || !window.make_context_current()) {
        log(LogLevel::Error, "minimal: failed to create window/context");
        return 1;
    }
    std::unique_ptr<rhi::Device> device(rhi::create_gl_device());
    if (!device || !device->init()) {
        log(LogLevel::Error, "minimal: failed to init RHI device");
        window.destroy();
        return 1;
    }
    const rhi::ShaderHandle vs = device->create_shader({rhi::ShaderStage::Vertex, kVert});
    const rhi::ShaderHandle fs = device->create_shader({rhi::ShaderStage::Fragment, kFrag});
    const rhi::VertexAttribute attrs[2] = {
        {0, 3, 0, rhi::VertexAttribType::Float, 0},
        {1, 3, 12, rhi::VertexAttribType::Float, 0},
    };
    rhi::PipelineDesc pd{};
    pd.vertex_shader = vs;
    pd.fragment_shader = fs;
    pd.attributes = attrs;
    pd.attribute_count = 2;
    pd.stride_bytes = 24;
    const rhi::PipelineHandle pipe = device->create_pipeline(pd);
    const Vertex tri[3] = {
        {0.0f, 0.7f, 0.0f, 1.0f, 0.2f, 0.2f},
        {-0.7f, -0.6f, 0.0f, 0.2f, 1.0f, 0.2f},
        {0.7f, -0.6f, 0.0f, 0.2f, 0.4f, 1.0f},
    };
    rhi::BufferDesc bd{};
    bd.type = rhi::BufferType::Vertex;
    bd.size_bytes = sizeof(tri);
    const rhi::BufferHandle vbo = device->create_buffer(bd, tri);
    const bool ok = pipe != kInvalidHandle && vbo != kInvalidHandle;
    if (ok) {
        log(LogLevel::Info, "minimal: entering frame loop (frames=%d)", frames);
        int rendered = 0;
        while (window.pump_events() && !window.input().key_pressed(0x1B)) {
            device->set_viewport(0, 0, window.width(), window.height());
            device->clear(0.05f, 0.06f, 0.09f, 1.0f);
            device->bind_pipeline(pipe);
            device->bind_vertex_buffer(vbo);
            device->draw(rhi::PrimitiveType::Triangles, 3);
            window.swap_buffers();
            ++rendered;
            if (frames > 0 && rendered >= frames) break;
        }
        log(LogLevel::Info, "octa_minimal rendered %d frame(s) (core+platform+rhi only)", rendered);
    }
    device->destroy_buffer(vbo);
    device->destroy_pipeline(pipe);
    device->destroy_shader(vs);
    device->destroy_shader(fs);
    device->shutdown();
    window.destroy();
    log(LogLevel::Info, "octa_minimal finished OK");
    return ok ? 0 : 1;
}
