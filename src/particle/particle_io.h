#pragma once

#include "particle/particle.h"

#include <cstddef>
#include <vector>

namespace octa::particle {

constexpr u16 kParticleEffectVersion = 1;
constexpr u32 kMaxEffectEmitters = 256;
constexpr u32 kMaxEffectFields = 1024;

// 粒子效果资源：多发射器 + 模拟参数 + 力场列表（可版本化序列化）。
struct ParticleEffect {
    std::vector<Emitter> emitters{};
    SimulationParams simulation{};
    std::vector<ForceField> fields{};
};

// 序列化为版本化二进制（magic "OCTP" + version + payload 长度 + CRC32）。
// 描述非法或写入失败返回 false，且不修改 out。
bool serialize_particle_effect(const ParticleEffect &effect, std::vector<u8> &out);

// 反序列化：magic/版本/长度/CRC/参数校验任一失败返回 false，且不修改 out。
bool deserialize_particle_effect(const u8 *data, std::size_t size, ParticleEffect &out);

// 本地文件读写（UTF-8 本地路径，纯文件流；失败不修改 out）。
bool save_particle_effect(const ParticleEffect &effect, const char *path);
bool load_particle_effect(const char *path, ParticleEffect &out);

// 标准 CRC32（IEEE 802.3，反射多项式 0xEDB88320）。
u32 particle_effect_crc32(const u8 *data, std::size_t size);

}  // namespace octa::particle
