#include "net/gameplay_bridge.h"
#include "core/math.h"
#include "resource/vfs.h"
#include "security/hash.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>

namespace octa::net {

namespace {

constexpr f32 kPosScale = 100.0f;
constexpr f32 kAngleScale = 10000.0f;
constexpr f32 kStatScale = 100.0f;
constexpr i64 kQOffset = 0x80000000LL;
constexpr i64 kQLimit = 0x3FFFFFFFLL;
constexpr std::size_t kMaxCmdsPerStep = 8;

void wr16(std::vector<u8> &out, u16 v)
{
    out.push_back(static_cast<u8>(v & 0xFFu));
    out.push_back(static_cast<u8>((v >> 8) & 0xFFu));
}

void wr32(std::vector<u8> &out, u32 v)
{
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<u8>((v >> (8 * i)) & 0xFFu));
}

bool rd16(const u8 *data, std::size_t len, std::size_t &pos, u16 &out)
{
    if (len - pos < 2) return false;
    out = static_cast<u16>(static_cast<u16>(data[pos]) | (static_cast<u16>(data[pos + 1]) << 8));
    pos += 2;
    return true;
}

bool rd32(const u8 *data, std::size_t len, std::size_t &pos, u32 &out)
{
    if (len - pos < 4) return false;
    out = 0;
    for (int i = 0; i < 4; ++i) out |= static_cast<u32>(data[pos + i]) << (8 * i);
    pos += 4;
    return true;
}

u32 f32_bits(f32 v)
{
    u32 bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    return bits;
}

f32 bits_f32(u32 bits)
{
    f32 v = 0.0f;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
}

bool read_f32(const u8 *data, std::size_t len, std::size_t &pos, f32 &out)
{
    u32 bits = 0;
    if (!rd32(data, len, pos, bits)) return false;
    out = bits_f32(bits);
    return std::isfinite(out);
}

bool q_fixed(f32 v, f32 scale, u32 &out)
{
    if (!std::isfinite(v)) return false;
    f64 q = std::llround(static_cast<f64>(v) * static_cast<f64>(scale));
    if (q < -kQLimit || q > kQLimit) return false;
    out = static_cast<u32>(static_cast<i64>(q) + kQOffset);
    return true;
}

f32 unq_fixed(u32 enc, f32 scale)
{
    return static_cast<f32>((static_cast<i64>(enc) - kQOffset) / static_cast<f64>(scale));
}

bool q_angle(f32 rad, u32 &out)
{
    if (!std::isfinite(rad)) return false;
    f32 two_pi = 2.0f * kPi;
    while (rad > kPi) rad -= two_pi;
    while (rad < -kPi) rad += two_pi;
    return q_fixed(rad, kAngleScale, out);
}

u32 pack_flags(const gameplay::Combatant &c)
{
    u32 f = (c.alive ? 1u : 0u) | (c.grounded ? 2u : 0u);
    f |= (static_cast<u32>(c.team) & 3u) << 2;
    f |= (c.weapon & 63u) << 4;
    f |= (c.life_sequence & 0x3FFu) << 10;
    return f;
}

struct ParsedActor {
    gameplay::Combatant c{};
    u32 index = 0;
};

bool parse_snapshot(const Snapshot &snap, std::size_t &count,
                    gameplay::GameRules &rules, std::vector<ParsedActor> &actors)
{
    if (snap.fields.empty()) return false;
    u32 raw_count = snap.fields[0];
    if (raw_count == 0 || raw_count > kBridgeMaxActors ||
        raw_count > gameplay::kMaxActors) return false;
    std::size_t expected = kBridgeRuleFields + static_cast<std::size_t>(raw_count) * kBridgeActorFields;
    if (snap.fields.size() < expected || snap.fields.size() > expected + 256 * kBridgeActorFields)
        return false;
    count = raw_count;
    rules.score[0] = static_cast<i32>(snap.fields[1]);
    rules.score[1] = static_cast<i32>(snap.fields[2]);
    rules.kills = snap.fields[3];
    u32 rflags = snap.fields[4];
    rules.team_mode = (rflags & 1u) != 0;
    rules.intermission = (rflags & 2u) != 0;
    rules.score_limit = static_cast<i32>((rflags >> 2) & 0xFFFFu);
    rules.frag_value = nullptr;
    rules.can_spawn = nullptr;
    rules.ctx = nullptr;

    actors.clear();
    actors.reserve(count);
    std::vector<u32> seen_ids;
    seen_ids.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const u32 *f = snap.fields.data() + kBridgeRuleFields + i * kBridgeActorFields;
        u32 flags = f[12];
        u32 team = (flags >> 2) & 3u;
        u32 weapon = (flags >> 4) & 63u;
        if (f[0] == kInvalidHandle || (f[0] & 0xFFu) >= gameplay::kMaxActors ||
            std::find(seen_ids.begin(), seen_ids.end(), f[0]) != seen_ids.end() ||
            team > 2 || weapon > gameplay::kMaxWeapons) return false;
        seen_ids.push_back(f[0]);
        ParsedActor pa;
        pa.index = i;
        pa.c.id = f[0];
        pa.c.pos = {unq_fixed(f[1], kPosScale), unq_fixed(f[2], kPosScale),
                    unq_fixed(f[3], kPosScale)};
        pa.c.vel = {unq_fixed(f[4], kPosScale), unq_fixed(f[5], kPosScale),
                    unq_fixed(f[6], kPosScale)};
        pa.c.yaw = unq_fixed(f[7], kAngleScale);
        pa.c.pitch = unq_fixed(f[8], kAngleScale);
        pa.c.health = unq_fixed(f[9], kStatScale);
        pa.c.armor = unq_fixed(f[10], kStatScale);
        pa.c.alive = (flags & 1u) != 0;
        pa.c.grounded = (flags & 2u) != 0;
        pa.c.team = static_cast<gameplay::Team>(team);
        pa.c.weapon = weapon;
        pa.c.ammo = static_cast<i32>(f[11]);
        pa.c.life_sequence = (flags >> 10) & 0x3FFu;
        if (pa.c.health < 0.0f || pa.c.armor < 0.0f) return false;
        actors.push_back(pa);
    }
    return true;
}

void clear_actors(gameplay::GameplayWorld &world)
{
    std::vector<u32> ids;
    world.each_actor([&](const gameplay::Combatant &c) { ids.push_back(c.id); });
    for (u32 id : ids) world.remove_actor(id);
}

void wr64(std::vector<u8> &out, u64 v)
{
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<u8>((v >> (8 * i)) & 0xFFu));
}

bool rd64(const u8 *data, std::size_t len, std::size_t &pos, u64 &out)
{
    if (len - pos < 8) return false;
    out = 0;
    for (int i = 0; i < 8; ++i) out |= static_cast<u64>(data[pos + i]) << (8 * i);
    pos += 8;
    return true;
}

void wr_i32(std::vector<u8> &out, i32 v) { wr32(out, static_cast<u32>(v)); }

bool rd_i32(const u8 *data, std::size_t len, std::size_t &pos, i32 &out)
{
    u32 v = 0;
    if (!rd32(data, len, pos, v)) return false;
    out = static_cast<i32>(v);
    return true;
}

void wr_f32(std::vector<u8> &out, f32 v) { wr32(out, f32_bits(v)); }

bool encode_bridge_frame(u32 magic, u16 version, u16 auth_version,
                         const std::vector<u8> &payload, std::vector<u8> &out, u64 key)
{
    if (payload.size() > 8u * 1024u * 1024u) return false;
    std::vector<u8> frame;
    frame.reserve(kGameplayWorldHeaderSize + payload.size() +
                  (key ? kGameplayWorldTagSize : 0));
    wr32(frame, magic);
    wr16(frame, key ? auth_version : version);
    wr16(frame, 0);
    wr32(frame, static_cast<u32>(payload.size()));
    wr32(frame, resource::crc32_bytes(payload.data(), payload.size()));
    frame.insert(frame.end(), payload.begin(), payload.end());
    if (key) wr64(frame, security::mac64(payload.data(), payload.size(), key));
    out = std::move(frame);
    return true;
}

bool decode_bridge_frame(u32 magic, u16 version, u16 auth_version, const u8 *data,
                         std::size_t len, std::vector<u8> &payload_out, u16 &version_out,
                         u64 key)
{
    if (!data || len < kGameplayWorldHeaderSize) return false;
    std::size_t pos = 0;
    u32 m = 0, plen = 0, crc = 0;
    u16 ver = 0, reserved = 0;
    if (!rd32(data, len, pos, m) || !rd16(data, len, pos, ver) ||
        !rd16(data, len, pos, reserved) || !rd32(data, len, pos, plen) ||
        !rd32(data, len, pos, crc)) return false;
    if (m != magic || reserved != 0 || plen > 8u * 1024u * 1024u) return false;
    const std::size_t rem = len - pos;
    if (ver == version && key == 0) {
        if (rem != plen) return false;
    } else if (ver == auth_version && key != 0) {
        if (rem != plen + kGameplayWorldTagSize) return false;
        u64 tag = 0;
        std::size_t tpos = pos + plen;
        if (!rd64(data, len, tpos, tag)) return false;
        if (tag != security::mac64(data + pos, plen, key)) return false;
    } else {
        return false;
    }
    if (resource::crc32_bytes(data + pos, plen) != crc) return false;
    payload_out.assign(data + pos, data + pos + plen);
    version_out = ver;
    return true;
}

}  // namespace

std::size_t gameplay_snapshot_field_count(std::size_t max_actors)
{
    max_actors = std::min(max_actors, kBridgeMaxActors);
    return kBridgeRuleFields + max_actors * kBridgeActorFields;
}

bool world_to_snapshot(const gameplay::GameplayWorld &world, Snapshot &out,
                       std::size_t field_count)
{
    std::vector<const gameplay::Combatant *> actors;
    world.each_actor([&](const gameplay::Combatant &c) { actors.push_back(&c); });
    if (actors.size() > kBridgeMaxActors || actors.size() > gameplay::kMaxActors) return false;
    std::sort(actors.begin(), actors.end(),
              [](const gameplay::Combatant *a, const gameplay::Combatant *b) { return a->id < b->id; });

    std::vector<u32> fields;
    fields.reserve(kBridgeRuleFields + actors.size() * kBridgeActorFields);
    fields.push_back(static_cast<u32>(actors.size()));
    const gameplay::GameRules &r = world.rules();
    fields.push_back(static_cast<u32>(r.score[0]));
    fields.push_back(static_cast<u32>(r.score[1]));
    fields.push_back(r.kills);
    fields.push_back((r.team_mode ? 1u : 0u) | (r.intermission ? 2u : 0u) |
                     ((static_cast<u32>(std::max(0, std::min(r.score_limit, 65535))) & 0xFFFFu) << 2));
    for (std::size_t i = 0; i < actors.size(); ++i) {
        const gameplay::Combatant &c = *actors[i];
        u32 bits[8];
        if (!q_fixed(c.pos.x, kPosScale, bits[0]) ||
            !q_fixed(c.pos.y, kPosScale, bits[1]) ||
            !q_fixed(c.pos.z, kPosScale, bits[2]) ||
            !q_fixed(c.vel.x, kPosScale, bits[3]) ||
            !q_fixed(c.vel.y, kPosScale, bits[4]) ||
            !q_fixed(c.vel.z, kPosScale, bits[5]) ||
            !q_angle(c.yaw, bits[6]) || !q_angle(c.pitch, bits[7])) return false;
        u32 hp = 0, ap = 0;
        if (!q_fixed(c.health, kStatScale, hp) || !q_fixed(c.armor, kStatScale, ap)) return false;
        fields.push_back(c.id);
        fields.insert(fields.end(), bits, bits + 8);
        fields.push_back(hp);
        fields.push_back(ap);
        fields.push_back(static_cast<u32>(std::max(0, c.ammo)));
        fields.push_back(pack_flags(c));
    }
    if (field_count != 0) {
        if (field_count < fields.size() || field_count > 4096) return false;
        fields.resize(field_count, 0);
    }
    Snapshot s;
    s.tick = 0;
    s.base_tick = 0;
    std::size_t bytes = (fields.size() + 7) / 8;
    s.mask.assign(bytes, 0xFFu);
    if (bytes > 0) {
        std::size_t rem = fields.size() % 8;
        s.mask.back() = rem ? static_cast<u8>((1u << rem) - 1u) : 0xFFu;
    }
    s.fields = std::move(fields);
    out = std::move(s);
    return true;
}

bool apply_snapshot_to_world(const Snapshot &snap, gameplay::GameplayWorld &world)
{
    std::size_t count = 0;
    gameplay::GameRules rules{};
    std::vector<ParsedActor> actors;
    if (!parse_snapshot(snap, count, rules, actors)) return false;
    for (const auto &pa : actors) {
        if (world.weapon(pa.c.weapon) == nullptr && pa.c.weapon != 0) return false;
    }
    clear_actors(world);
    for (const auto &pa : actors) {
        if (!world.restore_actor(pa.c, pa.c.id)) return false;
    }
    gameplay::GameRules &dst = world.rules();
    dst.score[0] = rules.score[0];
    dst.score[1] = rules.score[1];
    dst.kills = rules.kills;
    dst.deaths = rules.deaths;
    dst.team_mode = rules.team_mode;
    dst.intermission = rules.intermission;
    dst.score_limit = rules.score_limit;
    return true;
}

namespace {

constexpr u32 kSnapshotExtMarker = 0x4F455854u; // "OEXT"

void push_f32(std::vector<u32> &fields, f32 v) { fields.push_back(f32_bits(v)); }

void push_str(std::vector<u32> &fields, const std::string &s)
{
    fields.push_back(static_cast<u32>(s.size()));
    for (std::size_t i = 0; i < s.size(); i += 4) {
        u32 w = 0;
        for (std::size_t k = 0; k < 4 && i + k < s.size(); ++k)
            w |= static_cast<u32>(static_cast<u8>(s[i + k])) << (8 * k);
        fields.push_back(w);
    }
}

struct FieldReader {
    const std::vector<u32> &f;
    std::size_t pos = 0;
    bool read_u32(u32 &out)
    {
        if (pos >= f.size()) return false;
        out = f[pos++];
        return true;
    }
    bool read_f32(f32 &out)
    {
        u32 bits = 0;
        if (!read_u32(bits)) return false;
        out = bits_f32(bits);
        return std::isfinite(out);
    }
    bool read_str(std::string &out)
    {
        u32 n = 0;
        if (!read_u32(n) || n > 128 || n > (f.size() - pos) * 4) return false;
        out.clear();
        std::size_t words = (n + 3) / 4;
        for (std::size_t i = 0; i < words; ++i) {
            u32 w = 0;
            if (!read_u32(w)) return false;
            for (std::size_t k = 0; k < 4 && out.size() < n; ++k)
                out.push_back(static_cast<char>((w >> (8 * k)) & 0xFFu));
        }
        return out.size() == n;
    }
    bool done() const { return pos == f.size(); }
};

}  // namespace

bool world_to_snapshot_ext(const gameplay::GameplayWorld &world, Snapshot &out,
                           const gameplay::AiBrain *ai)
{
    Snapshot base;
    if (!world_to_snapshot(world, base)) return false;
    std::vector<u32> fields = base.fields;
    fields.push_back(kSnapshotExtMarker);
    push_f32(fields, world.rules().respawn_delay);
    fields.push_back(world.weapon_count());
    for (u32 id = 1; id <= world.weapon_count(); ++id) {
        const gameplay::WeaponSpec &w = *world.weapon(id);
        push_str(fields, w.name ? w.name : "");
        fields.push_back(static_cast<u32>(w.mode));
        push_f32(fields, w.damage);
        push_f32(fields, w.cooldown);
        push_f32(fields, w.spread);
        push_f32(fields, w.speed);
        push_f32(fields, w.range);
        push_f32(fields, w.blast_radius);
        push_f32(fields, w.knockback);
        push_f32(fields, w.projectile_ttl);
        push_f32(fields, w.reload_time);
        push_f32(fields, w.self_damage_scale);
        fields.push_back(static_cast<u32>(w.rays));
        fields.push_back(static_cast<u32>(w.magazine));
    }
    const std::vector<gameplay::Projectile> &projs = world.projectiles();
    if (projs.size() > gameplay::kMaxProjectiles) return false;
    fields.push_back(static_cast<u32>(projs.size()));
    for (const gameplay::Projectile &p : projs) {
        fields.push_back(p.owner);
        fields.push_back(p.owner_seq);
        fields.push_back(p.weapon);
        push_f32(fields, p.pos.x);
        push_f32(fields, p.pos.y);
        push_f32(fields, p.pos.z);
        push_f32(fields, p.vel.x);
        push_f32(fields, p.vel.y);
        push_f32(fields, p.vel.z);
        push_f32(fields, p.damage);
        push_f32(fields, p.blast_radius);
        push_f32(fields, p.knockback);
        push_f32(fields, p.ttl);
        fields.push_back(static_cast<u32>(p.bounces));
        fields.push_back(p.active ? 1u : 0u);
    }
    const std::vector<gameplay::AiAgent> *agents = ai ? &ai->agents() : nullptr;
    fields.push_back(agents ? static_cast<u32>(agents->size()) : 0u);
    if (agents) {
        for (const gameplay::AiAgent &a : *agents) {
            fields.push_back(a.actor_id);
            push_f32(fields, a.skill.sight_min);
            push_f32(fields, a.skill.sight_max);
            push_f32(fields, a.skill.fov_x);
            push_f32(fields, a.skill.fov_y);
            push_f32(fields, a.skill.aim_error);
            push_f32(fields, a.skill.turn_rate);
            push_f32(fields, a.skill.memory);
            push_f32(fields, a.skill.attack_range);
            push_f32(fields, a.skill.interest_range);
            fields.push_back(a.target_id);
            push_f32(fields, a.memory_timer);
            push_f32(fields, a.aim_yaw);
            push_f32(fields, a.aim_pitch);
            push_f32(fields, a.aim_skew);
            push_f32(fields, a.skew_timer);
            push_f32(fields, a.think_timer);
            push_f32(fields, a.patrol_timer);
            fields.push_back(static_cast<u32>(a.stack.size()));
            for (const gameplay::AiStateFrame &f : a.stack) {
                fields.push_back(static_cast<u32>(f.state));
                fields.push_back(f.target_id);
                fields.push_back(f.target_node);
                push_f32(fields, f.timer);
            }
            fields.push_back(static_cast<u32>(a.route.size()));
            for (u32 n : a.route) fields.push_back(n);
            fields.push_back(static_cast<u32>(a.avoid.entries.size()));
            for (const auto &e : a.avoid.entries) {
                fields.push_back(e.first);
                push_f32(fields, e.second);
            }
        }
    }
    if (fields.size() > kMaxSnapshotFields) return false;
    Snapshot s = base;
    s.fields = std::move(fields);
    const std::size_t bytes = (s.fields.size() + 7) / 8;
    s.mask.assign(bytes, 0xFFu);
    if (bytes > 0) {
        const std::size_t rem = s.fields.size() % 8;
        s.mask.back() = rem ? static_cast<u8>((1u << rem) - 1u) : 0xFFu;
    }
    out = std::move(s);
    return true;
}

bool apply_snapshot_ext(const Snapshot &snap, gameplay::GameplayWorld &world,
                        gameplay::AiBrain *ai)
{
    if (snap.fields.empty() || snap.fields[0] == 0 ||
        snap.fields[0] > kBridgeMaxActors) return false;
    const std::size_t base_len =
        kBridgeRuleFields + static_cast<std::size_t>(snap.fields[0]) * kBridgeActorFields;
    if (snap.fields.size() < base_len + 3) return false;
    FieldReader rd{snap.fields, base_len};
    u32 marker = 0;
    f32 respawn_delay = 0.0f;
    if (!rd.read_u32(marker) || marker != kSnapshotExtMarker ||
        !rd.read_f32(respawn_delay)) return false;
    u32 wcount = 0, pcount = 0, ai_count = 0;
    if (!rd.read_u32(wcount) || wcount > gameplay::kMaxWeapons) return false;
    std::vector<std::pair<gameplay::WeaponSpec, std::string>> weapons;
    weapons.reserve(wcount);
    for (u32 i = 0; i < wcount; ++i) {
        gameplay::WeaponSpec w;
        std::string name;
        if (!rd.read_str(name) || !rd.read_u32(marker) ||
            marker > static_cast<u32>(gameplay::FireMode::Bouncer)) return false;
        w.mode = static_cast<gameplay::FireMode>(marker);
        if (!rd.read_f32(w.damage) || !rd.read_f32(w.cooldown) || !rd.read_f32(w.spread) ||
            !rd.read_f32(w.speed) || !rd.read_f32(w.range) || !rd.read_f32(w.blast_radius) ||
            !rd.read_f32(w.knockback) || !rd.read_f32(w.projectile_ttl) ||
            !rd.read_f32(w.reload_time) || !rd.read_f32(w.self_damage_scale)) return false;
        u32 rays = 0, mag = 0;
        if (!rd.read_u32(rays) || !rd.read_u32(mag)) return false;
        w.rays = static_cast<i32>(rays);
        w.magazine = static_cast<i32>(mag);
        w.name = name.c_str();
        weapons.emplace_back(w, std::move(name));
    }
    if (!rd.read_u32(pcount) || pcount > gameplay::kMaxProjectiles) return false;
    std::vector<gameplay::Projectile> projs;
    projs.reserve(pcount);
    for (u32 i = 0; i < pcount; ++i) {
        gameplay::Projectile p;
        if (!rd.read_u32(p.owner) || !rd.read_u32(p.owner_seq) || !rd.read_u32(p.weapon) ||
            !rd.read_f32(p.pos.x) || !rd.read_f32(p.pos.y) || !rd.read_f32(p.pos.z) ||
            !rd.read_f32(p.vel.x) || !rd.read_f32(p.vel.y) || !rd.read_f32(p.vel.z) ||
            !rd.read_f32(p.damage) || !rd.read_f32(p.blast_radius) || !rd.read_f32(p.knockback) ||
            !rd.read_f32(p.ttl)) return false;
        u32 bounces = 0, active = 0;
        if (!rd.read_u32(bounces) || !rd.read_u32(active)) return false;
        p.bounces = static_cast<i32>(bounces);
        p.active = active != 0;
        projs.push_back(p);
    }
    if (!rd.read_u32(ai_count) || ai_count > gameplay::kMaxActors) return false;
    std::vector<gameplay::AiAgent> agents;
    agents.reserve(ai_count);
    for (u32 i = 0; i < ai_count; ++i) {
        gameplay::AiAgent a;
        a.stack.clear();
        if (!rd.read_u32(a.actor_id) || a.actor_id == 0) return false;
        if (!rd.read_f32(a.skill.sight_min) || !rd.read_f32(a.skill.sight_max) ||
            !rd.read_f32(a.skill.fov_x) || !rd.read_f32(a.skill.fov_y) ||
            !rd.read_f32(a.skill.aim_error) || !rd.read_f32(a.skill.turn_rate) ||
            !rd.read_f32(a.skill.memory) || !rd.read_f32(a.skill.attack_range) ||
            !rd.read_f32(a.skill.interest_range) || !rd.read_u32(a.target_id) ||
            !rd.read_f32(a.memory_timer) || !rd.read_f32(a.aim_yaw) || !rd.read_f32(a.aim_pitch) ||
            !rd.read_f32(a.aim_skew) || !rd.read_f32(a.skew_timer) || !rd.read_f32(a.think_timer) ||
            !rd.read_f32(a.patrol_timer)) return false;
        u32 stack_n = 0, route_n = 0, avoid_n = 0;
        if (!rd.read_u32(stack_n) || stack_n > 64) return false;
        for (u32 k = 0; k < stack_n; ++k) {
            gameplay::AiStateFrame f;
            u32 st = 0;
            if (!rd.read_u32(st) || st > static_cast<u32>(gameplay::AiState::Defend) ||
                !rd.read_u32(f.target_id) || !rd.read_u32(f.target_node) || !rd.read_f32(f.timer))
                return false;
            f.state = static_cast<gameplay::AiState>(st);
            a.stack.push_back(f);
        }
        if (!rd.read_u32(route_n) || route_n > 1024) return false;
        for (u32 k = 0; k < route_n; ++k) {
            u32 n = 0;
            if (!rd.read_u32(n)) return false;
            a.route.push_back(n);
        }
        if (!rd.read_u32(avoid_n) || avoid_n > 1024) return false;
        for (u32 k = 0; k < avoid_n; ++k) {
            u32 n = 0;
            f32 r = 0.0f;
            if (!rd.read_u32(n) || !rd.read_f32(r)) return false;
            a.avoid.add(n, r);
        }
        agents.push_back(std::move(a));
    }
    if (!rd.done()) return false;

    Snapshot base = snap;
    base.fields.resize(base_len);
    base.mask.assign((base_len + 7) / 8, 0xFFu);
    if (base_len % 8) base.mask.back() = static_cast<u8>((1u << (base_len % 8)) - 1u);
    gameplay::GameplayWorld rebuilt;
    for (const auto &ew : weapons) {
        u32 id = rebuilt.add_weapon(ew.first);
        if (id == kInvalidHandle) return false;
        if (!ew.second.empty() && !rebuilt.set_weapon_name(id, ew.second)) return false;
    }
    if (!apply_snapshot_to_world(base, rebuilt)) return false;
    rebuilt.rules().respawn_delay = respawn_delay;
    rebuilt.set_projectiles(std::move(projs));
    world = std::move(rebuilt);
    if (ai) ai->set_agents(std::move(agents));
    return true;
}

bool encode_gameplay_world(const gameplay::GameplayWorld &world, std::vector<u8> &out,
                           u64 mac_key)
{
    std::vector<const gameplay::Combatant *> actors;
    world.each_actor([&](const gameplay::Combatant &c) { actors.push_back(&c); });
    if (actors.size() > gameplay::kMaxActors ||
        world.weapon_count() > gameplay::kMaxWeapons) return false;
    std::sort(actors.begin(), actors.end(),
              [](const gameplay::Combatant *a, const gameplay::Combatant *b) { return a->id < b->id; });

    std::vector<u8> payload;
    wr32(payload, static_cast<u32>(actors.size()));
    for (const gameplay::Combatant *p : actors) {
        const gameplay::Combatant &c = *p;
        wr32(payload, c.id);
        const f32 vals[] = {c.pos.x, c.pos.y, c.pos.z, c.vel.x, c.vel.y, c.vel.z,
                            c.yaw, c.pitch, c.radius, c.height, c.eye_height,
                            c.health, c.max_health, c.armor, c.max_armor, c.armor_ratio,
                            c.cooldown, c.reload, c.respawn_timer,
                            c.intent.forward, c.intent.strafe,
                            c.intent.yaw_rate, c.intent.pitch_rate};
        for (f32 v : vals) {
            if (!std::isfinite(v)) return false;
            wr32(payload, f32_bits(v));
        }
        payload.push_back(c.alive ? 1 : 0);
        payload.push_back(c.grounded ? 1 : 0);
        payload.push_back(static_cast<u8>(c.team));
        payload.push_back(c.intent.jump ? 1 : 0);
        payload.push_back(c.intent.firing ? 1 : 0);
        wr32(payload, c.weapon);
        wr32(payload, static_cast<u32>(c.ammo));
        wr32(payload, c.life_sequence);
    }
    const gameplay::GameRules &r = world.rules();
    payload.push_back(r.team_mode ? 1 : 0);
    payload.push_back(r.intermission ? 1 : 0);
    wr32(payload, static_cast<u32>(r.score_limit));
    wr32(payload, static_cast<u32>(r.score[0]));
    wr32(payload, static_cast<u32>(r.score[1]));
    wr32(payload, r.kills);
    wr32(payload, r.deaths);

    wr32(payload, world.weapon_count());
    for (u32 id = 1; id <= world.weapon_count(); ++id) {
        const gameplay::WeaponSpec &w = *world.weapon(id);
        const std::string name = w.name ? w.name : "";
        if (name.size() > 128) return false;
        wr32(payload, static_cast<u32>(name.size()));
        payload.insert(payload.end(), name.begin(), name.end());
        payload.push_back(static_cast<u8>(w.mode));
        const f32 wf[] = {w.damage, w.cooldown, w.spread, w.speed, w.range,
                          w.blast_radius, w.knockback, w.projectile_ttl,
                          w.reload_time, w.self_damage_scale};
        for (f32 v : wf) {
            if (!std::isfinite(v)) return false;
            wr_f32(payload, v);
        }
        wr_i32(payload, w.rays);
        wr_i32(payload, w.magazine);
    }
    const std::vector<gameplay::Projectile> &projs = world.projectiles();
    if (projs.size() > gameplay::kMaxProjectiles) return false;
    wr32(payload, static_cast<u32>(projs.size()));
    for (const gameplay::Projectile &p : projs) {
        wr32(payload, p.owner);
        wr32(payload, p.owner_seq);
        wr32(payload, p.weapon);
        const f32 pf[] = {p.pos.x, p.pos.y, p.pos.z, p.vel.x, p.vel.y, p.vel.z,
                          p.damage, p.blast_radius, p.knockback, p.ttl};
        for (f32 v : pf) {
            if (!std::isfinite(v)) return false;
            wr_f32(payload, v);
        }
        wr_i32(payload, p.bounces);
        payload.push_back(p.active ? 1 : 0);
    }
    if (!std::isfinite(r.respawn_delay)) return false;
    wr_f32(payload, r.respawn_delay);
    return encode_bridge_frame(kGameplayWorldMagic, kGameplayWorldVersion,
                               kGameplayWorldAuthVersion, payload, out, mac_key);
}

bool decode_gameplay_world(const u8 *data, std::size_t len, gameplay::GameplayWorld &world,
                           u64 mac_key)
{
    std::vector<u8> payload;
    u16 ver = 0;
    if (!decode_bridge_frame(kGameplayWorldMagic, kGameplayWorldVersion,
                             kGameplayWorldAuthVersion, data, len, payload, ver, mac_key))
        return false;
    const u8 *p = payload.data();
    std::size_t left = payload.size();
    std::size_t q = 0;
    u32 count = 0;
    if (!rd32(p, left, q, count) || count > gameplay::kMaxActors) return false;
    std::vector<gameplay::Combatant> actors;
    actors.reserve(count);
    for (u32 i = 0; i < count; ++i) {
        gameplay::Combatant c;
        if (!rd32(p, left, q, c.id)) return false;
        f32 vals[23];
        for (f32 &v : vals) if (!read_f32(p, left, q, v)) return false;
        c.pos = {vals[0], vals[1], vals[2]};
        c.vel = {vals[3], vals[4], vals[5]};
        c.yaw = vals[6]; c.pitch = vals[7];
        c.radius = vals[8]; c.height = vals[9]; c.eye_height = vals[10];
        c.health = vals[11]; c.max_health = vals[12];
        c.armor = vals[13]; c.max_armor = vals[14]; c.armor_ratio = vals[15];
        c.cooldown = vals[16]; c.reload = vals[17]; c.respawn_timer = vals[18];
        c.intent.forward = vals[19]; c.intent.strafe = vals[20];
        c.intent.yaw_rate = vals[21]; c.intent.pitch_rate = vals[22];
        if (left - q < 5) return false;
        c.alive = p[q++] != 0;
        c.grounded = p[q++] != 0;
        u8 team = p[q++];
        if (team > 2) return false;
        c.team = static_cast<gameplay::Team>(team);
        c.intent.jump = p[q++] != 0;
        c.intent.firing = p[q++] != 0;
        u32 weapon = 0, ammo_u = 0, seq = 0;
        if (!rd32(p, left, q, weapon) || !rd32(p, left, q, ammo_u) ||
            !rd32(p, left, q, seq)) return false;
        if (weapon > gameplay::kMaxWeapons || ammo_u > 0x7FFFFFFFu) return false;
        c.weapon = weapon;
        c.ammo = static_cast<i32>(ammo_u);
        c.life_sequence = seq;
        actors.push_back(c);
    }
    gameplay::GameRules rules{};
    u32 sl = 0, s0 = 0, s1 = 0;
    if (left - q < 2) return false;
    rules.team_mode = p[q++] != 0;
    rules.intermission = p[q++] != 0;
    if (!rd32(p, left, q, sl) || !rd32(p, left, q, s0) ||
        !rd32(p, left, q, s1) || !rd32(p, left, q, rules.kills) ||
        !rd32(p, left, q, rules.deaths)) return false;
    if (ver == 1) {
        if (q != left) return false;
    } else {
        u32 wcount = 0;
        if (!rd32(p, left, q, wcount) || wcount > gameplay::kMaxWeapons) return false;
        std::vector<std::pair<gameplay::WeaponSpec, std::string>> weapons;
        weapons.reserve(wcount);
        for (u32 i = 0; i < wcount; ++i) {
            u32 nlen = 0;
            u8 mode = 0;
            if (!rd32(p, left, q, nlen) || nlen > 128 || nlen > left - q) return false;
            std::string name(reinterpret_cast<const char *>(p + q), nlen);
            q += nlen;
            if (left - q < 1) return false;
            mode = p[q++];
            if (mode > static_cast<u8>(gameplay::FireMode::Bouncer)) return false;
            gameplay::WeaponSpec w;
            w.name = name.c_str();
            w.mode = static_cast<gameplay::FireMode>(mode);
            f32 wf[10];
            for (f32 &v : wf) if (!read_f32(p, left, q, v)) return false;
            w.damage = wf[0]; w.cooldown = wf[1]; w.spread = wf[2];
            w.speed = wf[3]; w.range = wf[4]; w.blast_radius = wf[5];
            w.knockback = wf[6]; w.projectile_ttl = wf[7];
            w.reload_time = wf[8]; w.self_damage_scale = wf[9];
            if (!rd_i32(p, left, q, w.rays) || !rd_i32(p, left, q, w.magazine)) return false;
            weapons.emplace_back(w, std::move(name));
        }
        u32 pcount = 0;
        if (!rd32(p, left, q, pcount) || pcount > gameplay::kMaxProjectiles) return false;
        std::vector<gameplay::Projectile> projs;
        projs.reserve(pcount);
        for (u32 i = 0; i < pcount; ++i) {
            gameplay::Projectile pr;
            if (!rd32(p, left, q, pr.owner) || !rd32(p, left, q, pr.owner_seq) ||
                !rd32(p, left, q, pr.weapon)) return false;
            f32 pf[10];
            for (f32 &v : pf) if (!read_f32(p, left, q, v)) return false;
            pr.pos = {pf[0], pf[1], pf[2]};
            pr.vel = {pf[3], pf[4], pf[5]};
            pr.damage = pf[6]; pr.blast_radius = pf[7]; pr.knockback = pf[8]; pr.ttl = pf[9];
            if (!rd_i32(p, left, q, pr.bounces) || left - q < 1) return false;
            pr.active = p[q++] != 0;
            projs.push_back(pr);
        }
        if (!read_f32(p, left, q, rules.respawn_delay) || q != left) return false;
        if (world.weapon_count() != 0) {
            if (world.weapon_count() != wcount) return false;
        } else {
            for (const auto &ew : weapons) {
                u32 id = world.add_weapon(ew.first);
                if (id == kInvalidHandle) return false;
                if (!ew.second.empty() && !world.set_weapon_name(id, ew.second)) return false;
            }
        }
        world.set_projectiles(std::move(projs));
    }
    rules.score_limit = static_cast<i32>(sl);
    rules.score[0] = static_cast<i32>(s0);
    rules.score[1] = static_cast<i32>(s1);

    clear_actors(world);
    for (const auto &c : actors) {
        if (!world.restore_actor(c, c.id)) return false;
    }
    gameplay::GameRules &dst = world.rules();
    dst.team_mode = rules.team_mode;
    dst.intermission = rules.intermission;
    dst.score_limit = rules.score_limit;
    dst.respawn_delay = rules.respawn_delay;
    dst.score[0] = rules.score[0];
    dst.score[1] = rules.score[1];
    dst.kills = rules.kills;
    dst.deaths = rules.deaths;
    return true;
}

bool encode_ai_brain(const gameplay::AiBrain &brain, std::vector<u8> &out, u64 mac_key)
{
    const std::vector<gameplay::AiAgent> &agents = brain.agents();
    if (agents.size() > gameplay::kMaxActors) return false;
    std::vector<u8> payload;
    wr32(payload, static_cast<u32>(agents.size()));
    for (const gameplay::AiAgent &a : agents) {
        wr32(payload, a.actor_id);
        const f32 sk[] = {a.skill.sight_min, a.skill.sight_max, a.skill.fov_x,
                          a.skill.fov_y, a.skill.aim_error, a.skill.turn_rate,
                          a.skill.memory, a.skill.attack_range, a.skill.interest_range};
        for (f32 v : sk) {
            if (!std::isfinite(v)) return false;
            wr_f32(payload, v);
        }
        wr32(payload, a.target_id);
        const f32 vals[] = {a.memory_timer, a.aim_yaw, a.aim_pitch, a.aim_skew,
                            a.skew_timer, a.think_timer, a.patrol_timer};
        for (f32 v : vals) {
            if (!std::isfinite(v)) return false;
            wr_f32(payload, v);
        }
        if (a.stack.size() > 64 || a.route.size() > 1024 ||
            a.avoid.entries.size() > 1024) return false;
        wr32(payload, static_cast<u32>(a.stack.size()));
        for (const gameplay::AiStateFrame &f : a.stack) {
            if (!std::isfinite(f.timer)) return false;
            payload.push_back(static_cast<u8>(f.state));
            wr32(payload, f.target_id);
            wr32(payload, f.target_node);
            wr_f32(payload, f.timer);
        }
        wr32(payload, static_cast<u32>(a.route.size()));
        for (u32 n : a.route) wr32(payload, n);
        wr32(payload, static_cast<u32>(a.avoid.entries.size()));
        for (const auto &e : a.avoid.entries) {
            if (!std::isfinite(e.second)) return false;
            wr32(payload, e.first);
            wr_f32(payload, e.second);
        }
    }
    return encode_bridge_frame(kAiBrainMagic, 1, 2, payload, out, mac_key);
}

bool decode_ai_brain(const u8 *data, std::size_t len, gameplay::AiBrain &brain, u64 mac_key)
{
    std::vector<u8> payload;
    u16 ver = 0;
    if (!decode_bridge_frame(kAiBrainMagic, 1, 2, data, len, payload, ver, mac_key))
        return false;
    const u8 *p = payload.data();
    std::size_t left = payload.size();
    std::size_t q = 0;
    u32 count = 0;
    if (!rd32(p, left, q, count) || count > gameplay::kMaxActors) return false;
    std::vector<gameplay::AiAgent> agents;
    agents.reserve(count);
    for (u32 i = 0; i < count; ++i) {
        gameplay::AiAgent a;
        a.stack.clear();
        if (!rd32(p, left, q, a.actor_id) || a.actor_id == 0 ||
            (i > 0 && a.actor_id == agents.back().actor_id)) return false;
        f32 sk[9];
        for (f32 &v : sk) if (!read_f32(p, left, q, v)) return false;
        a.skill.sight_min = sk[0]; a.skill.sight_max = sk[1];
        a.skill.fov_x = sk[2]; a.skill.fov_y = sk[3];
        a.skill.aim_error = sk[4]; a.skill.turn_rate = sk[5];
        a.skill.memory = sk[6]; a.skill.attack_range = sk[7];
        a.skill.interest_range = sk[8];
        if (!rd32(p, left, q, a.target_id)) return false;
        f32 vals[7];
        for (f32 &v : vals) if (!read_f32(p, left, q, v)) return false;
        a.memory_timer = vals[0]; a.aim_yaw = vals[1]; a.aim_pitch = vals[2];
        a.aim_skew = vals[3]; a.skew_timer = vals[4];
        a.think_timer = vals[5]; a.patrol_timer = vals[6];
        u32 stack_n = 0, route_n = 0, avoid_n = 0;
        if (!rd32(p, left, q, stack_n) || stack_n > 64) return false;
        for (u32 k = 0; k < stack_n; ++k) {
            if (left - q < 1) return false;
            u8 st = p[q++];
            if (st > static_cast<u8>(gameplay::AiState::Defend)) return false;
            gameplay::AiStateFrame f;
            f.state = static_cast<gameplay::AiState>(st);
            if (!rd32(p, left, q, f.target_id) || !rd32(p, left, q, f.target_node) ||
                !read_f32(p, left, q, f.timer)) return false;
            a.stack.push_back(f);
        }
        if (!rd32(p, left, q, route_n) || route_n > 1024 ||
            route_n > (left - q) / 4) return false;
        a.route.reserve(route_n);
        for (u32 k = 0; k < route_n; ++k) {
            u32 n = 0;
            if (!rd32(p, left, q, n)) return false;
            a.route.push_back(n);
        }
        if (!rd32(p, left, q, avoid_n) || avoid_n > 1024 ||
            avoid_n > (left - q) / 8) return false;
        for (u32 k = 0; k < avoid_n; ++k) {
            u32 n = 0;
            f32 r = 0.0f;
            if (!rd32(p, left, q, n) || !read_f32(p, left, q, r)) return false;
            a.avoid.add(n, r);
        }
        agents.push_back(std::move(a));
    }
    if (q != left) return false;
    brain.set_agents(std::move(agents));
    return true;
}

bool validate_gameplay_input(u32 peer_id, const InputCommand &cmd)
{
    return peer_id != 0 && peer_id <= kMaxPeers &&
           cmd.move_x <= 255u && cmd.move_y <= 255u && cmd.buttons <= 0xFFFFu;
}

void input_to_intent(const InputCommand &cmd, gameplay::MoveIntent &out)
{
    out.forward = (static_cast<i32>(cmd.move_y > 255u ? 255u : cmd.move_y) - 128) / 127.0f;
    out.strafe = (static_cast<i32>(cmd.move_x > 255u ? 255u : cmd.move_x) - 128) / 127.0f;
    out.jump = (cmd.buttons & 1u) != 0;
    out.firing = (cmd.buttons & 2u) != 0;
    f32 turn = ((cmd.buttons & 8u) ? 1.0f : 0.0f) - ((cmd.buttons & 4u) ? 1.0f : 0.0f);
    f32 look = ((cmd.buttons & 32u) ? 1.0f : 0.0f) - ((cmd.buttons & 16u) ? 1.0f : 0.0f);
    out.yaw_rate = turn * 1.5f;
    out.pitch_rate = look * 1.2f;
}

void intent_to_input(u32 seq, u32 tick, const gameplay::MoveIntent &intent, InputCommand &out)
{
    auto quant = [](f32 v) -> u32 {
        f32 c = v < -1.0f ? -1.0f : (v > 1.0f ? 1.0f : v);
        return static_cast<u32>(std::lround(c * 127.0f) + 128);
    };
    out.sequence = seq;
    out.tick = tick;
    out.move_x = quant(intent.strafe);
    out.move_y = quant(intent.forward);
    u32 bits = (intent.jump ? 1u : 0u) | (intent.firing ? 2u : 0u);
    if (intent.yaw_rate < -0.1f) bits |= 4u;
    if (intent.yaw_rate > 0.1f) bits |= 8u;
    if (intent.pitch_rate < -0.1f) bits |= 16u;
    if (intent.pitch_rate > 0.1f) bits |= 32u;
    out.buttons = bits;
}

SnapshotJitterBuffer::SnapshotJitterBuffer(f64 target_delay_sec)
    : target_delay_(std::isfinite(target_delay_sec) && target_delay_sec >= 0.0
                        ? target_delay_sec : 0.1)
{
}

void SnapshotJitterBuffer::set_target_delay(f64 delay_sec)
{
    if (std::isfinite(delay_sec) && delay_sec >= 0.0) target_delay_ = delay_sec;
}

bool SnapshotJitterBuffer::push(const Snapshot &snap, f64 now)
{
    if (!std::isfinite(now) || snap.fields.empty()) return false;
    if (!items_.empty() && snap.tick <= items_.back().snap.tick) {
        ++dropped_;
        return false;
    }
    while (items_.size() > 1 && now - items_.front().arrival > target_delay_ + 1.0)
        items_.erase(items_.begin());
    if (items_.size() >= 128) items_.erase(items_.begin());
    items_.push_back(Item{now, snap});
    return true;
}

bool SnapshotJitterBuffer::sample(f64 now, Snapshot &out) const
{
    if (items_.empty() || !std::isfinite(now)) return false;
    const f64 play = now - target_delay_;
    std::size_t idx = 0;
    bool found = false;
    for (std::size_t i = 0; i < items_.size(); ++i) {
        if (items_[i].arrival <= play) {
            idx = i;
            found = true;
        } else {
            break;
        }
    }
    if (!found) return false;
    const Snapshot &a = items_[idx].snap;
    if (idx + 1 < items_.size()) {
        const Snapshot &b = items_[idx + 1].snap;
        const f64 span = items_[idx + 1].arrival - items_[idx].arrival;
        if (span > 0.0 && a.fields.size() == b.fields.size() && a.mask == b.mask) {
            const f64 alpha = (play - items_[idx].arrival) / span;
            Snapshot s = a;
            for (std::size_t k = 0; k < a.fields.size(); ++k) {
                const f64 v = static_cast<f64>(a.fields[k]) +
                              (static_cast<f64>(b.fields[k]) - static_cast<f64>(a.fields[k])) *
                                  alpha;
                s.fields[k] = static_cast<u32>(std::llround(v));
            }
            out = std::move(s);
            return true;
        }
    }
    out = a;
    return true;
}

void SnapshotJitterBuffer::reset()
{
    items_.clear();
    dropped_ = 0;
}

void SnapshotHistory::push(const Snapshot &snap)
{
    if (!items_.empty() && snap.tick <= items_.back().tick) return;
    if (items_.size() >= 64) items_.erase(items_.begin());
    items_.push_back(snap);
}

bool SnapshotHistory::find(u32 tick, Snapshot &out) const
{
    auto it = std::lower_bound(items_.begin(), items_.end(), tick,
                               [](const Snapshot &s, u32 t) { return s.tick < t; });
    if (it == items_.end() || it->tick != tick) return false;
    out = *it;
    return true;
}

void SnapshotHistory::clear()
{
    items_.clear();
}

GameplayAuthority::GameplayAuthority(std::size_t max_actors, f32 fixed_dt)
    : authority_(gameplay_snapshot_field_count(max_actors))
{
    max_actors_ = std::min(max_actors, kBridgeMaxActors);
    fixed_dt_ = std::isfinite(fixed_dt) && fixed_dt > 0.0f
                    ? std::min(fixed_dt, 0.25f) : 1.0f / 30.0f;
    authority_.hooks.validate_input = [this](u32 peer, const InputCommand &cmd) {
        return hooks.validate_input ? hooks.validate_input(peer, cmd)
                                    : validate_gameplay_input(peer, cmd);
    };
    authority_.hooks.step_simulation = [this](u32 tick, const std::vector<InputCommand> &cmds,
                                              const Snapshot &base) {
        return simulate(tick, cmds, base);
    };
}

Snapshot GameplayAuthority::simulate(u32 tick, const std::vector<InputCommand> &cmds,
                                     const Snapshot &base) const
{
    if (hooks.step_simulation) return hooks.step_simulation(tick, cmds, base);
    gameplay::GameplayWorld sim = world_;
    if (!apply_snapshot_to_world(base, sim)) return base;
    std::size_t steps = cmds.empty() ? 1 : std::min(cmds.size(), kMaxCmdsPerStep);
    for (std::size_t s = 0; s < steps; ++s) {
        std::vector<u32> ids;
        sim.each_actor([&](const gameplay::Combatant &c) { ids.push_back(c.id); });
        std::vector<gameplay::Combatant *> list;
        for (u32 id : ids) {
            if (gameplay::Combatant *c = sim.actor(id)) list.push_back(c);
        }
        for (const InputCommand &cmd : cmds) {
            if (list.empty()) break;
            std::size_t idx = (cmd.peer_id ? cmd.peer_id - 1 : s) % list.size();
            gameplay::MoveIntent intent;
            input_to_intent(cmd, intent);
            list[idx]->intent = intent;
        }
        for (gameplay::Combatant *c : list) {
            if (c->alive) gameplay::step_movement(*c, c->intent, fixed_dt_, sim.collision());
        }
        sim.update(fixed_dt_);
    }
    Snapshot out;
    if (!world_to_snapshot(sim, out, authority_.field_count())) return base;
    out.tick = tick;
    out.base_tick = tick > 0 ? tick - 1 : 0;
    return out;
}

Status GameplayAuthority::submit_input(u32 peer_id, const InputCommand &cmd)
{
    return authority_.submit_input(peer_id, cmd);
}

Status GameplayAuthority::step(u32 tick)
{
    Status st = authority_.step(tick);
    if (st != Status::Ok) return st;
    st = sync_to_world();
    if (st == Status::Ok) history_.push(authority_.snapshot());
    return st;
}

Status GameplayAuthority::sync_from_world()
{
    Snapshot snap;
    if (!world_to_snapshot(world_, snap, authority_.field_count())) return Status::InvalidArgument;
    Status st = authority_.restore(snap);
    if (st == Status::Ok) {
        history_.clear();
        history_.push(authority_.snapshot());
    }
    return st;
}

Status GameplayAuthority::sync_to_world()
{
    if (!apply_snapshot_to_world(authority_.snapshot(), world_)) return Status::InvalidArgument;
    return Status::Ok;
}

Status GameplayAuthority::predict(u32 tick, const InputCommand &cmd, Snapshot &out) const
{
    if (!validate_gameplay_input(1, cmd)) return Status::BadPacket;
    if (hooks.validate_input && !hooks.validate_input(1, cmd)) return Status::BadPacket;
    return authority_.predict(tick, cmd, out);
}

Status GameplayAuthority::reconcile(const Snapshot &authoritative,
                                    const std::vector<InputCommand> &unacked_inputs,
                                    Snapshot &corrected_out, u32 &mismatches) const
{
    Status st = authority_.reconcile(authoritative, unacked_inputs, corrected_out, mismatches);
    if (st == Status::Ok && hooks.on_reconcile) hooks.on_reconcile(authoritative, corrected_out);
    return st;
}

Status GameplayAuthority::restore(const Snapshot &snap)
{
    Snapshot fixed = snap;
    if (fixed.fields.size() > authority_.field_count()) return Status::InvalidArgument;
    fixed.fields.resize(authority_.field_count(), 0);
    Status st = authority_.restore(fixed);
    if (st != Status::Ok) return st;
    st = sync_to_world();
    if (st == Status::Ok) {
        history_.clear();
        history_.push(authority_.snapshot());
    }
    return st;
}

Status GameplayAuthority::rewind_and_replay(u32 from_tick,
                                            const std::vector<InputCommand> &cmds,
                                            Snapshot &out) const
{
    Snapshot base;
    if (!history_.find(from_tick, base)) return Status::InvalidArgument;
    out = simulate(base.tick + 1, cmds, base);
    return Status::Ok;
}

bool GameplayAuthority::export_state(WorldState &out) const
{
    Snapshot ext;
    if (!world_to_snapshot_ext(world_, ext, &ai_brain_)) return false;
    ext.tick = authority_.snapshot().tick;
    std::vector<u8> sblob, wblob, ablob;
    if (!encode_snapshot_blob(ext, sblob, mac_key) ||
        !encode_gameplay_world(world_, wblob, mac_key) ||
        !encode_ai_brain(ai_brain_, ablob, mac_key)) return false;
    WorldState s;
    s.tick = ext.tick;
    s.put(kBridgeSnapshotKey, std::move(sblob));
    s.put(kBridgeWorldKey, std::move(wblob));
    s.put(kBridgeAiBrainKey, std::move(ablob));
    out = std::move(s);
    return true;
}

bool GameplayAuthority::import_state(const WorldState &in)
{
    const std::vector<u8> *sblob = in.find(kBridgeSnapshotKey);
    const std::vector<u8> *wblob = in.find(kBridgeWorldKey);
    const std::vector<u8> *ablob = in.find(kBridgeAiBrainKey);
    if (!sblob || !wblob || !ablob) return false;
    Snapshot ext;
    gameplay::GameplayWorld rebuilt;
    gameplay::AiBrain rebuilt_ai;
    if (!decode_snapshot_blob(sblob->data(), sblob->size(), ext, mac_key) ||
        !decode_gameplay_world(wblob->data(), wblob->size(), rebuilt, mac_key) ||
        !decode_ai_brain(ablob->data(), ablob->size(), rebuilt_ai, mac_key)) return false;
    if (ext.tick != in.tick) return false;
    Snapshot rebuilt_ext;
    if (!world_to_snapshot_ext(rebuilt, rebuilt_ext, &rebuilt_ai)) return false;
    rebuilt_ext.tick = ext.tick;
    rebuilt_ext.base_tick = ext.base_tick;
    if (rebuilt_ext.fields != ext.fields) return false;
    Snapshot auth_snap;
    if (!world_to_snapshot(rebuilt, auth_snap, authority_.field_count())) return false;
    auth_snap.tick = ext.tick;
    if (authority_.restore(auth_snap) != Status::Ok) return false;
    world_ = std::move(rebuilt);
    ai_brain_ = std::move(rebuilt_ai);
    history_.clear();
    history_.push(authority_.snapshot());
    return true;
}

bool GameplayAuthority::export_handoff(HandoffTicket &out, u32 entity_id, u32 src_node,
                                       u32 dst_node, const std::string &zone,
                                       const std::string &room) const
{
    std::vector<u8> wblob, ablob;
    if (!encode_gameplay_world(world_, wblob, mac_key) ||
        !encode_ai_brain(ai_brain_, ablob, mac_key)) return false;
    HandoffTicket t;
    t.entity_id = entity_id;
    t.src_node = src_node;
    t.dst_node = dst_node;
    t.zone = zone;
    t.room = room;
    wr32(t.state, static_cast<u32>(wblob.size()));
    t.state.insert(t.state.end(), wblob.begin(), wblob.end());
    t.state.insert(t.state.end(), ablob.begin(), ablob.end());
    out = std::move(t);
    return true;
}

bool GameplayAuthority::import_handoff(const HandoffTicket &in)
{
    std::size_t pos = 0;
    u32 wlen = 0;
    if (!rd32(in.state.data(), in.state.size(), pos, wlen) ||
        wlen > in.state.size() - pos) return false;
    gameplay::GameplayWorld rebuilt;
    gameplay::AiBrain rebuilt_ai;
    if (!decode_gameplay_world(in.state.data() + pos, wlen, rebuilt, mac_key) ||
        !decode_ai_brain(in.state.data() + pos + wlen, in.state.size() - pos - wlen,
                         rebuilt_ai, mac_key)) return false;
    Snapshot snap;
    if (!world_to_snapshot(rebuilt, snap, authority_.field_count())) return false;
    if (authority_.restore(snap) != Status::Ok) return false;
    world_ = std::move(rebuilt);
    ai_brain_ = std::move(rebuilt_ai);
    history_.clear();
    history_.push(authority_.snapshot());
    return true;
}

}  // namespace octa::net
