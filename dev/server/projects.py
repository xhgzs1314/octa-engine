"""Project run-process tracking with persistence (survives platform restart)."""
import glob
import json
import os
import subprocess
import threading
import time


def pid_alive(pid):
    if os.name == "nt":
        import ctypes
        PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
        kernel32 = ctypes.windll.kernel32
        handle = kernel32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, int(pid))
        if not handle:
            return False
        kernel32.CloseHandle(handle)
        return True
    try:
        os.kill(int(pid), 0)
        return True
    except OSError:
        return False


class ProcessTracker:
    """Keeps run processes in data/running.json; stop works after restart."""

    def __init__(self, data_dir):
        self.path = os.path.join(os.path.abspath(data_dir), "running.json")
        self._lock = threading.Lock()

    def _load(self):
        try:
            with open(self.path, "r", encoding="utf-8") as f:
                data = json.load(f)
        except (OSError, ValueError):
            return []
        return data if isinstance(data, list) else []

    def _save(self, items):
        os.makedirs(os.path.dirname(self.path), exist_ok=True)
        tmp = self.path + ".tmp"
        try:
            with open(tmp, "w", encoding="utf-8") as f:
                json.dump(items, f, ensure_ascii=False, indent=2)
            os.replace(tmp, self.path)
        except OSError:
            pass

    def add(self, pid, project_id, name, run_cmd):
        with self._lock:
            items = self._load()
            items = [it for it in items if pid_alive(it["pid"])]
            items.append({"pid": pid, "project_id": project_id, "name": name,
                          "run_cmd": run_cmd, "started": time.strftime("%Y-%m-%d %H:%M:%S")})
            self._save(items)

    def list(self):
        with self._lock:
            items = self._load()
            alive = [it for it in items if pid_alive(it["pid"])]
            if len(alive) != len(items):
                self._save(alive)
            return alive

    def stop_pid(self, pid):
        if os.name == "nt":
            r = subprocess.run(["taskkill", "/PID", str(pid), "/T", "/F"],
                               capture_output=True, text=True)
            ok = r.returncode == 0
        else:
            try:
                os.kill(int(pid), 15)
                ok = True
            except OSError:
                ok = False
        with self._lock:
            items = self._load()
            remain = [it for it in items if it["pid"] != pid]
            if len(remain) != len(items):
                self._save(remain)
        return ok

    def stop_project(self, project_id):
        stopped = 0
        for it in self.list():
            if it.get("project_id") == project_id and pid_alive(it["pid"]):
                if self.stop_pid(it["pid"]):
                    stopped += 1
        return stopped


def scan_dir(path):
    path = os.path.abspath((path or "").strip())
    result = {
        "path": path,
        "valid": os.path.isdir(path),
        "has_makefile": False,
        "exes": [],
        "suggested_build_cmd": "",
        "suggested_run_cmd": "",
    }
    if not result["valid"]:
        return result
    result["has_makefile"] = os.path.isfile(os.path.join(path, "Makefile"))
    bin_dir = os.path.join(path, "bin")
    if os.path.isdir(bin_dir):
        for p in sorted(glob.glob(os.path.join(bin_dir, "*.exe"))):
            result["exes"].append("bin/" + os.path.basename(p))
    if result["has_makefile"]:
        result["suggested_build_cmd"] = "mingw32-make -j4"
    if result["exes"]:
        result["suggested_run_cmd"] = result["exes"][0]
    return result


def run_project(proj):
    run_cmd = (proj.get("run_cmd") or "").strip()
    path = proj.get("path") or ""
    if not run_cmd:
        return False, "run command is empty"
    if not os.path.isdir(path):
        return False, "project path not found: " + path
    flags = subprocess.CREATE_NEW_PROCESS_GROUP if os.name == "nt" else 0
    try:
        proc = subprocess.Popen(
            run_cmd, shell=True, cwd=path, stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            creationflags=flags)
        return True, proc.pid
    except OSError as exc:
        return False, str(exc)
