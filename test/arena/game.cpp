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
#include "config/hot_reload.h"
#include "config/scene_layout.h"
#include "config/ui_layout.h"
#include "core/frame_clock.h"
#include "core/log.h"
#include "editor/ui.h"
#include "particle/particle.h"
#include "particle/particle_renderer.h"
#include "platform/filesystem.h"
#include "platform/paths.h"
#include "platform/window.h"
#include "resource/obj_loader.h"

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

using namespace octa;

namespace {

struct Tuning {
    f32 round_seconds = 60.0f;
    f32 fire_interval = 0.14f;
    f32 reload_seconds = 0.70f;
    int mag_size = 12;
    int target_count = 8;
    f32 eye_height = 1.65f;
    f32 arena_x = 11.5f;
    f32 arena_z_min = -15.0f;
    f32 arena_z_max = 7.0f;
    f32 walk_speed = 5.5f;
    f32 run_speed = 8.5f;
    f32 jump_speed = 5.2f;
    f32 gravity = 15.0f;
    f32 mouse_sensitivity = 0.0022f;
    f32 camera_fov_deg = 75.0f;
    f32 particle_gravity = -9.81f;
    f32 particle_intensity = 1.35f;
    f32 particle_softness = 0.55f;
    f32 audio_volume = 0.30f;
    int score_normal = 10;
    int score_gold = 25;
    int score_hazard = -15;
    int combo_step = 4;
    f32 combo_window = 3.0f;
    f32 spawn_x = 9.0f;
    f32 spawn_y_min = 1.4f;
    f32 spawn_y_max = 4.8f;
    f32 spawn_z_min = -13.8f;
    f32 spawn_z_max = -5.0f;
    f32 sway_amp_min = 0.35f;
    f32 sway_amp_max = 1.8f;
    f32 sway_freq_min = 0.8f;
    f32 sway_freq_max = 2.1f;
    f32 rise_seconds = 0.28f;
    f32 hit_seconds = 0.16f;
    f32 sink_seconds = 0.25f;
    f32 lifetime_min = 2.6f;
    f32 lifetime_max = 4.2f;
    f32 gold_lifetime_min = 1.8f;
    f32 gold_lifetime_max = 2.8f;
    f32 gold_chance = 0.20f;
    f32 hazard_chance = 0.16f;
};

int g_width = 1280;
int g_height = 720;
int g_max_frames = 0;

enum class AppState : u8 { Menu, About, Range, Pause };

struct Record {
    int best_score = 0;
    int total_hits = 0;
    int total_shots = 0;
};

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
                "[--no-deferred] [--auto-fire] [--shot PATH]\n"
                "                       [--cfg PATH] [--layout PATH] [--menu-layout PATH] "
                "[--ui PATH] [--hot-reload] [--verify-config] [--lang CODE] [--help]\n");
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
    Tuning tuning;
    std::vector<Target> targets;
    std::unordered_map<u32, int> entity_to_target;
    config::SceneLayout range_layout, menu_layout;
    config::UiLayout ui;
    io::SceneMeta range_meta, menu_meta;
    std::string config_dir, cfg_path, layout_path, menu_layout_path, ui_path, lang;
    std::vector<std::string> temp_files;
    bool hot_reload = false;
    bool verify_config = false;
    int verify_passed = 0;
    int verify_failed = 0;

    vec3 eye{0.0f, 1.65f, 6.0f};
    f32 yaw = 0.0f;
    f32 pitch = 0.0f;
    f32 vertical_vel = 0.0f;
    bool grounded = true;

    f32 time_left = 60.0f;
    f32 elapsed = 0.0f;
    f32 fire_cooldown = 0.0f;
    f32 reload_timer = 0.0f;
    f32 combo_timer = 0.0f;
    f32 hitmarker_timer = 0.0f;
    f32 flash_timer = 0.0f;
    int ammo = 12;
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

    scene::Scene &range() { return *range_scene; }

    f32 num(const char *key, f32 def)
    {
        f64 v = def;
        return engine.config().get_double(key, v) ? static_cast<f32>(v) : def;
    }
    int integer(const char *key, int def)
    {
        f64 v = def;
        return engine.config().get_double(key, v) ? static_cast<int>(v) : def;
    }

    void load_tuning()
    {
        tuning.round_seconds = num("game.round_seconds", tuning.round_seconds);
        tuning.fire_interval = num("game.fire_interval", tuning.fire_interval);
        tuning.reload_seconds = num("game.reload_seconds", tuning.reload_seconds);
        tuning.mag_size = integer("game.mag_size", tuning.mag_size);
        tuning.target_count = integer("game.target_count", tuning.target_count);
        tuning.eye_height = num("game.eye_height", tuning.eye_height);
        tuning.arena_x = num("game.arena_x", tuning.arena_x);
        tuning.arena_z_min = num("game.arena_z_min", tuning.arena_z_min);
        tuning.arena_z_max = num("game.arena_z_max", tuning.arena_z_max);
        tuning.walk_speed = num("game.walk_speed", tuning.walk_speed);
        tuning.run_speed = num("game.run_speed", tuning.run_speed);
        tuning.jump_speed = num("game.jump_speed", tuning.jump_speed);
        tuning.gravity = num("game.gravity", tuning.gravity);
        tuning.mouse_sensitivity = num("game.mouse_sensitivity", tuning.mouse_sensitivity);
        tuning.camera_fov_deg = num("game.camera_fov_deg", tuning.camera_fov_deg);
        tuning.particle_gravity = num("game.particle_gravity", tuning.particle_gravity);
        tuning.particle_intensity = num("game.particle_intensity", tuning.particle_intensity);
        tuning.particle_softness = num("game.particle_softness", tuning.particle_softness);
        tuning.audio_volume = num("game.audio_volume", tuning.audio_volume);
        tuning.score_normal = integer("game.score.normal", tuning.score_normal);
        tuning.score_gold = integer("game.score.gold", tuning.score_gold);
        tuning.score_hazard = integer("game.score.hazard", tuning.score_hazard);
        tuning.combo_step = integer("game.score.combo_step", tuning.combo_step);
        tuning.combo_window = num("game.score.combo_window", tuning.combo_window);
        tuning.spawn_x = num("game.target.spawn_x", tuning.spawn_x);
        tuning.spawn_y_min = num("game.target.spawn_y_min", tuning.spawn_y_min);
        tuning.spawn_y_max = num("game.target.spawn_y_max", tuning.spawn_y_max);
        tuning.spawn_z_min = num("game.target.spawn_z_min", tuning.spawn_z_min);
        tuning.spawn_z_max = num("game.target.spawn_z_max", tuning.spawn_z_max);
        tuning.sway_amp_min = num("game.target.sway_amp_min", tuning.sway_amp_min);
        tuning.sway_amp_max = num("game.target.sway_amp_max", tuning.sway_amp_max);
        tuning.sway_freq_min = num("game.target.sway_freq_min", tuning.sway_freq_min);
        tuning.sway_freq_max = num("game.target.sway_freq_max", tuning.sway_freq_max);
        tuning.rise_seconds = num("game.target.rise_seconds", tuning.rise_seconds);
        tuning.hit_seconds = num("game.target.hit_seconds", tuning.hit_seconds);
        tuning.sink_seconds = num("game.target.sink_seconds", tuning.sink_seconds);
        tuning.lifetime_min = num("game.target.lifetime_min", tuning.lifetime_min);
        tuning.lifetime_max = num("game.target.lifetime_max", tuning.lifetime_max);
        tuning.gold_lifetime_min = num("game.target.gold_lifetime_min", tuning.gold_lifetime_min);
        tuning.gold_lifetime_max = num("game.target.gold_lifetime_max", tuning.gold_lifetime_max);
        tuning.gold_chance = num("game.target.gold_chance", tuning.gold_chance);
        tuning.hazard_chance = num("game.target.hazard_chance", tuning.hazard_chance);
    }

    void apply_range_layout(config::SceneLayout &layout)
    {
        layout.apply(range(), range_meta);
        const resource::MeshResource *pistol = engine.resources().find_mesh("pistol");
        if (pistol) {
            weapon_entity = range().create_entity("mark23_pistol");
            auto *wmr = range().get_mesh_renderer(weapon_entity);
            wmr->mesh_name = "pistol";
            for (const auto &sub : pistol->cpu.submeshes) {
                wmr->slot_overrides[sub.vslot_name] = "mat_pistol";
            }
        }
        entity_to_target.clear();
        const int count = std::max(1, std::min(64, tuning.target_count));
        targets.resize(static_cast<std::size_t>(count));
        for (int i = 0; i < count; ++i) {
            Target &t = targets[static_cast<std::size_t>(i)];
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
            if (const resource::MeshResource *cube = engine.resources().find_mesh("cube")) {
                for (const auto &sub : cube->cpu.submeshes) {
                    frame_mr->slot_overrides[sub.vslot_name] = "mat_range_solid";
                }
            }
            frame_mr->emissive = true;
            frame_mr->emissive_scale = 1.35f;
            entity_to_target[scene::entity_slot(t.core)] = i;
            entity_to_target[scene::entity_slot(t.frame)] = i;
            t.state = TargetState::Hidden;
            t.state_timer = rand_range(0.15f, 1.0f) + i * 0.08f;
            t.base_y = rand_range(1.6f, 4.6f);
            t.base_z = rand_range(-13.5f, -5.5f);
        }
        engine.editor_for_scene("main");
    }

    config::ReloadHooks range_hooks()
    {
        config::ReloadHooks h = range_layout.make_hooks(range(), range_meta,
                                                        &engine.resources());
        const auto base = h.apply;
        h.user = this;
        h.apply = [base](const std::string &path, const CfgDoc &doc, void *user) {
            auto *self = static_cast<Game *>(user);
            if (!base(path, doc, &self->range_layout)) return false;
            self->load_tuning();
            self->apply_range_layout(self->range_layout);
            return true;
        };
        return h;
    }

    config::ReloadHooks menu_hooks()
    {
        return menu_layout.make_hooks(*menu_scene, menu_meta, &engine.resources());
    }

    void respawn_target(Target &t)
    {
        const f32 r = unit(rng);
        t.kind = r < tuning.hazard_chance
                           ? TargetKind::Hazard
                           : (r < tuning.hazard_chance + tuning.gold_chance
                                  ? TargetKind::Gold : TargetKind::Normal);
        t.base_x = rand_range(-tuning.spawn_x, tuning.spawn_x);
        t.base_y = rand_range(tuning.spawn_y_min, tuning.spawn_y_max);
        t.base_z = rand_range(tuning.spawn_z_min, tuning.spawn_z_max);
        t.sway_amp = rand_range(tuning.sway_amp_min, tuning.sway_amp_max);
        t.sway_freq = rand_range(tuning.sway_freq_min, tuning.sway_freq_max);
        t.phase = rand_range(0.0f, 6.28318f);
        t.size = t.kind == TargetKind::Gold ? 0.72f
                                            : (t.kind == TargetKind::Hazard ? 0.95f : 1.05f);
        t.lifetime = t.kind == TargetKind::Gold
            ? rand_range(tuning.gold_lifetime_min, tuning.gold_lifetime_max)
            : rand_range(tuning.lifetime_min, tuning.lifetime_max);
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
                const f32 k = clampf(t.state_timer / std::max(0.05f, tuning.rise_seconds), 0.0f, 1.0f);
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
                const f32 k = clampf(t.state_timer / std::max(0.05f, tuning.hit_seconds), 0.0f, 1.0f);
                sync_target_visual(t, 1.0f + 0.55f * k, true);
                if (k >= 1.0f) {
                    t.state = TargetState::Sinking;
                    t.state_timer = 0.0f;
                }
                break;
            }
            case TargetState::Sinking: {
                const f32 k = clampf(t.state_timer / std::max(0.05f, tuning.sink_seconds), 0.0f, 1.0f);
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
            ? std::sin(clampf(1.0f - reload_timer / std::max(0.05f, tuning.reload_seconds), 0.0f, 1.0f) * kPi) : 0.0f;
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
        fire_cooldown = tuning.fire_interval;
        recoil = 1.0f;
        const vec3 fwd = forward();
        const vec3 rgt = right();
        const vec3 up = rgt.cross(fwd);
        muzzle_flash(eye + fwd * 0.48f + rgt * 0.22f + up * (-0.12f), fwd, rgt, up);
        game_audio.play(game_audio.shot, 0.28f);
        if (ammo == 0) {
            reload_timer = tuning.reload_seconds;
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
            score += tuning.score_hazard;
            combo = 0;
            combo_timer = 0.0f;
            flash_timer = 0.25f;
            game_audio.play(game_audio.bad, 0.40f);
            hit_burst(t.pos, {1.0f, 0.18f, 0.18f, 1.0f});
        } else {
            ++combo;
            if (combo > best_combo) best_combo = combo;
            combo_timer = tuning.combo_window;
            const int mult = 1 + combo / std::max(1, tuning.combo_step);
            score += (t.kind == TargetKind::Gold ? tuning.score_gold : tuning.score_normal) * mult;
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
        yaw += static_cast<f32>(dx) * tuning.mouse_sensitivity;
        pitch = clampf(pitch - static_cast<f32>(dy) * tuning.mouse_sensitivity, -1.25f, 1.25f);

        const vec3 fwd = forward();
        const vec3 rgt = right();
        vec3 move{};
        if (input.key_down(0x57)) move = move + vec3{fwd.x, 0.0f, fwd.z};
        if (input.key_down(0x53)) move = move - vec3{fwd.x, 0.0f, fwd.z};
        if (input.key_down(0x44)) move = move + rgt;
        if (input.key_down(0x41)) move = move - rgt;
        const f32 len = move.length();
        if (len > 0.0f) {
            const f32 speed = input.key_down(0x10) ? tuning.run_speed : tuning.walk_speed;
            move = move * (speed / len);
            eye.x = clampf(eye.x + move.x * dt, -tuning.arena_x, tuning.arena_x);
            eye.z = clampf(eye.z + move.z * dt, tuning.arena_z_min, tuning.arena_z_max);
        }
        if (input.key_pressed(0x20) && grounded) {
            vertical_vel = tuning.jump_speed;
            grounded = false;
        }
        if (!grounded) {
            vertical_vel -= tuning.gravity * dt;
            eye.y += vertical_vel * dt;
            if (eye.y <= tuning.eye_height) {
                eye.y = tuning.eye_height;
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
        time_left = tuning.round_seconds;
        score = 0;
        combo = 0;
        best_combo = 0;
        shots = 0;
        hits = 0;
        ammo = tuning.mag_size;
        reload_timer = 0.0f;
        fire_cooldown = 0.0f;
        combo_timer = 0.0f;
        finished = false;
        started = true;
        committed = false;
        eye = {0.0f, tuning.eye_height, 6.0f};
        yaw = 0.0f;
        pitch = 0.0f;
        vertical_vel = 0.0f;
        grounded = true;
        particles.clear();
        for (Target &t : targets) hide_target(t);
    }

    editor::UiColor pal(const char *name, editor::UiColor fallback = {1, 1, 1, 1}) const
    {
        return ui.color(name, fallback);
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
        const editor::UiColor white = pal("white");
        const editor::UiColor cyan = pal("cyan");
        const editor::UiColor amber = pal("amber");
        const editor::UiColor red = pal("red");
        const editor::UiColor dim = pal("dim");
        const editor::UiColor hud_line = pal("hud_line", {0.20f, 0.55f, 0.72f, 0.55f});

        ui_draw.clear();
        ui_renderer.bind_font(ui_draw);
        ui.emit(ui_draw, "hud.", w);
        ui_draw.rect(0.0f, 51.0f, w, 1.0f, hud_line);
        ui_draw.rect(0.0f, h - 62.0f, w, 1.0f, hud_line);

        hud_text(20.0f, 17.0f, 2.0f, time_left < 10.0f ? red : white,
                 ui.text("hud.time_fmt", "TIME %02d").c_str(),
                 static_cast<int>(std::ceil(time_left)));
        hud_text(w * 0.5f - 60.0f, 17.0f, 2.0f, cyan,
                 ui.text("hud.score_fmt", "SCORE %05d").c_str(), score);
        hud_text(w - 170.0f, 17.0f, 2.0f, combo >= tuning.combo_step ? amber : white,
                 ui.text("hud.combo_fmt", "COMBO X%d").c_str(),
                 1 + combo / std::max(1, tuning.combo_step));

        const f32 acc = shots > 0 ? 100.0f * static_cast<f32>(hits) / static_cast<f32>(shots) : 0.0f;
        hud_text(20.0f, h - 42.0f, 1.5f, dim,
                 ui.text("hud.hits_fmt", "HITS %d/%d  %.0f%%  BEST X%d").c_str(),
                 hits, shots, acc, 1 + best_combo / std::max(1, tuning.combo_step));
        hud_text(w - 250.0f, h - 42.0f, 1.5f, reload_timer > 0.0f ? red : white,
                 reload_timer > 0.0f ? ui.text("hud.reloading", "RELOADING...").c_str()
                                     : ui.text("hud.ammo_fmt", "AMMO %02d/%02d").c_str(),
                 ammo, tuning.mag_size);
        for (int i = 0; i < tuning.mag_size; ++i) {
            ui_draw.rect(w - 250.0f + i * 18.0f, h - 22.0f, 13.0f, 7.0f,
                         i < ammo ? amber : pal("ammo_empty", {0.18f, 0.22f, 0.28f, 0.9f}));
        }
        hud_text(20.0f, 60.0f, 1.0f, dim, ui.text("hud.help", "").c_str());
        hud_text(w - 190.0f, 60.0f, 1.0f, dim,
                 ui.text("hud.gpu_fmt", "GPU %.2fMS  %s").c_str(),
                 engine.last_gpu_frame_ms(), deferred_on ? "DEFERRED" : "FORWARD ");

        const f32 cx = w * 0.5f;
        const f32 cy = h * 0.5f;
        const editor::UiColor cross = pal("cross", {0.85f, 0.95f, 1.0f, 0.85f});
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
            ui_draw.rect(0.0f, 0.0f, w, h, pal("overlay_finish", {0.01f, 0.02f, 0.05f, 0.72f}));
            ui_draw.panel({cx - 230.0f, cy - 100.0f, 460.0f, 200.0f},
                          pal("panel_fill", {0.03f, 0.06f, 0.12f, 0.94f}),
                          pal("pause_border", {0.95f, 0.68f, 0.24f, 0.95f}), 2.0f);
            hud_text(cx - 105.0f, cy - 76.0f, 4.0f, amber,
                     ui.text("hud.finish", "TIME UP").c_str());
            hud_text(cx - 140.0f, cy - 20.0f, 2.0f, white,
                     ui.text("hud.final_fmt", "FINAL SCORE %05d").c_str(), score);
            hud_text(cx - 140.0f, cy + 12.0f, 1.5f, dim,
                     ui.text("hud.finish_acc_fmt", "ACCURACY %.0f%%  BEST COMBO X%d").c_str(),
                     acc, 1 + best_combo / std::max(1, tuning.combo_step));
            hud_text(cx - 165.0f, cy + 48.0f, 1.5f, cyan,
                     ui.text("hud.restart_hint", "R RESTART  ESC MENU").c_str());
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

    bool ui_button(const InputState &input, const char *id)
    {
        const config::UiButton *b = ui.button(id);
        if (!b) return false;
        const f32 w = static_cast<f32>(g_width);
        const f32 x = config::UiLayout::anchor_x(b->anchor, b->x, b->w, w);
        const bool hover = input.mouse_x() >= x && input.mouse_x() <= x + b->w &&
                           input.mouse_y() >= b->y && input.mouse_y() <= b->y + b->h;
        const editor::UiColor fill = hover
            ? (b->accent ? pal("btn_hover_accent") : pal("btn_hover"))
            : pal("btn_fill");
        const editor::UiColor border = hover ? pal("btn_hover_border") : pal("btn_border");
        ui_draw.panel({x, b->y, b->w, b->h}, fill, border, 2.0f);
        ui_draw.text(x + 18.0f, b->y + (b->h - 21.0f) * 0.5f, b->label.c_str(),
                     hover ? pal("btn_hover_text") : pal("btn_text"), 3.0f);
        return hover && input.mouse_pressed(0);
    }

    void build_menu_ui(const InputState &input)
    {
        const f32 w = static_cast<f32>(g_width);
        const f32 h = static_cast<f32>(g_height);
        const editor::UiColor amber = pal("amber");
        const editor::UiColor white = pal("white");

        ui_draw.clear();
        ui_renderer.bind_font(ui_draw);
        ui_draw.rect(0.0f, 0.0f, w, h, pal("overlay"));
        ui.emit(ui_draw, "menu.", w);

        const f32 acc = record.total_shots > 0
            ? 100.0f * static_cast<f32>(record.total_hits) /
              static_cast<f32>(record.total_shots) : 0.0f;
        const f32 cx = w * 0.5f;
        hud_text(cx - 185.0f, 138.0f, 2.0f, amber,
                 ui.text("menu.record_fmt", "BEST SCORE %05d").c_str(), record.best_score);
        hud_text(cx - 185.0f, 168.0f, 1.5f, white,
                 ui.text("menu.acc_fmt", "ACCURACY %.0f%%  (%d/%d)").c_str(),
                 acc, record.total_hits, record.total_shots);

        if (ui_button(input, "menu.start")) enter_range(true);
        if (ui_button(input, "menu.about")) state = AppState::About;
        if (ui_button(input, "menu.quit")) quit_requested = true;
    }

    void build_about_ui(const InputState &input)
    {
        const f32 w = static_cast<f32>(g_width);
        const f32 h = static_cast<f32>(g_height);
        ui_draw.clear();
        ui_renderer.bind_font(ui_draw);
        ui_draw.rect(0.0f, 0.0f, w, h, pal("overlay_about"));
        ui.emit(ui_draw, "about.", w);
        if (ui_button(input, "about.back")) state = AppState::Menu;
    }

    void build_pause_ui(const InputState &input)
    {
        const f32 w = static_cast<f32>(g_width);
        const f32 h = static_cast<f32>(g_height);
        const f32 cx = w * 0.5f;
        const editor::UiColor white = pal("white");
        const editor::UiColor dim = pal("dim_menu");
        const f32 acc = shots > 0 ? 100.0f * static_cast<f32>(hits) /
                                    static_cast<f32>(shots) : 0.0f;
        ui_draw.clear();
        ui_renderer.bind_font(ui_draw);
        ui_draw.rect(0.0f, 0.0f, w, h, pal("overlay_pause"));
        ui.emit(ui_draw, "pause.", w);
        hud_text(cx - 180.0f, 178.0f, 2.0f, white,
                 ui.text("pause.score_fmt", "SCORE %05d").c_str(), score);
        hud_text(cx - 180.0f, 208.0f, 1.5f, dim,
                 ui.text("pause.hits_fmt", "HITS %d/%d  %.0f%%").c_str(), hits, shots, acc);
        if (ui_button(input, "pause.menu")) enter_menu();
        if (ui_button(input, "pause.quit")) quit_requested = true;
    }

    void render_particles(f32 dt)
    {
        particle::SimulationParams sim{};
        sim.gravity = {0.0f, tuning.particle_gravity, 0.0f};
        sim.fixed_dt = 1.0f / 120.0f;
        sim.max_substeps = 8;
        particle::step_simulation(particles, sim, nullptr, 0, dt, nullptr);

        const f32 aspect = static_cast<f32>(g_width) / static_cast<f32>(g_height);
        const mat4 proj = mat4::perspective(radians(tuning.camera_fov_deg), aspect, 0.1f, 100.0f);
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
            pr.softness = tuning.particle_softness;
            pr.intensity = tuning.particle_intensity;
            pr.blend = particle::ParticleBlendMode::Additive;
            particle_renderer.render(engine.device(), instances.data(),
                                     static_cast<u32>(instances.size()), pr);
        }
    }

    static bool write_text(const std::string &path, const std::string &text)
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.flush();
        return static_cast<bool>(out);
    }

    static std::string read_text(const std::string &path)
    {
        std::ifstream in(path, std::ios::binary);
        if (!in) return {};
        std::ostringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }

    bool register_watched(const std::string &path, config::ReloadHooks hooks)
    {
        return engine.hot_reload().add_file(path, std::move(hooks), false) &&
               engine.hot_reload().reload_now(path);
    }

    void vcheck(bool ok, const char *name)
    {
        if (ok) {
            ++verify_passed;
            log(LogLevel::Info, "[range-config] PASS %s", name);
        } else {
            ++verify_failed;
            log(LogLevel::Error, "[range-config] FAIL %s", name);
        }
    }

    bool verify_config_checks()
    {
        const auto orig_range = read_text(layout_path);
        const auto orig_cfg = read_text(cfg_path);
        const auto orig_ui = read_text(ui_path);
        const u32 base_entities = range().entity_count();
        const config::ReloadTarget *t_cfg = engine.hot_reload().target(cfg_path);
        const config::ReloadTarget *t_range = engine.hot_reload().target(layout_path);
        const config::ReloadTarget *t_ui = engine.hot_reload().target(ui_path);

        vcheck(t_cfg && t_range && t_ui && range_layout.last_result().ok &&
                   menu_layout.last_result().ok && ui.ok(),
               "cfg / range layout / menu layout / ui loaded and watched");
        vcheck(std::fabs(tuning.round_seconds - 60.0f) < 0.01f &&
                   targets.size() == 8 && ui.text("menu.title") == "OCTA RANGE",
               "initial tuning / target count / ui strings from external files");

        const std::string probe = orig_range +
            "\n[[entity]]\nname = \"__hot_reload_probe\"\nmesh = \"cube\"\n";
        vcheck(write_text(layout_path, probe) && engine.hot_reload().reload_now(layout_path),
               "layout file change reloads without recompiling");
        bool found_probe = false;
        for (scene::EntityId id : range().entities()) {
            const auto *n = range().get_name(id);
            if (n && n->name == "__hot_reload_probe") found_probe = true;
        }
        vcheck(found_probe && range().entity_count() == base_entities + 1,
               "reloaded layout adds new entity into active scene");

        vcheck(!write_text(layout_path, "[[entity]]\n= bad syntax\n") ||
                   !engine.hot_reload().reload_now(layout_path),
               "corrupt layout rejected");
        found_probe = false;
        for (scene::EntityId id : range().entities()) {
            const auto *n = range().get_name(id);
            if (n && n->name == "__hot_reload_probe") found_probe = true;
        }
        vcheck(found_probe && range().entity_count() == base_entities + 1,
               "corrupt layout rolls back: previous scene intact");

        vcheck(write_text(layout_path, orig_range) &&
                   engine.hot_reload().reload_now(layout_path) &&
                   range().entity_count() == base_entities,
               "restoring layout file returns to original scene");

        const std::string cfg_42 =
            orig_cfg.find("round_seconds = 60") != std::string::npos
            ? [&]() { std::string t = orig_cfg; t.replace(t.find("round_seconds = 60"),
                      std::strlen("round_seconds = 60"), "round_seconds = 42"); return t; }()
            : orig_cfg + "\n[game]\nround_seconds = 42\n";
        vcheck(write_text(cfg_path, cfg_42) && engine.hot_reload().reload_now(cfg_path),
               "cfg file change reloads");
        load_tuning();
        vcheck(std::fabs(tuning.round_seconds - 42.0f) < 0.01f,
               "new gameplay tuning applied from cfg");
        f32 deferred_before = 0.0f;
        engine.config().get_float("render.deferred", deferred_before);
        vcheck(write_text(cfg_path, "[render]\ndeferred = 999\n" + cfg_42) &&
                   !engine.hot_reload().reload_now(cfg_path),
               "cfg with out-of-range engine cvar rejected transactionally");
        f32 deferred_after = 0.0f;
        engine.config().get_float("render.deferred", deferred_after);
        vcheck(std::fabs(tuning.round_seconds - 42.0f) < 0.01f &&
                   std::fabs(deferred_after - deferred_before) < 0.01f,
               "failed cfg reload rolls back all keys");
        vcheck(write_text(cfg_path, orig_cfg) && engine.hot_reload().reload_now(cfg_path),
               "restoring cfg file returns to original tuning");

        const std::string ui_hot =
            orig_ui.find("menu.title = \"OCTA RANGE\"") != std::string::npos
            ? [&]() { std::string t = orig_ui;
                      t.replace(t.find("menu.title = \"OCTA RANGE\""),
                                std::strlen("menu.title = \"OCTA RANGE\""),
                                "menu.title = \"OCTA RANGE HOT\""); return t; }()
            : orig_ui;
        vcheck(write_text(ui_path, ui_hot) && engine.hot_reload().reload_now(ui_path) &&
                   ui.text("menu.title") == "OCTA RANGE HOT",
               "ui file change reloads text immediately");
        vcheck(write_text(ui_path, "[[ui.button]]\nid = \"bad\"\nw = 0\n") &&
                   !engine.hot_reload().reload_now(ui_path) &&
                   ui.text("menu.title") == "OCTA RANGE HOT",
               "corrupt ui rejected and previous ui retained");

        const std::string inc_path = platform::join_path(config_dir, "inc.ui");
        temp_files.push_back(inc_path);
        const std::string ui_inc = "@include \"inc.ui\"\n" + orig_ui;
        vcheck(write_text(inc_path, "[ui.text]\nmenu.title = \"INCLUDED TITLE\"\n") &&
                   write_text(ui_path, ui_inc) &&
                   engine.hot_reload().reload_now(ui_path) &&
                   ui.text("menu.title") == "OCTA RANGE",
               "@include is merged but local ui text wins");
        const std::string ui_no_local = [&]() {
            std::string t = ui_inc;
            const std::size_t pos = t.find("menu.title = \"OCTA RANGE\"");
            if (pos != std::string::npos) t.erase(pos, std::strlen("menu.title = \"OCTA RANGE\"") + 1);
            return t;
        }();
        vcheck(write_text(ui_path, ui_no_local) &&
                   engine.hot_reload().reload_now(ui_path) &&
                   ui.text("menu.title") == "INCLUDED TITLE",
               "@include supplies ui text when local key absent");
        vcheck(!t_ui->dependencies.empty() &&
                   write_text(inc_path, "[ui.text]\nmenu.title = \"INC UPDATED\"\n") &&
                   engine.hot_reload().poll(1e6) > 0 &&
                   ui.text("menu.title") == "INC UPDATED",
               "editing @include dependency triggers hot reload");
        vcheck(write_text(ui_path, orig_ui) && engine.hot_reload().reload_now(ui_path),
               "restoring ui file returns to original strings");
        log(LogLevel::Info, "[range-config] RESULT: %d passed, %d failed",
            verify_passed, verify_failed);
        return verify_failed == 0;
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
            } else if (std::strcmp(argv[i], "--cfg") == 0 && i + 1 < argc) {
                cfg_path = argv[++i];
            } else if (std::strcmp(argv[i], "--layout") == 0 && i + 1 < argc) {
                layout_path = argv[++i];
            } else if (std::strcmp(argv[i], "--menu-layout") == 0 && i + 1 < argc) {
                menu_layout_path = argv[++i];
            } else if (std::strcmp(argv[i], "--ui") == 0 && i + 1 < argc) {
                ui_path = argv[++i];
            } else if (std::strcmp(argv[i], "--lang") == 0 && i + 1 < argc) {
                lang = argv[++i];
            } else if (std::strcmp(argv[i], "--hot-reload") == 0) {
                hot_reload = true;
            } else if (std::strcmp(argv[i], "--verify-config") == 0) {
                verify_config = true;
                hot_reload = true;
            } else if (std::strcmp(argv[i], "--help") == 0) {
                print_usage();
                return false;
            } else {
                log(LogLevel::Error, "unknown argument: %s", argv[i]);
                print_usage();
                return false;
            }
        }

        const std::string arena_assets = platform::absolute_path(
            platform::join_path(platform::executable_dir(), "../assets"));
        config_dir = arena_assets;
        if (verify_config) {
            const std::string marker = platform::temp_file_path("octa_range_cfg", 1, ".dir");
            config_dir = marker + "_dir";
            CreateDirectoryA(config_dir.c_str(), nullptr);
        }
        if (cfg_path.empty()) cfg_path = platform::join_path(config_dir, "arena.cfg");
        if (layout_path.empty()) layout_path = platform::join_path(config_dir, "arena_range.octalayout");
        if (menu_layout_path.empty()) menu_layout_path = platform::join_path(config_dir, "arena_menu.octalayout");
        if (ui_path.empty()) ui_path = platform::join_path(config_dir, "arena.ui");
        if (verify_config) {
            const char *names[4] = {"arena.cfg", "arena_range.octalayout",
                                    "arena_menu.octalayout", "arena.ui"};
            const std::string dsts[4] = {cfg_path, layout_path, menu_layout_path, ui_path};
            for (int i = 0; i < 4; ++i) {
                const std::string src = platform::join_path(arena_assets, names[i]);
                if (!platform::copy_file(src, dsts[i])) {
                    log(LogLevel::Error, "verify-config: failed to copy %s", src.c_str());
                    return false;
                }
                temp_files.push_back(dsts[i]);
            }
        }

        app::EngineDesc desc;
        desc.no_script = true;
        desc.hot_reload = hot_reload;
        desc.assets_dir = platform::absolute_path(
            platform::join_path(platform::executable_dir(), "../../../assets"));
        desc.language = lang;
        if (!engine.init(desc)) {
            log(LogLevel::Error, "engine init failed");
            return false;
        }
        engine.vfs().add_dir(arena_assets);
        engine.set_hot_reload_enabled(hot_reload);
        script::SceneConfig cfg = engine.read_scene_config();
        cfg.title = "OCTA RANGE - 3D Target Practice";
        cfg.window_width = static_cast<u32>(g_width);
        cfg.window_height = static_cast<u32>(g_height);
        cfg.camera_fov_deg = 75.0f;
        cfg.post_vignette = 0.18f;
        cfg.post_exposure = 1.85f;
        engine.apply_scene_config(cfg);
        engine.config().set_double("post.tonemap", 1.0);
        if (!engine.init_graphics(cfg)) {
            log(LogLevel::Error, "graphics init failed");
            return false;
        }
        g_width = static_cast<int>(engine.window().width());
        g_height = static_cast<int>(engine.window().height());
        engine.window().set_title(cfg.title.c_str());
        mouse_lock.init(engine.window().native_handle());

        if (!engine.resources().get_or_load_mesh("cube", "models/cube.obj") ||
            !engine.resources().get_or_load_mesh("pistol", "models/pistol.obj") ||
            !engine.resources().get_or_load_mesh("target", "models/target.obj")) {
            log(LogLevel::Error, "failed to load cube/pistol/target meshes");
            return false;
        }
        range_scene = &engine.scene();
        menu_scene = engine.scene_manager().create_scene("menu");
        load_record();

        if (!engine.watch_config(cfg_path, true)) {
            log(LogLevel::Error, "failed to load cfg '%s'", cfg_path.c_str());
            return false;
        }
        load_tuning();
        if (!deferred_on) engine.config().set_double("render.deferred", 0.0);

        const auto rr = range_layout.load(layout_path, &engine.resources(), nullptr);
        const auto mr = menu_layout.load(menu_layout_path, &engine.resources(), nullptr);
        if (!rr.ok || !mr.ok) {
            log(LogLevel::Error, "failed to load scene layouts: %s / %s",
                rr.error.c_str(), mr.error.c_str());
            return false;
        }
        apply_range_layout(range_layout);
        menu_layout.apply(*menu_scene, menu_meta);
        engine.scene_manager().set_active("main");
        if (!register_watched(layout_path, range_hooks()) ||
            !register_watched(menu_layout_path, menu_hooks())) {
            log(LogLevel::Error, "failed to watch scene layouts");
            return false;
        }
        ui.set_text_resolver([this](const std::string &key, const std::string &fallback) {
            return engine.localization().tr(key, fallback);
        });
        if (!ui.load(ui_path) || !register_watched(ui_path, ui.make_hooks())) {
            log(LogLevel::Error, "failed to load UI layout '%s'", ui_path.c_str());
            return false;
        }
        if (!ui_renderer.init(engine.device(), engine.font_desc())) {
            log(LogLevel::Error, "ui init failed");
            return false;
        }
        if (!particle_renderer.init(engine.device(), 2048)) {
            log(LogLevel::Error, "particle renderer init failed");
            return false;
        }
        game_audio.init();
        if (auto_fire) enter_range(false);
        log(LogLevel::Info,
            "octa_range ready: %dx%d, deferred=%d, targets=%zu, hot_reload=%d, state=%d",
            g_width, g_height, deferred_on ? 1 : 0, targets.size(),
            hot_reload ? 1 : 0, static_cast<int>(state));
        if (verify_config && !verify_config_checks()) return false;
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
                    } else if (reload_timer <= 0.0f && ammo < tuning.mag_size) {
                        reload_timer = tuning.reload_seconds;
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
                        ammo = tuning.mag_size;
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
            if (!hot_reload) engine.resources().poll_changes();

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
            frames, score, hits, shots, 1 + best_combo / std::max(1, tuning.combo_step), engine.last_gpu_frame_ms());
        return 0;
    }

    void shutdown()
    {
        mouse_lock.release();
        game_audio.shutdown();
        if (particle_renderer.initialized()) particle_renderer.shutdown(engine.device());
        if (ui_renderer.initialized()) ui_renderer.shutdown(engine.device());
        engine.shutdown();
        for (const auto &f : temp_files) platform::remove_file(f);
        temp_files.clear();
        if (!config_dir.empty()) RemoveDirectoryA(config_dir.c_str());
    }
};

}  // namespace

int main(int argc, char **argv)
{
    bool verify_only = false;
    bool has_frames = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--help") == 0) {
            print_usage();
            return 0;
        }
        if (std::strcmp(argv[i], "--verify-config") == 0) verify_only = true;
        if (std::strcmp(argv[i], "--frames") == 0) has_frames = true;
    }
    std::vector<std::string> extra_args;
    std::vector<char *> argv_ptrs;
    if (verify_only && !has_frames) {
        extra_args.emplace_back("--frames");
        extra_args.emplace_back("1");
        for (int i = 0; i < argc; ++i) argv_ptrs.push_back(argv[i]);
        for (auto &s : extra_args) argv_ptrs.push_back(&s[0]);
        argc = static_cast<int>(argv_ptrs.size());
        argv = argv_ptrs.data();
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
