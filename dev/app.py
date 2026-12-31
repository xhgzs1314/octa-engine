"""Flask application for the Octa developer platform (local web UI)."""
import json
import os
import re
import time

from flask import Flask, Response, jsonify, render_template, request, stream_with_context

from server import builds, console, engine_info, envcheck, fsbrowse, guard, projects
from server.builds import BuildManager
from server.projects import ProcessTracker
from server.store import Store

_SAFE_TARGET = re.compile(r"^[A-Za-z0-9_%\.\- ]+$")


def _err(message, code=400):
    return jsonify({"ok": False, "error": message}), code


def _module_selection(body):
    """Validate module selection body -> (mode, [names], error)."""
    mode = str(body.get("mode") or "include").strip().lower()
    if mode not in ("include", "disable"):
        return mode, [], "mode must be include or disable"
    mods = body.get("modules")
    if not isinstance(mods, list) or not mods:
        return mode, [], "modules list required"
    names = []
    for m in mods:
        name = str(m).strip()
        if not re.match(r"^[a-z0-9_]+$", name):
            return mode, [], "invalid module name: %r" % m
        if name not in names:
            names.append(name)
    return mode, names, ""


def create_app(data_dir=None):
    tool_dir = os.path.dirname(os.path.abspath(__file__))
    data_dir = os.path.abspath(data_dir or os.path.join(tool_dir, "data"))
    store = Store(data_dir)
    buildmgr = BuildManager(store, os.path.join(data_dir, "logs"))
    tracker = ProcessTracker(data_dir)
    auditor = guard.Auditor(data_dir)
    app = Flask(__name__)
    app.json.ensure_ascii = False

    def guard_command(cmd, cwd):
        """Audit every command; block destructive ones unless disabled."""
        allowed, reason = (guard.check_command(cmd)
                           if store.get_settings()["guard_enabled"] else (True, ""))
        auditor.record(cmd, cwd, request.remote_addr or "-", not allowed)
        return allowed, reason

    @app.route("/")
    def index():
        return render_template("index.html")

    # ---- console ----
    @app.route("/api/console/summary")
    def api_console_summary():
        return jsonify(console.summary(store, buildmgr, tracker))

    # ---- environment ----
    @app.route("/api/env/check")
    def api_env_check():
        return jsonify(envcheck.run_checks(store))

    @app.route("/api/env/guide")
    def api_env_guide():
        checks = envcheck.run_checks(store)
        items = [{"key": it["key"], "name": it["name"], "status": it["status"],
                  "detail": it["detail"], "guide": it["guide"]}
                 for it in checks["items"] if it["status"] != "ok"]
        return jsonify({"overall": checks["overall"], "items": items})

    @app.route("/api/settings", methods=["GET", "POST"])
    def api_settings():
        if request.method == "POST":
            body = request.get_json(silent=True) or {}
            return jsonify(store.update_settings(body))
        return jsonify(store.get_settings())

    @app.route("/api/settings/probe", methods=["POST"])
    def api_settings_probe():
        body = request.get_json(silent=True) or {}
        settings = store.get_settings()
        root = str(body.get("engine_root") or settings["engine_root"])
        qot = str(body.get("qot_root") or settings["qot_root"])
        paths = engine_info.check_paths(root)
        qotc = "qotc.exe" if os.name == "nt" else "qotc"
        qot_valid = bool(qot) and os.path.isfile(os.path.join(qot, qotc))
        return jsonify({
            "engine_root": paths["root"],
            "engine_valid": engine_info.is_valid_root(paths),
            "engine_detail": {
                "makefile": paths["makefile"], "src": paths["src"],
                "modules_tool": paths["modules_tool"], "bin": paths["bin"],
            },
            "qot_root": qot,
            "qot_valid": qot_valid,
        })

    # ---- engine ----
    @app.route("/api/fs/list")
    def api_fs_list():
        result = fsbrowse.list_dir(request.args.get("path", ""))
        if result.get("error"):
            return _err(result["error"])
        return jsonify(result)

    @app.route("/api/engine/overview")
    def api_engine_overview():
        return jsonify(engine_info.engine_overview(store.get_settings()["engine_root"]))

    @app.route("/api/engine/modules")
    def api_engine_modules():
        return jsonify(engine_info.list_modules(store.get_settings()["engine_root"]))

    @app.route("/api/engine/artifacts")
    def api_engine_artifacts():
        root = store.get_settings()["engine_root"]
        return jsonify({"engine_root": os.path.abspath(root),
                        "artifacts": engine_info.list_artifacts(root)})

    # ---- build queue ----
    @app.route("/api/build/targets")
    def api_build_targets():
        settings = store.get_settings()
        root = settings["engine_root"]
        paths = engine_info.check_paths(root)
        qot_item = envcheck.check_qot(root, settings["qot_root"])
        return jsonify({
            "targets": engine_info.makefile_targets(root) if engine_info.is_valid_root(paths) else [],
            "make": envcheck.which_make(),
            "engine_valid": engine_info.is_valid_root(paths),
            "qot_available": qot_item["status"] == "ok",
        })

    @app.route("/api/build/modules/preview", methods=["POST"])
    def api_build_modules_preview():
        root = store.get_settings()["engine_root"]
        mode, mods, err = _module_selection(request.get_json(silent=True) or {})
        if err:
            return _err(err)
        result = engine_info.module_closure(
            root,
            mods if mode == "include" else None,
            mods if mode == "disable" else None)
        if result.get("error"):
            return _err(result["error"])
        result["mode"] = mode
        return jsonify(result)

    @app.route("/api/build/modules", methods=["POST"])
    def api_build_modules():
        body = request.get_json(silent=True) or {}
        settings = store.get_settings()
        root = settings["engine_root"]
        mode, mods, err = _module_selection(body)
        if err:
            return _err(err)
        result = engine_info.module_closure(
            root,
            mods if mode == "include" else None,
            mods if mode == "disable" else None)
        if result.get("error"):
            return _err(result["error"])
        make = envcheck.which_make()
        if not make:
            return _err("no make tool found in PATH")
        jobs = str(body.get("jobs") or "4").strip()
        jobs = jobs if jobs.isdigit() else "4"
        flag = "OCTA_MODULES" if mode == "include" else "OCTA_DISABLE"
        cmd = "%s -j%s %s=%s all" % (make, jobs, flag, ",".join(mods))
        allowed, reason = guard_command(cmd, root)
        if not allowed:
            return _err(reason, 403)
        ok, info = buildmgr.start(cmd, root, label="module libs (%s %s)" % (mode, ",".join(mods)))
        if not ok:
            return jsonify({"ok": False, "error": info}), 409
        return jsonify({"ok": True, "id": info, "closure": result["closure"],
                        "libs": result["libs"]})

    @app.route("/api/build/start", methods=["POST"])
    def api_build_start():
        body = request.get_json(silent=True) or {}
        settings = store.get_settings()
        cwd = str(body.get("cwd") or "").strip() or settings["engine_root"]
        target = str(body.get("target") or "").strip()
        command = str(body.get("command") or "").strip()
        if command:
            cmd, label = command, str(body.get("label") or command)
        elif target:
            if not _SAFE_TARGET.match(target):
                return _err("invalid target characters")
            make = envcheck.which_make()
            if not make:
                return _err("no make tool found in PATH")
            jobs = str(body.get("jobs") or "4").strip()
            with_qot = body.get("with_qot")
            if with_qot is None:
                with_qot = envcheck.check_qot(cwd, settings["qot_root"])["status"] == "ok"
            qot_flag = "" if with_qot else " OCTA_WITH_QOT=0"
            cmd = "%s -j%s%s %s" % (make, jobs if jobs.isdigit() else "4", qot_flag, target)
            label = "make %s" % target
        else:
            return _err("target or command required")
        allowed, reason = guard_command(cmd, cwd)
        if not allowed:
            return _err(reason, 403)
        ok, info = buildmgr.start(cmd, cwd, label)
        if not ok:
            return jsonify({"ok": False, "error": info}), 409
        st = buildmgr.status()
        queued = any(q["id"] == info for q in st["queued"])
        return jsonify({"ok": True, "id": info, "queued": queued})

    @app.route("/api/build/cancel/<int:jid>", methods=["POST"])
    def api_build_cancel(jid):
        return jsonify({"ok": buildmgr.cancel(jid)})

    @app.route("/api/build/stop", methods=["POST"])
    def api_build_stop():
        return jsonify({"ok": buildmgr.stop()})

    @app.route("/api/build/status")
    def api_build_status():
        try:
            since = int(request.args.get("since", 0))
        except ValueError:
            since = 0
        return jsonify(buildmgr.status(since))

    @app.route("/api/build/history")
    def api_build_history():
        return jsonify({"builds": store.list_builds()})

    @app.route("/api/build/stream")
    def api_build_stream():
        def generate():
            since = 0
            yield "retry: 2000\n\n"
            while True:
                st = buildmgr.status(since)
                job = st["job"]
                if job is None:
                    yield "data: %s\n\n" % json.dumps({"idle": True})
                    return
                since = job["total_lines"]
                yield "data: %s\n\n" % json.dumps({
                    "id": job["id"], "label": job["label"],
                    "status": job["status"], "running": job["running"],
                    "exit_code": job["exit_code"], "reset": bool(job.get("reset")),
                    "from": job["from"], "total_lines": job["total_lines"],
                    "log_lines": job["log_lines"],
                }, ensure_ascii=False)
                if not job["running"]:
                    return
                time.sleep(0.35)
        resp = Response(stream_with_context(generate()), mimetype="text/event-stream")
        resp.headers["Cache-Control"] = "no-cache"
        return resp

    # ---- projects ----
    @app.route("/api/projects", methods=["GET", "POST"])
    def api_projects():
        if request.method == "POST":
            body = request.get_json(silent=True) or {}
            if not str(body.get("path") or "").strip():
                return _err("path required")
            return jsonify({"ok": True, "project": store.add_project(body)})
        return jsonify({"projects": store.list_projects()})

    @app.route("/api/projects/scan", methods=["POST"])
    def api_projects_scan():
        body = request.get_json(silent=True) or {}
        return jsonify(projects.scan_dir(str(body.get("path") or "")))

    @app.route("/api/projects/running")
    def api_projects_running():
        return jsonify({"running": tracker.list()})

    @app.route("/api/projects/<int:pid>", methods=["PUT", "DELETE"])
    def api_project_item(pid):
        if request.method == "DELETE":
            tracker.stop_project(pid)
            return jsonify({"ok": store.delete_project(pid)})
        body = request.get_json(silent=True) or {}
        proj = store.update_project(pid, body)
        if not proj:
            return _err("project not found", 404)
        return jsonify({"ok": True, "project": proj})

    @app.route("/api/projects/<int:pid>/run", methods=["POST"])
    def api_project_run(pid):
        proj = store.get_project(pid)
        if not proj:
            return _err("project not found", 404)
        run_cmd = (proj.get("run_cmd") or "").strip()
        allowed, reason = guard_command(run_cmd, proj.get("path") or "")
        if not allowed:
            return _err(reason, 403)
        ok, info = projects.run_project(proj)
        if not ok:
            return jsonify({"ok": False, "pid": None, "error": info})
        tracker.add(info, pid, proj.get("name") or "", run_cmd)
        return jsonify({"ok": True, "pid": info, "error": None})

    @app.route("/api/projects/<int:pid>/stop", methods=["POST"])
    def api_project_stop(pid):
        stopped = tracker.stop_project(pid)
        return jsonify({"ok": True, "stopped": stopped})

    @app.route("/api/projects/<int:pid>/build", methods=["POST"])
    def api_project_build(pid):
        proj = store.get_project(pid)
        if not proj:
            return _err("project not found", 404)
        cmd = (proj.get("build_cmd") or "").strip()
        if not cmd:
            return _err("project build_cmd is empty")
        allowed, reason = guard_command(cmd, proj.get("path") or "")
        if not allowed:
            return _err(reason, 403)
        ok, info = buildmgr.start(cmd, proj["path"], label="project:%s" % proj["name"])
        if not ok:
            return jsonify({"ok": False, "error": info}), 409
        return jsonify({"ok": True, "id": info})

    return app
