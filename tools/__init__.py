"""The development build's tools, as one package: run each with `python3 -m tools.<package>.<module>` from the
repository's root, as dev.sh does."""

import hashlib
import os
import sys

# The repository's root.
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def windows_drive(path):
    """Returns true if `path` is on a Windows drive that WSL mounts (9P or DrvFs), where every file operation crosses
    from the Linux kernel to Windows', and a build is many times slower than on WSL's own file system."""
    if not sys.platform.startswith("linux"):
        return False
    try:
        with open("/proc/self/mounts", encoding="utf-8") as f:
            mounts = [line.split() for line in f]
    except OSError:
        return False
    # The mount that holds the path is the one with the longest mount point above it.
    best, kind = "", None
    for fields in mounts:
        point = fields[1].replace("\\040", " ")
        if (path == point or path.startswith(point.rstrip("/") + "/")) and len(point) >= len(best):
            best, kind = point, fields[2]
    return kind in ("9p", "drvfs", "v9fs")


def builds_root():
    """The directory that the build directories are under: PR_BUILDS if it is set, the repository's root, or, for a
    checkout on a Windows drive under WSL, a directory of this checkout's own in the user's cache on WSL's file system.
    Each checkout has its own, so worktrees' builds stay apart."""
    if os.environ.get("PR_BUILDS"):
        return os.path.abspath(os.environ["PR_BUILDS"])
    if not windows_drive(ROOT):
        return ROOT
    cache = os.environ.get("XDG_CACHE_HOME") or os.path.join(os.path.expanduser("~"), ".cache")
    key = hashlib.sha256(ROOT.encode("utf-8")).hexdigest()[:12]
    return os.path.join(cache, "prax", "builds", os.path.basename(ROOT) + "-" + key)


BUILDS = builds_root()
# The default build's directory. PR_BUILD_DIR names it in place of build, for a second checkout's work beside the
# first's, or work that must not share a build with another running at the same time.
DEFAULT_BUILD = os.path.join(BUILDS, os.environ.get("PR_BUILD_DIR", "build"))
