"""Environment checks with fix-up guidance (guidance never contains downloads)."""
import os
import re
import shutil
import subprocess
import sys
import tempfile

from .store import now_iso

# status: ok | missing | warn
_GUIDES = {
    "python": [
        "本平台自身需要 Python 3.8+ 运行。",
        "在命令行运行 python --version 确认可用；若无法运行，检查 Python 安装目录是否已加入 PATH。",
    ],
    "gxx": [
        "引擎主链使用 g++（MinGW-w64，C++17）编译。",
        "若已安装 MinGW-w64：把其 bin 目录加入系统 PATH 环境变量，重启本平台后点「重新检测」。",
        "验证：命令行运行 g++ --version 应输出版本信息。",
    ],
    "make": [
        "构建入口为 mingw32-make（MinGW-w64 自带）或 make。",
        "确保其所在目录已加入 PATH，重启本平台后重新检测。",
        "验证：命令行运行 mingw32-make --version。",
        "若 make 暂不可用，可在「编译排线 → 构建流水线」中直接输入完整自定义构建命令。",
    ],
    "engine_source": [
        "平台需要指向引擎源码根目录（内含 Makefile 与 src/）。",
        "在「关于环境 → 路径设置」中填写引擎源码根目录并保存，然后重新检测。",
    ],
    "zlib": [
        "引擎主链链接 -lz（zlib）。检测方式：用 g++ 在临时目录编译并链接一个最小程序。",
        "缺失时安装/修复 MinGW-w64 发行版中的 libz（其 bin 目录加入 PATH 即可被 g++ 找到），重启平台后重新检测。",
    ],
    "engine_bin": [
        "尚未发现引擎产物（bin/octa.exe），不影响环境就绪判定。",
        "环境其余项就绪后，到「编译排线 → 构建流水线」选择目标 all 执行一次完整构建。",
    ],
    "build_dir": [
        "构建输出目录 build/ 尚不存在，首次构建时自动创建，无需手动处理。",
    ],
    "qot": [
        "qot 工具链（qotc.exe）未找到或不可执行。qot 为可选脚本/配置层：未部署 qot 不影响编译服务（构建时会自动跳过 qot 产物）。",
        "若需要 qot：在「关于环境 → 路径设置」填写 qot 根目录（内含 qotc.exe 与 runtime/），保存后重新检测。",
    ],
}


def _item(key, name, status, detail):
    return {"key": key, "name": name, "status": status,
            "detail": detail, "guide": list(_GUIDES.get(key, []))}


def _run_first_line(cmd):
    try:
        out = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8",
                             errors="replace", timeout=15)
    except (OSError, subprocess.SubprocessError):
        return None
    lines = (out.stdout or out.stderr or "").strip().splitlines()
    return lines[0].strip() if lines else ""


def check_python():
    version = ".".join(str(v) for v in sys.version_info[:3])
    return _item("python", "Python 运行时", "ok", "Python %s（本平台运行于其上）" % version)


def check_gxx():
    if not shutil.which("g++"):
        return _item("gxx", "g++ 编译器（MinGW-w64）", "missing", "未在 PATH 中找到 g++.exe")
    version = _run_first_line(["g++", "--version"])
    if version is None:
        return _item("gxx", "g++ 编译器（MinGW-w64）", "missing", "找到 g++ 但无法执行")
    return _item("gxx", "g++ 编译器（MinGW-w64）", "ok", version)


def check_make():
    for name in ("mingw32-make", "make"):
        exe = shutil.which(name)
        if not exe:
            continue
        version = _run_first_line([name, "--version"])
        if version is None:
            continue
        return _item("make", "mingw32-make 构建工具", "ok", version)
    return _item("make", "mingw32-make 构建工具", "missing",
                 "未在 PATH 中找到 mingw32-make 或 make")


def check_engine_source(engine_root):
    root = os.path.abspath(engine_root or "")
    if not os.path.isdir(root):
        return _item("engine_source", "引擎源码目录", "missing", "目录不存在: %s" % root)
    if not os.path.isfile(os.path.join(root, "Makefile")) or not os.path.isdir(os.path.join(root, "src")):
        return _item("engine_source", "引擎源码目录", "missing",
                     "目录缺少 Makefile 或 src/: %s" % root)
    return _item("engine_source", "引擎源码目录", "ok", root)


def check_engine_bin(engine_root):
    exe = os.path.join(os.path.abspath(engine_root or ""), "bin", "octa.exe")
    if os.path.isfile(exe):
        return _item("engine_bin", "引擎可执行产物", "ok", exe)
    return _item("engine_bin", "引擎可执行产物", "warn", "未发现 bin/octa.exe")


def check_build_dir(engine_root):
    path = os.path.join(os.path.abspath(engine_root or ""), "build")
    if os.path.isdir(path) and os.access(path, os.W_OK):
        return _item("build_dir", "构建输出目录", "ok", path)
    return _item("build_dir", "构建输出目录", "warn", "build/ 不存在或不可写（首次构建自动创建）")


def check_zlib():
    """Link-level check: compile & link a minimal program with -lz."""
    if not shutil.which("g++"):
        return _item("zlib", "zlib 链接依赖", "warn", "g++ 不可用，跳过链接级检测")
    tmp = tempfile.mkdtemp(prefix="octa_zlib_")
    try:
        src = os.path.join(tmp, "t.cpp")
        exe = os.path.join(tmp, "t.exe")
        with open(src, "w", encoding="utf-8") as f:
            f.write("int main(){return 0;}\n")
        r = subprocess.run(["g++", src, "-lz", "-o", exe], capture_output=True,
                           text=True, timeout=30, cwd=tmp)
        if r.returncode == 0:
            return _item("zlib", "zlib 链接依赖", "ok", "libz 链接成功（-lz）")
        detail = (r.stderr or "").strip().splitlines()
        return _item("zlib", "zlib 链接依赖", "missing",
                     "链接 -lz 失败: %s" % (detail[0][:200] if detail else "unknown"))
    except (OSError, subprocess.SubprocessError) as exc:
        return _item("zlib", "zlib 链接依赖", "missing", "检测失败: %s" % exc)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def detect_qot_root(engine_root):
    makefile = os.path.join(os.path.abspath(engine_root or ""), "Makefile")
    try:
        with open(makefile, "r", encoding="utf-8", errors="replace") as f:
            for line in f:
                m = re.match(r"^\s*QOT_ROOT\s*\?=\s*(.+?)\s*(?:#.*)?$", line)
                if m:
                    return m.group(1).strip()
    except OSError:
        pass
    return ""


def check_qot(engine_root, qot_root):
    candidate = (qot_root or "").strip() or detect_qot_root(engine_root)
    if not candidate:
        return _item("qot", "qot 工具链（可选）", "warn", "未配置 qot 根目录")
    qotc = os.path.join(candidate, "qotc.exe" if os.name == "nt" else "qotc")
    if not os.path.isfile(qotc):
        return _item("qot", "qot 工具链（可选）", "warn",
                     "配置的 qot 目录中未找到 qotc.exe: %s" % candidate)
    try:
        subprocess.run([qotc], capture_output=True, timeout=15)
        runnable = True
    except (OSError, subprocess.SubprocessError):
        runnable = False
    if not runnable:
        return _item("qot", "qot 工具链（可选）", "warn", "qotc.exe 存在但无法执行: %s" % qotc)
    has_runtime = os.path.isdir(os.path.join(candidate, "runtime"))
    return _item("qot", "qot 工具链（可选）", "ok",
                 "%s（runtime/ %s，qotc 可执行）" % (candidate, "有" if has_runtime else "无"))


def which_make():
    for name in ("mingw32-make", "make"):
        exe = shutil.which(name)
        if exe:
            return name
    return None


def run_checks(store):
    settings = store.get_settings()
    root = settings["engine_root"]
    items = [
        check_python(),
        check_gxx(),
        check_make(),
        check_engine_source(root),
        check_zlib(),
        check_engine_bin(root),
        check_build_dir(root),
        check_qot(root, settings["qot_root"]),
    ]
    status_by_key = {it["key"]: it["status"] for it in items}
    ready = all(status_by_key[k] == "ok"
                for k in ("python", "gxx", "make", "engine_source", "zlib"))
    return {
        "generated": now_iso(),
        "overall": "ready" if ready else "incomplete",
        "items": items,
    }
