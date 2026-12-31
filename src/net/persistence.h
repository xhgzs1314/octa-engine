#pragma once

#include "net/net.h"
#include "platform/file_lock.h"

#include <cstddef>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace octa::resource {
class Vfs;
}

namespace octa::net {

// 版本化服务端持久化原语：小端帧 + IEEE CRC32（复用 resource::crc32_bytes）。
// 存储后端通过 SnapshotStore 注入；所有编解码失败均不修改输出参数。

constexpr u32 kStateFrameMagic = 0x5354434Fu;    // "OCTS"
constexpr u32 kSnapshotFrameMagic = 0x4254434Fu; // "OCTB"
constexpr u32 kWalFrameMagic = 0x5754434Fu;      // "OCTW"
constexpr u16 kPersistVersion = 1;
constexpr u16 kPersistAuthVersion = 2;
constexpr std::size_t kPersistFrameHeaderSize = 16;
constexpr std::size_t kPersistAuthTagSize = 8;
constexpr std::size_t kMaxPersistPayload = 16u * 1024u * 1024u;
constexpr std::size_t kMaxStateEntries = 65536;
constexpr std::size_t kMaxWalRecords = 65536;
constexpr std::size_t kMaxSnapshotFields = 32768;
constexpr std::size_t kMaxSnapshotMaskBytes = 4096;

struct StateEntry {
    u32 key = 0;
    std::vector<u8> value;
};

struct WorldState {
    u32 tick = 0;
    std::vector<StateEntry> entries; // 按 key 升序唯一

    const std::vector<u8> *find(u32 key) const;
    bool get(u32 key, std::vector<u8> &out) const;
    void put(u32 key, std::vector<u8> value);
    bool erase(u32 key);
    void clear();
    std::size_t size() const { return entries.size(); }
};

bool encode_state_frame(const std::vector<u8> &payload, std::vector<u8> &out, u64 mac_key = 0);
bool decode_state_frame(u32 magic, const u8 *data, std::size_t len, std::vector<u8> &payload_out,
                        u64 mac_key = 0);
bool encode_world_state(const WorldState &state, std::vector<u8> &out);
bool decode_world_state(const u8 *data, std::size_t len, WorldState &out);
bool encode_snapshot_blob(const Snapshot &snap, std::vector<u8> &out, u64 mac_key = 0);
bool decode_snapshot_blob(const u8 *data, std::size_t len, Snapshot &out, u64 mac_key = 0);

class SnapshotStore {
public:
    virtual ~SnapshotStore() = default;
    virtual bool read(const std::string &path, std::vector<u8> &out) const = 0;
    virtual bool write(const std::string &path, const std::vector<u8> &data) = 0;
    virtual bool exists(const std::string &path) const = 0;
    virtual bool lock(const std::string &path) { (void)path; return true; }
    virtual void unlock() {}
    virtual bool atomic_write(const std::string &path, const std::vector<u8> &data)
    {
        return write(path, data);
    }
};

class MemoryStore : public SnapshotStore {
public:
    bool read(const std::string &path, std::vector<u8> &out) const override;
    bool write(const std::string &path, const std::vector<u8> &data) override;
    bool exists(const std::string &path) const override;
    void clear();

private:
    std::map<std::string, std::vector<u8>> files_;
};

class VfsStore : public SnapshotStore {
public:
    explicit VfsStore(resource::Vfs *vfs) : vfs_(vfs) {}
    ~VfsStore() override;
    bool read(const std::string &path, std::vector<u8> &out) const override;
    bool write(const std::string &path, const std::vector<u8> &data) override;
    bool exists(const std::string &path) const override;
    bool lock(const std::string &path) override;
    void unlock() override;
    bool atomic_write(const std::string &path, const std::vector<u8> &data) override;

private:
    resource::Vfs *vfs_ = nullptr;
    platform::FileLock file_lock_;
};

enum class WalOpType : u8 { Put = 1, Delete = 2 };

struct WalOp {
    WalOpType type = WalOpType::Put;
    u32 key = 0;
    u32 tick = 0;
    u64 seq = 0;
    std::vector<u8> value;
};

bool apply_wal_op(const WalOp &op, WorldState &state);

class Wal {
public:
    bool append(const WalOp &op); // seq 必须严格递增且 type 合法
    bool serialize(std::vector<u8> &out, u64 mac_key = 0) const;
    bool deserialize(const u8 *data, std::size_t len, u64 mac_key = 0);
    bool replay(const WorldState &base, WorldState &out) const;
    void clear();
    std::size_t record_count() const { return records_.size(); }
    u64 last_seq() const { return records_.empty() ? 0 : records_.back().seq; }
    const std::vector<WalOp> &records() const { return records_; }

private:
    std::vector<WalOp> records_;
};

struct PersistenceHooks {
    // 覆盖快照负载编码/解码（默认 encode_world_state/decode_world_state）
    std::function<bool(const WorldState &, std::vector<u8> &)> encode_state;
    std::function<bool(const u8 *, std::size_t, WorldState &)> decode_state;
    std::function<void(const std::string &, u64)> on_commit;
    std::function<void(const std::string &)> on_rollback;
    std::function<void(const std::string &, u32)> on_recover;
    u64 mac_key = 0; // 非 0 时启用 v2 密钥化 MAC 帧认证（security::mac64）
};

// 原子提交/回滚与崩溃恢复：写入前备份旧快照与旧 WAL，任一阶段失败即完整回退。
class StateJournal {
public:
    StateJournal() = default;
    ~StateJournal() = default;

    bool open(SnapshotStore *store, const std::string &state_path, const std::string &wal_path = "");
    void close();
    bool is_open() const { return store_ != nullptr; }
    SnapshotStore *store() const { return store_; }
    const std::string &state_path() const { return state_path_; }
    const std::string &wal_path() const { return wal_path_; }

    bool load(WorldState &out) const;
    bool stage(const WalOp &op);
    bool stage_state(const WorldState &state);
    bool commit();
    void rollback();
    bool save(const WorldState &state); // 全量快照 checkpoint（同时清空 WAL）
    bool recover(WorldState &out);       // 快照 + WAL 重放恢复

    const WorldState &committed() const { return committed_; }
    const WorldState &staged() const { return staged_; }
    const Wal &wal() const { return wal_; }
    bool dirty() const { return dirty_; }
    u32 commits() const { return commits_; }
    u32 rollbacks() const { return rollbacks_; }
    u32 recoveries() const { return recoveries_; }
    u64 applied_ops() const { return applied_ops_; }

    PersistenceHooks hooks;

private:
    bool encode_payload(const WorldState &state, std::vector<u8> &out) const;
    bool decode_payload(const u8 *data, std::size_t len, WorldState &out) const;
    bool write_snapshot(const WorldState &state, std::vector<u8> &bytes_out);

    SnapshotStore *store_ = nullptr;
    std::string state_path_;
    std::string wal_path_;
    WorldState committed_;
    WorldState staged_;
    Wal wal_;
    Wal staged_wal_;
    bool dirty_ = false;
    u32 commits_ = 0;
    u32 rollbacks_ = 0;
    u32 recoveries_ = 0;
    u64 applied_ops_ = 0;
};

}  // namespace octa::net
