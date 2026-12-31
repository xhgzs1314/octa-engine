"""Read-only filesystem browsing for the client-side path picker."""
import os
import string

MAX_ITEMS = 2000


def list_drives():
    if os.name != "nt":
        return [{"path": os.path.abspath(os.sep), "name": "/"}]
    drives = []
    for letter in string.ascii_uppercase:
        root = letter + ":\\"
        if os.path.exists(root):
            drives.append({"path": root, "name": letter + ":"})
    return drives


def normalize(path):
    return os.path.normpath(os.path.abspath(path))


def list_dir(path):
    """Return directory listing; empty path -> drive list."""
    path = (path or "").strip()
    if not path:
        return {"root": True, "drives": list_drives(), "items": [],
                "path": "", "parent": ""}
    path = normalize(path)
    if not os.path.isdir(path):
        return {"error": "not a directory: %s" % path}
    items = []
    try:
        with os.scandir(path) as it:
            for entry in it:
                try:
                    is_dir = entry.is_dir()
                except OSError:
                    is_dir = False
                item = {"name": entry.name, "path": entry.path, "is_dir": is_dir}
                if not is_dir:
                    try:
                        item["size"] = entry.stat().st_size
                    except OSError:
                        item["size"] = 0
                items.append(item)
                if len(items) >= MAX_ITEMS:
                    break
    except OSError as exc:
        return {"error": "cannot list %s: %s" % (path, exc)}
    dirs = sorted((i for i in items if i["is_dir"]), key=lambda i: i["name"].lower())
    files = sorted((i for i in items if not i["is_dir"]), key=lambda i: i["name"].lower())
    parent = os.path.dirname(path)
    return {
        "root": False,
        "path": path,
        "parent": parent if parent and parent != path else "",
        "drives": list_drives(),
        "items": dirs + files,
    }
