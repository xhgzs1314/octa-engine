"""Command guard: destructive-pattern blocking (overridable) + audit log."""
import os
import re
import threading

from .store import now_iso

# Destructive patterns; regular build/dev commands must pass.
_DANGEROUS = [
    (re.compile(r"\bshutdown\b", re.I), "system shutdown"),
    (re.compile(r"\bformat\b", re.I), "disk format"),
    (re.compile(r"\bdiskpart\b", re.I), "diskpart"),
    (re.compile(r"\bbcdedit\b", re.I), "boot configuration"),
    (re.compile(r"\bvssadmin\b.+\bdelete\b", re.I), "shadow copy deletion"),
    (re.compile(r"\bcipher\s+/w", re.I), "disk wipe"),
    (re.compile(r"\bwevtutil\b.+\bcl\b", re.I), "event log wipe"),
    (re.compile(r"\brd(t)?\s+/s\s+/q\s+\"?[a-z]:\\\"?\s*$", re.I), "drive-root deletion"),
    (re.compile(r"\bdel\b.+[a-z]:\\(\*\.\*|\*)", re.I), "drive-root deletion"),
    (re.compile(r"\brm\s+-[rf]{2}\s+/(?:\s|$)", re.I), "filesystem-root deletion"),
    (re.compile(r"\bmkfs\b", re.I), "filesystem creation"),
    (re.compile(r"\bdd\b.+of=/dev/", re.I), "raw device write"),
    (re.compile(r":\(\)\s*\{\s*:\s*\|\s*:\s*&\s*\}\s*;"), "fork bomb"),
    (re.compile(r"\breg\s+delete\b.+\bHK(LM|U)\b", re.I), "registry hive deletion"),
]


def check_command(command):
    """Return (allowed, reason). Purely pattern-based; local-dev friendly."""
    cmd = (command or "").strip()
    for pattern, reason in _DANGEROUS:
        if pattern.search(cmd):
            return False, "blocked by guard: %s" % reason
    return True, ""


class Auditor:
    """Append-only audit log for build/run commands."""

    def __init__(self, data_dir):
        self.path = os.path.join(os.path.abspath(data_dir), "audit.log")
        self._lock = threading.Lock()

    def record(self, command, cwd, remote, blocked):
        line = "%s | %s | %s | cwd=%s | %s\n" % (
            now_iso(), "BLOCKED" if blocked else "ALLOWED", remote or "-",
            cwd, (command or "").replace("\n", " "))
        try:
            with self._lock:
                with open(self.path, "a", encoding="utf-8") as f:
                    f.write(line)
        except OSError:
            pass
