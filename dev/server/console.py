"""Console dashboard summary."""
from . import engine_info, envcheck


def _job_brief(job):
    keys = ("id", "label", "status", "exit_code", "started", "ended", "total_lines")
    return {k: job.get(k) for k in keys}


def summary(store, buildmgr, tracker):
    settings = store.get_settings()
    root = settings["engine_root"]
    checks = envcheck.run_checks(store)
    counts = {"ok": 0, "warn": 0, "missing": 0}
    for item in checks["items"]:
        counts[item["status"]] = counts.get(item["status"], 0) + 1
    paths = engine_info.check_paths(root)
    artifacts = engine_info.list_artifacts(root) if paths["bin"] else []
    status = buildmgr.status()
    history = store.list_builds()
    projects = store.list_projects()
    running_projects = tracker.list()
    return {
        "generated": envcheck.now_iso(),
        "projects": {
            "count": len(projects),
            "running": len(running_projects),
            "items": [{"id": p["id"], "name": p["name"], "path": p["path"]}
                      for p in projects],
        },
        "env": {
            "overall": checks["overall"],
            "ok": counts["ok"],
            "warn": counts["warn"],
            "missing": counts["missing"],
            "total": len(checks["items"]),
        },
        "engine": {
            "root": root,
            "valid": engine_info.is_valid_root(paths),
            "artifact_count": len(artifacts),
        },
        "build": {
            "running": status["running"],
            "queued_count": status["queued_count"],
            "current": _job_brief(status["job"]) if status["running"] else None,
            "last": history[0] if history else None,
        },
    }
