#include "particle/particle_io.h"

#include <cmath>
#include <cstring>
#include <fstream>
#include <utility>

namespace octa::particle {

namespace {

constexpr u32 kMaxEffectBytes = 16u * 1024u * 1024u;

bool finite_vec3(const vec3 &v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool emitter_runtime_valid(const Emitter &e)
{
    if (!emitter_params_valid(e.params)) return false;
    if (!std::isfinite(e.accumulator) || e.accumulator < 0.0f) return false;
    if (!std::isfinite(e.burst_timer) || e.burst_timer < 0.0f) return false;
    return true;
}

bool simulation_valid(const SimulationParams &sp)
{
    if (!finite_vec3(sp.gravity)) return false;
    if (!std::isfinite(sp.global_drag) || sp.global_drag < 0.0f) return false;
    if (!std::isfinite(sp.fixed_dt) || sp.fixed_dt <= 0.0f) return false;
    if (!std::isfinite(sp.max_speed) || sp.max_speed < 0.0f) return false;
    return true;
}

bool field_valid(const ForceField &f)
{
    if (static_cast<u32>(f.type) > static_cast<u32>(ForceFieldType::Vortex)) return false;
    if (!finite_vec3(f.origin) || !finite_vec3(f.vector) || !finite_vec3(f.axis)) return false;
    if (!std::isfinite(f.strength) || !std::isfinite(f.radius) || !std::isfinite(f.falloff))
        return false;
    if (f.falloff < 0.0f) return false;
    return true;
}

bool effect_valid(const ParticleEffect &effect)
{
    if (effect.emitters.size() > kMaxEffectEmitters) return false;
    if (effect.fields.size() > kMaxEffectFields) return false;
    if (!simulation_valid(effect.simulation)) return false;
    for (const Emitter &e : effect.emitters) {
        if (!emitter_runtime_valid(e)) return false;
    }
    for (const ForceField &f : effect.fields) {
        if (!field_valid(f)) return false;
    }
    return true;
}

struct Writer {
    std::vector<u8> buf;

    void u8v(u8 v) { buf.push_back(v); }
    void u16v(u16 v)
    {
        buf.push_back(static_cast<u8>(v & 0xFFu));
        buf.push_back(static_cast<u8>((v >> 8) & 0xFFu));
    }
    void u32v(u32 v)
    {
        buf.push_back(static_cast<u8>(v & 0xFFu));
        buf.push_back(static_cast<u8>((v >> 8) & 0xFFu));
        buf.push_back(static_cast<u8>((v >> 16) & 0xFFu));
        buf.push_back(static_cast<u8>((v >> 24) & 0xFFu));
    }
    void f32v(f32 v)
    {
        u32 bits = 0;
        std::memcpy(&bits, &v, sizeof(bits));
        u32v(bits);
    }
    void vec3v(const vec3 &v)
    {
        f32v(v.x);
        f32v(v.y);
        f32v(v.z);
    }
    void colorv(const Color4 &c)
    {
        f32v(c.r);
        f32v(c.g);
        f32v(c.b);
        f32v(c.a);
    }
};

struct Reader {
    const u8 *data = nullptr;
    std::size_t size = 0;
    std::size_t pos = 0;
    bool ok = true;

    u8 u8r()
    {
        if (pos + 1 > size) {
            ok = false;
            return 0;
        }
        return data[pos++];
    }
    u16 u16r()
    {
        if (pos + 2 > size) {
            ok = false;
            return 0;
        }
        const u16 lo = data[pos];
        const u16 hi = data[pos + 1];
        pos += 2;
        return static_cast<u16>(lo | (hi << 8));
    }
    u32 u32r()
    {
        if (pos + 4 > size) {
            ok = false;
            return 0;
        }
        const u32 b0 = data[pos];
        const u32 b1 = data[pos + 1];
        const u32 b2 = data[pos + 2];
        const u32 b3 = data[pos + 3];
        pos += 4;
        return b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
    }
    f32 f32r()
    {
        const u32 bits = u32r();
        f32 v = 0.0f;
        std::memcpy(&v, &bits, sizeof(v));
        return v;
    }
    vec3 vec3r()
    {
        vec3 v{};
        v.x = f32r();
        v.y = f32r();
        v.z = f32r();
        return v;
    }
    Color4 colorr()
    {
        Color4 c{};
        c.r = f32r();
        c.g = f32r();
        c.b = f32r();
        c.a = f32r();
        return c;
    }
};

void write_emitter(Writer &w, const Emitter &e)
{
    const EmitterParams &p = e.params;
    w.u8v(static_cast<u8>(p.shape));
    w.vec3v(p.position);
    w.vec3v(p.direction);
    w.vec3v(p.box_extent);
    w.f32v(p.radius);
    w.f32v(p.inner_radius);
    w.f32v(p.height);
    w.f32v(p.cone_angle);
    w.f32v(p.rate);
    w.u32v(p.burst_count);
    w.f32v(p.burst_interval);
    w.f32v(p.speed_min);
    w.f32v(p.speed_max);
    w.f32v(p.spread);
    w.f32v(p.life_min);
    w.f32v(p.life_max);
    w.f32v(p.size_start);
    w.f32v(p.size_end);
    w.colorv(p.color_start);
    w.colorv(p.color_end);
    w.f32v(p.rotation_min);
    w.f32v(p.rotation_max);
    w.f32v(p.spin_min);
    w.f32v(p.spin_max);
    w.f32v(p.drag);
    w.f32v(p.gravity_scale);
    w.u32v(p.seed);
    w.f32v(e.accumulator);
    w.f32v(e.burst_timer);
    w.u8v(e.burst_initialized ? 1u : 0u);
    w.u32v(e.emitted_total);
    w.u32v(e.spawn_rejected_total);
    w.u32v(e.rng_state);
    w.u32v(e.burst_pending);
}

bool read_emitter(Reader &r, Emitter &e)
{
    EmitterParams p{};
    const u8 shape = r.u8r();
    if (shape > static_cast<u8>(EmitterShape::Line)) return false;
    p.shape = static_cast<EmitterShape>(shape);
    p.position = r.vec3r();
    p.direction = r.vec3r();
    p.box_extent = r.vec3r();
    p.radius = r.f32r();
    p.inner_radius = r.f32r();
    p.height = r.f32r();
    p.cone_angle = r.f32r();
    p.rate = r.f32r();
    p.burst_count = r.u32r();
    p.burst_interval = r.f32r();
    p.speed_min = r.f32r();
    p.speed_max = r.f32r();
    p.spread = r.f32r();
    p.life_min = r.f32r();
    p.life_max = r.f32r();
    p.size_start = r.f32r();
    p.size_end = r.f32r();
    p.color_start = r.colorr();
    p.color_end = r.colorr();
    p.rotation_min = r.f32r();
    p.rotation_max = r.f32r();
    p.spin_min = r.f32r();
    p.spin_max = r.f32r();
    p.drag = r.f32r();
    p.gravity_scale = r.f32r();
    p.seed = r.u32r();
    e.params = p;
    e.accumulator = r.f32r();
    e.burst_timer = r.f32r();
    e.burst_initialized = r.u8r() != 0;
    e.emitted_total = r.u32r();
    e.spawn_rejected_total = r.u32r();
    e.rng_state = r.u32r();
    e.burst_pending = r.u32r();
    if (!r.ok) return false;
    return emitter_runtime_valid(e);
}

void write_simulation(Writer &w, const SimulationParams &sp)
{
    w.vec3v(sp.gravity);
    w.f32v(sp.global_drag);
    w.f32v(sp.fixed_dt);
    w.u32v(sp.max_substeps);
    w.f32v(sp.max_speed);
    w.u8v(sp.kill_expired ? 1u : 0u);
}

void read_simulation(Reader &r, SimulationParams &sp)
{
    sp.gravity = r.vec3r();
    sp.global_drag = r.f32r();
    sp.fixed_dt = r.f32r();
    sp.max_substeps = r.u32r();
    sp.max_speed = r.f32r();
    sp.kill_expired = r.u8r() != 0;
}

void write_field(Writer &w, const ForceField &f)
{
    w.u8v(static_cast<u8>(f.type));
    w.vec3v(f.origin);
    w.vec3v(f.vector);
    w.f32v(f.strength);
    w.f32v(f.radius);
    w.vec3v(f.axis);
    w.f32v(f.falloff);
}

bool read_field(Reader &r, ForceField &f)
{
    const u8 type = r.u8r();
    if (type > static_cast<u8>(ForceFieldType::Vortex)) return false;
    f.type = static_cast<ForceFieldType>(type);
    f.origin = r.vec3r();
    f.vector = r.vec3r();
    f.strength = r.f32r();
    f.radius = r.f32r();
    f.axis = r.vec3r();
    f.falloff = r.f32r();
    if (!r.ok) return false;
    return field_valid(f);
}

}  // namespace

u32 particle_effect_crc32(const u8 *data, std::size_t size)
{
    u32 crc = 0xFFFFFFFFu;
    if (!data) return 0;
    for (std::size_t i = 0; i < size; ++i) {
        crc ^= static_cast<u32>(data[i]);
        for (int k = 0; k < 8; ++k) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

bool serialize_particle_effect(const ParticleEffect &effect, std::vector<u8> &out)
{
    if (!effect_valid(effect)) return false;
    Writer payload;
    payload.u32v(static_cast<u32>(effect.emitters.size()));
    for (const Emitter &e : effect.emitters) write_emitter(payload, e);
    write_simulation(payload, effect.simulation);
    payload.u32v(static_cast<u32>(effect.fields.size()));
    for (const ForceField &f : effect.fields) write_field(payload, f);
    if (payload.buf.size() > kMaxEffectBytes) return false;

    const u32 payload_size = static_cast<u32>(payload.buf.size());
    const u32 crc = particle_effect_crc32(payload.buf.data(), payload.buf.size());
    std::vector<u8> tmp;
    tmp.reserve(16 + payload.buf.size());
    tmp.push_back('O');
    tmp.push_back('C');
    tmp.push_back('T');
    tmp.push_back('P');
    tmp.push_back(static_cast<u8>(kParticleEffectVersion & 0xFFu));
    tmp.push_back(static_cast<u8>((kParticleEffectVersion >> 8) & 0xFFu));
    tmp.push_back(0);
    tmp.push_back(0);
    for (int shift = 0; shift < 32; shift += 8) {
        tmp.push_back(static_cast<u8>((payload_size >> shift) & 0xFFu));
    }
    for (int shift = 0; shift < 32; shift += 8) {
        tmp.push_back(static_cast<u8>((crc >> shift) & 0xFFu));
    }
    tmp.insert(tmp.end(), payload.buf.begin(), payload.buf.end());
    out.swap(tmp);
    return true;
}

bool deserialize_particle_effect(const u8 *data, std::size_t size, ParticleEffect &out)
{
    if (!data || size < 16 || size > kMaxEffectBytes + 16) return false;
    if (data[0] != 'O' || data[1] != 'C' || data[2] != 'T' || data[3] != 'P') return false;
    Reader hdr;
    hdr.data = data;
    hdr.size = size;
    hdr.pos = 4;
    const u16 version = hdr.u16r();
    const u16 reserved = hdr.u16r();
    const u32 payload_size = hdr.u32r();
    const u32 crc = hdr.u32r();
    if (!hdr.ok || version != kParticleEffectVersion || reserved != 0) return false;
    if (static_cast<std::size_t>(payload_size) != size - 16) return false;
    if (particle_effect_crc32(data + 16, payload_size) != crc) return false;

    Reader r;
    r.data = data + 16;
    r.size = payload_size;
    ParticleEffect tmp;
    const u32 emitter_count = r.u32r();
    if (!r.ok || emitter_count > kMaxEffectEmitters) return false;
    tmp.emitters.resize(emitter_count);
    for (u32 i = 0; i < emitter_count; ++i) {
        if (!read_emitter(r, tmp.emitters[i])) return false;
    }
    read_simulation(r, tmp.simulation);
    if (!r.ok || !simulation_valid(tmp.simulation)) return false;
    const u32 field_count = r.u32r();
    if (!r.ok || field_count > kMaxEffectFields) return false;
    tmp.fields.resize(field_count);
    for (u32 i = 0; i < field_count; ++i) {
        if (!read_field(r, tmp.fields[i])) return false;
    }
    if (!r.ok || r.pos != payload_size) return false;
    out = std::move(tmp);
    return true;
}

bool save_particle_effect(const ParticleEffect &effect, const char *path)
{
    if (!path || !*path) return false;
    std::vector<u8> bytes;
    if (!serialize_particle_effect(effect, bytes)) return false;
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(reinterpret_cast<const char *>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
    return f.good();
}

bool load_particle_effect(const char *path, ParticleEffect &out)
{
    if (!path || !*path) return false;
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const std::streamoff len = f.tellg();
    if (len <= 0 || len > static_cast<std::streamoff>(kMaxEffectBytes + 16)) return false;
    std::vector<u8> bytes(static_cast<std::size_t>(len));
    f.seekg(0, std::ios::beg);
    f.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(len));
    if (!f || f.gcount() != static_cast<std::streamsize>(len)) return false;
    return deserialize_particle_effect(bytes.data(), bytes.size(), out);
}

}  // namespace octa::particle
