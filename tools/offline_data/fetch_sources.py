#!/usr/bin/env python3
"""Fetch the pinned Vanilla and Turtle WoW SQL sources.

Every source is checked out at the exact commit in sources.lock; the branch name is
documentation only. Licenses stay in the source directories and are never modified.

Usage:
    python tools/offline_data/fetch_sources.py
    python tools/offline_data/fetch_sources.py --refresh   # re-clone both trees

--refresh deletes only the configured source directories (vanilla_source/, turtle_source/)
when they contain a .git directory. Do not use it if you keep local changes there.
"""
import argparse
import json
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]


def run(cmd, cwd=None):
    return subprocess.run(cmd, cwd=cwd, text=True, capture_output=True)


def git_head(path):
    p = run(["git", "-C", str(path), "rev-parse", "HEAD"])
    return p.stdout.strip() if p.returncode == 0 else None


def fetch_one(name, spec, root, refresh):
    dest = root / spec["directory"]
    sha = spec["commit"]
    repo = spec["repository"]
    print(f"[{name}] {repo} @ {sha} -> {dest}")

    if dest.exists() and refresh:
        if not (dest / ".git").exists():
            raise SystemExit(f"refusing to delete {dest}: it is not a git checkout")
        shutil.rmtree(dest)

    if dest.exists():
        head = git_head(dest)
        if head != sha:
            raise SystemExit(
                f"{dest} is at {head or 'unknown'}, expected {sha}.\n"
                "Run with --refresh to replace the checkout (local changes will be lost)."
            )
    else:
        dest.mkdir(parents=True)
        steps = [
            ["git", "init", "-q"],
            ["git", "remote", "add", "origin", repo],
            ["git", "fetch", "-q", "--depth", "1", "origin", sha],
            ["git", "checkout", "-q", "--detach", "FETCH_HEAD"],
        ]
        for cmd in steps:
            p = run(cmd, cwd=dest)
            if p.returncode != 0:
                raise SystemExit(f"{' '.join(cmd)} failed:\n{p.stderr.strip()}")
        if git_head(dest) != sha:
            raise SystemExit(f"checkout in {dest} does not match {sha}")

    license_path = dest / spec["license"]
    if not license_path.exists():
        raise SystemExit(f"{name}: license file {license_path} is missing")
    print(f"[{name}] verified at {sha}; license kept at {spec['license']}")
    return dest


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--lock", default=str(HERE / "sources.lock"))
    ap.add_argument("--root", default=str(REPO), help="directory that holds vanilla_source/ and turtle_source/")
    ap.add_argument("--refresh", action="store_true", help="re-clone the configured directories")
    args = ap.parse_args()

    root = Path(args.root).resolve()
    lock = json.loads(Path(args.lock).read_text(encoding="utf-8"))
    for name, spec in lock.items():
        fetch_one(name, spec, root, args.refresh)
    print("sources: OK (all commits pinned)")


if __name__ == "__main__":
    sys.exit(main())
