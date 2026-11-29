#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""
test_managed_bootloader.py — guards for the managed-bootloader overlay (BUG-253)

ota-architecture.md §4.5: the bootloader is a managed component, built from
setup-portal with CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y via the tracked
sdkconfig.bootloader overlay. The build itself needs a toolchain and is
exercised by CI's deploy_dev job; what host tests can hold is the overlay
contract — the file exists, is tracked (not swallowed by the
firmware/*/sdkconfig.* gitignore rule), carries exactly the rollback flag,
and does NOT leak into any app's sdkconfig.defaults (that rollout is
BUG-140, explicitly out of scope here).
"""

import importlib.util
import os
import stat
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest import mock

REPO = Path(__file__).resolve().parents[3]
OVERLAY = REPO / "firmware" / "setup-portal" / "sdkconfig.bootloader"
FLAG = "CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y"


class TestOverlayFile(unittest.TestCase):
    def test_overlay_exists(self):
        self.assertTrue(OVERLAY.is_file())

    def test_overlay_sets_only_the_rollback_flag(self):
        lines = [line for line in OVERLAY.read_text().splitlines()
                 if line.strip() and not line.strip().startswith("#")]
        self.assertEqual(lines, [FLAG])

    def test_overlay_is_not_gitignored(self):
        """firmware/*/sdkconfig.* ignores generated configs; the overlay must
        be excepted or a fresh clone silently builds without it."""
        result = subprocess.run(
            ["git", "check-ignore", "-q",
             "firmware/setup-portal/sdkconfig.bootloader"],
            cwd=REPO)
        self.assertNotEqual(result.returncode, 0,
                            "sdkconfig.bootloader is gitignored — add the "
                            "!firmware/*/sdkconfig.bootloader exception")


class TestAppRolloutComplete(unittest.TestCase):
    """This guard flipped direction by design: until BUG-140 it asserted the
    app defaults did NOT carry the rollback flag (the rollout belonged to
    BUG-140, not BUG-253). BUG-140 landed the flag in every shipping
    PlatformIO firmware — from here on, its silent DISAPPEARANCE is the
    defect (an image built without it never writes PENDING_VERIFY and Tier-1
    rollback quietly stops existing)."""

    ROLLOUT = ("setup-portal", "custom-wifi", "zigbee")

    def test_app_sdkconfig_defaults_carry_rollback_flag(self):
        for fw in self.ROLLOUT:
            defaults = REPO / "firmware" / fw / "sdkconfig.defaults"
            self.assertIn("CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y",
                          defaults.read_text(),
                          f"{defaults} lost the rollback flag (BUG-140, "
                          "ota-architecture §5/D9.1)")


class TestBuildScript(unittest.TestCase):
    def test_script_cleans_generated_config(self):
        """docs/esp32-build-config.md: the overlay build must remove
        sdkconfig.<env> before AND after, or the next plain `pio run`
        silently reuses overlay config."""
        src = (REPO / "firmware" / "scripts"
               / "build_managed_bootloader.py").read_text()
        self.assertIn("SDKCONFIG_DEFAULTS", src)
        self.assertIn("finally:", src)
        self.assertGreaterEqual(src.count("unlink(missing_ok=True)"), 2)


def _load_builder():
    path = REPO / "firmware" / "scripts" / "build_managed_bootloader.py"
    spec = importlib.util.spec_from_file_location("build_managed_bootloader", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def _fake_pio(directory: Path) -> Path:
    directory.mkdir(parents=True, exist_ok=True)
    pio = directory / "pio"
    pio.write_text("#!/bin/sh\n")
    pio.chmod(pio.stat().st_mode | stat.S_IXUSR)
    return pio


class TestFindPio(unittest.TestCase):
    """BUG-400: CI gives each runner its own PlatformIO core through
    PLATFORMIO_CORE_DIR. find_pio() used to prefer ~/.platformio/penv/bin/pio
    whatever that variable said, so deploy_dev and release.yml's `parts` could
    run a pio from the shared core instead of the job's own."""

    def setUp(self):
        self.builder = _load_builder()
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.home = self.root / "home"
        self.home_pio = _fake_pio(self.home / ".platformio" / "penv" / "bin")
        self.path_pio = _fake_pio(self.root / "venv" / "bin")

    def tearDown(self):
        self.tmp.cleanup()

    def find(self, core_dir=None):
        env = {"PATH": str(self.path_pio.parent)}
        if core_dir is not None:
            env["PLATFORMIO_CORE_DIR"] = str(core_dir)
        with mock.patch.dict(os.environ, env, clear=True), \
                mock.patch.object(Path, "home", return_value=self.home):
            return self.builder.find_pio()

    def test_without_a_core_dir_the_bench_penv_still_wins(self):
        self.assertEqual(self.find(), str(self.home_pio))

    def test_a_core_dir_without_a_penv_falls_back_to_path_not_home(self):
        core = self.root / ".platformio-ci-runner-smart-lamp-kit"
        core.mkdir()
        self.assertEqual(self.find(core), str(self.path_pio))

    def test_a_core_dir_with_its_own_penv_uses_it(self):
        core = self.root / ".platformio-runner"
        core_pio = _fake_pio(core / "penv" / "bin")
        self.assertEqual(self.find(core), str(core_pio))


if __name__ == "__main__":
    unittest.main()
