#include "net/router.h"
#include "net/persistence.h"
#include "resource/vfs.h"
#include "security/hash.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace octa::net {

namespace {

void wr16(std::vector<u8> &out, u16 v)
{
    out.push_back(static_cast<u8>(v & 0xFFu));
    out.push_back(static_cast<u8>((v >> 8) & 0xFFu));
}

void wr32(std::vector<u8> &out, u32 v)
{
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<u8>((v >> (8 * i)) & 0xFFu));
}

void wr64(std::vector<u8> &out, u64 v)
{
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<u8>((v >> (8 * i)) & 0xFFu));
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

bool rd64(const u8 *data, std::size_t len, std::size_t &pos, u64 &out)
{
    if (len - pos < 8) return false;
    out = 0;
    for (int i = 0; i < 8; ++i) out |= static_cast<u64>(data[pos + i]) << (8 * i);
    pos += 8;
    return true;
}

u64 f64_bits(f64 v)
{
    static_assert(sizeof(u64) == sizeof(f64), "f64 must be 64-bit");
    u64 bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    return bits;
}

f64 bits_f64(u64 bits)
{
    static_assert(sizeof(u64) == sizeof(f64), "f64 must be 64-bit");
    f64 v = 0.0;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
}

bool valid_text(const std::string &s)
{
    return !s.empty() && s.size() <= 128;
}

bool ticket_valid(const HandoffTicket &t)
{
    return t.entity_id != 0 && t.src_node != 0 && t.dst_node != 0 &&
           t.src_node != t.dst_node && valid_text(t.zone) && valid_text(t.room) &&
           t.state.size() <= kMaxHandoffState && std::isfinite(t.expires_at);
}

bool encode_tagged_frame(u32 magic, const std::vector<u8> &payload, std::vector<u8> &out,
                         u64 key)
{
    if (payload.size() > 4u * 1024u * 1024u) return false;
    std::vector<u8> frame;
    frame.reserve(kHandoffHeaderSize + payload.size() + (key ? kHandoffTagSize : 0));
    wr32(frame, magic);
    wr16(frame, key ? kHandoffAuthVersion : kHandoffVersion);
    wr16(frame, 0);
    wr32(frame, static_cast<u32>(payload.size()));
    wr32(frame, resource::crc32_bytes(payload.data(), payload.size()));
    frame.insert(frame.end(), payload.begin(), payload.end());
    if (key) wr64(frame, security::mac64(payload.data(), payload.size(), key));
    out = std::move(frame);
    return true;
}

bool decode_tagged_frame(u32 magic, const u8 *data, std::size_t len,
                         std::vector<u8> &payload_out, u64 key)
{
    if (!data || len < kHandoffHeaderSize) return false;
    std::size_t pos = 0;
    u32 m = 0, plen = 0, crc = 0;
    u16 ver = 0, reserved = 0;
    if (!rd32(data, len, pos, m) || !rd16(data, len, pos, ver) ||
        !rd16(data, len, pos, reserved) || !rd32(data, len, pos, plen) ||
        !rd32(data, len, pos, crc)) return false;
    if (m != magic || reserved != 0 || plen > 4u * 1024u * 1024u) return false;
    const std::size_t rem = len - pos;
    if (ver == kHandoffVersion && key == 0) {
        if (rem != plen) return false;
    } else if (ver == kHandoffAuthVersion && key != 0) {
        if (rem != plen + kHandoffTagSize) return false;
        u64 tag = 0;
        std::size_t tpos = pos + plen;
        if (!rd64(data, len, tpos, tag)) return false;
        if (tag != security::mac64(data + pos, plen, key)) return false;
    } else {
        return false;
    }
    if (resource::crc32_bytes(data + pos, plen) != crc) return false;
    payload_out.assign(data + pos, data + pos + plen);
    return true;
}

}  // namespace

bool encode_handoff_ticket(const HandoffTicket &t, std::vector<u8> &out, u64 mac_key)
{
    if (!ticket_valid(t)) return false;
    std::vector<u8> payload;
    wr32(payload, t.entity_id);
    wr32(payload, t.src_node);
    wr32(payload, t.dst_node);
    wr64(payload, t.token);
    wr64(payload, f64_bits(t.expires_at));
    wr32(payload, static_cast<u32>(t.zone.size()));
    payload.insert(payload.end(), t.zone.begin(), t.zone.end());
    wr32(payload, static_cast<u32>(t.room.size()));
    payload.insert(payload.end(), t.room.begin(), t.room.end());
    wr32(payload, static_cast<u32>(t.state.size()));
    payload.insert(payload.end(), t.state.begin(), t.state.end());
    wr64(payload, t.nonce);
    return encode_tagged_frame(kHandoffTicketMagic, payload, out, mac_key);
}

bool decode_handoff_ticket(const u8 *data, std::size_t len, HandoffTicket &out, u64 mac_key)
{
    std::vector<u8> payload;
    if (!decode_tagged_frame(kHandoffTicketMagic, data, len, payload, mac_key)) return false;
    if (payload.size() < 4 + 4 + 4 + 8 + 8 + 4) return false;

    const u8 *p = payload.data();
    std::size_t plen_left = payload.size();
    std::size_t q = 0;
    HandoffTicket t;
    u64 exp_bits = 0;
    u32 zlen = 0, rlen = 0, slen = 0;
    if (!rd32(p, plen_left, q, t.entity_id) ||
        !rd32(p, plen_left, q, t.src_node) ||
        !rd32(p, plen_left, q, t.dst_node) ||
        !rd64(p, plen_left, q, t.token) ||
        !rd64(p, plen_left, q, exp_bits) ||
        !rd32(p, plen_left, q, zlen)) return false;
    t.expires_at = bits_f64(exp_bits);
    if (zlen > 128 || zlen > plen_left - q) return false;
    t.zone.assign(reinterpret_cast<const char *>(p + q), zlen);
    q += zlen;
    if (!rd32(p, plen_left, q, rlen)) return false;
    if (rlen > 128 || rlen > plen_left - q) return false;
    t.room.assign(reinterpret_cast<const char *>(p + q), rlen);
    q += rlen;
    if (!rd32(p, plen_left, q, slen)) return false;
    if (slen > kMaxHandoffState || slen > plen_left - q) return false;
    t.state.assign(p + q, p + q + slen);
    q += slen;
    if (plen_left - q == 8) {
        if (!rd64(p, plen_left, q, t.nonce)) return false;
    } else if (plen_left - q != 0) {
        return false;
    }
    if (q != plen_left || !ticket_valid(t)) return false;
    out = std::move(t);
    return true;
}

bool encode_route_message(const MessageEnvelope &msg, std::vector<u8> &out, u64 mac_key)
{
    if (msg.payload.size() > kMaxRoutePayload || !valid_text(msg.zone) ||
        !valid_text(msg.room)) return false;
    std::vector<u8> payload;
    wr64(payload, msg.id);
    wr32(payload, msg.src_node);
    wr32(payload, msg.dst_node);
    wr32(payload, msg.channel);
    wr64(payload, f64_bits(msg.timestamp));
    wr32(payload, static_cast<u32>(msg.zone.size()));
    payload.insert(payload.end(), msg.zone.begin(), msg.zone.end());
    wr32(payload, static_cast<u32>(msg.room.size()));
    payload.insert(payload.end(), msg.room.begin(), msg.room.end());
    wr32(payload, static_cast<u32>(msg.payload.size()));
    payload.insert(payload.end(), msg.payload.begin(), msg.payload.end());
    return encode_tagged_frame(kRouteMessageMagic, payload, out, mac_key);
}

bool decode_route_message(const u8 *data, std::size_t len, MessageEnvelope &out, u64 mac_key)
{
    std::vector<u8> payload;
    if (!decode_tagged_frame(kRouteMessageMagic, data, len, payload, mac_key)) return false;
    const u8 *p = payload.data();
    std::size_t left = payload.size();
    std::size_t q = 0;
    MessageEnvelope m;
    u64 ts = 0;
    u32 zlen = 0, rlen = 0, plen = 0;
    if (!rd64(p, left, q, m.id) ||
        !rd32(p, left, q, m.src_node) ||
        !rd32(p, left, q, m.dst_node) ||
        !rd32(p, left, q, m.channel) ||
        !rd64(p, left, q, ts)) return false;
    m.timestamp = bits_f64(ts);
    if (!std::isfinite(m.timestamp) ||
        !rd32(p, left, q, zlen) || zlen > 128 || zlen > left - q) return false;
    m.zone.assign(reinterpret_cast<const char *>(p + q), zlen);
    q += zlen;
    if (!rd32(p, left, q, rlen) || rlen > 128 || rlen > left - q) return false;
    m.room.assign(reinterpret_cast<const char *>(p + q), rlen);
    q += rlen;
    if (!rd32(p, left, q, plen) || plen > kMaxRoutePayload || plen != left - q) return false;
    m.payload.assign(p + q, p + q + plen);
    q += plen;
    if (q != left || !valid_text(m.zone) || !valid_text(m.room)) return false;
    out = std::move(m);
    return true;
}

bool RouteTable::register_route(const RouteEntry &e)
{
    if (e.node_id == 0 || !valid_text(e.zone) || !valid_text(e.room) ||
        e.addr.port == 0 || e.capacity == 0 || e.load > e.capacity ||
        entries_.size() >= kMaxRouteEntries) return false;
    if (find(e.node_id)) return false;
    entries_.push_back(e);
    return true;
}

bool RouteTable::unregister_route(u32 node_id)
{
    auto it = std::find_if(entries_.begin(), entries_.end(),
                           [node_id](const RouteEntry &e) { return e.node_id == node_id; });
    if (it == entries_.end()) return false;
    entries_.erase(it);
    return true;
}

bool RouteTable::set_active(u32 node_id, bool active)
{
    for (auto &e : entries_) {
        if (e.node_id == node_id) {
            e.active = active;
            return true;
        }
    }
    return false;
}

bool RouteTable::set_load(u32 node_id, u32 load)
{
    for (auto &e : entries_) {
        if (e.node_id == node_id) {
            if (load > e.capacity) return false;
            e.load = load;
            return true;
        }
    }
    return false;
}

const RouteEntry *RouteTable::find(u32 node_id) const
{
    for (const auto &e : entries_) {
        if (e.node_id == node_id) return &e;
    }
    return nullptr;
}

RouteEntry *RouteTable::find(u32 node_id)
{
    for (auto &e : entries_) {
        if (e.node_id == node_id) return &e;
    }
    return nullptr;
}

std::size_t RouteTable::routes_in(const std::string &zone, const std::string &room) const
{
    std::size_t n = 0;
    for (const auto &e : entries_) {
        if (e.zone == zone && (room.empty() || e.room == room)) ++n;
    }
    return n;
}

const RouteEntry *RouteTable::pick_least_loaded(const std::string &zone,
                                                const std::string &room) const
{
    const RouteEntry *best = nullptr;
    for (const auto &e : entries_) {
        if (!e.active || e.zone != zone || (!room.empty() && e.room != room)) continue;
        if (!best || e.load < best->load) best = &e;
    }
    return best;
}

void RouteTable::each(const std::function<void(const RouteEntry &)> &fn) const
{
    if (!fn) return;
    for (const auto &e : entries_) fn(e);
}

void RouteTable::clear()
{
    entries_.clear();
}

bool SubscriptionRegistry::subscribe(u32 subscriber, const std::string &zone,
                                     const std::string &room)
{
    if (subscriber == 0 || !valid_text(zone) || !valid_text(room) ||
        subs_.size() >= kMaxSubscriptions) return false;
    for (const auto &s : subs_) {
        if (s.subscriber == subscriber && s.zone == zone && s.room == room) return false;
    }
    subs_.push_back(Sub{subscriber, zone, room});
    return true;
}

bool SubscriptionRegistry::unsubscribe(u32 subscriber, const std::string &zone,
                                       const std::string &room)
{
    auto it = std::find_if(subs_.begin(), subs_.end(), [&](const Sub &s) {
        return s.subscriber == subscriber && s.zone == zone && s.room == room;
    });
    if (it == subs_.end()) return false;
    subs_.erase(it);
    return true;
}

void SubscriptionRegistry::unsubscribe_all(u32 subscriber)
{
    subs_.erase(std::remove_if(subs_.begin(), subs_.end(),
                               [subscriber](const Sub &s) { return s.subscriber == subscriber; }),
                subs_.end());
}

std::size_t SubscriptionRegistry::subscribers_of(const std::string &zone,
                                                 const std::string &room,
                                                 std::vector<u32> &out) const
{
    std::vector<u32> list;
    for (const auto &s : subs_) {
        if (s.zone == zone && s.room == room) list.push_back(s.subscriber);
    }
    out = std::move(list);
    return out.size();
}

void SubscriptionRegistry::clear()
{
    subs_.clear();
}

bool Router::route(const MessageEnvelope &msg, RouteDecision &out) const
{
    if (!table_ || msg.payload.size() > kMaxRoutePayload ||
        !valid_text(msg.zone) || !valid_text(msg.room)) return false;
    const RouteEntry *target = nullptr;
    if (msg.dst_node != 0) {
        target = table_->find(msg.dst_node);
        if (!target || !target->active || target->zone != msg.zone || target->room != msg.room)
            return false;
    } else if (hooks.select_target) {
        u32 chosen = hooks.select_target(msg, *table_);
        if (chosen != 0) {
            target = table_->find(chosen);
            if (!target || !target->active) return false;
        }
    }
    if (!target) target = table_->pick_least_loaded(msg.zone, msg.room);
    if (!target) return false;
    RouteDecision d;
    d.target_node = target->node_id;
    d.addr = target->addr;
    subscriptions.subscribers_of(msg.zone, msg.room, d.subscribers);
    d.delivered = true;
    if (hooks.on_forward) hooks.on_forward(msg, d);
    out = std::move(d);
    return true;
}

bool Router::publish(const MessageEnvelope &msg, std::vector<RouteDecision> &out) const
{
    if (!table_ || msg.payload.size() > kMaxRoutePayload ||
        !valid_text(msg.zone) || !valid_text(msg.room)) return false;
    std::vector<RouteDecision> list;
    table_->each([&](const RouteEntry &e) {
        if (!e.active || e.zone != msg.zone || e.room != msg.room) return;
        RouteDecision d;
        d.target_node = e.node_id;
        d.addr = e.addr;
        subscriptions.subscribers_of(msg.zone, msg.room, d.subscribers);
        d.delivered = true;
        if (hooks.on_forward) hooks.on_forward(msg, d);
        list.push_back(std::move(d));
    });
    if (list.empty()) {
        std::vector<u32> subs;
        if (subscriptions.subscribers_of(msg.zone, msg.room, subs) == 0) return false;
    }
    out = std::move(list);
    return true;
}

bool Router::forward(const MessageEnvelope &msg, u32 peer_id, RouteDecision *decision)
{
    if (!host_ || !host_->is_running() || peer_id == 0) return false;
    RouteDecision d;
    if (!route(msg, d)) return false;
    std::vector<u8> wire;
    if (!encode_route_message(msg, wire, ticket_key_) ||
        host_->send(peer_id, wire.data(), wire.size(), Channel::ReliableOrdered) != Status::Ok)
        return false;
    if (decision) *decision = std::move(d);
    return true;
}

bool Router::poll(std::vector<MessageEnvelope> &out)
{
    if (!host_ || !host_->is_running()) return false;
    const f64 now = std::chrono::duration<f64>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    std::vector<NetEvent> events;
    host_->tick(now, events);
    std::vector<MessageEnvelope> list;
    for (const auto &e : events) {
        if (e.type != NetEvent::Type::Receive) continue;
        MessageEnvelope m;
        if (decode_route_message(e.data.data(), e.data.size(), m, ticket_key_))
            list.push_back(std::move(m));
    }
    out = std::move(list);
    return true;
}

bool Router::begin_migration(const HandoffTicket &ticket, std::vector<u8> &wire_out)
{
    if (!table_ || !ticket_valid(ticket)) return false;
    const RouteEntry *src = table_->find(ticket.src_node);
    const RouteEntry *dst = table_->find(ticket.dst_node);
    if (!src || !dst || !src->active || !dst->active) return false;
    if (src->zone != ticket.zone || src->room != ticket.room ||
        dst->zone != ticket.zone || dst->room != ticket.room) return false;
    for (const auto &p : pending_) if (p.entity_id == ticket.entity_id) return false;
    HandoffTicket t = ticket;
    if (t.token == 0) t.token = next_token_++;
    if (t.nonce == 0) t.nonce = security::combine64(t.entity_id, t.token) ^ ticket_key_;
    if (hooks.authorize_handoff && !hooks.authorize_handoff(t)) return false;
    std::vector<u8> wire;
    if (hooks.encode_handoff) {
        if (!hooks.encode_handoff(t, wire)) return false;
    } else if (!encode_handoff_ticket(t, wire, ticket_key_)) {
        return false;
    }
    pending_.push_back(t);
    if (hooks.on_handoff) hooks.on_handoff(t);
    wire_out = std::move(wire);
    return true;
}

bool Router::complete_handoff(const u8 *wire, std::size_t len, HandoffTicket &out, f64 now)
{
    if (!wire || len == 0) return false;
    HandoffTicket t;
    if (hooks.decode_handoff) {
        if (!hooks.decode_handoff(wire, len, t)) return false;
    } else if (!decode_handoff_ticket(wire, len, t, ticket_key_)) {
        return false;
    }
    if (!ticket_valid(t)) return false;
    if (now >= 0.0 && t.expires_at > 0.0 && now > t.expires_at) return false;
    if (t.nonce != 0 &&
        std::find(used_nonces_.begin(), used_nonces_.end(), t.nonce) != used_nonces_.end())
        return false;
    if (!table_) return false;
    const RouteEntry *dst = table_->find(t.dst_node);
    if (!dst || !dst->active || dst->zone != t.zone || dst->room != t.room) return false;
    if (t.nonce != 0) used_nonces_.push_back(t.nonce);
    if (hooks.on_handoff) hooks.on_handoff(t);
    out = std::move(t);
    return true;
}

bool Router::complete_migration(u32 entity_id, u64 token)
{
    if (!table_ || entity_id == 0 || token == 0) return false;
    auto it = std::find_if(pending_.begin(), pending_.end(), [&](const HandoffTicket &t) {
        return t.entity_id == entity_id && t.token == token;
    });
    if (it == pending_.end()) return false;
    HandoffTicket t = *it;
    RouteEntry *src = table_->find(t.src_node);
    RouteEntry *dst = table_->find(t.dst_node);
    if (src && src->load > 0) --src->load;
    if (dst && dst->load < dst->capacity) ++dst->load;
    pending_.erase(it);
    if (hooks.on_handoff) hooks.on_handoff(t);
    return true;
}

bool Router::cancel_migration(u32 entity_id, u64 token)
{
    if (entity_id == 0 || token == 0) return false;
    auto it = std::find_if(pending_.begin(), pending_.end(), [&](const HandoffTicket &t) {
        return t.entity_id == entity_id && t.token == token;
    });
    if (it == pending_.end()) return false;
    HandoffTicket t = *it;
    pending_.erase(it);
    if (hooks.on_handoff) hooks.on_handoff(t);
    return true;
}

bool Router::find_pending(u32 entity_id, HandoffTicket &out) const
{
    for (const auto &t : pending_) {
        if (t.entity_id == entity_id) {
            out = t;
            return true;
        }
    }
    return false;
}

bool Router::save_pending(SnapshotStore &store, const std::string &path) const
{
    if (path.empty() || pending_.size() > kMaxRouteEntries ||
        used_nonces_.size() > 65536) return false;
    std::vector<u8> payload;
    wr64(payload, next_token_);
    wr32(payload, static_cast<u32>(pending_.size()));
    for (const auto &t : pending_) {
        std::vector<u8> tw;
        if (!encode_handoff_ticket(t, tw, ticket_key_) || tw.size() > kMaxHandoffState + 1024)
            return false;
        wr32(payload, static_cast<u32>(tw.size()));
        payload.insert(payload.end(), tw.begin(), tw.end());
    }
    wr32(payload, static_cast<u32>(used_nonces_.size()));
    for (u64 n : used_nonces_) wr64(payload, n);
    std::vector<u8> wire;
    if (!encode_tagged_frame(kMigrationStateMagic, payload, wire, ticket_key_)) return false;
    return store.atomic_write(path, wire);
}

bool Router::load_pending(SnapshotStore &store, const std::string &path)
{
    if (path.empty()) return false;
    std::vector<u8> raw, payload;
    if (!store.read(path, raw) ||
        !decode_tagged_frame(kMigrationStateMagic, raw.data(), raw.size(), payload, ticket_key_))
        return false;
    const u8 *p = payload.data();
    std::size_t left = payload.size();
    std::size_t q = 0;
    u64 next = 0;
    u32 count = 0, nonce_count = 0;
    if (!rd64(p, left, q, next) || !rd32(p, left, q, count) ||
        count > kMaxRouteEntries) return false;
    std::vector<HandoffTicket> tickets;
    tickets.reserve(count);
    for (u32 i = 0; i < count; ++i) {
        u32 twlen = 0;
        if (!rd32(p, left, q, twlen) || twlen > left - q) return false;
        HandoffTicket t;
        if (!decode_handoff_ticket(p + q, twlen, t, ticket_key_)) return false;
        q += twlen;
        tickets.push_back(std::move(t));
    }
    if (!rd32(p, left, q, nonce_count) || nonce_count > 65536 ||
        nonce_count != (left - q) / 8) return false;
    std::vector<u64> nonces;
    nonces.reserve(nonce_count);
    for (u32 i = 0; i < nonce_count; ++i) {
        u64 n = 0;
        if (!rd64(p, left, q, n)) return false;
        nonces.push_back(n);
    }
    if (q != left) return false;
    pending_ = std::move(tickets);
    used_nonces_ = std::move(nonces);
    next_token_ = next;
    return true;
}

}  // namespace octa::net
