#!/usr/bin/env python3
"""Firmware version from the git tags, as Semantic Versioning (docs/RELEASING.md).

  on tag v1.2.0              1.2.0
  5 commits after it         1.2.1-dev.5+a1b2c3d
  5 commits after v1.3.0-rc.1  1.3.0-rc.1.dev.5+a1b2c3d
  no release tag yet         0.0.0-dev.40+a1b2c3d
  with uncommitted changes   ...dirty at the end

So development builds sort after the release they are based on and before the
next one. CMakeLists.txt puts the result in the image's app description.
"""
import os
import re
import subprocess
import sys

MAX_LEN = 31        # esp_app_desc_t.version is char[32]
_NUM = r"(?:0|[1-9]\d*)"
_ID = r"(?:0|[1-9]\d*|\d*[A-Za-z-][0-9A-Za-z-]*)"
RELEASE_RE = re.compile(rf"({_NUM})\.({_NUM})\.({_NUM})(?:-({_ID}(?:\.{_ID})*))?")


def parse_release(version):
    """(major, minor, patch, prerelease or None) of "1.2.0" or "1.3.0-rc.1"; None if it isn't one."""
    m = RELEASE_RE.fullmatch(version)
    return (int(m[1]), int(m[2]), int(m[3]), m[4]) if m and len(version) <= MAX_LEN else None


def from_describe(tag, commits, commit_hash, dirty):
    """tag: "v1.2.0" or None if there is none; commits: how many since then."""
    base = parse_release(tag[1:]) if tag else (0, 0, -1, None)
    if base is None:
        raise ValueError(f"tag {tag} is not vMAJOR.MINOR.PATCH[-prerelease]")
    major, minor, patch, pre = base
    if tag and commits == 0 and not dirty:
        return tag[1:]
    core = f"{major}.{minor}.{patch}-{pre}.dev.{commits}" if pre else f"{major}.{minor}.{patch + 1}-dev.{commits}"
    for build in (f"+{commit_hash}" + (".dirty" if dirty else ""), f"+{commit_hash}", ""):
        if len(core + build) <= MAX_LEN:
            return core + build
    return core[:MAX_LEN]


def _git(repo, *args):
    return subprocess.run(["git", "-C", repo, *args], capture_output=True, text=True, check=True).stdout.strip()


def from_git(repo):
    try:
        commit_hash = _git(repo, "rev-parse", "--short=7", "HEAD")
    except (OSError, subprocess.CalledProcessError):
        return "0.0.0-dev"      # a source archive, or no git
    dirty = bool(_git(repo, "status", "--porcelain", "--untracked-files=no"))
    try:
        # On a commit with several release tags this gives the newest
        here = [t for t in _git(repo, "tag", "--points-at", "HEAD", "--sort=-v:refname").split()
                if t.startswith("v") and parse_release(t[1:])]
        finals = [t for t in here if not parse_release(t[1:])[3]]
        if here:
            return from_describe((finals or here)[0], 0, commit_hash, dirty)
        out = _git(repo, "describe", "--tags", "--long", "--match", "v[0-9]*.[0-9]*.[0-9]*")
        tag, n, _ = out.rsplit("-", 2)
        return from_describe(tag, int(n), commit_hash, dirty)
    except subprocess.CalledProcessError:
        return from_describe(None, int(_git(repo, "rev-list", "--count", "HEAD")), commit_hash, dirty)


if __name__ == "__main__":
    try:
        print(from_git(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")))
    except ValueError as e:
        sys.exit(f"version.py: {e}")
