#pragma once

#include "net/net.h"

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace octa::net {

// 区域/房间路由与跨服迁移原语：纯 CPU，路由表/订阅由调用方持有，
// 策略点以 RouterHooks 暴露，不封装封闭的 ServerManager。

constexpr u32 kHandoffTicketMagic = 0x4648434Fu; // "OCHF"
constexpr u32 kRouteMessageMagic = 0x5252434Fu;  // "OCRR"
constexpr u32 kMigrationStateMagic = 0x5250434Fu; // "OCPR"
constexpr u16 kHandoffVersion = 1;
constexpr u16 kHandoffAuthVersion = 2;
constexpr std::size_t kHandoffHeaderSize = 16;
constexpr std::size_t kHandoffTagSize = 8;
constexpr u32 kMaxRouteEntries = 1024;
constexpr u32 kMaxSubscriptions = 4096;
constexpr std::size_t kMaxHandoffState = 1024u * 1024u;
constexpr std::size_t kMaxRoutePayload = 65536;

struct RouteEntry {
    u32 node_id = 0;
    std::string zone;
    std::string room;
    NetAddr addr;
    u32 capacity = 0;
    u32 load = 0;
    bool active = true;
};

class RouteTable {
public:
    bool register_route(const RouteEntry &entry);
    bool unregister_route(u32 node_id);
    bool set_active(u32 node_id, bool active);
    bool set_load(u32 node_id, u32 load);
    const RouteEntry *find(u32 node_id) const;
    RouteEntry *find(u32 node_id);
    std::size_t routes_in(const std::string &zone, const std::string &room) const;
    const RouteEntry *pick_least_loaded(const std::string &zone, const std::string &room) const;
    void each(const std::function<void(const RouteEntry &)> &fn) const;
    std::size_t size() const { return entries_.size(); }
    void clear();

private:
    std::vector<RouteEntry> entries_;
};

class SubscriptionRegistry {
public:
    bool subscribe(u32 subscriber, const std::string &zone, const std::string &room);
    bool unsubscribe(u32 subscriber, const std::string &zone, const std::string &room);
    void unsubscribe_all(u32 subscriber);
    std::size_t subscribers_of(const std::string &zone, const std::string &room,
                               std::vector<u32> &out) const;
    std::size_t size() const { return subs_.size(); }
    void clear();

private:
    struct Sub {
        u32 subscriber = 0;
        std::string zone;
        std::string room;
    };
    std::vector<Sub> subs_;
};

struct MessageEnvelope {
    u64 id = 0;
    u32 src_node = 0;
    u32 dst_node = 0; // 0 = 按 zone/room 选择目标
    std::string zone;
    std::string room;
    u32 channel = 0;
    f64 timestamp = 0.0;
    std::vector<u8> payload;
};

struct RouteDecision {
    u32 target_node = 0;
    NetAddr addr;
    std::vector<u32> subscribers;
    bool delivered = false;
};

struct HandoffTicket {
    u32 entity_id = 0;
    u32 src_node = 0;
    u32 dst_node = 0;
    std::string zone;
    std::string room;
    u64 token = 0;
    u64 nonce = 0;
    f64 expires_at = 0.0; // <= 0 表示不过期
    std::vector<u8> state;
};

bool encode_handoff_ticket(const HandoffTicket &ticket, std::vector<u8> &out, u64 mac_key = 0);
bool decode_handoff_ticket(const u8 *data, std::size_t len, HandoffTicket &out, u64 mac_key = 0);
bool encode_route_message(const MessageEnvelope &msg, std::vector<u8> &out, u64 mac_key = 0);
bool decode_route_message(const u8 *data, std::size_t len, MessageEnvelope &out, u64 mac_key = 0);

struct RouterHooks {
    std::function<u32(const MessageEnvelope &, const RouteTable &)> select_target;
    std::function<bool(const HandoffTicket &)> authorize_handoff;
    std::function<bool(const HandoffTicket &, std::vector<u8> &)> encode_handoff;
    std::function<bool(const u8 *, std::size_t, HandoffTicket &)> decode_handoff;
    std::function<void(const MessageEnvelope &, const RouteDecision &)> on_forward;
    std::function<void(const HandoffTicket &)> on_handoff;
};

class SnapshotStore;

class Router {
public:
    explicit Router(RouteTable *table = nullptr) : table_(table) {}
    void set_table(RouteTable *table) { table_ = table; }
    RouteTable *table() const { return table_; }
    void attach_host(NetHost *host) { host_ = host; }
    NetHost *host() const { return host_; }
    void set_ticket_key(u64 key) { ticket_key_ = key; }
    u64 ticket_key() const { return ticket_key_; }

    bool route(const MessageEnvelope &msg, RouteDecision &out) const;
    bool publish(const MessageEnvelope &msg, std::vector<RouteDecision> &out) const;
    bool forward(const MessageEnvelope &msg, u32 peer_id = 1, RouteDecision *decision = nullptr);
    bool poll(std::vector<MessageEnvelope> &out);

    bool begin_migration(const HandoffTicket &ticket, std::vector<u8> &wire_out);
    bool complete_handoff(const u8 *wire, std::size_t len, HandoffTicket &out,
                          f64 now = -1.0);
    bool complete_migration(u32 entity_id, u64 token);
    bool cancel_migration(u32 entity_id, u64 token);
    std::size_t pending_migrations() const { return pending_.size(); }
    bool find_pending(u32 entity_id, HandoffTicket &out) const;
    std::size_t seen_nonces() const { return used_nonces_.size(); }
    bool save_pending(SnapshotStore &store, const std::string &path) const;
    bool load_pending(SnapshotStore &store, const std::string &path);

    SubscriptionRegistry subscriptions;
    RouterHooks hooks;

private:
    RouteTable *table_ = nullptr;
    NetHost *host_ = nullptr;
    std::vector<HandoffTicket> pending_;
    std::vector<u64> used_nonces_;
    u64 next_token_ = 1;
    u64 ticket_key_ = 0;
};

}  // namespace octa::net
