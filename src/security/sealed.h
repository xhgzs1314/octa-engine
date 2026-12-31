#pragma once

#include "core/types.h"
#include "security/hash.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <type_traits>
#include <vector>

namespace octa::security {

// 抗多点同时篡改的密封状态：
// - 真实值拆为 kShards 个随机 XOR 分片，另存 kBackups(奇数) 个异址掩码备份；
// - 分片与备份在物理槽中交错，逻辑角色与盐/摘要一起加密，每次 rotate 重排槽位映射；
// - 读取时以「MAC 完好 + 值指纹吻合 + 多数表决(quorum)」选出可信值，并完整重建
//   全部分片与备份（任意个分片 + 不超过 floor(kBackups/2) 个备份被同时改写均可自愈）；
// - 超过 quorum 容错上限则明确上报 unrecoverable，绝不返回被污染的值。
// 注意：这是提高篡改成本的工程原语，不是密码学安全的多方计算或防内核/DMA 读取。
template <typename T, std::size_t kShards = 3, std::size_t kBackups = 5>
class SealedState {
    static_assert(std::is_trivially_copyable<T>::value, "SealedState requires trivial type");
    static_assert(sizeof(T) <= sizeof(u64), "SealedState supports scalar <= 8 bytes");
    static_assert(kShards >= 2, "SealedState needs at least 2 shards");
    static_assert(kBackups >= 3 && (kBackups % 2) == 1, "SealedState needs odd backups >= 3");

public:
    static constexpr std::size_t kCells = kShards + kBackups;
    static constexpr std::size_t kQuorum = kBackups / 2 + 1;

    struct Cell {
        u64 payload = 0;
        u64 salt = 0;
        u32 role_enc = 0;
        u32 tag16 = 0;
    };

    SealedState() = default;

    bool init(T value)
    {
        key_ = Entropy::mix();
        epoch_ = 0;
        tamper_count_ = 0;
        recovered_count_ = 0;
        unrecoverable_count_ = 0;
        return encode(bits_of(value));
    }

    // 读取并校验；tampered 表示检测到篡改；unrecoverable 表示超出 quorum 容错并拒绝返回值
    T get(bool &tampered, bool *unrecoverable = nullptr)
    {
        tampered = false;
        if (unrecoverable) *unrecoverable = false;
        u64 bits = 0;
        if (!decode(bits, &tampered, unrecoverable)) return T{};
        return value_of(bits);
    }

    bool set(T value) { return encode(bits_of(value)); }

    // 值不变，重排物理槽映射并重随机化全部分片/备份/盐/密钥
    bool rotate()
    {
        bool tampered = false;
        u64 bits = 0;
        if (!decode(bits, &tampered, nullptr) || tampered) return false;
        return encode(bits);
    }

    bool check_integrity()
    {
        bool tampered = false;
        u64 bits = 0;
        return decode(bits, &tampered, nullptr) && !tampered;
    }

    u32 tamper_count() const { return tamper_count_; }
    u32 recovered_count() const { return recovered_count_; }
    u32 unrecoverable_count() const { return unrecoverable_count_; }
    u32 epoch() const { return epoch_; }

    // 全部物理槽地址（交错的分片 + 备份），供 CE 多点篡改实测
    std::size_t cell_addresses(std::uintptr_t out[], std::size_t cap) const
    {
        const std::size_t n = cap < kCells ? cap : kCells;
        for (std::size_t i = 0; i < n; ++i) {
            out[i] = reinterpret_cast<std::uintptr_t>(&cells_[i]);
        }
        return n;
    }

    // 按逻辑分片序号返回其当前所在物理槽地址（rotate 后会变化）
    std::size_t shard_addresses(std::uintptr_t out[], std::size_t cap) const
    {
        const std::size_t n = cap < kShards ? cap : kShards;
        std::uintptr_t all[kCells] = {};
        cell_addresses(all, kCells);
        u32 slot_of[kCells] = {};
        if (!role_layout(slot_of)) return 0;
        for (std::size_t i = 0; i < n; ++i) out[i] = all[slot_of[i]];
        return n;
    }

    // 按逻辑备份序号返回其当前所在物理槽地址（rotate 后会变化）
    std::size_t backup_addresses(std::uintptr_t out[], std::size_t cap) const
    {
        const std::size_t n = cap < kBackups ? cap : kBackups;
        std::uintptr_t all[kCells] = {};
        cell_addresses(all, kCells);
        u32 slot_of[kCells] = {};
        if (!role_layout(slot_of)) return 0;
        for (std::size_t i = 0; i < n; ++i) out[i] = all[slot_of[kShards + i]];
        return n;
    }

    const void *primary_address() const { return &cells_[0]; }
    const void *backup_address() const
    {
        u32 slot_of[kCells] = {};
        if (!role_layout(slot_of)) return nullptr;
        return &cells_[slot_of[kShards]];
    }

private:
    static u64 bits_of(T value)
    {
        u64 bits = 0;
        for (std::size_t i = 0; i < sizeof(T); ++i) {
            bits |= static_cast<u64>(reinterpret_cast<const u8 *>(&value)[i]) << (8 * i);
        }
        return bits & mask_for_size();
    }

    static T value_of(u64 bits)
    {
        T value{};
        for (std::size_t i = 0; i < sizeof(T); ++i) {
            reinterpret_cast<u8 *>(&value)[i] = static_cast<u8>((bits >> (8 * i)) & 0xffu);
        }
        return value;
    }

    static u64 mask_for_size()
    {
        return sizeof(T) == 8 ? ~0ull : ((1ull << (8 * sizeof(T))) - 1ull);
    }

    u32 role_mask(u64 salt) const
    {
        return static_cast<u32>(
            combine64(key_, combine64(salt, 0x9e3779b97f4a7c15ull ^ epoch_)));
    }

    u32 cell_tag(const Cell &c, u32 logical) const
    {
        return static_cast<u32>(mac64(&c.payload, sizeof(c.payload),
                                      combine64(key_, combine64(c.salt, logical)))) &
               0xffffu;
    }

    u64 cells_mac() const
    {
        return mac64(cells_.data(), cells_.size() * sizeof(Cell),
                     combine64(key_, epoch_));
    }

    u64 value_mac(u64 bits) const
    {
        return mac64(&bits, sizeof(bits), key_ ^ 0xd6e8feb86659fd93ull);
    }

    // 反解每个物理槽的逻辑角色，返回是否为 0..kCells-1 的合法排列
    bool role_layout(u32 slot_of[kCells]) const
    {
        bool seen[kCells] = {};
        for (std::size_t s = 0; s < kCells; ++s) {
            const Cell &c = cells_[s];
            const u32 logical = c.role_enc ^ role_mask(c.salt);
            if (logical >= kCells || seen[logical]) return false;
            seen[logical] = true;
            slot_of[logical] = static_cast<u32>(s);
        }
        return true;
    }

    bool encode(u64 bits)
    {
        ++epoch_;
        u64 rng = Entropy::mix() ^ (bits << 1) ^ epoch_;

        u32 order[kCells] = {};
        std::iota(order, order + kCells, 0u);
        for (std::size_t i = kCells; i > 1; --i) {
            const std::size_t j = static_cast<std::size_t>(splitmix64(rng) % i);
            std::swap(order[i - 1], order[j]);
        }

        u64 shards[kShards] = {};
        u64 xor_all = 0;
        for (std::size_t i = 0; i + 1 < kShards; ++i) {
            shards[i] = splitmix64(rng);
            xor_all ^= shards[i];
        }
        shards[kShards - 1] = bits ^ xor_all;

        for (std::size_t logical = 0; logical < kCells; ++logical) {
            const u64 raw = logical < kShards ? shards[logical] : bits;
            Cell &c = cells_[order[logical]];
            c.salt = splitmix64(rng);
            c.payload = raw ^ c.salt;
            c.role_enc = static_cast<u32>(logical) ^ role_mask(c.salt);
            c.tag16 = cell_tag(c, static_cast<u32>(logical));
        }
        value_mac_ = value_mac(bits);
        cells_mac_ = cells_mac();
        return true;
    }

    bool decode(u64 &out_bits, bool *tampered, bool *unrecoverable)
    {
        u32 slot_of[kCells] = {};
        const bool layout_ok = role_layout(slot_of);
        bool intact = layout_ok && (cells_mac() == cells_mac_);
        u64 bits = 0;
        if (layout_ok) {
            for (std::size_t i = 0; i < kShards; ++i) {
                const Cell &c = cells_[slot_of[i]];
                bits ^= (c.payload ^ c.salt);
            }
            bits &= mask_for_size();
            if (intact && value_mac(bits) != value_mac_) intact = false;
        }
        if (intact) {
            out_bits = bits;
            return true;
        }
        if (tampered) *tampered = true;
        ++tamper_count_;

        // 多数表决：遍历全部物理槽，仅采信 tag16 + 值指纹均吻合的槽（含备份与角色被改的槽）
        u64 votes[kCells] = {};
        std::size_t counts[kCells] = {};
        std::size_t distinct = 0;
        for (std::size_t s = 0; s < kCells; ++s) {
            const Cell &c = cells_[s];
            const u32 logical = c.role_enc ^ role_mask(c.salt);
            if (logical >= kCells || c.tag16 != cell_tag(c, logical)) continue;
            const u64 candidate = (c.payload ^ c.salt) & mask_for_size();
            if (value_mac(candidate) != value_mac_) continue;
            std::size_t found = distinct;
            for (std::size_t k = 0; k < distinct; ++k) {
                if (votes[k] == candidate) { found = k; break; }
            }
            if (found == distinct) {
                votes[distinct] = candidate;
                counts[distinct] = 1;
                ++distinct;
            } else {
                ++counts[found];
            }
        }

        std::size_t best = 0;
        for (std::size_t k = 1; k < distinct; ++k) {
            if (counts[k] > counts[best]) best = k;
        }
        if (distinct == 0 || counts[best] < kQuorum) {
            ++unrecoverable_count_;
            if (unrecoverable) *unrecoverable = true;
            return false;
        }

        const u64 trusted = votes[best];
        ++recovered_count_;
        encode(trusted);  // 完整重建全部分片与备份，并轮换密钥/盐/槽位
        out_bits = trusted;
        return true;
    }

    std::array<Cell, kCells> cells_;
    u64 key_ = 0;
    u64 value_mac_ = 0;
    u64 cells_mac_ = 0;
    u32 epoch_ = 0;
    u32 tamper_count_ = 0;
    u32 recovered_count_ = 0;
    u32 unrecoverable_count_ = 0;
};

// 蜜罐诱饵值池：外观逼真的假关键数值 + 异址镜像，捕捉扫描器/盲目写值脚本
class DecoyField {
public:
    bool init(u32 count, u32 low, u32 high);
    bool check_tamper(u32 &touched_index) const;
    u32 value(u32 index) const;
    u32 count() const;
    const void *address_of(u32 index) const;
    void refresh();

private:
    struct Entry {
        u32 value = 0;
        u32 mirror = 0;
        u32 original = 0;
    };
    std::vector<Entry> entries_;
    u32 low_ = 0;
    u32 high_ = 100;
    u64 seed_ = 0;
};

}  // namespace octa::security
