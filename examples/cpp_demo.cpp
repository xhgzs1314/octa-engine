// OctaEngine C++ 主 API 示例：完全不加载 qot / octa_bridge.dll / scene_module.dll
#include "app/engine.h"
#include "core/config.h"
#include "core/frame_clock.h"
#include "core/log.h"
#include "io/scene_format.h"
#include "platform/paths.h"
#include "resource/resource_registry.h"
#include "resource/vfs.h"
#include "scene/scene.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

using namespace octa;

namespace {

void print_usage()
{
    std::printf("usage: octa_cpp_demo [--frames N] [--scene PATH] [--cfg PATH] "
                "[--assets DIR] [--help]\n");
}

}  // namespace

int main(int argc, char **argv)
{
    i32 max_frames = 3;
    std::string scene_path, cfg_path, assets_dir;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            max_frames = static_cast<i32>(std::strtol(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--scene") == 0 && i + 1 < argc) {
            scene_path = argv[++i];
        } else if (std::strcmp(argv[i], "--cfg") == 0 && i + 1 < argc) {
            cfg_path = argv[++i];
        } else if (std::strcmp(argv[i], "--assets") == 0 && i + 1 < argc) {
            assets_dir = argv[++i];
        } else if (std::strcmp(argv[i], "--help") == 0) {
            print_usage();
            return 0;
        } else {
            log(LogLevel::Error, "unknown argument: %s", argv[i]);
            print_usage();
            return 2;
        }
    }

    log(LogLevel::Info, "octa_cpp_demo: pure C++17 engine API (no qot, no bridge DLL)");
    app::EngineDesc desc;
    desc.no_script = true;
    desc.cfg_path = cfg_path;
    desc.assets_dir = assets_dir;
    app::Engine engine;
    if (!engine.init(desc)) {
        log(LogLevel::Error, "C++ engine init failed");
        return 1;
    }
    if (engine.script_loaded()) {
        log(LogLevel::Error, "C++ demo unexpectedly loaded qot");
        return 1;
    }

    engine.config().set_string("window.title", "OctaEngine C++ Demo");
    const script::SceneConfig cfg = engine.read_scene_config();
    if (!engine.init_graphics(cfg)) {
        log(LogLevel::Error, "C++ graphics init failed");
        return 1;
    }

    const resource::MeshResource *mesh =
        engine.resources().get_or_load_mesh("cube", "models/cube.obj");
    const resource::TextureResource *tex =
        engine.resources().get_or_load_texture("checker", "textures/checker.png");
    if (!mesh || !tex || tex->placeholder) {
        log(LogLevel::Error, "C++ demo failed to load models/cube.obj + textures/checker.png");
        return 1;
    }
    resource::VSlot slot;
    slot.name = "mat_front";
    slot.texture = "textures/checker.png";
    slot.pipeline = "textured";
    slot.emissive = 1.2f;
    engine.resources().get_or_load_material("mat_front", slot);

    if (!scene_path.empty() && !engine.load_scene(scene_path)) {
        log(LogLevel::Error, "failed to load scene: %s", scene_path.c_str());
        return 1;
    }
    if (scene_path.empty()) {
        scene::EntityId e = engine.scene().create_entity("cpp_cube");
        auto *mr = engine.scene().get_mesh_renderer(e);
        mr->mesh_name = "cube";
        mr->slot_overrides[mesh->cpu.submeshes[0].vslot_name] = "mat_front";
        auto *cam = engine.scene().get_camera(e);
        cam->active = true;
        cam->fov_deg = cfg.camera_fov_deg;
        engine.scene_meta().name = "CppDemoScene";
    }

    FrameClock clock;
    i32 frames = 0;
    while (frames < max_frames) {
        if (!engine.window().pump_events()) break;
        if (engine.window().input().key_pressed(0x1B)) break;
        const FrameClock::State st = clock.tick();
        engine.resources().poll_changes();
        if (!engine.run_frame(static_cast<f32>(st.time_sec), nullptr,
                              engine.window().width(), engine.window().height())) {
            log(LogLevel::Error, "C++ frame failed");
            return 1;
        }
        engine.window().swap_buffers();
        ++frames;
    }
    log(LogLevel::Info,
        "octa_cpp_demo rendered %d frame(s): mesh=%zu verts, %zu submeshes; texture=%ux%u; "
        "entities=%u; scene='%s'; qot_loaded=%d",
        frames, mesh->cpu.vertices.size(), mesh->cpu.submeshes.size(),
        tex->image.width, tex->image.height, engine.scene().entity_count(),
        engine.scene_meta().name.c_str(), engine.script_loaded() ? 1 : 0);
    engine.shutdown();
    return 0;
}
