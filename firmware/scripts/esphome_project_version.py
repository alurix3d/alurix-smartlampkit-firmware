#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Alurix Smart Lamp Kit — ESPHome project version derivation (BUG-7, D7.4)

The one place the ESPHome firmware's displayed version comes from. build.sh
calls this and injects the result as the `project_version` substitution
(`esphome -s project_version <value> compile …`), which lands in
`esphome.project.version` and therefore in the compiled-in
ESPHOME_PROJECT_VERSION. Nothing is ever hand-typed in the YAML (the YAML's
substitution default is a "0.0.0-dev" sentinel that only a build outside
build.sh would ever ship).

Version semantics — the same rules as the PlatformIO firmwares'
firmware/scripts/set_version.py (get_firmware_version), which this module
mirrors because set_version.py cannot be imported (it executes PlatformIO's
`Import("env")` at module scope):

  - prefixed describe first: `git describe --tags --match
    "smartlamp-esphome-v*" --dirty`, prefix stripped;
  - legacy repo-wide `v*` describe when no prefixed tag matches (transition
    fallback — develop keeps reporting "v0.4.0-N-g…" rather than collapsing
    to a bare SHA);
  - bare SHA / "unknown" only when there are no tags at all.

On top of that, one ESPHome-specific twist (D7.1/D7.4): ESPHome's
http_request update platform compares the manifest's `version` against
ESPHOME_PROJECT_VERSION by STRING EQUALITY, and the manifest dialect
(manifest_dialects.esphome_manifest) carries the bare X.Y.Z. So:

  - a TAG-EXACT build ("v1.2.0") emits the bare "1.2.0" — exactly what the
    manifest for that release says, so a freshly updated device compares
    equal and reports up-to-date;
  - a dev build emits the full describe minus the leading "v"
    ("1.2.0-3-gabcdef[-dirty]") — it never string-matches any manifest
    version, so HA keeps showing an update available against the latest
    release, which is truthful for a between-releases bench build;
  - the no-tags fallback emits the describe output as-is (bare SHA).

Host-tested in firmware/tests/host/test_esphome_project_version.py
(tag-exact, distance, dirty, legacy fallback, no-tag fallback).

Usage:
    python3 firmware/scripts/esphome_project_version.py            # print it
    python3 firmware/scripts/esphome_project_version.py --describe # raw form
"""

import argparse
import os
import re
import subprocess
import sys

TAG_PREFIX = "smartlamp-esphome"


def find_git_context(start_dir):
    """Return (repo_root, env) — same traversal as set_version.py.

    Walk up until a .git entry is found (a directory in a normal checkout, a
    file in a linked worktree — os.path.exists covers both) and strip any
    inherited GIT_DIR / GIT_WORK_TREE, which on GitHub Actions can point at
    an Actions-internal path that does not apply here.
    """
    repo_root = start_dir
    curr = os.path.abspath(start_dir)
    while True:
        if os.path.exists(os.path.join(curr, ".git")):
            repo_root = curr
            break
        parent = os.path.dirname(curr)
        if parent == curr:
            break
        curr = parent

    git_env = os.environ.copy()
    git_env.pop("GIT_DIR", None)
    git_env.pop("GIT_WORK_TREE", None)
    return repo_root, git_env


def git_output(args, repo_root, git_env):
    """stdout of a git command, or None if git is missing or it fails."""
    try:
        return subprocess.check_output(
            ["git"] + args,
            stderr=subprocess.DEVNULL,
            cwd=repo_root,
            env=git_env,
        ).decode().strip()
    except (subprocess.CalledProcessError, FileNotFoundError):
        return None


def describe_version(repo_root, git_env):
    """This firmware's raw version string — mirror of set_version.py's
    get_firmware_version for the esphome prefix: "v1.2.3",
    "v1.2.3-3-gabcdef", "v1.2.3-3-gabcdef-dirty", a legacy repo-wide
    describe, a bare SHA, or "unknown"."""
    described = git_output(
        ["describe", "--tags", "--match", f"{TAG_PREFIX}-v*", "--dirty"],
        repo_root, git_env)
    if described and described.startswith(f"{TAG_PREFIX}-"):
        return described[len(TAG_PREFIX) + 1:]

    version = git_output(["describe", "--tags", "--always", "--dirty"],
                         repo_root, git_env)
    return version or "unknown"


def project_version(repo_root=None, git_env=None):
    """The value build.sh injects as esphome.project.version (see module
    docstring for the exact-tag vs dev-build shapes)."""
    if repo_root is None or git_env is None:
        repo_root, git_env = find_git_context(
            os.path.dirname(os.path.abspath(__file__)))
    raw = describe_version(repo_root, git_env)
    # Tag-exact and dev describes both start "vX.Y.Z"; strip the "v" so the
    # tag-exact form is the bare X.Y.Z the manifest string-matches, and the
    # dev form stays the full describe body. Fallback forms (bare SHA,
    # "unknown") pass through untouched.
    if re.match(r"^v\d+\.\d+\.\d+", raw):
        return raw[1:]
    return raw


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--describe", action="store_true",
                        help="print the raw describe form (with the leading "
                             "'v') instead of the injectable project version")
    parser.add_argument("--repo-root", default=None,
                        help="run git here instead of auto-detecting from "
                             "this script's location (tests use this)")
    args = parser.parse_args(argv)

    if args.repo_root:
        repo_root = os.path.abspath(args.repo_root)
        git_env = os.environ.copy()
        git_env.pop("GIT_DIR", None)
        git_env.pop("GIT_WORK_TREE", None)
    else:
        repo_root, git_env = find_git_context(
            os.path.dirname(os.path.abspath(__file__)))

    if args.describe:
        print(describe_version(repo_root, git_env))
    else:
        print(project_version(repo_root, git_env))
    return 0


if __name__ == "__main__":
    sys.exit(main())
