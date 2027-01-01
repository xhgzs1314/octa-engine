#include "app/engine.h"
#include "core/cfg_doc.h"
#include "core/config.h"
#include "core/input.h"
#include "editor/font.h"
#include "editor/ui.h"
#include "platform/filesystem.h"
#include "platform/paths.h"
#include "platform/window.h"
#include "resource/animated_mesh.h"
#include "resource/bsp_loader.h"
#include "resource/md2_loader.h"
#include "resource/obj_loader.h"
#include "resource/resource_registry.h"
#include "resource/vfs.h"
#include "rhi/gl/gl_device.h"
#include "rhi/rhi.h"
#include "scene/scene.h"
#include "scene/scene_manager.h"
#include "world/bih.h"
#include "world/character.h"
#include "world/ogz_loader.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

using namespace octa;

namespace {

int g_passed = 0;
int g_failed = 0;

void check(bool ok, const char *label)
{
    if (ok) {
        ++g_passed;
        std::printf("[engine-opt-test] PASS: %s\n", label);
    } else {
        ++g_failed;
        std::printf("[engine-opt-test] FAIL: %s\n", label);
    }
}

bool write_text(const std::string &path, const std::string &text)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.flush();
    return out.good();
}

bool write_bytes(const std::string &path, const std::vector<u8> &bytes)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    if (!bytes.empty()) {
        out.write(reinterpret_cast<const char *>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
    }
    out.flush();
    return out.good();
}

std::string base_name(const std::string &path)
{
    const std::size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

void put_u16(std::vector<u8> &d, std::size_t off, u16 v)
{
    if (off + 2 <= d.size()) std::memcpy(d.data() + off, &v, 2);
}

void put_u32(std::vector<u8> &d, std::size_t off, u32 v)
{
    if (off + 4 <= d.size()) std::memcpy(d.data() + off, &v, 4);
}

void put_f32(std::vector<u8> &d, std::size_t off, f32 v)
{
    if (off + 4 <= d.size()) std::memcpy(d.data() + off, &v, 4);
}

// 6 帧 MD2：idle_00..02（x 平移 0/10/20）与 walk_00..02（x 平移 30/40/50）
std::vector<u8> make_test_md2()
{
    const u32 num_xyz = 3;
    const u32 num_tris = 1;
    const u32 num_frames = 6;
    const u32 framesize = 40 + num_xyz * 4;
    const u32 ofs_skins = 68;
    const u32 ofs_st = ofs_skins + 64;
    const u32 ofs_tris = ofs_st + num_xyz * 4;
    const u32 ofs_frames = ofs_tris + num_tris * 12;
    const u32 ofs_end = ofs_frames + num_frames * framesize;
    std::vector<u8> d(ofs_end, 0);
    put_u32(d, 0, 0x32504449u);
    put_u32(d, 4, 8);
    put_u32(d, 8, 64);
    put_u32(d, 12, 64);
    put_u32(d, 16, framesize);
    put_u32(d, 20, 1);
    put_u32(d, 24, num_xyz);
    put_u32(d, 28, num_tris);
    put_u32(d, 32, num_frames);
    put_u32(d, 36, 0);
    put_u32(d, 40, 0);
    put_u32(d, 44, ofs_skins);
    put_u32(d, 48, ofs_st);
    put_u32(d, 52, ofs_tris);
    put_u32(d, 56, ofs_frames);
    put_u32(d, 60, 0);
    put_u32(d, 64, ofs_end);
    const char *skin = "skin.bmp";
    std::memcpy(d.data() + ofs_skins, skin, std::strlen(skin));
    const u16 st[3][2] = {{0, 0}, {63, 0}, {0, 63}};
    for (int i = 0; i < 3; ++i) {
        put_u16(d, ofs_st + i * 4, st[i][0]);
        put_u16(d, ofs_st + i * 4 + 2, st[i][1]);
    }
    const u16 tri[6] = {0, 1, 2, 0, 1, 2};
    for (int i = 0; i < 6; ++i) put_u16(d, ofs_tris + i * 2, tri[i]);
    const char *names[6] = {"idle_00", "idle_01", "idle_02",
                            "walk_00", "walk_01", "walk_02"};
    const f32 xs[6] = {0.0f, 10.0f, 20.0f, 30.0f, 40.0f, 50.0f};
    for (u32 f = 0; f < num_frames; ++f) {
        const std::size_t o = ofs_frames + f * framesize;
        put_f32(d, o, 1.0f);
        put_f32(d, o + 4, 1.0f);
        put_f32(d, o + 8, 1.0f);
        put_f32(d, o + 12, xs[f]);
        put_f32(d, o + 16, 0.0f);
        put_f32(d, o + 20, 0.0f);
        std::memcpy(d.data() + o + 24, names[f], std::strlen(names[f]));
        const u8 verts[3][4] = {{0, 0, 0, 0}, {10, 0, 0, 0}, {0, 10, 0, 0}};
        for (int v = 0; v < 3; ++v) {
            std::memcpy(d.data() + o + 40 + v * 4, verts[v], 4);
        }
    }
    return d;
}

void test_config()
{
    {
        ConfigRegistry cfg;
        check(cfg.register_dynamic("game.fov", "60"), "config: dynamic inference registers Int from '60'");
        check(cfg.type("game.fov") == VarType::Int, "config: inferred type is Int");
        const bool upgraded = cfg.register_dynamic("game.fov", VarType::Float, "60.0", 45.0, 100.0,
                                                   VarFlags::Dynamic | VarFlags::Persist);
        check(upgraded && cfg.type("game.fov") == VarType::Float &&
                  has_flag(cfg.flags("game.fov"), VarFlags::Persist),
              "config: typed dynamic registration upgrades inferred type and keeps value");
        f32 f = 0.0f;
        check(cfg.get_float("game.fov", f) && std::fabs(f - 60.0f) < 1e-4f,
              "config: upgraded value retained as float");
        check(cfg.set_float("game.fov", 75.5f) && cfg.get_float("game.fov", f) &&
                  std::fabs(f - 75.5f) < 1e-4f,
              "config: set_float works after typed upgrade");
        check(!cfg.set_float("game.fov", 200.0f), "config: typed dynamic range enforced");
        check(cfg.register_dynamic("game.team", VarType::Int, "0", 0.0, 1.0,
                                  VarFlags::Dynamic | VarFlags::Persist),
              "config: typed dynamic Int registration");
        i32 team = 0;
        check(cfg.set_int("game.team", 1) && cfg.get_int("game.team", team) && team == 1 &&
                  !cfg.set_int("game.team", 2),
              "config: typed dynamic Int works and range enforced");
    }
    {
        ConfigRegistry cfg;
        cfg.register_dynamic("game.fov", VarType::Float, "60.0", 45.0, 100.0,
                             VarFlags::Dynamic | VarFlags::Persist);
        cfg.register_dynamic("game.temp", VarType::Int, "3", 0.0, 10.0, VarFlags::Dynamic);
        cfg.set_float("game.fov", 72.5f);
        cfg.set_int("game.temp", 7);
        const std::string p1 = platform::temp_file_path("octa_opt_cfg", 1, ".cfg");
        check(cfg.write_cfg(p1.c_str()),
              "config: write_cfg persists dynamic Persist var");
        ConfigRegistry r1;
        r1.register_dynamic("game.fov", VarType::Float, "0.0", 0.0, 200.0, VarFlags::Dynamic | VarFlags::Persist);
        r1.register_dynamic("game.temp", VarType::Int, "0", 0.0, 20.0, VarFlags::Dynamic);
        f32 f = 0.0f;
        int ti = 0;
        check(r1.exec_cfg(p1.c_str()) && r1.get_float("game.fov", f) &&
                  std::fabs(f - 72.5f) < 1e-4f,
              "config: Persist dynamic round-trips via exec_cfg");
        check(r1.get_int("game.temp", ti) && ti == 0,
              "config: non-Persist dynamic omitted from default write_cfg");
        const std::string p2 = platform::temp_file_path("octa_opt_cfg", 2, ".cfg");
        check(cfg.write_cfg(p2.c_str(), true), "config: write_cfg include_dynamic=true succeeds");
        ConfigRegistry r2;
        r2.register_dynamic("game.fov", VarType::Float, "0.0", 0.0, 200.0, VarFlags::Dynamic | VarFlags::Persist);
        r2.register_dynamic("game.temp", VarType::Int, "0", 0.0, 20.0, VarFlags::Dynamic);
        check(r2.exec_cfg(p2.c_str()) && r2.get_int("game.temp", ti) && ti == 7,
              "config: include_dynamic writes non-Persist dynamic key");
        platform::remove_file(p1);
        platform::remove_file(p2);
    }
    {
        const std::string p = platform::temp_file_path("octa_opt_engcfg", 3, ".cfg");
        check(write_text(p, "cs16.fov 60\ncs16.team 1\n"), "config: write temp cfg for engine init");
        app::Engine engine;
        app::EngineDesc desc;
        desc.no_script = true;
        desc.cfg_path = p;
        const bool inited = engine.init(desc);
        check(inited, "config: Engine::init loads cfg with dynamic game keys");
        const bool ok = engine.config().register_dynamic("cs16.fov", VarType::Float, "60.0",
                                                         45.0, 100.0,
                                                         VarFlags::Dynamic | VarFlags::Persist);
        engine.config().register_dynamic("cs16.team", VarType::Int, "0", 0.0, 1.0,
                                         VarFlags::Dynamic | VarFlags::Persist);
        f32 fov = 0.0f;
        i32 team = 0;
        check(ok && engine.config().type("cs16.fov") == VarType::Float &&
                  engine.config().get_float("cs16.fov", fov) && std::fabs(fov - 60.0f) < 1e-4f,
              "config: game typed registration upgrades Engine::init cfg keys");
        check(engine.config().get_int("cs16.team", team) && team == 1,
              "config: cfg value preserved through Engine::init and upgrade");
        engine.shutdown();
        platform::remove_file(p);
    }
}

void test_pointer_lock_and_input(platform::Window &window)
{
    InputState in;
    in.begin_frame();
    in.on_mouse_delta(5.0f, -3.0f);
    check(std::fabs(in.mouse_delta_x() - 5.0f) < 1e-5f &&
              std::fabs(in.mouse_delta_y() + 3.0f) < 1e-5f,
          "input: on_mouse_delta accumulates relative motion");
    const bool locked = window.set_pointer_lock(true);
    check(locked && window.pointer_locked(), "platform: Win32 pointer lock engaged");
    check(window.set_pointer_lock(true) && window.pointer_locked(),
          "platform: pointer lock is idempotent");
    check(window.set_pointer_lock(false) && !window.pointer_locked(),
          "platform: pointer lock released");
}

void test_resource_and_md2(rhi::Device &device, const std::string &assets_dir)
{
    const std::string temp = platform::temp_dir();
    resource::Vfs vfs;
    check(vfs.add_dir(temp) && vfs.add_dir(assets_dir), "resource: mount temp + assets");
    std::string resolved;
    check(vfs.resolve("models/cube.obj", resolved) && resolved.find("cube.obj") != std::string::npos,
          "resource: Vfs::resolve locates path without reading");
    check(!vfs.resolve("models/not_exist_xyz.obj", resolved),
          "resource: Vfs::resolve rejects missing path");

    resource::ResourceRegistry reg(device, vfs);
    const resource::MeshResource *m1 = reg.get_or_load_mesh("cube", "models/cube.obj");
    const resource::MeshResource *m2 = reg.get_or_load_mesh("cube_alias", "models/cube.obj");
    check(m1 && m2 && m1 == m2 && m1->vbo != kInvalidHandle && m1->ibo != kInvalidHandle &&
              !m1->cpu.submeshes.empty(),
          "resource: same VFS path under new name aliases to same MeshResource");
    check(reg.mesh_count() == 1 && reg.find_mesh("cube_alias") == m1 &&
              reg.find_mesh("cube") == m1,
          "resource: alias resolves via find_mesh and does not duplicate entries");
    const auto vbo_before = m1->vbo;
    const resource::MeshResource *m3 = reg.get_or_load_mesh("cube", "models/cube.obj");
    check(m3 == m1 && m3->vbo == vbo_before && reg.reload_count() == 0,
          "resource: repeated get_or_load_mesh hits cache without reload");

    const std::vector<u8> md2 = make_test_md2();
    const std::string md2_disk = platform::temp_file_path("octa_opt", 5, ".md2");
    check(write_bytes(md2_disk, md2), "md2: write synthetic test MD2");
    const std::string md2_vpath = base_name(md2_disk);
    const resource::AnimatedMeshResource *anim = reg.get_or_load_animated_mesh("opt_md2", md2_vpath);
    bool clips_ok = anim && anim->data.frame_clips.size() == 2 &&
                    anim->data.frame_clips[0].name == "idle" &&
                    anim->data.frame_clips[0].start_frame == 0 &&
                    anim->data.frame_clips[0].frame_count == 3 &&
                    anim->data.frame_clips[1].name == "walk" &&
                    anim->data.frame_clips[1].start_frame == 3 &&
                    anim->data.frame_clips[1].frame_count == 3;
    check(clips_ok, "md2: frame names grouped into contiguous clips");
    check(reg.update_animated_mesh("opt_md2", "walk", 0.0f) &&
              std::fabs(reg.find_mesh("opt_md2")->cpu.bounds.lo.x - 30.0f) < 1e-3f,
          "md2: update_animated_mesh samples named clip");
    check(reg.update_animated_mesh("opt_md2", "idle", 2.0f) &&
              std::fabs(reg.find_mesh("opt_md2")->cpu.bounds.lo.x - 20.0f) < 1e-3f,
          "md2: clip frame sampling selects frame inside clip");
    check(!reg.update_animated_mesh("opt_md2", "missing_clip", 0.0f),
          "md2: unknown clip rejected");

    scene::Scene sc(reg);
    const scene::EntityId ent = sc.create_entity("anim_entity");
    auto *ac = sc.get_animation(ent);
    ac->mesh_name = "opt_md2";
    ac->clip = "walk";
    ac->speed = 1.0f;
    ac->loop = true;
    sc.update(0.0f);
    const bool t0 = std::fabs(reg.find_mesh("opt_md2")->cpu.bounds.lo.x - 30.0f) < 1e-3f;
    sc.update(0.2f);  // 0.2s * 10fps = 2 帧 -> walk_02
    const f32 x1 = reg.find_mesh("opt_md2")->cpu.bounds.lo.x;
    sc.update(0.2f);  // 0.4s mod 0.3s = 0.1s -> walk_01
    const f32 x2 = reg.find_mesh("opt_md2")->cpu.bounds.lo.x;
    check(t0 && std::fabs(x1 - 50.0f) < 1e-3f && std::fabs(x2 - 40.0f) < 1e-3f,
          "scene: AnimationComponent converts seconds to clip frames and wraps");

    platform::remove_file(md2_disk);
}

void test_md2_clips_cpu()
{
    const std::vector<u8> md2 = make_test_md2();
    u32 fc = 0, vc = 0, tc = 0;
    check(resource::md2_info(md2, fc, vc, tc) && fc == 6 && vc == 3 && tc == 1,
          "md2: synthetic info parsed");
    std::vector<resource::FrameClip> clips;
    check(resource::md2_clips(md2, clips) && clips.size() == 2 &&
              clips[0].name == "idle" && clips[0].start_frame == 0 && clips[0].frame_count == 3 &&
              clips[1].name == "walk" && clips[1].start_frame == 3 && clips[1].frame_count == 3,
          "md2: md2_clips returns idle/walk ranges");
    resource::MeshData mesh;
    check(resource::load_md2_clip(md2, clips[0], 0.5f, mesh) &&
              std::fabs(mesh.bounds.lo.x - 5.0f) < 1e-3f,
          "md2: load_md2_clip interpolates within clip at frame 0.5");
    check(resource::load_md2_clip(md2, clips[0], 2.5f, mesh) &&
              std::fabs(mesh.bounds.lo.x - 10.0f) < 1e-3f,
          "md2: clip wrapping stays inside clip range");
    check(resource::load_md2_clip(md2, clips[1], 0.0f, mesh) &&
              std::fabs(mesh.bounds.lo.x - 30.0f) < 1e-3f,
          "md2: walk clip starts at frame 30");
    resource::FrameClip bad{"bad", 0, 0};
    check(!resource::load_md2_clip(md2, bad, 0.0f, mesh),
          "md2: empty clip rejected");

    resource::AnimatedMeshData anim;
    const bool loaded = resource::load_animated_mesh(resource::AnimFormat::Md2, md2, anim);
    resource::MeshData out;
    check(loaded && anim.frame_clips.size() == 2 &&
              resource::sample_animated_mesh(anim, "", 0.0f, out) &&
              std::fabs(out.bounds.lo.x - 0.0f) < 1e-3f &&
              resource::sample_animated_mesh(anim, "walk", 1.0f, out) &&
              std::fabs(out.bounds.lo.x - 40.0f) < 1e-3f &&
              !resource::sample_animated_mesh(anim, "nope", 0.0f, out),
          "md2: sample_animated_mesh dispatches by clip name and rejects unknown");
    resource::MeshData full0, full1;
    check(resource::load_md2(md2, 0.0f, full0) && resource::load_md2(md2, 1.0f, full1) &&
              std::fabs(full0.bounds.lo.x - 0.0f) < 1e-3f &&
              std::fabs(full1.bounds.lo.x - 10.0f) < 1e-3f,
          "md2: legacy frame-number load_md2 unchanged");
}

void test_obj_loader()
{
    {
        const char *text =
            "v 0 0 0\nv 1 0 0\nv 1 0 1\nv 0 0 1\n"
            "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\n"
            "f -4/-4 -3/-3 -2/-2 -1/-1\n";
        std::vector<u8> bytes(text, text + std::strlen(text));
        resource::MeshData mesh;
        const bool ok = resource::load_obj(bytes, mesh);
        check(ok && mesh.vertices.size() == 4 && mesh.indices.size() == 6 &&
                  std::fabs(mesh.vertices[0].pos.x) < 1e-5f &&
                  std::fabs(mesh.bounds.hi.x - 1.0f) < 1e-5f &&
                  std::fabs(mesh.vertices[0].normal.y) > 0.99f,
              "obj: negative indices + missing vn generate normal and dedup vertices");
    }
    {
        const char *o1 = "v 1 2\n";
        std::vector<u8> b1(o1, o1 + std::strlen(o1));
        resource::MeshData mesh;
        check(!resource::load_obj(b1, mesh), "obj: malformed v rejected");
        const char *o2 = "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2\n";
        std::vector<u8> b2(o2, o2 + std::strlen(o2));
        check(!resource::load_obj(b2, mesh), "obj: face with <3 corners rejected");
        const char *o3 = "v 0 0 0\nf 1/2/3 1/2/3 1/2/3\n";
        std::vector<u8> b3(o3, o3 + std::strlen(o3));
        check(!resource::load_obj(b3, mesh), "obj: out-of-range corner index rejected");
    }
    {
        const int n = 280;
        std::string text;
        text.reserve(static_cast<std::size_t>(n) * n * 64);
        for (int z = 0; z <= n; ++z) {
            for (int x = 0; x <= n; ++x) {
                text += "v ";
                text += std::to_string(x);
                text += " 0 ";
                text += std::to_string(z);
                text += "\n";
            }
        }
        for (int z = 0; z <= n; ++z) {
            for (int x = 0; x <= n; ++x) {
                text += "vt ";
                text += std::to_string(x);
                text += " ";
                text += std::to_string(z);
                text += "\n";
            }
        }
        auto idx = [n](int x, int z) { return z * (n + 1) + x + 1; };
        for (int z = 0; z < n; ++z) {
            for (int x = 0; x < n; ++x) {
                const int a = idx(x, z), b = idx(x, z + 1);
                const int c = idx(x + 1, z + 1), d = idx(x + 1, z);
                text += "f " + std::to_string(a) + "/" + std::to_string(a) + " " +
                        std::to_string(b) + "/" + std::to_string(b) + " " +
                        std::to_string(c) + "/" + std::to_string(c) + " " +
                        std::to_string(d) + "/" + std::to_string(d) + "\n";
            }
        }
        std::vector<u8> bytes(text.begin(), text.end());
        resource::MeshData mesh;
        const auto t0 = std::chrono::steady_clock::now();
        const bool ok = resource::load_obj(bytes, mesh);
        const auto t1 = std::chrono::steady_clock::now();
        const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        const std::size_t expect_v = static_cast<std::size_t>(n + 1) * (n + 1);
        const std::size_t expect_i = static_cast<std::size_t>(n) * n * 6;
        std::printf("[engine-opt-test] bench: obj grid %dx%d (%zu bytes) loaded in %.2f ms "
                    "verts=%zu tris=%zu\n",
                    n, n, bytes.size(), ms, mesh.vertices.size(), mesh.indices.size() / 3);
        check(ok && mesh.vertices.size() == expect_v && mesh.indices.size() == expect_i &&
                  mesh.vertices[0].normal.y > 0.99f,
              "obj: large shared-index no-vn grid dedups vertices via normal cache");
    }
}

void add_tri(resource::MeshData &mesh, const vec3 &a, const vec3 &b, const vec3 &c)
{
    const u32 base = static_cast<u32>(mesh.vertices.size());
    for (const vec3 &p : {a, b, c}) {
        resource::ObjVertex v;
        v.pos = p;
        v.normal = {0.0f, 1.0f, 0.0f};
        mesh.vertices.push_back(v);
        mesh.bounds.expand(p);
    }
    mesh.indices.push_back(base);
    mesh.indices.push_back(base + 1);
    mesh.indices.push_back(base + 2);
}

void add_quad(resource::MeshData &mesh, const vec3 &a, const vec3 &b, const vec3 &c, const vec3 &d)
{
    add_tri(mesh, a, b, c);
    add_tri(mesh, a, c, d);
}

void test_collision()
{
    // 薄墙平面 x=2
    resource::MeshData wall;
    add_quad(wall, {2.0f, -2.0f, -3.0f}, {2.0f, 4.0f, -3.0f}, {2.0f, 4.0f, 3.0f},
             {2.0f, -2.0f, 3.0f});
    world::Bih wall_bih;
    check(wall_bih.build(wall.view()) && wall_bih.valid(), "bih: thin wall mesh built");
    world::SphereCastHit hit;
    const bool cast_ok = wall_bih.sphere_cast(wall.view(), {0.0f, 1.0f, 0.0f}, 0.32f,
                                              {1.0f, 0.0f, 0.0f}, 10.0f, world::BihCull::None, hit);
    check(cast_ok && std::fabs(hit.dist - 1.68f) < 0.02f && hit.normal.x < -0.95f &&
              std::fabs(hit.point.x - 2.0f) < 1e-3f,
          "bih: sphere_cast hits thin wall at radius offset");
    check(!wall_bih.sphere_cast(wall.view(), {0.0f, 1.0f, 0.0f}, 0.32f, {-1.0f, 0.0f, 0.0f},
                                1.0f, world::BihCull::None, hit),
          "bih: sphere_cast misses in opposite direction");
    check(wall_bih.sphere_cast(wall.view(), {1.9f, 1.0f, 0.0f}, 0.32f, {1.0f, 0.0f, 0.0f},
                               1.0f, world::BihCull::None, hit) &&
              hit.dist <= 1e-4f,
          "bih: sphere_cast reports overlap at dist 0");

    world::CharacterParams params;
    params.radius = 0.32f;
    params.height = 1.80f;
    params.step_height = 0.45f;
    params.skin = 0.02f;
    world::CharacterController wall_cc(wall_bih, wall.view());
    world::CharacterMoveResult res;
    check(wall_cc.move({0.0f, 0.9f, 0.0f}, {100.0f, 0.0f, 0.0f}, params, res) &&
              res.hit_wall && res.position.x < 1.72f && res.position.x > 1.5f,
          "character: high-speed move does not tunnel through thin wall");
    world::CharacterMoveResult res2;
    wall_cc.move(res.position, {100.0f, 0.0f, 0.0f}, params, res2);
    check(res2.position.x < 1.72f, "character: repeated high-speed push stays outside wall");

    // 地板 y=0 + 台阶高 0.2（x∈[1,3], z∈[-2,2]）
    resource::MeshData stairs;
    add_quad(stairs, {-5.0f, 0.0f, -5.0f}, {10.0f, 0.0f, -5.0f}, {10.0f, 0.0f, 5.0f},
             {-5.0f, 0.0f, 5.0f});
    add_quad(stairs, {1.0f, 0.2f, -2.0f}, {3.0f, 0.2f, -2.0f}, {3.0f, 0.2f, 2.0f},
             {1.0f, 0.2f, 2.0f});
    add_quad(stairs, {1.0f, 0.0f, -2.0f}, {1.0f, 0.2f, -2.0f}, {1.0f, 0.2f, 2.0f},
             {1.0f, 0.0f, 2.0f});
    world::Bih stair_bih;
    check(stair_bih.build(stairs.view()) && stair_bih.valid(), "bih: stair test mesh built");
    world::CharacterController stair_cc(stair_bih, stairs.view());
    vec3 feet{0.0f, 0.0f, 0.0f};
    bool saw_step = false;
    bool stayed_grounded = true;
    bool never_below = true;
    for (int i = 0; i < 25; ++i) {
        world::CharacterMoveResult sr;
        if (!stair_cc.move(feet, {0.1f, 0.0f, 0.0f}, params, sr)) break;
        feet = sr.position;
        saw_step = saw_step || sr.stepped;
        if (!sr.grounded) stayed_grounded = false;
        if (feet.y < -0.01f) never_below = false;
    }
    std::printf("[engine-opt-test] stairs: end feet=(%.3f,%.3f,%.3f) stepped=%d grounded=%d\n",
                feet.x, feet.y, feet.z, saw_step ? 1 : 0, stayed_grounded ? 1 : 0);
    check(saw_step && never_below && feet.x > 1.2f && feet.y > 0.17f && feet.y < 0.25f &&
              stayed_grounded,
          "character: stair step climb reaches top and stays grounded");
    world::SphereCastHit chit;
    check(stair_cc.capsule_cast({0.6f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 5.0f, params, chit) &&
              chit.dist > 0.0f && chit.dist < 0.3f,
          "character: capsule_cast detects riser ahead");
}

// 合成最小 GoldSrc BSP v30：1 个 16x16 地面面片（8x8 TESTTEX）+ 1 个 info_player_start
std::vector<u8> make_test_bsp()
{
    const char *entities =
        "{\n\"classname\" \"info_player_start\"\n\"origin\" \"16 32 48\"\n"
        "\"angle\" \"180\"\n}\n";
    const u32 tw = 8, th = 8;
    const u32 mip_px = tw * th;
    const u32 mip0 = 40;
    const u32 mip1 = mip0 + mip_px;
    const u32 mip2 = mip1 + mip_px / 4;
    const u32 mip3 = mip2 + mip_px / 16;
    const u32 mip_end = mip3 + mip_px / 64 + 768;
    const u32 tex_lump_size = 4 + 4 + mip_end;

    std::vector<u8> ent(reinterpret_cast<const u8 *>(entities),
                        reinterpret_cast<const u8 *>(entities) + std::strlen(entities));
    std::vector<u8> tex(tex_lump_size, 0);
    put_u32(tex, 0, 1);
    put_u32(tex, 4, 8);  // miptex[0] 相对 lump 起始
    const u32 mt = 8;
    std::memcpy(tex.data() + mt, "TESTTEX", 7);
    put_u32(tex, mt + 16, tw);
    put_u32(tex, mt + 20, th);
    put_u32(tex, mt + 24, mip0);
    put_u32(tex, mt + 28, mip1);
    put_u32(tex, mt + 32, mip2);
    put_u32(tex, mt + 36, mip3);
    for (u32 y = 0; y < th; ++y) {
        for (u32 x = 0; x < tw; ++x) {
            tex[mt + mip0 + y * tw + x] = static_cast<u8>((x + y) & 3);
        }
    }
    for (u32 i = 0; i < 256; ++i) {
        tex[mt + mip3 + mip_px / 64 + i * 3 + 0] = static_cast<u8>(i);
        tex[mt + mip3 + mip_px / 64 + i * 3 + 1] = static_cast<u8>(255 - i);
        tex[mt + mip3 + mip_px / 64 + i * 3 + 2] = 0;
    }

    const f32 quad[4][3] = {{0.0f, 0.0f, 0.0f}, {16.0f, 0.0f, 0.0f},
                            {16.0f, 16.0f, 0.0f}, {0.0f, 16.0f, 0.0f}};
    std::vector<u8> verts(4 * 12);
    for (int i = 0; i < 4; ++i) {
        put_f32(verts, i * 12 + 0, quad[i][0]);
        put_f32(verts, i * 12 + 4, quad[i][1]);
        put_f32(verts, i * 12 + 8, quad[i][2]);
    }
    std::vector<u8> planes(20, 0);
    put_f32(planes, 0, 0.0f);
    put_f32(planes, 4, 0.0f);
    put_f32(planes, 8, 1.0f);
    put_f32(planes, 12, 0.0f);
    put_u32(planes, 16, 2);
    std::vector<u8> tinfo(40, 0);
    put_f32(tinfo, 0, 1.0f);   // vecs[0] = {1,0,0,0}
    put_f32(tinfo, 12, 0.0f);
    put_f32(tinfo, 16, 0.0f);  // vecs[1] = {0,-1,0,16}
    put_f32(tinfo, 20, -1.0f);
    put_f32(tinfo, 24, 0.0f);
    put_f32(tinfo, 28, 16.0f);
    put_u32(tinfo, 32, 0);  // miptex
    put_u32(tinfo, 36, 0);  // flags
    std::vector<u8> face(20, 0);
    put_u16(face, 0, 0);       // plane
    put_u16(face, 2, 0);       // side
    put_u32(face, 4, 0);       // first edge
    put_u16(face, 8, 4);       // num edges
    put_u16(face, 10, 0);      // texinfo
    std::vector<u8> edges(4 * 4);
    const u16 ev[8] = {0, 1, 1, 2, 2, 3, 3, 0};
    for (int i = 0; i < 8; ++i) put_u16(edges, i * 2, ev[i]);
    std::vector<u8> sedges(4 * 4);
    const i32 se[4] = {0, 1, 2, 3};
    for (int i = 0; i < 4; ++i) put_u32(sedges, i * 4, static_cast<u32>(se[i]));

    struct Section {
        const std::vector<u8> *data;
        u32 lump;
    };
    const Section sections[] = {
        {&ent, 0},    {&tex, 2},     {&verts, 3},  {&planes, 1},
        {&tinfo, 6},  {&face, 7},    {&edges, 12}, {&sedges, 13},
    };
    const u32 header_size = 4 + 15 * 8;
    u32 total = header_size;
    for (const Section &s : sections) total += static_cast<u32>(s.data->size());
    std::vector<u8> d(total, 0);
    put_u32(d, 0, 30);
    u32 cur = header_size;
    for (const Section &s : sections) {
        put_u32(d, 4 + s.lump * 8, cur);
        put_u32(d, 4 + s.lump * 8 + 4, static_cast<u32>(s.data->size()));
        std::memcpy(d.data() + cur, s.data->data(), s.data->size());
        cur += static_cast<u32>(s.data->size());
    }
    return d;
}

void test_bsp_cpu()
{
    const std::vector<u8> bsp = make_test_bsp();
    resource::BspData out;
    std::string err;
    check(resource::load_bsp(bsp.data(), bsp.size(), out, err), "bsp: synthetic v30 parsed");

    check(out.entities.size() == 1 &&
              out.entities[0].classname == "info_player_start",
          "bsp: entity block parsed with classname");
    vec3 origin;
    f32 angle = 0.0f;
    check(out.entities[0].find_vec3("origin", origin) && origin.x == 16.0f &&
              origin.y == 32.0f && origin.z == 48.0f &&
              out.entities[0].find_float("angle", angle) && angle == 180.0f,
          "bsp: entity origin/angle values");
    check(out.entities[0].find("missing") == nullptr, "bsp: missing entity key returns null");

    check(out.textures.size() == 1 && out.textures[0].slot_name == "testtex" &&
              out.textures[0].embedded && out.textures[0].width == 8 &&
              out.textures[0].height == 8 && out.textures[0].pixels.valid(),
          "bsp: embedded miptex decoded with normalized slot name");
    // 自顶向下翻转后缓冲首像素 = 源最底行首列：索引 (0+7)&3=3 → 调色板 (3,252,0) alpha 255
    check(out.textures[0].pixels.data[0] == 3 && out.textures[0].pixels.data[1] == 252 &&
              out.textures[0].pixels.data[2] == 0 && out.textures[0].pixels.data[3] == 255,
          "bsp: miptex palette converted to RGBA bottom-up");

    check(out.geometry.vertices.size() == 4 && out.geometry.indices.size() == 6 &&
              out.geometry.submeshes.size() == 1 && !out.geometry.vslots.empty() &&
              out.geometry.vslots[0].name == "testtex",
          "bsp: face expanded to fan with per-texture slot");
    check(std::fabs(out.geometry.vertices[0].pos.x) < 1e-5f &&
              std::fabs(out.geometry.vertices[0].pos.y) < 1e-5f &&
              std::fabs(out.geometry.vertices[0].pos.z) < 1e-5f &&
              std::fabs(out.geometry.vertices[2].pos.x - 16.0f) < 1e-5f &&
              std::fabs(out.geometry.vertices[2].pos.y) < 1e-5f &&
              std::fabs(out.geometry.vertices[2].pos.z + 16.0f) < 1e-5f,
          "bsp: vertices converted to engine Y-up (x,z,-y)");
    check(std::fabs(out.geometry.vertices[0].uv.x) < 1e-5f &&
              std::fabs(out.geometry.vertices[0].uv.y - 2.0f) < 1e-5f &&
              std::fabs(out.geometry.vertices[2].uv.x - 2.0f) < 1e-5f &&
              std::fabs(out.geometry.vertices[2].uv.y) < 1e-5f,
          "bsp: texinfo UV divided by texture size");
    check(out.geometry.vertices[0].normal.y > 0.9f,
          "bsp: plane normal converted to engine up");
    {
        const auto &v = out.geometry.vertices;
        const vec3 e1 = v[1].pos - v[0].pos;
        const vec3 e2 = v[2].pos - v[0].pos;
        // 引擎空间平面法线为 +Y（BSP +Z 经 (x,z,-y) 变换），比较叉积 y 分量
        const f32 facing = e1.z * e2.x - e1.x * e2.z;
        check(facing > 0.0f, "bsp: fan winding faces plane normal (GL front, not culled)");
    }
    check(std::fabs(out.geometry.bounds.lo.x) < 1e-5f &&
              std::fabs(out.geometry.bounds.hi.x - 16.0f) < 1e-5f &&
              std::fabs(out.geometry.bounds.lo.z + 16.0f) < 1e-5f,
          "bsp: mesh bounds cover ground quad");

    resource::BspData bad;
    std::vector<u8> v29 = bsp;
    put_u32(v29, 0, 29);
    check(!resource::load_bsp(v29.data(), v29.size(), bad, err) &&
              err.find("version") != std::string::npos,
          "bsp: wrong version rejected with reason");
    check(!resource::load_bsp(bsp.data(), 40, bad, err), "bsp: truncated file rejected");
    std::vector<u8> bad_lump = bsp;
    put_u32(bad_lump, 4 + 3 * 8 + 4, 0xFFFFFFF0u);  // vertices lump 长度越界
    check(!resource::load_bsp(bad_lump.data(), bad_lump.size(), bad, err),
          "bsp: out-of-range lump length rejected");
}

void test_font_sizes()
{
    editor::UiFont font;
    editor::UiFontDesc d;
    d.em_height = 8.0f;
    check(font.init(d), "ui: font init for size test");
    check(font.pixel_size_for(1.0f) == 8u && font.pixel_size_for(2.5f) == 20u &&
              font.pixel_size_for(0.05f) == 8u && font.pixel_size_for(64.0f) == 128u,
          "ui: pixel_size_for maps scale to native raster size");
    const editor::UiGlyph *g16 = font.glyph('A', 16);
    const editor::UiGlyph *g32 = font.glyph('A', 32);
    check(g16 && g32 && g16->width < g32->width && g16->height < g32->height,
          "ui: glyph cache keyed by pixel size (per-size raster)");
    check(font.glyph('A', 16) == g16, "ui: same-size glyph lookup hits cache");
    f32 mu0 = 0, mv0 = 0, mu1 = 0, mv1 = 0;
    check(font.mask_uv(mu0, mv0, mu1, mv1) && mu1 > mu0 && mv1 > mv0,
          "ui: font atlas exposes corner mask cell");
    const f32 w1 = font.text_width("AB", 1.0f);
    const f32 w2 = font.text_width("AB", 2.0f);
    check(w1 > 0.0f && w2 > w1, "ui: text_width scales with raster size");

    editor::UiDrawList dl;
    dl.font = &font;
    dl.rounded_rect(10.0f, 10.0f, 60.0f, 24.0f, 8.0f, {1.0f, 1.0f, 1.0f, 1.0f});
    check(dl.quad_count == 9, "ui: rounded_rect emits 9 quads (center+edges+corners)");
    dl.clear();
    dl.rect_outline(0.0f, 0.0f, 40.0f, 20.0f, 2.0f, {1.0f, 1.0f, 1.0f, 1.0f});
    check(dl.quad_count == 4, "ui: rect_outline emits 4 edge quads");
    dl.clear();
    dl.rect(1.4f, 2.6f, 10.2f, 8.4f, {1.0f, 1.0f, 1.0f, 1.0f});
    check(dl.quad_count == 1, "ui: fractional rect stays single snapped quad");
    dl.clear();
    dl.rounded_rect(0.0f, 0.0f, 12.0f, 10.0f, 100.0f, {1.0f, 1.0f, 1.0f, 1.0f});
    check(dl.quad_count == 9, "ui: oversized radius clamped to rect half-extent");
    font.shutdown();
}

void test_bsp_registry(rhi::Device &device, const std::string &assets_dir)
{
    const std::string temp = platform::temp_dir();
    resource::Vfs vfs;
    const bool mounts = vfs.add_dir(temp) && vfs.add_dir(assets_dir);
    check(mounts, "bsp: registry test mounts temp + assets");
    if (!mounts) return;
    const std::string bsp_disk = platform::temp_file_path("octa_opt", 7, ".bsp");
    const bool wrote = write_bytes(bsp_disk, make_test_bsp());
    check(wrote, "bsp: write synthetic BSP to temp");
    if (!wrote) return;
    resource::ResourceRegistry reg(device, vfs);
    const resource::MeshResource *bm = reg.get_or_load_mesh("gen_map", base_name(bsp_disk));
    check(bm && bm->bsp && bm->bsp->entities.size() == 1 &&
              bm->bsp->entities[0].classname == "info_player_start" &&
              bm->bih.valid() && bm->cpu.indices.size() == 6 && bm->vbo != kInvalidHandle,
          "bsp: ResourceRegistry loads .bsp with entities, BIH and GPU buffers");
    if (bm && bm->bsp) {
        for (const resource::BspTexture &t : bm->bsp->textures) {
            if (t.embedded) {
                reg.register_texture_pixels(t.slot_name, t.pixels);
            }
        }
        const resource::TextureResource *bt = reg.find_texture("testtex");
        check(bt && bt->handle != kInvalidHandle && !bt->placeholder,
              "bsp: embedded texture registered by slot name");
    }
    resource::ImageData img;
    img.width = 4;
    img.height = 4;
    img.channels = 4;
    img.pitch = 16;
    img.data.assign(4 * 16, 0);
    img.data[0] = 255;
    img.data[5] = 255;
    img.data[10] = 255;
    check(reg.register_texture_pixels("prog_tex", img),
          "resource: register_texture_pixels uploads in-memory image");
    const resource::TextureResource *pt = reg.find_texture("prog_tex");
    check(pt && pt->handle != kInvalidHandle && !pt->placeholder &&
              pt->image.valid(),
          "resource: registered texture retrievable with handle");
    check(reg.register_texture_pixels("prog_tex", img),
          "resource: re-registering same name keeps existing texture");
    check(!reg.register_texture_pixels("bad_tex", resource::ImageData{}),
          "resource: invalid image rejected by register_texture_pixels");
    platform::remove_file(bsp_disk);
}

void test_engine_scenes(const std::string &assets_dir)
{
    app::Engine engine;
    app::EngineDesc desc;
    desc.no_script = true;
    desc.assets_dir = assets_dir;
    check(engine.init(desc), "engine: init for scene API test");
    engine.config().set_double("window.width", 160);
    engine.config().set_double("window.height", 120);
    const script::SceneConfig cfg = engine.read_scene_config();
    const bool g_ok = engine.init_graphics(cfg);
    check(g_ok, "engine: graphics init for scene API test");
    if (!g_ok) {
        engine.shutdown();
        return;
    }
    check(engine.scene_manager().active_name() == "main" &&
              !engine.scene_renders_items("main"),
          "engine: initial main keeps legacy render mode");
    scene::Scene *a = engine.create_scene("a");
    scene::Scene *b = engine.create_scene("b");
    check(a && b && engine.scene_manager().active_name() == "b" &&
              engine.scene_renders_items("a") && engine.scene_renders_items("b"),
          "engine: create_scene activates and defaults to entity rendering");
    check(engine.switch_scene("a") && engine.scene_manager().active_name() == "a",
          "engine: switch_scene selects active scene");
    check(engine.destroy_scene("b") && !engine.scene_manager().find_scene("b"),
          "engine: destroy_scene removes scene");
    scene::Scene *direct = engine.scene_manager().create_scene("direct");
    engine.scene_manager().set_active("direct");
    check(direct && engine.scene_renders_items("direct") && engine.scene_file_loaded(),
          "engine: SceneManager direct scene defaults to entity rendering");
    engine.shutdown();
}

void test_ogz_v32()
{
    const std::string path = "E:/Agrt-web/extract-2p5d/sauerbraten/packages/base/metl3.ogz";
    world::OgzMap map;
    const bool ok = world::load_ogz_file(path, map);
    check(ok && map.version == 32 && map.valid() && map.solid_cubes > 100 &&
              map.lightmaps.size() == 1 && map.entities.size() > 10,
          "ogz: v32 real map (metl3) decodes with v32 material/merged fix");
    if (ok) {
        resource::MeshData mesh;
        check(map.world.build_mesh(mesh) && mesh.valid() && !mesh.indices.empty(),
              "ogz: v32 real map builds renderable mesh");
        // complex.ogz 为 Z-up 源，加载后应旋转到引擎 Y-up；PLAYERSTART 高度落在 y
        world::OgzMap complex_map;
        const bool cok = world::load_ogz_file(
            "E:/Agrt-web/extract-2p5d/sauerbraten/packages/base/complex.ogz", complex_map);
        f32 miny = 1e9f, maxy = -1e9f;
        int starts = 0;
        for (const world::OgzEntity &e : complex_map.entities) {
            if (e.type != 3) continue;
            ++starts;
            miny = std::min(miny, e.position.y);
            maxy = std::max(maxy, e.position.y);
        }
        check(cok && starts >= 8 && miny > 300.0f && maxy < 700.0f,
              "ogz: Z-up->Y-up rotation maps PLAYERSTART heights to Y axis");
    }
}

}  // namespace

int main()
{
    test_config();
    test_ogz_v32();
    test_md2_clips_cpu();
    test_obj_loader();
    test_bsp_cpu();
    test_font_sizes();
    test_collision();

    const std::string assets_dir = platform::resolve_assets_dir("");
    platform::Window window;
    platform::WindowDesc wd;
    wd.title = "OctaEngine Opt Test";
    wd.width = 160;
    wd.height = 120;
    wd.resizable = false;
    wd.vsync = false;
    const bool win_ok = window.create(wd) && window.make_context_current();
    check(win_ok, "window: GL test window created");
    if (win_ok) {
        std::unique_ptr<rhi::Device> dev(rhi::create_gl_device());
        const bool dev_ok = dev && dev->init();
        check(dev_ok, "device: GL device created");
        if (dev_ok) {
            test_pointer_lock_and_input(window);
            test_resource_and_md2(*dev, assets_dir);
            test_bsp_registry(*dev, assets_dir);
            dev->shutdown();
        }
        window.destroy();
    }
    test_engine_scenes(assets_dir);

    std::printf("[engine-opt-test] RESULT: %d passed, %d failed\n", g_passed, g_failed);
    std::fflush(stdout);
    return g_failed == 0 ? 0 : 1;
}
