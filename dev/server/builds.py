"""Build queue with incremental log streaming and history.

- FIFO queue (max_queue); one job runs at a time, next starts on finish.
- Log file is written line-by-line (full, capped at FILE_MAX_BYTES as a
  runaway guard); memory keeps a bounded recent window for streaming.
"""
import collections
import os
import subprocess
import threading
import time

from .store import now_iso

MEMORY_LINES = 20000
FILE_MAX_BYTES = 256 * 1024 * 1024
DEFAULT_MAX_QUEUE = 16


class BuildManager:
    def __init__(self, store, logs_dir, max_queue=DEFAULT_MAX_QUEUE):
        self._store = store
        self._logs_dir = os.path.abspath(logs_dir)
        os.makedirs(self._logs_dir, exist_ok=True)
        self._max_queue = max_queue
        self._lock = threading.RLock()
        self._pending = collections.deque()
        self._job = None
        self._last = None  # most recent finished job (queryable terminal state)
        self._counter = 0

    def start(self, command, cwd, label=None):
        command = (command or "").strip()
        cwd = os.path.abspath(cwd or "")
        if not command:
            return False, "empty command"
        if not os.path.isdir(cwd):
            return False, "cwd not found: " + cwd
        with self._lock:
            if len(self._pending) >= self._max_queue:
                return False, "build queue is full (%d)" % self._max_queue
            self._counter += 1
            job = {
                "id": self._counter,
                "label": (label or command)[:160],
                "command": command,
                "cwd": cwd,
                "status": "queued",
                "started": None,
                "started_ts": None,
                "exit_code": None,
                "ended": None,
                "log_lines": [],
                "total_lines": 0,
                "truncated": False,
                "stop_requested": False,
            }
            self._pending.append(job)
        self._launch_next()
        return True, job["id"]

    def _launch_next(self):
        with self._lock:
            if self._job and self._job["status"] == "running":
                return
            job = None
            while self._pending:
                candidate = self._pending.popleft()
                if candidate["status"] == "cancelled":
                    continue
                job = candidate
                break
            if job is None:
                return
            job["status"] = "running"
            job["started"] = now_iso()
            job["started_ts"] = time.time()
            self._job = job
        flags = subprocess.CREATE_NEW_PROCESS_GROUP if os.name == "nt" else 0
        log_path = os.path.join(self._logs_dir, "build_%d.log" % job["id"])
        try:
            fh = open(log_path, "w", encoding="utf-8", errors="replace")
            fh.write("$ %s\n[cwd] %s\n\n" % (job["command"], job["cwd"]))
            proc = subprocess.Popen(
                job["command"], shell=True, cwd=job["cwd"],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                text=True, encoding="utf-8", errors="replace", bufsize=1,
                creationflags=flags)
        except OSError as exc:
            try:
                fh.close()
            except Exception:  # noqa: BLE001
                pass
            with self._lock:
                job["status"] = "failed"
                job["exit_code"] = -1
                job["ended"] = now_iso()
                job["log_lines"].append("[platform] failed to launch: %s" % exc)
                job["total_lines"] = len(job["log_lines"])
                if self._job is job:
                    self._job = None
            self._finalize(job)
            self._launch_next()
            return
        job["_proc"] = proc
        job["_fh"] = fh
        job["_log_path"] = log_path
        threading.Thread(target=self._pump, args=(job, proc, fh), daemon=True).start()

    def _pump(self, job, proc, fh):
        file_bytes = 0
        for raw in proc.stdout:
            line = raw.rstrip("\r\n")
            with self._lock:
                job["total_lines"] += 1
                if len(job["log_lines"]) < MEMORY_LINES:
                    job["log_lines"].append(line)
                else:
                    job["truncated"] = True
            if file_bytes < FILE_MAX_BYTES:
                try:
                    fh.write(line + "\n")
                    file_bytes += len(line) + 1
                except OSError:
                    file_bytes = FILE_MAX_BYTES  # stop writing, keep streaming
        code = proc.wait()
        try:
            fh.close()
        except OSError:
            pass
        with self._lock:
            job["exit_code"] = code
            if job["stop_requested"]:
                job["status"] = "stopped"
            else:
                job["status"] = "ok" if code == 0 else "failed"
            job["ended"] = now_iso()
            final = "[platform] exit code %d (%s)" % (code, job["status"])
            if job["truncated"]:
                final = "[platform] memory window truncated; full log in file. " + final
            job["total_lines"] += 1
            if len(job["log_lines"]) < MEMORY_LINES:
                job["log_lines"].append(final)
            if self._job is job:
                self._job = None
            self._last = job
        self._finalize(job)
        self._launch_next()

    def _finalize(self, job):
        log_path = job.get("_log_path", "")
        duration = max(0.0, time.time() - job["started_ts"]) if job["started_ts"] else 0.0
        try:
            self._store.record_build({
                "id": job["id"],
                "label": job["label"],
                "command": job["command"],
                "cwd": job["cwd"],
                "status": job["status"],
                "exit_code": job["exit_code"],
                "started": job["started"],
                "ended": job["ended"],
                "duration": round(duration, 2),
                "log_lines": job["total_lines"],
                "log_file": log_path,
                "log_tail": job["log_lines"][-50:],
            })
        except OSError:
            pass

    def cancel(self, jid):
        with self._lock:
            for job in self._pending:
                if job["id"] == jid and job["status"] == "queued":
                    self._pending.remove(job)
                    job["status"] = "cancelled"
                    job["ended"] = now_iso()
                    break
            else:
                return False
        self._finalize(job)
        return True

    def stop(self):
        with self._lock:
            job = self._job
            if not job or job["status"] != "running":
                return False
            job["stop_requested"] = True
            proc = job.get("_proc")
        if proc is None or proc.poll() is not None:
            return True
        if os.name == "nt":
            subprocess.run(["taskkill", "/PID", str(proc.pid), "/T", "/F"],
                           capture_output=True, text=True)
        else:
            proc.terminate()
        return True

    def status(self, since=0):
        with self._lock:
            current = self._job
            last = self._last
            queued = [{"id": j["id"], "label": j["label"], "status": j["status"]}
                      for j in self._pending]
            running = bool(current and current["status"] == "running")
            job = current if current is not None else last
            if job is None:
                return {"running": False, "job": None, "queued": queued,
                        "queued_count": len(queued)}
            lines = job["log_lines"]
            since = max(0, int(since))
            mem_start = job["total_lines"] - len(lines)
            reset = since < mem_start
            if reset:
                since = mem_start
            payload = {
                "id": job["id"],
                "label": job["label"],
                "command": job["command"],
                "cwd": job["cwd"],
                "status": job["status"],
                "exit_code": job["exit_code"],
                "started": job["started"],
                "ended": job["ended"],
                "truncated": job["truncated"],
                "total_lines": job["total_lines"],
                "from": since,
                "log_lines": lines[since - mem_start:],
            }
            payload["running"] = running
            payload["reset"] = reset
            return {"running": running, "job": payload,
                    "queued": queued, "queued_count": len(queued)}

    def wait_idle(self, timeout=120):
        deadline = time.time() + timeout
        while time.time() < deadline:
            st = self.status()
            if not st["running"] and not st["queued_count"]:
                return True
            time.sleep(0.1)
        return False
