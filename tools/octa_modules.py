#!/usr/bin/env python3
"""OctaEngine optional module configuration.

Single source of truth for module source lists and link dependency DAG.
Generates build/modules.mk consumed by the Makefile, so only selected
modules (and their transitive dependencies) are compiled and archived.

Usage:
  python tools/octa_modules.py --list
  python tools/octa_modules.py --modules core,platform,rhi --emit-mk build/modules.mk
  python tools/octa_modules.py --disable editor,app,verify --emit-mk build/modules.mk
  python tools/octa_modules.py --modules core,platform,rhi --config
"""

import argparse
import os
import sys

MODULES = {
    "core": [
        "src/core/cfg_doc.cpp",
        "src/core/config.cpp",
        "src/core/command.cpp",
        "src/core/frame_clock.cpp",
        "src/core/log.cpp",
    ],
    "config": [
        "src/config/hot_reload.cpp",
        "src/config/scene_layout.cpp",
        "src/config/ui_layout.cpp",
    ],
    "ecs": [
        "src/ecs/ecs.cpp",
    ],
    "platform": [
        "src/platform/paths.cpp",
        "src/platform/process.cpp",
        "src/platform/system.cpp",
        "src/platform/filesystem.cpp",
        "src/platform/file_lock.cpp",
        "src/platform/win32_window.cpp",
        "src/platform/win32_font.cpp",
    ],
    "rhi": [
        "src/rhi/gl/gl_loader.cpp",
        "src/rhi/gl/gl_device.cpp",
    ],
    "world": [
        "src/world/bih.cpp",
        "src/world/character.cpp",
        "src/world/cube_world.cpp",
        "src/world/frustum.cpp",
        "src/world/lightmap.cpp",
        "src/world/ogz_loader.cpp",
        "src/world/pvs.cpp",
        "src/world/visibility.cpp",
    ],
    "resource": [
        "src/resource/animated_mesh.cpp",
        "src/resource/animation.cpp",
        "src/resource/bsp_loader.cpp",
        "src/resource/image.cpp",
        "src/resource/iqm_loader.cpp",
        "src/resource/md2_loader.cpp",
        "src/resource/md3_loader.cpp",
        "src/resource/md5_loader.cpp",
        "src/resource/obj_loader.cpp",
        "src/resource/resource_registry.cpp",
        "src/resource/smd_loader.cpp",
        "src/resource/vfs.cpp",
    ],
    "script": [
        "src/script/qot_host.cpp",
        "src/script/scene_config.cpp",
    ],
    "scene": [
        "src/scene/scene.cpp",
        "src/scene/scene_manager.cpp",
    ],
    "io": [
        "src/io/scene_format.cpp",
    ],
    "render": [
        "src/render/renderer.cpp",
        "src/render/deferred.cpp",
    ],
    "editor": [
        "src/editor/editor.cpp",
        "src/editor/font.cpp",
        "src/editor/prefab.cpp",
        "src/editor/ui.cpp",
        "src/editor/undo.cpp",
    ],
    "i18n": [
        "src/i18n/localization.cpp",
    ],
    "app": [
        "src/app/engine.cpp",
        "src/app/demo_scene.cpp",
    ],
    "security": [
        "src/security/hash.cpp",
        "src/security/integrity.cpp",
        "src/security/sealed.cpp",
        "src/security/cfi.cpp",
        "src/security/telemetry.cpp",
    ],
    "gameplay": [
        "src/gameplay/ai.cpp",
        "src/gameplay/gameplay.cpp",
        "src/gameplay/nav.cpp",
    ],
    "net": [
        "src/net/net.cpp",
        "src/net/sync.cpp",
        "src/net/persistence.cpp",
        "src/net/router.cpp",
        "src/net/gameplay_bridge.cpp",
    ],
    "texcodec": [
        "src/texcodec/texcodec.cpp",
        "src/texcodec/bc7.cpp",
        "src/texcodec/astc.cpp",
    ],
    "parse": [
        "src/parse/lex.cpp",
        "src/parse/parse.cpp",
    ],
    "audio": [
        "src/audio/audio_core.cpp",
        "src/audio/audio_device.cpp",
    ],
    "video": [
        "src/video/video.cpp",
        "src/video/player.cpp",
    ],
    "particle": [
        "src/particle/particle.cpp",
        "src/particle/particle_io.cpp",
        "src/particle/particle_gpu.cpp",
        "src/particle/particle_renderer.cpp",
    ],
    "verify": [
        "src/verify/verify.cpp",
    ],
}

DEPS = {
    "core": [],
    "ecs": ["core"],
    "platform": ["core"],
    "rhi": ["core", "platform"],
    "world": ["core", "platform", "rhi"],
    "resource": ["core", "platform", "rhi", "world"],
    "script": ["core", "platform"],
    "scene": ["core", "ecs", "platform", "rhi", "world", "resource"],
    "io": ["core", "platform", "resource", "scene"],
    "render": ["core", "platform", "rhi", "world", "resource", "scene", "script"],
    "editor": ["core", "platform", "rhi", "world", "resource", "scene", "render", "i18n"],
    "i18n": ["core"],
    "config": ["core", "platform", "resource", "scene", "io", "editor"],
    "app": ["core", "ecs", "platform", "rhi", "world", "resource", "script",
            "scene", "io", "render", "editor", "i18n", "security", "config"],
    "security": ["core", "platform"],
    "gameplay": ["core"],
    "net": ["core", "platform", "resource", "security", "gameplay"],
    "texcodec": ["core"],
    "parse": ["core"],
    "audio": ["core", "platform"],
    "video": ["core", "resource"],
    "particle": ["core", "rhi"],
    "verify": ["core", "ecs", "platform", "rhi", "world", "resource", "script",
               "scene", "io", "render", "editor", "app", "texcodec"],
}

MINIMAL_CORE = ["core", "platform", "rhi"]


def parse_csv(value):
    if not value:
        return []
    return [x.strip() for x in value.split(",") if x.strip()]


def resolve(selected, disabled):
    unknown = [m for m in selected + disabled if m not in MODULES]
    if unknown:
        raise SystemExit("octa_modules: unknown module(s): " + ", ".join(unknown))
    if selected:
        wanted = set(selected)
    else:
        wanted = set(MODULES)
    wanted -= set(disabled)
    # 传递依赖闭包
    changed = True
    while changed:
        changed = False
        for m in list(wanted):
            for d in DEPS[m]:
                if d not in wanted and d not in disabled:
                    wanted.add(d)
                    changed = True
    # 按依赖拓扑排序（稳定顺序）
    order = []
    while len(order) < len(wanted):
        progressed = False
        for m in MODULES:
            if m not in wanted or m in order:
                continue
            if all(d in order for d in DEPS[m]):
                order.append(m)
                progressed = True
        if not progressed:
            raise SystemExit("octa_modules: dependency cycle detected")
    return order


def obj_path(src):
    base = os.path.splitext(os.path.basename(src))[0]
    return "build/obj/" + base + ".o"


def emit_makefile(order, path, selected, disabled):
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    lines = [
        "# Generated by tools/octa_modules.py (do not edit by hand)",
        "OCTA_ENABLED_MODULES := " + " ".join(order),
        "OCTA_FULL_BUILD := " + ("1" if not selected and not disabled else "0"),
        "OCTA_MINIMAL_OK := " + ("1" if all(m in order for m in MINIMAL_CORE) else "0"),
        "",
        "OCTA_SRCS := " + " ".join(src for m in order for src in MODULES[m]),
        "",
        "OCTA_LIBS := " + " ".join("build/libocta_" + m + ".a" for m in order),
        "",
    ]
    for m in order:
        objs = " ".join(obj_path(s) for s in MODULES[m])
        lines.append("build/libocta_" + m + ".a: " + objs)
        lines.append("\t$(AR) rcs \"$(subst /,\\,$@)\" $^")
        lines.append("")
    with open(path, "w", encoding="utf-8") as f:
        f.write("\n".join(lines))


def emit_config(order, path):
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        f.write("# Generated module configuration (include from Makefile via OCTA_CONFIG)\n")
        f.write("OCTA_MODULES := " + ",".join(order) + "\n")


def print_list(order=None):
    for m in MODULES:
        deps = ", ".join(DEPS[m]) or "(none)"
        print("  %-10s deps: %-60s sources: %d" % (m, deps, len(MODULES[m])))
    if order is not None:
        print("enabled (%d): %s" % (len(order), " ".join(order)))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--modules", default="")
    ap.add_argument("--disable", default="")
    ap.add_argument("--emit-mk", default="")
    ap.add_argument("--config", default="")
    ap.add_argument("--list", action="store_true")
    args = ap.parse_args()
    selected = parse_csv(args.modules)
    disabled = parse_csv(args.disable)
    order = resolve(selected, disabled)
    if args.list:
        print_list(order)
    if args.emit_mk:
        emit_makefile(order, args.emit_mk, selected, disabled)
    if args.config:
        emit_config(order, args.config)
    return 0


if __name__ == "__main__":
    sys.exit(main())
