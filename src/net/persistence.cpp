#include "net/persistence.h"
#include "resource/vfs.h"
#include "security/hash.h"

#include <algorithm>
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

u32 frame_crc(const u8 *data, std::size_t len)
{
    return resource::crc32_bytes(data, len);
}

u32 popcount8(u8 b)
{
    u32 n = 0;
    for (int i = 0; i < 8; ++i) n += (b >> i) & 1u;
    return n;
}

}  // namespace

const std::vector<u8> *WorldState::find(u32 key) const
{
    auto it = std::lower_bound(entries.begin(), entries.end(), key,
                               [](const StateEntry &e, u32 k) { return e.key < k; });
    if (it == entries.end() || it->key != key) return nullptr;
    return &it->value;
}

bool WorldState::get(u32 key, std::vector<u8> &out) const
{
    const std::vector<u8> *v = find(key);
    if (!v) return false;
    out = *v;
    return true;
}

void WorldState::put(u32 key, std::vector<u8> value)
{
    auto it = std::lower_bound(entries.begin(), entries.end(), key,
                               [](const StateEntry &e, u32 k) { return e.key < k; });
    if (it == entries.end() || it->key != key) {
        entries.insert(it, StateEntry{key, std::move(value)});
    } else {
        it->value = std::move(value);
    }
}

bool WorldState::erase(u32 key)
{
    auto it = std::lower_bound(entries.begin(), entries.end(), key,
                               [](const StateEntry &e, u32 k) { return e.key < k; });
    if (it == entries.end() || it->key != key) return false;
    entries.erase(it);
    return true;
}

void WorldState::clear()
{
    tick = 0;
    entries.clear();
}

bool encode_frame(u32 magic, const std::vector<u8> &payload, std::vector<u8> &out, u64 mac_key)
{
    if (payload.size() > kMaxPersistPayload) return false;
    const u16 version = mac_key ? kPersistAuthVersion : kPersistVersion;
    std::vector<u8> frame;
    frame.reserve(kPersistFrameHeaderSize + payload.size() +
                  (mac_key ? kPersistAuthTagSize : 0));
    wr32(frame, magic);
    wr16(frame, version);
    wr16(frame, 0);
    wr32(frame, static_cast<u32>(payload.size()));
    wr32(frame, frame_crc(payload.data(), payload.size()));
    frame.insert(frame.end(), payload.begin(), payload.end());
    if (mac_key) wr64(frame, security::mac64(payload.data(), payload.size(), mac_key));
    out = std::move(frame);
    return true;
}

bool encode_state_frame(const std::vector<u8> &payload, std::vector<u8> &out, u64 mac_key)
{
    return encode_frame(kStateFrameMagic, payload, out, mac_key);
}

bool decode_state_frame(u32 magic, const u8 *data, std::size_t len, std::vector<u8> &payload_out,
                        u64 mac_key)
{
    if (!data || len < kPersistFrameHeaderSize) return false;
    std::size_t pos = 0;
    u32 m = 0, plen = 0, crc = 0;
    u16 ver = 0, reserved = 0;
    if (!rd32(data, len, pos, m) || !rd16(data, len, pos, ver) ||
        !rd16(data, len, pos, reserved) || !rd32(data, len, pos, plen) ||
        !rd32(data, len, pos, crc)) return false;
    if (m != magic || reserved != 0) return false;
    if (plen > kMaxPersistPayload) return false;
    const std::size_t rem = len - pos;
    if (ver == kPersistVersion && mac_key == 0) {
        if (rem != plen) return false;
    } else if (ver == kPersistAuthVersion && mac_key != 0) {
        if (rem != plen + kPersistAuthTagSize) return false;
        u64 tag = 0;
        std::size_t tag_pos = pos + plen;
        if (!rd64(data, len, tag_pos, tag)) return false;
        if (tag != security::mac64(data + pos, plen, mac_key)) return false;
    } else {
        return false;
    }
    if (frame_crc(data + pos, plen) != crc) return false;
    payload_out.assign(data + pos, data + pos + plen);
    return true;
}

bool encode_world_state(const WorldState &state, std::vector<u8> &out)
{
    if (state.entries.size() > kMaxStateEntries) return false;
    std::vector<u8> buf;
    wr32(buf, state.tick);
    wr32(buf, static_cast<u32>(state.entries.size()));
    for (std::size_t i = 0; i < state.entries.size(); ++i) {
        const StateEntry &e = state.entries[i];
        if (i > 0 && e.key <= state.entries[i - 1].key) return false;
        if (e.value.size() > kMaxPersistPayload - 8 ||
            buf.size() > kMaxPersistPayload - 8 - e.value.size()) return false;
        wr32(buf, e.key);
        wr32(buf, static_cast<u32>(e.value.size()));
        buf.insert(buf.end(), e.value.begin(), e.value.end());
    }
    out = std::move(buf);
    return true;
}

bool decode_world_state(const u8 *data, std::size_t len, WorldState &out)
{
    if (!data || len < 8) return false;
    std::size_t pos = 0;
    WorldState s;
    u32 count = 0;
    if (!rd32(data, len, pos, s.tick) || !rd32(data, len, pos, count)) return false;
    if (count > kMaxStateEntries) return false;
    s.entries.reserve(count);
    for (u32 i = 0; i < count; ++i) {
        StateEntry e;
        u32 vlen = 0;
        if (!rd32(data, len, pos, e.key) || !rd32(data, len, pos, vlen)) return false;
        if (vlen > kMaxPersistPayload || vlen > len - pos) return false;
        if (e.key == 0 || (!s.entries.empty() && e.key <= s.entries.back().key)) return false;
        e.value.assign(data + pos, data + pos + vlen);
        pos += vlen;
        s.entries.push_back(std::move(e));
    }
    if (pos != len) return false;
    out = std::move(s);
    return true;
}

bool encode_snapshot_blob(const Snapshot &snap, std::vector<u8> &out, u64 mac_key)
{
    if (snap.mask.size() > kMaxSnapshotMaskBytes ||
        snap.fields.size() > kMaxSnapshotFields) return false;
    u32 bits = 0;
    for (u8 b : snap.mask) bits += popcount8(b);
    if (bits != snap.fields.size()) return false;
    if (!snap.mask.empty()) {
        u32 unused_bits = (8 - (snap.mask.size() * 8) % 8) % 8;
        if (unused_bits && (snap.mask.back() >> (8 - unused_bits)) != 0) return false;
    }
    std::vector<u8> payload;
    wr32(payload, snap.tick);
    wr32(payload, snap.base_tick);
    wr32(payload, static_cast<u32>(snap.mask.size()));
    payload.insert(payload.end(), snap.mask.begin(), snap.mask.end());
    wr32(payload, static_cast<u32>(snap.fields.size()));
    for (u32 v : snap.fields) wr32(payload, v);
    return encode_frame(kSnapshotFrameMagic, payload, out, mac_key);
}

bool decode_snapshot_blob(const u8 *data, std::size_t len, Snapshot &out, u64 mac_key)
{
    std::vector<u8> payload;
    if (!decode_state_frame(kSnapshotFrameMagic, data, len, payload, mac_key)) return false;
    std::size_t pos = 0;
    Snapshot s;
    u32 mask_len = 0, field_len = 0;
    if (!rd32(payload.data(), payload.size(), pos, s.tick) ||
        !rd32(payload.data(), payload.size(), pos, s.base_tick) ||
        !rd32(payload.data(), payload.size(), pos, mask_len)) return false;
    if (mask_len > kMaxSnapshotMaskBytes || mask_len > payload.size() - pos) return false;
    s.mask.assign(payload.data() + pos, payload.data() + pos + mask_len);
    pos += mask_len;
    if (mask_len > 0) {
        u32 unused_bits = (8 - (mask_len * 8) % 8) % 8;
        if (unused_bits && (s.mask.back() >> (8 - unused_bits)) != 0) return false;
    }
    if (!rd32(payload.data(), payload.size(), pos, field_len)) return false;
    if (field_len > kMaxSnapshotFields || field_len > (payload.size() - pos) / 4) return false;
    s.fields.reserve(field_len);
    for (u32 i = 0; i < field_len; ++i) {
        u32 v = 0;
        if (!rd32(payload.data(), payload.size(), pos, v)) return false;
        s.fields.push_back(v);
    }
    if (pos != payload.size()) return false;
    u32 bits = 0;
    for (u8 b : s.mask) bits += popcount8(b);
    if (bits != field_len) return false;
    out = std::move(s);
    return true;
}

bool apply_wal_op(const WalOp &op, WorldState &state)
{
    if (op.key == 0 || (op.type != WalOpType::Put && op.type != WalOpType::Delete)) return false;
    if (op.type == WalOpType::Put) {
        state.put(op.key, op.value);
    } else {
        state.erase(op.key);
    }
    state.tick = op.tick;
    return true;
}

bool Wal::append(const WalOp &op)
{
    if (op.key == 0 || (op.type != WalOpType::Put && op.type != WalOpType::Delete)) return false;
    if (op.value.size() > kMaxPersistPayload) return false;
    if (!records_.empty() && op.seq <= records_.back().seq) return false;
    if (records_.size() >= kMaxWalRecords) return false;
    records_.push_back(op);
    return true;
}

bool Wal::serialize(std::vector<u8> &out, u64 mac_key) const
{
    if (records_.size() > kMaxWalRecords) return false;
    std::vector<u8> payload;
    wr32(payload, static_cast<u32>(records_.size()));
    for (const WalOp &op : records_) {
        if (op.value.size() > kMaxPersistPayload - 21 ||
            payload.size() > kMaxPersistPayload - 21 - op.value.size()) return false;
        wr64(payload, op.seq);
        wr32(payload, op.tick);
        payload.push_back(static_cast<u8>(op.type));
        wr32(payload, op.key);
        wr32(payload, static_cast<u32>(op.value.size()));
        payload.insert(payload.end(), op.value.begin(), op.value.end());
    }
    return encode_frame(kWalFrameMagic, payload, out, mac_key);
}

bool Wal::deserialize(const u8 *data, std::size_t len, u64 mac_key)
{
    std::vector<u8> payload;
    if (!decode_state_frame(kWalFrameMagic, data, len, payload, mac_key)) return false;
    std::size_t pos = 0;
    u32 count = 0;
    if (!rd32(payload.data(), payload.size(), pos, count)) return false;
    if (count > kMaxWalRecords) return false;
    std::vector<WalOp> ops;
    ops.reserve(count);
    u64 prev = 0;
    for (u32 i = 0; i < count; ++i) {
        WalOp op;
        u8 type = 0;
        u32 vlen = 0;
        if (!rd64(payload.data(), payload.size(), pos, op.seq) ||
            !rd32(payload.data(), payload.size(), pos, op.tick)) return false;
        if (payload.size() - pos < 1) return false;
        type = payload[pos++];
        if (type != static_cast<u8>(WalOpType::Put) && type != static_cast<u8>(WalOpType::Delete))
            return false;
        op.type = static_cast<WalOpType>(type);
        if (!rd32(payload.data(), payload.size(), pos, op.key) ||
            !rd32(payload.data(), payload.size(), pos, vlen)) return false;
        if (vlen > kMaxPersistPayload || vlen > payload.size() - pos) return false;
        op.value.assign(payload.data() + pos, payload.data() + pos + vlen);
        pos += vlen;
        if (op.key == 0 || (i > 0 && op.seq <= prev)) return false;
        prev = op.seq;
        ops.push_back(std::move(op));
    }
    if (pos != payload.size()) return false;
    records_ = std::move(ops);
    return true;
}

bool Wal::replay(const WorldState &base, WorldState &out) const
{
    WorldState s = base;
    for (const WalOp &op : records_) {
        if (!apply_wal_op(op, s)) return false;
    }
    out = std::move(s);
    return true;
}

void Wal::clear()
{
    records_.clear();
}

bool MemoryStore::read(const std::string &path, std::vector<u8> &out) const
{
    if (path.empty()) return false;
    auto it = files_.find(path);
    if (it == files_.end()) return false;
    out = it->second;
    return true;
}

bool MemoryStore::write(const std::string &path, const std::vector<u8> &data)
{
    if (path.empty() || data.size() > kMaxPersistPayload) return false;
    files_[path] = data;
    return true;
}

bool MemoryStore::exists(const std::string &path) const
{
    return !path.empty() && files_.find(path) != files_.end();
}

void MemoryStore::clear()
{
    files_.clear();
}

bool VfsStore::read(const std::string &path, std::vector<u8> &out) const
{
    return vfs_ && vfs_->read_file(path, out);
}

bool VfsStore::write(const std::string &path, const std::vector<u8> &data)
{
    return vfs_ && data.size() <= kMaxPersistPayload && vfs_->write_file(path, data);
}

bool VfsStore::exists(const std::string &path) const
{
    return vfs_ && vfs_->exists(path);
}

VfsStore::~VfsStore()
{
    file_lock_.unlock();
}

bool VfsStore::lock(const std::string &path)
{
    std::string real;
    if (!vfs_ || !vfs_->writable_path(path, &real)) return false;
    return file_lock_.lock(real + ".lock");
}

void VfsStore::unlock()
{
    file_lock_.unlock();
}

bool VfsStore::atomic_write(const std::string &path, const std::vector<u8> &data)
{
    if (!vfs_ || path.empty() || data.size() > kMaxPersistPayload) return false;
    const std::string tmp = path + ".octatmp";
    if (!vfs_->write_file(tmp, data)) return false;
    if (!vfs_->rename_file(tmp, path)) {
        vfs_->remove_file(tmp);
        return false;
    }
    return true;
}

bool StateJournal::encode_payload(const WorldState &state, std::vector<u8> &out) const
{
    if (hooks.encode_state) return hooks.encode_state(state, out);
    return encode_world_state(state, out);
}

bool StateJournal::decode_payload(const u8 *data, std::size_t len, WorldState &out) const
{
    if (hooks.decode_state) return hooks.decode_state(data, len, out);
    return decode_world_state(data, len, out);
}

bool StateJournal::open(SnapshotStore *store, const std::string &state_path,
                        const std::string &wal_path)
{
    if (!store || state_path.empty()) return false;
    close();
    if (!store->lock(state_path)) return false;
    WorldState loaded;
    Wal loaded_wal;
    std::vector<u8> raw;
    if (store->read(state_path, raw)) {
        std::vector<u8> payload;
        if (!decode_state_frame(kStateFrameMagic, raw.data(), raw.size(), payload,
                                hooks.mac_key) ||
            !decode_payload(payload.data(), payload.size(), loaded)) {
            store->unlock();
            return false;
        }
    }
    if (!wal_path.empty() && store->read(wal_path, raw) &&
        !loaded_wal.deserialize(raw.data(), raw.size(), hooks.mac_key)) {
        store->unlock();
        return false;
    }
    store_ = store;
    state_path_ = state_path;
    wal_path_ = wal_path;
    committed_ = std::move(loaded);
    staged_ = committed_;
    wal_ = std::move(loaded_wal);
    staged_wal_ = wal_;
    dirty_ = false;
    return true;
}

void StateJournal::close()
{
    if (store_) store_->unlock();
    store_ = nullptr;
    state_path_.clear();
    wal_path_.clear();
    committed_.clear();
    staged_.clear();
    wal_.clear();
    staged_wal_.clear();
    dirty_ = false;
}

bool StateJournal::load(WorldState &out) const
{
    if (!store_) return false;
    std::vector<u8> raw, payload;
    if (!store_->read(state_path_, raw)) return false;
    if (!decode_state_frame(kStateFrameMagic, raw.data(), raw.size(), payload, hooks.mac_key))
        return false;
    return decode_payload(payload.data(), payload.size(), out);
}

bool StateJournal::write_snapshot(const WorldState &state, std::vector<u8> &bytes_out)
{
    std::vector<u8> payload, frame;
    if (!encode_payload(state, payload)) return false;
    if (!encode_state_frame(payload, frame, hooks.mac_key)) return false;
    if (!store_->atomic_write(state_path_, frame)) return false;
    std::vector<u8> check;
    if (!store_->read(state_path_, check) || check != frame) return false;
    bytes_out = std::move(frame);
    return true;
}

bool StateJournal::stage(const WalOp &op)
{
    if (!store_) return false;
    if (!staged_wal_.append(op)) return false;
    apply_wal_op(op, staged_);
    dirty_ = true;
    return true;
}

bool StateJournal::stage_state(const WorldState &state)
{
    if (!store_) return false;
    std::vector<u8> payload;
    if (!encode_payload(state, payload)) return false;
    staged_ = state;
    dirty_ = true;
    return true;
}

bool StateJournal::commit()
{
    if (!store_ || !dirty_) return false;
    bool had_state = store_->exists(state_path_);
    std::vector<u8> old_state;
    if (had_state && !store_->read(state_path_, old_state)) {
        rollback();
        return false;
    }
    bool had_wal = !wal_path_.empty() && store_->exists(wal_path_);
    std::vector<u8> old_wal;
    if (had_wal && !store_->read(wal_path_, old_wal)) {
        rollback();
        return false;
    }
    // 保证回滚时总能写回一个合法基线快照
    if (!had_state) {
        std::vector<u8> empty_payload, empty_frame;
        if (!encode_payload(WorldState{}, empty_payload) ||
            !encode_state_frame(empty_payload, empty_frame, hooks.mac_key) ||
            !store_->atomic_write(state_path_, empty_frame)) {
            rollback();
            return false;
        }
    }
    std::vector<u8> new_wal;
    if (!wal_path_.empty()) {
        if (!staged_wal_.serialize(new_wal, hooks.mac_key) ||
            !store_->atomic_write(wal_path_, new_wal)) {
            if (had_wal) store_->atomic_write(wal_path_, old_wal);
            rollback();
            return false;
        }
    }
    std::vector<u8> new_state;
    if (!write_snapshot(staged_, new_state)) {
        if (had_state) store_->atomic_write(state_path_, old_state);
        if (had_wal) store_->atomic_write(wal_path_, old_wal);
        rollback();
        return false;
    }
    u64 ops = staged_wal_.record_count() - wal_.record_count();
    wal_ = std::move(staged_wal_);
    committed_ = staged_;
    dirty_ = false;
    ++commits_;
    applied_ops_ += ops;
    if (hooks.on_commit) hooks.on_commit(state_path_, ops);
    return true;
}

void StateJournal::rollback()
{
    staged_ = committed_;
    staged_wal_ = wal_;
    dirty_ = false;
    ++rollbacks_;
    if (hooks.on_rollback) hooks.on_rollback(state_path_);
}

bool StateJournal::save(const WorldState &state)
{
    if (!store_) return false;
    std::vector<u8> payload;
    if (!encode_payload(state, payload)) return false;
    bool had_state = store_->exists(state_path_);
    std::vector<u8> old_state;
    if (had_state && !store_->read(state_path_, old_state)) return false;
    bool had_wal = !wal_path_.empty() && store_->exists(wal_path_);
    std::vector<u8> old_wal;
    if (had_wal && !store_->read(wal_path_, old_wal)) return false;
    Wal empty_wal;
    std::vector<u8> empty_wal_frame;
    if (!wal_path_.empty()) {
        if (!empty_wal.serialize(empty_wal_frame, hooks.mac_key) ||
            !store_->atomic_write(wal_path_, empty_wal_frame))
            return false;
    }
    std::vector<u8> frame;
    if (!write_snapshot(state, frame)) {
        if (had_state) store_->atomic_write(state_path_, old_state);
        if (had_wal) store_->atomic_write(wal_path_, old_wal);
        return false;
    }
    committed_ = state;
    staged_ = state;
    wal_.clear();
    staged_wal_.clear();
    dirty_ = false;
    ++commits_;
    if (hooks.on_commit) hooks.on_commit(state_path_, 0);
    return true;
}

bool StateJournal::recover(WorldState &out)
{
    if (!store_) return false;
    std::vector<u8> raw, payload;
    WorldState base;
    if (store_->read(state_path_, raw)) {
        if (!decode_state_frame(kStateFrameMagic, raw.data(), raw.size(), payload,
                                hooks.mac_key) ||
            !decode_payload(payload.data(), payload.size(), base)) return false;
    }
    Wal replay_wal;
    if (!wal_path_.empty() && store_->read(wal_path_, raw)) {
        if (!replay_wal.deserialize(raw.data(), raw.size(), hooks.mac_key)) return false;
    }
    WorldState recovered;
    if (!replay_wal.replay(base, recovered)) return false;
    u32 count = static_cast<u32>(replay_wal.record_count());
    committed_ = recovered;
    staged_ = recovered;
    wal_ = std::move(replay_wal);
    staged_wal_ = wal_;
    dirty_ = false;
    ++recoveries_;
    applied_ops_ += count;
    if (hooks.on_recover) hooks.on_recover(state_path_, count);
    out = committed_;
    return true;
}

}  // namespace octa::net
