#include "app/engine.h"
#include "core/command.h"
#include "core/config.h"
#include "ecs/ecs.h"
#include "editor/editor.h"
#include "editor/prefab.h"
#include "editor/ui.h"
#include "editor/undo.h"
#include "io/scene_format.h"
#include "core/frame_clock.h"
#include "core/input.h"
#include "core/log.h"
#include "core/math.h"
#include "platform/paths.h"
#include "platform/process.h"
#include "render/deferred.h"
#include "scene/scene_manager.h"
#include "platform/window.h"
#include "resource/animated_mesh.h"
#include "resource/animation.h"
#include "resource/image.h"
#include "resource/iqm_loader.h"
#include "resource/md3_loader.h"
#include "resource/md5_loader.h"
#include "resource/md2_loader.h"
#include "resource/obj_loader.h"
#include "resource/smd_loader.h"
#include "resource/resource_registry.h"
#include "resource/vfs.h"
#include "rhi/gl/gl_device.h"
#include "rhi/rhi.h"
#include "script/qot_host.h"
#include "script/scene_config.h"
#include "render/renderer.h"
#include "world/bih.h"
#include "world/cube_world.h"
#include "world/frustum.h"
#include "world/lightmap.h"
#include "world/ogz_loader.h"
#include "world/pvs.h"
#include "texcodec/texcodec.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <random>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <vector>
#include <zlib.h>

#include "verify/verify.h"

namespace octa::verify {
using namespace octa;
using namespace octa::render;

struct Verifier {
    u32 passed = 0;
    u32 failed = 0;

    bool check(bool cond, const char *name)
    {
        if (cond) {
            ++passed;
            log(LogLevel::Info, "[verify] PASS %s", name);
        } else {
            ++failed;
            log(LogLevel::Error, "[verify] FAIL %s", name);
        }
        return cond;
    }
};

u8 float_to_byte(f32 value)
{
    return static_cast<u8>(clampf(value, 0.0f, 1.0f) * 255.0f + 0.5f);
}

bool cpu_decode_bc7_cb(u32 width, u32 height, const u8 *block_data, u8 *rgba_out, void *)
{
    if (!block_data || !rgba_out || width == 0 || height == 0 || (width % 4) != 0 ||
        (height % 4) != 0) {
        return false;
    }
    const u32 bx = width / 4;
    const u32 by = height / 4;
    for (u32 y = 0; y < by; ++y) {
        for (u32 x = 0; x < bx; ++x) {
            texcodec::BlockPixels pixels{};
            if (texcodec::bc7_decode_block(block_data + (y * bx + x) * 16, pixels) !=
                texcodec::Status::Ok) {
                return false;
            }
            for (u32 ty = 0; ty < 4; ++ty) {
                for (u32 tx = 0; tx < 4; ++tx) {
                    const texcodec::Rgba8 &c = pixels[ty][tx];
                    u8 *dst = rgba_out + ((y * 4 + ty) * width + (x * 4 + tx)) * 4;
                    dst[0] = c.r;
                    dst[1] = c.g;
                    dst[2] = c.b;
                    dst[3] = c.a;
                }
            }
        }
    }
    return true;
}

bool cpu_decode_astc_cb(u32 width, u32 height, const u8 *block_data, u8 *rgba_out, void *)
{
    if (!block_data || !rgba_out || width == 0 || height == 0 || (width % 4) != 0 ||
        (height % 4) != 0) {
        return false;
    }
    const u32 bx = width / 4;
    const u32 by = height / 4;
    for (u32 y = 0; y < by; ++y) {
        for (u32 x = 0; x < bx; ++x) {
            texcodec::BlockPixels pixels{};
            if (texcodec::astc4x4_decode_block(block_data + (y * bx + x) * 16, pixels) !=
                texcodec::Status::Ok) {
                return false;
            }
            for (u32 ty = 0; ty < 4; ++ty) {
                for (u32 tx = 0; tx < 4; ++tx) {
                    const texcodec::Rgba8 &c = pixels[ty][tx];
                    u8 *dst = rgba_out + ((y * 4 + ty) * width + (x * 4 + tx)) * 4;
                    dst[0] = c.r;
                    dst[1] = c.g;
                    dst[2] = c.b;
                    dst[3] = c.a;
                }
            }
        }
    }
    return true;
}

f32 pixel_luma(const u8 *p)
{
    return 0.2126f * static_cast<f32>(p[0]) + 0.7152f * static_cast<f32>(p[1]) +
           0.0722f * static_cast<f32>(p[2]);
}

f32 non_clear_ratio(const std::vector<u8> &pixels, u32 w, u32 h, const u8 clear_rgb[3])
{
    if (w == 0 || h == 0 || pixels.size() < static_cast<std::size_t>(w) * h * 4) return 0.0f;
    const std::size_t total = static_cast<std::size_t>(w) * h;
    std::size_t count = 0;
    for (std::size_t i = 0; i < total; ++i) {
        const u8 *p = &pixels[i * 4];
        const int diff = std::abs(static_cast<int>(p[0]) - static_cast<int>(clear_rgb[0])) +
                         std::abs(static_cast<int>(p[1]) - static_cast<int>(clear_rgb[1])) +
                         std::abs(static_cast<int>(p[2]) - static_cast<int>(clear_rgb[2]));
        if (diff > 12) ++count;
    }
    return static_cast<f32>(static_cast<double>(count) / static_cast<double>(total));
}

f32 non_clear_ratio_f32(const std::vector<f32> &pixels, u32 w, u32 h, const f32 clear_rgb[3],
                        f32 threshold = 0.05f)
{
    if (w == 0 || h == 0 || pixels.size() < static_cast<std::size_t>(w) * h * 4) return 0.0f;
    const std::size_t total = static_cast<std::size_t>(w) * h;
    std::size_t count = 0;
    for (std::size_t i = 0; i < total; ++i) {
        const f32 *p = &pixels[i * 4];
        const f32 diff = std::fabs(p[0] - clear_rgb[0]) + std::fabs(p[1] - clear_rgb[1]) +
                         std::fabs(p[2] - clear_rgb[2]);
        if (diff > threshold) ++count;
    }
    return static_cast<f32>(static_cast<double>(count) / static_cast<double>(total));
}

f32 average_luma_box(const std::vector<u8> &pixels, u32 w, u32 h,
                     u32 x0, u32 y0, u32 bw, u32 bh)
{
    if (w == 0 || h == 0 || bw == 0 || bh == 0 ||
        pixels.size() < static_cast<std::size_t>(w) * h * 4) {
        return 0.0f;
    }
    const u32 x1 = std::min(x0 + bw, w);
    const u32 y1 = std::min(y0 + bh, h);
    if (x0 >= x1 || y0 >= y1) return 0.0f;
    f64 sum = 0.0;
    u32 count = 0;
    for (u32 y = y0; y < y1; ++y) {
        for (u32 x = x0; x < x1; ++x) {
            sum += pixel_luma(&pixels[(static_cast<std::size_t>(y) * w + x) * 4]);
            ++count;
        }
    }
    return count > 0 ? static_cast<f32>(sum / static_cast<f64>(count)) : 0.0f;
}

f32 corner_luma(const std::vector<u8> &pixels, u32 w, u32 h, u32 box)
{
    if (w < box * 2 || h < box * 2) box = std::min(w / 2, h / 2);
    if (box == 0) return 0.0f;
    const f32 a = average_luma_box(pixels, w, h, 0, 0, box, box);
    const f32 b = average_luma_box(pixels, w, h, w - box, 0, box, box);
    const f32 c = average_luma_box(pixels, w, h, 0, h - box, box, box);
    const f32 d = average_luma_box(pixels, w, h, w - box, h - box, box, box);
    return (a + b + c + d) * 0.25f;
}

f32 center_luma(const std::vector<u8> &pixels, u32 w, u32 h, u32 box)
{
    box = std::min(box, std::min(w, h));
    if (box == 0) return 0.0f;
    return average_luma_box(pixels, w, h, (w - box) / 2, (h - box) / 2, box, box);
}

f32 mean_luma(const std::vector<u8> &pixels, u32 w, u32 h)
{
    if (w == 0 || h == 0 || pixels.size() < static_cast<std::size_t>(w) * h * 4) return 0.0f;
    const std::size_t total = static_cast<std::size_t>(w) * h;
    f64 sum = 0.0;
    for (std::size_t i = 0; i < total; ++i) sum += pixel_luma(&pixels[i * 4]);
    return static_cast<f32>(sum / static_cast<f64>(total));
}

bool read_pixel_u8(rhi::Device &device, rhi::FramebufferHandle fbo, u32 x, u32 y, u8 out[4])
{
    device.bind_framebuffer(fbo);
    const bool ok = device.read_pixels(x, y, 1, 1, out, 4);
    device.bind_framebuffer(kInvalidHandle);
    return ok;
}

bool read_pixel_f32(rhi::Device &device, rhi::FramebufferHandle fbo, u32 x, u32 y, f32 out[4])
{
    device.bind_framebuffer(fbo);
    const bool ok = device.read_pixels_f32(x, y, 1, 1, out, 16);
    device.bind_framebuffer(kInvalidHandle);
    return ok;
}

bool draw_texture_sample(rhi::Device &device, rhi::PipelineHandle pipeline, rhi::BufferHandle quad_vbo,
                         rhi::FramebufferHandle target, u32 target_w, u32 target_h,
                         rhi::TextureHandle tex, rhi::SamplerHandle sampler, f32 u, f32 v)
{
    device.bind_framebuffer(target);
    device.set_viewport(0, 0, target_w, target_h);
    device.clear(0.0f, 0.0f, 0.0f, 1.0f);
    device.bind_pipeline(pipeline);
    device.bind_vertex_buffer(quad_vbo);
    device.bind_texture(0, tex);
    device.bind_sampler(0, sampler);
    device.set_uniform_i32(pipeline, "uTexture", 0);
    device.set_uniform_vec4(pipeline, "uUV", u, v, 0.0f, 0.0f);
    device.draw(rhi::PrimitiveType::TriangleStrip, 4);
    device.bind_framebuffer(kInvalidHandle);
    return true;
}

void wr16(std::vector<u8> &out, u16 v)
{
    out.push_back(static_cast<u8>(v & 0xFF));
    out.push_back(static_cast<u8>((v >> 8) & 0xFF));
}

void wr32(std::vector<u8> &out, u32 v)
{
    out.push_back(static_cast<u8>(v & 0xFF));
    out.push_back(static_cast<u8>((v >> 8) & 0xFF));
    out.push_back(static_cast<u8>((v >> 16) & 0xFF));
    out.push_back(static_cast<u8>((v >> 24) & 0xFF));
}

struct ZipTestEntry {
    std::string name;
    std::vector<u8> data;
    bool deflate = true;
    bool bad_crc = false;
};

bool build_test_zip(const std::vector<ZipTestEntry> &entries, std::vector<u8> &out)
{
    out.clear();
    std::vector<std::vector<u8>> payloads;
    std::vector<u32> crcs, comp_sizes;
    std::vector<u32> local_offsets;
    for (const auto &e : entries) {
        std::vector<u8> payload;
        if (e.deflate) {
            uLongf bound = compressBound(static_cast<uLong>(e.data.size()));
            payload.resize(bound);
            if (compress2(payload.data(), &bound, e.data.data(),
                          static_cast<uLong>(e.data.size()), Z_DEFAULT_COMPRESSION) != Z_OK) {
                return false;
            }
            payload.resize(bound);
        } else {
            payload = e.data;
        }
        payloads.push_back(std::move(payload));
        crcs.push_back(resource::crc32_bytes(e.data.data(), e.data.size()) +
                       (e.bad_crc ? 1u : 0u));
        comp_sizes.push_back(static_cast<u32>(payloads.back().size()));
    }
    std::vector<u8> cd;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        local_offsets.push_back(static_cast<u32>(out.size()));
        const auto &name = entries[i].name;
        wr32(out, 0x04034b50u);
        wr16(out, 20);
        wr16(out, 0);
        wr16(out, entries[i].deflate ? 8 : 0);
        wr16(out, 0);
        wr16(out, 0);
        wr32(out, crcs[i]);
        wr32(out, comp_sizes[i]);
        wr32(out, static_cast<u32>(entries[i].data.size()));
        wr16(out, static_cast<u16>(name.size()));
        wr16(out, 0);
        out.insert(out.end(), name.begin(), name.end());
        out.insert(out.end(), payloads[i].begin(), payloads[i].end());

        wr32(cd, 0x02014b50u);
        wr16(cd, 20);
        wr16(cd, 20);
        wr16(cd, 0);
        wr16(cd, entries[i].deflate ? 8 : 0);
        wr16(cd, 0);
        wr16(cd, 0);
        wr32(cd, crcs[i]);
        wr32(cd, comp_sizes[i]);
        wr32(cd, static_cast<u32>(entries[i].data.size()));
        wr16(cd, static_cast<u16>(name.size()));
        wr16(cd, 0);
        wr16(cd, 0);
        wr16(cd, 0);
        wr16(cd, 0);
        wr32(cd, 0);
        wr32(cd, local_offsets[i]);
        cd.insert(cd.end(), name.begin(), name.end());
    }
    const u32 cd_offset = static_cast<u32>(out.size());
    out.insert(out.end(), cd.begin(), cd.end());
    wr32(out, 0x06054b50u);
    wr16(out, 0);
    wr16(out, 0);
    wr16(out, static_cast<u16>(entries.size()));
    wr16(out, static_cast<u16>(entries.size()));
    wr32(out, static_cast<u32>(cd.size()));
    wr32(out, cd_offset);
    wr16(out, 0);
    return true;
}

bool build_test_gzip(const std::vector<u8> &raw, std::vector<u8> &out)
{
    std::vector<u8> result{0x1F, 0x8B, 8, 0, 0, 0, 0, 0, 0, 0};
    z_stream strm{};
    if (deflateInit2(&strm, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8,
                     Z_DEFAULT_STRATEGY) != Z_OK) {
        return false;
    }
    strm.next_in = const_cast<Bytef *>(reinterpret_cast<const Bytef *>(raw.data()));
    strm.avail_in = static_cast<uInt>(raw.size());
    u8 chunk[4096];
    for (;;) {
        strm.next_out = chunk;
        strm.avail_out = sizeof(chunk);
        const int ret = deflate(&strm, Z_FINISH);
        const std::size_t n = sizeof(chunk) - strm.avail_out;
        result.insert(result.end(), chunk, chunk + n);
        if (ret == Z_STREAM_END) break;
        if (ret != Z_OK) {
            deflateEnd(&strm);
            return false;
        }
    }
    deflateEnd(&strm);
    wr32(result, resource::crc32_bytes(raw.data(), raw.size()));
    wr32(result, static_cast<u32>(raw.size()));
    out = std::move(result);
    return true;
}

// ---------------------------------------------------------------------------
// M8 CPU checks: animation core / MD2 / MD3 / MD5 / IQM / SMD / cube / ogz / PVS
// ---------------------------------------------------------------------------

bool read_asset_bytes(const std::string &assets_root, const std::string &rel,
                      std::vector<u8> &out)
{
    const std::string path = platform::join_path(assets_root, rel);
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const std::streamoff sz = f.tellg();
    if (sz <= 0) return false;
    out.resize(static_cast<std::size_t>(sz));
    f.seekg(0, std::ios::beg);
    return static_cast<bool>(f.read(reinterpret_cast<char *>(out.data()), sz));
}

void append_m8_cpu_checks(Verifier &v, const std::string &assets_root)
{
    using namespace octa::resource;
    using namespace octa::world;

    std::vector<u8> md2_bytes, md3_bytes, md5mesh_bytes, md5anim_bytes, iqm_bytes, smd_bytes;
    const bool assets_ok = read_asset_bytes(assets_root, "models/test.md2", md2_bytes) &&
                           read_asset_bytes(assets_root, "models/test.md3", md3_bytes) &&
                           read_asset_bytes(assets_root, "models/test.md5mesh", md5mesh_bytes) &&
                           read_asset_bytes(assets_root, "models/test.md5anim", md5anim_bytes) &&
                           read_asset_bytes(assets_root, "models/test.iqm", iqm_bytes) &&
                           read_asset_bytes(assets_root, "models/test.smd", smd_bytes);
    v.check(assets_ok, "m8: MD2/MD3/MD5/IQM/SMD test assets present via VFS path");
    if (!assets_ok) return;

    v.check(detect_anim_format(md2_bytes) == AnimFormat::Md2 &&
                detect_anim_format(md3_bytes) == AnimFormat::Md3 &&
                detect_anim_format(md5mesh_bytes) == AnimFormat::Md5 &&
                detect_anim_format(iqm_bytes) == AnimFormat::Iqm &&
                detect_anim_format(smd_bytes) == AnimFormat::Smd,
            "m8: detect_anim_format identifies all five formats by magic/content");

    // MD2
    u32 md2_frames = 0, md2_verts = 0, md2_tris = 0;
    MeshData md2_mid, md2_last;
    const bool md2_ok = md2_info(md2_bytes, md2_frames, md2_verts, md2_tris) &&
                        md2_frames == 2 && md2_verts == 3 && md2_tris == 1 &&
                        load_md2(md2_bytes, 0.5f, md2_mid) &&
                        load_md2(md2_bytes, 1.0f, md2_last);
    v.check(md2_ok && std::fabs(md2_mid.vertices[0].pos.x - 1.0f) < 1e-3f &&
                std::fabs(md2_mid.vertices[1].pos.x - 2.0f) < 1e-3f &&
                std::fabs(md2_last.vertices[0].pos.x - 2.0f) < 1e-3f,
            "m8: MD2 frame info + keyframe interpolation");
    std::vector<u8> md2_bad = md2_bytes;
    md2_bad[0] = 0x00;
    v.check(!load_md2(md2_bad, 0.0f, md2_mid), "m8: MD2 bad magic rejected");

    // MD3
    u32 md3_frames = 0, md3_surfs = 0, md3_tris = 0;
    MeshData md3_mid;
    std::vector<Md3Tag> md3_tags;
    const bool md3_ok = md3_info(md3_bytes, md3_frames, md3_surfs, md3_tris) &&
                        md3_frames == 2 && md3_surfs == 2 && md3_tris == 2 &&
                        load_md3(md3_bytes, 0.5f, md3_mid, &md3_tags);
    v.check(md3_ok && md3_mid.vslots.size() == 2 && md3_mid.submeshes.size() == 2 &&
                md3_mid.vertices.size() == 6 &&
                std::fabs(md3_mid.vertices[0].pos.x - 1.0f) < 1e-3f &&
                std::fabs(md3_mid.vertices[3].pos.x - 3.0f) < 1e-3f &&
                md3_tags.size() == 1 && std::fabs(md3_tags[0].origin.x - 2.0f) < 1e-3f,
            "m8: MD3 multi-surface / VSlot / frame + tag interpolation");
    std::vector<u8> md3_bad = md3_bytes;
    md3_bad[4] = 99;
    v.check(!load_md3(md3_bad, 0.0f, md3_mid), "m8: MD3 bad version rejected");

    // MD5 (mesh + anim combined, dual-quat vs linear skin)
    MeshData md5_rest, md5_a, md5_b, md5_lin;
    std::vector<SkinWeight> md5_weights;
    Skeleton md5_skel;
    std::vector<AnimationClip> md5_clips;
    std::vector<u8> md5_combined = md5mesh_bytes;
    md5_combined.push_back('\n');
    md5_combined.insert(md5_combined.end(), md5anim_bytes.begin(), md5anim_bytes.end());
    const bool md5_ok = load_md5(md5_combined, md5_rest, md5_weights, md5_skel, md5_clips) &&
                        md5_skel.joints.size() == 2 && md5_clips.size() == 1 &&
                        md5_weights.size() == 3;
    AnimatedMeshData md5_anim;
    if (md5_ok) {
        md5_anim.format = AnimFormat::Md5;
        md5_anim.rest_mesh = md5_rest;
        md5_anim.weights = md5_weights;
        md5_anim.skeleton = md5_skel;
        md5_anim.clips = md5_clips;
        md5_anim.has_skeleton = true;
    }
    const bool md5_sampled = md5_ok &&
                             sample_animated_mesh(md5_anim, "", 0.0f, md5_a, true) &&
                             sample_animated_mesh(md5_anim, "", 1.0f / 24.0f, md5_b, true) &&
                             sample_animated_mesh(md5_anim, "", 1.0f / 24.0f, md5_lin, false);
    v.check(md5_sampled &&
                std::fabs(md5_a.vertices[1].pos.x - 2.0f) < 1e-3f &&
                std::fabs(md5_b.vertices[1].pos.x - 4.0f) < 1e-3f &&
                std::fabs(md5_b.vertices[1].pos.y - 1.0f) < 1e-3f &&
                std::fabs(md5_b.vertices[1].pos.x - md5_lin.vertices[1].pos.x) < 2e-3f,
            "m8: MD5 mesh+anim dual-quat skin deformation matches linear skin");
    v.check(!load_md5(std::vector<u8>(md5mesh_bytes.begin(), md5mesh_bytes.begin() + 32),
                      md5_rest, md5_weights, md5_skel, md5_clips),
            "m8: MD5 truncated data rejected");

    // IQM
    MeshData iqm_a, iqm_b;
    std::vector<SkinWeight> iqm_weights;
    Skeleton iqm_skel;
    std::vector<AnimationClip> iqm_clips;
    AnimatedMeshData iqm_anim;
    const bool iqm_ok = load_iqm(iqm_bytes, iqm_anim.rest_mesh, iqm_weights, iqm_skel,
                                 iqm_clips) &&
                        iqm_skel.joints.size() == 2 && iqm_clips.size() == 1;
    if (iqm_ok) {
        iqm_anim.format = AnimFormat::Iqm;
        iqm_anim.weights = iqm_weights;
        iqm_anim.skeleton = iqm_skel;
        iqm_anim.clips = iqm_clips;
        iqm_anim.has_skeleton = true;
    }
    v.check(iqm_ok && sample_animated_mesh(iqm_anim, "", 0.0f, iqm_a) &&
                sample_animated_mesh(iqm_anim, "", 1.0f / 24.0f, iqm_b) &&
                std::fabs(iqm_a.vertices[1].pos.x - 1.0f) < 1e-3f &&
                std::fabs(iqm_b.vertices[1].pos.x - 1.25f) < 1e-3f &&
                std::fabs(iqm_b.vertices[1].pos.y - 0.25f) < 1e-3f,
            "m8: IQM v2 joints/animation/channels + dual-quat skin");
    std::vector<u8> iqm_bad = iqm_bytes;
    iqm_bad[0] = 'X';
    v.check(!load_iqm(iqm_bad, iqm_anim.rest_mesh, iqm_weights, iqm_skel, iqm_clips),
            "m8: IQM bad magic rejected");

    // SMD
    MeshData smd_a, smd_b;
    std::vector<SkinWeight> smd_weights;
    Skeleton smd_skel;
    std::vector<AnimationClip> smd_clips;
    AnimatedMeshData smd_anim;
    const bool smd_ok = load_smd(smd_bytes, smd_anim.rest_mesh, smd_weights, smd_skel,
                                 smd_clips) &&
                        smd_skel.joints.size() == 2 && smd_clips.size() == 1;
    if (smd_ok) {
        smd_anim.format = AnimFormat::Smd;
        smd_anim.weights = smd_weights;
        smd_anim.skeleton = smd_skel;
        smd_anim.clips = smd_clips;
        smd_anim.has_skeleton = true;
    }
    v.check(smd_ok && sample_animated_mesh(smd_anim, "", 0.0f, smd_a) &&
                sample_animated_mesh(smd_anim, "", 1.0f, smd_b) &&
                std::fabs(smd_a.vertices[1].pos.x - 1.0f) < 1e-3f &&
                std::fabs(smd_b.vertices[1].pos.x - 3.0f) < 1e-3f &&
                std::fabs(smd_b.vertices[1].pos.y - 1.0f) < 1e-3f,
            "m8: SMD skeleton/triangles/animation + skin deformation");
    v.check(!load_smd(std::vector<u8>(smd_bytes.begin(), smd_bytes.begin() + 24),
                      smd_anim.rest_mesh, smd_weights, smd_skel, smd_clips),
            "m8: SMD truncated data rejected");

    // cube/octree world + special geometry + face culling + raycast
    CubeWorld cw(4);
    cw.set_cube(2, 2, 2, CubeKind::Solid, 1);
    cw.set_cube(3, 2, 2, CubeKind::Solid, 1);
    cw.set_cube(2, 4, 2, CubeKind::Water, 2);
    cw.set_cube(5, 5, 5, CubeKind::Grass, 3);
    cw.set_cube(0, 0, 0, CubeKind::Sky, 4);
    CubeNode cn;
    CubeRayHit ch;
    const bool cw_ok = cw.valid() && cw.extent() == 16 &&
                       cw.get_cube(2, 2, 2, cn) && cn.kind == CubeKind::Solid &&
                       cn.material == 1 &&
                       cw.raycast(Ray{{3.5f, 10.0f, 2.5f}, {0, -1, 0}}, 20.0f, ch) &&
                       std::fabs(ch.dist - 7.0f) < 1e-3f &&
                       std::fabs(ch.normal.y - 1.0f) < 1e-3f && ch.x == 3 && ch.y == 2;
    v.check(cw_ok, "m8: CubeWorld octree get/set + DDA raycast");

    MeshData cube_mesh;
    const bool cube_mesh_ok = cw.build_mesh(cube_mesh) && cube_mesh.vslots.size() == 4;
    bool has_water = false, has_grass = false, has_sky = false, has_solid = false;
    for (const auto &slot : cube_mesh.vslots) {
        has_water |= slot.name == "cube_water";
        has_grass |= slot.name == "cube_grass";
        has_sky |= slot.name == "cube_sky";
        has_solid |= slot.name == "cube_mat_1";
    }
    v.check(cube_mesh_ok && has_water && has_grass && has_sky && has_solid,
            "m8: CubeWorld face culling + water/grass/sky special VSlots");
    // 两个相邻实心 cube：12 面 - 2 共享面 = 10 面 = 20 三角形
    u32 solid_tris = 0;
    for (std::size_t i = 0; i < cube_mesh.submeshes.size(); ++i) {
        if (cube_mesh.vslots[i].name == "cube_mat_1") {
            solid_tris += cube_mesh.submeshes[i].index_count / 3;
        }
    }
    v.check(solid_tris == 20, "m8: adjacent solid cube shared faces culled (20 tris)");
    CubeWorld sub_cw(4);
    v.check(sub_cw.subdivide(2, 2, 2) && sub_cw.cube_count() == 9 &&
                sub_cw.collapse(2, 2, 2, CubeKind::Empty) && sub_cw.cube_count() == 1,
            "m8: CubeWorld subdivide/collapse child nodes");

    LightmapData lm, baked_lm;
    v.check(bake_simple_lightmap(cw, baked_lm, 32) && baked_lm.valid() &&
                baked_lm.sample(0.5f, 0.5f).x > 0.0f,
            "m8: bake_simple_lightmap + sample");
    (void)lm;

    Pvs pvs;
    v.check(pvs.compute_from_world(cw, 4) && pvs.valid() &&
                pvs.is_visible(0, 0) && pvs.visible_count(0) >= 1,
            "m8: PVS compute + reflexive/self visibility");

    // real .ogz compatibility (read-only reference data)
    const std::string ogz_dir = "E:/Agrt-web/extract-2p5d/sauerbraten/packages/base/";
    OgzMap ogz_complex, ogz_aard, ogz_box;
    const bool ogz_ok = load_ogz_file(ogz_dir + "complex.ogz", ogz_complex) &&
                        load_ogz_file(ogz_dir + "aard3c.ogz", ogz_aard) &&
                        load_ogz_file(ogz_dir + "box_demo.ogz", ogz_box);
    v.check(ogz_ok && ogz_complex.version == 33 && ogz_complex.world_size == 1024 &&
                ogz_complex.entities.size() == 107 && ogz_complex.vslots.size() == 319 &&
                ogz_complex.lightmaps.size() == 4 && ogz_complex.solid_cubes > 1000 &&
                ogz_aard.lightmaps.size() == 2 && ogz_aard.water_cubes > 0 &&
                ogz_box.entities.size() == 184,
            "m8: .ogz real maps complex/aard3c/box_demo (v24/v29/v33) decode");
    MeshData ogz_mesh;
    v.check(ogz_ok && ogz_complex.world.build_mesh(ogz_mesh) && ogz_mesh.valid() &&
                ogz_complex.lightmaps[0].valid() &&
                ogz_complex.lightmaps[0].sample(0.5f, 0.5f).x >= 0.0f,
            "m8: .ogz octree -> mesh + lightmap sample");
    std::vector<u8> ogz_bad(ogz_dir.size() + 32, 0);
    v.check(!load_ogz(ogz_bad, ogz_complex), "m8: .ogz bad magic rejected");
    std::ifstream bad_ogz(ogz_dir + "complex.ogz", std::ios::binary);
    std::vector<u8> ogz_trunc((std::istreambuf_iterator<char>(bad_ogz)),
                              std::istreambuf_iterator<char>());
    ogz_trunc.resize(64);
    v.check(!load_ogz(ogz_trunc, ogz_complex), "m8: .ogz truncated gzip rejected");

    // ---- 功能加固轮：视线格 PVS + 光照图集烘焙 CPU 断言 ----
    {
        CubeWorld wall(4);
        for (i32 x = 2; x <= 6; ++x)
            for (i32 z = 2; z <= 6; ++z) wall.set_cube(x, 2, z, CubeKind::Solid, 1);
        for (i32 y = 0; y < 16; ++y)
            for (i32 z = 0; z < 16; ++z) wall.set_cube(5, y, z, CubeKind::Solid, 1);
        wall.set_cube(3, 5, 5, CubeKind::Water, 2);
        wall.set_cube(3, 6, 6, CubeKind::Grass, 3);

        Pvs vp;
        const bool computed = vp.compute_from_world(wall, 4);
        v.check(computed && vp.valid() && vp.stats().view_cells == 64 &&
                    vp.stats().occluder_nodes <= 8 && vp.stats().dedup_saved > 0 &&
                    vp.stats().hidden_entries < vp.stats().view_cells,
                "pvs: view cells + merged occluders + dedup pool");
        vp.set_view_cell({10.0f, 10.0f, 10.0f});
        const bool behind = vp.is_occluded({{1.5f, 6.0f, 6.0f}, {2.5f, 7.0f, 7.0f}});
        const bool same_side = vp.is_occluded({{9.5f, 6.0f, 6.0f}, {10.5f, 7.0f, 7.0f}});
        v.check(behind && !same_side,
                "pvs: conservative shaft hides cells behind wall but keeps near side");
        v.check(!vp.material_occluded(CubeKind::Water,
                                      {{9.5f, 6.0f, 6.0f}, {10.5f, 7.0f, 7.0f}}) &&
                    vp.material_occluded(CubeKind::Water,
                                         {{1.5f, 6.0f, 6.0f}, {2.5f, 7.0f, 7.0f}}),
                "pvs: water/grass layer visibility follows solid occlusion");
        u32 self_ok = 0;
        for (u32 c = 0; c < vp.cell_count(); ++c) {
            if (vp.is_visible(c, c)) ++self_ok;
        }
        v.check(self_ok == vp.cell_count() &&
                    vp.visible_count(vp.cell_of(10, 10, 10)) < vp.cell_count(),
                "pvs: reflexive visibility + wall reduces visible cell count");
        CubeWorld open_world(4);
        Pvs open_pvs;
        open_pvs.compute_from_world(open_world, 4);
        open_pvs.set_view_cell({8.0f, 8.0f, 8.0f});
        v.check(open_pvs.valid() &&
                    !open_pvs.is_occluded({{2.0f, 2.0f, 2.0f}, {3.0f, 3.0f, 3.0f}}) &&
                    open_pvs.visible_count(0) == open_pvs.cell_count(),
                "pvs: empty world has no false occlusion");

        std::vector<CubeFace> faces;
        wall.collect_faces(faces);
        BakeParams bp;
        bp.texels_per_unit = 1.0f;
        bp.max_surface_size = 8;
        bp.atlas_size = 256;
        bp.color_variation = 0.06f;
        std::vector<BakeLight> lights;
        BakeLight sun;
        sun.type = BakeLight::Type::Directional;
        sun.dir = {0.4f, -0.9f, 0.2f};
        sun.intensity = 1.2f;
        lights.push_back(sun);
        LightmapSet lm;
        BakeStats bs;
        const bool baked = bake_lightmaps(wall, lights, lm, bp, &bs);
        v.check(baked && lm.valid() && lm.surfaces.size() == faces.size() &&
                    lm.atlas_count() >= 1 && bs.surfaces == faces.size() &&
                    bs.texels > 0,
                "lightmap: full atlas bake with per-face surfaces");
        bool uv_ok = true;
        u32 lm_uv_nonzero = 0;
        for (const SurfaceLightmap &s : lm.surfaces) {
            if (s.uv_rect.x < 0 || s.uv_rect.y < 0 || s.uv_rect.z <= 0 ||
                s.uv_rect.w <= 0 || s.uv_rect.x + s.uv_rect.z > 1.0001f ||
                s.uv_rect.y + s.uv_rect.w > 1.0001f || s.atlas_id >= lm.atlas_count()) {
                uv_ok = false;
            }
            if (s.uv_rect.z > 0 && s.uv_rect.w > 0) ++lm_uv_nonzero;
        }
        v.check(uv_ok && lm_uv_nonzero == lm.surfaces.size(),
                "lightmap: packed UV rects within atlas bounds");
        (void)lm.sample(0, 0.5f, 0.5f);

        LightmappedCubeMesh lmesh;
        const bool mesh_ok = build_lightmapped_cube_mesh(wall, lm, lmesh, 1.0f, &vp,
                                                         {10.0f, 10.0f, 10.0f});
        u32 nonzero_lmuv = 0;
        for (const octa::world::CubeVertex &cv : lmesh.vertices) {
            if (cv.lm_uv.x > 0 || cv.lm_uv.y > 0) ++nonzero_lmuv;
        }
        v.check(mesh_ok && lmesh.valid() && lmesh.culled_faces > 0 &&
                    lmesh.total_faces == faces.size() && nonzero_lmuv > 0,
                "lightmap+PVS: lightmapped mesh carries atlas UV and culls hidden faces");

        // 阴影射线 / 天空反弹 / 点光衰减 对比
        CubeWorld shade_world(4);
        for (i32 x = 0; x < 8; ++x)
            for (i32 z = 0; z < 8; ++z) shade_world.set_cube(x, 0, z, CubeKind::Solid, 1);
        shade_world.set_cube(3, 3, 3, CubeKind::Solid, 1);
        BakeParams sp;
        sp.texels_per_unit = 2.0f;
        sp.max_surface_size = 4;
        sp.atlas_size = 128;
        sp.color_variation = 0.0f;
        sp.adaptive_aa = true;
        std::vector<BakeLight> no_light;
        LightmapSet lm_off, lm_on, lm_no_shadow, lm_no_bounce;
        bake_lightmaps(shade_world, no_light, lm_off, sp);
        bake_lightmaps(shade_world, lights, lm_on, sp);
        BakeParams no_shadow = sp;
        no_shadow.shadows = false;
        bake_lightmaps(shade_world, lights, lm_no_shadow, no_shadow);
        BakeParams no_bounce = sp;
        no_bounce.bounce = 0.0f;
        bake_lightmaps(shade_world, lights, lm_no_bounce, no_bounce);
        auto mean_luma = [](const LightmapSet &s) -> f32 {
            if (!s.valid()) return 0.0f;
            f32 sum = 0.0f;
            u32 n = 0;
            for (u32 i = 0; i < s.surfaces.size(); ++i) {
                const vec4 c = s.sample(i, 0.5f, 0.5f);
                sum += (c.x + c.y + c.z) / 3.0f;
                ++n;
            }
            return n ? sum / static_cast<f32>(n) : 0.0f;
        };
        const f32 l_off = mean_luma(lm_off);
        const f32 l_on = mean_luma(lm_on);
        const f32 l_nosh = mean_luma(lm_no_shadow);
        const f32 l_nobounce = mean_luma(lm_no_bounce);
        log(LogLevel::Info,
            "[verify] lm shade metrics: off=%.4f on=%.4f no_shadow=%.4f no_bounce=%.4f",
            l_off, l_on, l_nosh, l_nobounce);
        v.check(l_on > l_off + 0.03f && l_nosh > l_on + 0.02f,
                "lightmap: sun light brightens + shadow ray darkens occluded texels");
        v.check(l_on > l_nobounce + 0.01f,
                "lightmap: skylight/bounce raises open lumels");
        BakeLight point;
        point.type = BakeLight::Type::Point;
        point.dir = {4.0f, 3.0f, 4.0f};
        point.color = {1.0f, 0.4f, 0.2f};
        point.intensity = 2.0f;
        point.radius = 6.0f;
        LightmapSet lm_point;
        bake_lightmaps(shade_world, {point}, lm_point, sp);
        const f32 l_point = mean_luma(lm_point);
        v.check(l_point > l_off + 0.01f,
                "lightmap: point light attenuation contributes to lumels");
        BakeParams flat = sp;
        flat.shadows = false;
        flat.bounce = 0.0f;
        flat.color_variation = 0.0f;
        flat.lighterror = 255;
        LightmapSet lm_flat;
        bake_lightmaps(shade_world, no_light, lm_flat, flat);
        v.check(lm_flat.valid() && lm_flat.stats.constant_faces > 0 &&
                    lm_flat.stats.dedup > 0,
                "lightmap: constant-face collapse + identical-block dedup");
    }

    // ---- 功能收口：动态遮挡 / 增量烘焙 / 方向图 / 多反弹 / ogz 直连图集 ----
    {
        CubeWorld open(4);
        for (i32 x = 0; x < 8; ++x)
            for (i32 z = 0; z < 8; ++z) open.set_cube(x, 0, z, CubeKind::Solid, 1);
        Pvs dyn;
        v.check(dyn.compute_from_world(open, 4), "pvs: dynamic occluder base world");
        dyn.set_view_cell({4.0f, 10.0f, 4.0f});
        const Aabb probe{{3.5f, 4.0f, 3.5f}, {4.5f, 5.0f, 4.5f}};
        const bool before_occ = dyn.is_occluded(probe);
        dyn.set_dynamic_occluders({{{0.0f, 6.0f, 0.0f}, {8.0f, 7.0f, 8.0f}}});
        const bool after_occ = dyn.is_occluded(probe);
        dyn.set_dynamic_occluders({});
        const bool restored = !dyn.is_occluded(probe);
        v.check(!before_occ && after_occ && restored,
                "pvs: dynamic occluders hide faces without rebuild and restore");

        CubeWorld wall(4);
        for (i32 x = 2; x <= 6; ++x)
            for (i32 z = 2; z <= 6; ++z) wall.set_cube(x, 2, z, CubeKind::Solid, 1);
        for (i32 y = 0; y < 16; ++y)
            for (i32 z = 0; z < 16; ++z) wall.set_cube(5, y, z, CubeKind::Solid, 1);
        BakeLight sun;
        sun.dir = {0.4f, -0.9f, 0.2f};
        sun.intensity = 1.2f;
        BakeParams p;
        p.texels_per_unit = 1.0f;
        p.max_surface_size = 4;
        p.atlas_size = 128;
        p.shadows = false;
        p.bounce = 0.0f;
        p.color_variation = 0.0f;
        LightmapBaker baker;
        const bool init_ok = baker.init(wall, {sun}, p);
        const LightmapSet before = baker.lightmaps();
        std::vector<u32> dirty_atlases;
        const bool inc_ok = baker.rebuild_dirty({{{0.0f, 0.0f, 0.0f}, {3.0f, 16.0f, 16.0f}}},
                                                {sun}, dirty_atlases);
        const u32 dirty_faces = baker.last_dirty_faces();
        const LightmapSet after = baker.lightmaps();
        std::vector<CubeFace> wall_faces;
        wall.collect_faces(wall_faces);
        bool untouched_equal = true;
        for (u32 i = 0; i < before.surfaces.size() && i < after.surfaces.size(); ++i) {
            if (wall_faces[i].bounds().lo.x <= 3.0f) continue;  // 与脏区相交
            const vec4 a = before.sample(i, 0.5f, 0.5f);
            const vec4 b = after.sample(i, 0.5f, 0.5f);
            if (std::fabs(a.x - b.x) > 1.0f / 255.0f ||
                std::fabs(a.y - b.y) > 1.0f / 255.0f ||
                std::fabs(a.z - b.z) > 1.0f / 255.0f) {
                untouched_equal = false;
                break;
            }
        }
        v.check(init_ok && inc_ok && dirty_faces > 0 &&
                    dirty_faces < before.surfaces.size() && untouched_equal &&
                    !dirty_atlases.empty(),
                "lightmap: incremental dirty-region rebake preserves untouched faces");

        BakeParams dp = p;
        dp.direction_maps = true;
        dp.bounce_passes = 2;
        LightmapSet dir_lm;
        const bool dir_ok = bake_lightmaps(wall, {sun}, dir_lm, dp);
        const vec4 dir_sample = dir_lm.sample_direction(0, 0.5f, 0.5f);
        v.check(dir_ok && dir_lm.direction_atlases.size() == dir_lm.atlases.size() &&
                    dir_lm.stats.bounce_passes == 2 && dir_lm.stats.bounce_texels > 0 &&
                    dir_sample.w > 0.0f,
                "lightmap: direction maps + multi-pass bounce radiosity");

        const std::string ogz_dir = "E:/Agrt-web/extract-2p5d/sauerbraten/packages/base/";
        OgzMap ogz_lm_map;
        LightmapSet ogz_lm;
        const bool ogz_lm_ok = load_ogz_file(ogz_dir + "complex.ogz", ogz_lm_map) &&
                               build_ogz_lightmap_set(ogz_lm_map, ogz_lm);
        v.check(ogz_lm_ok && ogz_lm.direct_uv && ogz_lm.atlas_count() == 4 &&
                    ogz_lm.valid() && ogz_lm.atlases[0].channels == 4,
                "lightmap: .ogz built-in lightmaps -> direct-UV LightmapSet");
    }
}

void append_m8_gpu_checks(Verifier &v, rhi::Device &device, const LegacyScene &scene,
                          u32 win_w, u32 win_h, const std::string &assets_root)
{
    using namespace octa::resource;
    using namespace octa::world;
    const mat4 view = mat4::look_at({0.0f, 0.0f, 6.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f});
    const mat4 proj = mat4::perspective(radians(60.0f),
                                        static_cast<f32>(win_w) / static_cast<f32>(win_h),
                                        0.1f, 100.0f);
    const mat4 view_proj = proj * view;
    device.bind_framebuffer(kInvalidHandle);
    device.set_viewport(0, 0, win_w, win_h);
    device.clear(0.0f, 0.0f, 0.0f, 1.0f);

    // ---- GPU occlusion queries ----
    const rhi::OcclusionQueryHandle q0 = device.create_occlusion_query();
    const rhi::OcclusionQueryHandle q1 = device.create_occlusion_query();
    const rhi::OcclusionQueryHandle q2 = device.create_occlusion_query();
    v.check(q0 != kInvalidHandle && q1 != kInvalidHandle && q2 != kInvalidHandle,
            "m8: occlusion query handles created");
    u32 samples = 0;
    bool q_result = false;
    if (q0 != kInvalidHandle && q1 != kInvalidHandle && q2 != kInvalidHandle) {
        v.check(device.begin_occlusion_query(q0) &&
                    !device.begin_occlusion_query(q1) &&
                    !device.occlusion_query_result(q0, samples),
                "m8: occlusion query rejects nested begin / active result");
        device.bind_pipeline(scene.cube_pipeline);
        device.bind_vertex_buffer(scene.cube_vbo);
        device.bind_index_buffer(scene.cube_ibo);
        device.set_uniform_mat4(scene.cube_pipeline, "uMVP", view_proj.m);
        device.set_uniform_vec4(scene.cube_pipeline, "uColor", 1.0f, 1.0f, 1.0f, 1.0f);
        device.draw_indexed(rhi::PrimitiveType::Triangles, 36, rhi::IndexType::U16);
        v.check(device.end_occlusion_query(q0), "m8: occlusion query end succeeds");
        for (int tries = 0; tries < 64 && !q_result; ++tries) {
            q_result = device.occlusion_query_result(q0, samples);
        }
        log(LogLevel::Info, "[verify] m8 occlusion q0: ready=%d samples=%u",
            q_result ? 1 : 0, samples);
        v.check(q_result && samples > 0,
                "m8: occlusion query returns nonzero samples for drawn cube");

        device.clear(0.0f, 0.0f, 0.0f, 1.0f);
        u32 zero_samples = 1;
        v.check(device.begin_occlusion_query(q2) && device.end_occlusion_query(q2),
                "m8: empty occlusion query begin/end");
        bool zero_ready = false;
        for (int tries = 0; tries < 64 && !zero_ready; ++tries) {
            zero_ready = device.occlusion_query_result(q2, zero_samples);
        }
        log(LogLevel::Info, "[verify] m8 occlusion q2: ready=%d samples=%u",
            zero_ready ? 1 : 0, zero_samples);
        v.check(zero_ready && zero_samples == 0,
                "m8: occlusion query returns zero samples for cleared screen");
        v.check(!device.begin_occlusion_query(999999u) &&
                    !device.end_occlusion_query(q2) &&
                    !device.occlusion_query_result(kInvalidHandle, samples),
                "m8: occlusion query invalid/end-without-begin rejected");
    }
    if (q0 != kInvalidHandle) device.destroy_occlusion_query(q0);
    if (q1 != kInvalidHandle) device.destroy_occlusion_query(q1);
    if (q2 != kInvalidHandle) device.destroy_occlusion_query(q2);

    // ---- animated mesh resource + scene-driven frame + render list ----
    {
        resource::Vfs vfs;
        v.check(vfs.add_dir(assets_root),
                "m8: vfs mount assets for animated mesh");
        resource::ResourceRegistry reg(device, vfs);
        const AnimatedMeshResource *anim =
            reg.get_or_load_animated_mesh("md2_hero", "models/test.md2");
        v.check(anim && anim->data.format == AnimFormat::Md2 &&
                    anim->data.frame_count == 2 && reg.find_mesh("md2_hero") != nullptr,
                "m8: ResourceRegistry loads animated mesh as dynamic MeshResource");
        scene::Scene sc(reg);
        const scene::EntityId e = sc.create_entity("animated_hero");
        auto *ac = sc.get_animation(e);
        if (ac) {
            ac->mesh_name = "md2_hero";
            ac->speed = 1.0f;
        }
        const f32 x0 = reg.find_mesh("md2_hero")->cpu.vertices[0].pos.x;
        sc.update(0.5f);
        const f32 x1 = reg.find_mesh("md2_hero")->cpu.vertices[0].pos.x;
        v.check(ac && std::fabs(x0) < 1e-3f && std::fabs(x1 - 1.0f) < 1e-3f,
                "m8: Scene::update drives animated mesh frame sampling");
        world::Frustum frustum;
        frustum.set_from_view_proj(view_proj);
        std::vector<scene::RenderItem> items;
        v.check(sc.build_render_list(frustum, {0, 0, 6}, items) && !items.empty(),
                "m8: animated entity appears in frustum-culled render list");
        MeshMaterialPipelines pipes;
        v.check(create_mesh_pipelines(device, pipes),
                "m8: mesh pipelines incl. cube_lit created");
        device.clear(0.0f, 0.0f, 0.0f, 1.0f);
        render_scene_items(device, sc, items, view_proj, pipes);
        std::vector<u8> pixels(static_cast<std::size_t>(win_w) * win_h * 4, 0);
        const bool read_ok = device.read_pixels(0, 0, win_w, win_h, pixels.data(),
                                                static_cast<u32>(pixels.size()));
        u32 non_black = 0;
        for (std::size_t i = 0; i < pixels.size(); i += 4) {
            if (pixels[i] > 8 || pixels[i + 1] > 8 || pixels[i + 2] > 8) ++non_black;
        }
        log(LogLevel::Info, "[verify] m8 animated frame: read_ok=%d non_black=%u",
            read_ok ? 1 : 0, non_black);
        v.check(read_ok && non_black > 1000,
                "m8: animated frame rendered to backbuffer");
        destroy_mesh_pipelines(device, pipes);
        reg.clear();
        v.check(reg.animated_mesh_count() == 0 && reg.mesh_count() == 0,
                "m8: ResourceRegistry clear releases dynamic animated buffers");
    }

    // ---- cube world render with lightmap + PVS + occlusion query ----
    {
        MeshMaterialPipelines pipes;
        v.check(create_mesh_pipelines(device, pipes),
                "m8: cube world pipelines ready");
        CubeWorld cw(4);
        for (i32 x = 2; x <= 6; ++x) {
            for (i32 z = 2; z <= 6; ++z) cw.set_cube(x, 2, z, CubeKind::Solid, 1);
        }
        // 全高竖直墙体：为视线格 PVS 提供真实遮挡结构
        for (i32 y = 0; y < 16; ++y) {
            for (i32 z = 0; z < 16; ++z) cw.set_cube(5, y, z, CubeKind::Solid, 1);
        }
        cw.set_cube(4, 4, 4, CubeKind::Water, 2);
        cw.set_cube(6, 4, 4, CubeKind::Grass, 3);
        cw.set_cube(1, 1, 1, CubeKind::Sky, 4);
        LightmapData lm;
        v.check(bake_simple_lightmap(cw, lm, 64), "m8: cube world lightmap baked");
        rhi::TextureDesc td;
        td.width = lm.width;
        td.height = lm.height;
        td.format = rhi::TextureFormat::RGBA8;
        td.wrap_u = rhi::TextureWrap::ClampToEdge;
        td.wrap_v = rhi::TextureWrap::ClampToEdge;
        td.data = lm.pixels.data();
        const rhi::TextureHandle lm_tex = device.create_texture(td);
        Pvs pvs;
        v.check(pvs.compute_from_world(cw, 4), "m8: cube world PVS computed");
        const rhi::OcclusionQueryHandle q = device.create_occlusion_query();
        device.clear(0.0f, 0.0f, 0.0f, 1.0f);
        CubeRenderStats stats;
        const bool cube_ok = render_cube_world(device, cw, view_proj, pipes, lm_tex,
                                               &pvs, q, &stats);
        log(LogLevel::Info,
            "[verify] m8 cube render: ok=%d tris=%u draws=%u pvs_culled=%u occ_ready=%d occ_samples=%u",
            cube_ok ? 1 : 0, stats.triangles, stats.draw_calls, stats.culled_by_pvs,
            stats.occlusion_ready ? 1 : 0, stats.occlusion_samples);
        v.check(cube_ok && stats.triangles > 0 && stats.draw_calls >= 2 &&
                    stats.culled_by_pvs > 0 && stats.occlusion_ready &&
                    stats.occlusion_samples > 0,
                "m8: render_cube_world + lightmap + PVS + occlusion query");
        std::vector<u8> pixels(static_cast<std::size_t>(win_w) * win_h * 4, 0);
        const bool read_ok = device.read_pixels(0, 0, win_w, win_h, pixels.data(),
                                                static_cast<u32>(pixels.size()));
        u32 non_black = 0;
        for (std::size_t i = 0; i < pixels.size(); i += 4) {
            if (pixels[i] > 8 || pixels[i + 1] > 8 || pixels[i + 2] > 8) ++non_black;
        }
        v.check(read_ok && non_black > win_w * win_h / 100,
                "m8: cube world rendered with visible geometry");
        if (q != kInvalidHandle) device.destroy_occlusion_query(q);
        if (lm_tex != kInvalidHandle) device.destroy_texture(lm_tex);
        if (lm_tex != kInvalidHandle) device.bind_texture(1, kInvalidHandle);
        destroy_mesh_pipelines(device, pipes);
    }

    // ---- 功能加固轮：图集 lightmap + 视线格 PVS 真实渲染验证 ----
    {
        MeshMaterialPipelines pipes;
        v.check(create_mesh_pipelines(device, pipes) &&
                    pipes.cube_lit_lm != kInvalidHandle,
                "pvs/lm: cube_lit_lm atlas pipeline created");
        CubeWorld wall(4);
        for (i32 x = 2; x <= 6; ++x)
            for (i32 z = 2; z <= 6; ++z) wall.set_cube(x, 2, z, CubeKind::Solid, 1);
        for (i32 y = 0; y < 16; ++y)
            for (i32 z = 0; z < 16; ++z) wall.set_cube(5, y, z, CubeKind::Solid, 1);
        Pvs vp;
        vp.compute_from_world(wall, 4);
        BakeParams bp;
        bp.texels_per_unit = 1.0f;
        bp.max_surface_size = 8;
        bp.atlas_size = 256;
        bp.color_variation = 0.06f;
        BakeLight sun;
        sun.type = BakeLight::Type::Directional;
        sun.dir = {0.4f, -0.9f, 0.2f};
        sun.intensity = 1.2f;
        std::vector<BakeLight> lights{sun};
        LightmapSet lm, lm_nosh, lm_nobounce;
        bake_lightmaps(wall, lights, lm, bp);
        BakeParams bp_nosh = bp;
        bp_nosh.shadows = false;
        bake_lightmaps(wall, lights, lm_nosh, bp_nosh);
        BakeParams bp_nobounce = bp;
        bp_nobounce.bounce = 0.0f;
        bp_nobounce.skylight = {0, 0, 0};
        bake_lightmaps(wall, lights, lm_nobounce, bp_nobounce);

        auto upload_atlases = [&](const LightmapSet &s,
                                  std::vector<rhi::TextureHandle> &out) {
            for (const rhi::TextureHandle h : out) device.destroy_texture(h);
            out.clear();
            for (const LightmapData &a : s.atlases) {
                rhi::TextureDesc td;
                td.width = a.width;
                td.height = a.height;
                td.format = rhi::TextureFormat::RGBA8;
                td.wrap_u = rhi::TextureWrap::ClampToEdge;
                td.wrap_v = rhi::TextureWrap::ClampToEdge;
                td.data = a.pixels.data();
                out.push_back(device.create_texture(td));
            }
        };
        std::vector<rhi::TextureHandle> tex_lm, tex_nosh, tex_nobounce;
        upload_atlases(lm, tex_lm);
        v.check(lm.valid() && tex_lm.size() == lm.atlas_count() &&
                    std::all_of(tex_lm.begin(), tex_lm.end(),
                                [](rhi::TextureHandle h) { return h != kInvalidHandle; }),
                "pvs/lm: atlas textures uploaded");

        const mat4 cam = mat4::perspective(radians(60.0f),
                                           static_cast<f32>(win_w) / static_cast<f32>(win_h),
                                           0.1f, 100.0f) *
                         mat4::look_at({10.5f, 8.0f, 14.0f}, {6.0f, 4.0f, 6.0f},
                                       {0.0f, 1.0f, 0.0f});
        auto render_lm = [&](const LightmapSet &s,
                             const std::vector<rhi::TextureHandle> &texs,
                             const vec3 &eye, bool cull, CubeRenderStats *st) -> bool {
            CubeRenderDesc d;
            d.lightmaps = &s;
            d.lightmap_textures = &texs;
            d.pvs = &vp;
            d.eye = eye;
            d.cull_by_pvs = cull;
            device.clear(0.0f, 0.0f, 0.0f, 1.0f);
            return render_cube_world(device, wall, cam, pipes, d, st);
        };
        std::vector<u8> px_lm(static_cast<std::size_t>(win_w) * win_h * 4, 0);
        auto grab = [&](std::vector<u8> &buf) {
            return device.read_pixels(0, 0, win_w, win_h, buf.data(),
                                      static_cast<u32>(buf.size()));
        };
        auto mean_diff = [&](const std::vector<u8> &a, const std::vector<u8> &b) -> f32 {
            f32 sum = 0.0f;
            for (std::size_t i = 0; i < a.size(); i += 4) {
                sum += std::fabs(static_cast<f32>(a[i]) - static_cast<f32>(b[i])) +
                       std::fabs(static_cast<f32>(a[i + 1]) - static_cast<f32>(b[i + 1])) +
                       std::fabs(static_cast<f32>(a[i + 2]) - static_cast<f32>(b[i + 2]));
            }
            return sum / static_cast<f32>(a.size() / 4 * 3);
        };
        CubeRenderStats st_culled;
        const bool lm_ok = render_lm(lm, tex_lm, {10.0f, 10.0f, 10.0f}, true, &st_culled);
        const bool read_lm = grab(px_lm);
        v.check(lm_ok && read_lm && st_culled.triangles > 0 &&
                    st_culled.draw_calls >= 1 && st_culled.culled_by_pvs > 0,
                "pvs/lm: atlas render + real PVS face culling");
        CubeRenderStats st_full;
        const bool full_ok = render_lm(lm, tex_lm, {10.0f, 10.0f, 10.0f}, false, &st_full);
        v.check(full_ok && st_full.triangles > st_culled.triangles &&
                    st_full.culled_by_pvs == 0,
                "pvs/lm: PVS culling reduces rendered triangles");
        // 旧假 UV 路径对比
        CubeRenderStats st_legacy;
        device.clear(0.0f, 0.0f, 0.0f, 1.0f);
        const bool legacy_ok = render_cube_world(device, wall, cam, pipes,
                                                 lm.atlases[0].pixels.empty()
                                                     ? kInvalidHandle : tex_lm[0],
                                                 nullptr, kInvalidHandle, &st_legacy);
        std::vector<u8> px_legacy(px_lm.size(), 0);
        const bool read_legacy = grab(px_legacy);
        v.check(legacy_ok && read_legacy && mean_diff(px_lm, px_legacy) > 1.0f,
                "pvs/lm: real atlas UV differs from legacy fake UV sampling");
        // 阴影开/关与天空反弹开/关像素差
        upload_atlases(lm_nosh, tex_nosh);
        CubeRenderStats st_nosh;
        render_lm(lm_nosh, tex_nosh, {10.0f, 10.0f, 10.0f}, true, &st_nosh);
        std::vector<u8> px_nosh(px_lm.size(), 0);
        grab(px_nosh);
        const f32 diff_shadow = mean_diff(px_lm, px_nosh);
        v.check(diff_shadow > 0.5f, "pvs/lm: shadow bake changes rendered pixels");
        upload_atlases(lm_nobounce, tex_nobounce);
        CubeRenderStats st_nobounce;
        render_lm(lm_nobounce, tex_nobounce, {10.0f, 10.0f, 10.0f}, true, &st_nobounce);
        std::vector<u8> px_nobounce(px_lm.size(), 0);
        grab(px_nobounce);
        const f32 diff_bounce = mean_diff(px_lm, px_nobounce);
        v.check(diff_bounce > 0.5f, "pvs/lm: skylight bounce changes rendered pixels");
        log(LogLevel::Info,
            "[verify] pvs/lm metrics: lm_ok=%d read_lm=%d draws=%u face_culled=%u "
            "full_tris=%u culled_tris=%u legacy_diff=%.2f shadow_diff=%.2f bounce_diff=%.2f atlases=%u",
            lm_ok ? 1 : 0, read_lm ? 1 : 0, st_culled.draw_calls,
            st_culled.culled_by_pvs, st_full.triangles, st_culled.triangles,
            mean_diff(px_lm, px_legacy), diff_shadow, diff_bounce, lm.atlas_count());
        for (rhi::TextureHandle h : tex_lm) device.destroy_texture(h);
        for (rhi::TextureHandle h : tex_nosh) device.destroy_texture(h);
        for (rhi::TextureHandle h : tex_nobounce) device.destroy_texture(h);
        device.bind_texture(1, kInvalidHandle);
        destroy_mesh_pipelines(device, pipes);
    }

    // ---- 功能收口：方向图着色 / 渐进遮挡调度 GPU 查询 ----
    {
        using namespace octa::world;
        MeshMaterialPipelines pipes;
        const bool pipes_ok = create_mesh_pipelines(device, pipes);
        CubeWorld wall(4);
        for (i32 x = 2; x <= 6; ++x)
            for (i32 z = 2; z <= 6; ++z) wall.set_cube(x, 2, z, CubeKind::Solid, 1);
        for (i32 y = 0; y < 16; ++y)
            for (i32 z = 0; z < 16; ++z) wall.set_cube(5, y, z, CubeKind::Solid, 1);
        Pvs vp;
        vp.compute_from_world(wall, 4);
        BakeParams bp;
        bp.texels_per_unit = 1.0f;
        bp.max_surface_size = 8;
        bp.atlas_size = 128;
        bp.shadows = false;
        bp.bounce_passes = 1;
        bp.direction_maps = true;
        bp.color_variation = 0.06f;
        BakeLight sun;
        sun.dir = {0.4f, -0.9f, 0.2f};
        sun.intensity = 1.2f;
        LightmapSet lm;
        const bool baked = bake_lightmaps(wall, {sun}, lm, bp);
        std::vector<rhi::TextureHandle> lm_tex, dir_tex;
        auto upload = [&](const std::vector<LightmapData> &src,
                          std::vector<rhi::TextureHandle> &dst) {
            for (rhi::TextureHandle h : dst) device.destroy_texture(h);
            dst.clear();
            for (const LightmapData &a : src) {
                rhi::TextureDesc td;
                td.width = a.width; td.height = a.height;
                td.format = rhi::TextureFormat::RGBA8;
                td.wrap_u = rhi::TextureWrap::ClampToEdge;
                td.wrap_v = rhi::TextureWrap::ClampToEdge;
                td.data = a.pixels.data();
                dst.push_back(device.create_texture(td));
            }
        };
        upload(lm.atlases, lm_tex);
        upload(lm.direction_atlases, dir_tex);
        const mat4 cam = mat4::perspective(radians(60.0f),
                                           static_cast<f32>(win_w) / static_cast<f32>(win_h),
                                           0.1f, 100.0f) *
                         mat4::look_at({10.5f, 8.0f, 14.0f}, {6.0f, 4.0f, 6.0f},
                                       {0.0f, 1.0f, 0.0f});
        auto render_dir = [&](bool with_dir, std::vector<u8> &buf) -> bool {
            CubeRenderDesc d;
            d.lightmaps = &lm;
            d.lightmap_textures = &lm_tex;
            if (with_dir) d.direction_textures = &dir_tex;
            d.pvs = &vp;
            d.eye = {10.0f, 10.0f, 10.0f};
            device.clear(0.0f, 0.0f, 0.0f, 1.0f);
            return render_cube_world(device, wall, cam, pipes, d, nullptr) &&
                   device.read_pixels(0, 0, win_w, win_h, buf.data(),
                                      static_cast<u32>(buf.size()));
        };
        std::vector<u8> px_on(static_cast<std::size_t>(win_w) * win_h * 4, 0);
        std::vector<u8> px_off(px_on.size(), 0);
        const bool dir_render_ok = pipes_ok && baked &&
                                   !lm.direction_atlases.empty() &&
                                   render_dir(true, px_on) && render_dir(false, px_off);
        f32 dir_diff = 0.0f;
        for (std::size_t i = 0; i < px_on.size(); i += 4) {
            dir_diff += std::fabs(static_cast<f32>(px_on[i]) - static_cast<f32>(px_off[i]));
        }
        dir_diff /= static_cast<f32>(px_on.size() / 4);
        v.check(dir_render_ok && dir_diff > 0.5f,
                "pvs/lm: direction map shading changes rendered pixels");

        VisibilityScheduler sched;
        const bool sched_ok = sched.init(device, 16, 4, 2);
        u32 total_issued = 0, total_culled = 0, total_skipped = 0;
        for (u32 f = 0; f < 4 && sched_ok; ++f) {
            sched.begin_frame(&vp, {10.0f, 10.0f, 10.0f});
            sched.poll(device);
            for (u32 i = 0; i < 6; ++i) {
                const Aabb box{{static_cast<f32>(i), 2.0f, 2.0f},
                               {static_cast<f32>(i + 1), 3.0f, 3.0f}};
                if (sched.should_render(i, box) && sched.begin_query(i, device)) {
                    sched.end_query(i, device);
                }
            }
            total_issued += sched.stats().query_issued;
            total_culled += sched.stats().pvs_culled;
            total_skipped += sched.stats().skipped_frames;
        }
        log(LogLevel::Info,
            "[verify] visibility scheduler: issued=%u pvs_culled=%u skipped=%u",
            total_issued, total_culled, total_skipped);
        v.check(sched_ok && total_issued > 0 && (total_culled > 0 || total_skipped > 0),
                "pvs/lm: progressive visibility scheduler (PVS + frame-skip GPU queries)");
        sched.shutdown(device);
        for (rhi::TextureHandle h : lm_tex) device.destroy_texture(h);
        for (rhi::TextureHandle h : dir_tex) device.destroy_texture(h);
        device.bind_texture(1, kInvalidHandle);
        device.bind_texture(2, kInvalidHandle);
        destroy_mesh_pipelines(device, pipes);
    }
}

// ---------------------------------------------------------------------------
// M9 CPU checks: ECS / prefab / UI / undo stack / editor helpers
// ---------------------------------------------------------------------------
void append_m9_cpu_checks(Verifier &v)
{
    using namespace octa::editor;

    // ---- prefab 编解码与坏数据拒绝 ----
    Prefab pf;
    pf.name = "shot";
    PrefabEntity e0;
    e0.name = "root";
    e0.position = {1.0f, 2.0f, 3.0f};
    e0.has_mesh = true;
    e0.mesh.mesh_name = "cube";
    e0.mesh.slot_overrides["mat_front"] = "m9_plain";
    e0.mesh.emissive = true;
    e0.mesh.emissive_scale = 1.5f;
    e0.mesh.tint = {1.0f, 0.5f, 0.25f, 1.0f};
    PrefabEntity e1;
    e1.name = "child";
    e1.position = {0.0f, 1.0f, 0.0f};
    e1.rotation_deg = {0.0f, 90.0f, 0.0f};
    e1.has_light = true;
    e1.light.color = {1.0f, 0.0f, 0.0f};
    e1.light.intensity = 2.0f;
    e1.light.radius = 5.0f;
    e1.parent_index = 0;
    pf.entities = {e0, e1};
    std::vector<u8> pf_bytes;
    Prefab pf_dec;
    const bool pf_ok = encode_prefab(pf, pf_bytes) && decode_prefab(pf_bytes, pf_dec) &&
                       pf_dec.name == "shot" && pf_dec.entities.size() == 2 &&
                       pf_dec.entities[1].parent_index == 0 && pf_dec.entities[0].has_mesh &&
                       pf_dec.entities[0].mesh.slot_overrides.at("mat_front") == "m9_plain" &&
                       pf_dec.entities[1].has_light &&
                       std::fabs(pf_dec.entities[1].light.radius - 5.0f) < 1e-4f &&
                       std::fabs(pf_dec.entities[0].position.y - 2.0f) < 1e-4f;
    v.check(pf_ok, "m9: prefab encode/decode round-trip (mesh/slots/light/parent)");
    std::vector<u8> bad_pf = pf_bytes;
    bad_pf[0] = 'X';
    const bool bad_magic_ok = !decode_prefab(bad_pf, pf_dec);
    bad_pf = pf_bytes;
    bad_pf[4] = 9;
    const bool bad_ver_ok = !decode_prefab(bad_pf, pf_dec);
    bad_pf.assign(pf_bytes.begin(), pf_bytes.begin() + pf_bytes.size() / 2);
    const bool trunc_ok = !decode_prefab(bad_pf, pf_dec);
    bad_pf = pf_bytes;
    bad_pf.back() ^= 0x55;
    const bool crc_ok = !decode_prefab(bad_pf, pf_dec);
    Prefab empty_pf;
    std::vector<u8> empty_bytes;
    v.check(bad_magic_ok && bad_ver_ok && trunc_ok && crc_ok && !encode_prefab(empty_pf, empty_bytes),
            "m9: prefab bad magic/version/truncated/CRC/empty rejected");
    Prefab bad_parent_pf;
    bad_parent_pf.name = "bad_parent";
    PrefabEntity bad_parent_ent;
    bad_parent_ent.name = "self_parent";
    bad_parent_ent.parent_index = 0;
    bad_parent_pf.entities.push_back(bad_parent_ent);
    std::vector<u8> bad_parent_bytes;
    Prefab bad_parent_dec;
    const bool bad_parent_encoded = encode_prefab(bad_parent_pf, bad_parent_bytes);
    v.check(bad_parent_encoded && !decode_prefab(bad_parent_bytes, bad_parent_dec),
            "m9: prefab self/out-of-range parent index rejected on decode");

    // prefab v1 兼容读取（手工构造 v1 版本载荷）
    {
        std::vector<u8> payload;
        auto p32 = [&](u32 v) {
            payload.push_back(static_cast<u8>(v & 0xFF));
            payload.push_back(static_cast<u8>((v >> 8) & 0xFF));
            payload.push_back(static_cast<u8>((v >> 16) & 0xFF));
            payload.push_back(static_cast<u8>((v >> 24) & 0xFF));
        };
        auto pstr = [&](const char *s) {
            const u32 n = static_cast<u32>(std::strlen(s));
            p32(n);
            payload.insert(payload.end(), s, s + n);
        };
        auto pf32 = [&](f32 f) {
            u32 raw = 0;
            std::memcpy(&raw, &f, sizeof(raw));
            p32(raw);
        };
        pstr("v1pf");
        p32(1);
        pstr("v1_root");
        pf32(1.0f); pf32(2.0f); pf32(3.0f);
        pf32(0.0f); pf32(0.0f); pf32(0.0f);
        pf32(1.0f); pf32(1.0f); pf32(1.0f);
        p32(0);            // flags: no components
        p32(0xFFFFFFFFu);  // no parent
        std::vector<u8> v1_bytes;
        auto b32 = [&](u32 v) {
            v1_bytes.push_back(static_cast<u8>(v & 0xFF));
            v1_bytes.push_back(static_cast<u8>((v >> 8) & 0xFF));
            v1_bytes.push_back(static_cast<u8>((v >> 16) & 0xFF));
            v1_bytes.push_back(static_cast<u8>((v >> 24) & 0xFF));
        };
        b32(0x5054434Fu);
        b32(1);
        b32(static_cast<u32>(payload.size()));
        b32(resource::crc32_bytes(payload.data(), payload.size()));
        v1_bytes.insert(v1_bytes.end(), payload.begin(), payload.end());
        Prefab v1_dec;
        const bool v1_ok = decode_prefab(v1_bytes, v1_dec) && v1_dec.name == "v1pf" &&
                           v1_dec.entities.size() == 1 && v1_dec.entities[0].name == "v1_root" &&
                           std::fabs(v1_dec.entities[0].position.y - 2.0f) < 1e-4f;
        v.check(v1_ok, "m9: prefab v1 file still decodes (backward compatible)");
    }

    // ---- ECS 基础（与 self-test 互补的快速核对）----
    struct M9Pos { f32 x, y; };
    struct M9Flag { bool on; };
    ecs::World w;
    const ecs::ComponentId pos_id = w.register_component<M9Pos>("m9.pos");
    w.register_component<M9Flag>("m9.flag");
    const ecs::Entity ea = w.create_entity();
    const ecs::Entity eb = w.create_entity();
    w.add<M9Pos>(ea, M9Pos{1.0f, 2.0f});
    w.add<M9Pos>(eb, M9Pos{3.0f, 4.0f});
    w.add<M9Flag>(eb, M9Flag{true});
    u32 both = 0;
    w.each<M9Pos, M9Flag>([&](ecs::Entity, M9Pos &, M9Flag &) { ++both; });
    const auto wid = w.entities_with<M9Pos, M9Flag>();
    v.check(w.valid(ea) && w.valid(eb) && both == 1 && wid.size() == 1 && wid[0] == eb &&
                w.component_name(pos_id) == std::string("m9.pos") &&
                w.component_count<M9Pos>() == 2,
            "m9: ecs type registration + multi-component query");

    // ---- UI 绘制列表 / 字体图集 / 命中测试 ----
    UiDrawList dl;
    dl.panel({0.0f, 0.0f, 100.0f, 50.0f}, {0.5f, 0.5f, 0.5f, 1.0f}, {1.0f, 1.0f, 1.0f, 1.0f});
    const u32 panel_quads = dl.quad_count;
    dl.text(10.0f, 10.0f, "M9 ABC", {1.0f, 1.0f, 1.0f, 1.0f}, 2.0f);
    v.check(panel_quads == 5 && dl.quad_count == panel_quads + 6 && dl.glyph_count == 6 &&
                dl.vertex_count() == (panel_quads + 6) * 6,
            "m9: ui draw list panel (5 quads) + text glyph quads");
    std::vector<u8> atlas;
    u32 aw = 0, ah = 0;
    generate_ui_font_atlas(atlas, aw, ah);
    u32 lit = 0;
    for (std::size_t i = 0; i < atlas.size(); i += 4) {
        if (atlas[i] == 255 && atlas[i + 3] == 255) ++lit;
    }
    v.check(aw == kUiAtlasWidth && ah == kUiAtlasHeight &&
                atlas.size() == static_cast<std::size_t>(aw) * ah * 4 && lit > 500,
            "m9: ui 5x7 bitmap font atlas generated (glyphs + white block)");
    UiContext ctx;
    ctx.mouse_x = 50.0f;
    ctx.mouse_y = 25.0f;
    ctx.mouse_pressed = true;
    const bool clicked = ctx.click(7, {0.0f, 0.0f, 100.0f, 50.0f});
    ctx.mouse_pressed = false;
    const bool hover_only = ctx.click(8, {0.0f, 0.0f, 100.0f, 50.0f});
    const bool missed = ctx.click(9, {200.0f, 200.0f, 10.0f, 10.0f});
    v.check(clicked && ctx.clicked_id == 7 && ctx.click_count == 1 && !hover_only && !missed,
            "m9: ui context click hit test (inside press / hover / outside miss)");

    // ---- UndoStack 深度/标签 ----
    UndoStack us(2);
    SceneState s_a, s_b, s_c;
    us.push("a", s_a, s_b);
    us.push("b", s_b, s_c);
    const bool stack_ok1 = us.can_undo() && !us.can_redo() && us.undo_count() == 2 &&
                           us.next_undo_label() == "b";
    us.push("c", s_a, s_c);
    const bool stack_ok2 = us.undo_count() == 2 && us.next_undo_label() == "c" &&
                           us.next_redo_label().empty();
    v.check(stack_ok1 && stack_ok2, "m9: undo stack labels + max depth trimming");

    // ---- 进程工具：参数引用转义 + 空可执行文件拒绝 ----
    {
        const std::string q1 = platform::quote_arg("a b");
        const std::string q2 = platform::quote_arg("plain");
        const std::string q3 = platform::quote_arg("a\"b");
        u32 exit_code = 0;
        const bool empty_rejected = !platform::run_process("", "", exit_code) && exit_code != 0;
        v.check(q1 == "\"a b\"" && q2 == "plain" && q3 == "\"a\\\"b\"" && empty_rejected,
                "platform: process helper arg quoting + empty executable rejected");
    }
}

// ---------------------------------------------------------------------------
// M9 GPU checks: MRT / depth texture / GPU timer / deferred rendering /
// SceneManager / Editor+Prefab+UI rendering
// ---------------------------------------------------------------------------
void append_m9_gpu_checks(Verifier &v, rhi::Device &device, u32 win_w, u32 win_h,
                          const std::string &assets_root)
{
    using namespace octa::resource;
    (void)win_w;
    (void)win_h;

    const std::string assets_dir = assets_root;
    const std::string tmp_dir = platform::temp_dir();
    Vfs vfs;
    vfs.add_dir(tmp_dir);
    vfs.add_dir(assets_dir);
    ResourceRegistry reg(device, vfs);

    const MeshResource *cube_mesh = reg.get_or_load_mesh("cube", "models/cube.obj");
    // 法线贴图夹具（4x4 恒定 (200,128,255) → 切线空间 +X 倾斜）
    ImageData normal_img;
    normal_img.width = 4;
    normal_img.height = 4;
    normal_img.channels = 4;
    normal_img.pitch = 16;
    normal_img.data.assign(64, 0);
    for (std::size_t i = 0; i < 16; ++i) {
        normal_img.data[i * 4 + 0] = 200;
        normal_img.data[i * 4 + 1] = 128;
        normal_img.data[i * 4 + 2] = 255;
        normal_img.data[i * 4 + 3] = 255;
    }
    std::vector<u8> normal_tga;
    std::string normal_disk;
    const bool normal_tga_ok = encode_tga(normal_img, normal_tga) &&
                               vfs.write_file("textures/m9_normal.tga", normal_tga, &normal_disk);

    VSlot plain_slot;
    plain_slot.name = "m9_plain";
    plain_slot.texture = "textures/checker.png";
    plain_slot.pipeline = "textured";
    plain_slot.emissive = 1.0f;
    const MaterialResource *mat_plain = reg.get_or_load_material("m9_plain", plain_slot);
    VSlot nmap_slot = plain_slot;
    nmap_slot.name = "m9_nmap";
    nmap_slot.normal_map = "textures/m9_normal.tga";
    nmap_slot.normal_strength = 1.5f;
    const MaterialResource *mat_nmap = reg.get_or_load_material("m9_nmap", nmap_slot);
    VSlot glow_slot;
    glow_slot.name = "m9_glow";
    glow_slot.pipeline = "glow";
    glow_slot.emissive = 4.0f;
    glow_slot.tint = {1.0f, 0.8f, 0.3f, 1.0f};
    reg.get_or_load_material("m9_glow", glow_slot);
    VSlot panel_slot;
    panel_slot.name = "m9_panel";
    panel_slot.pipeline = "solid";
    panel_slot.tint = {0.85f, 0.85f, 0.85f, 1.0f};
    reg.get_or_load_material("m9_panel", panel_slot);
    v.check(cube_mesh && mat_plain && mat_nmap && mat_nmap->normal_texture != kInvalidHandle &&
                normal_tga_ok,
            "m9: deferred test assets (cube + checker + normal map material)");

    // 公共全屏四边形与纹理采样 helper
    const FullscreenVertex quad_verts[4] = {
        {-1.0f, -1.0f, 0.0f, 0.0f},
        {1.0f, -1.0f, 1.0f, 0.0f},
        {-1.0f, 1.0f, 0.0f, 1.0f},
        {1.0f, 1.0f, 1.0f, 1.0f},
    };
    rhi::BufferDesc qbd{};
    qbd.type = rhi::BufferType::Vertex;
    qbd.usage = rhi::BufferUsage::Static;
    qbd.size_bytes = sizeof(quad_verts);
    const rhi::BufferHandle quad_vbo = device.create_buffer(qbd, quad_verts);
    const rhi::VertexAttribute fs_attrs[2] = {
        {0, 2, 0, rhi::VertexAttribType::Float, 0},
        {1, 2, 8, rhi::VertexAttribType::Float, 0},
    };
    const char *sample_vs = R"GLSL(
#version 330 core
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUV;
out vec2 vUV;
void main()
{
    vUV = aUV;
    gl_Position = vec4(aPos, 0.0, 1.0);
}
)GLSL";
    const char *sample_fs = R"GLSL(
#version 330 core
in vec2 vUV;
uniform sampler2D uTexture;
out vec4 FragColor;
void main()
{
    FragColor = texture(uTexture, vUV);
}
)GLSL";
    const rhi::PipelineHandle sample_pipe = make_pipeline(
        device, sample_vs, sample_fs, fs_attrs, 2, static_cast<u32>(sizeof(FullscreenVertex)),
        false, false, false, false);

    // 采样纹理到 RGBA32F 临时目标并读回 f32 像素
    auto sample_texture_f32 = [&](rhi::TextureHandle tex, u32 w, u32 h, std::vector<f32> &out) {
        rhi::FramebufferDesc fd{};
        fd.width = w;
        fd.height = h;
        fd.color_format = rhi::TextureFormat::RGBA32F;
        fd.color_attachment_count = 1;
        fd.depth = false;
        fd.samples = 1;
        const rhi::FramebufferHandle fbo = device.create_framebuffer(fd);
        if (fbo == kInvalidHandle) return false;
        device.bind_framebuffer(fbo);
        device.set_viewport(0, 0, w, h);
        device.clear(0.0f, 0.0f, 0.0f, 0.0f);
        device.bind_pipeline(sample_pipe);
        device.bind_vertex_buffer(quad_vbo);
        device.bind_sampler(0, kInvalidHandle);
        device.bind_texture(0, tex);
        device.set_uniform_i32(sample_pipe, "uTexture", 0);
        device.draw(rhi::PrimitiveType::TriangleStrip, 4);
        out.assign(static_cast<std::size_t>(w) * h * 4, 0.0f);
        const bool ok = device.read_pixels_f32(0, 0, w, h, out.data(),
                                               static_cast<u32>(out.size() * sizeof(f32)));
        device.bind_texture(0, kInvalidHandle);
        device.bind_framebuffer(kInvalidHandle);
        device.destroy_framebuffer(fbo);
        return ok;
    };

    // ---- 1) RHI：MRT 双附件 ----
    {
        const char *mrt_vs = R"GLSL(
#version 330 core
layout(location = 0) in vec2 aPos;
void main() { gl_Position = vec4(aPos, 0.0, 1.0); }
)GLSL";
        const char *mrt_fs = R"GLSL(
#version 330 core
layout(location = 0) out vec4 o0;
layout(location = 1) out vec4 o1;
void main()
{
    o0 = vec4(0.25, 0.5, 0.75, 1.0);
    o1 = vec4(0.9, 0.1, 0.2, 1.0);
}
)GLSL";
        const rhi::VertexAttribute pos_only[1] = {{0, 2, 0, rhi::VertexAttribType::Float, 0}};
        const rhi::PipelineHandle mrt_pipe =
            make_pipeline(device, mrt_vs, mrt_fs, pos_only, 1,
                          static_cast<u32>(sizeof(FullscreenVertex)), false, false, false, false);
        rhi::FramebufferDesc fd{};
        fd.width = 32;
        fd.height = 32;
        fd.color_format = rhi::TextureFormat::RGBA16F;
        fd.color_attachment_count = 2;
        fd.color_formats[1] = rhi::TextureFormat::RGBA8;
        fd.depth = true;
        fd.samples = 1;
        const rhi::FramebufferHandle fbo = device.create_framebuffer(fd);
        const rhi::TextureHandle att0 =
            fbo != kInvalidHandle ? device.framebuffer_color_texture(fbo, 0) : kInvalidHandle;
        const rhi::TextureHandle att1 =
            fbo != kInvalidHandle ? device.framebuffer_color_texture(fbo, 1) : kInvalidHandle;
        bool mrt_ok = false;
        if (fbo != kInvalidHandle && att0 != kInvalidHandle && att1 != kInvalidHandle &&
            att0 != att1 && mrt_pipe != kInvalidHandle) {
            device.bind_framebuffer(fbo);
            device.set_viewport(0, 0, 32, 32);
            device.clear(0.0f, 0.0f, 0.0f, 1.0f);
            device.bind_pipeline(mrt_pipe);
            device.bind_vertex_buffer(quad_vbo);
            device.draw(rhi::PrimitiveType::TriangleStrip, 4);
            device.bind_framebuffer(kInvalidHandle);
            std::vector<f32> px0;
            const bool r0 = sample_texture_f32(att0, 8, 8, px0);
            std::vector<f32> px1;
            const bool r1 = sample_texture_f32(att1, 8, 8, px1);
            if (r0 && r1) {
                const f32 *p0 = &px0[0];
                const f32 *p1 = &px1[0];
                mrt_ok = std::fabs(p0[0] - 0.25f) < 0.02f && std::fabs(p0[1] - 0.5f) < 0.02f &&
                         std::fabs(p0[2] - 0.75f) < 0.02f &&
                         std::fabs(p1[0] - 0.9f) < 0.03f && std::fabs(p1[1] - 0.1f) < 0.03f &&
                         std::fabs(p1[2] - 0.2f) < 0.03f;
                log(LogLevel::Info, "[verify] mrt pixels: att0=%.3f,%.3f,%.3f att1=%.3f,%.3f,%.3f",
                    p0[0], p0[1], p0[2], p1[0], p1[1], p1[2]);
            }
        }
        v.check(mrt_ok, "m9: MRT framebuffer writes two distinct attachments");

        // 负例：越界附件索引 / 超限附件数 / MRT+MSAA
        const rhi::TextureHandle bad_att = device.framebuffer_color_texture(fbo, 2);
        rhi::FramebufferDesc too_many = fd;
        too_many.color_attachment_count = 5;
        const rhi::FramebufferHandle f_too_many = device.create_framebuffer(too_many);
        rhi::FramebufferDesc mrt_msaa = fd;
        mrt_msaa.samples = 4;
        const rhi::FramebufferHandle f_mrt_msaa = device.create_framebuffer(mrt_msaa);
        v.check(fbo != kInvalidHandle && bad_att == kInvalidHandle &&
                    f_too_many == kInvalidHandle && f_mrt_msaa == kInvalidHandle,
                "m9: MRT invalid attachment index / >4 attachments / MRT+MSAA rejected");
        if (f_mrt_msaa != kInvalidHandle) device.destroy_framebuffer(f_mrt_msaa);
        if (f_too_many != kInvalidHandle) device.destroy_framebuffer(f_too_many);
        if (fbo != kInvalidHandle) device.destroy_framebuffer(fbo);
        if (mrt_pipe != kInvalidHandle) device.destroy_pipeline(mrt_pipe);
    }

    // ---- 2) RHI：深度纹理 FBO 写入 + 采样回读 ----
    {
        const char *depth_vs = R"GLSL(
#version 330 core
layout(location = 0) in vec2 aPos;
void main() { gl_Position = vec4(aPos, 0.25, 1.0); }
)GLSL";
        const char *depth_fs = R"GLSL(
#version 330 core
void main() {}
)GLSL";
        const rhi::VertexAttribute pos_only[1] = {{0, 2, 0, rhi::VertexAttribType::Float, 0}};
        const rhi::PipelineHandle depth_pipe =
            make_pipeline(device, depth_vs, depth_fs, pos_only, 1,
                          static_cast<u32>(sizeof(FullscreenVertex)), true, true, false, false);
        rhi::FramebufferDesc fd{};
        fd.width = 32;
        fd.height = 32;
        fd.color_attachment_count = 0;
        fd.depth = false;
        fd.depth_texture = true;
        fd.samples = 1;
        const rhi::FramebufferHandle fbo = device.create_framebuffer(fd);
        const rhi::TextureHandle dtex =
            fbo != kInvalidHandle ? device.framebuffer_depth_texture(fbo) : kInvalidHandle;
        bool depth_ok = false;
        if (fbo != kInvalidHandle && dtex != kInvalidHandle && depth_pipe != kInvalidHandle) {
            device.bind_framebuffer(fbo);
            device.set_viewport(0, 0, 32, 32);
            device.clear(0.0f, 0.0f, 0.0f, 1.0f);
            device.bind_pipeline(depth_pipe);
            device.bind_vertex_buffer(quad_vbo);
            device.draw(rhi::PrimitiveType::TriangleStrip, 4);
            device.bind_framebuffer(kInvalidHandle);
            std::vector<f32> px;
            const bool read_ok = sample_texture_f32(dtex, 8, 8, px);
            if (read_ok) {
                const f32 d = px[0];
                log(LogLevel::Info, "[verify] depth texture sampled: %.4f (expected ~0.625)", d);
                depth_ok = std::fabs(d - 0.625f) < 0.02f;
            }
        }
        const rhi::TextureHandle no_color =
            fbo != kInvalidHandle ? device.framebuffer_color_texture(fbo, 0) : kInvalidHandle;
        v.check(depth_ok && no_color == kInvalidHandle,
                "m9: depth-only texture framebuffer writes depth + no color attachment");
        if (fbo != kInvalidHandle) device.destroy_framebuffer(fbo);
        if (depth_pipe != kInvalidHandle) device.destroy_pipeline(depth_pipe);
        // 无深度纹理附件的普通 FBO：framebuffer_depth_texture 必须返回 invalid
        rhi::FramebufferDesc cfd{};
        cfd.width = 8;
        cfd.height = 8;
        cfd.color_format = rhi::TextureFormat::RGBA8;
        cfd.depth = false;
        cfd.samples = 1;
        const rhi::FramebufferHandle cfbo = device.create_framebuffer(cfd);
        log(LogLevel::Info, "[verify] expected error case: framebuffer_depth_texture on color-only FBO");
        const rhi::TextureHandle no_depth_tex =
            cfbo != kInvalidHandle ? device.framebuffer_depth_texture(cfbo) : kInvalidHandle;
        v.check(cfbo != kInvalidHandle && no_depth_tex == kInvalidHandle,
                "m9: color-only framebuffer rejects depth_texture query");
        if (cfbo != kInvalidHandle) device.destroy_framebuffer(cfbo);
    }

    // ---- 3) RHI：GPU 计时查询（含非阻塞结果查询） ----
    {
        const rhi::GpuTimerHandle timer = device.create_gpu_timer();
        bool begin_ok = false, end_ok = false, res_ok = false, dup_rejected = false;
        bool active_result_rejected = false, double_end_rejected = false;
        bool nb_active_rejected = false;
        f32 ms = -1.0f;
        if (timer != kInvalidHandle) {
            begin_ok = device.begin_gpu_timer(timer);
            dup_rejected = !device.begin_gpu_timer(timer);
            active_result_rejected = !device.gpu_timer_result_ms(timer, ms);
            f32 active_nb = 0.0f;
            nb_active_rejected = !device.gpu_timer_result_ms_nonblocking(timer, active_nb);
            double_end_rejected = !device.end_gpu_timer(timer + 1000);  // 非活动/非法句柄
            end_ok = device.end_gpu_timer(timer);
            f32 nb_ms = -1.0f;
            bool nb_ready = false;
            for (int tries = 0; tries < 64 && !nb_ready; ++tries) {
                nb_ready = device.gpu_timer_result_ms_nonblocking(timer, nb_ms);
            }
            if (!nb_ready) {
                f32 dummy = 0.0f;
                if (device.gpu_timer_result_ms(timer, dummy)) {
                    nb_ready = device.gpu_timer_result_ms_nonblocking(timer, nb_ms);
                }
            }
            res_ok = device.gpu_timer_result_ms(timer, ms);
            f32 ms2 = -1.0f;
            const bool second = device.gpu_timer_result_ms(timer, ms2);
            if (second) ms = std::max(ms, ms2);
            log(LogLevel::Info, "[verify] gpu timer nonblocking: ready=%d ms=%.4f",
                nb_ready ? 1 : 0, nb_ms);
            v.check(nb_ready && nb_ms >= 0.0f && nb_active_rejected,
                    "m9: GPU timer nonblocking result query (no Finish) + active rejection");
            device.destroy_gpu_timer(timer);
        } else {
            v.check(false, "m9: GPU timer nonblocking result query (no Finish) + active rejection");
        }
        bool invalid_result_rejected = false;
        {
            f32 bad_ms = 0.0f;
            invalid_result_rejected = !device.gpu_timer_result_ms(99999u, bad_ms);
        }
        bool invalid_nb_rejected = false;
        {
            f32 bad_ms = 0.0f;
            invalid_nb_rejected = !device.gpu_timer_result_ms_nonblocking(99999u, bad_ms);
        }
        log(LogLevel::Info, "[verify] gpu timer: begin=%d end=%d result=%d ms=%.4f",
            begin_ok ? 1 : 0, end_ok ? 1 : 0, res_ok ? 1 : 0, ms);
        v.check(timer != kInvalidHandle && begin_ok && dup_rejected && active_result_rejected &&
                    double_end_rejected && end_ok && res_ok && ms >= 0.0f &&
                    invalid_result_rejected && invalid_nb_rejected,
                "m9: GPU timer query begin/end/result + negative paths");
    }
    // ---- 4) DeferredRenderer：G-buffer / 法线贴图 / 阴影贴图 / 点光 / 合成 ----
    {
        using namespace octa::render;
        scene::Scene dsc(reg);
        auto add_cube = [&](const char *name, const vec3 &pos, const vec3 &scale,
                            const std::string &mat) {
            const scene::EntityId id = dsc.create_entity(name);
            auto *tr = dsc.get_transform(id);
            tr->position = pos;
            tr->scale = scale;
            auto *mr = dsc.get_mesh_renderer(id);
            mr->mesh_name = "cube";
            for (const auto &sub : cube_mesh->cpu.submeshes) {
                mr->slot_overrides[sub.vslot_name] = mat;
            }
            return id;
        };
        add_cube("floor", {0.0f, -1.0f, 0.0f}, {4.0f, 0.2f, 4.0f}, "m9_nmap");
        add_cube("pillar", {0.0f, 0.0f, 0.0f}, {0.8f, 1.8f, 0.8f}, "m9_plain");
        add_cube("panel", {-1.4f, -0.88f, 1.2f}, {1.0f, 0.04f, 1.0f}, "m9_panel");
        add_cube("shadow_caster", {-1.4f, 0.2f, 1.2f}, {0.35f, 0.35f, 0.35f}, "m9_plain");
        add_cube("glow_cube", {1.6f, -0.6f, 0.6f}, {0.5f, 0.5f, 0.5f}, "m9_glow");
        const scene::EntityId light_red = dsc.create_entity("light_red");
        dsc.get_transform(light_red)->position = {1.5f, 1.2f, 2.0f};
        {
            auto *l = dsc.get_light(light_red);
            l->color = {1.0f, 0.15f, 0.1f};
            l->intensity = 1.4f;
            l->radius = 9.0f;
        }
        const scene::EntityId light_blue = dsc.create_entity("light_blue");
        dsc.get_transform(light_blue)->position = {-1.8f, 0.8f, 1.8f};
        {
            auto *l = dsc.get_light(light_blue);
            l->color = {0.15f, 0.3f, 1.0f};
            l->intensity = 1.2f;
            l->radius = 9.0f;
        }

        // 动画实体（MD2 动态网格）纳入延迟阴影 casters 与 G-buffer
        const AnimatedMeshResource *hero_anim =
            reg.get_or_load_animated_mesh("md2_hero", "models/test.md2");
        const scene::EntityId anim_ent = dsc.create_entity("animated_caster");
        dsc.get_transform(anim_ent)->position = {0.9f, -0.2f, 1.7f};
        dsc.get_transform(anim_ent)->scale = {0.8f, 0.8f, 0.8f};
        {
            auto *ac = dsc.get_animation(anim_ent);
            ac->mesh_name = "md2_hero";
            ac->speed = 1.0f;
            ac->loop = true;
        }
        const bool anim_entity_ok = hero_anim != nullptr && dsc.get_animation(anim_ent) != nullptr;
        dsc.update(0.5f);

        const vec3 eye{0.0f, 1.6f, 4.5f};
        const vec3 target{0.0f, 0.1f, 0.0f};
        const f32 fovy = radians(55.0f);
        const u32 dw = 256, dh = 192;
        const u32 vw = 320, vh = 240;
        const mat4 proj = mat4::perspective(fovy, static_cast<f32>(dw) / dh, 0.1f, 50.0f);
        const mat4 view = mat4::look_at(eye, target, {0.0f, 1.0f, 0.0f});
        world::Frustum frustum;
        frustum.set_from_view_proj(proj * view);

        DeferredConfig cfg;
        cfg.clear_color[0] = 0.02f;
        cfg.clear_color[1] = 0.02f;
        cfg.clear_color[2] = 0.03f;
        cfg.clear_color[3] = 1.0f;
        cfg.shadow_size = 256;
        cfg.light_dir = {-0.4f, -0.85f, -0.35f};
        cfg.light_color = {1.0f, 0.95f, 0.85f};
        cfg.light_intensity = 1.1f;
        cfg.ambient = 0.08f;
        cfg.shadows = true;
        cfg.normal_maps = true;
        cfg.tonemap_aces = true;
        cfg.exposure = 1.0f;
        cfg.vignette = 0.15f;

        DeferredRenderer deferred;
        const bool dinit = deferred.init(device, dw, dh, 256);
        v.check(dinit && deferred.initialized() && deferred.gbuffer_framebuffer() != kInvalidHandle &&
                    deferred.shadow_framebuffer() != kInvalidHandle &&
                    deferred.hdr_framebuffer() != kInvalidHandle,
                "m9: deferred renderer init (G-buffer MRT + shadow depth + HDR)");

        DeferredStats stats;
        const rhi::GpuTimerHandle d_timer = device.create_gpu_timer();
        bool timer_started = false;
        if (d_timer != kInvalidHandle) timer_started = device.begin_gpu_timer(d_timer);
        const bool render_ok = dinit && deferred.render(device, dsc, frustum, eye, view, proj, vw,
                                                        vh, cfg, &stats);
        f32 deferred_ms = -1.0f;
        if (timer_started && device.end_gpu_timer(d_timer)) {
            device.gpu_timer_result_ms(d_timer, deferred_ms);
        }
        if (d_timer != kInvalidHandle) device.destroy_gpu_timer(d_timer);
        log(LogLevel::Info,
            "[verify] m9 deferred stats: ok=%d attachments=%u lights=%u shadow=%u normal_mapped=%u shadow_casters=%u draws=%u gpu_ms=%.4f",
            render_ok ? 1 : 0, stats.gbuffer_attachments, stats.lights, stats.shadow_size,
            stats.normal_mapped, stats.shadow_casters, stats.geometry_draws, deferred_ms);
        v.check(render_ok && stats.gbuffer_attachments == 3 && stats.lights == 2 &&
                    stats.shadow_size == 256 && stats.normal_mapped >= 1 &&
                    stats.shadow_casters >= 5 && stats.geometry_draws >= 5 &&
                    deferred_ms >= 0.0f,
                "m9: deferred full render (3-attachment G-buffer, 2 lights, shadow casters, normal maps, GPU timing)");
        log(LogLevel::Info,
            "[verify] m9 deferred animation: entity_ok=%d shadow_casters=%u draws=%u",
            anim_entity_ok ? 1 : 0, stats.shadow_casters, stats.geometry_draws);
        v.check(anim_entity_ok && stats.shadow_casters >= 11 && stats.geometry_draws >= 11,
                "m9: deferred shadow/G-buffer include AnimationComponent dynamic mesh");

        // G-buffer 附件采样与逐像素分析
        std::vector<f32> alb, nrm, aux, dep;
        const bool read_albedo = render_ok && sample_texture_f32(deferred.gbuffer_albedo(), dw, dh, alb);
        const bool read_normal = render_ok && sample_texture_f32(deferred.gbuffer_normal(), dw, dh, nrm);
        const bool read_aux = render_ok && sample_texture_f32(deferred.gbuffer_aux(), dw, dh, aux);
        const bool read_depth = render_ok && sample_texture_f32(deferred.gbuffer_depth(), dw, dh, dep);
        u32 geom_pixels = 0;
        u32 normal_valid = 0;
        u32 normal_mapped_pixels = 0;
        u32 albedo_visible = 0;
        f32 aux_max = 0.0f;
        if (read_albedo && read_normal && read_aux && read_depth) {
            for (std::size_t i = 0; i < static_cast<std::size_t>(dw) * dh; ++i) {
                const f32 *p_alb = &alb[i * 4];
                const f32 *p_nrm = &nrm[i * 4];
                const f32 *p_aux = &aux[i * 4];
                const f32 d = dep[i * 4];
                if (d >= 0.9995f) continue;
                ++geom_pixels;
                if (p_alb[0] + p_alb[1] + p_alb[2] > 0.05f) ++albedo_visible;
                const f32 len = std::sqrt(p_nrm[0] * p_nrm[0] + p_nrm[1] * p_nrm[1] +
                                          p_nrm[2] * p_nrm[2]);
                if (len > 0.85f && len < 1.15f) ++normal_valid;
                if (p_nrm[3] > 0.5f) ++normal_mapped_pixels;
                aux_max = std::max(aux_max, std::max(p_aux[0], std::max(p_aux[1], p_aux[2])));
            }
            const f32 geom_ratio = static_cast<f32>(geom_pixels) /
                                   static_cast<f32>(dw * dh);
            const f32 normal_ok_ratio = geom_pixels > 0
                ? static_cast<f32>(normal_valid) / static_cast<f32>(geom_pixels) : 0.0f;
            const f32 albedo_ratio = geom_pixels > 0
                ? static_cast<f32>(albedo_visible) / static_cast<f32>(geom_pixels) : 0.0f;
            log(LogLevel::Info,
                "[verify] m9 gbuffer: geom=%.3f albedo=%.3f normal_unit=%.3f mapped_px=%u aux_max=%.3f",
                geom_ratio, albedo_ratio, normal_ok_ratio, normal_mapped_pixels, aux_max);
            v.check(geom_ratio > 0.10f && albedo_ratio > 0.5f && normal_ok_ratio > 0.8f &&
                        normal_mapped_pixels > 100 && aux_max > 0.5f,
                    "m9: G-buffer albedo/normal(unit)/normal-map mask/emissive/aux populated");
            v.check(normal_mapped_pixels > 100 && normal_mapped_pixels < geom_pixels,
                    "m9: normal-map mask only set on mapped materials (mixed G-buffer)");
        } else {
            v.check(false, "m9: G-buffer albedo/normal/aux/depth readback");
            v.check(false, "m9: normal-map mask only set on mapped materials (mixed G-buffer)");
        }

        // 阴影贴图深度内容
        std::vector<f32> shadow_px;
        const bool read_shadow = render_ok &&
            sample_texture_f32(deferred.shadow_texture(), 256, 256, shadow_px);
        u32 shadow_covered = 0;
        f32 shadow_min = 1.0f;
        if (read_shadow) {
            for (std::size_t i = 0; i < static_cast<std::size_t>(256) * 256; ++i) {
                const f32 d = shadow_px[i * 4];
                if (d < 0.999f) ++shadow_covered;
                shadow_min = std::min(shadow_min, d);
            }
        }
        const f32 shadow_ratio = static_cast<f32>(shadow_covered) /
                                 static_cast<f32>(256 * 256);
        log(LogLevel::Info, "[verify] m9 shadow map: covered=%.3f min_depth=%.4f", shadow_ratio,
            shadow_min);
        v.check(read_shadow && shadow_ratio > 0.005f && shadow_ratio < 0.95f && shadow_min < 0.9f,
                "m9: shadow depth texture populated by shadow pass");

        // 阴影开/关输出亮度对比
        std::vector<u8> out_shadow(static_cast<std::size_t>(vw) * vh * 4, 0);
        std::vector<u8> out_noshadow(static_cast<std::size_t>(vw) * vh * 4, 0);
        bool read_out_shadow = render_ok && device.read_pixels(0, 0, vw, vh, out_shadow.data(),
                                                               static_cast<u32>(out_shadow.size()));
        DeferredConfig cfg_noshadow = cfg;
        cfg_noshadow.shadows = false;
        bool noshadow_ok = deferred.render(device, dsc, frustum, eye, view, proj, vw, vh,
                                           cfg_noshadow, nullptr);
        if (noshadow_ok) {
            noshadow_ok = device.read_pixels(0, 0, vw, vh, out_noshadow.data(),
                                             static_cast<u32>(out_noshadow.size()));
        }
        const f32 luma_shadow = mean_luma(out_shadow, vw, vh);
        const f32 luma_noshadow = mean_luma(out_noshadow, vw, vh);
        log(LogLevel::Info, "[verify] m9 shadow on/off mean luma: on=%.3f off=%.3f", luma_shadow,
            luma_noshadow);
        v.check(read_out_shadow && noshadow_ok && luma_shadow > 2.0f &&
                    luma_shadow < luma_noshadow - 0.02f,
                "m9: shadow pass darkens occluded output vs shadows disabled");

        // 法线贴图开/关 G-buffer 法线差异
        DeferredConfig cfg_nonmap = cfg;
        cfg_nonmap.normal_maps = false;
        cfg_nonmap.shadows = false;
        DeferredStats stats_nonmap;
        bool nonmap_ok = deferred.render_gbuffer(device, dsc, frustum, eye, view, proj,
                                                 cfg_nonmap, &stats_nonmap);
        std::vector<f32> nrm_off;
        if (nonmap_ok) nonmap_ok = sample_texture_f32(deferred.gbuffer_normal(), dw, dh, nrm_off);
        f32 normal_diff = 0.0f;
        u32 normal_diff_pixels = 0;
        if (nonmap_ok && nrm_off.size() == nrm.size()) {
            for (std::size_t i = 0; i < static_cast<std::size_t>(dw) * dh; ++i) {
                const f32 *a = &nrm[i * 4];
                const f32 *b = &nrm_off[i * 4];
                const f32 d = std::fabs(a[0] - b[0]) + std::fabs(a[1] - b[1]) +
                              std::fabs(a[2] - b[2]);
                if (d > 0.1f) ++normal_diff_pixels;
                normal_diff = std::max(normal_diff, d);
            }
        }
        log(LogLevel::Info, "[verify] m9 normal map on/off: diff_pixels=%u max_diff=%.3f mapped=%u/0",
            normal_diff_pixels, normal_diff, stats.normal_mapped);
        v.check(nonmap_ok && stats_nonmap.normal_mapped == 0 && normal_diff_pixels > 50 &&
                    normal_diff > 0.2f,
                "m9: normal map perturbs G-buffer normals when enabled");

        // 点光源开/关与光色影响（HDR 均值）
        auto hdr_mean = [&](const DeferredConfig &c, DeferredStats &st, vec3 &mean_out) {
            mean_out = vec3{};
            if (!deferred.render(device, dsc, frustum, eye, view, proj, vw, vh, c, &st)) return false;
            std::vector<f32> hdr;
            if (!sample_texture_f32(deferred.hdr_color(), dw, dh, hdr)) return false;
            f64 sr = 0, sg = 0, sb = 0;
            u32 n = 0;
            for (std::size_t i = 0; i < static_cast<std::size_t>(dw) * dh; ++i) {
                if (dep.size() >= (i + 1) * 4 && dep[i * 4] >= 0.9995f) continue;
                sr += hdr[i * 4 + 0];
                sg += hdr[i * 4 + 1];
                sb += hdr[i * 4 + 2];
                ++n;
            }
            if (n == 0) return false;
            mean_out = {static_cast<f32>(sr / n), static_cast<f32>(sg / n),
                        static_cast<f32>(sb / n)};
            return true;
        };
        DeferredConfig cfg_lights = cfg;
        cfg_lights.shadows = false;
        cfg_lights.ambient = 0.05f;
        vec3 mean_two_lights{};
        DeferredStats st_two;
        const bool two_lights_ok = hdr_mean(cfg_lights, st_two, mean_two_lights);
        // 移除所有点光源
        for (scene::EntityId id : dsc.entities()) {
            if (dsc.world().has<scene::PointLightComponent>(id)) {
                dsc.world().remove<scene::PointLightComponent>(id);
            }
        }
        vec3 mean_zero_lights{};
        DeferredStats st_zero;
        const bool zero_lights_ok = hdr_mean(cfg_lights, st_zero, mean_zero_lights);
        const f32 luma_two = mean_two_lights.x + mean_two_lights.y + mean_two_lights.z;
        const f32 luma_zero = mean_zero_lights.x + mean_zero_lights.y + mean_zero_lights.z;
        log(LogLevel::Info, "[verify] m9 lights on/off hdr mean: on=(%.4f,%.4f,%.4f) off=(%.4f,%.4f,%.4f)",
            mean_two_lights.x, mean_two_lights.y, mean_two_lights.z, mean_zero_lights.x,
            mean_zero_lights.y, mean_zero_lights.z);
        v.check(two_lights_ok && zero_lights_ok && st_two.lights == 2 && st_zero.lights == 0 &&
                    luma_two > luma_zero * 1.05f,
                "m9: deferred point lights add HDR luminance (2 lights vs 0)");

        // 单色点光主导输出色调
        const scene::EntityId red_light = dsc.create_entity("red_only");
        dsc.get_transform(red_light)->position = {0.0f, 0.5f, 1.5f};
        {
            auto *l = dsc.get_light(red_light);
            l->color = {1.0f, 0.05f, 0.05f};
            l->intensity = 2.0f;
            l->radius = 9.0f;
        }
        DeferredConfig cfg_red = cfg_lights;
        cfg_red.ambient = 0.02f;
        cfg_red.light_intensity = 0.1f;
        vec3 mean_red{};
        DeferredStats st_red;
        const bool red_ok = hdr_mean(cfg_red, st_red, mean_red);
        log(LogLevel::Info, "[verify] m9 red light hdr mean: (%.4f,%.4f,%.4f) lights=%u",
            mean_red.x, mean_red.y, mean_red.z, st_red.lights);
        v.check(red_ok && st_red.lights == 1 && mean_red.x > mean_red.z * 1.5f &&
                    mean_red.x > mean_red.y * 1.5f,
                "m9: point light color tints deferred lighting (red dominant)");

        // resize 128x96 后再次渲染
        const bool resize_ok =
            deferred.resize(device, 128, 96) && deferred.width() == 128 &&
            deferred.height() == 96 && deferred.gbuffer_framebuffer() != kInvalidHandle &&
            device.framebuffer_color_texture(deferred.gbuffer_framebuffer(), 2) != kInvalidHandle;
        DeferredStats st_resize;
        const bool rerender_ok = resize_ok &&
            deferred.render(device, dsc, frustum, eye, view, proj, 160, 120, cfg, &st_resize);
        std::vector<u8> out_resize(static_cast<std::size_t>(160) * 120 * 4, 0);
        const bool read_resize = rerender_ok &&
            device.read_pixels(0, 0, 160, 120, out_resize.data(),
                               static_cast<u32>(out_resize.size()));
        const u8 clear_resize[3] = {5, 5, 8};
        const f32 resize_non_clear = non_clear_ratio(out_resize, 160, 120, clear_resize);
        log(LogLevel::Info, "[verify] m9 deferred resize 128x96: ok=%d non_clear=%.3f",
            rerender_ok ? 1 : 0, resize_non_clear);
        v.check(resize_ok && rerender_ok && read_resize && resize_non_clear > 0.05f,
                "m9: deferred renderer resize rebuilds G-buffer/HDR and renders");
        deferred.shutdown(device);
        v.check(!deferred.initialized() && deferred.gbuffer_framebuffer() == kInvalidHandle &&
                    deferred.shadow_framebuffer() == kInvalidHandle &&
                    deferred.hdr_framebuffer() == kInvalidHandle,
                "m9: deferred renderer shutdown releases targets");
    }

    // ---- 5) SceneManager 多场景 ----
    {
        using namespace octa::editor;
        scene::SceneManager sm(reg);
        const bool empty_ok = sm.scene_count() == 0 && !sm.has_active();
        scene::Scene *alpha = sm.create_scene("alpha");
        scene::Scene *beta = sm.create_scene("beta");
        const bool create_ok = empty_ok && alpha && beta && sm.scene_count() == 2 &&
                               sm.active() == alpha && sm.active_name() == "alpha" &&
                               sm.create_scene("alpha") == nullptr &&
                               sm.create_scene("") == nullptr && sm.set_active("missing") == nullptr &&
                               sm.active_name() == "alpha";
        auto add_mesh = [&](scene::Scene &sc, const char *name, const vec4 &tint) {
            const scene::EntityId id = sc.create_entity(name);
            auto *mr = sc.get_mesh_renderer(id);
            mr->mesh_name = "cube";
            mr->tint = tint;
            for (const auto &sub : cube_mesh->cpu.submeshes) {
                mr->slot_overrides[sub.vslot_name] = "m9_panel";
            }
            return id;
        };
        add_mesh(*alpha, "a_cube", {0.2f, 0.85f, 0.25f, 1.0f});
        add_mesh(*beta, "b_cube", {0.9f, 0.12f, 0.1f, 1.0f});
        const auto names = sm.scene_names();
        const bool switch_ok = sm.set_active("beta") == beta && sm.active() == beta &&
                               sm.active_name() == "beta" && names.size() == 2;
        MeshMaterialPipelines mp;
        const bool pipes_ok = create_mesh_pipelines(device, mp);
        rhi::FramebufferDesc sfd{};
        sfd.width = 64;
        sfd.height = 64;
        sfd.color_format = rhi::TextureFormat::RGBA8;
        sfd.depth = true;
        sfd.samples = 1;
        const rhi::FramebufferHandle sfb = device.create_framebuffer(sfd);
        const mat4 svp = mat4::perspective(radians(55.0f), 1.0f, 0.1f, 50.0f) *
                         mat4::look_at({0.0f, 0.0f, 5.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f});
        std::vector<u8> pa(64 * 64 * 4, 0), pb(64 * 64 * 4, 0);
        bool ra = false, rb = false;
        if (pipes_ok && sfb != kInvalidHandle) {
            world::Frustum sf;
            sf.set_from_view_proj(svp);
            for (int which = 0; which < 2; ++which) {
                scene::Scene &scn = which == 0 ? *alpha : *beta;
                std::vector<scene::RenderItem> items;
                scn.build_render_list(sf, {0.0f, 0.0f, 5.0f}, items);
                device.bind_framebuffer(sfb);
                device.set_viewport(0, 0, 64, 64);
                device.clear(0.0f, 0.0f, 0.0f, 1.0f);
                render_scene_items(device, scn, items, svp, mp);
                std::vector<u8> &dst = which == 0 ? pa : pb;
                if (device.read_pixels(0, 0, 64, 64, dst.data(),
                                       static_cast<u32>(dst.size()))) {
                    if (which == 0) ra = true;
                    else rb = true;
                }
                device.bind_framebuffer(kInvalidHandle);
            }
        }
        const u8 black[3] = {0, 0, 0};
        u32 diff_px = 0;
        for (std::size_t i = 0; i < pa.size(); i += 4) {
            if (pa[i] != pb[i] || pa[i + 1] != pb[i + 1] || pa[i + 2] != pb[i + 2]) ++diff_px;
        }
        const f32 alpha_fill = non_clear_ratio(pa, 64, 64, black);
        const f32 beta_fill = non_clear_ratio(pb, 64, 64, black);
        log(LogLevel::Info, "[verify] m9 scenes render: alpha=%.3f beta=%.3f diff_px=%u",
            alpha_fill, beta_fill, diff_px);
        v.check(create_ok && switch_ok && pipes_ok && ra && rb && alpha_fill > 0.02f &&
                    beta_fill > 0.02f && diff_px > 100,
                "m9: scene manager create/switch + two scenes render distinct outputs");
        if (sfb != kInvalidHandle) device.destroy_framebuffer(sfb);
        destroy_mesh_pipelines(device, mp);

        const std::string sc_path = platform::temp_file_path("octa_m9_scene", 1, ".octascene");
        io::SceneMeta meta;
        meta.name = "AlphaScene";
        const bool save_ok = io::save_scene(sc_path, *alpha, meta);
        scene::Scene tmp(reg);
        const bool load_ok = save_ok && io::load_scene(sc_path, tmp, meta) &&
                             tmp.entity_count() == 1;
        platform::remove_file(sc_path);
        const bool active_destroy_ok = sm.destroy_scene("beta") && sm.active() == alpha &&
                                       sm.active_name() == "alpha" && sm.scene_count() == 1 &&
                                       !sm.destroy_scene("alpha") && sm.active() == alpha;
        v.check(save_ok && load_ok && active_destroy_ok,
                "m9: scene manager per-scene .octascene save/load + active destroy rules");
    }

    // ---- 6) Editor / undo / prefab / UI ----
    {
        using namespace octa::editor;
        scene::Scene esc(reg);
        const scene::EntityId cube = esc.create_entity("cube");
        esc.get_mesh_renderer(cube)->mesh_name = "cube";
        esc.get_transform(cube)->position = {0.0f, 0.0f, 0.0f};
        const scene::Scene &ec = esc;
        auto name_of = [&](scene::EntityId id) {
            const auto *n = ec.get_name(id);
            return n ? n->name : std::string();
        };

        Editor ed(esc);
        const scene::EntityId box =
            ed.create_entity("box1", scene::Transform{{1.0f, 2.0f, 3.0f}, {}, {1, 1, 1}});
        const bool create_selected = box != scene::kInvalidEntity && ed.selected() == box;
        const bool t1 = ed.translate(box, {1.0f, 0.0f, 0.0f});
        const bool r1 = ed.rename_entity(box, "box2");
        const bool r2 = ed.rename_entity(box, "box3");
        const bool pos_after_move =
            ec.get_transform(box) && ec.get_transform(box)->position.x == 2.0f;
        const bool undo1 = ed.undo();  // box3 -> box2
        const std::string n1 = name_of(box);
        const bool undo2 = ed.undo();  // box2 -> box1
        const bool undo3 = ed.undo();  // undo translate -> x=1
        const f32 x_after_undo = ec.get_transform(box) ? ec.get_transform(box)->position.x : -1.0f;
        const bool can_redo_now = ed.can_redo() && ed.undo_stack().redo_count() == 3;
        const bool redo1 = ed.redo();  // translate redo -> x=2
        const f32 x_after_redo = ec.get_transform(box) ? ec.get_transform(box)->position.x : -1.0f;
        const bool new_op = ed.translate(box, {0.0f, 1.0f, 0.0f});
        const bool redo_cleared =
            !ed.can_redo() && ec.get_transform(box) && ec.get_transform(box)->position.y == 3.0f;
        const bool del_ok = ed.destroy_entity(box) && !esc.valid(box) && esc.entity_count() == 1;
        const bool undo_del_ok = ed.undo() && esc.valid(box) && esc.entity_count() == 2 &&
                                 ec.get_transform(box)->position.y == 3.0f &&
                                 name_of(box) == "box1";
        v.check(create_selected && t1 && r1 && r2 && pos_after_move && undo1 && n1 == "box2" &&
                    undo2 && undo3 && std::fabs(x_after_undo - 1.0f) < 1e-4f && can_redo_now &&
                    redo1 && std::fabs(x_after_redo - 2.0f) < 1e-4f && new_op && redo_cleared &&
                    del_ok && undo_del_ok,
                "m9: editor operations + undo/redo/restore entity IDs + redo cleared on new op");

        // 快捷键：工具切换 / Z undo / Y redo / Delete
        InputState input;
        input.begin_frame();
        input.on_key_down('2');
        const bool sc_tool = ed.handle_shortcut(input) && ed.tool() == EditorTool::Rotate;
        input.begin_frame();
        input.on_key_down('3');
        const bool sc_tool2 = ed.handle_shortcut(input) && ed.tool() == EditorTool::Scale;
        input.begin_frame();
        input.on_key_down('1');
        const bool sc_tool3 = ed.handle_shortcut(input) && ed.tool() == EditorTool::Move;
        const u32 undo_before_z = ed.undo_stack().undo_count();
        input.begin_frame();
        input.on_key_down('Z');
        const bool sc_undo = ed.handle_shortcut(input) &&
                             ed.undo_stack().undo_count() == undo_before_z - 1;
        input.begin_frame();
        input.on_key_down('Y');
        const bool sc_redo = ed.handle_shortcut(input) &&
                             ed.undo_stack().undo_count() == undo_before_z;
        const scene::EntityId temp_ent = ed.create_entity("temp_del");
        input.begin_frame();
        input.on_key_down(0x2E);
        const bool sc_delete = ed.handle_shortcut(input) && !esc.valid(temp_ent) &&
                               !ed.has_selection();
        const bool sc_delete_undo = ed.undo() && esc.valid(temp_ent);
        v.check(sc_tool && sc_tool2 && sc_tool3 && sc_undo && sc_redo && sc_delete &&
                    sc_delete_undo,
                "m9: editor shortcut keys (tool 1/2/3, Z undo, Y redo, Delete entity)");

        // 射线拾取
        ed.clear_selection();
        const bool picked = ed.pick(Ray{{0.0f, 0.0f, 5.0f}, {0.0f, 0.0f, -1.0f}}, 20.0f) &&
                            ed.selected() == cube;
        const bool pick_miss = !ed.pick(Ray{{20.0f, 20.0f, 5.0f}, {1.0f, 0.0f, 0.0f}}, 20.0f) &&
                               !ed.has_selection();
        v.check(picked && pick_miss, "m9: editor ray pick selects entity / miss clears selection");

        // 父子层级世界矩阵 + undo 恢复
        const scene::EntityId parent =
            ed.create_entity("parent", scene::Transform{{1.0f, 0.0f, 0.0f}, {}, {1, 1, 1}});
        const scene::EntityId child =
            ed.create_entity("child", scene::Transform{{0.0f, 2.0f, 0.0f}, {}, {1, 1, 1}});
        const bool parent_set = ed.set_parent(child, parent) &&
                                esc.world().parent_of(child) == parent &&
                                esc.world().children_of(parent).size() == 1;
        const vec3 child_world = esc.world_matrix(child).transform_point({0.0f, 0.0f, 0.0f});
        const bool world_ok = std::fabs(child_world.x - 1.0f) < 1e-3f &&
                              std::fabs(child_world.y - 2.0f) < 1e-3f;
        const bool undo_parent = ed.undo() && esc.world().parent_of(child) == scene::kInvalidEntity;
        const bool re_parent = esc.set_parent(child, parent);
        v.check(parent_set && world_ok && undo_parent && re_parent,
                "m9: editor parent hierarchy world matrix + undo");
        // 子实体网格 world_bounds 随父变换传播
        esc.get_mesh_renderer(child)->mesh_name = "cube";
        const Aabb child_bounds = esc.world_bounds(child);
        const bool child_bounds_ok =
            child_bounds.valid() && std::fabs(child_bounds.hi.x - 1.5f) < 0.02f &&
            std::fabs(child_bounds.lo.x - 0.5f) < 0.02f &&
            std::fabs(child_bounds.hi.y - 2.5f) < 0.02f &&
            std::fabs(child_bounds.lo.y - 1.5f) < 0.02f;
        v.check(child_bounds_ok, "m9: child mesh world_bounds follows parent transform");
        // Scene 组件经 ECS 组件池存储/计数/名称可查
        const ecs::ComponentId tr_cid = esc.world().component_id<scene::Transform>();
        const ecs::ComponentId mr_cid = esc.world().component_id<scene::MeshRendererComponent>();
        const auto mesh_ents = esc.world().entities_with<scene::MeshRendererComponent>();
        v.check(tr_cid != ecs::kInvalidComponent && mr_cid != ecs::kInvalidComponent &&
                    std::string(esc.world().component_name(mr_cid)) == "scene.mesh_renderer" &&
                    esc.world().component_count<scene::Transform>() == esc.entity_count() &&
                    mesh_ents.size() >= 2,
                "m9: scene components stored in ECS pools with registered names/counts");
        // 快照恢复往返
        const SceneState st_before = capture_scene_state(esc);
        ed.rename_entity(child, "child_renamed");
        restore_scene_state(esc, st_before);
        const bool state_roundtrip = scene_states_equal(st_before, capture_scene_state(esc));
        v.check(state_roundtrip && name_of(child) == "child",
                "m9: scene snapshot capture/restore round-trip equal");

        // prefab 保存 / 实例化 / 坏文件拒绝
        ed.select(child);
        const std::string prefab_path = platform::temp_file_path("octa_m9_prefab", 1, ".octaprefab");
        const bool pf_save = ed.save_selection_prefab(prefab_path, "child_prefab");
        Prefab pf_loaded;
        const bool pf_load = load_prefab(prefab_path, pf_loaded) &&
                             pf_loaded.entities.size() == 1 &&
                             pf_loaded.name == "child_prefab";
        const auto spawned = ed.spawn_prefab(pf_loaded, {3.0f, 0.0f, 0.0f});
        bool spawned_ok = spawned.size() == 1 && esc.valid(spawned[0]);
        if (spawned_ok) {
            const auto *tr = ec.get_transform(spawned[0]);
            spawned_ok = tr && std::fabs(tr->position.x - 3.0f) < 1e-3f &&
                         std::fabs(tr->position.y) < 1e-3f;
        }
        std::vector<u8> pf_bytes;
        encode_prefab(pf_loaded, pf_bytes);
        pf_bytes[0] = 'X';
        Prefab bad_pf;
        const bool bad_loaded = !decode_prefab(pf_bytes, bad_pf);
        platform::remove_file(prefab_path);
        v.check(pf_save && pf_load && spawned_ok && bad_loaded,
                "m9: editor prefab save/load/spawn offset + corrupt rejected");

        // 含父子关系的 prefab 捕获与偏移实例化
        const Prefab pair = capture_prefab(esc, {parent, child}, "pair");
        const bool pair_ok = pair.valid() && pair.entities.size() == 2 &&
                             pair.entities[1].parent_index == 0 &&
                             std::fabs(pair.entities[1].position.y - 2.0f) < 1e-3f &&
                             std::fabs(pair.entities[1].position.x + 1.0f) < 1e-3f;
        std::vector<scene::EntityId> pair_ids;
        const auto inst = instantiate_prefab(esc, pair, {10.0f, 0.0f, 0.0f}, &pair_ids);
        bool inst_ok = inst.size() == 2 && pair_ids.size() == 2 &&
                       ec.world().parent_of(pair_ids[1]) == pair_ids[0];
        if (inst_ok) {
            const vec3 wp = esc.world_matrix(pair_ids[1]).transform_point({0.0f, 0.0f, 0.0f});
            inst_ok = std::fabs(wp.x - 9.0f) < 1e-3f && std::fabs(wp.y - 2.0f) < 1e-3f;
        }
        v.check(pair_ok && inst_ok,
                "m9: prefab capture with parent hierarchy + offset instantiation");

        // UI：按钮/列表点击 + 场景不被 UI 修改
        UiContext uctx;
        UiDrawList ed_draw;
        ed.set_tool(EditorTool::Move);
        const UiRect rot_r = editor_tool_button_rect(2, 640.0f);
        uctx.mouse_x = rot_r.x + rot_r.w * 0.5f;
        uctx.mouse_y = rot_r.y + rot_r.h * 0.5f;
        uctx.mouse_pressed = true;
        ed_draw.clear();
        ed.build_ui(uctx, ed_draw, 640.0f, 400.0f);
        const bool tool_click_ok = ed.tool() == EditorTool::Rotate;
        const UiRect row1 = editor_entity_row_rect(1, 640.0f);
        uctx.mouse_x = row1.x + row1.w * 0.5f;
        uctx.mouse_y = row1.y + row1.h * 0.5f;
        uctx.mouse_pressed = true;
        ed_draw.clear();
        ed.build_ui(uctx, ed_draw, 640.0f, 400.0f);
        const auto ent_ids = esc.entities();
        const bool row_click_ok = ent_ids.size() > 1 && ed.selected() == ent_ids[1];
        uctx.mouse_pressed = false;
        uctx.mouse_x = 0.0f;
        uctx.mouse_y = 0.0f;
        const SceneState before_ui = capture_scene_state(esc);
        ed_draw.clear();
        ed.build_ui(uctx, ed_draw, 640.0f, 400.0f);
        const bool ui_no_mutation = scene_states_equal(before_ui, capture_scene_state(esc));
        const bool ui_draw_ok = ed_draw.quad_count > 30 && ed_draw.glyph_count > 20;
        const UiRect undo_r = editor_undo_button_rect(640.0f);
        const u32 undo_n = ed.undo_stack().undo_count();
        uctx.mouse_x = undo_r.x + undo_r.w * 0.5f;
        uctx.mouse_y = undo_r.y + undo_r.h * 0.5f;
        uctx.mouse_pressed = true;
        ed_draw.clear();
        ed.build_ui(uctx, ed_draw, 640.0f, 400.0f);
        const bool undo_click_ok = undo_n > 0 && ed.undo_stack().undo_count() == undo_n - 1;
        v.check(tool_click_ok && row_click_ok && ui_no_mutation && ui_draw_ok && undo_click_ok,
                "m9: editor UI clicks switch tool/select row/undo button, draw list populated, scene unmodified");

        // UI 渲染器：离屏面板 + 位图文字
        UiRenderer ui_renderer;
        const bool ui_init = ui_renderer.init(device);
        u32 atlas_lit = 0;
        for (std::size_t i = 0; i < ui_renderer.atlas_pixels().size(); i += 4) {
            if (ui_renderer.atlas_pixels()[i] == 255) ++atlas_lit;
        }
        const bool ctx_ok = ui_init && ui_renderer.atlas_texture() != kInvalidHandle &&
                            atlas_lit > 500;
        rhi::FramebufferDesc ufd{};
        ufd.width = 320;
        ufd.height = 240;
        ufd.color_format = rhi::TextureFormat::RGBA8;
        ufd.depth = false;
        ufd.samples = 1;
        const rhi::FramebufferHandle ui_fbo = device.create_framebuffer(ufd);
        UiDrawList ui_draw;
        ui_draw.panel({20.0f, 20.0f, 200.0f, 100.0f}, {0.8f, 0.2f, 0.1f, 1.0f},
                      {1.0f, 1.0f, 1.0f, 1.0f});
        ui_draw.text(30.0f, 40.0f, "M9 UI 123", {1.0f, 1.0f, 1.0f, 1.0f}, 2.0f);
        bool ui_render_ok = ctx_ok && ui_fbo != kInvalidHandle;
        std::vector<u8> ui_px(320 * 240 * 4, 0);
        if (ui_render_ok) {
            device.bind_framebuffer(ui_fbo);
            device.set_viewport(0, 0, 320, 240);
            device.clear(0.0f, 0.0f, 0.0f, 1.0f);
            ui_render_ok = ui_renderer.render(device, ui_draw, 320, 240);
            ui_render_ok = ui_render_ok &&
                device.read_pixels(0, 0, 320, 240, ui_px.data(), static_cast<u32>(ui_px.size()));
            device.bind_framebuffer(kInvalidHandle);
        }
        auto pixel_at_top = [&](u32 tx, u32 ty, u8 out[4]) {
            const u32 y = 240 - 1 - ty;
            std::memcpy(out, &ui_px[(static_cast<std::size_t>(y) * 320 + tx) * 4], 4);
        };
        u8 panel_px[4] = {};
        pixel_at_top(150, 100, panel_px);
        u32 bright_text = 0;
        for (u32 ty = 38; ty < 58; ++ty) {
            for (u32 tx = 28; tx < 200; ++tx) {
                u8 p[4];
                pixel_at_top(tx, ty, p);
                if (p[0] > 200 && p[1] > 200 && p[2] > 200) ++bright_text;
            }
        }
        log(LogLevel::Info, "[verify] m9 ui overlay: panel=(%u,%u,%u) text_pixels=%u", panel_px[0],
            panel_px[1], panel_px[2], bright_text);
        v.check(ui_render_ok && std::abs(static_cast<int>(panel_px[0]) - 204) <= 4 &&
                    std::abs(static_cast<int>(panel_px[1]) - 51) <= 4 &&
                    std::abs(static_cast<int>(panel_px[2]) - 26) <= 4 && bright_text > 50,
                "m9: UI overlay renders panel + bitmap text pixels");

        // 编辑器 UI 叠加渲染
        if (ctx_ok && ui_fbo != kInvalidHandle) {
            device.bind_framebuffer(ui_fbo);
            device.set_viewport(0, 0, 320, 240);
            device.clear(0.0f, 0.0f, 0.0f, 1.0f);
            UiDrawList small;
            UiContext no_click;
            ed.build_ui(no_click, small, 320.0f, 240.0f);
            const bool r = ui_renderer.render(device, small, 320, 240);
            std::vector<u8> epx(320 * 240 * 4, 0);
            const bool rr = r && device.read_pixels(0, 0, 320, 240, epx.data(),
                                                    static_cast<u32>(epx.size()));
            device.bind_framebuffer(kInvalidHandle);
            const u8 black[3] = {0, 0, 0};
            v.check(rr && non_clear_ratio(epx, 320, 240, black) > 0.1f,
                    "m9: editor build_ui rendered through UiRenderer overlay");
        } else {
            v.check(false, "m9: editor build_ui rendered through UiRenderer overlay");
        }
        if (ui_fbo != kInvalidHandle) device.destroy_framebuffer(ui_fbo);
        ui_renderer.shutdown(device);
        v.check(!ui_renderer.initialized(), "m9: UI renderer shutdown releases resources");
    }

    // ---- 8) 实例组渲染闭环：build_instance_batches + forward/deferred instanced ----
    {
        scene::Scene scene(reg);
        const scene::EntityId gid = scene.create_entity("inst");
        auto *grp = scene.get_instance_group(gid);
        grp->mesh_name = "cube";
        grp->transforms.push_back(mat4::translate({-1.5f, 0.0f, 0.0f}));
        grp->transforms.push_back(mat4::translate({1.5f, 0.0f, 0.0f}));
        auto *mr = scene.get_mesh_renderer(gid);
        for (const auto &sub : cube_mesh->cpu.submeshes) {
            mr->slot_overrides[sub.vslot_name] = "m9_panel";
        }
        // 空实例组实体：构建批时被跳过
        const scene::EntityId eid = scene.create_entity("empty_inst");
        scene.get_instance_group(eid)->mesh_name = "cube";

        std::vector<scene::InstanceBatch> batches;
        const bool built = scene.build_instance_batches(batches);
        bool batch_ok = built && batches.size() == cube_mesh->cpu.submeshes.size();
        for (const auto &b : batches) {
            batch_ok = batch_ok && b.instances.size() == 2 && b.pipeline_kind == "solid" &&
                       b.material_name == "m9_panel" && b.entity == gid;
        }
        v.check(batch_ok,
                "m13: build_instance_batches segments by submesh, copies transforms, skips empty");

        const mat4 proj = mat4::perspective(radians(55.0f), 1.0f, 0.1f, 50.0f);
        const mat4 view = mat4::look_at({0.0f, 0.0f, 5.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f});
        const mat4 vp = proj * view;

        MeshMaterialPipelines mp;
        const bool pipes_ok = create_mesh_pipelines(device, mp);
        rhi::FramebufferDesc fd{};
        fd.width = 64;
        fd.height = 64;
        fd.color_format = rhi::TextureFormat::RGBA8;
        fd.depth = true;
        const rhi::FramebufferHandle fbo = device.create_framebuffer(fd);
        bool fwd_read = false;
        u32 fwd_batches = 0, fwd_instances = 0;
        std::vector<u8> fpx(64 * 64 * 4, 0);
        if (pipes_ok && fbo != kInvalidHandle) {
            device.bind_framebuffer(fbo);
            device.set_viewport(0, 0, 64, 64);
            device.clear(0.0f, 0.0f, 0.0f, 1.0f);
            InstanceBatchStats st;
            const bool okr =
                render_instance_batches(device, scene, batches, vp, mp, &st);
            fwd_batches = st.batches;
            fwd_instances = st.instances;
            fwd_read = okr && device.read_pixels(0, 0, 64, 64, fpx.data(),
                                                 static_cast<u32>(fpx.size()));
            device.bind_framebuffer(kInvalidHandle);
        }
        // 左右半屏分别覆盖（两个实例分列两侧）
        const u8 black[3] = {0, 0, 0};
        u32 left_px = 0, right_px = 0;
        for (u32 y = 0; y < 64; ++y) {
            for (u32 x = 0; x < 64; ++x) {
                const u8 *p = &fpx[(y * 64 + x) * 4];
                const bool lit = p[0] != black[0] || p[1] != black[1] || p[2] != black[2];
                if (lit) (x < 32 ? left_px : right_px) += 1;
            }
        }
        log(LogLevel::Info,
            "[verify] m13 instanced forward: batches=%u instances=%u left=%u right=%u",
            fwd_batches, fwd_instances, left_px, right_px);
        v.check(fwd_read && fwd_batches == batches.size() &&
                    fwd_instances == fwd_batches * 2 && left_px > 20 && right_px > 20,
                "m13: forward render_instance_batches draws both instances");

        // deferred G-buffer 实例覆盖
        DeferredRenderer dr;
        const bool dinit = dr.init(device, 64, 64, 64);
        bool gbuf_read = false;
        std::vector<u8> gpx(64 * 64 * 4, 0);
        if (dinit) {
            world::Frustum fr;
            fr.set_from_view_proj(vp);
            DeferredConfig dcfg;
            dcfg.shadows = false;
            DeferredStats dst;
            const bool okg = dr.render_gbuffer(device, scene, fr, {0.0f, 0.0f, 5.0f}, view, proj,
                                               dcfg, &dst, &batches);
            device.bind_framebuffer(dr.gbuffer_framebuffer());
            gbuf_read = okg && device.read_pixels(0, 0, 64, 64, gpx.data(),
                                                  static_cast<u32>(gpx.size()));
            device.bind_framebuffer(kInvalidHandle);
            dr.shutdown(device);
        } else {
            dr.shutdown(device);
        }
        // clear 色 (0.05,0.08,0.11) -> (13,20,28)，与实例 albedo（≈217）区分
        u32 gleft = 0, gright = 0;
        for (u32 y = 0; y < 64; ++y) {
            for (u32 x = 0; x < 64; ++x) {
                const u8 *p = &gpx[(y * 64 + x) * 4];
                const bool lit = std::abs(static_cast<int>(p[0]) - 13) > 10 ||
                                 std::abs(static_cast<int>(p[1]) - 20) > 10 ||
                                 std::abs(static_cast<int>(p[2]) - 28) > 10;
                if (lit) (x < 32 ? gleft : gright) += 1;
            }
        }
        log(LogLevel::Info, "[verify] m13 instanced gbuffer: left=%u right=%u", gleft, gright);
        v.check(gbuf_read && gleft > 20 && gright > 20,
                "m13: deferred render_gbuffer draws instanced batches");

        // 剔除去 + 逐实例属性 + 分块 + 实例法线贴图
        {
            scene::Scene cull_scene(reg);
            const scene::EntityId cid = cull_scene.create_entity("inst_cull");
            auto *cgrp = cull_scene.get_instance_group(cid);
            cgrp->mesh_name = "cube";
            cgrp->transforms = {mat4::translate({-1.5f, 0.0f, 0.0f}),
                                mat4::translate({1.5f, 0.0f, 0.0f})};
            cgrp->tints = {{1.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f, 1.0f}};
            cgrp->emissives = {1.0f, 2.0f};
            auto *cmr = cull_scene.get_mesh_renderer(cid);
            for (const auto &sub : cube_mesh->cpu.submeshes) {
                cmr->slot_overrides[sub.vslot_name] = "m9_panel";
            }

            // 逐实例属性
            std::vector<scene::InstanceBatch> ib;
            bool attr_ok = cull_scene.build_instance_batches(ib) &&
                           ib.size() == cube_mesh->cpu.submeshes.size();
            for (const auto &b : ib) {
                attr_ok = attr_ok && b.instances.size() == 2 &&
                          b.instances[0].tint.x == 1.0f && b.instances[0].tint.y == 0.0f &&
                          b.instances[0].emissive == 1.0f && b.instances[1].tint.y == 1.0f &&
                          b.instances[1].emissive == 2.0f;
            }
            v.check(attr_ok, "m13: build_instance_batches carries per-instance tint/emissive");

            // 视锥剔除（相机背向实例）
            world::Frustum away;
            away.set_from_view_proj(
                mat4::perspective(radians(55.0f), 1.0f, 0.1f, 50.0f) *
                mat4::look_at({0.0f, 0.0f, 5.0f}, {0.0f, 0.0f, 20.0f}, {0.0f, 1.0f, 0.0f}));
            scene::InstanceBatchCull cull;
            cull.frustum = &away;
            std::vector<scene::InstanceBatch> cb;
            const bool frustum_ok = !cull_scene.build_instance_batches(cb, &cull) && cb.empty();

            // 距离剔除
            cull.frustum = nullptr;
            cull.eye = {0.0f, 0.0f, 5.0f};
            cull.max_distance = 4.0f;
            const bool dist_none = !cull_scene.build_instance_batches(cb, &cull) && cb.empty();
            cull.max_distance = 6.0f;
            const bool dist_keep = cull_scene.build_instance_batches(cb, &cull) &&
                                   cb.size() == ib.size() && cb[0].instances.size() == 2;
            v.check(frustum_ok && dist_none && dist_keep,
                    "m13: build_instance_batches culls by frustum and max distance");

            // 逐实例 tint GPU 生效：左红右绿
            bool tint_read = false;
            std::vector<u8> tpx(64 * 64 * 4, 0);
            if (pipes_ok && fbo != kInvalidHandle) {
                device.bind_framebuffer(fbo);
                device.set_viewport(0, 0, 64, 64);
                device.clear(0.0f, 0.0f, 0.0f, 1.0f);
                render_instance_batches(device, cull_scene, ib, vp, mp);
                tint_read = device.read_pixels(0, 0, 64, 64, tpx.data(),
                                               static_cast<u32>(tpx.size()));
                device.bind_framebuffer(kInvalidHandle);
            }
            u32 red_dom = 0, green_dom = 0;
            for (u32 y = 0; y < 64; ++y) {
                for (u32 x = 0; x < 64; ++x) {
                    const u8 *p = &tpx[(y * 64 + x) * 4];
                    if (p[0] > 20 && p[0] > p[1] + 20 && p[0] > p[2] + 20) red_dom += 1;
                    if (p[1] > 20 && p[1] > p[0] + 20 && p[1] > p[2] + 20) green_dom += 1;
                }
            }
            log(LogLevel::Info, "[verify] m13 per-instance tint: red_px=%u green_px=%u", red_dom,
                green_dom);
            v.check(tint_read && red_dom > 20 && green_dom > 20,
                    "m13: per-instance tint applied in instanced draw");

            // 分块：5000 实例 → 2 batch × 2 chunk
            scene::Scene big(reg);
            const scene::EntityId bid = big.create_entity("big");
            auto *bgrp = big.get_instance_group(bid);
            bgrp->mesh_name = "cube";
            bgrp->transforms.resize(5000);
            for (u32 i = 0; i < 5000; ++i) {
                bgrp->transforms[i] = mat4::translate(
                    {static_cast<f32>(static_cast<int>(i) % 100 - 50) * 0.06f,
                     static_cast<f32>(static_cast<int>(i) / 100 - 25) * 0.06f, 0.0f});
            }
            auto *bmr = big.get_mesh_renderer(bid);
            for (const auto &sub : cube_mesh->cpu.submeshes) {
                bmr->slot_overrides[sub.vslot_name] = "m9_panel";
            }
            std::vector<scene::InstanceBatch> bb;
            const bool big_built = big.build_instance_batches(bb) && bb.size() == 2 &&
                                   bb[0].instances.size() == 5000;
            InstanceBatchStats bst;
            bool big_read = false;
            if (pipes_ok && fbo != kInvalidHandle) {
                device.bind_framebuffer(fbo);
                device.set_viewport(0, 0, 64, 64);
                device.clear(0.0f, 0.0f, 0.0f, 1.0f);
                const bool rok = render_instance_batches(device, big, bb, vp, mp, &bst);
                big_read = rok && bst.batches == 2 && bst.instances == 10000 &&
                           bst.draw_calls == 4;
                device.bind_framebuffer(kInvalidHandle);
            }
            log(LogLevel::Info, "[verify] m13 instanced chunked: batches=%u instances=%u draws=%u",
                bst.batches, bst.instances, bst.draw_calls);
            v.check(big_built && big_read,
                    "m13: >4096 instances chunk into multiple instanced draws");

            // deferred 实例法线贴图
            scene::Scene nmap_scene(reg);
            const scene::EntityId nid = nmap_scene.create_entity("inst_nmap");
            auto *ngrp = nmap_scene.get_instance_group(nid);
            ngrp->mesh_name = "cube";
            ngrp->transforms = {mat4::translate({0.0f, 0.0f, 0.0f})};
            auto *nmr = nmap_scene.get_mesh_renderer(nid);
            for (const auto &sub : cube_mesh->cpu.submeshes) {
                nmr->slot_overrides[sub.vslot_name] = "m9_nmap";
            }
            std::vector<scene::InstanceBatch> nb;
            const bool nmap_built = nmap_scene.build_instance_batches(nb) && !nb.empty();
            DeferredRenderer dr2;
            bool nmap_ok = false;
            if (nmap_built && dr2.init(device, 64, 64, 64)) {
                world::Frustum fr2;
                fr2.set_from_view_proj(vp);
                DeferredConfig dc2;
                dc2.shadows = false;
                DeferredStats ds2;
                const bool rok = dr2.render_gbuffer(device, nmap_scene, fr2, {0.0f, 0.0f, 5.0f},
                                                    view, proj, dc2, &ds2, &nb);
                nmap_ok = rok && ds2.normal_mapped >= 1;
            }
            dr2.shutdown(device);
            v.check(nmap_ok, "m13: deferred instanced G-buffer with normal map");
        }

        if (fbo != kInvalidHandle) device.destroy_framebuffer(fbo);
        destroy_mesh_pipelines(device, mp);
    }

    // ---- 7) Engine 命令：图形未初始化时 scene/entity/editor/prefab 被明确拒绝 ----
    {
        app::Engine engine;
        app::EngineDesc edesc;
        edesc.no_script = true;
        edesc.assets_dir = assets_dir;
        const bool einit = engine.init(edesc);
        std::string out;
        const bool scene_cmd_fail = !engine.exec_command("scene.create x", out);
        const bool ent_cmd_fail = !engine.exec_command("entity.create box", out) &&
                                  out.find("not ready") != std::string::npos;
        const bool undo_cmd_fail = !engine.exec_command("editor.undo", out);
        const bool prefab_cmd_fail = !engine.exec_command("prefab.save x.octaprefab", out);
        const bool help_ok = engine.exec_command("help", out) &&
                             out.find("scene.create") != std::string::npos &&
                             out.find("entity.create") != std::string::npos &&
                             out.find("prefab.save") != std::string::npos;
        log(LogLevel::Info,
            "[verify] m9 engine headless commands: init=%d scene_fail=%d entity_fail=%d undo_fail=%d prefab_fail=%d help=%d",
            einit ? 1 : 0, scene_cmd_fail ? 1 : 0, ent_cmd_fail ? 1 : 0, undo_cmd_fail ? 1 : 0,
            prefab_cmd_fail ? 1 : 0, help_ok ? 1 : 0);
        v.check(einit && scene_cmd_fail && ent_cmd_fail && undo_cmd_fail && prefab_cmd_fail &&
                    help_ok,
                "m9: engine scene/entity/editor/prefab white-list commands + headless rejection");
        f32 defer_default = -1.0f, shadows_default = -1.0f;
        std::string ver_str;
        const bool cvars_ok = engine.config().get_float("render.deferred", defer_default) &&
                              engine.config().get_float("render.shadows", shadows_default) &&
                              defer_default == 0.0f && shadows_default == 1.0f &&
                              engine.config().get_string("engine.version", ver_str) &&
                              ver_str == "M9";
        v.check(cvars_ok, "m9: engine registers render.deferred/render.shadows cvars + version M9");
        engine.shutdown();
    }

    if (quad_vbo != kInvalidHandle) device.destroy_buffer(quad_vbo);
    if (sample_pipe != kInvalidHandle) device.destroy_pipeline(sample_pipe);
    reg.clear();
    if (!normal_disk.empty()) platform::remove_file(normal_disk);
}

// 独立进程内验证 Engine C++ 图形 + 场景/实体/编辑器/预制体命令成功路径
// （避开单进程双 WGL 上下文释放驱动崩溃；由 --verify 父进程拉起）
bool run_verify_engine(const std::string &assets_root)
{
    struct EngineCheck {
        u32 passed = 0;
        u32 failed = 0;
        bool check(bool cond, const char *name)
        {
            if (cond) {
                ++passed;
                log(LogLevel::Info, "[engine-check] PASS %s", name);
            } else {
                ++failed;
                log(LogLevel::Error, "[engine-check] FAIL %s", name);
            }
            return cond;
        }
    } c;

    const std::string tmp_base = platform::temp_file_path("octa_engine_check", 1, "");
    const std::string cfg_path = tmp_base + ".cfg";
    const std::string scene_path = tmp_base + ".octascene";
    const std::string prefab_path = tmp_base + ".octaprefab";
    auto cleanup = [&]() {
        platform::remove_file(cfg_path);
        platform::remove_file(scene_path);
        platform::remove_file(prefab_path);
    };
    auto cmd_path = [](const std::string &p) {
        std::string s = p;
        std::replace(s.begin(), s.end(), '\\', '/');
        return s;
    };

    app::Engine engine;
    app::EngineDesc desc;
    desc.no_script = true;
    desc.assets_dir = assets_root;
    bool ok = c.check(engine.init(desc) && !engine.script_loaded(),
                      "engine C++ init without qot/bridge");
    const script::SceneConfig cfg = engine.read_scene_config();
    ok = c.check(engine.init_graphics(cfg), "engine graphics init (window + RHI + legacy scene)") && ok;

    const resource::MeshResource *cube = engine.resources().get_or_load_mesh("cube", "models/cube.obj");
    resource::VSlot front;
    front.name = "mat_front";
    front.texture = "textures/checker.png";
    front.pipeline = "textured";
    front.emissive = 1.2f;
    resource::VSlot body;
    body.name = "mat_body";
    body.pipeline = "solid";
    body.tint = {0.2f, 0.9f, 0.4f, 1.0f};
    const resource::MaterialResource *mfront =
        engine.resources().get_or_load_material("mat_front", front);
    engine.resources().get_or_load_material("mat_body", body);
    ok = c.check(cube && mfront, "resources: cube.obj + checker.png + VSlot materials") && ok;

    // ---- 多场景 + 编辑命令成功路径 + 按场景保留 Editor/undo ----
    std::string out;
    ok = c.check(engine.exec_command("scene.list", out) && out == "main",
                 "command scene.list initial main") && ok;
    ok = c.check(engine.exec_command("scene.create alt", out) && out == "alt" &&
                     engine.scene_manager().find_scene("alt") != nullptr &&
                     engine.scene_file_loaded(),
                 "command scene.create switches active + scene-items mode") && ok;
    ok = c.check(engine.exec_command("entity.create hero", out), "command entity.create") && ok;
    const scene::EntityId hero = static_cast<scene::EntityId>(std::strtoul(out.c_str(), nullptr, 10));
    ok = c.check(hero != scene::kInvalidEntity && engine.scene().valid(hero) &&
                     engine.editor().selected() == hero,
                 "entity.create returns valid id and selects it") && ok;
    ok = c.check(engine.exec_command(("entity.move " + std::to_string(hero) + " 1 2 3").c_str(), out) &&
                     engine.scene().get_transform(hero) &&
                     std::fabs(engine.scene().get_transform(hero)->position.x - 1.0f) < 1e-4f &&
                     std::fabs(engine.scene().get_transform(hero)->position.y - 2.0f) < 1e-4f &&
                     std::fabs(engine.scene().get_transform(hero)->position.z - 3.0f) < 1e-4f,
                 "command entity.move updates transform") && ok;
    ok = c.check(engine.exec_command("editor.undo", out) &&
                     std::fabs(engine.scene().get_transform(hero)->position.x) < 1e-4f,
                 "command editor.undo restores transform") && ok;
    ok = c.check(engine.exec_command("editor.redo", out) &&
                     std::fabs(engine.scene().get_transform(hero)->position.x - 1.0f) < 1e-4f &&
                     engine.scene().get_transform(hero)->position.y > 1.5f &&
                     engine.scene().get_transform(hero)->position.z > 2.5f,
                 "command editor.redo reapplies transform") && ok;

    // 配置实体可渲染（网格 + 材质覆盖 + 激活相机）并保存为 prefab
    auto *mr = engine.scene().get_mesh_renderer(hero);
    mr->mesh_name = "cube";
    mr->slot_overrides[cube->cpu.submeshes[0].vslot_name] = "mat_front";
    if (cube->cpu.submeshes.size() > 1) {
        mr->slot_overrides[cube->cpu.submeshes[1].vslot_name] = "mat_front";
    }
    auto *cam = engine.scene().get_camera(hero);
    cam->active = true;
    cam->fov_deg = cfg.camera_fov_deg;
    // 相机位于实体自身位置，场景相机 eye=实体位置、target=脚本目标（默认原点）
    ok = c.check(!engine.exec_command("entity.select 999999", out) && out == "invalid entity id",
                 "entity.select rejects invalid id") && ok;
    const editor::Prefab prefab = editor::capture_prefab(engine.scene(), {hero}, "hero_prefab");
    ok = c.check(prefab.valid() && prefab.entities.size() == 1, "prefab capture selection") && ok;
    ok = c.check(engine.exec_command(("prefab.save " + cmd_path(prefab_path)).c_str(), out) &&
                     std::ifstream(prefab_path).good(),
                 "command prefab.save writes prefab file") && ok;

    // 切到 main：main 尚未编辑仍保持 legacy 演示链；再切回 alt 应保留 alt 的 Editor 撤销历史
    ok = c.check(engine.exec_command("scene.switch main", out) && !engine.scene_file_loaded() &&
                     engine.editor().selected() == scene::kInvalidEntity &&
                     !engine.editor().can_undo(),
                 "scene.switch main restores main legacy mode + fresh editor") && ok;
    ok = c.check(engine.exec_command("scene.switch alt", out) && engine.scene_file_loaded() &&
                     engine.editor().selected() == hero && engine.editor().can_undo() &&
                     engine.editor().undo_stack().redo_count() == 0,
                 "scene.switch alt preserves per-scene editor undo/selection") && ok;
    ok = c.check(engine.exec_command("editor.undo", out) &&
                     std::fabs(engine.scene().get_transform(hero)->position.x) < 1e-4f &&
                     engine.editor().can_redo(),
                 "per-scene undo works after switching back") && ok;
    ok = c.check(engine.exec_command("editor.redo", out) &&
                     std::fabs(engine.scene().get_transform(hero)->position.x - 1.0f) < 1e-4f &&
                     engine.scene().get_transform(hero)->position.y > 1.5f &&
                     engine.scene().get_transform(hero)->position.z > 2.5f,
                 "per-scene redo works after switching back") && ok;

    // 快照 undo/redo 会恢复操作前快照：在 undo/redo 验证后重新挂网格/材质用于渲染
    mr = engine.scene().get_mesh_renderer(hero);
    if (mr) {
        mr->mesh_name = "cube";
        mr->slot_overrides[cube->cpu.submeshes[0].vslot_name] = "mat_front";
        if (cube->cpu.submeshes.size() > 1) {
            mr->slot_overrides[cube->cpu.submeshes[1].vslot_name] = "mat_front";
        }
    }

    // 独立相机实体（eye = 实体位置，target = cfg.camera_target）：避免相机与网格同点
    const scene::EntityId alt_cam = engine.scene().create_entity("alt_cam");
    auto *alt_cam_tr = engine.scene().get_transform(alt_cam);
    alt_cam_tr->position = {3.0f, 2.0f, 4.0f};
    auto *alt_cam_comp = engine.scene().get_camera(alt_cam);
    alt_cam_comp->active = true;
    alt_cam_comp->fov_deg = cfg.camera_fov_deg;
    ok = c.check(alt_cam != scene::kInvalidEntity, "scene: alt camera entity created") && ok;

    // 渲染 alt 场景（scene-items 路径）并回读非清屏像素
    bool render_ok = true;
    for (int i = 0; i < 2; ++i) {
        engine.window().pump_events();
        render_ok = render_ok &&
            engine.run_frame(0.1f * static_cast<f32>(i), nullptr,
                             engine.window().width(), engine.window().height());
        engine.window().swap_buffers();
    }
    std::vector<u8> px(static_cast<std::size_t>(engine.window().width()) * engine.window().height() * 4, 0);
    const bool read_ok = engine.device().read_pixels(0, 0, engine.window().width(),
                                                     engine.window().height(), px.data(),
                                                     static_cast<u32>(px.size()));
    const u8 clear_rgb[3] = {float_to_byte(cfg.clear_color[0]),
                             float_to_byte(cfg.clear_color[1]),
                             float_to_byte(cfg.clear_color[2])};
    const f32 ratio = read_ok ? non_clear_ratio(px, engine.window().width(),
                                                engine.window().height(), clear_rgb)
                              : 0.0f;
    log(LogLevel::Info, "[engine-check] metrics: scene_items_non_clear=%.3f gpu_ms=%.3f", ratio,
        engine.last_gpu_frame_ms());
    ok = c.check(render_ok && read_ok && ratio > 0.02f,
                 "run_frame renders alt scene via scene items path (readback non-clear)") && ok;

    // 延迟路径（render.deferred=1）经 Engine 运行
    ok = c.check(engine.config().set_double("render.deferred", 1.0), "cvar render.deferred=1") && ok;
    engine.window().pump_events();
    const bool deferred_ok = engine.run_frame(0.2f, nullptr, engine.window().width(),
                                              engine.window().height());
    engine.window().swap_buffers();
    const render::DeferredStats &dst = engine.last_deferred_stats();
    log(LogLevel::Info, "[engine-check] deferred: ok=%d geom=%u attachments=%u lights=%u gpu_ms=%.3f",
        deferred_ok ? 1 : 0, static_cast<unsigned>(dst.geometry_draws),
        static_cast<unsigned>(dst.gbuffer_attachments), static_cast<unsigned>(dst.lights),
        engine.last_gpu_frame_ms());
    ok = c.check(deferred_ok && dst.gbuffer_attachments == 3 && dst.geometry_draws > 0,
                 "Engine deferred path renders alt scene through G-buffer") && ok;
    engine.config().set_double("render.deferred", 0.0);

    // 切回 main（未编辑）：legacy M5 链仍可渲染
    ok = c.check(engine.exec_command("scene.switch main", out) && !engine.scene_file_loaded(),
                 "scene.switch main back to legacy chain") && ok;
    engine.window().pump_events();
    const bool legacy_ok = engine.run_frame(0.0f, nullptr, engine.window().width(),
                                            engine.window().height());
    engine.window().swap_buffers();
    ok = c.check(legacy_ok, "run_frame renders legacy M5 chain on unedited main") && ok;

    // scene.save / scene.load 命令 + scene.destroy
    ok = c.check(engine.exec_command("scene.switch alt", out) &&
                     engine.exec_command(("scene.save " + cmd_path(scene_path)).c_str(), out) &&
                     !out.empty(),
                 "command scene.save writes active scene") && ok;
    ok = c.check(engine.exec_command("scene.create tmp", out) &&
                     engine.exec_command(("scene.load " + cmd_path(scene_path)).c_str(), out) &&
                     engine.scene().entity_count() == 2 && engine.scene_file_loaded(),
                 "command scene.create + scene.load restores saved entity count") && ok;
    ok = c.check(engine.exec_command("scene.destroy tmp", out) &&
                     engine.scene_manager().find_scene("tmp") == nullptr &&
                     engine.scene_manager().scene_count() == 2,
                 "command scene.destroy removes scene and rebinds editor") && ok;

    // prefab.spawn 命令（经 active 场景）
    ok = c.check(engine.exec_command("scene.switch alt", out), "scene.switch alt for prefab.spawn") && ok;
    const u32 before_spawn = engine.scene().entity_count();
    const bool spawn_ok = engine.exec_command(
        ("prefab.spawn " + cmd_path(prefab_path) + " 5 0 0").c_str(), out);
    const bool spawned = spawn_ok && engine.scene().entity_count() == before_spawn + 1 &&
                         out == "1";
    if (spawned) {
        // 最后一个实体为派生实体，位置 = prefab 根相对偏移 + (5,0,0) = (5,0,0)
        const auto ids = engine.scene().entities();
        const auto *st = engine.scene().get_transform(ids.back());
        log(LogLevel::Info, "[engine-check] prefab.spawn: count=%u spawned='%s' pos=(%.2f,%.2f,%.2f)",
            static_cast<unsigned>(engine.scene().entity_count()), out.c_str(),
            st ? st->position.x : 0.0f, st ? st->position.y : 0.0f,
            st ? st->position.z : 0.0f);
    }
    ok = c.check(spawned, "command prefab.spawn instantiates prefab entity") && ok;

    // config.write + 读回
    const std::string cfg_cmd_path = cmd_path(cfg_path);
    ok = c.check(engine.exec_command(("config.write " + cfg_cmd_path).c_str(), out) &&
                     std::ifstream(cfg_path).good(),
                 "command config.write writes cfg file") && ok;
    ok = c.check(engine.load_cfg(cfg_path), "config.reload/exec_cfg reads written cfg") && ok;

    // ---- cube 世界 + PVS + 光照图集 + 渐进遮挡 + 延迟 cube 绑定主链 ----
    {
        world::CubeWorld cw(4);
        for (i32 x = 1; x <= 6; ++x)
            for (i32 z = 1; z <= 6; ++z) cw.set_cube(x, 1, z, world::CubeKind::Solid, 1);
        for (i32 y = 0; y < 12; ++y)
            for (i32 z = 0; z < 12; ++z) cw.set_cube(4, y, z, world::CubeKind::Solid, 1);
        world::BakeLight sun;
        sun.dir = {0.4f, -0.9f, 0.2f};
        sun.intensity = 1.2f;
        const bool set_ok = engine.set_cube_world(cw, {sun});
        ok = c.check(set_ok && engine.has_cube_world() &&
                         engine.cube_pvs().valid() && engine.visibility().initialized(),
                     "engine C++ cube world + PVS + visibility scheduler") && ok;
        ok = c.check(engine.config().set_float("render.cube_bounce_passes", 1) &&
                         engine.bake_world_lightmaps() &&
                         engine.cube_lightmaps().valid() &&
                         engine.cube_lightmaps().stats.bounce_passes == 1,
                     "engine bake_world_lightmaps with bounce passes") && ok;
        ok = c.check(engine.exec_command("world.pvs", out) && out == "pvs recomputed",
                     "command world.pvs") && ok;
        ok = c.check(engine.exec_command("world.bake", out) && out == "world lightmaps baked",
                     "command world.bake") && ok;
        ok = c.check(engine.exec_command("world.dirty 0 0 0 3 12 12", out) &&
                         out == "dirty lightmaps rebuilt",
                     "command world.dirty incremental rebake") && ok;
        engine.config().set_float("camera.eye.x", 12.0);
        engine.config().set_float("camera.eye.y", 9.0);
        engine.config().set_float("camera.eye.z", 14.0);
        engine.config().set_float("camera.target.x", 5.0);
        engine.config().set_float("camera.target.y", 2.0);
        engine.config().set_float("camera.target.z", 5.0);
        const bool frame_ok = engine.run_frame(0.0f, nullptr, 256, 256);
        std::vector<u8> px(static_cast<std::size_t>(256) * 256 * 4, 0);
        const bool read_ok = engine.device().read_pixels(0, 0, 256, 256, px.data(),
                                                         static_cast<u32>(px.size()));
        u32 non_black = 0;
        for (std::size_t i = 0; i < px.size(); i += 4) {
            if (px[i] > 8 || px[i + 1] > 8 || px[i + 2] > 8) ++non_black;
        }
        log(LogLevel::Info, "[engine-check] cube frame: ok=%d draws=%u pvs_culled=%u non_black=%u",
            frame_ok ? 1 : 0, engine.last_cube_stats().draw_calls,
            engine.last_cube_stats().culled_by_pvs, non_black);
        ok = c.check(frame_ok && read_ok && non_black > 200 &&
                         engine.last_cube_stats().draw_calls > 0,
                     "engine cube world forward render (PVS + lightmap + visibility)") && ok;
        ok = c.check(engine.config().set_float("render.deferred", 1) &&
                         engine.run_frame(0.016f, nullptr, 256, 256) &&
                         engine.last_deferred_stats().geometry_draws > 0,
                     "engine cube world deferred render (G-buffer + shadow)") && ok;
        engine.config().set_float("render.deferred", 0);
        engine.set_dynamic_occluders({});
    }

    engine.shutdown();
    ok = c.check(!engine.graphics_ready(), "engine shutdown releases graphics resources") && ok;
    cleanup();

    const bool all = c.failed == 0 && ok;
    log(all ? LogLevel::Info : LogLevel::Error,
        "[engine-check] RESULT: %u passed, %u failed", static_cast<unsigned>(c.passed),
        static_cast<unsigned>(c.failed));
    if (all) log(LogLevel::Info, "[engine-check] ALL PASSED");
    return all;
}

bool run_verify(const script::SceneConfig &config, script::SceneRuntime *runtime,
                const std::string &bridge_path, const std::string &script_path,
                const std::string &alt_module_path, const std::string &assets_root)
{
    platform::Window window;
    std::unique_ptr<rhi::Device> device;
    if (!init_graphics(window, device, config)) {
        log(LogLevel::Error, "verify: graphics init failed");
        return false;
    }

    Verifier v;
    {
        const bool cube_ok = std::ifstream(platform::join_path(assets_root, "models/cube.obj")).good();
        const bool png_ok = std::ifstream(platform::join_path(assets_root, "textures/checker.png")).good();
        v.check(cube_ok && png_ok,
                "platform: --verify asset root resolves exe-relative assets (cwd independent)");
    }
    LegacyScene scene;
    if (!build_scene(*device, config, scene)) {
        log(LogLevel::Error, "verify: scene build failed");
        destroy_scene(*device, scene);
        shutdown_graphics(window, device);
        return false;
    }

    const u32 win_w = window.width();
    const u32 win_h = window.height();
    const OrbitCamera orbit = orbit_from_eye_target(
        {config.camera_eye[0], config.camera_eye[1], config.camera_eye[2]},
        {config.camera_target[0], config.camera_target[1], config.camera_target[2]},
        config.camera_fov_deg);
    const CameraView camera{orbit_eye(orbit), orbit.target, orbit.fov_deg};

    // ---- 1) 确定性单帧渲染 + HDR/MSAA/bloom 回读校验 ----
    const bool frame_ok = render_frame(*device, scene, config, camera, win_w, win_h, 0.0f, nullptr);
    v.check(frame_ok, "render_frame(time=0) succeeds (HDR + MSAA + multi-effect chain)");

    const u32 fbo_w = scene.render_width;
    const u32 fbo_h = scene.render_height;
    const u32 half_w = half_dim(fbo_w);
    const u32 half_h = half_dim(fbo_h);
    std::vector<f32> hdr_pixels(static_cast<std::size_t>(fbo_w) * fbo_h * 4, 0.0f);
    std::vector<u8> out_pixels(static_cast<std::size_t>(win_w) * win_h * 4, 0);
    std::vector<f32> bloom_pixels(static_cast<std::size_t>(half_w) * half_h * 4, 0.0f);
    bool read_hdr = false;
    bool read_out = false;
    bool read_bloom = false;
    if (frame_ok) {
        device->bind_framebuffer(scene.hdr_framebuffer);
        read_hdr = device->read_pixels_f32(0, 0, fbo_w, fbo_h, hdr_pixels.data(),
                                           static_cast<u32>(hdr_pixels.size() * sizeof(f32)));
        device->bind_framebuffer(scene.blur_framebuffer_b);
        read_bloom = device->read_pixels_f32(0, 0, half_w, half_h, bloom_pixels.data(),
                                             static_cast<u32>(bloom_pixels.size() * sizeof(f32)));
        device->bind_framebuffer(kInvalidHandle);
        read_out = device->read_pixels(0, 0, win_w, win_h, out_pixels.data(),
                                       static_cast<u32>(out_pixels.size()));
    }
    v.check(read_hdr, "HDR framebuffer read_pixels_f32 succeeds");
    v.check(read_bloom, "bloom framebuffer read_pixels_f32 succeeds");
    v.check(read_out, "default framebuffer read_pixels succeeds");
    v.check(scene.render_samples == config.render_msaa && scene.msaa_framebuffer != kInvalidHandle,
            "scene renders through MSAA framebuffer + resolve target");

    if (read_hdr && read_out && read_bloom) {
        const f32 clear_rgb[3] = {config.clear_color[0], config.clear_color[1],
                                  config.clear_color[2]};
        const f32 hdr_non_clear = non_clear_ratio_f32(hdr_pixels, fbo_w, fbo_h, clear_rgb);
        f32 hdr_max = 0.0f;
        std::size_t hdr_hot = 0;
        for (std::size_t i = 0; i < static_cast<std::size_t>(fbo_w) * fbo_h; ++i) {
            const f32 *p = &hdr_pixels[i * 4];
            const f32 m = std::max(p[0], std::max(p[1], p[2]));
            if (m > hdr_max) hdr_max = m;
            if (m > 1.0f) ++hdr_hot;
        }
        const f32 hdr_hot_ratio = static_cast<f32>(hdr_hot) /
                                  static_cast<f32>(static_cast<std::size_t>(fbo_w) * fbo_h);
        f64 bloom_energy = 0.0;
        std::size_t bloom_nonzero = 0;
        for (std::size_t i = 0; i < static_cast<std::size_t>(half_w) * half_h; ++i) {
            const f32 *p = &bloom_pixels[i * 4];
            const f32 m = std::max(p[0], std::max(p[1], p[2]));
            bloom_energy += static_cast<f64>(m);
            if (m > 1e-4f) ++bloom_nonzero;
        }
        const f32 bloom_nonzero_ratio = static_cast<f32>(bloom_nonzero) /
                                        static_cast<f32>(static_cast<std::size_t>(half_w) * half_h);
        const u8 clear_rgb8[3] = {float_to_byte(config.clear_color[0]),
                                  float_to_byte(config.clear_color[1]),
                                  float_to_byte(config.clear_color[2])};
        const f32 out_non_clear = non_clear_ratio(out_pixels, win_w, win_h, clear_rgb8);
        const f32 out_center = center_luma(out_pixels, win_w, win_h, 64);
        const f32 out_corner = corner_luma(out_pixels, win_w, win_h, 8);
        log(LogLevel::Info,
            "[verify] metrics: hdr_non_clear=%.3f hdr_max=%.3f hdr_hot_ratio=%.4f bloom_nonzero=%.4f bloom_energy=%.3f out_non_clear=%.3f out_center=%.2f out_corner=%.2f",
            hdr_non_clear, hdr_max, hdr_hot_ratio, bloom_nonzero_ratio,
            static_cast<f32>(bloom_energy), out_non_clear, out_center, out_corner);

        v.check(hdr_non_clear > 0.05f, "HDR scene has rendered geometry (non-clear > 5%)");
        v.check(hdr_max > 1.5f && hdr_hot_ratio > 0.0005f,
                "HDR target contains values > 1 (emissive/instanced glow)");
        v.check(bloom_energy > 0.05 && bloom_nonzero_ratio > 0.005f,
                "bloom bright-pass + blur chain produces energy");
        v.check(out_non_clear > 0.05f, "composite output has content (non-clear > 5%)");
        v.check(out_center > 20.0f, "composite center luminance present after tone mapping");
        v.check(out_corner < out_center * 0.75f, "vignette darkens corners in composite output");

        // bloom 开/关两帧对比：合成确实叠加 bloom
        script::SceneConfig no_bloom_cfg = config;
        no_bloom_cfg.post_bloom = 0.0f;
        std::vector<u8> out_no_bloom(static_cast<std::size_t>(win_w) * win_h * 4, 0);
        bool bloom_off_ok = render_frame(*device, scene, no_bloom_cfg, camera, win_w, win_h, 0.0f,
                                         nullptr);
        if (bloom_off_ok) {
            bloom_off_ok = device->read_pixels(0, 0, win_w, win_h, out_no_bloom.data(),
                                               static_cast<u32>(out_no_bloom.size()));
        }
        const f32 luma_on = mean_luma(out_pixels, win_w, win_h);
        const f32 luma_off = mean_luma(out_no_bloom, win_w, win_h);
        log(LogLevel::Info, "[verify] bloom on/off mean luma: on=%.3f off=%.3f", luma_on, luma_off);
        v.check(bloom_off_ok && luma_on > luma_off + 0.02f,
                "bloom composite adds luminance vs bloom disabled");
    }

    // 帧回调覆盖值接入渲染器：vignette=0.0 与 1.0 四角亮度差
    {
        script::FrameOutput vig_none;
        vig_none.has_vignette_override = true;
        vig_none.vignette_override = 0.0;
        script::FrameOutput vig_max;
        vig_max.has_vignette_override = true;
        vig_max.vignette_override = 1.0;
        std::vector<u8> out_a(static_cast<std::size_t>(win_w) * win_h * 4, 0);
        std::vector<u8> out_b(static_cast<std::size_t>(win_w) * win_h * 4, 0);
        bool ok_a = render_frame(*device, scene, config, camera, win_w, win_h, 0.0f, &vig_none);
        if (ok_a) ok_a = device->read_pixels(0, 0, win_w, win_h, out_a.data(),
                                             static_cast<u32>(out_a.size()));
        bool ok_b = render_frame(*device, scene, config, camera, win_w, win_h, 0.0f, &vig_max);
        if (ok_b) ok_b = device->read_pixels(0, 0, win_w, win_h, out_b.data(),
                                             static_cast<u32>(out_b.size()));
        const f32 corner_a = corner_luma(out_a, win_w, win_h, 8);
        const f32 corner_b = corner_luma(out_b, win_w, win_h, 8);
        log(LogLevel::Info, "[verify] frame override vignette corner luma: 0.0=%.3f 1.0=%.3f",
            corner_a, corner_b);
        v.check(ok_a && ok_b && corner_a > corner_b * 2.0f + 1.0f,
                "frame output vignette override is applied by renderer");
    }

    // ---- 2) qot 双向逐帧回调（宿主 → qot 参数/状态，qot → 宿主返回值/覆盖键） ----
    if (runtime) {
        script::FrameOutput fo;
        const bool cb_ok = runtime->invoke_frame(1.0, 0.016, 10, win_w, win_h, fo);
        log(LogLevel::Info,
            "[verify] frame callback: ok=%d speed_mult=%.5f vignette_override=%s %.5f count=%llu",
            cb_ok ? 1 : 0, fo.cube_speed_multiplier, fo.has_vignette_override ? "yes" : "no",
            fo.vignette_override,
            static_cast<unsigned long long>(runtime->frame_callback_count()));
        v.check(cb_ok && std::fabs(fo.cube_speed_multiplier - 1.26) < 1e-3 &&
                    fo.has_vignette_override && std::fabs(fo.vignette_override - 0.59) < 1e-3,
                "qot frame callback reads host.frame_index and returns 1.26 / overrides vignette 0.59");
        v.check(runtime->frame_callback_count() >= 1,
                "qot frame callback counter incremented");

        // qot 路径配置单一事实源 + --cfg 覆盖（脚本配置写入注册表后再执行 cfg）
        if (!script_path.empty() && !bridge_path.empty()) {
            script::SceneRuntime cfg_rt;
            ConfigRegistry qcfg;
            CommandRegistry qcmds;
            app::register_engine_cvars(qcfg);
            cfg_rt.bind_host(&qcfg, &qcmds);
            script::SceneConfig cfg_script;
            const bool cfg_loaded = cfg_rt.load(script_path.c_str(), bridge_path.c_str(), cfg_script);
            f32 reg_vig = -1.0f, reg_cells = -1.0f;
            std::string reg_title;
            const bool reg_ok = cfg_loaded &&
                                qcfg.get_float("post.vignette", reg_vig) &&
                                qcfg.get_float("texture.cells", reg_cells) &&
                                qcfg.get_string("window.title", reg_title) &&
                                std::fabs(reg_vig - 0.65f) < 1e-3f && reg_cells == 5.0f &&
                                reg_title.find("M5") != std::string::npos;
            v.check(reg_ok, "qot: ConfigRegistry binding captures script config values");

            const std::string qcfg_path =
                platform::temp_file_path("octa_qot_cfg_override", 2, ".cfg");
            {
                std::ofstream f(qcfg_path, std::ios::trunc);
                f << "post.vignette 0.123\nwindow.title \"CfgOverride\"\n";
            }
            const bool cfg_exec_ok = qcfg.exec_cfg(qcfg_path.c_str());
            const script::SceneConfig over = app::read_scene_config_from(qcfg);
            const bool over_ok = cfg_exec_ok && std::fabs(over.post_vignette - 0.123f) < 1e-4f &&
                                 over.title == "CfgOverride" && over.texture_cells == 5;
            v.check(over_ok, "qot: --cfg override applied after script config via shared registry");

            // 模拟热重载：新脚本配置写入注册表后重新执行 cfg，覆盖仍生效
            script::SceneConfig alt_like = app::read_scene_config_from(qcfg);
            alt_like.title = "ALT Config";
            alt_like.post_vignette = 0.25f;
            alt_like.texture_cells = 8;
            app::write_scene_config_to(qcfg, alt_like);
            const bool reexec = qcfg.exec_cfg(qcfg_path.c_str());
            const script::SceneConfig after = app::read_scene_config_from(qcfg);
            const bool reload_ok = reexec && after.title == "CfgOverride" &&
                                   std::fabs(after.post_vignette - 0.123f) < 1e-4f &&
                                   after.texture_cells == 8;
            v.check(reload_ok, "qot: hot-reload style cfg re-apply keeps overrides, keeps script values");
            platform::remove_file(qcfg_path);
            cfg_rt.unload();
        } else {
            v.check(false, "qot: ConfigRegistry binding captures script config values");
            v.check(false, "qot: --cfg override applied after script config via shared registry");
            v.check(false, "qot: hot-reload style cfg re-apply keeps overrides, keeps script values");
        }
    } else {
        log(LogLevel::Info, "[verify] qot frame callback checks skipped (--no-script mode)");
    }

    // ---- 3) 实例化 + 归一化整数属性（独立小 FBO 精确回读） ----
    {
        rhi::FramebufferDesc fb_desc{};
        fb_desc.width = 96;
        fb_desc.height = 32;
        fb_desc.color_format = rhi::TextureFormat::RGBA8;
        fb_desc.depth = false;
        rhi::FramebufferHandle fb = device->create_framebuffer(fb_desc);
        const f32 quad_pos[12] = {-1.0f, -1.0f, 0.0f, 1.0f, -1.0f, 0.0f,
                                  1.0f, 1.0f, 0.0f, -1.0f, 1.0f, 0.0f};
        const u16 quad_idx[6] = {0, 1, 2, 0, 2, 3};
        const GlowInstance instances[3] = {
            {-0.66f, 0.0f, 0.0f, 255, 0, 0, 255},
            {0.0f, 0.0f, 0.0f, 128, 64, 0, 255},
            {0.66f, 0.0f, 0.0f, 0, 0, 255, 255},
        };
        rhi::BufferDesc vb_desc{rhi::BufferType::Vertex, rhi::BufferUsage::Static,
                                static_cast<u32>(sizeof(quad_pos))};
        rhi::BufferHandle vbo = device->create_buffer(vb_desc, quad_pos);
        rhi::BufferDesc ib_desc{rhi::BufferType::Index, rhi::BufferUsage::Static,
                                static_cast<u32>(sizeof(quad_idx))};
        rhi::BufferHandle ibo = device->create_buffer(ib_desc, quad_idx);
        rhi::BufferDesc inst_desc{rhi::BufferType::Vertex, rhi::BufferUsage::Static,
                                  static_cast<u32>(sizeof(instances))};
        rhi::BufferHandle inst_vbo = device->create_buffer(inst_desc, instances);
        const rhi::VertexAttribute attrs[3] = {
            {0, 3, 0, rhi::VertexAttribType::Float, 0},
            {1, 3, 0, rhi::VertexAttribType::Float, 1},
            {2, 4, 12, rhi::VertexAttribType::UByteNorm, 1},
        };
        rhi::PipelineHandle pipe = make_pipeline(
            *device, kTestInstancedVertexShader, kTestInstancedFragmentShader,
            attrs, 3, 12, false, false, false, false, nullptr, 0, 16);
        bool inst_ok = fb != kInvalidHandle && vbo != kInvalidHandle && ibo != kInvalidHandle &&
                       inst_vbo != kInvalidHandle && pipe != kInvalidHandle;
        v.check(inst_ok, "instanced/normalized pipeline + buffers created");
        if (inst_ok) {
            device->bind_framebuffer(fb);
            device->set_viewport(0, 0, 96, 32);
            device->clear(0.0f, 0.0f, 0.0f, 1.0f);
            device->bind_pipeline(pipe);
            device->bind_vertex_buffer(vbo);
            device->bind_index_buffer(ibo);
            log(LogLevel::Info, "[verify] expected error case: draw_indexed_instanced without instance buffer");
            device->draw_indexed_instanced(rhi::PrimitiveType::Triangles, 6, rhi::IndexType::U16, 3);
            u8 no_inst_px[4] = {255, 255, 255, 255};
            const bool no_inst_read = read_pixel_u8(*device, fb, 16, 16, no_inst_px);
            v.check(no_inst_read && no_inst_px[0] == 0 && no_inst_px[1] == 0 && no_inst_px[2] == 0,
                    "draw_indexed_instanced rejected without instance buffer");

            device->bind_framebuffer(fb);
            device->set_viewport(0, 0, 96, 32);
            device->clear(0.0f, 0.0f, 0.0f, 1.0f);
            device->bind_pipeline(pipe);
            device->bind_vertex_buffer(vbo);
            device->bind_index_buffer(ibo);
            device->bind_instance_buffer(inst_vbo);
            device->draw_indexed_instanced(rhi::PrimitiveType::Triangles, 6, rhi::IndexType::U16, 3);
            device->bind_framebuffer(kInvalidHandle);
            u8 px0[4] = {}, px1[4] = {}, px2[4] = {}, px_gap[4] = {};
            const bool r0 = read_pixel_u8(*device, fb, 16, 16, px0);
            const bool r1 = read_pixel_u8(*device, fb, 48, 16, px1);
            const bool r2 = read_pixel_u8(*device, fb, 79, 16, px2);
            const bool rg = read_pixel_u8(*device, fb, 32, 16, px_gap);
            log(LogLevel::Info,
                "[verify] instanced pixels: [%u,%u,%u] [%u,%u,%u] [%u,%u,%u] gap=[%u,%u,%u]",
                px0[0], px0[1], px0[2], px1[0], px1[1], px1[2], px2[0], px2[1], px2[2],
                px_gap[0], px_gap[1], px_gap[2]);
            const bool colors_ok = r0 && r1 && r2 && px0[0] > 200 && px0[1] < 30 && px0[2] < 30 &&
                                   std::abs(static_cast<int>(px1[0]) - 128) <= 2 &&
                                   std::abs(static_cast<int>(px1[1]) - 64) <= 2 && px1[2] < 10 &&
                                   px2[2] > 200 && px2[0] < 30 && px2[1] < 30;
            v.check(colors_ok, "draw_indexed_instanced draws 3 instances with distinct colors");
            v.check(rg && px_gap[0] == 0 && px_gap[1] == 0 && px_gap[2] == 0,
                    "instance offsets separate instances (gap pixel black)");
            v.check(r1 && std::abs(static_cast<int>(px1[0]) - 128) <= 2 &&
                        std::abs(static_cast<int>(px1[1]) - 64) <= 2,
                    "UByteNorm instance attributes decode 128/64 correctly");
        }
        if (pipe != kInvalidHandle) device->destroy_pipeline(pipe);
        if (inst_vbo != kInvalidHandle) device->destroy_buffer(inst_vbo);
        if (ibo != kInvalidHandle) device->destroy_buffer(ibo);
        if (vbo != kInvalidHandle) device->destroy_buffer(vbo);
        if (fb != kInvalidHandle) device->destroy_framebuffer(fb);
    }

    // ---- 3b) RHI 混合模式（Alpha/Additive/Premultiplied/Multiply 像素回读） ----
    {
        rhi::FramebufferDesc fb_desc{};
        fb_desc.width = 16;
        fb_desc.height = 16;
        fb_desc.color_format = rhi::TextureFormat::RGBA8;
        fb_desc.depth = false;
        rhi::FramebufferHandle fb = device->create_framebuffer(fb_desc);
        const f32 quad[8] = {-1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f};
        rhi::BufferDesc vb_desc{rhi::BufferType::Vertex, rhi::BufferUsage::Static,
                                static_cast<u32>(sizeof(quad))};
        rhi::BufferHandle vbo = device->create_buffer(vb_desc, quad);
        auto make_blend_pipeline = [&](rhi::BlendMode mode) -> rhi::PipelineHandle {
            rhi::ShaderDesc vsd{};
            vsd.stage = rhi::ShaderStage::Vertex;
            vsd.source = kTestSolidVertexShader;
            rhi::ShaderDesc fsd{};
            fsd.stage = rhi::ShaderStage::Fragment;
            fsd.source = kTestSolidFragmentShader;
            const rhi::ShaderHandle vs = device->create_shader(vsd);
            const rhi::ShaderHandle fs = device->create_shader(fsd);
            const rhi::VertexAttribute attrs[1] = {{0, 2, 0, rhi::VertexAttribType::Float, 0}};
            rhi::PipelineDesc pd{};
            pd.vertex_shader = vs;
            pd.fragment_shader = fs;
            pd.attributes = attrs;
            pd.attribute_count = 1;
            pd.stride_bytes = 8;
            pd.depth_test = false;
            pd.depth_write = false;
            pd.cull_back = false;
            pd.blend = true;
            pd.blend_mode = mode;
            const rhi::PipelineHandle pipe =
                (vs != kInvalidHandle && fs != kInvalidHandle) ? device->create_pipeline(pd)
                                                               : kInvalidHandle;
            if (vs != kInvalidHandle) device->destroy_shader(vs);
            if (fs != kInvalidHandle) device->destroy_shader(fs);
            return pipe;
        };
        auto render_and_sample = [&](rhi::PipelineHandle pipe, f32 r, f32 g, f32 b, f32 a,
                                     u8 out[4]) -> bool {
            device->bind_framebuffer(fb);
            device->set_viewport(0, 0, 16, 16);
            device->clear(0.2f, 0.4f, 0.6f, 1.0f);
            device->bind_pipeline(pipe);
            device->bind_vertex_buffer(vbo);
            device->set_uniform_vec4(pipe, "uColor", r, g, b, a);
            device->draw(rhi::PrimitiveType::TriangleStrip, 4);
            device->bind_framebuffer(kInvalidHandle);
            return read_pixel_u8(*device, fb, 8, 8, out);
        };
        const bool setup_ok = fb != kInvalidHandle && vbo != kInvalidHandle;
        rhi::PipelineHandle pipe_a = kInvalidHandle;
        rhi::PipelineHandle pipe_add = kInvalidHandle;
        rhi::PipelineHandle pipe_pre = kInvalidHandle;
        rhi::PipelineHandle pipe_mul = kInvalidHandle;
        if (setup_ok) {
            pipe_a = make_blend_pipeline(rhi::BlendMode::Alpha);
            pipe_add = make_blend_pipeline(rhi::BlendMode::Additive);
            pipe_pre = make_blend_pipeline(rhi::BlendMode::Premultiplied);
            pipe_mul = make_blend_pipeline(rhi::BlendMode::Multiply);
        }
        u8 pa[4] = {}, p_add[4] = {}, p_pre[4] = {}, p_mul[4] = {};
        const bool pipes_ok = setup_ok && pipe_a != kInvalidHandle &&
                              pipe_add != kInvalidHandle && pipe_pre != kInvalidHandle &&
                              pipe_mul != kInvalidHandle;
        const bool r_ok = pipes_ok &&
                          render_and_sample(pipe_a, 1.0f, 0.0f, 0.0f, 0.5f, pa) &&
                          render_and_sample(pipe_add, 1.0f, 0.0f, 0.0f, 0.5f, p_add) &&
                          render_and_sample(pipe_pre, 0.5f, 0.0f, 0.0f, 0.5f, p_pre) &&
                          render_and_sample(pipe_mul, 0.5f, 0.5f, 0.5f, 1.0f, p_mul);
        log(LogLevel::Info,
            "[verify] blend pixels alpha=[%u,%u,%u] add=[%u,%u,%u] pre=[%u,%u,%u] mul=[%u,%u,%u]",
            pa[0], pa[1], pa[2], p_add[0], p_add[1], p_add[2], p_pre[0], p_pre[1], p_pre[2],
            p_mul[0], p_mul[1], p_mul[2]);
        const bool alpha_ok = r_ok && std::abs(static_cast<int>(pa[0]) - 153) <= 3 &&
                              std::abs(static_cast<int>(pa[1]) - 51) <= 3 &&
                              std::abs(static_cast<int>(pa[2]) - 77) <= 3;
        const bool additive_ok = r_ok && std::abs(static_cast<int>(p_add[0]) - 178) <= 3 &&
                                 std::abs(static_cast<int>(p_add[1]) - 102) <= 3 &&
                                 std::abs(static_cast<int>(p_add[2]) - 153) <= 3;
        const bool premul_ok = r_ok &&
                               std::abs(static_cast<int>(p_pre[0]) - static_cast<int>(pa[0])) <= 2 &&
                               std::abs(static_cast<int>(p_pre[1]) - static_cast<int>(pa[1])) <= 2 &&
                               std::abs(static_cast<int>(p_pre[2]) - static_cast<int>(pa[2])) <= 2;
        const bool multiply_ok = r_ok && std::abs(static_cast<int>(p_mul[0]) - 26) <= 3 &&
                                 std::abs(static_cast<int>(p_mul[1]) - 51) <= 3 &&
                                 std::abs(static_cast<int>(p_mul[2]) - 77) <= 3;
        v.check(alpha_ok, "rhi blend: alpha pipeline blends src_alpha/one_minus_src_alpha");
        v.check(additive_ok, "rhi blend: additive pipeline adds src_alpha*color");
        v.check(premul_ok, "rhi blend: premultiplied pipeline matches alpha for premultiplied src");
        v.check(multiply_ok, "rhi blend: multiply pipeline modulates dst by src color");
        if (pipe_a != kInvalidHandle) device->destroy_pipeline(pipe_a);
        if (pipe_add != kInvalidHandle) device->destroy_pipeline(pipe_add);
        if (pipe_pre != kInvalidHandle) device->destroy_pipeline(pipe_pre);
        if (pipe_mul != kInvalidHandle) device->destroy_pipeline(pipe_mul);
        if (vbo != kInvalidHandle) device->destroy_buffer(vbo);
        if (fb != kInvalidHandle) device->destroy_framebuffer(fb);
    }

    // ---- 3c) 缓冲回读 + Transform Feedback + 点精灵 ----
    {
        const f32 src_vals[4] = {1.0f, 2.0f, 3.0f, 4.0f};
        rhi::BufferDesc rb_desc{rhi::BufferType::Vertex, rhi::BufferUsage::Static,
                                static_cast<u32>(sizeof(src_vals))};
        rhi::BufferHandle rb = device->create_buffer(rb_desc, src_vals);
        f32 out_vals[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        const bool rb_ok = rb != kInvalidHandle &&
                           device->read_buffer(rb, out_vals, sizeof(out_vals), 0) &&
                           out_vals[0] == 1.0f && out_vals[1] == 2.0f &&
                           out_vals[2] == 3.0f && out_vals[3] == 4.0f;
        f32 part_vals[2] = {0.0f, 0.0f};
        const bool rb_offset_ok = rb != kInvalidHandle &&
                                  device->read_buffer(rb, part_vals, sizeof(part_vals), 8) &&
                                  part_vals[0] == 3.0f && part_vals[1] == 4.0f;
        f32 bad_vals[4] = {};
        const bool rb_bad = rb != kInvalidHandle &&
                            !device->read_buffer(rb, bad_vals, sizeof(f32), 16) &&
                            !device->read_buffer(rb, bad_vals, sizeof(f32) * 5, 0) &&
                            !device->read_buffer(rb, bad_vals, 0, 0) &&
                            !device->read_buffer(rb, nullptr, sizeof(f32), 0) &&
                            !device->read_buffer(kInvalidHandle, bad_vals, sizeof(f32), 0);
        log(LogLevel::Info, "[verify] read_buffer full=[%.1f,%.1f,%.1f,%.1f] offset=[%.1f,%.1f]",
            out_vals[0], out_vals[1], out_vals[2], out_vals[3], part_vals[0], part_vals[1]);
        v.check(rb_ok && rb_offset_ok, "rhi read_buffer returns GPU buffer bytes with offset");
        v.check(rb_bad, "rhi read_buffer rejects out-of-range/null/zero/invalid requests");
        if (rb != kInvalidHandle) device->destroy_buffer(rb);
    }
    {
        const char *tf_vs = R"GLSL(
#version 330 core
layout(location = 0) in vec4 aIn;
out vec4 vOut;
void main()
{
    vOut = aIn * 2.0 + vec4(1.0, -1.0, 0.5, 2.0);
    gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
}
)GLSL";
        const char *tf_fs = R"GLSL(
#version 330 core
out vec4 FragColor;
void main() { FragColor = vec4(0.0); }
)GLSL";
        rhi::ShaderDesc vsd{};
        vsd.stage = rhi::ShaderStage::Vertex;
        vsd.source = tf_vs;
        rhi::ShaderDesc fsd{};
        fsd.stage = rhi::ShaderStage::Fragment;
        fsd.source = tf_fs;
        const rhi::ShaderHandle vs = device->create_shader(vsd);
        const rhi::ShaderHandle fs = device->create_shader(fsd);
        const rhi::VertexAttribute attrs[1] = {{0, 4, 0, rhi::VertexAttribType::Float, 0}};
        const char *const varyings[1] = {"vOut"};
        rhi::PipelineDesc pd{};
        pd.vertex_shader = vs;
        pd.fragment_shader = fs;
        pd.attributes = attrs;
        pd.attribute_count = 1;
        pd.stride_bytes = 16;
        pd.depth_test = false;
        pd.depth_write = false;
        pd.cull_back = false;
        pd.blend = false;
        pd.transform_feedback_varyings = varyings;
        pd.transform_feedback_varying_count = 1;
        pd.transform_feedback_interleaved = true;
        const rhi::PipelineHandle tf_pipe =
            (vs != kInvalidHandle && fs != kInvalidHandle) ? device->create_pipeline(pd)
                                                           : kInvalidHandle;
        rhi::PipelineDesc pd_plain = pd;
        pd_plain.transform_feedback_varyings = nullptr;
        pd_plain.transform_feedback_varying_count = 0;
        const rhi::PipelineHandle plain_pipe =
            (vs != kInvalidHandle && fs != kInvalidHandle) ? device->create_pipeline(pd_plain)
                                                           : kInvalidHandle;
        if (vs != kInvalidHandle) device->destroy_shader(vs);
        if (fs != kInvalidHandle) device->destroy_shader(fs);

        const f32 inputs[16] = {1.0f, 2.0f, 3.0f, 4.0f,
                                2.0f, 4.0f, 6.0f, 8.0f,
                                0.0f, 0.0f, 0.0f, 0.0f,
                                -1.0f, -1.0f, -1.0f, -1.0f};
        rhi::BufferDesc ib_desc{rhi::BufferType::Vertex, rhi::BufferUsage::Static,
                                static_cast<u32>(sizeof(inputs))};
        const rhi::BufferHandle in_buf = device->create_buffer(ib_desc, inputs);
        rhi::BufferDesc cb_desc{rhi::BufferType::Vertex, rhi::BufferUsage::Stream,
                                static_cast<u32>(sizeof(inputs))};
        const rhi::BufferHandle cap_buf = device->create_buffer(cb_desc, nullptr);
        bool tf_ok = tf_pipe != kInvalidHandle && plain_pipe != kInvalidHandle &&
                     in_buf != kInvalidHandle && cap_buf != kInvalidHandle;
        bool tf_match = false;
        bool tf_rejects = false;
        if (tf_ok) {
            device->bind_pipeline(tf_pipe);
            device->bind_vertex_buffer(in_buf);
            device->set_rasterizer_discard(true);
            const bool begun = device->begin_transform_feedback(
                cap_buf, rhi::TransformFeedbackPrimitive::Points);
            if (begun) {
                device->draw(rhi::PrimitiveType::Points, 4);
                const bool nested = device->begin_transform_feedback(
                    cap_buf, rhi::TransformFeedbackPrimitive::Points);
                device->end_transform_feedback();
                f32 captured[16] = {};
                const bool read_ok = device->read_buffer(cap_buf, captured, sizeof(captured), 0);
                if (read_ok && !nested) {
                    tf_match = true;
                    for (int i = 0; i < 4; ++i) {
                        const f32 ex = inputs[i * 4 + 0] * 2.0f + 1.0f;
                        const f32 ey = inputs[i * 4 + 1] * 2.0f - 1.0f;
                        const f32 ez = inputs[i * 4 + 2] * 2.0f + 0.5f;
                        const f32 ew = inputs[i * 4 + 3] * 2.0f + 2.0f;
                        if (captured[i * 4 + 0] != ex || captured[i * 4 + 1] != ey ||
                            captured[i * 4 + 2] != ez || captured[i * 4 + 3] != ew)
                            tf_match = false;
                    }
                }
                log(LogLevel::Info,
                    "[verify] transform feedback captured[0]=[%.1f,%.1f,%.1f,%.1f] match=%d",
                    captured[0], captured[1], captured[2], captured[3], tf_match ? 1 : 0);
            }
            device->set_rasterizer_discard(false);
            device->bind_pipeline(plain_pipe);
            device->bind_vertex_buffer(in_buf);
            log(LogLevel::Info,
                "[verify] expected error case: begin_transform_feedback without varyings");
            const bool plain_reject = !device->begin_transform_feedback(
                cap_buf, rhi::TransformFeedbackPrimitive::Points);
            device->bind_pipeline(tf_pipe);
            device->bind_vertex_buffer(in_buf);
            log(LogLevel::Info,
                "[verify] expected error case: begin_transform_feedback invalid capture");
            const bool invalid_reject = !device->begin_transform_feedback(
                kInvalidHandle, rhi::TransformFeedbackPrimitive::Points);
            device->bind_pipeline(kInvalidHandle);
            device->end_transform_feedback();
            tf_rejects = plain_reject && invalid_reject;
        }
        v.check(tf_ok && tf_match, "rhi transform feedback captures varyings into buffer");
        v.check(tf_ok && tf_rejects,
                "rhi transform feedback rejects missing varyings/invalid capture");
        if (in_buf != kInvalidHandle) device->destroy_buffer(in_buf);
        if (cap_buf != kInvalidHandle) device->destroy_buffer(cap_buf);
        if (tf_pipe != kInvalidHandle) device->destroy_pipeline(tf_pipe);
        if (plain_pipe != kInvalidHandle) device->destroy_pipeline(plain_pipe);
    }
    {
        const char *pt_vs = R"GLSL(
#version 330 core
void main()
{
    gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
    gl_PointSize = 16.0;
}
)GLSL";
        const char *pt_fs = R"GLSL(
#version 330 core
out vec4 FragColor;
void main()
{
    vec2 p = gl_PointCoord * 2.0 - 1.0;
    float inside = length(p) <= 1.0 ? 1.0 : 0.0;
    FragColor = vec4(0.25, 0.5, 0.75, 1.0) * inside;
}
)GLSL";
        rhi::ShaderDesc vsd{};
        vsd.stage = rhi::ShaderStage::Vertex;
        vsd.source = pt_vs;
        rhi::ShaderDesc fsd{};
        fsd.stage = rhi::ShaderStage::Fragment;
        fsd.source = pt_fs;
        const rhi::ShaderHandle vs = device->create_shader(vsd);
        const rhi::ShaderHandle fs = device->create_shader(fsd);
        rhi::PipelineDesc pd{};
        pd.vertex_shader = vs;
        pd.fragment_shader = fs;
        pd.depth_test = false;
        pd.depth_write = false;
        pd.cull_back = false;
        pd.blend = false;
        pd.point_size_from_shader = true;
        const rhi::PipelineHandle pt_pipe =
            (vs != kInvalidHandle && fs != kInvalidHandle) ? device->create_pipeline(pd)
                                                           : kInvalidHandle;
        if (vs != kInvalidHandle) device->destroy_shader(vs);
        if (fs != kInvalidHandle) device->destroy_shader(fs);
        const f32 dummy_vertex[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        rhi::BufferDesc vb_desc{rhi::BufferType::Vertex, rhi::BufferUsage::Static,
                                static_cast<u32>(sizeof(dummy_vertex))};
        const rhi::BufferHandle dummy_vbo = device->create_buffer(vb_desc, dummy_vertex);
        rhi::FramebufferDesc fb_desc{};
        fb_desc.width = 32;
        fb_desc.height = 32;
        fb_desc.color_format = rhi::TextureFormat::RGBA8;
        fb_desc.depth = false;
        const rhi::FramebufferHandle fb = device->create_framebuffer(fb_desc);
        bool sprite_ok = false;
        if (pt_pipe != kInvalidHandle && dummy_vbo != kInvalidHandle && fb != kInvalidHandle) {
            device->bind_framebuffer(fb);
            device->set_viewport(0, 0, 32, 32);
            device->clear(0.0f, 0.0f, 0.0f, 1.0f);
            device->bind_pipeline(pt_pipe);
            device->bind_vertex_buffer(dummy_vbo);
            device->draw(rhi::PrimitiveType::Points, 1);
            u8 all_px[32 * 32 * 4] = {};
            const bool fr = device->read_pixels(0, 0, 32, 32, all_px, sizeof(all_px));
            device->bind_framebuffer(kInvalidHandle);
            const u8 *center = &all_px[(16 * 32 + 16) * 4];
            const bool center_ok = std::abs(static_cast<int>(center[0]) - 64) <= 3 &&
                                   std::abs(static_cast<int>(center[1]) - 128) <= 3 &&
                                   std::abs(static_cast<int>(center[2]) - 191) <= 3;
            u32 lit = 0;
            if (fr) {
                for (u32 i = 0; i < 32 * 32; ++i) {
                    if (all_px[i * 4 + 0] > 10 || all_px[i * 4 + 1] > 10 ||
                        all_px[i * 4 + 2] > 10)
                        ++lit;
                }
            }
            log(LogLevel::Info,
                "[verify] point sprite center=[%u,%u,%u] lit_pixels=%u max_point_size=%.1f",
                center[0], center[1], center[2], lit,
                static_cast<double>(device->max_point_size()));
            sprite_ok = fr && center_ok && lit >= 80;
        }
        v.check(sprite_ok, "rhi point sprite shader writes gl_PointSize and gl_PointCoord disc");
        v.check(device->max_point_size() >= 16.0f, "rhi max_point_size reports a usable range");
        if (fb != kInvalidHandle) device->destroy_framebuffer(fb);
        if (dummy_vbo != kInvalidHandle) device->destroy_buffer(dummy_vbo);
        if (pt_pipe != kInvalidHandle) device->destroy_pipeline(pt_pipe);
    }

    // ---- 4) 采样器对象（纹理参数 Nearest/Clamp vs 采样器 Linear/Repeat） ----
    {
        const u8 tex_px[2 * 2 * 4] = {
            255, 0, 0, 255,     0, 255, 0, 255,       // row 0 (v=0)
            0, 0, 255, 255,     255, 255, 255, 255,   // row 1 (v=1)
        };
        rhi::TextureDesc td{};
        td.width = 2;
        td.height = 2;
        td.format = rhi::TextureFormat::RGBA8;
        td.min_filter = rhi::TextureFilter::Nearest;
        td.mag_filter = rhi::TextureFilter::Nearest;
        td.wrap_u = rhi::TextureWrap::ClampToEdge;
        td.wrap_v = rhi::TextureWrap::ClampToEdge;
        td.generate_mipmaps = false;
        td.data = tex_px;
        rhi::TextureHandle tex = device->create_texture(td);
        rhi::FramebufferDesc fb_desc{};
        fb_desc.width = 16;
        fb_desc.height = 16;
        fb_desc.color_format = rhi::TextureFormat::RGBA8;
        fb_desc.depth = false;
        rhi::FramebufferHandle fb = device->create_framebuffer(fb_desc);
        const rhi::VertexAttribute attrs[2] = {
            {0, 2, 0, rhi::VertexAttribType::Float, 0},
            {1, 2, 8, rhi::VertexAttribType::Float, 0},
        };
        rhi::PipelineHandle pipe = make_pipeline(
            *device, kTestTextureVertexShader, kTestTextureFragmentShader,
            attrs, 2, static_cast<u32>(sizeof(FullscreenVertex)),
            false, false, false, false);
        rhi::SamplerDesc repeat_desc{};
        repeat_desc.min_filter = rhi::TextureFilter::Linear;
        repeat_desc.mag_filter = rhi::TextureFilter::Linear;
        repeat_desc.wrap_u = rhi::TextureWrap::Repeat;
        repeat_desc.wrap_v = rhi::TextureWrap::Repeat;
        rhi::SamplerHandle repeat_sampler = device->create_sampler(repeat_desc);
        rhi::SamplerDesc clamp_desc = repeat_desc;
        clamp_desc.wrap_u = rhi::TextureWrap::ClampToEdge;
        clamp_desc.wrap_v = rhi::TextureWrap::ClampToEdge;
        rhi::SamplerHandle clamp_sampler = device->create_sampler(clamp_desc);
        bool setup_ok = tex != kInvalidHandle && fb != kInvalidHandle && pipe != kInvalidHandle &&
                        repeat_sampler != kInvalidHandle && clamp_sampler != kInvalidHandle;
        v.check(setup_ok, "sampler objects + test texture/pipeline created");
        if (setup_ok) {
            u8 px_nearest[4] = {};
            u8 px_linear[4] = {};
            u8 px_repeat[4] = {};
            u8 px_clamp[4] = {};
            // A: 无采样器 → 纹理自身 Nearest/Clamp；UV(0.5,0.5) 最近邻取右上白
            draw_texture_sample(*device, pipe, scene.fullscreen_vbo, fb, 16, 16, tex,
                                kInvalidHandle, 0.5f, 0.5f);
            read_pixel_u8(*device, fb, 8, 8, px_nearest);
            const bool nearest_ok = px_nearest[0] > 240 && px_nearest[1] > 240 && px_nearest[2] > 240;
            // B: Linear+Repeat 采样器；UV(0.5,0.5) 四纹素等权平均 → ~128 灰
            draw_texture_sample(*device, pipe, scene.fullscreen_vbo, fb, 16, 16, tex,
                                repeat_sampler, 0.5f, 0.5f);
            read_pixel_u8(*device, fb, 8, 8, px_linear);
            const bool linear_ok = std::abs(static_cast<int>(px_linear[0]) - 128) <= 4 &&
                                   std::abs(static_cast<int>(px_linear[1]) - 128) <= 4 &&
                                   std::abs(static_cast<int>(px_linear[2]) - 128) <= 4;
            // C: Repeat 采样器 UV(1.5,0.5) → 环绕到 (0.5,0.5) → ~128 灰
            draw_texture_sample(*device, pipe, scene.fullscreen_vbo, fb, 16, 16, tex,
                                repeat_sampler, 1.5f, 0.5f);
            read_pixel_u8(*device, fb, 8, 8, px_repeat);
            // D: Clamp+Linear 采样器 UV(1.5,0.5) → u 夹到右列、v=0.5 平均 → (128,255,128)
            draw_texture_sample(*device, pipe, scene.fullscreen_vbo, fb, 16, 16, tex,
                                clamp_sampler, 1.5f, 0.5f);
            read_pixel_u8(*device, fb, 8, 8, px_clamp);
            log(LogLevel::Info,
                "[verify] sampler pixels: nearest=%u,%u,%u linear=%u,%u,%u repeat_wrap=%u,%u,%u clamp_linear=%u,%u,%u",
                px_nearest[0], px_nearest[1], px_nearest[2], px_linear[0], px_linear[1],
                px_linear[2], px_repeat[0], px_repeat[1], px_repeat[2], px_clamp[0],
                px_clamp[1], px_clamp[2]);
            v.check(nearest_ok, "unbound sampler uses texture Nearest params (white texel)");
            v.check(linear_ok, "Linear sampler overrides texture Nearest (avg ~128)");
            v.check(std::abs(static_cast<int>(px_repeat[0]) - 128) <= 4 &&
                        std::abs(static_cast<int>(px_repeat[1]) - 128) <= 4 &&
                        std::abs(static_cast<int>(px_repeat[2]) - 128) <= 4,
                    "Repeat sampler wraps UV 1.5 to 0.5 (~128 gray)");
            v.check(std::abs(static_cast<int>(px_clamp[0]) - 128) <= 5 &&
                        px_clamp[1] > 240 &&
                        std::abs(static_cast<int>(px_clamp[2]) - 128) <= 5,
                    "ClampToEdge sampler clamps UV 1.5 (~128,255,128)");
        }
        if (clamp_sampler != kInvalidHandle) device->destroy_sampler(clamp_sampler);
        if (repeat_sampler != kInvalidHandle) device->destroy_sampler(repeat_sampler);
        if (pipe != kInvalidHandle) device->destroy_pipeline(pipe);
        if (fb != kInvalidHandle) device->destroy_framebuffer(fb);
        if (tex != kInvalidHandle) device->destroy_texture(tex);
    }

    // ---- 5) 压缩纹理（RGTC1/RGTC2）与浮点纹理（RGBA16F/RGBA32F） ----
    {
        rhi::FramebufferDesc fb8_desc{};
        fb8_desc.width = 16;
        fb8_desc.height = 16;
        fb8_desc.color_format = rhi::TextureFormat::RGBA8;
        fb8_desc.depth = false;
        rhi::FramebufferHandle fb8 = device->create_framebuffer(fb8_desc);
        rhi::FramebufferDesc fbf_desc{};
        fbf_desc.width = 8;
        fbf_desc.height = 8;
        fbf_desc.color_format = rhi::TextureFormat::RGBA32F;
        fbf_desc.depth = false;
        rhi::FramebufferHandle fbf = device->create_framebuffer(fbf_desc);
        const rhi::VertexAttribute attrs[2] = {
            {0, 2, 0, rhi::VertexAttribType::Float, 0},
            {1, 2, 8, rhi::VertexAttribType::Float, 0},
        };
        rhi::PipelineHandle pipe = make_pipeline(
            *device, kTestTextureVertexShader, kTestTextureFragmentShader,
            attrs, 2, static_cast<u32>(sizeof(FullscreenVertex)),
            false, false, false, false);
        bool setup_ok = fb8 != kInvalidHandle && fbf != kInvalidHandle && pipe != kInvalidHandle;
        v.check(setup_ok, "texture format test targets/pipeline created");

        // RGTC1
        std::vector<u8> rgtc1;
        generate_rgtc1_test_pixels(rgtc1, 64, 128, 192, 255);
        rhi::TextureDesc td{};
        td.width = 8;
        td.height = 8;
        td.format = rhi::TextureFormat::RGTC1_RED;
        td.min_filter = rhi::TextureFilter::Nearest;
        td.mag_filter = rhi::TextureFilter::Nearest;
        td.wrap_u = rhi::TextureWrap::ClampToEdge;
        td.wrap_v = rhi::TextureWrap::ClampToEdge;
        td.data = rgtc1.data();
        rhi::TextureHandle t1 = setup_ok ? device->create_texture(td) : kInvalidHandle;
        v.check(t1 != kInvalidHandle, "RGTC1 compressed texture created");
        if (setup_ok && t1 != kInvalidHandle) {
            const f32 uvs[4][2] = {{0.25f, 0.25f}, {0.75f, 0.25f}, {0.25f, 0.75f}, {0.75f, 0.75f}};
            const u8 expect[4] = {64, 128, 192, 255};
            bool ok_all = true;
            for (int i = 0; i < 4; ++i) {
                draw_texture_sample(*device, pipe, scene.fullscreen_vbo, fb8, 16, 16, t1,
                                    kInvalidHandle, uvs[i][0], uvs[i][1]);
                u8 px[4] = {};
                const bool rok = read_pixel_u8(*device, fb8, 8, 8, px);
                if (!rok || std::abs(static_cast<int>(px[0]) - expect[i]) > 2 || px[1] > 2 ||
                    px[2] > 2 || px[3] < 253) {
                    ok_all = false;
                }
            }
            v.check(ok_all, "RGTC1 compressed blocks sample 64/128/192/255");
            device->destroy_texture(t1);
        }

        // RGTC2
        const u8 rg[4][2] = {{64, 192}, {128, 64}, {192, 128}, {255, 255}};
        std::vector<u8> rgtc2;
        generate_rgtc2_test_pixels(rgtc2, rg);
        td = rhi::TextureDesc{};
        td.width = 8;
        td.height = 8;
        td.format = rhi::TextureFormat::RGTC2_RG;
        td.min_filter = rhi::TextureFilter::Nearest;
        td.mag_filter = rhi::TextureFilter::Nearest;
        td.wrap_u = rhi::TextureWrap::ClampToEdge;
        td.wrap_v = rhi::TextureWrap::ClampToEdge;
        td.data = rgtc2.data();
        rhi::TextureHandle t2 = setup_ok ? device->create_texture(td) : kInvalidHandle;
        v.check(t2 != kInvalidHandle, "RGTC2 compressed texture created");
        if (setup_ok && t2 != kInvalidHandle) {
            const f32 uvs[4][2] = {{0.25f, 0.25f}, {0.75f, 0.25f}, {0.25f, 0.75f}, {0.75f, 0.75f}};
            bool ok_all = true;
            for (int i = 0; i < 4; ++i) {
                draw_texture_sample(*device, pipe, scene.fullscreen_vbo, fb8, 16, 16, t2,
                                    kInvalidHandle, uvs[i][0], uvs[i][1]);
                u8 px[4] = {};
                const bool rok = read_pixel_u8(*device, fb8, 8, 8, px);
                if (!rok || std::abs(static_cast<int>(px[0]) - rg[i][0]) > 2 ||
                    std::abs(static_cast<int>(px[1]) - rg[i][1]) > 2 || px[2] > 2 || px[3] < 253) {
                    ok_all = false;
                }
            }
            v.check(ok_all, "RGTC2 compressed blocks sample red/green channels");
            device->destroy_texture(t2);
        }

        // BC7 / ASTC 4x4：按 GL 扩展能力查询，不支持时明确拒绝，支持时上传并采样
        v.check(device->supports_texture_format(rhi::TextureFormat::RGBA8),
                "supports_texture_format RGBA8 true");
        std::vector<u8> bc7_tex(4 * 16, 0);
        {
            u8 blk[16] = {};
            u32 pos = 0;
            auto put = [&](u32 val, u32 n) {
                for (u32 i = 0; i < n; ++i) {
                    if ((val >> i) & 1u) {
                        blk[(pos + i) >> 3] |= static_cast<u8>(1u << ((pos + i) & 7u));
                    }
                }
                pos += n;
            };
            put(1u << 6, 7);
            put(32, 7); put(32, 7);
            put(64, 7); put(64, 7);
            put(96, 7); put(96, 7);
            put(127, 7); put(127, 7);
            put(0, 1); put(0, 1);
            put(0, 3);
            for (int i = 0; i < 15; ++i) put(0, 4);
            for (int b = 0; b < 4; ++b) std::memcpy(bc7_tex.data() + b * 16, blk, 16);
        }
        std::vector<u8> astc_tex(4 * 16, 0);
        {
            const u8 blk[16] = {0xFC, 0xFD, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                64, 64, 128, 128, 192, 192, 255, 255};
            for (int b = 0; b < 4; ++b) std::memcpy(astc_tex.data() + b * 16, blk, 16);
        }
        const bool bc7_avail = device->supports_texture_format(rhi::TextureFormat::BC7_RGBA);
        if (!bc7_avail) {
            log(LogLevel::Info,
                "[verify] expected error case: BC7 texture rejected without BPTC extension");
        }
        td = rhi::TextureDesc{};
        td.width = 8;
        td.height = 8;
        td.format = rhi::TextureFormat::BC7_RGBA;
        td.min_filter = rhi::TextureFilter::Nearest;
        td.mag_filter = rhi::TextureFilter::Nearest;
        td.wrap_u = rhi::TextureWrap::ClampToEdge;
        td.wrap_v = rhi::TextureWrap::ClampToEdge;
        td.data = bc7_tex.data();
        rhi::TextureHandle tbc7 = setup_ok ? device->create_texture(td) : kInvalidHandle;
        if (bc7_avail) {
            v.check(tbc7 != kInvalidHandle, "BC7_RGBA compressed texture created when BPTC available");
            if (tbc7 != kInvalidHandle) {
                draw_texture_sample(*device, pipe, scene.fullscreen_vbo, fb8, 16, 16, tbc7,
                                    kInvalidHandle, 0.5f, 0.5f);
                u8 px[4] = {};
                const bool rok = read_pixel_u8(*device, fb8, 8, 8, px);
                v.check(rok && std::abs(static_cast<int>(px[0]) - 64) <= 2 &&
                            std::abs(static_cast<int>(px[1]) - 128) <= 2 &&
                            std::abs(static_cast<int>(px[2]) - 192) <= 2 &&
                            std::abs(static_cast<int>(px[3]) - 254) <= 2,
                        "BC7_RGBA solid block samples expected color");
                device->destroy_texture(tbc7);
            }
        } else {
            v.check(tbc7 == kInvalidHandle, "BC7_RGBA rejected explicitly when BPTC unavailable");
            td.cpu_decode = cpu_decode_bc7_cb;
            rhi::TextureHandle tbc7_cpu = setup_ok ? device->create_texture(td) : kInvalidHandle;
            v.check(tbc7_cpu != kInvalidHandle, "BC7_RGBA CPU fallback texture created");
            if (setup_ok && tbc7_cpu != kInvalidHandle) {
                draw_texture_sample(*device, pipe, scene.fullscreen_vbo, fb8, 16, 16, tbc7_cpu,
                                    kInvalidHandle, 0.5f, 0.5f);
                u8 px[4] = {};
                const bool rok = read_pixel_u8(*device, fb8, 8, 8, px);
                v.check(rok && std::abs(static_cast<int>(px[0]) - 64) <= 2 &&
                            std::abs(static_cast<int>(px[1]) - 128) <= 2 &&
                            std::abs(static_cast<int>(px[2]) - 192) <= 2 &&
                            std::abs(static_cast<int>(px[3]) - 254) <= 2,
                        "BC7_RGBA CPU fallback samples expected color");
                device->destroy_texture(tbc7_cpu);
            }
            td.cpu_decode = nullptr;
        }
        const bool astc_avail =
            device->supports_texture_format(rhi::TextureFormat::ASTC_4x4_RGBA);
        if (!astc_avail) {
            log(LogLevel::Info,
                "[verify] expected error case: ASTC texture rejected without ASTC LDR extension");
        }
        td.format = rhi::TextureFormat::ASTC_4x4_RGBA;
        td.data = astc_tex.data();
        rhi::TextureHandle tastc = setup_ok ? device->create_texture(td) : kInvalidHandle;
        if (astc_avail) {
            v.check(tastc != kInvalidHandle,
                    "ASTC_4x4_RGBA compressed texture created when ASTC LDR available");
            if (tastc != kInvalidHandle) {
                draw_texture_sample(*device, pipe, scene.fullscreen_vbo, fb8, 16, 16, tastc,
                                    kInvalidHandle, 0.5f, 0.5f);
                u8 px[4] = {};
                const bool rok = read_pixel_u8(*device, fb8, 8, 8, px);
                v.check(rok && std::abs(static_cast<int>(px[0]) - 64) <= 2 &&
                            std::abs(static_cast<int>(px[1]) - 128) <= 2 &&
                            std::abs(static_cast<int>(px[2]) - 192) <= 2 &&
                            std::abs(static_cast<int>(px[3]) - 255) <= 2,
                        "ASTC_4x4_RGBA void-extent block samples expected color");
                device->destroy_texture(tastc);
            }
        } else {
            v.check(tastc == kInvalidHandle,
                    "ASTC_4x4_RGBA rejected explicitly when ASTC LDR unavailable");
            td.cpu_decode = cpu_decode_astc_cb;
            rhi::TextureHandle tastc_cpu = setup_ok ? device->create_texture(td) : kInvalidHandle;
            v.check(tastc_cpu != kInvalidHandle, "ASTC_4x4_RGBA CPU fallback texture created");
            if (setup_ok && tastc_cpu != kInvalidHandle) {
                draw_texture_sample(*device, pipe, scene.fullscreen_vbo, fb8, 16, 16, tastc_cpu,
                                    kInvalidHandle, 0.5f, 0.5f);
                u8 px[4] = {};
                const bool rok = read_pixel_u8(*device, fb8, 8, 8, px);
                v.check(rok && std::abs(static_cast<int>(px[0]) - 64) <= 2 &&
                            std::abs(static_cast<int>(px[1]) - 128) <= 2 &&
                            std::abs(static_cast<int>(px[2]) - 192) <= 2 &&
                            std::abs(static_cast<int>(px[3]) - 255) <= 2,
                        "ASTC_4x4_RGBA CPU fallback samples expected color");
                device->destroy_texture(tastc_cpu);
            }
            td.cpu_decode = nullptr;
        }

        // 负例：压缩纹理空数据 / 非 4 倍数尺寸
        log(LogLevel::Info, "[verify] expected error case: compressed texture null data / bad size");
        td = rhi::TextureDesc{};
        td.width = 8;
        td.height = 8;
        td.format = rhi::TextureFormat::RGTC1_RED;
        td.data = nullptr;
        v.check(device->create_texture(td) == kInvalidHandle,
                "create_texture rejects compressed format with null data");
        td.data = rgtc1.data();
        td.width = 6;
        td.height = 8;
        v.check(device->create_texture(td) == kInvalidHandle,
                "create_texture rejects compressed format non-multiple-of-4 size");

        // RGBA32F 浮点纹理上传 + 采样 + RGBA32F FBO 浮点回读
        const f32 float_px[2 * 2 * 4] = {
            0.25f, 0.5f, 0.75f, 1.0f,    1.25f, 0.0f, 0.5f, 1.0f,
            0.0f, 1.0f, 0.0f, 1.0f,      2.0f, 0.5f, 0.25f, 1.0f,
        };
        td = rhi::TextureDesc{};
        td.width = 2;
        td.height = 2;
        td.format = rhi::TextureFormat::RGBA32F;
        td.min_filter = rhi::TextureFilter::Nearest;
        td.mag_filter = rhi::TextureFilter::Nearest;
        td.wrap_u = rhi::TextureWrap::ClampToEdge;
        td.wrap_v = rhi::TextureWrap::ClampToEdge;
        td.data = float_px;
        rhi::TextureHandle tf = setup_ok ? device->create_texture(td) : kInvalidHandle;
        v.check(tf != kInvalidHandle, "RGBA32F float texture created");
        if (setup_ok && tf != kInvalidHandle) {
            draw_texture_sample(*device, pipe, scene.fullscreen_vbo, fbf, 8, 8, tf,
                                kInvalidHandle, 0.75f, 0.25f);
            f32 px[4] = {};
            const bool rok = read_pixel_f32(*device, fbf, 4, 4, px);
            log(LogLevel::Info, "[verify] RGBA32F sample: %.3f %.3f %.3f %.3f",
                px[0], px[1], px[2], px[3]);
            v.check(rok && std::fabs(px[0] - 1.25f) < 1e-3f && std::fabs(px[1] - 0.0f) < 1e-3f &&
                        std::fabs(px[2] - 0.5f) < 1e-3f && std::fabs(px[3] - 1.0f) < 1e-3f,
                    "RGBA32F float texture upload/sample preserves 1.25 via float FBO readback");
            device->destroy_texture(tf);
        }

        // RGBA16F 浮点纹理上传 + 采样
        const f32 half_px[2 * 2 * 4] = {
            0.5f, 0.25f, 0.125f, 1.0f,  0.75f, 0.5f, 0.25f, 1.0f,
            0.25f, 0.75f, 0.5f, 1.0f,   1.0f, 1.0f, 1.0f, 1.0f,
        };
        td = rhi::TextureDesc{};
        td.width = 2;
        td.height = 2;
        td.format = rhi::TextureFormat::RGBA16F;
        td.min_filter = rhi::TextureFilter::Nearest;
        td.mag_filter = rhi::TextureFilter::Nearest;
        td.wrap_u = rhi::TextureWrap::ClampToEdge;
        td.wrap_v = rhi::TextureWrap::ClampToEdge;
        td.data = half_px;
        rhi::TextureHandle th = setup_ok ? device->create_texture(td) : kInvalidHandle;
        v.check(th != kInvalidHandle, "RGBA16F float texture created");
        if (setup_ok && th != kInvalidHandle) {
            draw_texture_sample(*device, pipe, scene.fullscreen_vbo, fbf, 8, 8, th,
                                kInvalidHandle, 0.75f, 0.25f);
            f32 px[4] = {};
            const bool rok = read_pixel_f32(*device, fbf, 4, 4, px);
            v.check(rok && std::fabs(px[0] - 0.75f) < 2e-3f && std::fabs(px[1] - 0.5f) < 2e-3f &&
                        std::fabs(px[2] - 0.25f) < 2e-3f && std::fabs(px[3] - 1.0f) < 2e-3f,
                    "RGBA16F float texture upload/sample matches");
            device->destroy_texture(th);
        }

        if (pipe != kInvalidHandle) device->destroy_pipeline(pipe);
        if (fbf != kInvalidHandle) device->destroy_framebuffer(fbf);
        if (fb8 != kInvalidHandle) device->destroy_framebuffer(fb8);
    }

    // ---- 6) MSAA 4x 边缘抗锯齿 + 解析 + 负例 ----
    {
        rhi::FramebufferDesc msaa_desc{};
        msaa_desc.width = 64;
        msaa_desc.height = 64;
        msaa_desc.color_format = rhi::TextureFormat::RGBA8;
        msaa_desc.depth = false;
        msaa_desc.samples = 4;
        rhi::FramebufferHandle msaa_fb = device->create_framebuffer(msaa_desc);
        rhi::FramebufferDesc plain_desc = msaa_desc;
        plain_desc.samples = 1;
        rhi::FramebufferHandle resolve_fb = device->create_framebuffer(plain_desc);
        rhi::FramebufferHandle plain_fb = device->create_framebuffer(plain_desc);
        const f32 tri[6] = {-1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f};
        rhi::BufferDesc vb_desc{rhi::BufferType::Vertex, rhi::BufferUsage::Static,
                                static_cast<u32>(sizeof(tri))};
        rhi::BufferHandle vbo = device->create_buffer(vb_desc, tri);
        const rhi::VertexAttribute attrs[1] = {{0, 2, 0, rhi::VertexAttribType::Float, 0}};
        rhi::PipelineHandle pipe = make_pipeline(
            *device, kTestSolidVertexShader, kTestSolidFragmentShader,
            attrs, 1, 8, false, false, false, false);
        bool setup_ok = msaa_fb != kInvalidHandle && resolve_fb != kInvalidHandle &&
                        plain_fb != kInvalidHandle && vbo != kInvalidHandle && pipe != kInvalidHandle;
        v.check(setup_ok, "MSAA framebuffers + solid pipeline created");
        if (setup_ok) {
            log(LogLevel::Info, "[verify] expected error case: framebuffer_color_texture on MSAA target");
            v.check(device->framebuffer_color_texture(msaa_fb) == kInvalidHandle,
                    "MSAA framebuffer has no color texture handle");
            const rhi::FramebufferHandle targets[2] = {msaa_fb, plain_fb};
            for (int i = 0; i < 2; ++i) {
                device->bind_framebuffer(targets[i]);
                device->set_viewport(0, 0, 64, 64);
                device->clear(0.0f, 0.0f, 0.0f, 1.0f);
                device->bind_pipeline(pipe);
                device->bind_vertex_buffer(vbo);
                device->set_uniform_vec4(pipe, "uColor", 1.0f, 0.0f, 0.0f, 1.0f);
                device->draw(rhi::PrimitiveType::Triangles, 3);
            }
            device->bind_framebuffer(kInvalidHandle);
            log(LogLevel::Info, "[verify] expected error case: resolve_framebuffer invalid usage");
            v.check(!device->resolve_framebuffer(resolve_fb, resolve_fb),
                    "resolve_framebuffer rejects non-MSAA source");
            v.check(!device->resolve_framebuffer(msaa_fb, msaa_fb),
                    "resolve_framebuffer rejects MSAA destination");
            const bool resolved = device->resolve_framebuffer(msaa_fb, resolve_fb);
            v.check(resolved, "resolve_framebuffer blits MSAA 4x color to single-sampled target");
            std::vector<u8> msaa_px(64 * 64 * 4, 0);
            std::vector<u8> plain_px(64 * 64 * 4, 0);
            device->bind_framebuffer(resolve_fb);
            const bool r_msaa = device->read_pixels(0, 0, 64, 64, msaa_px.data(), 64 * 64 * 4);
            device->bind_framebuffer(plain_fb);
            const bool r_plain = device->read_pixels(0, 0, 64, 64, plain_px.data(), 64 * 64 * 4);
            device->bind_framebuffer(kInvalidHandle);
            u32 partial_msaa = 0;
            u32 partial_plain = 0;
            for (std::size_t i = 0; i < 64u * 64u; ++i) {
                const u8 r_a = msaa_px[i * 4];
                const u8 r_p = plain_px[i * 4];
                if (r_a > 8 && r_a < 247) ++partial_msaa;
                if (r_p > 8 && r_p < 247) ++partial_plain;
            }
            log(LogLevel::Info, "[verify] MSAA edge intermediate pixels: msaa4x=%u plain=%u",
                static_cast<unsigned>(partial_msaa), static_cast<unsigned>(partial_plain));
            v.check(r_msaa && r_plain && partial_msaa > 8 && partial_plain == 0,
                    "MSAA 4x resolve produces antialiased edge pixels vs non-MSAA");
            u8 center[4] = {};
            u8 corner[4] = {};
            read_pixel_u8(*device, resolve_fb, 8, 8, center);
            read_pixel_u8(*device, resolve_fb, 60, 60, corner);
            v.check(center[0] > 240 && corner[0] == 0,
                    "MSAA resolved content matches triangle coverage");
        }
        if (pipe != kInvalidHandle) device->destroy_pipeline(pipe);
        if (vbo != kInvalidHandle) device->destroy_buffer(vbo);
        if (plain_fb != kInvalidHandle) device->destroy_framebuffer(plain_fb);
        if (resolve_fb != kInvalidHandle) device->destroy_framebuffer(resolve_fb);
        if (msaa_fb != kInvalidHandle) device->destroy_framebuffer(msaa_fb);
    }

    // ---- 7) RHI 负例（含不完整 FBO 强制失败分支、非法采样数、非法属性布局） ----
    u8 dummy[8] = {};
    const u32 cube_bytes = 24 * static_cast<u32>(sizeof(CubeVertex));

    log(LogLevel::Info, "[verify] expected error case: create_buffer zero size");
    rhi::BufferDesc zero_buf{};
    zero_buf.size_bytes = 0;
    v.check(device->create_buffer(zero_buf, nullptr) == kInvalidHandle,
            "create_buffer rejects zero size");

    log(LogLevel::Info, "[verify] expected error case: update_buffer out-of-bounds range");
    v.check(!device->update_buffer(scene.cube_vbo, dummy, cube_bytes, 16),
            "update_buffer rejects out-of-bounds range");

    log(LogLevel::Info, "[verify] expected error case: update_buffer null data");
    v.check(!device->update_buffer(scene.cube_vbo, nullptr, 4, 0),
            "update_buffer rejects null data");

    log(LogLevel::Info, "[verify] expected error case: read_pixels null/undersized output");
    v.check(!device->read_pixels(0, 0, 4, 4, nullptr, 64), "read_pixels rejects null output");
    v.check(!device->read_pixels(0, 0, 4, 4, dummy, 1), "read_pixels rejects undersized output");
    log(LogLevel::Info, "[verify] expected error case: read_pixels_f32 null/undersized output");
    f32 dummy_f[4] = {};
    v.check(!device->read_pixels_f32(0, 0, 4, 4, nullptr, 256),
            "read_pixels_f32 rejects null output");
    v.check(!device->read_pixels_f32(0, 0, 4, 4, dummy_f, 16),
            "read_pixels_f32 rejects undersized output");

    log(LogLevel::Info, "[verify] expected error case: create_texture zero/oversized");
    rhi::TextureDesc bad_tex{};
    bad_tex.width = 0;
    bad_tex.height = 4;
    v.check(device->create_texture(bad_tex) == kInvalidHandle,
            "create_texture rejects zero width");
    bad_tex.width = 100000;
    bad_tex.height = 1;
    v.check(device->create_texture(bad_tex) == kInvalidHandle,
            "create_texture rejects oversized texture");

    log(LogLevel::Info, "[verify] expected error case: invalid shader/pipeline handles");
    rhi::ShaderDesc bad_shader{};
    v.check(device->create_shader(bad_shader) == kInvalidHandle,
            "create_shader rejects empty source");
    rhi::PipelineDesc bad_pipe{};
    bad_pipe.vertex_shader = 9999;
    bad_pipe.fragment_shader = 9998;
    v.check(device->create_pipeline(bad_pipe) == kInvalidHandle,
            "create_pipeline rejects invalid shader handles");

    log(LogLevel::Info, "[verify] expected error case: invalid vertex attribute layouts");
    {
        rhi::ShaderDesc vs_desc{};
        vs_desc.stage = rhi::ShaderStage::Vertex;
        vs_desc.source = kTestSolidVertexShader;
        rhi::ShaderDesc fs_desc{};
        fs_desc.stage = rhi::ShaderStage::Fragment;
        fs_desc.source = kTestSolidFragmentShader;
        rhi::ShaderHandle vs = device->create_shader(vs_desc);
        rhi::ShaderHandle fs = device->create_shader(fs_desc);
        if (vs != kInvalidHandle && fs != kInvalidHandle) {
            rhi::PipelineDesc pd{};
            pd.vertex_shader = vs;
            pd.fragment_shader = fs;
            pd.stride_bytes = 16;
            const rhi::VertexAttribute bad_comp[1] = {
                {0, 5, 0, rhi::VertexAttribType::Float, 0}};
            pd.attributes = bad_comp;
            pd.attribute_count = 1;
            v.check(device->create_pipeline(pd) == kInvalidHandle,
                    "create_pipeline rejects attribute components > 4");

            const rhi::VertexAttribute bad_stride[1] = {
                {0, 4, 12, rhi::VertexAttribType::Float, 0}};
            pd.attributes = bad_stride;
            v.check(device->create_pipeline(pd) == kInvalidHandle,
                    "create_pipeline rejects attribute exceeding stride");

            const rhi::VertexAttribute bad_inst[1] = {
                {0, 4, 14, rhi::VertexAttribType::UByteNorm, 1}};
            pd.attributes = bad_inst;
            pd.stride_bytes = 16;
            pd.instance_stride_bytes = 16;
            v.check(device->create_pipeline(pd) == kInvalidHandle,
                    "create_pipeline rejects instanced attribute exceeding instance stride");

            const rhi::VertexAttribute bad_loc[1] = {
                {1000, 2, 0, rhi::VertexAttribType::Float, 0}};
            pd.attributes = bad_loc;
            pd.instance_stride_bytes = 0;
            v.check(device->create_pipeline(pd) == kInvalidHandle,
                    "create_pipeline rejects attribute location beyond max");
        }
        if (vs != kInvalidHandle) device->destroy_shader(vs);
        if (fs != kInvalidHandle) device->destroy_shader(fs);
    }

    log(LogLevel::Info, "[verify] expected error case: create_framebuffer zero size");
    rhi::FramebufferDesc bad_fb{};
    v.check(device->create_framebuffer(bad_fb) == kInvalidHandle,
            "create_framebuffer rejects zero size");

    log(LogLevel::Info, "[verify] expected error case: create_framebuffer invalid samples");
    rhi::FramebufferDesc bad_samples{};
    bad_samples.width = 32;
    bad_samples.height = 32;
    bad_samples.samples = 3;
    v.check(device->create_framebuffer(bad_samples) == kInvalidHandle,
            "create_framebuffer rejects unsupported sample count 3");
    bad_samples.samples = 100;
    v.check(device->create_framebuffer(bad_samples) == kInvalidHandle,
            "create_framebuffer rejects sample count beyond max");

    log(LogLevel::Info, "[verify] expected error case: forced incomplete framebuffer");
    rhi::FramebufferDesc inc_desc{};
    inc_desc.width = 64;
    inc_desc.height = 64;
    inc_desc.color_format = rhi::TextureFormat::RGBA8;
    inc_desc.depth = true;
    inc_desc.samples = 1;
    inc_desc.force_incomplete = true;
    v.check(device->create_framebuffer(inc_desc) == kInvalidHandle,
            "forced incomplete framebuffer fails through CheckFramebufferStatus branch");
    // 失败后绑定状态与后续渲染应保持正常
    device->bind_framebuffer(kInvalidHandle);
    v.check(render_frame(*device, scene, config, camera, win_w, win_h, 0.0f, nullptr),
            "rendering still works after incomplete framebuffer cleanup");

    // ---- 8) depth=false framebuffer 路径 ----
    rhi::FramebufferDesc nd_fb{};
    nd_fb.width = 64;
    nd_fb.height = 64;
    nd_fb.color_format = rhi::TextureFormat::RGBA8;
    nd_fb.depth = false;
    rhi::FramebufferHandle fb_no_depth = device->create_framebuffer(nd_fb);
    v.check(fb_no_depth != kInvalidHandle, "create_framebuffer depth=false succeeds");
    if (fb_no_depth != kInvalidHandle) {
        rhi::TextureHandle nd_tex = device->framebuffer_color_texture(fb_no_depth);
        v.check(nd_tex != kInvalidHandle, "depth=false framebuffer exposes color texture");
        device->bind_framebuffer(fb_no_depth);
        device->set_viewport(0, 0, 64, 64);
        device->clear(0.25f, 0.5f, 0.75f, 1.0f);
        u8 px[4] = {};
        const bool read_ok = device->read_pixels(32, 32, 1, 1, px, 4);
        const bool color_ok = read_ok &&
                              std::abs(static_cast<int>(px[0]) - 64) <= 2 &&
                              std::abs(static_cast<int>(px[1]) - 128) <= 2 &&
                              std::abs(static_cast<int>(px[2]) - 191) <= 2;
        v.check(color_ok, "depth=false framebuffer clear/readback matches");
        device->bind_framebuffer(kInvalidHandle);
        device->destroy_framebuffer(fb_no_depth);
    }
    device->bind_framebuffer(kInvalidHandle);

    // ---- 9) resize 离屏目标（samples=1 与 samples=4 两种路径） ----
    {
        bool resize_ok_all = true;
        f32 ratios[2] = {0.0f, 0.0f};
        const u32 sample_opts[2] = {1, 4};
        for (int i = 0; i < 2; ++i) {
            const bool resized = recreate_offscreen(*device, scene, 320, 200, sample_opts[i]);
            bool frame_r = false;
            bool read_r = false;
            if (resized) {
                frame_r = render_frame(*device, scene, config, camera, win_w, win_h, 0.0f, nullptr);
                if (frame_r) {
                    std::vector<u8> small_pixels(320u * 200u * 4u, 0);
                    device->bind_framebuffer(scene.hdr_framebuffer);
                    read_r = device->read_pixels(0, 0, 320, 200, small_pixels.data(),
                                                 static_cast<u32>(small_pixels.size()));
                    device->bind_framebuffer(kInvalidHandle);
                    if (read_r) {
                        const u8 clear_rgb[3] = {float_to_byte(config.clear_color[0]),
                                                 float_to_byte(config.clear_color[1]),
                                                 float_to_byte(config.clear_color[2])};
                        ratios[i] = non_clear_ratio(small_pixels, 320, 200, clear_rgb);
                    }
                }
            }
            const bool msaa_expected = sample_opts[i] > 1;
            const bool handle_ok = msaa_expected ? (scene.msaa_framebuffer != kInvalidHandle)
                                                 : (scene.msaa_framebuffer == kInvalidHandle);
            const bool ok_one = resized && frame_r && read_r && ratios[i] > 0.05f && handle_ok &&
                                scene.render_width == 320 && scene.render_height == 200 &&
                                scene.render_samples == sample_opts[i];
            if (!ok_one) resize_ok_all = false;
        }
        log(LogLevel::Info, "[verify] resize metrics: samples1_non_clear=%.3f samples4_non_clear=%.3f",
            ratios[0], ratios[1]);
        v.check(resize_ok_all,
                "recreate_offscreen renders/reads back at 320x200 for samples=1 and samples=4");
    }

    // ---- 10) 热重载（ALT 模块成功替换 / 非法模块保持旧配置 / 恢复重载 / 卸载） ----
    if (!runtime || script_path.empty() || alt_module_path.empty()) {
        log(LogLevel::Info, "[verify] hot reload checks skipped (--no-script mode)");
    } else {
        const std::string temp_src = platform::temp_file_path("octa_verify_hot", 1, ".dll");
        script::SceneRuntime hot_rt;
        script::SceneConfig hot_cfg;
        const bool copied = platform::copy_file(script_path, temp_src);
        const bool loaded = copied && hot_rt.load(temp_src.c_str(), bridge_path.c_str(), hot_cfg);
        v.check(loaded, "hot reload: temp copy of scene_module loads");
        if (loaded) {
            const bool init_cfg_ok = hot_cfg.title.find("M5") != std::string::npos &&
                                     std::fabs(hot_cfg.post_vignette - 0.65f) < 1e-3f &&
                                     std::fabs(hot_cfg.cube_speed - 0.8f) < 1e-3f &&
                                     hot_cfg.texture_cells == 5;
            v.check(init_cfg_ok, "hot reload: initial config matches scene.qot");
            script::FrameOutput fo0;
            const bool cb0 = hot_rt.invoke_frame(1.0, 0.016, 10, win_w, win_h, fo0);
            v.check(cb0 && std::fabs(fo0.cube_speed_multiplier - 1.26) < 1e-3 &&
                        fo0.has_vignette_override && std::fabs(fo0.vignette_override - 0.59) < 1e-3,
                    "hot reload: initial callback values match scene.qot");

            const bool copied_alt = platform::copy_file(alt_module_path, temp_src);
            const bool reloaded = hot_rt.reload_if_changed(hot_cfg);
            const bool alt_cfg_ok = hot_cfg.title.find("ALT") != std::string::npos &&
                                    std::fabs(hot_cfg.post_vignette - 0.25f) < 1e-3f &&
                                    std::fabs(hot_cfg.cube_speed - 1.6f) < 1e-3f &&
                                    hot_cfg.texture_cells == 8 &&
                                    std::fabs(hot_cfg.post_bloom - 0.4f) < 1e-3f &&
                                    std::fabs(hot_cfg.post_exposure - 0.9f) < 1e-3f;
            v.check(copied_alt && reloaded && hot_rt.reload_count() == 1 && alt_cfg_ok,
                    "hot reload: ALT module replaces config (title/vignette/speed/cells/bloom/exposure)");
            script::FrameOutput fo_alt;
            const bool cb_alt = hot_rt.invoke_frame(2.0, 0.016, 10, win_w, win_h, fo_alt);
            v.check(cb_alt && std::fabs(fo_alt.cube_speed_multiplier - 3.02) < 1e-3 &&
                        fo_alt.has_vignette_override && std::fabs(fo_alt.vignette_override - 0.21) < 1e-3,
                    "hot reload: ALT callback returns 3.02 / overrides vignette 0.21");

            // 写入非法模块文件：重载失败，旧模块与旧配置保留
            {
                std::FILE *f = std::fopen(temp_src.c_str(), "wb");
                if (f) {
                    std::fputs("this is not a valid qot module dll", f);
                    std::fclose(f);
                }
            }
            const bool bad_reload = hot_rt.reload_if_changed(hot_cfg);
            v.check(!bad_reload && hot_rt.reload_count() == 1 && hot_rt.loaded() &&
                        hot_cfg.title.find("ALT") != std::string::npos &&
                        std::fabs(hot_cfg.post_vignette - 0.25f) < 1e-3f,
                    "hot reload: invalid module rejected, previous module/config kept");

            const bool copied_alt2 = platform::copy_file(alt_module_path, temp_src);
            const bool reloaded2 = hot_rt.reload_if_changed(hot_cfg);
            v.check(copied_alt2 && reloaded2 && hot_rt.reload_count() == 2,
                    "hot reload: recovery reload succeeds after valid module restored");
            script::FrameOutput fo_rec;
            const bool cb_rec = hot_rt.invoke_frame(2.0, 0.016, 10, win_w, win_h, fo_rec);
            v.check(cb_rec && std::fabs(fo_rec.cube_speed_multiplier - 3.02) < 1e-3,
                    "hot reload: frame callback works after recovery");
        }
        hot_rt.unload();
        platform::remove_file(temp_src);
        v.check(!hot_rt.loaded(), "hot reload: unload releases module and temp copy");
    }

    // ---- M6-3 / M7-2：VFS(zip/gzip) + WIC/TGA + OBJ/VSlot + ResourceRegistry ----
    {
        const std::string assets_dir = assets_root;
        std::vector<u8> png_bytes, obj_bytes;
        v.check(resource::Vfs().mount_count() == 0, "vfs: fresh instance has zero mounts");
        resource::Vfs vfs;
        v.check(vfs.add_dir(assets_dir), "vfs: mount assets directory");
        v.check(vfs.read_file("textures/checker.png", png_bytes) &&
                    vfs.read_file("models/cube.obj", obj_bytes),
                "vfs: read PNG and OBJ from directory mount");
        v.check(vfs.exists("textures/checker.png") &&
                    resource::normalize_virtual_path("a/../b\\c.png") == "b/c.png" &&
                    !vfs.exists("../../ etc/passwd"),
                "vfs: exists and virtual path normalization");
        auto files = vfs.list_files("models/");
        v.check(!files.empty() && files[0] == "models/cube.obj",
                "vfs: list_files with prefix");

        resource::ImageData png_img;
        v.check(resource::decode_image(png_bytes, "checker.png", png_img) &&
                    png_img.width == 8 && png_img.height == 8 && png_img.channels == 4,
                "image: WIC decodes 8x8 PNG to RGBA8 (bottom-up)");
        if (png_img.valid()) {
            const u8 *p00 = png_img.data.data();
            v.check(p00[0] == 32 && p00[1] == 220 && p00[2] == 64 && p00[3] == 255,
                    "image: PNG bottom-up first texel (32,220,64,255)");
        }
        std::vector<u8> tga_bytes;
        v.check(resource::encode_tga(png_img, tga_bytes),
                "image: encode RGBA8 to 32-bit TGA");
        resource::ImageData tga_img;
        v.check(resource::decode_image(tga_bytes, "roundtrip.tga", tga_img) &&
                    tga_img.data == png_img.data,
                "image: TGA decode round-trip matches PNG pixels byte-for-byte");

        // 8-bit 灰度未压缩 TGA（4x2）与 RLE 24-bit TGA（2x2）
        std::vector<u8> gray_tga(18 + 8, 0);
        gray_tga[2] = 3; gray_tga[12] = 4; gray_tga[14] = 2; gray_tga[16] = 8;
        gray_tga[17] = 0x20;  // 顶向下，解码器需翻转为自底向上
        for (int i = 0; i < 8; ++i) gray_tga[18 + i] = static_cast<u8>(i * 30);
        resource::ImageData gray_img;
        v.check(resource::decode_image(gray_tga, "gray.tga", gray_img) &&
                    gray_img.width == 4 && gray_img.height == 2 &&
                    gray_img.data[0] == 120 && gray_img.data[16] == 0 &&
                    gray_img.data[3] == 255,
                "image: grayscale TGA promoted to RGBA8 (bottom-up)");
        std::vector<u8> rle_tga = {0, 0, 10, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                   2, 0, 2, 0, 24, 0,
                                   0x81, 10, 20, 30, 0x81, 10, 20, 30};
        resource::ImageData rle_img;
        v.check(resource::decode_image(rle_tga, "rle.tga", rle_img) &&
                    rle_img.width == 2 && rle_img.height == 2 &&
                    rle_img.data[0] == 30 && rle_img.data[1] == 20 && rle_img.data[2] == 10,
                "image: RLE 24-bit TGA decodes BGR to RGBA8");
        resource::ImageData bad_img;
        std::vector<u8> corrupt = png_bytes;
        if (corrupt.size() > 20) corrupt[15] ^= 0xFF;
        v.check(!resource::decode_image({}, "empty.png", bad_img) &&
                    !resource::decode_image(corrupt, "corrupt.png", bad_img),
                "image: empty and corrupted data rejected");
        std::vector<u8> huge_tga(18, 0);
        huge_tga[2] = 2; huge_tga[12] = 0xFF; huge_tga[13] = 0x1F;
        huge_tga[14] = 0xFF; huge_tga[15] = 0x1F; huge_tga[16] = 32;
        v.check(!resource::decode_image(huge_tga, "huge.tga", bad_img),
                "image: dimensions beyond 4096 rejected");

        std::vector<ZipTestEntry> zentries;
        zentries.push_back({"textures/checker.png", png_bytes, true, false});
        zentries.push_back({"models/cube.obj", obj_bytes, false, false});
        const std::string zip_path = platform::temp_file_path("octa_vfs_test", 1, ".zip");
        std::vector<u8> zip_data;
        v.check(build_test_zip(zentries, zip_data), "vfs: built deflate+store zip fixture");
        {
            std::ofstream f(zip_path, std::ios::binary);
            f.write(reinterpret_cast<const char *>(zip_data.data()),
                    static_cast<std::streamsize>(zip_data.size()));
        }
        resource::Vfs zip_vfs;
        v.check(zip_vfs.add_zip(zip_path), "vfs: mount zip package");
        std::vector<u8> zip_png, zip_obj;
        std::string zip_resolved;
        v.check(zip_vfs.read_file("textures/checker.png", zip_png, &zip_resolved) &&
                    zip_png == png_bytes && zip_resolved.find('!') != std::string::npos,
                "vfs: zip deflate entry matches original PNG bytes");
        v.check(zip_vfs.read_file("models/cube.obj", zip_obj) && zip_obj == obj_bytes,
                "vfs: zip store entry matches original OBJ bytes");
        std::vector<ZipTestEntry> bad_entries = {
            {"textures/checker.png", png_bytes, true, true}};
        std::vector<u8> bad_zip_data;
        const std::string bad_zip_path = platform::temp_file_path("octa_vfs_bad", 1, ".zip");
        build_test_zip(bad_entries, bad_zip_data);
        {
            std::ofstream f(bad_zip_path, std::ios::binary);
            f.write(reinterpret_cast<const char *>(bad_zip_data.data()),
                    static_cast<std::streamsize>(bad_zip_data.size()));
        }
        resource::Vfs bad_zip_vfs;
        std::vector<u8> ignored;
        v.check(bad_zip_vfs.add_zip(bad_zip_path) &&
                    !bad_zip_vfs.read_file("textures/checker.png", ignored),
                "vfs: zip CRC mismatch rejected");
        platform::remove_file(zip_path);
        platform::remove_file(bad_zip_path);

        std::vector<u8> gz_data;
        const std::string gz_path = platform::temp_file_path("octa_vfs_test", 1, ".gz");
        v.check(build_test_gzip(tga_bytes, gz_data), "vfs: built gzip fixture");
        {
            std::ofstream f(gz_path, std::ios::binary);
            f.write(reinterpret_cast<const char *>(gz_data.data()),
                    static_cast<std::streamsize>(gz_data.size()));
        }
        resource::Vfs gz_vfs;
        std::vector<u8> gz_out;
        v.check(gz_vfs.add_gz(gz_path, "textures/gz_test.tga") &&
                    gz_vfs.read_file("textures/gz_test.tga", gz_out) &&
                    gz_out == tga_bytes,
                "vfs: gzip mount virtual file matches original TGA bytes");
        gz_data[gz_data.size() - 5] ^= 0xFF;
        {
            std::ofstream f(gz_path, std::ios::binary);
            f.write(reinterpret_cast<const char *>(gz_data.data()),
                    static_cast<std::streamsize>(gz_data.size()));
        }
        resource::Vfs bad_gz_vfs;
        v.check(!bad_gz_vfs.add_gz(gz_path, "textures/bad.tga"),
                "vfs: gzip CRC mismatch rejected");
        platform::remove_file(gz_path);

        resource::MeshData cube_mesh;
        const bool obj_ok = resource::load_obj_file("models/cube.obj", vfs, cube_mesh);
        log(LogLevel::Info, "[verify] obj stats: ok=%d verts=%zu indices=%zu vslots=%zu submeshes=%zu",
            obj_ok ? 1 : 0, cube_mesh.vertices.size(), cube_mesh.indices.size(),
            cube_mesh.vslots.size(), cube_mesh.submeshes.size());
        v.check(obj_ok && cube_mesh.vertices.size() == 24 && cube_mesh.indices.size() == 36 &&
                    cube_mesh.vslots.size() == 2 && cube_mesh.submeshes.size() == 2,
                "obj: cube parsed with 24 verts, 36 indices, 2 VSlots/submeshes");
        v.check(cube_mesh.bounds.lo.x >= -0.501f && cube_mesh.bounds.hi.x <= 0.501f,
                "obj: bounds computed from vertices");
        world::BihMeshView cmv;
        cmv.vertices = reinterpret_cast<const u8 *>(cube_mesh.vertices.data());
        cmv.vertex_stride = sizeof(resource::ObjVertex);
        cmv.pos_offset = static_cast<u32>(offsetof(resource::ObjVertex, pos));
        cmv.indices = cube_mesh.indices.data();
        cmv.tri_count = static_cast<u32>(cube_mesh.indices.size() / 3);
        world::Bih cube_bih;
        world::BihHit chit;
        v.check(cube_bih.build(cmv) &&
                    cube_bih.raycast(cmv, {{0, 0, 5}, {0, 0, -1}}, 20.0f,
                                     world::BihCull::None, chit) &&
                    std::fabs(chit.dist - 4.5f) < 1e-3f,
                "obj: BIH hits front face at z=+0.5");
        v.check(!cube_bih.raycast(cmv, {{5, 5, 5}, {1, 0, 0}}, 20.0f,
                                  world::BihCull::None, chit),
                "obj: BIH misses outside ray");

        const std::string hot_dir = platform::temp_dir();
        resource::Vfs reg_vfs;
        v.check(reg_vfs.add_dir(hot_dir) && reg_vfs.add_dir(assets_dir),
                "resource: mount writable temp override + assets");
        resource::ResourceRegistry reg(*device, reg_vfs);
        const resource::TextureResource *tex = reg.get_or_load_texture(
            "checker", "textures/checker.png", rhi::TextureFilter::Nearest,
            rhi::TextureFilter::Nearest, rhi::TextureWrap::ClampToEdge,
            rhi::TextureWrap::ClampToEdge);
        v.check(tex && !tex->placeholder && tex->handle != kInvalidHandle &&
                    tex->image.width == 8,
                "resource: WIC PNG uploaded via ResourceRegistry");
        const resource::TextureResource *missing = reg.get_or_load_texture(
            "missing", "textures/does_not_exist.png");
        v.check(missing && missing->placeholder &&
                    missing->handle == reg.placeholder_texture(),
                "resource: missing texture falls back to placeholder");
        const resource::MeshResource *mesh_res = reg.get_or_load_mesh("cube", "models/cube.obj");
        v.check(mesh_res && mesh_res->vbo != kInvalidHandle &&
                    mesh_res->ibo != kInvalidHandle && mesh_res->bih.valid() &&
                    mesh_res->cpu.submeshes.size() == 2,
                "resource: OBJ uploaded to VBO/IBO with BIH and 2 VSlots");
        resource::VSlot vs;
        vs.name = "mat_front";
        vs.texture = "textures/checker.png";
        vs.emissive = 2.0f;
        const resource::MaterialResource *mat = reg.get_or_load_material("mat_front", vs);
        v.check(mat && mat->texture == reg.find_texture(vs.texture)->handle &&
                    std::fabs(mat->slot.emissive - 2.0f) < 1e-5f,
                "resource: VSlot material resolves texture reference");

        const rhi::VertexAttribute tex_attrs[2] = {
            {0, 2, 0, rhi::VertexAttribType::Float, 0},
            {1, 2, 8, rhi::VertexAttribType::Float, 0},
        };
        rhi::PipelineHandle tex_pipe = make_pipeline(*device, kTestTextureVertexShader,
            kTestTextureFragmentShader, tex_attrs, 2,
            static_cast<u32>(sizeof(FullscreenVertex)), false, false, false, false);
        rhi::FramebufferDesc tex_fd{};
        tex_fd.width = 8;
        tex_fd.height = 8;
        tex_fd.color_format = rhi::TextureFormat::RGBA8;
        tex_fd.depth = false;
        tex_fd.samples = 1;
        rhi::FramebufferHandle tex_fbo = device->create_framebuffer(tex_fd);
        std::vector<u8> sample(8 * 8 * 4);
        if (tex_pipe != kInvalidHandle && tex_fbo != kInvalidHandle &&
            draw_texture_sample(*device, tex_pipe, scene.fullscreen_vbo, tex_fbo,
                                8, 8, tex->handle, kInvalidHandle, 0.0625f, 0.0625f)) {
            device->bind_framebuffer(tex_fbo);
            v.check(device->read_pixels(0, 0, 1, 1, sample.data(), sample.size()) &&
                        sample[0] == 32 && sample[1] == 220 && sample[2] == 64,
                    "resource: uploaded PNG pixels match WIC decode via GL readback");
            device->bind_framebuffer(kInvalidHandle);
        } else {
            v.check(false, "resource: uploaded PNG pixels match WIC decode via GL readback");
        }
        device->destroy_framebuffer(tex_fbo);
        device->destroy_pipeline(tex_pipe);

        // 运行中改写 TGA → poll_changes 重载 → 写入坏文件保持旧句柄
        const std::string hot_vpath = "textures/octa_hot.tga";
        std::string hot_disk;
        resource::ImageData hot_img;
        hot_img.width = 2; hot_img.height = 2; hot_img.channels = 4; hot_img.pitch = 8;
        hot_img.data.assign(16, 0);
        for (int i = 0; i < 4; ++i) {
            hot_img.data[i * 4 + 0] = 200;
            hot_img.data[i * 4 + 1] = 10;
            hot_img.data[i * 4 + 2] = 20;
            hot_img.data[i * 4 + 3] = 255;
        }
        std::vector<u8> hot_tga;
        resource::encode_tga(hot_img, hot_tga);
        v.check(reg_vfs.write_file(hot_vpath, hot_tga, &hot_disk),
                "resource: wrote hot-reload TGA to writable override mount");
        const resource::TextureResource *hot_res = reg.get_or_load_texture(
            "octa_hot", hot_vpath, rhi::TextureFilter::Nearest, rhi::TextureFilter::Nearest,
            rhi::TextureWrap::ClampToEdge, rhi::TextureWrap::ClampToEdge);
        const rhi::TextureHandle hot_handle = hot_res->handle;
        hot_img.data[0] = 17;
        std::vector<u8> hot_tga2;
        resource::encode_tga(hot_img, hot_tga2);
        reg_vfs.write_file(hot_vpath, hot_tga2);
        const u32 reloads_before = reg.reload_count();
        v.check(reg.poll_changes() && reg.reload_count() == reloads_before + 1 &&
                    reg.find_texture("octa_hot")->image.data[0] == 17 &&
                    reg.find_texture("octa_hot")->handle != hot_handle,
                "resource: poll_changes reloads modified TGA with fresh pixels");
        const rhi::TextureHandle after_reload = reg.find_texture("octa_hot")->handle;
        std::vector<u8> broken = hot_tga2;
        broken.resize(10);
        reg_vfs.write_file(hot_vpath, broken);
        v.check(!reg.reload_texture("octa_hot") &&
                    reg.find_texture("octa_hot")->handle == after_reload &&
                    reg.reload_count() == reloads_before + 1,
                "resource: reload failure keeps previous handle and reload count");
        reg.clear();
        v.check(reg.texture_count() == 0 && reg.mesh_count() == 0 &&
                    reg.material_count() == 0 && reg.placeholder_texture() == kInvalidHandle,
                "resource: clear releases all resources without leaks");
        platform::remove_file(hot_disk);
    }

    // ---- M6-4 / M7-1 / M7-3：多级 bloom + ACES、格式回退、行号诊断、Scene/渲染列表、.octascene、Engine C++ 路径 ----
    {
        const u32 win_w = window.width();
        const u32 win_h = window.height();
        std::vector<u8> px_reinhard(static_cast<std::size_t>(win_w) * win_h * 4);
        std::vector<u8> px_aces(px_reinhard.size());
        scene.tonemap_mode = 0;
        v.check(render_frame(*device, scene, config,
                             {{config.camera_eye[0], config.camera_eye[1], config.camera_eye[2]},
                              {config.camera_target[0], config.camera_target[1], config.camera_target[2]},
                              config.camera_fov_deg},
                             win_w, win_h, 0.0f),
                "tonemap: Reinhard frame rendered");
        device->bind_framebuffer(kInvalidHandle);
        if (device) {
            v.check(device->read_pixels(0, 0, win_w, win_h, px_reinhard.data(),
                                        static_cast<u32>(px_reinhard.size())),
                    "tonemap: Reinhard readback succeeds");
            scene.tonemap_mode = 1;
            render_frame(*device, scene, config,
                         {{config.camera_eye[0], config.camera_eye[1], config.camera_eye[2]},
                          {config.camera_target[0], config.camera_target[1], config.camera_target[2]},
                          config.camera_fov_deg},
                         win_w, win_h, 0.0f);
            device->bind_framebuffer(kInvalidHandle);
            v.check(device->read_pixels(0, 0, win_w, win_h, px_aces.data(),
                                        static_cast<u32>(px_aces.size())),
                    "tonemap: ACES readback succeeds");
            v.check(std::fabs(mean_luma(px_aces, win_w, win_h) -
                              mean_luma(px_reinhard, win_w, win_h)) > 1.0f,
                    "tonemap: ACES Filmic differs from Reinhard");
            scene.tonemap_mode = 0;
        }

        const u32 bw = half_dim(scene.render_width);
        const u32 bh = half_dim(scene.render_height);
        std::vector<f32> bloom_px(static_cast<std::size_t>(bw) * bh * 4);
        device->bind_framebuffer(scene.bloom_up0_fbo);
        v.check(scene.bloom_up0_color != kInvalidHandle &&
                    device->read_pixels_f32(0, 0, bw, bh, bloom_px.data(),
                                            static_cast<u32>(bloom_px.size() * sizeof(f32))),
                "bloom: multi-level up0 chain exposes readable float texture");
        u32 bloom_lit = 0;
        for (std::size_t i = 0; i < bloom_px.size(); i += 4) {
            if (bloom_px[i] + bloom_px[i + 1] + bloom_px[i + 2] > 0.001f) ++bloom_lit;
        }
        v.check(bloom_lit > 0, "bloom: 4-level downsample + 3-level upsample keeps energy");
        device->bind_framebuffer(kInvalidHandle);

        const std::vector<rhi::TextureFormat> fallback_chain = {
            rhi::TextureFormat::RGTC1_RED, rhi::TextureFormat::RGBA16F};
        ColorTarget fb_target = create_color_target(*device, 32, 32, fallback_chain, false, 1);
        v.check(fb_target.fbo != kInvalidHandle && fb_target.color != kInvalidHandle &&
                    fb_target.format == rhi::TextureFormat::RGBA16F,
                "renderer: color target format fallback (invalid → RGBA16F)");
        if (fb_target.fbo != kInvalidHandle) device->destroy_framebuffer(fb_target.fbo);

        const char *broken_shader =
            "#version 330 core\n"
            "void main()\n"
            "{\n"
            "    float x = 1.0;\n"
            "    invalid_token_here;\n"
            "}\n";
        v.check(compile_shader_diagnostic(*device, rhi::ShaderStage::Fragment,
                                          broken_shader, "diag_test") == kInvalidHandle,
                "shader: broken fragment shader rejected");
        bool found_line5 = false;
        for (const auto &line : log_history()) {
            if (line.find("[shader] diag_test line 5:") != std::string::npos) found_line5 = true;
        }
        v.check(found_line5, "shader: diagnostic reports source line number 5");

        // Scene / EntityId / VSlot 覆盖 / 渲染列表 / raycast / .octascene
        const std::string assets_dir = assets_root;
        resource::Vfs scene_vfs;
        scene_vfs.add_dir(assets_dir);
        resource::ResourceRegistry scene_reg(*device, scene_vfs);
        scene::Scene sc(scene_reg);
        const resource::MeshResource *cm = scene_reg.get_or_load_mesh("cube", "models/cube.obj");
        resource::VSlot front_slot;
        front_slot.name = "mat_front";
        front_slot.texture = "textures/checker.png";
        front_slot.pipeline = "textured";
        front_slot.emissive = 1.0f;
        resource::VSlot body_slot;
        body_slot.name = "mat_body";
        body_slot.pipeline = "solid";
        body_slot.tint = {0.2f, 0.9f, 0.4f, 1.0f};
        const resource::MaterialResource *mfront =
            scene_reg.get_or_load_material("mat_front", front_slot);
        scene_reg.get_or_load_material("mat_body", body_slot);
        v.check(cm && mfront, "scene: cube mesh and VSlot materials registered");

        const scene::EntityId e1 = sc.create_entity("cube_a");
        const scene::EntityId e2 = sc.create_entity("cube_b");
        const scene::EntityId e3 = sc.create_entity("cube_far");
        auto *t1 = sc.get_transform(e1);
        t1->position = {0.0f, 0.0f, 0.0f};
        auto *mr1 = sc.get_mesh_renderer(e1);
        mr1->mesh_name = "cube";
        mr1->slot_overrides["mat_body"] = "mat_front";
        auto *t2 = sc.get_transform(e2);
        t2->position = {1.4f, 0.0f, 0.0f};
        t2->rotation_deg = {0.0f, 30.0f, 0.0f};
        auto *mr2 = sc.get_mesh_renderer(e2);
        mr2->mesh_name = "cube";
        auto *t3 = sc.get_transform(e3);
        t3->position = {80.0f, 0.0f, 0.0f};
        auto *mr3 = sc.get_mesh_renderer(e3);
        mr3->mesh_name = "cube";
        auto *cam = sc.get_camera(e1);
        cam->active = true;
        cam->fov_deg = 55.0f;

        const mat4 viewp = mat4::perspective(radians(55.0f), 16.0f / 9.0f, 0.1f, 100.0f) *
                           mat4::look_at({0, 0, 5}, {0, 0, 0}, {0, 1, 0});
        world::Frustum sf;
        sf.set_from_view_proj(viewp);
        std::vector<scene::RenderItem> items;
        v.check(sc.build_render_list(sf, {0, 0, 5}, items) && items.size() == 4,
                "scene: render list contains 2 visible entities × 2 VSlots (far culled)");
        bool override_seen = false, sorted = true;
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (items[i].entity == e1 && items[i].material_name == "mat_front" &&
                items[i].submesh_index == 1) {
                override_seen = true;
            }
            if (i > 0 && std::tie(items[i - 1].pipeline_kind, items[i - 1].material_name,
                                  items[i - 1].sort_depth) >
                             std::tie(items[i].pipeline_kind, items[i].material_name,
                                      items[i].sort_depth)) {
                sorted = false;
            }
        }
        v.check(override_seen && sorted,
                "scene: VSlot material override applied and render list sorted");
        scene::RaycastResult rres;
        v.check(sc.raycast({{0, 0, 5}, {0, 0, -1}}, 20.0f, rres) && rres.entity == e1 &&
                    std::fabs(rres.dist - 4.5f) < 0.02f,
                "scene: raycast hits nearest entity cube");
        v.check(!sc.raycast({{20, 20, 5}, {1, 0, 0}}, 20.0f, rres),
                "scene: raycast misses outside ray");
        const Aabb wb = sc.world_bounds(e1);
        v.check(wb.valid() && std::fabs(wb.hi.x - 0.5f) < 0.01f,
                "scene: world_bounds transformed from mesh bounds");

        render::MeshMaterialPipelines mpipes;
        rhi::FramebufferDesc scene_fd{};
        scene_fd.width = 64;
        scene_fd.height = 64;
        scene_fd.color_format = rhi::TextureFormat::RGBA8;
        scene_fd.depth = true;
        scene_fd.samples = 1;
        rhi::FramebufferHandle scene_fbo = device->create_framebuffer(scene_fd);
        v.check(render::create_mesh_pipelines(*device, mpipes) &&
                    scene_fbo != kInvalidHandle,
                "scene: mesh VSlot pipelines and target created");
        if (scene_fbo != kInvalidHandle) {
            device->bind_framebuffer(scene_fbo);
            device->set_viewport(0, 0, 64, 64);
            device->clear(0.0f, 0.0f, 0.0f, 1.0f);
            render::render_scene_items(*device, sc, items, viewp, mpipes);
            std::vector<u8> sc_px(64 * 64 * 4);
            const u8 black[3] = {0, 0, 0};
            device->bind_framebuffer(scene_fbo);
            v.check(device->read_pixels(0, 0, 64, 64, sc_px.data(),
                                        static_cast<u32>(sc_px.size())) &&
                        non_clear_ratio(sc_px, 64, 64, black) > 0.05f,
                    "scene: render_scene_items draws VSlot submeshes to target");
            device->bind_framebuffer(kInvalidHandle);
            device->destroy_framebuffer(scene_fbo);
        }
        render::destroy_mesh_pipelines(*device, mpipes);

        const scene::EntityId old_id = e2;
        v.check(sc.destroy_entity(old_id) && !sc.valid(old_id) && sc.entity_count() == 2,
                "scene: destroy_entity invalidates EntityId generation");
        const scene::EntityId reused = sc.create_entity("cube_b_new");
        v.check(sc.valid(reused) && reused != old_id && scene::entity_slot(reused) ==
                    scene::entity_slot(old_id),
                "scene: reused slot receives new generation");
        sc.destroy_entity(reused);
        sc.destroy_entity(e1);
        sc.destroy_entity(e3);

        const std::string sc_path1 = platform::temp_file_path("octa_scene_a", 1, ".octascene");
        const std::string sc_path2 = platform::temp_file_path("octa_scene_b", 1, ".octascene");
        const std::string sc_bad = platform::temp_file_path("octa_scene_bad", 1, ".octascene");
        const std::string sc_v1 = platform::temp_file_path("octa_scene_v1", 1, ".octascene");
        // 自定义 ECS 组件 codec（参与 .octascene v2 保存/加载）
        struct TestCharge { f32 level = 0.0f; };
        const auto encode_charge = [](const ecs::World &w, scene::EntityId id,
                                      std::vector<u8> &bytes) -> bool {
            const auto *c = w.get<TestCharge>(id);
            if (!c) return false;
            bytes.assign(sizeof(f32), 0);
            std::memcpy(bytes.data(), &c->level, sizeof(f32));
            return true;
        };
        const auto decode_charge = [](ecs::World &w, scene::EntityId id, const u8 *data,
                                      std::size_t n) -> bool {
            if (!data || n != sizeof(f32)) return false;
            f32 v = 0.0f;
            std::memcpy(&v, data, sizeof(v));
            return w.add<TestCharge>(id, TestCharge{v}) != nullptr;
        };
        const bool codec_ok =
            sc.register_custom_component("test.charge", encode_charge, decode_charge) &&
            !sc.register_custom_component("test.charge", encode_charge, decode_charge);
        io::SceneMeta meta;
        meta.name = "VerifyScene";
        meta.camera_fov_deg = 53.0f;
        const scene::EntityId se1 = sc.create_entity("saved_cube_1");
        sc.get_transform(se1)->position = {0.25f, -0.5f, 1.0f};
        sc.get_transform(se1)->rotation_deg = {0.0f, 45.0f, 0.0f};
        auto *smr = sc.get_mesh_renderer(se1);
        smr->mesh_name = "cube";
        smr->slot_overrides["mat_body"] = "mat_front";
        {
            auto *sa = sc.get_animation(se1);
            sa->mesh_name = "md2_hero";
            sa->clip = "walk";
            sa->time = 0.25f;
            sa->speed = 1.5f;
            sa->loop = false;
            sa->dual_quat = false;
            sc.world().add<TestCharge>(se1, TestCharge{0.75f});
        }
        const scene::EntityId se2 = sc.create_entity("saved_cube_2");
        sc.get_transform(se2)->position = {-1.0f, 0.0f, 0.0f};
        sc.get_mesh_renderer(se2)->mesh_name = "cube";
        const bool parent_set = sc.set_parent(se2, se1);

        v.check(io::save_scene(sc_path1, sc, meta), "octascene: save succeeds");
        std::vector<u8> sc_bytes1, sc_bytes2;
        std::ifstream f1(sc_path1, std::ios::binary);
        sc_bytes1.assign(std::istreambuf_iterator<char>(f1), std::istreambuf_iterator<char>());
        scene::Scene sc_loaded(scene_reg);
        sc_loaded.register_custom_component("test.charge", encode_charge, decode_charge);
        io::SceneMeta meta2;
        auto loaded_ids = sc_loaded.entities();
        v.check(io::load_scene(sc_path1, sc_loaded, meta2) &&
                    sc_loaded.entity_count() == 2 && meta2.name == "VerifyScene" &&
                    std::fabs(meta2.camera_fov_deg - 53.0f) < 1e-4f,
                "octascene: load restores meta and entity count");
        loaded_ids = sc_loaded.entities();
        bool transform_ok = false;
        bool hierarchy_anim_custom_ok = false;
        scene::EntityId loaded_parent = scene::kInvalidEntity;
        scene::EntityId loaded_child = scene::kInvalidEntity;
        for (scene::EntityId id : loaded_ids) {
            const auto *n = sc_loaded.get_name(id);
            if (!n) continue;
            if (n->name == "saved_cube_1") loaded_parent = id;
            if (n->name == "saved_cube_2") loaded_child = id;
            if (n->name == "saved_cube_1") {
                const auto *tr = sc_loaded.get_transform(id);
                transform_ok = tr && std::fabs(tr->position.x - 0.25f) < 1e-4f &&
                               std::fabs(tr->rotation_deg.y - 45.0f) < 1e-4f;
            }
        }
        if (loaded_parent != scene::kInvalidEntity && loaded_child != scene::kInvalidEntity) {
            const auto *la = sc_loaded.get_animation(loaded_parent);
            const auto *lc = sc_loaded.world().get<TestCharge>(loaded_parent);
            hierarchy_anim_custom_ok =
                parent_set && sc_loaded.world().parent_of(loaded_child) == loaded_parent &&
                la && la->mesh_name == "md2_hero" && la->clip == "walk" &&
                std::fabs(la->time - 0.25f) < 1e-4f && std::fabs(la->speed - 1.5f) < 1e-4f &&
                !la->loop && !la->dual_quat && lc && std::fabs(lc->level - 0.75f) < 1e-4f;
        }
        v.check(transform_ok, "octascene: load restores entity transforms");
        v.check(codec_ok && hierarchy_anim_custom_ok,
                "octascene v2: parent hierarchy + AnimationComponent + custom ECS component restored");
        v.check(sc_bytes1.size() > 4 && sc_bytes1[4] == 2, "octascene: saved version is v2");
        v.check(io::save_scene(sc_path2, sc_loaded, meta2), "octascene: re-save succeeds");
        std::ifstream f2(sc_path2, std::ios::binary);
        sc_bytes2.assign(std::istreambuf_iterator<char>(f2), std::istreambuf_iterator<char>());
        v.check(sc_bytes1 == sc_bytes2, "octascene: save→load→save byte-identical (v2)");

        // 未注册 codec 加载含自定义组件的场景必须失败（不静默丢数据）
        scene::Scene sc_nocodec(scene_reg);
        io::SceneMeta m_nocodec;
        v.check(!io::load_scene(sc_path1, sc_nocodec, m_nocodec),
                "octascene v2: unknown custom component codec rejects load");

        // v1 兼容读取：手工构造最小 v1 格式文件（meta + 1 实体 + 空材质节）
        std::vector<u8> v1;
        auto v1_u32 = [&](u32 v) {
            v1.push_back(static_cast<u8>(v & 0xFF));
            v1.push_back(static_cast<u8>((v >> 8) & 0xFF));
            v1.push_back(static_cast<u8>((v >> 16) & 0xFF));
            v1.push_back(static_cast<u8>((v >> 24) & 0xFF));
        };
        auto v1_f32 = [&](f32 f) {
            u32 raw = 0;
            std::memcpy(&raw, &f, sizeof(raw));
            v1_u32(raw);
        };
        auto v1_str = [&](const char *s) {
            const u32 n = static_cast<u32>(std::strlen(s));
            v1_u32(n);
            v1.insert(v1.end(), s, s + n);
        };
        std::vector<u8> sec_meta, sec_ent, sec_mat;
        auto put = [](std::vector<u8> &b, const std::vector<u8> &d) {
            b.insert(b.end(), d.begin(), d.end());
        };
        {
            std::vector<u8> tmp;
            auto u32 = [&](octa::u32 v) {
                tmp.push_back(static_cast<u8>(v & 0xFF));
                tmp.push_back(static_cast<u8>((v >> 8) & 0xFF));
                tmp.push_back(static_cast<u8>((v >> 16) & 0xFF));
                tmp.push_back(static_cast<u8>((v >> 24) & 0xFF));
            };
            auto f32v = [&](octa::f32 f) {
                octa::u32 raw = 0;
                std::memcpy(&raw, &f, sizeof(raw));
                u32(raw);
            };
            auto str = [&](const char *s) {
                const octa::u32 n = static_cast<octa::u32>(std::strlen(s));
                u32(n);
                tmp.insert(tmp.end(), s, s + n);
            };
            str("V1Scene");
            for (int i = 0; i < 3; ++i) f32v(0.0f);
            for (int i = 0; i < 3; ++i) f32v(0.0f);
            f32v(50.0f);
            f32v(0.05f); f32v(0.08f); f32v(0.11f); f32v(1.0f);
            put(sec_meta, tmp);
            tmp.clear();
            u32(1);
            str("v1_entity");
            f32v(1.0f); f32v(2.0f); f32v(3.0f);
            f32v(0.0f); f32v(0.0f); f32v(0.0f);
            f32v(1.0f); f32v(1.0f); f32v(1.0f);
            u32(0);  // flags: name + transform only
            put(sec_ent, tmp);
            tmp.clear();
            u32(0);  // materials
            put(sec_mat, tmp);
        }
        (void)v1_u32; (void)v1_f32; (void)v1_str;
        std::vector<u8> v1_sections;
        // header 32 bytes
        v1.push_back('O'); v1.push_back('C'); v1.push_back('T'); v1.push_back('A');
        v1_u32(1);   // version 1
        v1_u32(32);  // header size
        v1_u32(0);   // flags
        v1_u32(3);   // section count
        v1_u32(0);   // total size placeholder
        v1_u32(0);   // header crc placeholder
        v1_u32(0);   // reserved
        const u32 meta_off = 32 + 3 * 16;
        const u32 ent_off = meta_off + static_cast<u32>(sec_meta.size());
        const u32 mat_off = ent_off + static_cast<u32>(sec_ent.size());
        const u32 total_size = mat_off + static_cast<u32>(sec_mat.size());
        auto write_sec = [&](u32 id, u32 off, const std::vector<u8> &b) {
            v1_u32(id);
            v1_u32(off);
            v1_u32(static_cast<u32>(b.size()));
            v1_u32(resource::crc32_bytes(b.data(), b.size()));
        };
        write_sec(1, meta_off, sec_meta);
        write_sec(2, ent_off, sec_ent);
        write_sec(3, mat_off, sec_mat);
        put(v1, sec_meta);
        put(v1, sec_ent);
        put(v1, sec_mat);
        v1[20] = static_cast<u8>(total_size & 0xFF);
        v1[21] = static_cast<u8>((total_size >> 8) & 0xFF);
        v1[22] = static_cast<u8>((total_size >> 16) & 0xFF);
        v1[23] = static_cast<u8>((total_size >> 24) & 0xFF);
        const u32 hcrc = resource::crc32_bytes(v1.data() + 4, 20);
        v1[24] = static_cast<u8>(hcrc & 0xFF);
        v1[25] = static_cast<u8>((hcrc >> 8) & 0xFF);
        v1[26] = static_cast<u8>((hcrc >> 16) & 0xFF);
        v1[27] = static_cast<u8>((hcrc >> 24) & 0xFF);
        {
            std::ofstream f(sc_v1, std::ios::binary | std::ios::trunc);
            f.write(reinterpret_cast<const char *>(v1.data()),
                    static_cast<std::streamsize>(v1.size()));
        }
        scene::Scene sc_v1_loaded(scene_reg);
        io::SceneMeta v1_meta;
        const bool v1_load = io::load_scene(sc_v1, sc_v1_loaded, v1_meta) &&
                             sc_v1_loaded.entity_count() == 1 && v1_meta.name == "V1Scene";
        bool v1_ent_ok = false;
        if (v1_load) {
            const auto ids = sc_v1_loaded.entities();
            const auto *n = sc_v1_loaded.get_name(ids[0]);
            const auto *tr = sc_v1_loaded.get_transform(ids[0]);
            v1_ent_ok = n && n->name == "v1_entity" && tr &&
                        std::fabs(tr->position.x - 1.0f) < 1e-4f &&
                        std::fabs(tr->position.y - 2.0f) < 1e-4f &&
                        std::fabs(tr->position.z - 3.0f) < 1e-4f &&
                        sc_v1_loaded.world().parent_of(ids[0]) == scene::kInvalidEntity;
        }
        v.check(v1_load && v1_ent_ok, "octascene: v1 file still loads (backward compatible)");
        platform::remove_file(sc_v1);

        auto write_bad = [&](const std::vector<u8> &bytes) {
            std::ofstream f(sc_bad, std::ios::binary | std::ios::trunc);
            f.write(reinterpret_cast<const char *>(bytes.data()),
                    static_cast<std::streamsize>(bytes.size()));
        };
        scene::Scene sc_tmp(scene_reg);
        io::SceneMeta mtmp;
        std::vector<u8> bad = sc_bytes1;
        bad[0] = 'X';
        write_bad(bad);
        v.check(!io::load_scene(sc_bad, sc_tmp, mtmp), "octascene: bad magic rejected");
        bad = sc_bytes1;
        bad[4] = 9;
        write_bad(bad);
        v.check(!io::load_scene(sc_bad, sc_tmp, mtmp), "octascene: bad version rejected");
        bad.assign(sc_bytes1.begin(), sc_bytes1.begin() + sc_bytes1.size() / 2);
        write_bad(bad);
        v.check(!io::load_scene(sc_bad, sc_tmp, mtmp), "octascene: truncated file rejected");
        bad = sc_bytes1;
        bad[bad.size() - 12] ^= 0x40;
        write_bad(bad);
        v.check(!io::load_scene(sc_bad, sc_tmp, mtmp), "octascene: bad section CRC rejected");
        bad = sc_bytes1;
        bad[32] = 99;  // 首个节 ID 改为未知节
        write_bad(bad);
        v.check(!io::load_scene(sc_bad, sc_tmp, mtmp), "octascene: unknown/corrupt section rejected");
        platform::remove_file(sc_path1);
        platform::remove_file(sc_path2);
        platform::remove_file(sc_bad);

        // Editor 快照 undo/redo 与 prefab 捕获/实例化同样覆盖自定义 ECS 组件 + 动画/层级
        {
            scene::Scene usc(scene_reg);
            usc.register_custom_component("test.charge", encode_charge, decode_charge);
            const scene::EntityId u1 = usc.create_entity("u1");
            usc.world().add<TestCharge>(u1, TestCharge{0.5f});
            auto *ua = usc.get_animation(u1);
            ua->mesh_name = "md2_hero";
            ua->clip = "idle";
            ua->time = 0.1f;
            const scene::EntityId u2 = usc.create_entity("u2");
            usc.set_parent(u2, u1);
            const editor::SceneState st_before = editor::capture_scene_state(usc);
            usc.world().get<TestCharge>(u1)->level = 1.25f;
            usc.get_animation(u1)->time = 0.9f;
            usc.destroy_entity(u2);
            usc.clear();
            editor::restore_scene_state(usc, st_before);
            scene::EntityId ru1 = scene::kInvalidEntity, ru2 = scene::kInvalidEntity;
            for (scene::EntityId id : usc.entities()) {
                const auto *n = usc.get_name(id);
                if (!n) continue;
                if (n->name == "u1") ru1 = id;
                if (n->name == "u2") ru2 = id;
            }
            const auto *rc = ru1 != scene::kInvalidEntity
                ? usc.world().get<TestCharge>(ru1) : nullptr;
            const auto *ra = ru1 != scene::kInvalidEntity ? usc.get_animation(ru1) : nullptr;
            const bool undo_ok =
                ru1 != scene::kInvalidEntity && ru2 != scene::kInvalidEntity && rc &&
                std::fabs(rc->level - 0.5f) < 1e-4f && ra && ra->mesh_name == "md2_hero" &&
                ra->clip == "idle" && std::fabs(ra->time - 0.1f) < 1e-4f &&
                usc.world().parent_of(ru2) == ru1 &&
                editor::scene_states_equal(editor::capture_scene_state(usc), st_before);
            v.check(undo_ok,
                    "editor snapshot undo/redo: custom ECS component + animation + hierarchy restored");

            const editor::Prefab upf = editor::capture_prefab(usc, {ru1, ru2}, "undo_pf");
            const editor::Prefab captured_ok = upf;
            const bool pf_has_custom =
                captured_ok.entities.size() == 2 && captured_ok.entities[0].has_animation &&
                captured_ok.entities[0].animation.mesh_name == "md2_hero" &&
                captured_ok.entities[0].custom_components.size() == 1 &&
                captured_ok.entities[0].custom_components[0].name == "test.charge" &&
                captured_ok.entities[0].custom_components[0].bytes.size() == sizeof(f32) &&
                captured_ok.entities[1].parent_index == 0;
            scene::Scene ssc(scene_reg);
            ssc.register_custom_component("test.charge", encode_charge, decode_charge);
            const auto sids = editor::instantiate_prefab(ssc, upf, {3.0f, 0.0f, 0.0f});
            const auto *sc_charge =
                sids.size() == 2 ? ssc.world().get<TestCharge>(sids[0]) : nullptr;
            const auto *sc_anim = sids.size() == 2 ? ssc.get_animation(sids[0]) : nullptr;
            const bool spawn_ok =
                pf_has_custom && sids.size() == 2 && sc_charge &&
                std::fabs(sc_charge->level - 0.5f) < 1e-4f && sc_anim &&
                sc_anim->mesh_name == "md2_hero" && ssc.world().parent_of(sids[1]) == sids[0];
            v.check(spawn_ok, "prefab v2 capture/instantiate: custom ECS component + animation + hierarchy");
        }

        // Engine C++ 路径（无 qot/无桥 DLL）+ 配置/命令白名单
        app::Engine engine;
        app::EngineDesc edesc;
        edesc.no_script = true;
        edesc.assets_dir = assets_dir;
        v.check(engine.init(edesc) && !engine.script_loaded() &&
                    engine.config().exists("engine.version"),
                "engine: C++ path initializes without qot/bridge");

        // CLI --scene：独立子进程加载简单 .octascene（验证 Engine pending scene 加载路径）
        {
            scene::Scene cli_sc(scene_reg);
            const scene::EntityId ce = cli_sc.create_entity("cli_cube");
            cli_sc.get_mesh_renderer(ce)->mesh_name = "cube";
            auto *ctr = cli_sc.get_transform(ce);
            ctr->position = {0.0f, 0.0f, 0.0f};
            const scene::EntityId cc = cli_sc.create_entity("cli_cam");
            auto *cctr = cli_sc.get_transform(cc);
            cctr->position = {2.4f, 2.0f, 3.4f};
            auto *ccam = cli_sc.get_camera(cc);
            ccam->active = true;
            ccam->fov_deg = 55.0f;
            io::SceneMeta cli_meta;
            cli_meta.name = "CliScene";
            const std::string cli_scene_path =
                platform::temp_file_path("octa_cli_scene", 1, ".octascene");
            const std::string cli_log = platform::temp_file_path("octa_cli_scene", 1, ".log");
            platform::remove_file(cli_log);
            const bool saved = io::save_scene(cli_scene_path, cli_sc, cli_meta);
            const std::string cmd = platform::quote_arg(platform::executable_path()) +
                                    " --no-script --frames 1 --scene " +
                                    platform::quote_arg(cli_scene_path) + " --assets " +
                                    platform::quote_arg(assets_root) + " --log " +
                                    platform::quote_arg(cli_log);
            u32 cli_exit = 0xFFFFFFFFu;
            const bool ran_cli = saved && platform::run_process(platform::executable_path(), cmd,
                                                                cli_exit);
            std::string cli_text;
            std::ifstream clf(cli_log, std::ios::binary);
            if (clf) {
                std::string line;
                while (std::getline(clf, line)) {
                    cli_text += line;
                    cli_text.push_back('\n');
                }
            }
            const bool cli_ok = ran_cli && cli_exit == 0 &&
                                cli_text.find("octascene: loaded") != std::string::npos &&
                                cli_text.find("M9 C++ demo finished OK") != std::string::npos;
            log(LogLevel::Info,
                "[verify] cli --scene child: ran=%d exit=%u loaded=%d ok=%d", ran_cli ? 1 : 0,
                static_cast<unsigned>(cli_exit),
                cli_text.find("octascene: loaded") != std::string::npos ? 1 : 0, cli_ok ? 1 : 0);
            v.check(cli_ok, "engine CLI --scene loads .octascene in separate process and renders");
            platform::remove_file(cli_scene_path);
            platform::remove_file(cli_log);
        }
        std::string cmd_out;
        v.check(engine.exec_command("echo hello c++", cmd_out) && cmd_out == "hello c++",
                "engine: whitelisted echo command works");
        v.check(!engine.exec_command("quit 123", cmd_out) &&
                    !engine.exec_command("os.execute", cmd_out),
                "engine: unknown command and bad signature rejected");
        v.check(!engine.config().set_string("engine.version", "hack") &&
                    !engine.config().set_double("post.vignette", 99.0),
                "engine: read-only cvar and out-of-range value rejected");
        std::string cfg_out = platform::temp_file_path("octa_engine_cfg", 1, ".cfg");
        std::replace(cfg_out.begin(), cfg_out.end(), '\\', '/');  // 命令分词把 \ 视为转义
        v.check(engine.exec_command(("config.write \"" + cfg_out + "\"").c_str(), cmd_out) &&
                    engine.load_cfg(cfg_out),
                "engine: config.write / config.reload round-trip");
        platform::remove_file(cfg_out);
        v.check(!engine.script_loaded() && engine.config().exists("post.tonemap"),
                "engine: C++ main API config/commands ready without qot");
        engine.shutdown();
        v.check(!engine.graphics_ready(), "engine: shutdown releases resources");
    }

    // ---- 11) 独立子进程验证 Engine C++ 图形 + 命令成功路径（避免单进程双 WGL 上下文） ----
    {
        const std::string exe = platform::executable_path();
        const std::string child_log =
            platform::temp_file_path("octa_verify_engine_child", 1, ".log");
        platform::remove_file(child_log);
        const std::string cmd = platform::quote_arg(exe) + " --verify-engine --no-script --assets " +
                                platform::quote_arg(assets_root) + " --log " +
                                platform::quote_arg(child_log);
        u32 exit_code = 0xFFFFFFFFu;
        const bool ran = platform::run_process(exe, cmd, exit_code);
        std::string log_text;
        std::ifstream lf(child_log, std::ios::binary);
        if (lf) {
            std::string line;
            while (std::getline(lf, line)) {
                log_text += line;
                log_text.push_back('\n');
            }
        }
        const bool marker_ok =
            log_text.find("[engine-check] ALL PASSED") != std::string::npos &&
            log_text.find("[engine-check] FAIL") == std::string::npos;
        log(LogLevel::Info, "[verify] engine child: ran=%d exit=%u marker=%d log_bytes=%zu",
            ran ? 1 : 0, static_cast<unsigned>(exit_code), marker_ok ? 1 : 0, log_text.size());
        v.check(ran && exit_code == 0 && marker_ok,
                "engine: --verify-engine child process succeeds (C++ graphics + commands)");
        platform::remove_file(child_log);
    }

    append_m8_cpu_checks(v, assets_root);
    append_m8_gpu_checks(v, *device, scene, win_w, win_h, assets_root);
    append_m9_cpu_checks(v);
    append_m9_gpu_checks(v, *device, win_w, win_h, assets_root);

    destroy_scene(*device, scene);
    shutdown_graphics(window, device);

    const bool all_ok = v.failed == 0;
    log(all_ok ? LogLevel::Info : LogLevel::Error,
        "[verify] RESULT: %u passed, %u failed",
        static_cast<unsigned>(v.passed), static_cast<unsigned>(v.failed));
    return all_ok;
}

// ---------------------------------------------------------------------------
// CPU self-test
// ---------------------------------------------------------------------------

bool expect_near(const char *name, f32 actual, f32 expected, f32 eps = 1e-4f)
{
    if (std::fabs(actual - expected) <= eps) {
        log(LogLevel::Info, "[self-test] PASS %s", name);
        return true;
    }
    log(LogLevel::Error, "[self-test] FAIL %s (expected %.6f, got %.6f)", name, expected, actual);
    return false;
}

bool expect_point(const char *name, const vec3 &actual, const vec3 &expected, f32 eps = 1e-4f)
{
    if (std::fabs(actual.x - expected.x) <= eps &&
        std::fabs(actual.y - expected.y) <= eps &&
        std::fabs(actual.z - expected.z) <= eps) {
        log(LogLevel::Info, "[self-test] PASS %s", name);
        return true;
    }
    log(LogLevel::Error, "[self-test] FAIL %s (expected (%.5f, %.5f, %.5f), got (%.5f, %.5f, %.5f))",
        name, expected.x, expected.y, expected.z, actual.x, actual.y, actual.z);
    return false;
}

bool expect_true(const char *name, bool cond)
{
    if (cond) {
        log(LogLevel::Info, "[self-test] PASS %s", name);
        return true;
    }
    log(LogLevel::Error, "[self-test] FAIL %s", name);
    return false;
}

struct BihTestVertex {
    f32 pad[2] = {0.0f, 0.0f};
    vec3 pos{};
    f32 uv[2] = {0.0f, 0.0f};
};
static_assert(sizeof(BihTestVertex) == 28, "stride must be 28 bytes");

bool bih_alpha_even(const world::BihMeshView &, u32 tri, void *)
{
    return (tri % 2u) == 0u;
}

void brute_raycast(const world::BihMeshView &view, const Ray &ray, f32 max_dist,
                   world::BihCull cull, world::BihHit &hit)
{
    hit = world::BihHit{};
    const bool cull_back = world::has_cull(cull, world::BihCull::Backface);
    const bool alpha = world::has_cull(cull, world::BihCull::Alpha) && view.alpha_mask;
    for (u32 t = 0; t < view.tri_count; ++t) {
        if (alpha && !view.alpha_mask(view, t, view.alpha_user)) continue;
        const u32 i0 = view.indices[t * 3 + 0];
        const u32 i1 = view.indices[t * 3 + 1];
        const u32 i2 = view.indices[t * 3 + 2];
        const vec3 a = view.vertex(i0);
        const vec3 b = view.vertex(i1);
        const vec3 c = view.vertex(i2);
        f32 dist = 0.0f, u = 0.0f, v = 0.0f;
        if (!ray_triangle_intersect(ray, a, b, c, cull_back, dist, u, v)) continue;
        if (dist >= max_dist) continue;
        if (hit.hit && dist >= hit.dist) continue;
        vec3 n = (b - a).cross(c - a).normalized();
        if (n.dot(ray.dir) > 0.0f) n = -n;
        hit.hit = true;
        hit.dist = dist;
        hit.tri_index = t;
        hit.point = ray.origin + ray.dir * dist;
        hit.normal = n;
    }
}

bool build_bih_test_mesh(std::vector<BihTestVertex> &verts, std::vector<u32> &indices)
{
    static const int corner_sign[8][3] = {
        {-1,-1,-1}, {1,-1,-1}, {1,1,-1}, {-1,1,-1},
        {-1,-1, 1}, {1,-1, 1}, {1,1, 1}, {-1,1, 1},
    };
    static const u32 box_faces[12][3] = {
        {0,2,1}, {0,3,2}, {4,5,6}, {4,6,7},
        {0,1,5}, {0,5,4}, {1,2,6}, {1,6,5},
        {2,3,7}, {2,7,6}, {3,0,4}, {3,4,7},
    };
    for (int z = 0; z < 3; ++z) {
        for (int y = 0; y < 3; ++y) {
            for (int x = 0; x < 3; ++x) {
                const vec3 center{x * 2.0f - 2.0f, y * 2.0f - 2.0f, z * 2.0f - 2.0f};
                const u32 base = static_cast<u32>(verts.size());
                for (int k = 0; k < 8; ++k) {
                    BihTestVertex v;
                    v.pos = center + vec3{corner_sign[k][0] * 0.6f,
                                          corner_sign[k][1] * 0.6f,
                                          corner_sign[k][2] * 0.6f};
                    verts.push_back(v);
                }
                for (const auto &f : box_faces) {
                    indices.push_back(base + f[0]);
                    indices.push_back(base + f[1]);
                    indices.push_back(base + f[2]);
                }
            }
        }
    }
    // 4 个退化三角（三点共线），必须不产生命中
    const u32 base = static_cast<u32>(verts.size());
    for (u32 d = 0; d < 4; ++d) {
        verts.push_back(BihTestVertex{{}, {d * 1.0f, 0.0f, 0.0f}, {}});
        verts.push_back(BihTestVertex{{}, {d * 1.0f + 1.0f, 0.0f, 0.0f}, {}});
        verts.push_back(BihTestVertex{{}, {d * 1.0f + 2.0f, 0.0f, 0.0f}, {}});
        indices.push_back(base + d * 3 + 0);
        indices.push_back(base + d * 3 + 1);
        indices.push_back(base + d * 3 + 2);
    }
    return true;
}

bool run_bih_consistency_test()
{
    std::vector<BihTestVertex> verts;
    std::vector<u32> indices;
    build_bih_test_mesh(verts, indices);

    world::BihMeshView view;
    view.vertices = reinterpret_cast<const u8 *>(verts.data());
    view.vertex_stride = sizeof(BihTestVertex);
    view.pos_offset = offsetof(BihTestVertex, pos);
    view.indices = indices.data();
    view.tri_count = static_cast<u32>(indices.size() / 3);
    view.alpha_mask = &bih_alpha_even;

    world::Bih bih;
    if (!bih.build(view)) return false;

    std::vector<BihTestVertex> xformed = verts;
    const mat4 xf = mat4::translate({1.25f, -0.75f, 0.5f}) *
                    mat4::rotate_y(0.47f) * mat4::scale({1.15f, 0.9f, 1.05f});
    for (auto &v : xformed) v.pos = xf.transform_point(v.pos);
    world::BihMeshView view_x = view;
    view_x.vertices = reinterpret_cast<const u8 *>(xformed.data());
    world::Bih bih_x;
    if (!bih_x.build(view_x)) return false;

    std::mt19937 rng(0x5EED1234u);
    std::uniform_real_distribution<f32> pos(-6.0f, 6.0f), neg(-1.0f, 1.0f);
    auto check_batch = [&](const world::Bih &tree, const world::BihMeshView &mesh,
                           int count, const char *tag) -> bool {
        for (int i = 0; i < count; ++i) {
            Ray ray;
            ray.origin = {pos(rng), pos(rng), pos(rng)};
            ray.dir = vec3{neg(rng), neg(rng), neg(rng)}.normalized();
            if (ray.dir.length() < 0.5f) ray.dir = {0.0f, 0.0f, -1.0f};
            const f32 max_dist = 16.0f;
            world::BihCull cull = world::BihCull::None;
            if (i % 3 == 0) cull = world::BihCull::Backface;
            if (i % 5 == 0) cull = cull | world::BihCull::Alpha;
            world::BihHit got, expected;
            brute_raycast(mesh, ray, max_dist, cull, expected);
            const bool hit = tree.raycast(mesh, ray, max_dist, cull, got);
            if (hit != expected.hit ||
                (hit && (got.tri_index != expected.tri_index ||
                         std::fabs(got.dist - expected.dist) > 1e-3f ||
                         std::fabs(got.point.x - expected.point.x) > 1e-3f ||
                         std::fabs(got.normal.x - expected.normal.x) > 1e-3f))) {
                log(LogLevel::Error,
                    "[self-test] FAIL BIH %s ray %d: hit=%d tri=%u/%.6f expected=%d tri=%u/%.6f",
                    tag, i, hit ? 1 : 0, got.tri_index, got.dist,
                    expected.hit ? 1 : 0, expected.tri_index, expected.dist);
                return false;
            }
        }
        return true;
    };
    if (!check_batch(bih, view, 10000, "local")) return false;
    if (!check_batch(bih_x, view_x, 2000, "transformed")) return false;
    log(LogLevel::Info,
        "[self-test] PASS BIH 10000 local + 2000 transformed random rays match brute force "
        "(nodes=%u/%u, tris=%u)",
        bih.node_count(), bih_x.node_count(), bih.tri_count());
    return true;
}

bool run_self_test()
{
    bool ok = true;

    const mat4 identity{};
    ok = expect_point("identity maps point", identity.transform_point({1.0f, 2.0f, 3.0f}),
                      {1.0f, 2.0f, 3.0f}) && ok;

    const f32 near = 0.1f;
    const f32 far = 100.0f;
    const f32 fovy = radians(60.0f);
    const mat4 proj = mat4::perspective(fovy, 16.0f / 9.0f, near, far);
    ok = expect_near("perspective m[15] == 0", proj.m[15], 0.0f) && ok;
    ok = expect_point("perspective near plane -> z=-1", proj.transform_point({0.0f, 0.0f, -near}),
                      {0.0f, 0.0f, -1.0f}, 1e-3f) && ok;
    ok = expect_point("perspective far plane -> z=+1", proj.transform_point({0.0f, 0.0f, -far}),
                      {0.0f, 0.0f, 1.0f}, 1e-3f) && ok;
    const f32 near_half_h = near * std::tan(fovy * 0.5f);
    ok = expect_point("perspective near top edge -> y=1",
                      proj.transform_point({0.0f, near_half_h, -near}), {0.0f, 1.0f, -1.0f}, 1e-3f) && ok;

    const mat4 t1 = mat4::translate({1.0f, 2.0f, 3.0f});
    const mat4 t2 = mat4::translate({4.0f, 5.0f, 6.0f});
    ok = expect_point("mat4 multiply translations", (t1 * t2).transform_point({10.0f, -1.0f, 0.0f}),
                      {15.0f, 6.0f, 9.0f}) && ok;
    ok = expect_point("mat4 scale", mat4::scale({2.0f, 3.0f, 4.0f}).transform_point({1.0f, 2.0f, 3.0f}),
                      {2.0f, 6.0f, 12.0f}) && ok;

    ok = expect_point("rotate_z 90deg", mat4::rotate_z(kPi * 0.5f).transform_point({1.0f, 0.0f, 0.0f}),
                      {0.0f, 1.0f, 0.0f}) && ok;
    ok = expect_point("rotate_y 90deg", mat4::rotate_y(kPi * 0.5f).transform_point({1.0f, 0.0f, 0.0f}),
                      {0.0f, 0.0f, -1.0f}) && ok;
    ok = expect_point("rotate_x 90deg", mat4::rotate_x(kPi * 0.5f).transform_point({0.0f, 1.0f, 0.0f}),
                      {0.0f, 0.0f, 1.0f}) && ok;

    const mat4 view = mat4::look_at({0.0f, 0.0f, 5.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f});
    ok = expect_point("look_at maps target to (0,0,-5)", view.transform_point({0.0f, 0.0f, 0.0f}),
                      {0.0f, 0.0f, -5.0f}) && ok;
    ok = expect_point("look_at maps eye to origin", view.transform_point({0.0f, 0.0f, 5.0f}),
                      {0.0f, 0.0f, 0.0f}) && ok;

    const mat4 ortho = mat4::ortho(-1.0f, 1.0f, -2.0f, 2.0f, 0.1f, 10.0f);
    ok = expect_point("ortho maps near corner", ortho.transform_point({1.0f, 2.0f, -0.1f}),
                      {1.0f, 1.0f, -1.0f}, 1e-3f) && ok;
    ok = expect_point("ortho maps far corner", ortho.transform_point({-1.0f, -2.0f, -10.0f}),
                      {-1.0f, -1.0f, 1.0f}, 1e-3f) && ok;

    const vec3 a{1.0f, 2.0f, 3.0f};
    const vec3 b{4.0f, 5.0f, 6.0f};
    ok = expect_near("vec3 dot", a.dot(b), 32.0f) && ok;
    ok = expect_point("vec3 cross", a.cross(b), {-3.0f, 6.0f, -3.0f}) && ok;
    ok = expect_near("vec3 normalized length", b.normalized().length(), 1.0f) && ok;
    ok = expect_point("vec3 normalize direction", b.normalized(), b / b.length()) && ok;
    ok = expect_near("clampf upper bound", clampf(5.0f, 0.0f, 1.0f), 1.0f) && ok;
    ok = expect_near("radians 180", radians(180.0f), kPi) && ok;

    // ---- InputState 断言 ----
    InputState input;
    input.begin_frame();
    input.on_key_down(0x41);
    ok = expect_true("input key_down+key_pressed",
                     input.key_down(0x41) && input.key_pressed(0x41) && !input.key_released(0x41)) && ok;
    input.on_key_down(0x41);
    ok = expect_true("input repeated key_down keeps pressed once", input.key_pressed(0x41)) && ok;
    input.begin_frame();
    ok = expect_true("input begin_frame clears pressed but keeps down",
                     input.key_down(0x41) && !input.key_pressed(0x41)) && ok;
    input.on_key_up(0x41);
    ok = expect_true("input key_up sets released",
                     !input.key_down(0x41) && input.key_released(0x41)) && ok;
    input.begin_frame();
    ok = expect_true("input begin_frame clears released", !input.key_released(0x41)) && ok;

    input.on_mouse_move(10.0f, 20.0f);
    ok = expect_true("input first mouse move has zero delta",
                     input.mouse_delta_x() == 0.0f && input.mouse_delta_y() == 0.0f &&
                         input.mouse_x() == 10.0f && input.mouse_y() == 20.0f) && ok;
    input.on_mouse_move(15.0f, 14.0f);
    ok = expect_near("input mouse delta x", input.mouse_delta_x(), 5.0f) && ok;
    ok = expect_near("input mouse delta y", input.mouse_delta_y(), -6.0f) && ok;
    input.on_mouse_button_down(0);
    ok = expect_true("input mouse button down/pressed",
                     input.mouse_down(0) && input.mouse_pressed(0)) && ok;
    input.on_mouse_wheel(1.0f);
    input.on_mouse_wheel(0.5f);
    ok = expect_near("input wheel accumulates", input.wheel_delta(), 1.5f) && ok;
    input.begin_frame();
    ok = expect_true("input begin_frame clears mouse transients",
                     input.mouse_down(0) && !input.mouse_pressed(0) &&
                         input.mouse_delta_x() == 0.0f && input.wheel_delta() == 0.0f) && ok;
    input.on_mouse_button_up(0);
    input.on_key_down(0x30);
    input.reset();
    ok = expect_true("input reset clears all states",
                     !input.mouse_down(0) && !input.mouse_released(0) &&
                         !input.key_down(0x30) && !input.key_pressed(0x30) &&
                         input.mouse_x() == 0.0f) && ok;
    input.on_key_down(-1);
    input.on_key_down(999);
    ok = expect_true("input out-of-range key ignored",
                     !input.key_down(-1) && !input.key_down(999)) && ok;
    input.on_mouse_move(1.0f, 2.0f);
    ok = expect_true("input first mouse move after reset has zero delta",
                     input.mouse_delta_x() == 0.0f && input.mouse_delta_y() == 0.0f) && ok;

    // ---- Orbit camera helper 断言 ----
    const vec3 orbit_eye_cfg{2.2f, 1.9f, 3.2f};
    const vec3 orbit_target{0.0f, -0.05f, 0.0f};
    const OrbitCamera orbit = orbit_from_eye_target(orbit_eye_cfg, orbit_target, 50.0f);
    ok = expect_point("orbit camera reconstructs configured eye", orbit_eye(orbit), orbit_eye_cfg, 1e-3f) && ok;
    InputState cam_input;
    cam_input.begin_frame();
    cam_input.on_mouse_button_down(0);
    cam_input.on_mouse_move(100.0f, 100.0f);
    cam_input.on_mouse_move(110.0f, 95.0f);  // dx = +10, dy = -5
    OrbitCamera moved = orbit;
    orbit_update(moved, cam_input);
    ok = expect_near("orbit drag updates yaw", moved.yaw, orbit.yaw - 10.0f * 0.008f) && ok;
    ok = expect_near("orbit drag updates pitch", moved.pitch,
                     clampf(orbit.pitch + 5.0f * 0.008f, -1.35f, 1.35f)) && ok;
    cam_input.begin_frame();
    cam_input.on_mouse_wheel(100.0f);
    OrbitCamera zoomed = orbit;
    orbit_update(zoomed, cam_input);
    ok = expect_near("orbit wheel zoom clamps min distance", zoomed.distance, 1.5f) && ok;
    cam_input.begin_frame();
    cam_input.on_mouse_wheel(-100.0f);
    orbit_update(zoomed, cam_input);
    ok = expect_near("orbit wheel zoom clamps max distance", zoomed.distance, 15.0f) && ok;

    // ---- ConfigRegistry / CommandRegistry / FrameClock / log 断言 ----
    ConfigRegistry cfg;
    i32 change_count = 0;
    auto count_change = [](const char *, void *user) {
        ++(*static_cast<i32 *>(user));
    };
    ok = expect_true("config register int/float/string/bool",
                     cfg.register_var({"test.int", VarType::Int, 5, "", 0, 10,
                                       VarFlags::Persist, nullptr, nullptr}) &&
                     cfg.register_var({"test.float", VarType::Float, 0.5, "", 0, 1,
                                       VarFlags::Persist, count_change, &change_count}) &&
                     cfg.register_var({"test.str", VarType::String, 0, "a b\"c", 0, 0,
                                       VarFlags::Persist, nullptr, nullptr}) &&
                     cfg.register_var({"test.ro", VarType::Int, 7, "", 0, 10,
                                       VarFlags::ReadOnly, nullptr, nullptr})) && ok;
    i32 int_check = 0;
    ok = expect_true("config clamp rejects out of range and keeps old value",
                     !cfg.set_int("test.int", 42) && cfg.get_int("test.int", int_check) &&
                         int_check == 5) && ok;
    ok = expect_true("config read-only rejected", !cfg.set_int("test.ro", 3)) && ok;
    ok = expect_true("config on_change fires",
                     cfg.set_float("test.float", 0.75f) && change_count == 1) && ok;
    cfg.set_batch_persist(true);
    ok = expect_true("config batch suppresses on_change",
                     cfg.set_float("test.float", 0.25f) && change_count == 1) && ok;
    cfg.set_batch_persist(false);
    ok = expect_true("config batch flush fires once", change_count == 2) && ok;
    cfg.push_overrides();
    ok = expect_true("config override writes without persisting",
                     cfg.set_float("test.float", 0.99f) && cfg.pop_overrides()) && ok;
    f32 check_f = 0.0f;
    cfg.get_float("test.float", check_f);
    ok = expect_near("config override pop restores value", check_f, 0.25f) && ok;
    const std::string cfg_path = platform::temp_file_path("octa_selftest_cfg", 1, ".cfg");
    ok = expect_true("config write_cfg succeeds", cfg.write_cfg(cfg_path.c_str())) && ok;
    ConfigRegistry cfg2;
    cfg2.register_var({"test.int", VarType::Int, 0, "", 0, 10, VarFlags::Persist, nullptr, nullptr});
    cfg2.register_var({"test.float", VarType::Float, 0, "", 0, 1, VarFlags::Persist, nullptr, nullptr});
    cfg2.register_var({"test.str", VarType::String, 0, "", 0, 0, VarFlags::Persist, nullptr, nullptr});
    cfg2.register_var({"test.ro", VarType::Int, 0, "", 0, 10, VarFlags::ReadOnly, nullptr, nullptr});
    std::string str_v;
    i32 int_v = 0, ro_v = 0;
    ok = expect_true("config exec_cfg reads back equal", cfg2.exec_cfg(cfg_path.c_str()) &&
                         cfg2.get_int("test.int", int_v) && int_v == 5 &&
                         cfg2.get_float("test.float", check_f) &&
                         std::fabs(check_f - 0.25f) < 1e-5f &&
                         cfg2.get_string("test.str", str_v) && str_v == "a b\"c" &&
                         cfg2.get_int("test.ro", ro_v) && ro_v == 0) && ok;
    platform::remove_file(cfg_path);

    std::vector<std::string> tokens;
    std::string tok_err;
    ok = expect_true("command tokenize quotes and escapes",
                     CommandRegistry::tokenize("set name \"a \\\"b\\\" c\" 12", tokens, tok_err) &&
                         tokens.size() == 4 && tokens[0] == "set" && tokens[1] == "name" &&
                         tokens[2] == "a \"b\" c" && tokens[3] == "12") && ok;
    CommandRegistry cmds;
    std::string cmd_out;
    int cmd_calls = 0;
    auto cmd_cb = [](const std::vector<std::string> &, void *user, std::string &out) {
        ++(*static_cast<int *>(user));
        out = "ok";
        return true;
    };
    ok = expect_true("command register + execute i/f/s/b/v",
                     cmds.register_command("test.cmd", "ifsbv", cmd_cb, &cmd_calls) &&
                         cmds.execute("test.cmd 3 1.5 hello on a b", cmd_out) &&
                         cmd_out == "ok" && cmd_calls == 1) && ok;
    ok = expect_true("command rejects bad arg type",
                     !cmds.execute("test.cmd bad 1.5 hello on", cmd_out) &&
                         !cmds.execute("unknown.cmd", cmd_out)) && ok;

    FrameClock clock(1.0 / 60.0, 60);
    FrameClock::State cs{};
    u32 total_steps = 0;
    for (int i = 0; i < 3; ++i) {
        cs = clock.feed(16.0);
        total_steps += cs.fixed_steps;
    }
    ok = expect_true("frame_clock 3x16ms accum yields 2 fixed steps",
                     total_steps == 2 && cs.frame_index == 3) && ok;
    cs = clock.feed(33.0);
    ok = expect_true("frame_clock 33ms yields 2 steps", cs.fixed_steps == 2) && ok;
    cs = clock.feed(500.0);
    ok = expect_true("frame_clock 500ms clamps to 200ms",
                     cs.fixed_steps == 12 && cs.dt_sec <= 0.201) && ok;
    for (int i = 0; i < 70; ++i) cs = clock.feed(16.667);
    ok = expect_true("frame_clock 60-frame FPS history wraps", clock.history_count() == 60 &&
                         cs.fps > 55.0f && cs.fps < 65.0f) && ok;
    f64 wait_us = 0.0;
    ok = expect_true("frame_clock limit_frame first frame passes", clock.limit_frame(wait_us)) && ok;

    ok = expect_true("log ring buffer records messages", log_history_count() > 0 &&
                         !log_history().empty()) && ok;

    // ---- M6-2 数学 / BIH / 视锥断言 ----
    const mat4 inv_test = mat4::translate({3.0f, -2.0f, 1.0f}) *
                          mat4::rotate_y(0.7f) * mat4::scale({2.0f, 0.5f, 1.5f});
    const mat4 inv_prod = inv_test * inv_test.invert();
    ok = expect_point("mat4 invert restores identity",
                      inv_prod.transform_point({1.0f, 2.0f, 3.0f}),
                      {1.0f, 2.0f, 3.0f}, 1e-4f) && ok;
    const bvec bv = bvec::from_vec3({0.25f, -0.5f, 1.0f});
    ok = expect_point("bvec quantize/dequantize", bv.to_vec3(), {0.25f, -0.5f, 1.0f}, 1e-3f) && ok;
    Aabb box{{-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, 1.0f}};
    f32 t_hit = 0.0f;
    ok = expect_true("ray_sphere front hit",
                     ray_sphere_intersect({{0, 0, 5}, {0, 0, -1}}, {0, 0, 0}, 1.0f,
                                          0.0f, 20.0f, t_hit) &&
                         std::fabs(t_hit - 4.0f) < 1e-4f) && ok;
    ok = expect_true("ray_sphere miss",
                     !ray_sphere_intersect({{2, 0, 5}, {0, 0, -1}}, {0, 0, 0}, 1.0f,
                                           0.0f, 20.0f, t_hit)) && ok;
    ok = expect_true("ray_box nearest hit from negative direction",
                     ray_box_intersect({{0, 0, -5}, {0, 0, 1}}, box, 0.0f, 20.0f, t_hit) &&
                         std::fabs(t_hit - 4.0f) < 1e-4f) && ok;
    ok = expect_true("ray_box origin inside returns t_min",
                     ray_box_intersect({{0, 0, 0}, {1, 0, 0}}, box, 0.5f, 20.0f, t_hit) &&
                         std::fabs(t_hit - 0.5f) < 1e-4f) && ok;
    f32 u_hit = 0.0f, v_hit = 0.0f;
    ok = expect_true("ray_triangle front hit",
                     ray_triangle_intersect({{0, 0, 3}, {0, 0, -1}},
                                            {-1, -1, 0}, {1, -1, 0}, {0, 1, 0},
                                            true, t_hit, u_hit, v_hit) &&
                         std::fabs(t_hit - 3.0f) < 1e-4f) && ok;
    ok = expect_true("ray_triangle backface culled",
                     !ray_triangle_intersect({{0, 0, -3}, {0, 0, 1}},
                                             {-1, -1, 0}, {1, -1, 0}, {0, 1, 0},
                                             true, t_hit, u_hit, v_hit)) && ok;
    ok = expect_true("ray_cylinder side hit",
                     ray_cylinder_intersect({{0, 0, 2}, {1, 0, 0}}, {0, 0, 0}, 1.0f,
                                            4.0f, 0.0f, 20.0f, t_hit) &&
                         std::fabs(t_hit - 1.0f) < 1e-4f) && ok;

    const mat4 vp = mat4::perspective(radians(60.0f), 16.0f / 9.0f, 0.1f, 100.0f) *
                    mat4::look_at({0, 0, 5}, {0, 0, 0}, {0, 1, 0});
    world::Frustum frustum;
    frustum.set_from_view_proj(vp);
    ok = expect_true("frustum inside box is full",
                     frustum.test_aabb({{-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f}}) ==
                         world::Frustum::Visibility::Full) && ok;
    ok = expect_true("frustum behind camera is out",
                     frustum.test_aabb({{-1, -1, 8}, {1, 1, 10}}) ==
                         world::Frustum::Visibility::Out) && ok;
    ok = expect_true("frustum far beyond far plane is out",
                     frustum.test_sphere({0, 0, -120}, 1.0f) ==
                         world::Frustum::Visibility::Out) && ok;
    ok = expect_true("frustum crossing near plane is partial",
                     frustum.test_sphere({0, 0, 5.05f}, 0.2f) ==
                         world::Frustum::Visibility::Partial) && ok;
    ok = expect_true("frustum side directions out",
                     frustum.test_sphere({50, 0, 0}, 1.0f) ==
                             world::Frustum::Visibility::Out &&
                         frustum.test_sphere({0, 50, 0}, 1.0f) ==
                             world::Frustum::Visibility::Out) && ok;
    ok = expect_true("frustum distance buckets ordered",
                     world::Frustum::distance_bucket({0, 0, 0}, {0, 0, 10}) >
                         world::Frustum::distance_bucket({0, 0, 0}, {0, 0, 2})) && ok;
    ok = expect_true("BIH random ray consistency", run_bih_consistency_test()) && ok;

    // ---- M8 CPU self-test: quat / dual-quat / skinning / animation / cube world ----
    using namespace octa::resource;
    using namespace octa::world;
    const Quat q90 = Quat::from_axis_angle({0, 0, 1}, kPi * 0.5f);
    ok = expect_point("quat rotate_z 90deg", q90.rotate_vec({1, 0, 0}), {0, 1, 0}, 1e-4f) && ok;
    ok = expect_point("quat slerp 45deg", q90.slerp(Quat::identity(), 0.5f).rotate_vec({1, 0, 0}),
                      {std::cos(kPi * 0.25f), std::sin(kPi * 0.25f), 0}, 2e-3f) && ok;
    const DualQuat dq = DualQuat::from_translation_rotation({2, 3, 4}, q90);
    ok = expect_point("dual-quat to_mat4 translation",
                      dq.to_mat4().transform_point({0, 0, 0}), {2, 3, 4}, 1e-4f) && ok;
    ok = expect_point("dual-quat to_mat4 rotation+translation",
                      dq.to_mat4().transform_point({1, 0, 0}), {2, 4, 4}, 1e-4f) && ok;
    const DualQuat dq_half = DualQuat::identity().blend(
        DualQuat::from_translation_rotation({2, 3, 4}, Quat::identity()), 0.5f);
    ok = expect_point("dual-quat blend midpoint",
                      dq_half.to_mat4().transform_point({0, 0, 0}), {1, 1.5f, 2}, 1e-3f) && ok;
    std::vector<vec3> rest_p{{1, 0, 0}, {0, 1, 0}};
    std::vector<vec3> rest_n{{1, 0, 0}, {0, 1, 0}};
    std::vector<SkinWeight> sw{{0, 0, 0, 0, 1, 0, 0, 0}, {0, 0, 0, 0, 1, 0, 0, 0}};
    std::vector<vec3> out_dq_p, out_dq_n, out_lin_p, out_lin_n;
    const std::vector<DualQuat> bone_dq{dq};
    const std::vector<mat4> bone_mat{dq.to_mat4()};
    ok = expect_true("skin dual-quat and linear agree",
                     skin_dual_quat(rest_p, rest_n, sw, bone_dq, out_dq_p, out_dq_n) &&
                         skin_linear(rest_p, rest_n, sw, bone_mat, out_lin_p, out_lin_n) &&
                         (out_dq_p[0] - out_lin_p[0]).length() < 1e-3f &&
                         (out_dq_n[0] - out_lin_n[0]).length() < 1e-3f) && ok;
    Skeleton skel;
    skel.joints.push_back({"root", -1, {1, 0, 0}, Quat::identity(), {1, 1, 1},
                           mat4::translate({-1, 0, 0})});
    AnimationClip clip;
    clip.duration = 2.0f;
    clip.tracks.resize(1);
    clip.tracks[0].translations.push_back({0.0f, {1, 0, 0}});
    clip.tracks[0].translations.push_back({2.0f, {3, 0, 0}});
    const Pose pose0 = AnimationSampler::sample(skel, clip, 0.0f, true);
    const Pose pose1 = AnimationSampler::sample(skel, clip, 1.0f, true);
    const Pose pose_wrap = AnimationSampler::sample(skel, clip, 2.5f, true);
    ok = expect_point("AnimationSampler t=0", pose0.joints[0].translation, {1, 0, 0}) && ok;
    ok = expect_point("AnimationSampler t=1 midpoint", pose1.joints[0].translation, {2, 0, 0}) && ok;
    ok = expect_point("AnimationSampler loop wrap", pose_wrap.joints[0].translation,
                      {1.5f, 0, 0}) && ok;
    const std::vector<DualQuat> bind_dq =
        skel.evaluate_dual_quats(AnimationSampler::local_matrices(pose0, skel));
    ok = expect_point("Skeleton bind pose skin matrix is identity",
                      bind_dq[0].to_mat4().transform_point({1, 2, 3}), {1, 2, 3}, 1e-4f) && ok;

    CubeWorld cw(3);
    cw.set_cube(1, 1, 1, CubeKind::Solid, 1);
    CubeNode cube_node;
    CubeRayHit cube_hit;
    ok = expect_true("CubeWorld get_cube and raycast",
                     cw.get_cube(1, 1, 1, cube_node) && cube_node.kind == CubeKind::Solid &&
                         cw.raycast(Ray{{1.5f, 6.0f, 1.5f}, {0, -1, 0}}, 10.0f, cube_hit) &&
                         std::fabs(cube_hit.dist - 4.0f) < 1e-3f &&
                         std::fabs(cube_hit.normal.y - 1.0f) < 1e-3f) && ok;
    CubeWorld cw2(4);
    ok = expect_true("CubeWorld subdivide/collapse",
                     cw2.subdivide(2, 2, 2) && cw2.cube_count() == 9 &&
                         cw2.collapse(2, 2, 2, CubeKind::Empty) && cw2.cube_count() == 1) && ok;
    LightmapData lm;
    ok = expect_true("bake_simple_lightmap valid",
                     bake_simple_lightmap(cw, lm, 16) && lm.valid() &&
                         lm.sample(0.25f, 0.25f).w == 1.0f) && ok;
    Pvs pvs;
    ok = expect_true("PVS self-visible",
                     pvs.compute_from_world(cw, 4) && pvs.is_visible(0, 0) &&
                         pvs.visible_count(0) >= 1) && ok;

    // ---- M9 CPU self-test: ECS / prefab / UI / undo stack ----
    {
        struct Pos { f32 x = 0, y = 0; };
        struct Vel { f32 x = 0, y = 0; };
        struct Tag { i32 value = 0; };
        ecs::World w;
        const ecs::ComponentId pos_id = w.register_component<Pos>("self.pos");
        const ecs::ComponentId vel_id = w.register_component<Vel>("self.vel");
        w.register_component<Tag>("self.tag");
        ok = expect_true("ecs register component names/ids",
                         pos_id != ecs::kInvalidComponent && vel_id != pos_id &&
                             w.component_type_count() == 3 &&
                             std::string(w.component_name(pos_id)) == "self.pos" &&
                             w.component_id<Pos>() == pos_id) && ok;
        const ecs::Entity ea = w.create_entity();
        const ecs::Entity eb = w.create_entity();
        const ecs::Entity ec_ent = w.create_entity();
        w.add<Pos>(ea, Pos{1.0f, 2.0f});
        w.add<Pos>(eb, Pos{3.0f, 4.0f});
        w.add<Vel>(eb, Vel{0.5f, 0.25f});
        w.add<Pos>(ec_ent, Pos{5.0f, 6.0f});
        w.add<Tag>(ec_ent, Tag{42});
        Pos *pos_a = w.get<Pos>(ea);
        for (int i = 0; i < 64; ++i) {
            w.add<Pos>(w.create_entity(), Pos{static_cast<f32>(i), 0.0f});
        }
        ok = expect_true("ecs component pointers stable across allocations",
                         pos_a && w.get<Pos>(ea) == pos_a && pos_a->x == 1.0f) && ok;
        u32 moved = 0;
        w.each<Pos, Vel>([&](ecs::Entity e, Pos &p, Vel &v) {
            if (e == eb) {
                p.x += v.x * 10.0f;
                ++moved;
            }
        });
        const auto both = w.entities_with<Pos, Vel>();
        ok = expect_true("ecs multi-component query each/entities_with",
                         both.size() == 1 && both[0] == eb && w.get<Pos>(eb)->x == 8.0f &&
                             moved == 1 && w.component_count<Pos>() == 67) && ok;
        ok = expect_true("ecs component remove",
                         w.remove<Vel>(eb) && !w.has<Vel>(eb) && w.get<Vel>(eb) == nullptr &&
                             w.entities_with<Pos, Vel>().empty()) && ok;
        const u32 eb_slot = ecs::entity_slot(eb);
        const bool destroyed = w.destroy_entity(eb);
        const ecs::Entity reused = w.create_entity();
        ok = expect_true("ecs destroy invalidates id + slot reuse new generation",
                         destroyed && !w.valid(eb) && w.valid(reused) && reused != eb &&
                             ecs::entity_slot(reused) == eb_slot &&
                             w.get<Pos>(reused) == nullptr &&
                             w.entity_count() == w.entities().size()) && ok;
        w.add<Tag>(reused, Tag{7});
        std::vector<int> sys_order;
        const ecs::SystemId sys_b = w.add_system(
            "b", [&](ecs::World &, f32) { sys_order.push_back(2); }, 1);
        const ecs::SystemId sys_a = w.add_system(
            "a", [&](ecs::World &, f32) { sys_order.push_back(1); }, 0);
        w.add_system("c_disabled", [&](ecs::World &, f32) { sys_order.push_back(3); }, -1);
        ok = expect_true("ecs system enable/disable",
                         w.set_system_enabled(3, false) && !w.system_enabled(3) &&
                             w.system_count() == 3) && ok;
        w.run_systems(0.016f);
        ok = expect_true("ecs systems run ordered by priority and skip disabled",
                         sys_order.size() == 2 && sys_order[0] == 1 && sys_order[1] == 2 &&
                             w.system_run_count(sys_a) == 1 && w.system_run_count(sys_b) == 1) && ok;
        w.set_system_enabled(3, true);
        w.run_systems(0.016f);
        ok = expect_true("ecs re-enabled system runs first by priority",
                         sys_order.size() == 5 && sys_order[2] == 3 &&
                             sys_order[3] == 1 && sys_order[4] == 2 && w.system_run_count(3) == 1) && ok;
        const bool p_invalid = w.set_parent(eb, ea);
        const ecs::Entity parent = w.create_entity();
        const ecs::Entity child = w.create_entity();
        const ecs::Entity grand = w.create_entity();
        const bool p_ok = w.set_parent(child, parent) && w.set_parent(grand, child) &&
                          w.parent_of(child) == parent && w.children_of(parent).size() == 1 &&
                          w.is_descendant(grand, parent) && !w.is_descendant(parent, grand);
        const bool cycle_rejected = !w.set_parent(parent, grand) && !w.set_parent(parent, parent);
        w.destroy_entity(child);
        const bool orphan_ok = w.valid(grand) && w.parent_of(grand) == ecs::kInvalidEntity &&
                               w.children_of(parent).empty();
        ok = expect_true("ecs hierarchy parent/children/is_descendant/cycle/orphan cleanup",
                         !p_invalid && p_ok && cycle_rejected && orphan_ok) && ok;
        struct Ping { int v; };
        int sum = 0;
        w.subscribe<Ping>([&](const Ping &p) { sum += p.v; });
        w.subscribe<Ping>([&](const Ping &p) { sum += p.v * 10; });
        w.send(Ping{3});
        ok = expect_true("ecs events subscribe/send",
                         sum == 33 && w.subscriber_count<Ping>() == 2) && ok;
        w.clear();
        ok = expect_true("ecs clear empties entities/components but keeps systems/events",
                         w.entity_count() == 0 && w.component_count<Pos>() == 0 &&
                             w.system_count() == 3 && w.subscriber_count<Ping>() == 2) && ok;
    }
    {
        // ECS create_entity_reserved 与 free list 一致性（第 9 轮遗留修复）
        ecs::World w;
        const ecs::Entity a = w.create_entity();
        const ecs::Entity b = w.create_entity();
        const bool killed = w.destroy_entity(a);
        const ecs::Entity r = w.create_entity_reserved(ecs::entity_slot(a), 7);
        const ecs::Entity c = w.create_entity();
        const std::vector<ecs::Entity> es = w.entities();
        bool unique_slots = true;
        for (std::size_t i = 0; i < es.size(); ++i) {
            for (std::size_t j = i + 1; j < es.size(); ++j) {
                if (ecs::entity_slot(es[i]) == ecs::entity_slot(es[j])) unique_slots = false;
            }
        }
        ok = expect_true("ecs reserved slot removed from free list (no duplicate allocation)",
                         killed && r != ecs::kInvalidEntity && w.valid(r) && w.valid(b) &&
                             c != ecs::kInvalidEntity && ecs::entity_slot(r) == ecs::entity_slot(a) &&
                             ecs::entity_slot(c) != ecs::entity_slot(r) &&
                             ecs::entity_generation(r) == 7 && es.size() == 3 && unique_slots) && ok;
        ecs::World w2;
        const ecs::Entity hi = w2.create_entity_reserved(3, 2);
        const ecs::Entity z0 = w2.create_entity();
        const ecs::Entity z1 = w2.create_entity();
        const ecs::Entity z2 = w2.create_entity();
        const ecs::Entity z4 = w2.create_entity();
        const u32 gap_s0 = ecs::entity_slot(z0), gap_s1 = ecs::entity_slot(z1),
                  gap_s2 = ecs::entity_slot(z2);
        const bool gaps_are_012 = (gap_s0 == 0 || gap_s0 == 1 || gap_s0 == 2) &&
                                  (gap_s1 == 0 || gap_s1 == 1 || gap_s1 == 2) &&
                                  (gap_s2 == 0 || gap_s2 == 1 || gap_s2 == 2) &&
                                  gap_s0 != gap_s1 && gap_s0 != gap_s2 && gap_s1 != gap_s2;
        ok = expect_true("ecs reserved beyond capacity fills gaps then continues without clobber",
                         hi != ecs::kInvalidEntity && w2.valid(hi) && w2.valid(z0) && w2.valid(z1) &&
                             w2.valid(z2) && w2.valid(z4) && gaps_are_012 &&
                             ecs::entity_slot(z4) == 4 && w2.entity_count() == 5) && ok;
    }
    {
        // 配置单一事实源 helper（Engine 与 qot 路径共用）
        ConfigRegistry cfg;
        app::register_engine_cvars(cfg);
        script::SceneConfig sc;
        sc.title = "HelperScene";
        sc.window_width = 800;
        sc.window_height = 600;
        sc.post_vignette = 0.42f;
        sc.post_bloom = 1.25f;
        sc.texture_cells = 6;
        sc.render_msaa = 2;
        app::write_scene_config_to(cfg, sc);
        const script::SceneConfig back = app::read_scene_config_from(cfg);
        const bool round_ok =
            back.title == "HelperScene" && back.window_width == 800 && back.window_height == 600 &&
            back.texture_cells == 6 && back.render_msaa == 2 &&
            std::fabs(back.post_vignette - 0.42f) < 1e-4f &&
            std::fabs(back.post_bloom - 1.25f) < 1e-4f;
        const std::string cfg_path = platform::temp_file_path("octa_st_cfg", 3, ".cfg");
        {
            std::ofstream f(cfg_path, std::ios::trunc);
            f << "post.vignette 0.11\nwindow.title \"Cfg Title\"\ntexture.cells 9\n";
        }
        const bool exec_ok = cfg.exec_cfg(cfg_path.c_str());
        const script::SceneConfig over = app::read_scene_config_from(cfg);
        const bool override_ok =
            exec_ok && std::fabs(over.post_vignette - 0.11f) < 1e-4f &&
            over.title == "Cfg Title" && over.texture_cells == 9;
        platform::remove_file(cfg_path);
        ok = expect_true("engine config helpers: SceneConfig<->ConfigRegistry round-trip",
                         round_ok) && ok;
        ok = expect_true("engine config helpers: cfg override applied through shared registry",
                         override_ok) && ok;
    }
    {
        using namespace octa::editor;
        Prefab pf;
        pf.name = "selftest";
        PrefabEntity e;
        e.name = "n";
        e.position = {1.0f, 2.0f, 3.5f};
        e.has_camera = true;
        e.camera.fov_deg = 67.0f;
        e.camera.active = true;
        e.has_animation = true;
        e.animation.mesh_name = "md2_hero";
        e.animation.clip = "walk";
        e.animation.time = 0.75f;
        e.animation.speed = 1.5f;
        e.animation.loop = false;
        e.animation.dual_quat = false;
        e.has_instance_group = true;
        e.instance_group.mesh_name = "cube";
        mat4 inst;
        inst.m[12] = 2.5f;
        e.instance_group.transforms.push_back(inst);
        e.custom_components.push_back({"selftest.charge", {9, 8, 7, 6}});
        pf.entities.push_back(e);
        std::vector<u8> bytes;
        Prefab dec;
        ok = expect_true("prefab encode/decode round-trip",
                         encode_prefab(pf, bytes) && decode_prefab(bytes, dec) &&
                             dec.entities.size() == 1 && dec.entities[0].has_camera &&
                             std::fabs(dec.entities[0].camera.fov_deg - 67.0f) < 1e-4f &&
                             std::fabs(dec.entities[0].position.z - 3.5f) < 1e-4f) && ok;
        ok = expect_true("prefab v2 animation/instance-group/custom round-trip",
                         dec.entities[0].has_animation &&
                             dec.entities[0].animation.mesh_name == "md2_hero" &&
                             dec.entities[0].animation.clip == "walk" &&
                             std::fabs(dec.entities[0].animation.time - 0.75f) < 1e-4f &&
                             std::fabs(dec.entities[0].animation.speed - 1.5f) < 1e-4f &&
                             !dec.entities[0].animation.loop && !dec.entities[0].animation.dual_quat &&
                             dec.entities[0].has_instance_group &&
                             dec.entities[0].instance_group.mesh_name == "cube" &&
                             dec.entities[0].instance_group.transforms.size() == 1 &&
                             std::fabs(dec.entities[0].instance_group.transforms[0].m[12] - 2.5f) <
                                 1e-4f &&
                             dec.entities[0].custom_components.size() == 1 &&
                             dec.entities[0].custom_components[0].name == "selftest.charge" &&
                             dec.entities[0].custom_components[0].bytes ==
                                 std::vector<u8>({9, 8, 7, 6})) && ok;
        bytes[0] = 'Z';
        ok = expect_true("prefab bad magic rejected", !decode_prefab(bytes, dec)) && ok;
    }
    {
        using namespace octa::editor;
        UiDrawList dl;
        dl.rect(0.0f, 0.0f, 10.0f, 10.0f, {1.0f, 1.0f, 1.0f, 1.0f});
        dl.panel({10.0f, 10.0f, 20.0f, 20.0f}, {0.5f, 0.5f, 0.5f, 1.0f}, {1.0f, 0.0f, 0.0f, 1.0f});
        dl.text(2.0f, 2.0f, "AB", {1.0f, 1.0f, 1.0f, 1.0f}, 1.0f);
        ok = expect_true("ui draw list quad/glyph counts",
                         dl.quad_count == 8 && dl.glyph_count == 2 &&
                             dl.vertex_count() == 48) && ok;
        std::vector<u8> atlas;
        u32 aw = 0, ah = 0;
        generate_ui_font_atlas(atlas, aw, ah);
        u32 lit = 0;
        for (std::size_t i = 0; i < atlas.size(); i += 4) {
            if (atlas[i] == 255) ++lit;
        }
        ok = expect_true("ui font atlas 128x64 with glyph + white pixels",
                         aw == 128 && ah == 64 && lit > 500) && ok;
        UiContext ctx;
        ctx.mouse_x = 5.0f;
        ctx.mouse_y = 5.0f;
        ctx.mouse_pressed = true;
        const bool c1 = ctx.click(11, {0.0f, 0.0f, 10.0f, 10.0f});
        ctx.mouse_pressed = false;
        const bool c2 = ctx.click(12, {0.0f, 0.0f, 10.0f, 10.0f});
        ctx.mouse_x = 100.0f;
        ctx.mouse_pressed = true;
        const bool c3 = ctx.click(13, {0.0f, 0.0f, 10.0f, 10.0f});
        ok = expect_true("ui context click only on press inside rect",
                         c1 && !c2 && !c3 && ctx.clicked_id == 11 && ctx.click_count == 1) && ok;
    }
    {
        using namespace octa::editor;
        UndoStack us(2);
        SceneState a, b, c;
        us.push("a", a, b);
        us.push("b", b, c);
        const bool ok1 = us.undo_count() == 2 && !us.can_redo() && us.next_undo_label() == "b";
        us.push("c", a, c);
        ok = expect_true("undo stack labels + depth trim",
                         ok1 && us.undo_count() == 2 && us.next_undo_label() == "c" &&
                             us.next_redo_label().empty()) && ok;
    }
    {
        using namespace octa::world;
        CubeWorld wall(4);
        for (i32 y = 0; y < 16; ++y)
            for (i32 z = 0; z < 16; ++z) wall.set_cube(5, y, z, CubeKind::Solid, 1);
        Pvs pvs;
        const bool built = pvs.compute_from_world(wall, 4);
        pvs.set_view_cell({10.0f, 8.0f, 8.0f});
        ok = expect_true("pvs view cells + conservative shaft",
                         built && pvs.stats().view_cells == 64 &&
                             pvs.stats().occluder_nodes <= 4 &&
                             pvs.stats().dedup_saved > 0 &&
                             pvs.is_occluded({{1.5f, 6.0f, 6.0f}, {2.5f, 7.0f, 7.0f}}) &&
                             !pvs.is_occluded({{9.5f, 6.0f, 6.0f}, {10.5f, 7.0f, 7.0f}})) && ok;
        BakeParams bp;
        bp.atlas_size = 128;
        bp.max_surface_size = 4;
        bp.color_variation = 0.0f;
        bp.shadows = false;
        bp.bounce = 0.0f;
        bp.lighterror = 255;
        BakeLight sun;
        sun.dir = {0.0f, -1.0f, 0.0f};
        LightmapSet lm;
        const bool baked = bake_lightmaps(wall, {sun}, lm, bp);
        ok = expect_true("lightmap atlas bake + constant collapse + dedup",
                         baked && lm.valid() && !lm.atlases.empty() &&
                             lm.stats.constant_faces > 0 && lm.stats.dedup > 0 &&
                             lm.surfaces.size() == lm.stats.surfaces) && ok;
        LightmappedCubeMesh cm;
        const bool mesh_ok = build_lightmapped_cube_mesh(wall, lm, cm, 1.0f, &pvs,
                                                         {10.0f, 8.0f, 8.0f});
        ok = expect_true("lightmapped cube mesh + PVS face cull",
                         mesh_ok && cm.valid() && cm.culled_faces > 0 &&
                             cm.total_faces == lm.surfaces.size()) && ok;
    }

    if (ok) {
        log(LogLevel::Info, "[self-test] ALL PASSED");
    } else {
        log(LogLevel::Error, "[self-test] FAILED");
    }
    return ok;
}


}  // namespace octa::verify
