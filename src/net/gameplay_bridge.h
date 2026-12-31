#pragma once

#include "gameplay/ai.h"
#include "gameplay/gameplay.h"
#include "net/net.h"
#include "net/persistence.h"
#include "net/router.h"

#include <cstddef>
#include <functional>
#include <vector>

namespace octa::net {

// M10 玩法原语与 M11 网络权威/持久化之间的可覆盖衔接层。
// 快照映射为确定性小端量化字段，可直接进入 DeltaEncoder/ServerAuthority。

constexpr std::size_t kBridgeRuleFields = 5;
constexpr std::size_t kBridgeActorFields = 13;
constexpr std::size_t kBridgeMaxActors = 256;
constexpr u32 kGameplayWorldMagic = 0x4743474Fu; // "OCGG"
constexpr u32 kAiBrainMagic = 0x4941434Fu;       // "OCIA"
constexpr u16 kGameplayWorldVersion = 2;
constexpr u16 kGameplayWorldAuthVersion = 3;
constexpr std::size_t kGameplayWorldHeaderSize = 16;
constexpr std::size_t kGameplayWorldTagSize = 8;
constexpr u32 kBridgeSnapshotKey = 1;
constexpr u32 kBridgeWorldKey = 2;
constexpr u32 kBridgeAiBrainKey = 3;

std::size_t gameplay_snapshot_field_count(std::size_t max_actors = kBridgeMaxActors);

struct GameplayBridgeHooks {
    std::function<bool(const gameplay::GameplayWorld &, Snapshot &)> encode_snapshot;
    std::function<bool(const Snapshot &, gameplay::GameplayWorld &)> decode_snapshot;
    std::function<bool(u32, const InputCommand &)> validate_input;
    std::function<Snapshot(u32, const std::vector<InputCommand> &, const Snapshot &)> step_simulation;
    std::function<void(const Snapshot &, const Snapshot &)> on_reconcile;
};

bool world_to_snapshot(const gameplay::GameplayWorld &world, Snapshot &out,
                       std::size_t field_count = 0);
bool apply_snapshot_to_world(const Snapshot &snap, gameplay::GameplayWorld &world);
bool world_to_snapshot_ext(const gameplay::GameplayWorld &world, Snapshot &out,
                           const gameplay::AiBrain *ai = nullptr);
bool apply_snapshot_ext(const Snapshot &snap, gameplay::GameplayWorld &world,
                        gameplay::AiBrain *ai = nullptr);
bool encode_gameplay_world(const gameplay::GameplayWorld &world, std::vector<u8> &out,
                           u64 mac_key = 0);
bool decode_gameplay_world(const u8 *data, std::size_t len, gameplay::GameplayWorld &world,
                           u64 mac_key = 0);
bool encode_ai_brain(const gameplay::AiBrain &brain, std::vector<u8> &out, u64 mac_key = 0);
bool decode_ai_brain(const u8 *data, std::size_t len, gameplay::AiBrain &brain, u64 mac_key = 0);

bool validate_gameplay_input(u32 peer_id, const InputCommand &cmd);
void input_to_intent(const InputCommand &cmd, gameplay::MoveIntent &out);
void intent_to_input(u32 seq, u32 tick, const gameplay::MoveIntent &intent, InputCommand &out);

// 接收端抖动缓冲：按到达时刻延迟播放，必要时对相邻快照做确定性整数插值。
class SnapshotJitterBuffer {
public:
    explicit SnapshotJitterBuffer(f64 target_delay_sec = 0.1);
    void set_target_delay(f64 delay_sec);
    f64 target_delay() const { return target_delay_; }
    bool push(const Snapshot &snap, f64 now);
    bool sample(f64 now, Snapshot &out) const;
    void reset();
    std::size_t size() const { return items_.size(); }
    u32 last_tick() const { return items_.empty() ? 0 : items_.back().snap.tick; }
    u32 dropped() const { return dropped_; }

private:
    struct Item {
        f64 arrival = 0.0;
        Snapshot snap;
    };
    f64 target_delay_ = 0.1;
    u32 dropped_ = 0;
    std::vector<Item> items_;
};

// 权威快照历史：用于延迟补偿回滚重放。
class SnapshotHistory {
public:
    void push(const Snapshot &snap);
    bool find(u32 tick, Snapshot &out) const;
    u32 latest_tick() const { return items_.empty() ? 0 : items_.back().tick; }
    std::size_t size() const { return items_.size(); }
    void clear();

private:
    std::vector<Snapshot> items_;
};

// 权威玩法模拟与网络/持久化的组合原语；不拥有 GameplayWorld 之外的资源。
class GameplayAuthority {
public:
    explicit GameplayAuthority(std::size_t max_actors = kBridgeMaxActors,
                               f32 fixed_dt = 1.0f / 30.0f);
    GameplayAuthority(const GameplayAuthority &) = delete;
    GameplayAuthority &operator=(const GameplayAuthority &) = delete;

    GameplayBridgeHooks hooks;
    u64 mac_key = 0; // 非 0 时对导出状态/迁移票据启用密钥化 MAC

    gameplay::GameplayWorld &world() { return world_; }
    const gameplay::GameplayWorld &world() const { return world_; }
    gameplay::AiBrain &ai() { return ai_brain_; }
    const gameplay::AiBrain &ai() const { return ai_brain_; }
    ServerAuthority &authority() { return authority_; }
    const ServerAuthority &authority() const { return authority_; }
    const SnapshotHistory &history() const { return history_; }
    f32 fixed_dt() const { return fixed_dt_; }
    std::size_t field_count() const { return authority_.field_count(); }

    Status submit_input(u32 peer_id, const InputCommand &cmd);
    Status step(u32 tick);
    Status sync_from_world();
    Status sync_to_world();
    Status predict(u32 tick, const InputCommand &cmd, Snapshot &out) const;
    Status reconcile(const Snapshot &authoritative,
                     const std::vector<InputCommand> &unacked_inputs,
                     Snapshot &corrected_out, u32 &mismatches) const;
    Status restore(const Snapshot &snap);
    Status rewind_and_replay(u32 from_tick, const std::vector<InputCommand> &cmds,
                             Snapshot &out) const;

    bool export_state(WorldState &out) const;
    bool import_state(const WorldState &in);
    bool export_handoff(HandoffTicket &out, u32 entity_id, u32 src_node, u32 dst_node,
                        const std::string &zone, const std::string &room) const;
    bool import_handoff(const HandoffTicket &in);

private:
    Snapshot simulate(u32 tick, const std::vector<InputCommand> &cmds,
                      const Snapshot &base) const;

    gameplay::GameplayWorld world_;
    gameplay::AiBrain ai_brain_;
    ServerAuthority authority_;
    SnapshotHistory history_;
    std::size_t max_actors_ = kBridgeMaxActors;
    f32 fixed_dt_ = 1.0f / 30.0f;
};

}  // namespace octa::net
