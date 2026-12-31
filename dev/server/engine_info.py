"""Engine introspection: paths, modules, artifacts, make targets."""
import os
import re
import subprocess
import sys
import time

_MODULE_ROW = re.compile(r"^\s{2}(\S+)\s+deps:\s+(.+?)\s+sources:\s+(\d+)\s*$")
_ENABLED_ROW = re.compile(r"^enabled \((\d+)\):\s*(.+)$", re.M)
_PHONY_ROW = re.compile(r"^\.PHONY\s*:\s*(.+)$")


def check_paths(engine_root):
    root = os.path.abspath(engine_root or "")
    exists = lambda rel: os.path.exists(os.path.join(root, rel))
    return {
        "root": root,
        "exists": os.path.isdir(root),
        "makefile": exists("Makefile"),
        "src": exists("src"),
        "modules_tool": exists(os.path.join("tools", "octa_modules.py")),
        "bin": exists("bin"),
        "build": exists("build"),
    }


def is_valid_root(paths):
    return paths["exists"] and paths["makefile"] and paths["src"]


def list_modules(engine_root):
    """Run tools/octa_modules.py --list and parse its rows."""
    root = os.path.abspath(engine_root or "")
    script = os.path.join(root, "tools", "octa_modules.py")
    if not os.path.isfile(script):
        return {"error": "tools/octa_modules.py not found", "modules": [], "enabled": None}
    try:
        out = subprocess.run([sys.executable, script, "--list"], capture_output=True,
                             text=True, encoding="utf-8", errors="replace",
                             timeout=30, cwd=root)
    except (OSError, subprocess.SubprocessError) as exc:
        return {"error": str(exc), "modules": [], "enabled": None}
    modules = []
    for line in (out.stdout or "").splitlines():
        m = _MODULE_ROW.match(line)
        if not m:
            continue
        deps = m.group(2).strip()
        modules.append({
            "name": m.group(1),
            "deps": [] if deps.startswith("(none)") else
                    [d.strip() for d in deps.split(",") if d.strip()],
            "sources": int(m.group(3)),
        })
    enabled = None
    m = _ENABLED_ROW.search(out.stdout or "")
    if m:
        enabled = {"count": int(m.group(1)), "names": m.group(2).split()}
    return {"modules": modules, "enabled": enabled}


def list_artifacts(engine_root):
    bin_dir = os.path.join(os.path.abspath(engine_root or ""), "bin")
    artifacts = []
    if not os.path.isdir(bin_dir):
        return artifacts
    for name in sorted(os.listdir(bin_dir)):
        path = os.path.join(bin_dir, name)
        if not os.path.isfile(path):
            continue
        st = os.stat(path)
        artifacts.append({
            "name": name,
            "size": st.st_size,
            "mtime": time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(st.st_mtime)),
        })
    return artifacts


def makefile_targets(engine_root):
    makefile = os.path.join(os.path.abspath(engine_root or ""), "Makefile")
    targets = []
    try:
        with open(makefile, "r", encoding="utf-8", errors="replace") as f:
            for line in f:
                m = _PHONY_ROW.match(line)
                if not m:
                    continue
                for t in m.group(1).split():
                    if not t.startswith(".") and t not in targets:
                        targets.append(t)
    except OSError:
        pass
    return targets


def engine_overview(engine_root):
    paths = check_paths(engine_root)
    artifacts = list_artifacts(engine_root) if paths["bin"] else []
    return {
        "paths": paths,
        "valid": is_valid_root(paths),
        "artifact_count": len(artifacts),
        "targets": makefile_targets(engine_root),
    }


def module_closure(engine_root, include=None, disable=None):
    """Resolve module selection via tools/octa_modules.py; returns the enabled
    closure (same computation the engine build uses) plus expected libraries."""
    root = os.path.abspath(engine_root or "")
    script = os.path.join(root, "tools", "octa_modules.py")
    if not os.path.isfile(script):
        return {"error": "tools/octa_modules.py not found"}
    args = [sys.executable, script]
    if include:
        args += ["--modules", ",".join(include)]
    if disable:
        args += ["--disable", ",".join(disable)]
    args += ["--list"]
    try:
        out = subprocess.run(args, capture_output=True, text=True,
                             encoding="utf-8", errors="replace", timeout=30, cwd=root)
    except (OSError, subprocess.SubprocessError) as exc:
        return {"error": str(exc)}
    if out.returncode != 0:
        msg = (out.stderr or out.stdout or "").strip().splitlines()
        return {"error": msg[-1][:300] if msg else "octa_modules.py failed (%d)" % out.returncode}
    m = _ENABLED_ROW.search(out.stdout or "")
    if not m:
        return {"error": "cannot parse enabled line from octa_modules.py"}
    names = m.group(2).split()
    return {
        "include": list(include or []),
        "disable": list(disable or []),
        "closure": names,
        "libs": ["build/libocta_%s.a" % n for n in names],
    }
