#!/usr/bin/env python3
"""Real HTTP verification: start the platform server, exercise every API,
run real queued builds, exercise the command guard, project process
tracking and the SSE stream, then shut down.

Usage: python tool/verify_http.py   (exit code 0 = all passed)
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

TOOL_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.dirname(TOOL_DIR)
PORT = 8742
BASE = "http://127.0.0.1:%d" % PORT

TESTS = []


def test(fn):
    TESTS.append(fn)
    return fn


def request(path, method="GET", body=None, timeout=30, allow_error=False):
    data = json.dumps(body).encode("utf-8") if body is not None else None
    req = urllib.request.Request(BASE + path, data=data, method=method,
                                 headers={"Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=timeout) as res:
            return res.status, json.loads(res.read().decode("utf-8"))
    except urllib.error.HTTPError as exc:
        payload = exc.read().decode("utf-8", "replace")
        if allow_error:
            try:
                return exc.code, json.loads(payload)
            except ValueError:
                return exc.code, {"raw": payload}
        raise AssertionError("HTTP %d on %s %s: %s" % (exc.code, method, path, payload[:400]))


def wait_server(proc, timeout=30):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if proc.poll() is not None:
            raise AssertionError("server exited early with code %s" % proc.returncode)
        try:
            request("/api/console/summary", timeout=3)
            return
        except (urllib.error.URLError, OSError):
            time.sleep(0.3)
    raise AssertionError("server did not come up within %ss" % timeout)


def wait_build_done(timeout=180):
    """Poll until the queue drains and the terminal state is visible."""
    deadline = time.time() + timeout
    since = 0
    job = None
    while time.time() < deadline:
        _, data = request("/api/build/status?since=%d" % since)
        job = data["job"] or job
        if job:
            since = job["total_lines"]
        if not data["running"] and not data["queued_count"] and job \
                and job["status"] not in ("queued", "running"):
            return job
        time.sleep(0.5)
    raise AssertionError("build did not finish within %ss" % timeout)


def wait_history(min_len, timeout=15):
    deadline = time.time() + timeout
    while time.time() < deadline:
        _, hist = request("/api/build/history")
        if len(hist["builds"]) >= min_len:
            return hist["builds"]
        time.sleep(0.3)
    raise AssertionError("history did not reach %d entries" % min_len)


def py_cmd(code):
    return '"%s" -c "%s"' % (sys.executable, code)


@test
def test_index_page():
    req = urllib.request.Request(BASE + "/")
    with urllib.request.urlopen(req, timeout=10) as res:
        html = res.read().decode("utf-8")
    assert "Octa" in html and "/static/app.js" in html


@test
def test_env_apis():
    _, checks = request("/api/env/check")
    assert checks["overall"] in ("ready", "incomplete")
    keys = [it["key"] for it in checks["items"]]
    assert keys == ["python", "gxx", "make", "engine_source", "zlib",
                    "engine_bin", "build_dir", "qot"], keys
    src = next(it for it in checks["items"] if it["key"] == "engine_source")
    assert src["status"] == "ok", src["detail"]
    zlib = next(it for it in checks["items"] if it["key"] == "zlib")
    assert zlib["status"] == "ok", zlib["detail"]
    _, guide = request("/api/env/guide")
    for it in guide["items"]:
        assert it["status"] != "ok" and it["guide"]
    _, settings = request("/api/settings")
    assert settings["engine_root"] == REPO_ROOT
    assert settings["guard_enabled"] is True
    _, probe = request("/api/settings/probe", method="POST",
                       body={"engine_root": REPO_ROOT})
    assert probe["engine_valid"] is True and probe["engine_root"] == REPO_ROOT


@test
def test_engine_apis():
    _, overview = request("/api/engine/overview")
    assert overview["valid"] is True
    assert "all" in overview["targets"]
    _, modules = request("/api/engine/modules")
    assert not modules.get("error"), modules.get("error")
    assert len(modules["modules"]) >= 22
    _, artifacts = request("/api/engine/artifacts")
    assert isinstance(artifacts["artifacts"], list)
    _, targets = request("/api/build/targets")
    assert targets["engine_valid"] is True
    assert targets["make"] in ("mingw32-make", "make")
    assert "clean" in targets["targets"]


@test
def test_fs_browse_http():
    _, root = request("/api/fs/list")
    assert root["root"] is True and root["drives"], root
    _, listing = request("/api/fs/list?path=" + urllib.request.quote(REPO_ROOT))
    assert not listing.get("error"), listing
    names = {it["name"] for it in listing["items"]}
    assert {"Makefile", "src", "tool", "tools"} <= names, names
    code, bad = request("/api/fs/list?path=" +
                        urllib.request.quote(os.path.join(REPO_ROOT, "no-such-dir-xyz")),
                        allow_error=True)
    assert code == 400 and bad["ok"] is False, (code, bad)


@test
def test_module_build_http():
    _, inc = request("/api/build/modules/preview", method="POST",
                     body={"mode": "include", "modules": ["core", "platform"]})
    assert inc["closure"] == ["core", "platform"], inc
    assert inc["libs"] == ["build/libocta_core.a", "build/libocta_platform.a"], inc
    _, rhi = request("/api/build/modules/preview", method="POST",
                     body={"mode": "include", "modules": ["rhi"]})
    assert rhi["closure"] == ["core", "platform", "rhi"], rhi
    code, bad = request("/api/build/modules/preview", method="POST",
                        body={"mode": "include", "modules": ["no_such_module"]},
                        allow_error=True)
    assert code == 400 and bad["ok"] is False, (code, bad)
    # delete libocta_core.a and rebuild via module selection -> must be recreated
    core_lib = os.path.join(REPO_ROOT, "build", "libocta_core.a")
    if os.path.isfile(core_lib):
        os.remove(core_lib)
    _, before = request("/api/build/history")
    n0 = len(before["builds"])
    _, started = request("/api/build/modules", method="POST",
                         body={"mode": "include", "modules": ["core", "platform"]})
    assert started["ok"] is True, started
    job = wait_build_done()
    assert job["status"] == "ok" and job["exit_code"] == 0, job
    hist = wait_history(n0 + 1)
    assert "OCTA_MODULES=core,platform" in hist[0]["command"], hist[0]["command"]
    assert os.path.isfile(core_lib), "selected module library was not built"
    assert os.path.isfile(os.path.join(REPO_ROOT, "build", "libocta_platform.a"))
    # restore full module configuration for subsequent builds
    subprocess.run(["mingw32-make", "-j4", "all"], cwd=REPO_ROOT,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=120)


@test
def test_qot_optional_http():
    _, targets = request("/api/build/targets")
    assert "qot_available" in targets and isinstance(targets["qot_available"], bool), targets
    _, before = request("/api/build/history")
    n0 = len(before["builds"])
    # with_qot=false must emit OCTA_WITH_QOT=0 and still succeed
    _, off = request("/api/build/start", method="POST",
                     body={"target": "minimal", "with_qot": False})
    assert off["ok"] is True, off
    job = wait_build_done()
    assert job["status"] == "ok" and job["exit_code"] == 0, job
    hist = wait_history(n0 + 1)
    assert "OCTA_WITH_QOT=0" in hist[0]["command"], hist[0]["command"]
    # explicit with_qot=true does not emit the skip flag
    _, on = request("/api/build/start", method="POST",
                    body={"target": "minimal", "with_qot": True})
    assert on["ok"] is True, on
    wait_build_done()
    hist2 = wait_history(n0 + 2)
    assert "OCTA_WITH_QOT=0" not in hist2[0]["command"], hist2[0]["command"]


@test
def test_real_build_pipeline():
    _, before = request("/api/build/history")
    n0 = len(before["builds"])
    _, started = request("/api/build/start", method="POST", body={"target": "minimal"})
    assert started["ok"] is True and started.get("queued") is False, started
    job = wait_build_done()
    assert job["status"] == "ok", job["status"]
    assert job["exit_code"] == 0
    assert job["total_lines"] > 0
    text = "\n".join(job["log_lines"])
    assert "mingw32-make" in text or "make" in text
    hist = wait_history(n0 + 1)
    assert hist[0]["label"] == "make minimal"
    assert hist[0]["exit_code"] == 0
    assert os.path.isfile(hist[0]["log_file"])
    # reject invalid target characters (expected HTTP 400)
    code, bad = request("/api/build/start", method="POST",
                        body={"target": "all & echo hacked"}, allow_error=True)
    assert code == 400, code
    assert bad["ok"] is False and "invalid target" in bad["error"], bad


@test
def test_build_queue_http():
    _, before = request("/api/build/history")
    n0 = len(before["builds"])
    # queue two quick builds; both must complete and be audited
    _, r1 = request("/api/build/start", method="POST", body={"target": "minimal"})
    _, r2 = request("/api/build/start", method="POST", body={"target": "minimal"})
    assert r1["ok"] and r2["ok"]
    wait_build_done()
    wait_build_done()
    hist = wait_history(n0 + 2)
    labels = [h["label"] for h in hist[:2]]
    assert labels.count("make minimal") >= 2, labels
    # slow job occupies the runner, second is queued, then cancelled
    _, s1 = request("/api/build/start", method="POST",
                    body={"command": py_cmd("import time;time.sleep(3)"), "label": "verify-slow1"})
    _, s2 = request("/api/build/start", method="POST",
                    body={"command": py_cmd("import time;time.sleep(3)"), "label": "verify-slow2"})
    assert s1["ok"] and s2["ok"]
    time.sleep(1.0)
    _, st = request("/api/build/status")
    assert st["running"] is True
    assert any(q["id"] == s2["id"] for q in st["queued"]), st["queued"]
    _, cancelled = request("/api/build/cancel/%d" % s2["id"], method="POST", body={})
    assert cancelled["ok"] is True
    request("/api/build/stop", method="POST", body={})
    deadline = time.time() + 20
    while time.time() < deadline:
        _, st2 = request("/api/build/status")
        if not st2["running"] and not st2["queued_count"]:
            break
        time.sleep(0.4)
    else:
        raise AssertionError("queue did not drain after stop/cancel")
    hist2 = wait_history(n0 + 4)
    by_label = {h["label"]: h["status"] for h in hist2}
    assert by_label.get("verify-slow1") == "stopped", by_label
    assert by_label.get("verify-slow2") == "cancelled", by_label


@test
def test_guard_and_audit():
    _, before = request("/api/build/history")
    n0 = len(before["builds"])
    # destructive command must be rejected with HTTP 403
    code, resp = request("/api/build/start", method="POST",
                         body={"command": "shutdown /s /t 0", "label": "verify-blocked"},
                         allow_error=True)
    assert code == 403, (code, resp)
    assert resp["ok"] is False and "blocked by guard" in resp["error"], resp
    # guard can be disabled and re-enabled
    _, off = request("/api/settings", method="POST", body={"guard_enabled": False})
    assert off["guard_enabled"] is False
    _, allowed = request("/api/build/start", method="POST",
                         body={"command": py_cmd("print('guard-off-ok')"),
                               "label": "verify-guard-off"})
    assert allowed["ok"] is True, allowed
    wait_build_done()
    _, on = request("/api/settings", method="POST", body={"guard_enabled": True})
    assert on["guard_enabled"] is True
    # blocked command must not enter build history; allowed one must
    hist = wait_history(n0 + 1)
    labels = [h["label"] for h in hist]
    assert "verify-blocked" not in labels, "blocked command must not enter build history"
    assert "verify-guard-off" in labels, labels


@test
def test_project_process_tracking():
    arena = os.path.join(REPO_ROOT, "test", "arena")
    _, added = request("/api/projects", method="POST", body={
        "name": "verify-sleeper", "path": arena,
        "run_cmd": py_cmd("import time;time.sleep(60)")})
    assert added["ok"] is True
    pid = added["project"]["id"]
    _, run = request("/api/projects/%d/run" % pid, method="POST", body={})
    assert run["ok"] is True and run["pid"], run
    real_pid = run["pid"]
    _, running = request("/api/projects/running")
    match = [r for r in running["running"] if r["pid"] == real_pid]
    assert match and match[0]["project_id"] == pid, running
    _, stop = request("/api/projects/%d/stop" % pid, method="POST", body={})
    assert stop["ok"] is True and stop["stopped"] >= 1, stop
    time.sleep(0.4)
    _, running2 = request("/api/projects/running")
    assert all(r["pid"] != real_pid for r in running2["running"]), running2
    _, deleted = request("/api/projects/%d" % pid, method="DELETE")
    assert deleted["ok"] is True


@test
def test_projects_flow():
    arena = os.path.join(REPO_ROOT, "test", "arena")
    _, scan = request("/api/projects/scan", method="POST", body={"path": arena})
    assert scan["valid"] is True and scan["has_makefile"] is True
    assert scan["suggested_build_cmd"] == "mingw32-make -j4"
    _, added = request("/api/projects", method="POST", body={
        "name": "verify-arena", "path": arena,
        "build_cmd": scan["suggested_build_cmd"]})
    assert added["ok"] is True
    pid = added["project"]["id"]
    _, listed = request("/api/projects")
    assert any(p["name"] == "verify-arena" for p in listed["projects"])
    _, updated = request("/api/projects/%d" % pid, method="PUT",
                         body={"name": "verify-arena-2"})
    assert updated["project"]["name"] == "verify-arena-2"
    _, deleted = request("/api/projects/%d" % pid, method="DELETE")
    assert deleted["ok"] is True
    _, listed2 = request("/api/projects")
    assert all(p["name"] != "verify-arena-2" for p in listed2["projects"])


@test
def test_sse_stream():
    req = urllib.request.Request(BASE + "/api/build/stream")
    with urllib.request.urlopen(req, timeout=10) as res:
        ctype = res.headers.get("Content-Type", "")
        first = res.read(64).decode("utf-8", "replace")
    assert "text/event-stream" in ctype, ctype
    assert "retry:" in first or "data:" in first, repr(first)


@test
def test_console_summary_shape():
    _, s = request("/api/console/summary")
    assert set(s) == {"generated", "projects", "env", "engine", "build"}
    assert s["engine"]["root"] == REPO_ROOT
    assert s["env"]["total"] == 8
    assert s["projects"]["running"] == 0
    assert s["build"]["queued_count"] == 0
    assert s["build"]["last"]["status"] == "ok"


def main():
    tmp = tempfile.mkdtemp(prefix="octa_tool_verify_")
    proc = subprocess.Popen(
        [sys.executable, os.path.join(TOOL_DIR, "run.py"),
         "--port", str(PORT), "--data", os.path.join(tmp, "data")],
        # server logs must not fill an unread pipe (would stall the server)
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        creationflags=subprocess.CREATE_NEW_PROCESS_GROUP if os.name == "nt" else 0)
    passed = failed = 0
    audit_lines = ""
    try:
        wait_server(proc)
        for fn in TESTS:
            try:
                fn()
                print("[tool-http] PASS %s" % fn.__name__)
                passed += 1
            except Exception as exc:  # noqa: BLE001
                print("[tool-http] FAIL %s: %s" % (fn.__name__, exc))
                failed += 1
        audit_file = os.path.join(tmp, "data", "audit.log")
        if os.path.isfile(audit_file):
            with open(audit_file, "r", encoding="utf-8") as f:
                audit_lines = f.read()
        else:
            audit_lines = "(missing)"
    finally:
        if proc.poll() is None:
            if os.name == "nt":
                subprocess.run(["taskkill", "/PID", str(proc.pid), "/T", "/F"],
                               capture_output=True, text=True)
            else:
                proc.terminate()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()
        shutil.rmtree(tmp, ignore_errors=True)
    allowed_n = audit_lines.count("| ALLOWED |")
    blocked_n = audit_lines.count("| BLOCKED |")
    print("[tool-http] audit: %d allowed, %d blocked entries" % (allowed_n, blocked_n))
    print("[tool-http] RESULT: %d passed, %d failed" % (passed, failed))
    return 1 if failed or allowed_n == 0 or blocked_n == 0 else 0


if __name__ == "__main__":
    sys.exit(main())
