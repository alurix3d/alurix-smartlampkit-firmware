#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Alurix Smart Lamp Kit — build the managed rollback-enabled bootloader (BUG-253)

ota-architecture.md §4.5: the bootloader is a MANAGED component — built once
from setup-portal's build with CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y,
referenced by every bundle recipe, never whatever a local build happened to
produce. Tier-1 recovery (§5, automatic rollback) needs the flag in the
bootloader; the matching app-side flag rollout is BUG-140 and deliberately
NOT touched here. A rollback-enabled bootloader is safe for apps that do not
use rollback — they boot normally.

Mechanism (per docs/esp32-build-config.md — the generated
sdkconfig.<env> wins once it exists, and it records whatever overlay built
it):

  1. rm -f sdkconfig.<env>                     (no stale config wins)
  2. SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.bootloader" pio run
  3. verify the generated config actually carries the rollback flag
  4. copy out bootloader.bin (+ partitions.bin — same table either way)
  5. rm -f sdkconfig.<env>                     (no overlay pollution left
     for the next plain `pio run`, which must be the production build)

Usage:
    python3 build_managed_bootloader.py --out-dir DIR [--compare PLAIN.bin]

Prints the produced bootloader's sha256 + size; --compare fails if the
managed bootloader is byte-identical to a plain one (the flag changed
nothing — something is wrong).
"""

import argparse
import hashlib
import os
import shutil
import subprocess
import sys
from pathlib import Path

SCRIPT_DIR = Path(__file__).parent
REPO_ROOT = SCRIPT_DIR.parent.parent
PORTAL_DIR = REPO_ROOT / "firmware" / "setup-portal"
PIO_ENV = "esp32-c6-devkitc-1"
OVERLAY = "sdkconfig.bootloader"
ROLLBACK_FLAG = "CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y"


def sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def find_pio() -> str:
    """Prefer the PlatformIO core's own penv (the bench convention), else PATH.

    The core is PLATFORMIO_CORE_DIR when set — CI gives each runner its own
    (BUG-400) and installs pio into the job's venv, so the core there has no
    penv/bin/pio and the PATH one is used — and ~/.platformio otherwise.
    """
    core = os.environ.get("PLATFORMIO_CORE_DIR")
    core_dir = Path(core) if core else Path.home() / ".platformio"
    penv = core_dir / "penv" / "bin" / "pio"
    if penv.exists():
        return str(penv)
    found = shutil.which("pio")
    if found:
        return found
    raise SystemExit(f"❌ PlatformIO not found (no {penv} "
                     "and no `pio` on PATH)")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out-dir", type=Path, required=True,
                        help="where bootloader.bin + partitions.bin land")
    parser.add_argument("--compare", type=Path,
                        help="a plain (non-managed) bootloader.bin; fail if "
                             "the managed one is byte-identical")
    args = parser.parse_args(argv)

    overlay = PORTAL_DIR / OVERLAY
    if not overlay.is_file():
        raise SystemExit(f"❌ missing tracked overlay {overlay}")

    gen_config = PORTAL_DIR / f"sdkconfig.{PIO_ENV}"
    build_dir = PORTAL_DIR / ".pio" / "build" / PIO_ENV

    # 1. A pre-existing generated config would silently win over the overlay.
    gen_config.unlink(missing_ok=True)

    env = dict(os.environ)
    env["SDKCONFIG_DEFAULTS"] = f"sdkconfig.defaults;{OVERLAY}"

    try:
        # 2. Full portal build — the bootloader is a sub-build of it; there is
        # no bootloader-only PlatformIO target.
        print(f"==> pio run (SDKCONFIG_DEFAULTS={env['SDKCONFIG_DEFAULTS']})")
        result = subprocess.run([find_pio(), "run", "-e", PIO_ENV],
                                cwd=PORTAL_DIR, env=env)
        if result.returncode != 0:
            raise SystemExit("❌ managed bootloader build failed")

        # 3. Trust the generated config over intent: the overlay must actually
        # have taken effect (docs/esp32-build-config.md: the generated file records
        # whatever overlay built it).
        if ROLLBACK_FLAG not in gen_config.read_text():
            raise SystemExit(
                f"❌ {gen_config.name} does not carry {ROLLBACK_FLAG} — the "
                "overlay was not applied (stale build directory? delete "
                f"{build_dir} and retry)")

        # 4. Extract the artifacts.
        bootloader = build_dir / "bootloader.bin"
        partitions = build_dir / "partitions.bin"
        for artifact in (bootloader, partitions):
            if not artifact.is_file():
                raise SystemExit(f"❌ build produced no {artifact}")

        args.out_dir.mkdir(parents=True, exist_ok=True)
        out_bootloader = args.out_dir / "bootloader.bin"
        out_partitions = args.out_dir / "partitions.bin"
        shutil.copyfile(bootloader, out_bootloader)
        shutil.copyfile(partitions, out_partitions)
    finally:
        # 5. Never leave the overlay's generated config behind: the next plain
        # `pio run` must regenerate production config from sdkconfig.defaults.
        gen_config.unlink(missing_ok=True)

    digest = sha256_file(out_bootloader)
    size = out_bootloader.stat().st_size
    print(f"✅ managed bootloader: {out_bootloader}")
    print(f"   sha256 {digest}")
    print(f"   size   {size} bytes")
    print(f"   partitions.bin sha256 {sha256_file(out_partitions)}")

    if args.compare:
        plain = sha256_file(args.compare)
        if plain == digest:
            raise SystemExit(
                "❌ managed bootloader is byte-identical to the plain one — "
                "the rollback flag changed nothing; investigate before using")
        print(f"   differs from plain bootloader ({plain[:16]}…) ✓")
    return 0


if __name__ == "__main__":
    sys.exit(main())
