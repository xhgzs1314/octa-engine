#!/usr/bin/env python3
"""Independent self-test for the platform logic (no Flask required).

Usage: python tool/selftest.py   (exit code 0 = all passed)
"""
import os
import re
import shutil
import sys
import tempfile
import time

TOOL_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.dirname(TOOL_DIR)
sys.path.insert(0, TOOL_DIR)

from server import console, engine_info, envcheck, fsbrowse, guard, projects  # noqa: E402
from server.builds import BuildManager  # noqa: E402
from server.projects import ProcessTracker, pid_alive  # noqa: E402
from server.store import Store  # noqa: E402

TESTS = []


def test(fn):
    TESTS.append(fn)
    return fn


def py_cmd(code):
    return '"%s" -c "%s"' % (sys.executable, code)


def wait_job(bm, jid, timeout=60, store=None):
    """Wait until the queue drains and jid reached terminal state.

    The live status only exposes the running/most-recent job; when a queued
    successor already replaced it, fall back to the persisted history.
    """
    deadline = time.time() + timeout
    while time.time() < deadline:
        st = bm.status()
        job = st["job"]
        if not st["running"] and not st["queued_count"]:
            if job and job["id"] == jid:
                return st
            if store is not None:
                if any(h["id"] == jid for h in store.list_builds()):
                    return st
        time.sleep(0.1)
    raise AssertionError("job %s did not finish within %ss" % (jid, timeout))


def wait_history(store, min_len=1, timeout=10):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if len(store.list_builds()) >= min_len:
            return
        time.sleep(0.05)
    raise AssertionError("history not persisted within %ss" % timeout)


def make_store(tmp):
    return Store(os.path.join(tmp, "data"))


@test
def test_store_settings_roundtrip():
    tmp = tempfile.mkdtemp()
    try:
        store = make_store(tmp)
        settings = store.get_settings()
        assert settings["engine_root"], "engine_root default must not be empty"
        assert os.path.isfile(os.path.join(settings["engine_root"], "Makefile")), \
            "default engine_root should point at the repo root"
        assert settings["qot_root"] == ""
        assert settings["guard_enabled"] is True
        store.update_settings({"engine_root": "X:/somewhere", "bogus": "ignored"})
        assert store.get_settings()["engine_root"] == "X:/somewhere"
        store.update_settings({"guard_enabled": False})
        assert store.get_settings()["guard_enabled"] is False
        store.update_settings({"guard_enabled": "true"})
        assert store.get_settings()["guard_enabled"] is True
        store.update_settings({"engine_root": settings["engine_root"]})
        assert store.get_settings()["engine_root"] == settings["engine_root"]
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


@test
def test_store_projects_crud():
    tmp = tempfile.mkdtemp()
    try:
        store = make_store(tmp)
        proj = store.add_project({"name": "alpha", "path": "test/arena",
                                  "build_cmd": "mingw32-make -j4", "run_cmd": "bin/octa_range.exe"})
        assert store.get_project(proj["id"])["name"] == "alpha"
        assert os.path.isabs(store.get_project(proj["id"])["path"])
        store.update_project(proj["id"], {"name": "alpha2", "notes": "n1"})
        got = store.get_project(proj["id"])
        assert got["name"] == "alpha2" and got["notes"] == "n1"
        assert got["build_cmd"] == "mingw32-make -j4"
        assert len(store.list_projects()) == 1
        assert store.delete_project(proj["id"]) is True
        assert store.delete_project(proj["id"]) is False
        assert store.list_projects() == []
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


@test
def test_store_build_history_cap():
    tmp = tempfile.mkdtemp()
    try:
        store = make_store(tmp)
        for i in range(60):
            store.record_build({"id": i, "label": "b%d" % i, "status": "ok"})
        builds = store.list_builds()
        assert len(builds) == 50, "history must cap at 50"
        assert builds[0]["id"] == 59 and builds[-1]["id"] == 10
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


@test
def test_guard_patterns():
    blocked = [
        "shutdown /s /t 0",
        "shutdown -h now",
        "format C: /q",
        "diskpart /s x.txt",
        "bcdedit /set safeboot minimal",
        "vssadmin delete shadows /all",
        "cipher /w:C:",
        "wevtutil cl Security",
        "rd /s /q c:\\",
        'del /f /s /q "C:\\*.*"',
        "rm -rf /",
        "mkfs.ext4 /dev/sda1",
        "dd if=/dev/zero of=/dev/sda",
        ":(){ :|:& };:",
        "reg delete HKLM\\SOFTWARE /v x",
    ]
    for cmd in blocked:
        ok, reason = guard.check_command(cmd)
        assert ok is False, "must block: %s" % cmd
        assert reason.startswith("blocked by guard")
    allowed = [
        "mingw32-make -j4 all",
        "mingw32-make -j4 config-test",
        "python tool/selftest.py",
        "bin\\octa.exe --verify",
        "rd /s /q build",          # common build cleanup, not drive root
        "del /f /q build\\obj\\x.o",
        "taskkill /PID 1234 /T /F",
        '"%s" -c "import sys;sys.exit(0)"' % sys.executable,
    ]
    for cmd in allowed:
        ok, reason = guard.check_command(cmd)
        assert ok is True, "must allow: %s (got %s)" % (cmd, reason)
    # module-library build command must pass guard
    ok, reason = guard.check_command("mingw32-make -j4 OCTA_MODULES=core,platform all")
    assert ok is True, reason
    ok2, reason2 = guard.check_command("mingw32-make -j4 OCTA_WITH_QOT=0 all")
    assert ok2 is True, reason2
    # auditor writes ALLOWED and BLOCKED lines
    tmp = tempfile.mkdtemp()
    try:
        auditor = guard.Auditor(tmp)
        auditor.record("mingw32-make all", tmp, "127.0.0.1", False)
        auditor.record("shutdown /s", tmp, "127.0.0.1", True)
        with open(auditor.path, "r", encoding="utf-8") as f:
            content = f.read()
        assert "ALLOWED" in content and "BLOCKED" in content and "shutdown" in content
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


@test
def test_envcheck_structure_and_missing_branch():
    tmp = tempfile.mkdtemp()
    try:
        store = make_store(tmp)
        data = envcheck.run_checks(store)
        keys = [it["key"] for it in data["items"]]
        assert keys == ["python", "gxx", "make", "engine_source", "zlib",
                        "engine_bin", "build_dir", "qot"], keys
        for it in data["items"]:
            assert it["status"] in ("ok", "missing", "warn")
            assert it["name"] and isinstance(it["guide"], list)
        assert data["overall"] in ("ready", "incomplete")
        # real engine root: source + zlib link check must be ok
        src = next(it for it in data["items"] if it["key"] == "engine_source")
        assert src["status"] == "ok", src["detail"]
        zlib = next(it for it in data["items"] if it["key"] == "zlib")
        assert zlib["status"] == "ok", zlib["detail"]
        # empty dir as engine root -> missing with guidance
        store.update_settings({"engine_root": os.path.join(tmp, "empty")})
        os.makedirs(os.path.join(tmp, "empty"))
        data2 = envcheck.run_checks(store)
        src2 = next(it for it in data2["items"] if it["key"] == "engine_source")
        assert src2["status"] == "missing" and src2["guide"], src2
        assert data2["overall"] == "incomplete"
        bad = [it for it in data2["items"] if it["status"] != "ok"]
        assert bad and all(it["guide"] for it in bad)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


@test
def test_envcheck_qot_detection():
    tmp = tempfile.mkdtemp()
    try:
        store = make_store(tmp)
        item = envcheck.check_qot(REPO_ROOT, "")
        assert item["status"] in ("ok", "warn")
        # explicit configured dir with qotc.exe that cannot run -> warn
        fake = os.path.join(tmp, "qot")
        os.makedirs(fake)
        open(os.path.join(fake, "qotc.exe"), "wb").close()  # not executable
        warn_item = envcheck.check_qot(REPO_ROOT, fake)
        assert warn_item["status"] == "warn", warn_item["detail"]
        miss_item = envcheck.check_qot(REPO_ROOT, os.path.join(tmp, "nope"))
        assert miss_item["status"] == "warn"
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


@test
def test_engine_info_paths_targets_modules():
    paths = engine_info.check_paths(REPO_ROOT)
    assert engine_info.is_valid_root(paths), paths
    assert paths["modules_tool"] is True
    empty = engine_info.check_paths(tempfile.mkdtemp())
    assert engine_info.is_valid_root(empty) is False
    targets = engine_info.makefile_targets(REPO_ROOT)
    for required in ("all", "clean", "config-test", "net-test", "i18n-test"):
        assert required in targets, "missing make target %s" % required
    mods = engine_info.list_modules(REPO_ROOT)
    assert not mods.get("error"), mods.get("error")
    names = [m["name"] for m in mods["modules"]]
    assert "core" in names and len(names) >= 22, names
    core = next(m for m in mods["modules"] if m["name"] == "core")
    assert core["deps"] == [] and core["sources"] >= 5
    assert mods["enabled"] and mods["enabled"]["count"] >= 22, mods["enabled"]


@test
def test_engine_info_artifacts():
    artifacts = engine_info.list_artifacts(REPO_ROOT)
    assert isinstance(artifacts, list)
    for a in artifacts:
        assert set(a) >= {"name", "size", "mtime"} and a["size"] >= 0


@test
def test_build_manager_success_and_history():
    tmp = tempfile.mkdtemp()
    try:
        store = make_store(tmp)
        bm = BuildManager(store, os.path.join(tmp, "logs"))
        ok, jid = bm.start(py_cmd("print('line-alpha');print('line-beta')"),
                           tmp, label="selftest-ok")
        assert ok, jid
        status = wait_job(bm, jid)
        job = status["job"]
        assert job["status"] == "ok", job
        assert job["exit_code"] == 0
        text = "\n".join(job["log_lines"])
        assert "line-alpha" in text and "line-beta" in text
        # incremental semantics: since=total -> empty delta
        assert bm.status(job["total_lines"])["job"]["log_lines"] == []
        # full log file
        hist = store.list_builds()
        assert hist and hist[0]["label"] == "selftest-ok" and hist[0]["status"] == "ok"
        assert os.path.isfile(hist[0]["log_file"])
        with open(hist[0]["log_file"], "r", encoding="utf-8") as f:
            assert "line-alpha" in f.read()
        # failure path
        ok2, jid2 = bm.start(py_cmd("import sys;sys.exit(3)"), tmp, label="selftest-fail")
        assert ok2
        status2 = wait_job(bm, jid2)
        assert status2["job"]["exit_code"] == 3
        assert status2["job"]["status"] == "failed"
        wait_history(store, min_len=2)
        assert store.list_builds()[0]["status"] == "failed"
        # invalid cwd rejected
        ok3, err3 = bm.start("echo hi", os.path.join(tmp, "missing"))
        assert ok3 is False and "cwd not found" in err3
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


@test
def test_build_manager_full_log_file_beyond_memory_window():
    tmp = tempfile.mkdtemp()
    try:
        store = make_store(tmp)
        bm = BuildManager(store, os.path.join(tmp, "logs"))
        # 3000 lines > nothing special, but exercise full-file write + since deltas
        ok, jid = bm.start(py_cmd(
            "import sys;[print('L%d'%i) for i in range(3000)]"), tmp, label="many-lines")
        assert ok
        status = wait_job(bm, jid)
        job = status["job"]
        assert job["status"] == "ok" and job["total_lines"] == 3001, job["total_lines"]
        wait_history(store)
        hist = store.list_builds()[0]
        assert hist["id"] == jid and hist["log_lines"] == 3001
        with open(hist["log_file"], "r", encoding="utf-8") as f:
            file_lines = f.read().splitlines()
        body = [l for l in file_lines if l.startswith("L")]
        assert len(body) == 3000, len(body)
        assert body[0] == "L0" and body[-1] == "L2999"
        # memory window holds all 3000 here; delta from midpoint works
        mid = bm.status(1500)["job"]
        assert mid["log_lines"][0] == "L1500"
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


@test
def test_build_manager_queue_and_cancel():
    tmp = tempfile.mkdtemp()
    try:
        store = make_store(tmp)
        bm = BuildManager(store, os.path.join(tmp, "logs"))
        ids = []
        for i in range(3):
            ok, jid = bm.start(py_cmd("print(%d)" % i), tmp, label="q%d" % i)
            assert ok
            ids.append(jid)
        assert len(set(ids)) == 3
        for jid in ids:
            wait_job(bm, jid, store=store)
        wait_history(store, min_len=3)
        hist = {h["id"]: h for h in store.list_builds()}
        assert all(hist[jid]["status"] == "ok" for jid in ids), hist
        # queue: running + queued; cancel queued; stop current
        slow = py_cmd("import time;time.sleep(2)")
        ok1, jid1 = bm.start(slow, tmp, label="slow1")
        ok2, jid2 = bm.start(slow, tmp, label="slow2")
        assert ok1 and ok2
        time.sleep(0.5)
        st = bm.status()
        assert st["running"] is True
        assert st["job"]["id"] == jid1, st["job"]["id"]
        assert any(q["id"] == jid2 for q in st["queued"])
        assert bm.cancel(jid2) is True
        assert bm.cancel(jid2) is False  # already cancelled
        assert bm.stop() is True
        done = wait_job(bm, jid1, timeout=15)
        assert done["job"]["status"] == "stopped", done["job"]["status"]
        wait_history(store, min_len=5)
        statuses = {h["id"]: h["status"] for h in store.list_builds()}
        assert statuses[jid1] == "stopped"
        assert statuses[jid2] == "cancelled"
        # queue full: max_queue=1
        bm2 = BuildManager(store, os.path.join(tmp, "logs2"), max_queue=1)
        bm2.start(py_cmd("import time;time.sleep(2)"), tmp)
        time.sleep(0.3)
        ok_a, _ = bm2.start(py_cmd("print(1)"), tmp)   # queued (1/1)
        time.sleep(0.2)
        ok_b, err_b = bm2.start(py_cmd("print(2)"), tmp)
        assert ok_b is False and "queue is full" in err_b
        assert ok_a is True
        bm2.cancel(ok_a)
        bm2.stop()
        bm2.wait_idle(timeout=15)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


@test
def test_build_manager_stop():
    tmp = tempfile.mkdtemp()
    try:
        store = make_store(tmp)
        bm = BuildManager(store, os.path.join(tmp, "logs"))
        ok, jid = bm.start(py_cmd("import time;time.sleep(30);print(1)"),
                           tmp, label="selftest-stop")
        assert ok
        time.sleep(0.8)
        assert bm.status()["running"] is True
        assert bm.stop() is True
        status = wait_job(bm, jid, timeout=15)
        assert status["job"]["status"] == "stopped", status["job"]["status"]
        assert status["job"]["exit_code"] != 0
        wait_history(store)
        assert bm.stop() is False  # nothing running
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


@test
def test_process_tracker():
    tmp = tempfile.mkdtemp()
    try:
        tracker = ProcessTracker(tmp)
        assert tracker.list() == []
        proj = {"id": 42, "name": "sleeper", "path": tmp,
                "run_cmd": py_cmd("import time;time.sleep(60)")}
        ok, pid = projects.run_project(proj)
        assert ok, pid
        tracker.add(pid, 42, "sleeper", proj["run_cmd"])
        items = tracker.list()
        assert len(items) == 1 and items[0]["pid"] == pid
        assert items[0]["project_id"] == 42 and pid_alive(items[0]["pid"])
        # persistence: a fresh tracker over the same data dir sees it too
        tracker2 = ProcessTracker(tmp)
        assert len(tracker2.list()) == 1
        # dead pid entries are pruned on list
        tracker.add(999999, 43, "ghost", "x")
        alive = tracker.list()
        assert len(alive) == 1 and alive[0]["pid"] == pid
        # stop
        assert tracker.stop_project(42) == 1
        time.sleep(0.3)
        assert tracker.list() == []
        assert tracker.stop_project(42) == 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


@test
def test_projects_scan():
    arena = os.path.join(REPO_ROOT, "test", "arena")
    r = projects.scan_dir(arena)
    assert r["valid"] is True and r["has_makefile"] is True, r
    assert r["suggested_build_cmd"] == "mingw32-make -j4"
    assert isinstance(r["exes"], list)
    for exe in r["exes"]:
        assert exe.startswith("bin/") and exe.endswith(".exe")
    r2 = projects.scan_dir(os.path.join(arena, "no-such-dir"))
    assert r2["valid"] is False and r2["suggested_build_cmd"] == ""
    ok, err = projects.run_project({"run_cmd": "", "path": arena})
    assert ok is False and "empty" in err
    ok2, err2 = projects.run_project({"run_cmd": "x.exe", "path": os.path.join(arena, "missing")})
    assert ok2 is False and "not found" in err2


@test
def test_console_summary():
    tmp = tempfile.mkdtemp()
    try:
        store = make_store(tmp)
        bm = BuildManager(store, os.path.join(tmp, "logs"))
        tracker = ProcessTracker(tmp)
        store.add_project({"name": "p1", "path": REPO_ROOT})
        s = console.summary(store, bm, tracker)
        assert s["projects"]["count"] == 1
        assert s["projects"]["running"] == 0
        assert s["projects"]["items"][0]["name"] == "p1"
        assert set(s["env"]) >= {"overall", "ok", "warn", "missing", "total"}
        assert s["env"]["total"] == 8
        assert s["engine"]["valid"] is True
        assert s["build"]["running"] is False
        assert s["build"]["queued_count"] == 0
        assert s["build"]["current"] is None
        ok, jid = bm.start(py_cmd("print(7)"), tmp, label="summary-check")
        wait_job(bm, jid)
        wait_history(store)
        s2 = console.summary(store, bm, tracker)
        assert s2["build"]["running"] is False
        assert s2["build"]["last"]["label"] == "summary-check"
        assert s2["build"]["last"]["exit_code"] == 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


@test
def test_fs_browse():
    root = fsbrowse.list_dir("")
    assert root["root"] is True and isinstance(root["drives"], list)
    assert any(d["path"] for d in root["drives"])
    data = fsbrowse.list_dir(REPO_ROOT)
    assert not data.get("error"), data
    assert data["path"] == fsbrowse.normalize(REPO_ROOT)
    names = {it["name"] for it in data["items"]}
    assert {"Makefile", "src", "tool", "tools"} <= names, names
    dirs = [it for it in data["items"] if it["is_dir"]]
    files = [it for it in data["items"] if not it["is_dir"]]
    assert dirs and files and dirs[0]["is_dir"] is True
    # dirs sorted before files
    assert all(it["is_dir"] for it in data["items"][:len(dirs)])
    bad = fsbrowse.list_dir(os.path.join(REPO_ROOT, "no-such-folder-xyz"))
    assert "error" in bad
    bad_file = fsbrowse.list_dir(os.path.join(REPO_ROOT, "Makefile"))
    assert "error" in bad_file


@test
def test_module_closure():
    inc = engine_info.module_closure(REPO_ROOT, ["core", "platform"])
    assert not inc.get("error"), inc
    # platform depends on core; rhi depends on core+platform, but core,platform
    # alone does not require rhi -> closure == core,platform
    assert inc["closure"] == ["core", "platform"], inc["closure"]
    assert inc["libs"] == ["build/libocta_core.a", "build/libocta_platform.a"]
    # include rhi must pull its deps in topological order
    rhi = engine_info.module_closure(REPO_ROOT, ["rhi"])
    assert rhi["closure"] == ["core", "platform", "rhi"], rhi["closure"]
    # disable mode keeps everything except disabled + their reverse deps
    dis = engine_info.module_closure(REPO_ROOT, None, ["verify"])
    assert "verify" not in dis["closure"] and "core" in dis["closure"]
    # invalid module name -> error from octa_modules.py
    bad = engine_info.module_closure(REPO_ROOT, ["no_such_module"])
    assert "error" in bad, bad


@test
def test_frontend_api_contract():
    with open(os.path.join(TOOL_DIR, "static", "app.js"), "r", encoding="utf-8") as f:
        js = f.read()
    with open(os.path.join(TOOL_DIR, "app.py"), "r", encoding="utf-8") as f:
        py = f.read()
    with open(os.path.join(TOOL_DIR, "templates", "index.html"), "r", encoding="utf-8") as f:
        html = f.read()
    js_calls = set()
    for m in re.findall(r'["\'](/api/[a-z0-9_/\-\.]+)', js):
        js_calls.add(m.rstrip("/"))
    routes = set()
    for m in re.findall(r'@app\.route\("([^"]+)"', py):
        routes.add(re.sub(r"<[^>]+>", "", m).rstrip("/"))
    missing = sorted(c for c in js_calls if c not in routes)
    assert not missing, "frontend calls unknown API routes: %s" % missing
    for label in ("控制台", "关于环境", "引擎管理", "编译排线", "项目管理"):
        assert label in js, "missing nav label: %s" % label
    for key in ("env-check", "env-guide", "env-paths", "engine-overview",
                "engine-modules", "engine-artifacts", "build-pipeline",
                "build-history", "projects-list", "projects-new"):
        assert '"%s"' % key in js, "missing route key: %s" % key
    assert 'id="nav"' in html and 'id="content"' in html
    assert "EventSource" in js and "/api/build/stream" in js
    assert "pickPath" in js and 'overlay.id = "picker-overlay"' in js, "path picker missing"
    for route in ("/api/fs/list", "/api/build/modules", "/api/build/modules/preview"):
        assert route in js and route in routes, route
    assert "with_qot" in js and "qot_available" in js, "qot toggle missing"


def main():
    passed = failed = 0
    for fn in TESTS:
        try:
            fn()
            print("[tool-selftest] PASS %s" % fn.__name__)
            passed += 1
        except Exception as exc:  # noqa: BLE001
            print("[tool-selftest] FAIL %s: %s" % (fn.__name__, exc))
            failed += 1
    print("[tool-selftest] RESULT: %d passed, %d failed" % (passed, failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
