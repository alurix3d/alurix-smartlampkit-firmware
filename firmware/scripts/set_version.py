# SPDX-License-Identifier: GPL-3.0-only
"""
set_version.py — PlatformIO pre-build extra script (shared by all firmwares)

Runs at build time to:
  1. Inject the firmware version from git as FIRMWARE_VERSION / FIRMWARE_VERSION_PACKED
     (src/version.h, version.txt, CPPDEFINES).
  2. Derive `upload.maximum_size` dynamically from `firmware/partitions_unified.csv`
     via `partition_size.py` so `platformio.ini` carries no hardcoded byte limit
     (SP-02, AGENTS.md §4/§5).
  3. Refuse `pio run -t upload` / `program` on `custom-wifi` and `zigbee`, whose
     `platformio.ini` files point `board_build.partitions` at single-slot build-only
     CSVs (`partitions_pio_check.csv`, `partitions.csv`) that would overwrite the
     unified partition table on hardware if flashed via PlatformIO (SH-02).

Per-firmware versioning (BUG-145, ota-architecture.md §2): each firmware
versions independently via prefixed tags — `smartlamp-wifi-v1.2.3`,
`smartlamp-portal-v1.0.0`, `smartlamp-zigbee-v1.1.0`. The prefix is derived
from the project directory and stripped from the result, so FIRMWARE_VERSION
keeps its historical shape:
  - Exactly on this firmware's tag:  "v1.2.3"
  - Commits after it:                "v1.2.3-3-gabcdef"
  - Uncommitted changes:             "v1.2.3-3-gabcdef-dirty"

Transition fallback: until a firmware's first prefixed tag exists (and for
project dirs outside the prefix table), the legacy repo-wide `v*` describe
applies — a develop build keeps reporting "v0.4.0-N-g…" rather than
collapsing to a bare SHA.

The value is also written to:
  - src/version.h        — C include (CPPDEFINES don't reach ESP-IDF's CMake)
  - version.txt          — ESP-IDF's PROJECT_VER source, so the esp_app_desc
                           embedded in the image agrees with the compiled
                           banner (BUG-262: slot-detect used to read
                           "0.0.0-dev" out of shipped images)

version.h additionally carries FIRMWARE_VERSION_PACKED (BUG-14, D1.4): the
base X.Y.Z byte-packed as 0x00MMmmpp for the Zigbee OTA fileVersion. A dev
build between tags packs its base version; a component > 255 FAILS the build
(a wrapped fileVersion would compare lower than the release before it); a
version with no leading vX.Y.Z (bare-SHA fallback) packs as 0, which every
real release compares greater than.

Registered from each firmware's platformio.ini as:

    extra_scripts =
        pre:../scripts/set_version.py
"""

import os
import re
import subprocess
import sys

Import("env")  # noqa: F821 — PlatformIO injects this

# Firmware directory name → its release tag prefix (ota-architecture.md §2).
# esphome is listed for completeness; its version injection happens in
# build.sh (D7.4, BUG-224), not through this script.
TAG_PREFIXES = {
    "custom-wifi": "smartlamp-wifi",
    "setup-portal": "smartlamp-portal",
    "zigbee": "smartlamp-zigbee",
    "esphome": "smartlamp-esphome",
}

# Firmwares whose platformio.ini uses a build-only single-slot partition CSV
# (`partitions_pio_check.csv`, `partitions.csv`) to steer PlatformIO's "first
# app partition" size heuristic. Running `pio run -t upload` in these projects
# flashes that build-only table to 0x8000 and bricks the unified layout (SH-02).
_UPLOAD_GUARD_FIRMWARES = ("custom-wifi", "zigbee")
_UPLOAD_TARGETS = {"upload", "program"}


def find_git_context(project_dir):
    """Return (repo_root, env) for running git from a firmware subdirectory.

    PlatformIO sets PROJECT_DIR to the firmware subdirectory (e.g.
    firmware/setup-portal/), but the .git directory lives at the repo
    root two levels up. On GitHub Actions, running git with cwd set to
    the subdirectory fails with "fatal: not a git repository" because
    GIT_DIR may be set to an Actions-internal path that doesn't apply
    here. Fix: traverse up to find the repo root, and strip inherited
    GIT_DIR / GIT_WORK_TREE environment variables.
    """
    repo_root = project_dir
    curr = os.path.abspath(project_dir)
    while True:
        if os.path.exists(os.path.join(curr, ".git")):
            repo_root = curr
            break
        parent = os.path.dirname(curr)
        if parent == curr:  # reached filesystem root without finding .git
            break
        curr = parent

    git_env = os.environ.copy()
    git_env.pop("GIT_DIR", None)
    git_env.pop("GIT_WORK_TREE", None)
    return repo_root, git_env


def git_output(args, repo_root, git_env):
    """stdout of a git command, or None if git is missing or the command fails."""
    try:
        return subprocess.check_output(
            ["git"] + args,
            stderr=subprocess.DEVNULL,
            cwd=repo_root,
            env=git_env,
        ).decode().strip()
    except (subprocess.CalledProcessError, FileNotFoundError):
        return None


def get_firmware_version(repo_root, git_env, project_name):
    """Return this firmware's version string, with fallbacks.

    Prefixed describe first (stripped of the prefix); the legacy repo-wide
    describe when no prefixed tag matches; a bare SHA / "unknown" only when
    there are no tags at all.
    """
    prefix = TAG_PREFIXES.get(project_name)
    if prefix:
        described = git_output(
            ["describe", "--tags", "--match", f"{prefix}-v*", "--dirty"],
            repo_root, git_env)
        if described and described.startswith(f"{prefix}-"):
            return described[len(prefix) + 1:]

    version = git_output(["describe", "--tags", "--always", "--dirty"],
                         repo_root, git_env)
    return version or "unknown"


def pack_firmware_version(version):
    """BUG-14 (ota-architecture.md §2, D1.4): base X.Y.Z → 0x00MMmmpp.

    The Zigbee OTA cluster's currentFileVersion — one byte per component,
    so vMM.mm.pp packs as 0x00MMmmpp (v1.1.0 → 0x00010100). Dev builds
    between tags pack their BASE version (the -N-g<hash>[-dirty] suffix is
    ignored). A component over 255 cannot be packed and FAILS THE BUILD —
    truncating would produce a fileVersion that compares LOWER than the
    release before it, and coordinators would never offer the update.
    Returns 0 when the version has no leading vX.Y.Z (bare-SHA fallback,
    "unknown"): every real release compares greater than 0.
    """
    m = re.match(r"^v(\d+)\.(\d+)\.(\d+)", version)
    if not m:
        return 0
    major, minor, patch = (int(g) for g in m.groups())
    for name, comp in (("major", major), ("minor", minor), ("patch", patch)):
        if comp > 255:
            raise RuntimeError(
                f"Build error: version component {name}={comp} of {version!r} "
                f"exceeds 255 and cannot be byte-packed into a Zigbee OTA "
                f"fileVersion (D1.4) — a truncated value would compare lower "
                f"than the previous release")
    return (major << 16) | (minor << 8) | patch


def shipping_runner():
    """True on a CI runner whose binaries can ship.

    That is GitHub-hosted, and since BUG-394 (2026-10) the self-hosted Linux
    runner, which now builds what deploy_dev and release.yml stage.
    The HIL benches are the only macOS runners; their test builds never ship,
    and they are exempt. RUNNER_ENVIRONMENT alone says "self-hosted" for both,
    so the runner's OS is what tells them apart.
    """
    if os.environ.get("RUNNER_ENVIRONMENT") == "github-hosted":
        return True
    return (os.environ.get("GITHUB_ACTIONS") == "true"
            and os.environ.get("RUNNER_OS") == "Linux")


project_dir = env.subst("$PROJECT_DIR")  # noqa: F821
project_name = os.path.basename(os.path.normpath(project_dir))
repo_root, git_env = find_git_context(project_dir)

# Locate firmware/scripts/ for partition_size.py (both under SCons, where
# __file__ is omitted and PROJECT_DIR is firmware/<name>, and under host tests).
_scripts_candidates = [
    os.path.join(project_dir, os.pardir, "scripts"),
    os.path.join(repo_root, "firmware", "scripts"),
]
if "__file__" in globals():
    _scripts_candidates.insert(0, os.path.dirname(os.path.abspath(__file__)))
for _cand in _scripts_candidates:
    if os.path.isdir(_cand) and _cand not in sys.path:
        sys.path.insert(0, _cand)

from partition_size import (  # noqa: E402
    FIRMWARE_PARTITION,
    partition_for_firmware,
    partition_size,
)

# SP-02: Derive upload.maximum_size from partitions_unified.csv at build time
# instead of hardcoding board_upload.maximum_size in each platformio.ini.
# espressif32's own checkprogsize re-reads it from board_build.partitions when
# that CSV has a factory or ota_0 app (setup-portal, custom-wifi); zigbee's
# build CSV has only ota_1, so its limit comes from here alone. No fallback:
# a canonical table that cannot be read fails the build (PartitionError)
# rather than leaving PlatformIO on the board JSON's whole-flash default.
if project_name in FIRMWARE_PARTITION:
    env.BoardConfig().update(  # noqa: F821
        "upload.maximum_size",
        partition_size(partition_for_firmware(project_name)))


def _requested_cli_targets():
    """Return the set of SCons command-line targets when available."""
    if "COMMAND_LINE_TARGETS" in globals():
        return set(globals()["COMMAND_LINE_TARGETS"] or ())
    try:
        from SCons.Script import COMMAND_LINE_TARGETS  # type: ignore[import-not-found]
        return set(COMMAND_LINE_TARGETS or ())
    except Exception:  # noqa: BLE001
        return set()


def _block_direct_upload(source, target, env):
    """SH-02: Refuse `pio run -t upload` on firmwares with build-only partition CSVs."""
    bar = "=" * 68
    print(
        f"\n{bar}\n"
        f"  ❌ DIRECT PLATFORMIO UPLOAD BLOCKED FOR '{project_name}' (SH-02)\n"
        f"\n"
        f"  {project_name}/platformio.ini points board_build.partitions at a\n"
        f"  build-only single-slot CSV so PlatformIO's size check uses the\n"
        f"  OTA slot size instead of the 1 MB factory slot.\n"
        f"\n"
        f"  Running `pio run -t upload` directly would flash that build-only\n"
        f"  partition table to 0x8000 and overwrite partitions_unified.csv!\n"
        f"\n"
        f"  Use the partition-aware deployment tools instead:\n"
        f"    python3 firmware/tests/device/deploy_test.py run {project_name}\n"
        f"    python3 firmware/deploy_factory.py\n"
        f"{bar}\n"
    )
    env.Exit(1)


if project_name in _UPLOAD_GUARD_FIRMWARES:
    env.AddPreAction("upload", _block_direct_upload)  # noqa: F821
    env.AddPreAction("program", _block_direct_upload)  # noqa: F821
    if _requested_cli_targets() & _UPLOAD_TARGETS:
        _block_direct_upload(None, None, env)  # noqa: F821

version = get_firmware_version(repo_root, git_env, project_name)

# BUG-254: bench-only version override. The OTA fault-injection harness needs
# a REAL image that is strictly newer than whatever the device runs, so the
# fixture-image build helper stamps one via SMARTLAMP_VERSION_OVERRIDE
# (e.g. "v9.9.9"). The git tag remains the version everywhere else (§2) —
# this seam exists only for test images and is refused outright on the
# runners whose binaries deploy_dev/release ship (shipping_runner()).
_override = os.environ.get("SMARTLAMP_VERSION_OVERRIDE", "").strip()
if _override:
    if shipping_runner():
        raise RuntimeError(
            "CI build error: SMARTLAMP_VERSION_OVERRIDE is set on a "
            "shipping CI runner — shipped binaries must derive their "
            "version from git (BUG-254 bench seam only)")
    print(f"[set_version] ⚠️  VERSION OVERRIDE ACTIVE (bench/test builds "
          f"only): {_override} (git says: {version})")
    version = _override

print(f"[set_version] Firmware version: {version}")

# Inject as a C preprocessor define
env.Append(CPPDEFINES=[("FIRMWARE_VERSION", f'\\"{version}\\"')])  # noqa: F821

# Write version.h into src/ so ESP-IDF's CMake build picks it up.
# (PlatformIO CPPDEFINES do not propagate to ESP-IDF's CMake compiler.)
version_packed = pack_firmware_version(version)
src_dir = os.path.join(project_dir, "src")
os.makedirs(src_dir, exist_ok=True)
version_header = os.path.join(src_dir, "version.h")
with open(version_header, "w") as f:
    f.write(f'#pragma once\n'
            f'#define FIRMWARE_VERSION "{version}"\n'
            f'#define FIRMWARE_VERSION_PACKED 0x{version_packed:08X}u\n')

# Write version.txt at the project root: ESP-IDF reads it as PROJECT_VER, so
# the esp_app_desc embedded in the image (what slot-detect and any header
# reader sees) matches the compiled banner instead of "0.0.0-dev" (BUG-262).
# Generated and gitignored, rewritten before every build.
with open(os.path.join(project_dir, "version.txt"), "w") as f:
    f.write(version + "\n")

# Build-time assertion: Fail the build in CI if we get "unknown"
if os.environ.get("CI") and version == "unknown":
    raise RuntimeError("CI build error: git describe failed — FIRMWARE_VERSION would be 'unknown'")

# A "-dirty" version means tracked files were modified when this build ran.
# Locally that is normal and useful. On a shipping CI runner it can only
# mean the workflow itself modified the checkout before building — and those
# are the binaries deploy_dev and release.yml ship, so a beta tester sees
# "-dirty" in the portal footer. Every develop build from 2026-04 to 2026-08
# did exactly that (the build step deleted the tracked per-env sdkconfig) and
# nothing noticed. Name the files, then refuse.
#
# The HIL benches (macOS runners) are exempt: they build test-API overlays
# that regenerate sdkconfig.<env>, and their binaries are never shipped.
if version.endswith("-dirty"):
    dirty = git_output(["status", "--porcelain", "--untracked-files=no"], repo_root, git_env)
    dirty = dirty if dirty is not None else "(git status unavailable)"
    print(f"[set_version] Tree is dirty — git status --porcelain:\n{dirty}")
    if shipping_runner():
        raise RuntimeError(
            "CI build error: FIRMWARE_VERSION would be dirty on a shipping CI "
            "runner — the workflow modified tracked files before building:\n"
            f"{dirty}"
        )
