"""JSON persistence for platform settings, projects and build history."""
import json
import os
import threading
import time

MAX_BUILD_HISTORY = 50


def now_iso():
    return time.strftime("%Y-%m-%d %H:%M:%S")


def default_engine_root():
    # tool/server/store.py -> repository root
    return os.path.abspath(
        os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))


class Store:
    def __init__(self, data_dir):
        self.data_dir = os.path.abspath(data_dir)
        self._lock = threading.RLock()
        self._paths = {
            "settings": os.path.join(self.data_dir, "settings.json"),
            "projects": os.path.join(self.data_dir, "projects.json"),
            "builds": os.path.join(self.data_dir, "builds.json"),
        }
        os.makedirs(self.data_dir, exist_ok=True)

    def _read(self, key, default):
        try:
            with open(self._paths[key], "r", encoding="utf-8") as f:
                return json.load(f)
        except (OSError, ValueError):
            return default

    def _write(self, key, value):
        path = self._paths[key]
        tmp = path + ".tmp"
        with self._lock:
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(tmp, "w", encoding="utf-8") as f:
                json.dump(value, f, ensure_ascii=False, indent=2)
            os.replace(tmp, path)

    # ---- settings ----
    def get_settings(self):
        with self._lock:
            data = self._read("settings", {})
        settings = {
            "engine_root": default_engine_root(),
            "qot_root": "",
            "guard_enabled": True,
        }
        if isinstance(data, dict):
            for key in ("engine_root", "qot_root"):
                value = data.get(key)
                if isinstance(value, str) and value.strip():
                    settings[key] = value.strip()
            if "guard_enabled" in data:
                settings["guard_enabled"] = bool(data["guard_enabled"])
        return settings

    def update_settings(self, patch):
        with self._lock:
            settings = self.get_settings()
            for key, value in (patch or {}).items():
                if key == "guard_enabled":
                    settings[key] = value if isinstance(value, bool) else \
                        str(value).strip().lower() in ("true", "1", "on", "yes")
                elif key in settings and isinstance(value, str):
                    settings[key] = value.strip()
            self._write("settings", settings)
            return settings

    # ---- projects ----
    def list_projects(self):
        with self._lock:
            data = self._read("projects", [])
        return data if isinstance(data, list) else []

    def get_project(self, pid):
        for proj in self.list_projects():
            if proj.get("id") == pid:
                return proj
        return None

    def add_project(self, spec):
        with self._lock:
            items = self.list_projects()
            proj = {
                "id": int(time.time() * 1000),
                "name": str(spec.get("name") or "").strip() or "untitled",
                "path": os.path.abspath(str(spec.get("path") or ".").strip()),
                "build_cmd": str(spec.get("build_cmd") or "").strip(),
                "run_cmd": str(spec.get("run_cmd") or "").strip(),
                "notes": str(spec.get("notes") or "").strip(),
                "created": now_iso(),
            }
            items.append(proj)
            self._write("projects", items)
            return proj

    def update_project(self, pid, patch):
        with self._lock:
            items = self.list_projects()
            for proj in items:
                if proj.get("id") != pid:
                    continue
                for key in ("name", "path", "build_cmd", "run_cmd", "notes"):
                    if key in (patch or {}) and isinstance(patch[key], str):
                        proj[key] = patch[key].strip()
                proj["path"] = os.path.abspath(proj.get("path") or ".")
                self._write("projects", items)
                return proj
        return None

    def delete_project(self, pid):
        with self._lock:
            items = self.list_projects()
            remain = [p for p in items if p.get("id") != pid]
            if len(remain) == len(items):
                return False
            self._write("projects", remain)
            return True

    # ---- build history ----
    def record_build(self, entry):
        with self._lock:
            items = self._read("builds", [])
            if not isinstance(items, list):
                items = []
            items.insert(0, entry)
            del items[MAX_BUILD_HISTORY:]
            self._write("builds", items)

    def list_builds(self):
        with self._lock:
            data = self._read("builds", [])
        return data if isinstance(data, list) else []
