#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifdef near
#undef near
#endif
#ifdef far
#undef far
#endif

#include "app/engine.h"
#include "audio/audio.h"
#include "core/frame_clock.h"
#include "core/log.h"
#include "editor/ui.h"
#include "particle/particle.h"
#include "particle/particle_renderer.h"
#include "platform/paths.h"
#include "platform/window.h"
#include "resource/obj_loader.h"

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

using namespace octa;

namespace {

constexpr f32 kEyeHeight = 1.65f;
constexpr f32 kArenaX = 11.5f;
constexpr f32 kArenaZMin = -15.0f;
constexpr f32 kArenaZMax = 7.0f;
constexpr f32 kRoundSeconds = 60.0f;
constexpr f32 kFireInterval = 0.14f;
constexpr f32 kReloadSeconds = 0.70f;
constexpr int kMagSize = 12;
constexpr int kTargetCount = 8;

int g_width = 1280;
int g_height = 720;
int g_max_frames = 0;

enum class AppState : u8 { Menu, About, Range, Pause };

struct Record {
    int best_score = 0;
    int total_hits = 0;
    int total_shots = 0;
};

std::vector<std::string> g_cube_vslots;

void set_material(scene::MeshRendererComponent &mr, const char *material)
{
    for (const std::string &vslot : g_cube_vslots) {
        mr.slot_overrides[vslot] = material;
    }
}

bool save_ppm(const char *path, u32 w, u32 h, const u8 *rgba)
{
    FILE *fp = std::fopen(path, "wb");
    if (!fp) return false;
    std::fprintf(fp, "P6\n%u %u\n255\n", w, h);
    for (u32 y = 0; y < h; ++y) {
        const u8 *row = rgba + static_cast<std::size_t>(h - 1 - y) * w * 4;
        for (u32 x = 0; x < w; ++x) {
            const u8 *px = row + static_cast<std::size_t>(x) * 4;
            std::fwrite(px, 1, 3, fp);
        }
    }
    std::fclose(fp);
    return true;
}

void print_usage()
{
    std::printf("usage: octa_range.exe [--frames N] [--width W] [--height H] "
                "[--no-deferred] [--auto-fire] [--shot PATH] [--help]\n");
}

struct MouseLock {
    HWND hwnd = nullptr;
    bool locked = false;
    POINT last{};

    void init(void *native) { hwnd = static_cast<HWND>(native); }

    void acquire()
    {
        if (!hwnd || locked) return;
        SetForegroundWindow(hwnd);
        SetCapture(hwnd);
        ShowCursor(FALSE);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        POINT tl{0, 0}, br{rc.right, rc.bottom};
        ClientToScreen(hwnd, &tl);
        ClientToScreen(hwnd, &br);
        const RECT clip{tl.x, tl.y, br.x, br.y};
        ClipCursor(&clip);
        const POINT center{(tl.x + br.x) / 2, (tl.y + br.y) / 2};
        SetCursorPos(center.x, center.y);
        last = center;
        locked = true;
    }

    void release()
    {
        if (!locked) return;
        locked = false;
        ShowCursor(TRUE);
        ReleaseCapture();
        ClipCursor(nullptr);
    }

    void delta(int &dx, int &dy)
    {
        dx = 0;
        dy = 0;
        if (!locked || !hwnd) return;
        if (GetForegroundWindow() != hwnd) {
            release();
            return;
        }
        RECT rc{};
        GetClientRect(hwnd, &rc);
        POINT tl{0, 0}, br{rc.right, rc.bottom};
        ClientToScreen(hwnd, &tl);
        ClientToScreen(hwnd, &br);
        const RECT clip{tl.x, tl.y, br.x, br.y};
        ClipCursor(&clip);
        POINT cur{};
        GetCursorPos(&cur);
        dx = cur.x - last.x;
        dy = cur.y - last.y;
        const POINT center{(tl.x + br.x) / 2, (tl.y + br.y) / 2};
        SetCursorPos(center.x, center.y);
        last = center;
    }
};

enum class TargetKind : u8 { Normal, Gold, Hazard };
enum class TargetState : u8 { Hidden, Rising, Active, Hit, Sinking };

struct Target {
    scene::EntityId core = scene::kInvalidEntity;
    scene::EntityId frame = scene::kInvalidEntity;
    TargetKind kind = TargetKind::Normal;
    TargetState state = TargetState::Hidden;
    f32 state_timer = 0.0f;
    f32 lifetime = 0.0f;
    f32 base_x = 0.0f;
    f32 base_y = 0.0f;
    f32 base_z = 0.0f;
    f32 sway_amp = 0.0f;
    f32 sway_freq = 0.0f;
    f32 phase = 0.0f;
    f32 size = 0.9f;
    vec3 pos{};
};

struct GameAudio {
    audio::AudioEngine engine;
    audio::AudioBuffer shot;
    audio::AudioBuffer hit;
    audio::AudioBuffer gold;
    audio::AudioBuffer bad;
    audio::AudioBuffer reload;

    bool init()
    {
        if (engine.open() != audio::Status::Ok) return false;
        audio::Adsr snap{0.002, 0.06, 0.15, 0.05};
        shot = audio::synth_tone(audio::Waveform::Square, 190.0, 0.09, 44100, 2, snap);
        hit = audio::synth_tone(audio::Waveform::Sine, 880.0, 0.13, 44100, 2, snap);
        gold = audio::synth_tone(audio::Waveform::Triangle, 1320.0, 0.22, 44100, 2,
                                 audio::Adsr{0.002, 0.12, 0.25, 0.08});
        bad = audio::synth_tone(audio::Waveform::Saw, 110.0, 0.24, 44100, 2,
                                audio::Adsr{0.004, 0.14, 0.30, 0.08});
        reload = audio::synth_tone(audio::Waveform::Noise, 320.0, 0.10, 44100, 2, snap);
        return true;
    }

    void play(const audio::AudioBuffer &buf, f32 volume = 0.35f)
    {
        if (engine.is_open() && buf.frame_count() > 0) engine.play(buf, volume);
    }

    void shutdown() { engine.close(); }
};

struct Game {
    app::Engine engine;
    MouseLock mouse_lock;
    GameAudio game_audio;
    particle::ParticlePool particles{2048};
    particle::ParticleRenderer particle_renderer;
    editor::UiRenderer ui_renderer;
    editor::UiDrawList ui_draw;

    std::mt19937 rng{0xC0FFEEu};
    Target targets[kTargetCount];
    std::unordered_map<u32, int> entity_to_target;

    vec3 eye{0.0f, kEyeHeight, 6.0f};
    f32 yaw = 0.0f;
    f32 pitch = 0.0f;
    f32 vertical_vel = 0.0f;
    bool grounded = true;

    f32 time_left = kRoundSeconds;
    f32 elapsed = 0.0f;
    f32 fire_cooldown = 0.0f;
    f32 reload_timer = 0.0f;
    f32 combo_timer = 0.0f;
    f32 hitmarker_timer = 0.0f;
    f32 flash_timer = 0.0f;
    int ammo = kMagSize;
    int score = 0;
    int combo = 0;
    int best_combo = 0;
    int shots = 0;
    int hits = 0;
    bool started = false;
    bool finished = false;
    bool deferred_on = true;
    bool shadows_on = true;
    bool auto_fire = false;
    std::string shot_path;
    scene::EntityId weapon_entity = scene::kInvalidEntity;
    f32 recoil = 0.0f;
    f32 bob_time = 0.0f;
    AppState state = AppState::Menu;
    scene::Scene *menu_scene = nullptr;
    scene::Scene *range_scene = nullptr;
    scene::Scene *build_scene = nullptr;
    Record record;
    bool committed = true;
    bool quit_requested = false;
    f32 menu_time = 0.0f;

    std::uniform_real_distribution<f32> unit{0.0f, 1.0f};
    std::uniform_real_distribution<f32> signed_unit{-1.0f, 1.0f};

    f32 rand_range(f32 lo, f32 hi) { return lo + (hi - lo) * unit(rng); }

    vec3 forward() const
    {
        const f32 cp = std::cos(pitch);
        return {std::sin(yaw) * cp, std::sin(pitch), -std::cos(yaw) * cp};
    }

    vec3 right() const { return {std::cos(yaw), 0.0f, std::sin(yaw)}; }

    scene::Scene &build_target() { return build_scene ? *build_scene : *range_scene; }
    scene::Scene &range() { return *range_scene; }

    void add_box(const char *name, vec3 pos, vec3 scale, vec4 tint,
                 const char *material, bool emissive = false, f32 emissive_scale = 1.0f)
    {
        scene::Scene &s = build_target();
        scene::EntityId e = s.create_entity(name);
        auto *tr = s.get_transform(e);
        tr->position = pos;
        tr->scale = scale;
        auto *mr = s.get_mesh_renderer(e);
        mr->mesh_name = "cube";
        set_material(*mr, material);
        mr->tint = tint;
        mr->emissive = emissive;
        mr->emissive_scale = emissive_scale;
    }

    void add_point_light(const char *name, vec3 pos, vec3 color, f32 intensity, f32 radius)
    {
        scene::Scene &s = build_target();
        scene::EntityId e = s.create_entity(name);
        s.get_transform(e)->position = pos;
        auto *lt = s.get_light(e);
        lt->color = color;
        lt->intensity = intensity;
        lt->radius = radius;
    }

    void build_arena()
    {
        const char *floor_mat = "mat_range_floor";
        const char *wall_mat = "mat_range_wall";
        const char *solid = "mat_range_solid";
        const char *glow = "mat_range_glow";

        auto reg_tex = [&](const char *name, const char *tex, f32 emissive) {
            resource::VSlot s;
            s.name = name;
            s.texture = tex;
            s.pipeline = "textured";
            s.emissive = emissive;
            engine.resources().get_or_load_material(name, s);
        };
        reg_tex(floor_mat, "textures/floor_grid.png", 1.0f);
        reg_tex(wall_mat, "textures/wall_panel.png", 1.0f);
        reg_tex("mat_pistol", "textures/pistol.png", 1.0f);
        reg_tex("mat_target_cyan", "textures/target_cyan.png", 1.35f);
        reg_tex("mat_target_gold", "textures/target_gold.png", 1.35f);
        reg_tex("mat_target_red", "textures/target_red.png", 1.35f);

        resource::VSlot slot_solid;
        slot_solid.name = solid;
        slot_solid.pipeline = "solid";
        engine.resources().get_or_load_material(solid, slot_solid);

        resource::VSlot slot_glow;
        slot_glow.name = glow;
        slot_glow.pipeline = "solid";
        slot_glow.emissive = 3.2f;
        engine.resources().get_or_load_material(glow, slot_glow);

        resource::VSlot slot_target;
        slot_target.name = "mat_range_target";
        slot_target.pipeline = "solid";
        engine.resources().get_or_load_material("mat_range_target", slot_target);

        add_box("floor", {0.0f, -0.5f, -4.0f}, {25.0f, 1.0f, 25.0f},
                {0.85f, 0.90f, 1.0f, 1.0f}, floor_mat);
        add_box("wall_back", {0.0f, 4.0f, -16.5f}, {25.0f, 8.0f, 1.0f},
                {0.75f, 0.82f, 0.96f, 1.0f}, wall_mat);
        add_box("wall_front", {0.0f, 4.0f, 8.5f}, {25.0f, 8.0f, 1.0f},
                {0.75f, 0.82f, 0.96f, 1.0f}, wall_mat);
        add_box("wall_left", {-12.5f, 4.0f, -4.0f}, {1.0f, 8.0f, 25.0f},
                {0.78f, 0.85f, 0.98f, 1.0f}, wall_mat);
        add_box("wall_right", {12.5f, 4.0f, -4.0f}, {1.0f, 8.0f, 25.0f},
                {0.78f, 0.85f, 0.98f, 1.0f}, wall_mat);
        add_box("ceiling", {0.0f, 8.0f, -4.0f}, {25.0f, 0.5f, 25.0f},
                {0.55f, 0.62f, 0.74f, 1.0f}, wall_mat);

        // 实例化装饰：重复的立柱与地面靶位标线
        scene::EntityId pillars = range().create_entity("pillar_instances");
        auto *ig = range().get_instance_group(pillars);
        ig->mesh_name = "cube";
        const float px[4] = {-11.0f, -4.0f, 4.0f, 11.0f};
        for (int i = 0; i < 4; ++i) {
            for (int j = 0; j < 2; ++j) {
                const f32 z = j == 0 ? -14.8f : 6.8f;
                scene::Transform t;
                t.position = {px[i], 4.0f, z};
                t.scale = {0.45f, 8.0f, 0.45f};
                ig->transforms.push_back(t.matrix());
                ig->tints.push_back({0.40f, 0.48f, 0.62f, 1.0f});
                ig->emissives.push_back(1.0f);
            }
        }
        // MeshRendererComponent 只承载实例组材质覆盖，mesh_name 留空避免额外绘制一份
        auto *mr = range().get_mesh_renderer(pillars);
        set_material(*mr, solid);

        for (int i = 0; i < 4; ++i) {
            const f32 x = -9.0f + i * 6.0f;
            add_box("lightstrip_a", {x, 7.6f, -10.0f}, {2.4f, 0.10f, 0.28f},
                    {0.20f, 0.85f, 1.0f, 1.0f}, glow, true, 2.0f);
            add_box("lightstrip_b", {x, 7.6f, 0.0f}, {2.4f, 0.10f, 0.28f},
                    {1.0f, 0.58f, 0.22f, 1.0f}, glow, true, 2.0f);
        }
        add_box("back_stripe", {0.0f, 2.0f, -15.9f}, {20.0f, 0.12f, 0.12f},
                {0.18f, 0.80f, 0.95f, 1.0f}, glow, true, 1.8f);
        add_box("firing_line", {0.0f, 0.01f, 3.0f}, {22.0f, 0.02f, 0.10f},
                {0.95f, 0.62f, 0.20f, 1.0f}, glow, true, 1.5f);

        add_point_light("light_cyan", {-8.0f, 6.2f, -10.0f}, {0.45f, 1.55f, 2.10f}, 2.0f, 16.0f);
        add_point_light("light_amber", {8.0f, 6.2f, -10.0f}, {2.10f, 1.20f, 0.45f}, 2.0f, 16.0f);
        add_point_light("light_back", {0.0f, 3.5f, -13.5f}, {0.85f, 1.10f, 1.70f}, 1.4f, 14.0f);
        add_point_light("light_player", {0.0f, 6.5f, 3.0f}, {1.20f, 1.25f, 1.45f}, 1.2f, 14.0f);

        scene::EntityId cam = range().create_entity("player_camera");
        range().get_camera(cam)->active = true;
        range().get_camera(cam)->fov_deg = 75.0f;
        range().get_transform(cam)->position = eye;
    }

    void build_menu_scene()
    {
        menu_scene = engine.scene_manager().create_scene("menu");
        if (!menu_scene) return;
        build_scene = menu_scene;
        add_box("menu_floor", {0.0f, -0.5f, -4.0f}, {25.0f, 1.0f, 25.0f},
                {0.85f, 0.90f, 1.0f, 1.0f}, "mat_range_floor");
        add_box("menu_back", {0.0f, 4.0f, -12.5f}, {25.0f, 8.0f, 1.0f},
                {0.75f, 0.82f, 0.96f, 1.0f}, "mat_range_wall");
        add_box("menu_left", {-12.5f, 4.0f, -4.0f}, {1.0f, 8.0f, 25.0f},
                {0.78f, 0.85f, 0.98f, 1.0f}, "mat_range_wall");
        add_box("menu_right", {12.5f, 4.0f, -4.0f}, {1.0f, 8.0f, 25.0f},
                {0.78f, 0.85f, 0.98f, 1.0f}, "mat_range_wall");
        add_box("menu_stripe_a", {0.0f, 7.4f, -9.0f}, {20.0f, 0.12f, 0.25f},
                {0.20f, 0.85f, 1.0f, 1.0f}, "mat_range_glow", true, 2.0f);
        add_point_light("menu_light_cyan", {-7.0f, 5.5f, -7.0f}, {0.45f, 1.55f, 2.10f},
                        2.0f, 16.0f);
        add_point_light("menu_light_amber", {7.0f, 5.5f, -7.0f}, {2.10f, 1.20f, 0.45f},
                        2.0f, 16.0f);
        const float xs[4] = {-10.5f, -7.5f, 7.5f, 10.5f};
        for (int i = 0; i < 4; ++i) {
            scene::EntityId e = menu_scene->create_entity("menu_target");
            auto *tr = menu_scene->get_transform(e);
            tr->position = {xs[i], 3.0f + (i % 2) * 0.55f, -9.0f};
            tr->scale = {1.25f, 1.25f, 1.25f};
            auto *mr = menu_scene->get_mesh_renderer(e);
            mr->mesh_name = "target";
            mr->slot_overrides["target_face"] =
                i == 1 ? "mat_target_gold" : (i == 0 ? "mat_target_red" : "mat_target_cyan");
            mr->slot_overrides["target_rim"] = "mat_range_solid";
            mr->emissive = true;
            mr->emissive_scale = 1.9f;
        }
        build_scene = nullptr;
    }

    void build_targets()
    {
        for (int i = 0; i < kTargetCount; ++i) {
            Target &t = targets[i];
            t.core = range().create_entity("target_core");
            t.frame = range().create_entity("target_frame");
            range().set_parent(t.frame, t.core);

            auto *core_mr = range().get_mesh_renderer(t.core);
            core_mr->mesh_name = "target";
            core_mr->slot_overrides["target_face"] = "mat_target_cyan";
            core_mr->slot_overrides["target_rim"] = "mat_range_solid";
            core_mr->emissive = true;
            core_mr->emissive_scale = 2.0f;

            auto *frame_mr = range().get_mesh_renderer(t.frame);
            frame_mr->mesh_name = "cube";
            set_material(*frame_mr, "mat_range_solid");
            frame_mr->emissive = true;
            frame_mr->emissive_scale = 1.35f;

            entity_to_target[scene::entity_slot(t.core)] = i;
            entity_to_target[scene::entity_slot(t.frame)] = i;
            t.state = TargetState::Hidden;
            t.state_timer = rand_range(0.15f, 1.0f) + i * 0.08f;
            t.base_y = rand_range(1.6f, 4.6f);
            t.base_z = rand_range(-13.5f, -5.5f);
        }
    }

    void respawn_target(Target &t)
    {
        const f32 r = unit(rng);
        t.kind = r < 0.16f ? TargetKind::Hazard
                           : (r < 0.36f ? TargetKind::Gold : TargetKind::Normal);
        t.base_x = rand_range(-9.0f, 9.0f);
        t.base_y = rand_range(1.4f, 4.8f);
        t.base_z = rand_range(-13.8f, -5.0f);
        t.sway_amp = rand_range(0.35f, 1.8f);
        t.sway_freq = rand_range(0.8f, 2.1f);
        t.phase = rand_range(0.0f, 6.28318f);
        t.size = t.kind == TargetKind::Gold ? 0.72f
                                            : (t.kind == TargetKind::Hazard ? 0.95f : 1.05f);
        t.lifetime = t.kind == TargetKind::Gold ? rand_range(1.8f, 2.8f)
                                                : rand_range(2.6f, 4.2f);
        t.state = TargetState::Rising;
        t.state_timer = 0.0f;
        t.pos = {t.base_x, t.base_y - 1.4f, t.base_z};
        range().get_mesh_renderer(t.core)->mesh_name = "target";
        range().get_mesh_renderer(t.frame)->mesh_name = "cube";
        sync_target_visual(t, 0.2f, false);
    }

    void sync_target_visual(Target &t, f32 scale_mult, bool hit_flash)
    {
        auto *core_tr = range().get_transform(t.core);
        auto *frame_tr = range().get_transform(t.frame);
        auto *core_mr = range().get_mesh_renderer(t.core);
        auto *frame_mr = range().get_mesh_renderer(t.frame);

        const f32 s = std::max(0.001f, t.size * scale_mult);
        core_tr->position = t.pos;
        core_tr->scale = {s, s, s};
        frame_tr->position = {0.0f, 0.0f, -0.18f};
        frame_tr->scale = {1.22f / s, 1.22f / s, 0.22f / s};

        const char *face_mat = "mat_target_cyan";
        vec4 core_col{1.0f, 1.0f, 1.0f, 1.0f};
        vec4 frame_col{0.14f, 0.30f, 0.42f, 1.0f};
        f32 emissive = 1.9f;
        if (t.kind == TargetKind::Gold) {
            face_mat = "mat_target_gold";
            frame_col = {0.42f, 0.30f, 0.10f, 1.0f};
            emissive = 2.4f;
        } else if (t.kind == TargetKind::Hazard) {
            face_mat = "mat_target_red";
            frame_col = {0.42f, 0.12f, 0.12f, 1.0f};
            emissive = 1.8f;
        }
        if (hit_flash) {
            core_col = {1.6f, 1.6f, 1.6f, 1.0f};
            emissive = 5.0f;
        }
        core_mr->slot_overrides["target_face"] = face_mat;
        core_mr->tint = core_col;
        core_mr->emissive_scale = emissive;
        frame_mr->tint = frame_col;
    }

    void hide_target(Target &t)
    {
        t.state = TargetState::Hidden;
        t.state_timer = rand_range(0.25f, 0.95f);
        range().get_mesh_renderer(t.core)->mesh_name.clear();
        range().get_mesh_renderer(t.frame)->mesh_name.clear();
    }

    void update_targets(f32 dt)
    {
        for (Target &t : targets) {
            t.state_timer += dt;
            switch (t.state) {
            case TargetState::Hidden:
                if (t.state_timer >= 0.35f && !finished) respawn_target(t);
                break;
            case TargetState::Rising: {
                const f32 k = clampf(t.state_timer / 0.28f, 0.0f, 1.0f);
                const f32 ease = 1.0f - (1.0f - k) * (1.0f - k);
                t.pos = {t.base_x, t.base_y - 1.4f * (1.0f - ease), t.base_z};
                sync_target_visual(t, 0.2f + 0.8f * ease, false);
                if (k >= 1.0f) {
                    t.state = TargetState::Active;
                    t.state_timer = 0.0f;
                }
                break;
            }
            case TargetState::Active: {
                const f32 x = t.base_x + std::sin(t.state_timer * t.sway_freq + t.phase) * t.sway_amp;
                const f32 y = t.base_y + std::sin(t.state_timer * 2.3f + t.phase) * 0.22f;
                t.pos = {x, y, t.base_z};
                sync_target_visual(t, 1.0f, false);
                if (t.state_timer >= t.lifetime) {
                    t.state = TargetState::Sinking;
                    t.state_timer = 0.0f;
                    combo = 0;
                    combo_timer = 0.0f;
                }
                break;
            }
            case TargetState::Hit: {
                const f32 k = clampf(t.state_timer / 0.16f, 0.0f, 1.0f);
                sync_target_visual(t, 1.0f + 0.55f * k, true);
                if (k >= 1.0f) {
                    t.state = TargetState::Sinking;
                    t.state_timer = 0.0f;
                }
                break;
            }
            case TargetState::Sinking: {
                const f32 k = clampf(t.state_timer / 0.25f, 0.0f, 1.0f);
                t.pos = {t.pos.x, t.pos.y - 3.5f * dt, t.pos.z};
                sync_target_visual(t, 1.0f - k, false);
                if (k >= 1.0f) hide_target(t);
                break;
            }
            }
        }
    }

    void burst(vec3 pos, particle::Color4 color, int count, f32 speed)
    {
        for (int i = 0; i < count; ++i) {
            const vec3 dir = vec3{signed_unit(rng), signed_unit(rng), signed_unit(rng)}.normalized();
            particle::Particle p{};
            p.pos = pos;
            p.vel = dir * rand_range(speed * 0.35f, speed);
            p.age = 0.0f;
            p.life = rand_range(0.30f, 0.72f);
            p.size_start = rand_range(0.16f, 0.32f);
            p.size_end = 0.02f;
            p.color_start = color;
            p.color_end = {color.r, color.g, color.b, 0.0f};
            p.gravity_scale = 0.35f;
            p.drag = 1.6f;
            particles.spawn(p);
        }
    }

    void hit_burst(vec3 pos, particle::Color4 color)
    {
        burst(pos, color, 32, 6.5f);
        for (int i = 0; i < 16; ++i) {
            const f32 a = 2.0f * kPi * static_cast<f32>(i) / 16.0f;
            particle::Particle p{};
            p.pos = pos;
            p.vel = {std::cos(a) * 4.2f, std::sin(a) * 4.2f, rand_range(-0.5f, 1.5f)};
            p.age = 0.0f;
            p.life = 0.28f;
            p.size_start = 0.22f;
            p.size_end = 0.02f;
            p.color_start = {1.0f, 1.0f, 1.0f, 1.0f};
            p.color_end = {color.r, color.g, color.b, 0.0f};
            p.gravity_scale = 0.1f;
            p.drag = 3.0f;
            particles.spawn(p);
        }
    }

    void muzzle_flash(vec3 origin, vec3 fwd, vec3 rgt, vec3 up)
    {
        for (int i = 0; i < 12; ++i) {
            const vec3 dir = (fwd + rgt * rand_range(-0.24f, 0.24f) +
                              up * rand_range(-0.24f, 0.24f)).normalized();
            particle::Particle p{};
            p.pos = origin;
            p.vel = dir * rand_range(4.0f, 10.0f);
            p.age = 0.0f;
            p.life = rand_range(0.06f, 0.16f);
            p.size_start = rand_range(0.10f, 0.22f);
            p.size_end = 0.01f;
            p.color_start = i < 6 ? particle::Color4{1.0f, 0.96f, 0.72f, 1.0f}
                                  : particle::Color4{1.0f, 0.55f, 0.14f, 1.0f};
            p.color_end = {1.0f, 0.20f, 0.02f, 0.0f};
            p.gravity_scale = 0.05f;
            p.drag = 4.0f;
            particles.spawn(p);
        }
        for (int i = 0; i < 3; ++i) {
            particle::Particle p{};
            p.pos = origin + fwd * (0.025f * i);
            p.vel = fwd * 1.5f;
            p.age = 0.0f;
            p.life = 0.055f;
            p.size_start = 0.18f - 0.035f * i;
            p.size_end = 0.05f;
            p.color_start = {1.0f, 0.92f, 0.60f, 1.0f};
            p.color_end = {1.0f, 0.40f, 0.08f, 0.0f};
            p.gravity_scale = 0.0f;
            p.drag = 2.0f;
            particles.spawn(p);
        }
    }

    void update_weapon(f32 dt)
    {
        if (!range().valid(weapon_entity)) return;
        constexpr f32 kRadToDeg = 57.2957795f;
        const vec3 fwd = forward();
        const vec3 rgt = right();
        const vec3 up = rgt.cross(fwd);
        const InputState &input = engine.window().input();
        const f32 moving = (input.key_down(0x57) || input.key_down(0x53) ||
                            input.key_down(0x44) || input.key_down(0x41)) ? 1.0f : 0.0f;
        bob_time += dt;
        const f32 bob_x = std::sin(bob_time * 9.0f) * 0.008f * moving;
        const f32 bob_y = std::fabs(std::cos(bob_time * 9.0f)) * 0.010f * moving +
                          std::sin(bob_time * 1.8f) * 0.003f;
        recoil = std::max(0.0f, recoil - dt * 6.5f);
        const f32 reload_k = reload_timer > 0.0f
            ? std::sin(clampf(1.0f - reload_timer / kReloadSeconds, 0.0f, 1.0f) * kPi) : 0.0f;
        const vec3 pos = eye + rgt * (0.22f + bob_x) +
                         up * (-0.14f + bob_y - recoil * 0.015f - reload_k * 0.09f) +
                         fwd * (0.38f - recoil * 0.055f);
        auto *tr = range().get_transform(weapon_entity);
        tr->position = pos;
        tr->scale = {0.78f, 0.78f, 0.78f};
        tr->rotation_deg = {pitch * kRadToDeg + recoil * 7.0f - reload_k * 22.0f,
                            -yaw * kRadToDeg,
                            bob_x * 60.0f + recoil * 2.5f - reload_k * 32.0f};
    }

    void fire()
    {
        if (reload_timer > 0.0f || fire_cooldown > 0.0f || ammo <= 0 || finished) return;
        --ammo;
        ++shots;
        fire_cooldown = kFireInterval;
        recoil = 1.0f;
        const vec3 fwd = forward();
        const vec3 rgt = right();
        const vec3 up = rgt.cross(fwd);
        muzzle_flash(eye + fwd * 0.48f + rgt * 0.22f + up * (-0.12f), fwd, rgt, up);
        game_audio.play(game_audio.shot, 0.28f);
        if (ammo == 0) {
            reload_timer = kReloadSeconds;
            game_audio.play(game_audio.reload, 0.18f);
        }

        const Ray ray{eye, fwd};
        scene::RaycastResult hit{};
        const bool ray_hit = range().raycast(ray, 80.0f, hit);
        if (!ray_hit || hit.entity == weapon_entity) return;

        const auto it = entity_to_target.find(scene::entity_slot(hit.entity));
        if (it == entity_to_target.end()) {
            burst(hit.point, {0.65f, 0.80f, 1.0f, 0.85f}, 5, 2.2f);
            return;
        }
        Target &t = targets[it->second];
        if (t.state != TargetState::Active) return;

        ++hits;
        hitmarker_timer = 0.20f;
        t.state = TargetState::Hit;
        t.state_timer = 0.0f;

        if (t.kind == TargetKind::Hazard) {
            score -= 15;
            combo = 0;
            combo_timer = 0.0f;
            flash_timer = 0.25f;
            game_audio.play(game_audio.bad, 0.40f);
            hit_burst(t.pos, {1.0f, 0.18f, 0.18f, 1.0f});
        } else {
            ++combo;
            if (combo > best_combo) best_combo = combo;
            combo_timer = 3.0f;
            const int mult = 1 + combo / 4;
            score += (t.kind == TargetKind::Gold ? 25 : 10) * mult;
            if (t.kind == TargetKind::Gold) {
                game_audio.play(game_audio.gold, 0.32f);
                hit_burst(t.pos, {1.0f, 0.82f, 0.22f, 1.0f});
            } else {
                game_audio.play(game_audio.hit, 0.30f);
                hit_burst(t.pos, {0.22f, 0.92f, 1.0f, 1.0f});
            }
        }
    }

    void update_player(f32 dt)
    {
        const InputState &input = engine.window().input();
        int dx = 0, dy = 0;
        mouse_lock.delta(dx, dy);
        yaw += static_cast<f32>(dx) * 0.0022f;
        pitch = clampf(pitch - static_cast<f32>(dy) * 0.0022f, -1.25f, 1.25f);

        const vec3 fwd = forward();
        const vec3 rgt = right();
        vec3 move{};
        if (input.key_down(0x57)) move = move + vec3{fwd.x, 0.0f, fwd.z};
        if (input.key_down(0x53)) move = move - vec3{fwd.x, 0.0f, fwd.z};
        if (input.key_down(0x44)) move = move + rgt;
        if (input.key_down(0x41)) move = move - rgt;
        const f32 len = move.length();
        if (len > 0.0f) {
            const f32 speed = input.key_down(0x10) ? 8.5f : 5.5f;
            move = move * (speed / len);
            eye.x = clampf(eye.x + move.x * dt, -kArenaX, kArenaX);
            eye.z = clampf(eye.z + move.z * dt, kArenaZMin, kArenaZMax);
        }
        if (input.key_pressed(0x20) && grounded) {
            vertical_vel = 5.2f;
            grounded = false;
        }
        if (!grounded) {
            vertical_vel -= 15.0f * dt;
            eye.y += vertical_vel * dt;
            if (eye.y <= kEyeHeight) {
                eye.y = kEyeHeight;
                vertical_vel = 0.0f;
                grounded = true;
            }
        }
    }

    void set_camera()
    {
        const vec3 fwd = forward();
        for (scene::EntityId id : range().entities()) {
            const auto *cam = range().get_camera(id);
            if (cam && cam->active) {
                range().get_transform(id)->position = eye;
                break;
            }
        }
        engine.config().set_double("camera.target.x", eye.x + fwd.x);
        engine.config().set_double("camera.target.y", eye.y + fwd.y);
        engine.config().set_double("camera.target.z", eye.z + fwd.z);
    }

    void reset_game()
    {
        time_left = kRoundSeconds;
        score = 0;
        combo = 0;
        best_combo = 0;
        shots = 0;
        hits = 0;
        ammo = kMagSize;
        reload_timer = 0.0f;
        fire_cooldown = 0.0f;
        combo_timer = 0.0f;
        finished = false;
        started = true;
        committed = false;
        eye = {0.0f, kEyeHeight, 6.0f};
        yaw = 0.0f;
        pitch = 0.0f;
        vertical_vel = 0.0f;
        grounded = true;
        particles.clear();
        for (Target &t : targets) hide_target(t);
    }

    void hud_text(f32 x, f32 y, f32 scale, editor::UiColor col, const char *fmt, ...)
    {
        char buf[160];
        va_list ap;
        va_start(ap, fmt);
        std::vsnprintf(buf, sizeof(buf), fmt, ap);
        va_end(ap);
        ui_draw.text(x, y, buf, col, scale);
    }

    void build_hud()
    {
        const f32 w = static_cast<f32>(g_width);
        const f32 h = static_cast<f32>(g_height);
        const editor::UiColor white{0.94f, 0.97f, 1.0f, 1.0f};
        const editor::UiColor cyan{0.28f, 0.88f, 1.0f, 1.0f};
        const editor::UiColor amber{1.0f, 0.74f, 0.25f, 1.0f};
        const editor::UiColor red{1.0f, 0.30f, 0.30f, 1.0f};
        const editor::UiColor dim{0.55f, 0.66f, 0.78f, 1.0f};

        ui_draw.clear();
        ui_draw.rect(0.0f, 0.0f, w, 52.0f, {0.02f, 0.04f, 0.08f, 0.62f});
        ui_draw.rect(0.0f, h - 62.0f, w, 62.0f, {0.02f, 0.04f, 0.08f, 0.62f});
        ui_draw.rect(0.0f, 51.0f, w, 1.0f, {0.20f, 0.55f, 0.72f, 0.55f});
        ui_draw.rect(0.0f, h - 62.0f, w, 1.0f, {0.20f, 0.55f, 0.72f, 0.55f});

        hud_text(20.0f, 17.0f, 2.0f, time_left < 10.0f ? red : white,
                 "TIME %02d", static_cast<int>(std::ceil(time_left)));
        hud_text(w * 0.5f - 60.0f, 17.0f, 2.0f, cyan, "SCORE %05d", score);
        hud_text(w - 170.0f, 17.0f, 2.0f, combo >= 4 ? amber : white,
                 "COMBO X%d", 1 + combo / 4);

        const f32 acc = shots > 0 ? 100.0f * static_cast<f32>(hits) / static_cast<f32>(shots) : 0.0f;
        hud_text(20.0f, h - 42.0f, 1.5f, dim, "HITS %d/%d  %.0f%%  BEST X%d",
                 hits, shots, acc, 1 + best_combo / 4);
        hud_text(w - 250.0f, h - 42.0f, 1.5f,
                 reload_timer > 0.0f ? red : white,
                 reload_timer > 0.0f ? "RELOADING..." : "AMMO %02d/%02d", ammo, kMagSize);
        for (int i = 0; i < kMagSize; ++i) {
            const bool loaded = i < ammo;
            ui_draw.rect(w - 250.0f + i * 18.0f, h - 22.0f, 13.0f, 7.0f,
                         loaded ? amber : editor::UiColor{0.18f, 0.22f, 0.28f, 0.9f});
        }

        hud_text(20.0f, 60.0f, 1.0f, dim,
                 "WASD MOVE  SHIFT RUN  SPACE JUMP  LMB FIRE  R RELOAD  F1 DEFERRED  F2 SHADOWS  ESC EXIT");
        hud_text(w - 190.0f, 60.0f, 1.0f, dim,
                 "GPU %.2fMS  %s", engine.last_gpu_frame_ms(),
                 deferred_on ? "DEFERRED" : "FORWARD ");

        // 准星 + 命中十字
        const f32 cx = w * 0.5f;
        const f32 cy = h * 0.5f;
        const editor::UiColor cross{0.85f, 0.95f, 1.0f, 0.85f};
        ui_draw.rect(cx - 12.0f, cy - 1.0f, 7.0f, 2.0f, cross);
        ui_draw.rect(cx + 5.0f, cy - 1.0f, 7.0f, 2.0f, cross);
        ui_draw.rect(cx - 1.0f, cy - 12.0f, 2.0f, 7.0f, cross);
        ui_draw.rect(cx - 1.0f, cy + 5.0f, 2.0f, 7.0f, cross);
        if (hitmarker_timer > 0.0f) {
            const editor::UiColor hm = flash_timer > 0.0f ? red : amber;
            ui_draw.rect(cx - 22.0f, cy - 2.0f, 10.0f, 4.0f, hm);
            ui_draw.rect(cx + 12.0f, cy - 2.0f, 10.0f, 4.0f, hm);
            ui_draw.rect(cx - 2.0f, cy - 22.0f, 4.0f, 10.0f, hm);
            ui_draw.rect(cx - 2.0f, cy + 12.0f, 4.0f, 10.0f, hm);
        }

        if (finished) {
            commit_record();
            ui_draw.rect(0.0f, 0.0f, w, h, {0.01f, 0.02f, 0.05f, 0.72f});
            ui_draw.panel({cx - 230.0f, cy - 100.0f, 460.0f, 200.0f},
                          {0.03f, 0.06f, 0.12f, 0.94f}, {0.95f, 0.68f, 0.24f, 0.95f}, 2.0f);
            hud_text(cx - 105.0f, cy - 76.0f, 4.0f, amber, "TIME UP");
            hud_text(cx - 140.0f, cy - 20.0f, 2.0f, white, "FINAL SCORE %05d", score);
            hud_text(cx - 140.0f, cy + 12.0f, 1.5f, dim, "ACCURACY %.0f%%  BEST COMBO X%d",
                     acc, 1 + best_combo / 4);
            hud_text(cx - 165.0f, cy + 48.0f, 1.5f, cyan, "R RESTART  ESC MENU");
        }
    }

    std::string record_path() const
    {
        return platform::join_path(platform::executable_dir(), "octa_range.record");
    }

    void load_record()
    {
        FILE *fp = std::fopen(record_path().c_str(), "r");
        if (!fp) return;
        int best = 0, h = 0, s = 0;
        if (std::fscanf(fp, "%d %d %d", &best, &h, &s) == 3 && best >= 0 && h >= 0 && s >= 0) {
            record.best_score = best;
            record.total_hits = h;
            record.total_shots = s;
        }
        std::fclose(fp);
    }

    void save_record()
    {
        FILE *fp = std::fopen(record_path().c_str(), "w");
        if (!fp) return;
        std::fprintf(fp, "%d %d %d\n", record.best_score, record.total_hits, record.total_shots);
        std::fclose(fp);
    }

    void commit_record()
    {
        if (committed) return;
        committed = true;
        if (score > record.best_score) record.best_score = score;
        record.total_hits += hits;
        record.total_shots += shots;
        save_record();
    }

    void enter_menu()
    {
        commit_record();
        mouse_lock.release();
        state = AppState::Menu;
        engine.scene_manager().set_active("menu");
    }

    void enter_range(bool lock_mouse)
    {
        engine.scene_manager().set_active("main");
        reset_game();
        state = AppState::Range;
        if (lock_mouse) mouse_lock.acquire();
    }

    void pause_game()
    {
        mouse_lock.release();
        state = AppState::Pause;
    }

    void resume_game()
    {
        state = AppState::Range;
        mouse_lock.acquire();
    }

    void update_menu_camera(f32 dt)
    {
        menu_time += dt;
        engine.config().set_double("camera.eye.x", std::sin(menu_time * 0.35f) * 2.2);
        engine.config().set_double("camera.eye.y", 2.6);
        engine.config().set_double("camera.eye.z", 4.2);
        engine.config().set_double("camera.target.x", 0.0);
        engine.config().set_double("camera.target.y", 2.9);
        engine.config().set_double("camera.target.z", -9.0);
    }

    bool ui_button(const InputState &input, f32 x, f32 y, f32 w, f32 h,
                   const char *label, bool accent)
    {
        const bool hover = input.mouse_x() >= x && input.mouse_x() <= x + w &&
                           input.mouse_y() >= y && input.mouse_y() <= y + h;
        const editor::UiColor fill = hover
            ? (accent ? editor::UiColor{0.98f, 0.72f, 0.22f, 0.95f}
                      : editor::UiColor{0.16f, 0.50f, 0.68f, 0.95f})
            : editor::UiColor{0.05f, 0.10f, 0.18f, 0.90f};
        const editor::UiColor border = hover
            ? editor::UiColor{1.0f, 0.95f, 0.80f, 1.0f}
            : editor::UiColor{0.24f, 0.62f, 0.80f, 0.90f};
        ui_draw.panel({x, y, w, h}, fill, border, 2.0f);
        const editor::UiColor txt = hover
            ? editor::UiColor{0.04f, 0.07f, 0.12f, 1.0f}
            : editor::UiColor{0.90f, 0.96f, 1.0f, 1.0f};
        ui_draw.text(x + 18.0f, y + (h - 21.0f) * 0.5f, label, txt, 3.0f);
        return hover && input.mouse_pressed(0);
    }

    void build_menu_ui(const InputState &input)
    {
        const f32 w = static_cast<f32>(g_width);
        const f32 h = static_cast<f32>(g_height);
        const f32 cx = w * 0.5f;
        const editor::UiColor cyan{0.28f, 0.88f, 1.0f, 1.0f};
        const editor::UiColor amber{1.0f, 0.74f, 0.25f, 1.0f};
        const editor::UiColor white{0.94f, 0.97f, 1.0f, 1.0f};
        const editor::UiColor dim{0.58f, 0.70f, 0.82f, 1.0f};

        ui_draw.clear();
        ui_draw.rect(0.0f, 0.0f, w, h, {0.01f, 0.03f, 0.07f, 0.55f});
        ui_draw.text(cx - 155.0f, 42.0f, "OCTA RANGE", cyan, 5.0f);
        ui_draw.text(cx - 115.0f, 84.0f, "3D TARGET PRACTICE", dim, 2.0f);

        const f32 acc = record.total_shots > 0
            ? 100.0f * static_cast<f32>(record.total_hits) /
              static_cast<f32>(record.total_shots) : 0.0f;
        ui_draw.panel({cx - 210.0f, 122.0f, 420.0f, 76.0f},
                      {0.02f, 0.06f, 0.12f, 0.88f}, {0.25f, 0.62f, 0.80f, 0.9f}, 2.0f);
        hud_text(cx - 185.0f, 138.0f, 2.0f, amber, "BEST SCORE %05d", record.best_score);
        hud_text(cx - 185.0f, 168.0f, 1.5f, white,
                 "ACCURACY %.0f%%  (%d/%d)", acc, record.total_hits, record.total_shots);

        const f32 bw = 300.0f;
        const f32 bh = 52.0f;
        const f32 bx = cx - bw * 0.5f;
        if (ui_button(input, bx, 224.0f, bw, bh, "START PRACTICE", true)) enter_range(true);
        if (ui_button(input, bx, 290.0f, bw, bh, "ABOUT", false)) state = AppState::About;
        if (ui_button(input, bx, 356.0f, bw, bh, "QUIT GAME", false)) quit_requested = true;
        ui_draw.text(cx - 165.0f, h - 34.0f, "ESC PAUSES IN RANGE", dim, 1.5f);
    }

    void build_about_ui(const InputState &input)
    {
        const f32 w = static_cast<f32>(g_width);
        const f32 h = static_cast<f32>(g_height);
        const f32 cx = w * 0.5f;
        const editor::UiColor cyan{0.28f, 0.88f, 1.0f, 1.0f};
        const editor::UiColor white{0.94f, 0.97f, 1.0f, 1.0f};
        const editor::UiColor dim{0.58f, 0.70f, 0.82f, 1.0f};

        ui_draw.clear();
        ui_draw.rect(0.0f, 0.0f, w, h, {0.01f, 0.03f, 0.07f, 0.72f});
        ui_draw.panel({cx - 300.0f, 60.0f, 600.0f, 400.0f},
                      {0.02f, 0.06f, 0.12f, 0.94f}, {0.25f, 0.62f, 0.80f, 0.95f}, 2.0f);
        ui_draw.text(cx - 75.0f, 84.0f, "ABOUT", cyan, 4.0f);
        ui_draw.text(cx - 255.0f, 146.0f, "BUILT WITH OCTAENGINE C++17 / OPENGL 3.3 CORE",
                     white, 1.3f);
        ui_draw.text(cx - 255.0f, 172.0f, "DEFERRED RENDERING / SHADOWS / POINT LIGHTS",
                     dim, 1.3f);
        ui_draw.text(cx - 255.0f, 198.0f, "BIH RAYCAST / PARTICLES / SYNTH AUDIO / 2D UI",
                     dim, 1.3f);
        ui_draw.text(cx - 255.0f, 224.0f, "MARK23 PISTOL CC0 (GITEE) + PROCEDURAL TARGETS",
                     dim, 1.3f);
        ui_draw.text(cx - 255.0f, 266.0f, "WASD MOVE  SHIFT RUN  SPACE JUMP", white, 1.3f);
        ui_draw.text(cx - 255.0f, 290.0f, "LMB FIRE  R RELOAD  F1 DEFERRED  F2 SHADOWS",
                     white, 1.3f);
        ui_draw.text(cx - 255.0f, 314.0f, "ESC PAUSE / RESUME", white, 1.3f);
        ui_draw.text(cx - 255.0f, 340.0f, "CYAN +10   GOLD +25   AVOID RED -15",
                     cyan, 1.3f);
        if (ui_button(input, cx - 140.0f, 380.0f, 280.0f, 50.0f, "BACK", true)) {
            state = AppState::Menu;
        }
    }

    void build_pause_ui(const InputState &input)
    {
        const f32 w = static_cast<f32>(g_width);
        const f32 h = static_cast<f32>(g_height);
        const f32 cx = w * 0.5f;
        const editor::UiColor amber{1.0f, 0.74f, 0.25f, 1.0f};
        const editor::UiColor white{0.94f, 0.97f, 1.0f, 1.0f};
        const editor::UiColor dim{0.58f, 0.70f, 0.82f, 1.0f};

        ui_draw.clear();
        ui_draw.rect(0.0f, 0.0f, w, h, {0.01f, 0.03f, 0.07f, 0.68f});
        ui_draw.panel({cx - 220.0f, 96.0f, 440.0f, 348.0f},
                      {0.02f, 0.06f, 0.12f, 0.94f}, {0.95f, 0.68f, 0.24f, 0.95f}, 2.0f);
        ui_draw.text(cx - 95.0f, 120.0f, "PAUSED", amber, 4.0f);
        const f32 acc = shots > 0 ? 100.0f * static_cast<f32>(hits) /
                                    static_cast<f32>(shots) : 0.0f;
        hud_text(cx - 180.0f, 178.0f, 2.0f, white, "SCORE %05d", score);
        hud_text(cx - 180.0f, 208.0f, 1.5f, dim, "HITS %d/%d  %.0f%%", hits, shots, acc);
        if (ui_button(input, cx - 160.0f, 252.0f, 320.0f, 50.0f, "MAIN MENU", true)) {
            enter_menu();
        }
        if (ui_button(input, cx - 160.0f, 318.0f, 320.0f, 50.0f, "QUIT GAME", false)) {
            quit_requested = true;
        }
        ui_draw.text(cx - 110.0f, 400.0f, "ESC TO RESUME", dim, 1.5f);
    }

    void render_particles(f32 dt)
    {
        particle::SimulationParams sim{};
        sim.gravity = {0.0f, -9.81f, 0.0f};
        sim.fixed_dt = 1.0f / 120.0f;
        sim.max_substeps = 8;
        particle::step_simulation(particles, sim, nullptr, 0, dt, nullptr);

        const f32 aspect = static_cast<f32>(g_width) / static_cast<f32>(g_height);
        const mat4 proj = mat4::perspective(radians(75.0f), aspect, 0.1f, 100.0f);
        const vec3 fwd = forward();
        const vec3 rgt = right();
        const vec3 up = rgt.cross(fwd);
        const mat4 view = mat4::look_at(eye, eye + fwd, {0.0f, 1.0f, 0.0f});
        const mat4 view_proj = proj * view;

        std::vector<particle::ParticleInstance> instances;
        particle::ParticleRenderOptions opt;
        opt.eye = eye;
        opt.view_proj = &view_proj;
        opt.sort = particle::ParticleSortMode::BackToFront;
        particle::build_particle_instances(particles, opt, instances);

        if (!instances.empty()) {
            particle::ParticleRenderParams pr{};
            pr.view_proj = view_proj.m;
            pr.camera_right = rgt;
            pr.camera_up = up;
            pr.soft_circle = true;
            pr.softness = 0.55f;
            pr.intensity = 1.35f;
            pr.blend = particle::ParticleBlendMode::Additive;
            particle_renderer.render(engine.device(), instances.data(),
                                     static_cast<u32>(instances.size()), pr);
        }
    }

    bool init(int argc, char **argv)
    {
        for (int i = 1; i < argc; ++i) {
            if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
                g_max_frames = static_cast<int>(std::strtol(argv[++i], nullptr, 10));
            } else if (std::strcmp(argv[i], "--width") == 0 && i + 1 < argc) {
                g_width = static_cast<int>(std::strtol(argv[++i], nullptr, 10));
            } else if (std::strcmp(argv[i], "--height") == 0 && i + 1 < argc) {
                g_height = static_cast<int>(std::strtol(argv[++i], nullptr, 10));
            } else if (std::strcmp(argv[i], "--no-deferred") == 0) {
                deferred_on = false;
            } else if (std::strcmp(argv[i], "--auto-fire") == 0) {
                auto_fire = true;
                started = true;
            } else if (std::strcmp(argv[i], "--shot") == 0 && i + 1 < argc) {
                shot_path = argv[++i];
            } else if (std::strcmp(argv[i], "--help") == 0) {
                print_usage();
                return false;
            } else {
                log(LogLevel::Error, "unknown argument: %s", argv[i]);
                print_usage();
                return false;
            }
        }

        app::EngineDesc desc;
        desc.no_script = true;
        desc.assets_dir = platform::absolute_path(
            platform::join_path(platform::executable_dir(), "../../../assets"));
        if (!engine.init(desc)) {
            log(LogLevel::Error, "engine init failed");
            return false;
        }
        engine.vfs().add_dir(platform::absolute_path(
            platform::join_path(platform::executable_dir(), "../assets")));
        script::SceneConfig cfg = engine.read_scene_config();
        cfg.title = "OCTA RANGE - 3D Target Practice";
        cfg.window_width = static_cast<u32>(g_width);
        cfg.window_height = static_cast<u32>(g_height);
        cfg.camera_fov_deg = 75.0f;
        cfg.post_vignette = 0.18f;
        cfg.post_exposure = 1.85f;
        engine.apply_scene_config(cfg);
        engine.config().set_double("post.tonemap", 1.0);
        engine.config().set_double("render.deferred", deferred_on ? 1.0 : 0.0);
        engine.config().set_double("render.shadows", 1.0);
        if (!engine.init_graphics(cfg)) {
            log(LogLevel::Error, "graphics init failed");
            return false;
        }
        g_width = static_cast<int>(engine.window().width());
        g_height = static_cast<int>(engine.window().height());
        engine.window().set_title("OCTA RANGE - 3D Target Practice");
        mouse_lock.init(engine.window().native_handle());

        const resource::MeshResource *cube =
            engine.resources().get_or_load_mesh("cube", "models/cube.obj");
        const resource::MeshResource *pistol =
            engine.resources().get_or_load_mesh("pistol", "models/pistol.obj");
        const resource::MeshResource *target =
            engine.resources().get_or_load_mesh("target", "models/target.obj");
        if (!cube || !pistol || !target || cube->cpu.submeshes.empty() ||
            pistol->cpu.submeshes.empty() || target->cpu.submeshes.empty()) {
            log(LogLevel::Error, "failed to load cube/pistol/target meshes");
            return false;
        }
        g_cube_vslots.clear();
        for (const auto &sub : cube->cpu.submeshes) g_cube_vslots.push_back(sub.vslot_name);

        range_scene = &engine.scene();
        build_arena();
        build_targets();
        build_menu_scene();
        load_record();

        weapon_entity = range().create_entity("mark23_pistol");
        auto *wmr = range().get_mesh_renderer(weapon_entity);
        wmr->mesh_name = "pistol";
        for (const auto &sub : pistol->cpu.submeshes) {
            wmr->slot_overrides[sub.vslot_name] = "mat_pistol";
        }
        if (!ui_renderer.init(engine.device())) {
            log(LogLevel::Error, "ui init failed");
            return false;
        }
        if (!particle_renderer.init(engine.device(), 2048)) {
            log(LogLevel::Error, "particle renderer init failed");
            return false;
        }
        game_audio.init();
        if (auto_fire) enter_range(false);
        log(LogLevel::Info, "octa_range ready: %dx%d, deferred=%d, targets=%d, state=%d",
            g_width, g_height, deferred_on ? 1 : 0, kTargetCount, static_cast<int>(state));
        return true;
    }

    int run()
    {
        FrameClock clock;
        int frames = 0;
        while (g_max_frames == 0 || frames < g_max_frames) {
            if (!engine.window().pump_events() || quit_requested) break;
            const InputState &input = engine.window().input();
            if (input.key_pressed(0x1B)) {
                if (state == AppState::Range) {
                    pause_game();
                } else if (state == AppState::Pause) {
                    resume_game();
                } else if (state == AppState::About) {
                    state = AppState::Menu;
                }
            }
            if (input.key_pressed(0x70)) {
                deferred_on = !deferred_on;
                engine.config().set_double("render.deferred", deferred_on ? 1.0 : 0.0);
            }
            if (input.key_pressed(0x71)) {
                shadows_on = !shadows_on;
                engine.config().set_double("render.shadows", shadows_on ? 1.0 : 0.0);
            }

            const f32 dt = clampf(static_cast<f32>(clock.tick().dt_sec), 0.0f, 0.05f);
            g_width = static_cast<int>(engine.window().width());
            g_height = static_cast<int>(engine.window().height());
            const bool in_range = state == AppState::Range;
            if (in_range) {
                const bool click_fire = input.mouse_pressed(0);
                if (mouse_lock.locked && input.key_pressed(0x52)) {
                    if (finished) {
                        reset_game();
                    } else if (reload_timer <= 0.0f && ammo < kMagSize) {
                        reload_timer = kReloadSeconds;
                        game_audio.play(game_audio.reload, 0.18f);
                    }
                }
                elapsed += dt;
                fire_cooldown = std::max(0.0f, fire_cooldown - dt);
                hitmarker_timer = std::max(0.0f, hitmarker_timer - dt);
                flash_timer = std::max(0.0f, flash_timer - dt);
                if (reload_timer > 0.0f) {
                    reload_timer -= dt;
                    if (reload_timer <= 0.0f) {
                        reload_timer = 0.0f;
                        ammo = kMagSize;
                    }
                }
                if (combo_timer > 0.0f) {
                    combo_timer -= dt;
                    if (combo_timer <= 0.0f) combo = 0;
                }
                if (started && !finished) {
                    time_left = std::max(0.0f, time_left - dt);
                    if (time_left <= 0.0f) {
                        finished = true;
                        mouse_lock.release();
                    }
                }
                update_player(dt);
                if (click_fire) {
                    if (!mouse_lock.locked) {
                        mouse_lock.acquire();
                        started = true;
                    } else if (!finished) {
                        fire();
                    }
                }
                update_targets(dt);
                if (auto_fire && !finished && fire_cooldown <= 0.0f && reload_timer <= 0.0f &&
                    ammo > 0) {
                    for (const Target &t : targets) {
                        if (t.state != TargetState::Active) continue;
                        const vec3 d = (t.pos - eye).normalized();
                        yaw = std::atan2(d.x, -d.z);
                        pitch = std::asin(clampf(d.y, -1.0f, 1.0f));
                        fire();
                        break;
                    }
                }
                set_camera();
                update_weapon(dt);
            } else if (state == AppState::Menu || state == AppState::About) {
                update_menu_camera(dt);
            }
            engine.resources().poll_changes();

            if (!engine.run_frame(static_cast<f32>(elapsed), nullptr,
                                  engine.window().width(), engine.window().height())) {
                log(LogLevel::Error, "frame render failed");
                mouse_lock.release();
                return 1;
            }
            if (in_range) render_particles(dt);
            if (state == AppState::Menu) {
                build_menu_ui(input);
            } else if (state == AppState::About) {
                build_about_ui(input);
            } else if (state == AppState::Pause) {
                build_pause_ui(input);
            } else {
                build_hud();
            }
            if (!ui_renderer.render(engine.device(), ui_draw,
                                    engine.window().width(), engine.window().height())) {
                log(LogLevel::Error, "ui render failed");
                mouse_lock.release();
                return 1;
            }
            game_audio.engine.update();
            if (!shot_path.empty() && (g_max_frames == 0 || frames + 1 == g_max_frames)) {
                const u32 w = engine.window().width();
                const u32 h = engine.window().height();
                std::vector<u8> rgba(static_cast<std::size_t>(w) * h * 4);
                if (engine.device().read_pixels(0, 0, w, h, rgba.data(),
                                                static_cast<u32>(rgba.size()))) {
                    if (save_ppm(shot_path.c_str(), w, h, rgba.data())) {
                        log(LogLevel::Info, "screenshot saved: %s", shot_path.c_str());
                    }
                    shot_path.clear();
                }
            }
            engine.window().swap_buffers();
            ++frames;
        }
        commit_record();
        mouse_lock.release();
        log(LogLevel::Info,
            "octa_range finished: frames=%d score=%d hits=%d/%d best_combo=%d gpu_ms=%.3f",
            frames, score, hits, shots, 1 + best_combo / 4, engine.last_gpu_frame_ms());
        return 0;
    }

    void shutdown()
    {
        mouse_lock.release();
        game_audio.shutdown();
        if (particle_renderer.initialized()) particle_renderer.shutdown(engine.device());
        if (ui_renderer.initialized()) ui_renderer.shutdown(engine.device());
        engine.shutdown();
    }
};

}  // namespace

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--help") == 0) {
            print_usage();
            return 0;
        }
    }
    Game game;
    if (!game.init(argc, argv)) {
        game.shutdown();
        return 2;
    }
    const int rc = game.run();
    game.shutdown();
    return rc;
}
