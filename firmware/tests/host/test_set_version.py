#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""
test_set_version.py — Host unit tests for set_version.py script.
"""

import os
import sys
import unittest
import tempfile
import shutil
import subprocess
from unittest.mock import MagicMock, patch

class TestSetVersion(unittest.TestCase):
    def setUp(self):
        self.temp_dir = tempfile.mkdtemp()
        self.project_dir = os.path.join(self.temp_dir, "project")
        self.src_dir = os.path.join(self.project_dir, "src")
        os.makedirs(self.src_dir, exist_ok=True)
        
        # Shared set_version.py script in firmware/scripts/ (SH-03)
        firmwares = ["zigbee", "custom-wifi", "setup-portal"]
        shared_script = os.path.abspath(
            os.path.join(os.path.dirname(__file__), "../../scripts/set_version.py")
        )
        self.script_paths = {fw: shared_script for fw in firmwares}

    def tearDown(self):
        shutil.rmtree(self.temp_dir)

    def test_gitignore_covers_version_h(self):
        """REQ: .gitignore must cover the generated src/version.h files."""
        root_dir = os.path.abspath(os.path.join(os.path.dirname(__file__), "../../.."))
        gitignore_path = os.path.join(root_dir, ".gitignore")
        
        self.assertTrue(os.path.exists(gitignore_path), "Project root .gitignore must exist")
        with open(gitignore_path, "r") as f:
            content = f.read()
            
        self.assertIn("firmware/*/src/version.h", content, 
                      "gitignore must contain the pattern to ignore generated version headers")

    def test_version_h_generation(self):
        """Test that executing set_version.py writes version.h to project/src/ for all firmwares."""
        for fw, script_path in self.script_paths.items():
            with self.subTest(firmware=fw):
                # Clean src dir for each run
                shutil.rmtree(self.src_dir)
                os.makedirs(self.src_dir, exist_ok=True)
                
                mock_env = MagicMock()
                mock_env.subst.side_effect = lambda x: self.project_dir if "$PROJECT_DIR" in x else f"/mock/{fw}/build"
                
                # Read the set_version.py source code
                with open(script_path, "r") as f:
                    script_code = f.read()

                # Context to execute the script in
                context = {
                    "Import": lambda name: None,
                    "env": mock_env,
                    "__file__": script_path,
                }

                # Mock the environment to NOT have CI set to fail if version is unknown
                with patch.dict(os.environ, {"CI": ""}):
                    exec(script_code, context)

                # Check that version.h was created in self.src_dir
                version_header_path = os.path.join(self.src_dir, "version.h")
                self.assertTrue(os.path.exists(version_header_path), f"version.h must be written to project/src/ for {fw}")

                # Verify the contents of version.h
                with open(version_header_path, "r") as f:
                    lines = f.read().splitlines()

                self.assertIn("#pragma once", lines)
                
                # Find the define lines (string version + packed, BUG-14)
                define_line = [l for l in lines if l.startswith('#define FIRMWARE_VERSION "')]
                self.assertEqual(len(define_line), 1)
                self.assertTrue(define_line[0].endswith('"'))
                packed_line = [l for l in lines if l.startswith("#define FIRMWARE_VERSION_PACKED ")]
                self.assertEqual(len(packed_line), 1)
                self.assertRegex(packed_line[0],
                                 r"^#define FIRMWARE_VERSION_PACKED 0x[0-9A-F]{8}u$")

    def test_ci_assertion_fails_on_unknown(self):
        """Test that in CI environment, 'unknown' version triggers build failure for all firmwares."""
        for fw, script_path in self.script_paths.items():
            with self.subTest(firmware=fw):
                mock_env = MagicMock()
                mock_env.subst.side_effect = lambda x: self.project_dir if "$PROJECT_DIR" in x else f"/mock/{fw}/build"
                
                # Read set_version.py
                with open(script_path, "r") as f:
                    script_code = f.read()

                # Context to execute in
                context = {
                    "Import": lambda name: None,
                    "env": mock_env,
                    "__file__": script_path,
                }

                # Mock git call to fail so it returns 'unknown'
                with patch("subprocess.check_output", side_effect=subprocess.CalledProcessError(1, "git")):
                    with patch.dict(os.environ, {"CI": "1"}):
                        with self.assertRaises(RuntimeError) as ctx:
                            exec(script_code, context)
                        self.assertIn("git describe failed", str(ctx.exception))

    # ── "-dirty" handling ────────────────────────────────────────────────────
    #
    # Every develop build from 2026-04-23 (1021ee4) to 2026-08-15 reported
    # "v…-dirty": the CI build step deleted the tracked per-env sdkconfig
    # before pio run, and `git describe --dirty` saw the deletion. The flash
    # tool served those binaries. These pin the guard that makes that loud.

    def _run_with_git(self, script_path, describe_out, status_out, extra_env):
        """exec set_version.py with git describe/status answered by stubs."""
        mock_env = MagicMock()
        mock_env.subst.side_effect = lambda x: self.project_dir if "$PROJECT_DIR" in x else "/mock/build"
        with open(script_path, "r") as f:
            script_code = f.read()
        context = {"Import": lambda name: None, "env": mock_env, "__file__": script_path}

        def fake_check_output(args, **kwargs):
            if "describe" in args:
                return describe_out.encode()
            if "status" in args:
                return status_out.encode()
            raise AssertionError(f"unexpected git call: {args}")

        # Start from no CI at all, so the suite gives the same answers when
        # it runs inside a CI job (whose own GITHUB_ACTIONS/RUNNER_OS would
        # otherwise leak in) as on a laptop.
        env = {"CI": "", "GITHUB_ACTIONS": "", "RUNNER_OS": "", "RUNNER_ENVIRONMENT": ""}
        env.update(extra_env)
        with patch("subprocess.check_output", side_effect=fake_check_output):
            with patch.dict(os.environ, env):
                exec(script_code, context)

    def test_dirty_on_github_hosted_runner_fails_the_build(self):
        """A GitHub-hosted build (what deploy_dev/release ship) must never be dirty."""
        for fw, script_path in self.script_paths.items():
            with self.subTest(firmware=fw):
                with self.assertRaises(RuntimeError) as ctx:
                    self._run_with_git(
                        script_path, "v0.3.0-393-g0d7c243-dirty",
                        " D firmware/setup-portal/sdkconfig.esp32-c6-devkitc-1",
                        {"CI": "1", "RUNNER_ENVIRONMENT": "github-hosted"})
                msg = str(ctx.exception)
                self.assertIn("dirty", msg)
                # The offending file is named, so the log says what to fix.
                self.assertIn("sdkconfig.esp32-c6-devkitc-1", msg)

    def test_dirty_on_self_hosted_runner_is_allowed(self):
        """HIL builds test-API overlays that regenerate sdkconfig.<env>; those
        binaries are never shipped, so a dirty tree there is not an error."""
        for fw, script_path in self.script_paths.items():
            with self.subTest(firmware=fw):
                self._run_with_git(
                    script_path, "v0.3.0-393-g0d7c243-dirty", " M firmware/x/sdkconfig.esp32-c6-devkitc-1",
                    {"CI": "1", "GITHUB_ACTIONS": "true", "RUNNER_OS": "macOS",
                     "RUNNER_ENVIRONMENT": "self-hosted"})
                with open(os.path.join(self.src_dir, "version.h")) as f:
                    self.assertIn('"v0.3.0-393-g0d7c243-dirty"', f.read())

    def test_dirty_locally_is_allowed(self):
        """A developer's uncommitted build should say so — that is the point."""
        for fw, script_path in self.script_paths.items():
            with self.subTest(firmware=fw):
                self._run_with_git(
                    script_path, "v0.3.0-1-gabcdef-dirty", " M firmware/shared/src/lamp_wifi.c",
                    {"CI": "", "RUNNER_ENVIRONMENT": ""})
                with open(os.path.join(self.src_dir, "version.h")) as f:
                    self.assertIn('"v0.3.0-1-gabcdef-dirty"', f.read())

    # BUG-394: the shipping builds moved to a SELF-HOSTED Linux
    # runner. RUNNER_ENVIRONMENT says "self-hosted" there exactly as on the
    # HIL benches, so a guard keyed on "github-hosted" alone would have
    # stopped guarding the binaries deploy_dev and release.yml ship.
    LINUX_BOX = {"CI": "true", "GITHUB_ACTIONS": "true", "RUNNER_OS": "Linux",
                 "RUNNER_ENVIRONMENT": "self-hosted"}

    def test_dirty_on_self_hosted_linux_runner_fails_the_build(self):
        for fw, script_path in self.script_paths.items():
            with self.subTest(firmware=fw):
                with self.assertRaises(RuntimeError) as ctx:
                    self._run_with_git(
                        script_path, "v0.3.0-393-g0d7c243-dirty",
                        " M firmware/shared/src/lamp_wifi.c", self.LINUX_BOX)
                self.assertIn("dirty", str(ctx.exception))
                self.assertIn("lamp_wifi.c", str(ctx.exception))

    def test_version_override_refused_on_self_hosted_linux_runner(self):
        for fw, script_path in self.script_paths.items():
            with self.subTest(firmware=fw):
                with self.assertRaises(RuntimeError) as ctx:
                    self._run_with_git(
                        script_path, "v0.4.0-7-gdef456", "",
                        dict(self.LINUX_BOX, SMARTLAMP_VERSION_OVERRIDE="v9.9.9"))
                self.assertIn("SMARTLAMP_VERSION_OVERRIDE", str(ctx.exception))

    def test_version_override_applies_on_a_hil_bench_runner(self):
        """The OTA fault suite builds its v9.9.9 images inside the HIL job."""
        for fw, script_path in self.script_paths.items():
            with self.subTest(firmware=fw):
                self._run_with_git(
                    script_path, "v0.4.0-7-gdef456", "",
                    {"CI": "true", "GITHUB_ACTIONS": "true", "RUNNER_OS": "macOS",
                     "RUNNER_ENVIRONMENT": "self-hosted",
                     "SMARTLAMP_VERSION_OVERRIDE": "v9.9.9"})
                with open(os.path.join(self.src_dir, "version.h")) as f:
                    self.assertIn('"v9.9.9"', f.read())

    def test_clean_on_self_hosted_linux_runner_passes(self):
        for fw, script_path in self.script_paths.items():
            with self.subTest(firmware=fw):
                self._run_with_git(script_path, "v0.3.0-393-g0d7c243", "", self.LINUX_BOX)
                with open(os.path.join(self.src_dir, "version.h")) as f:
                    self.assertIn('"v0.3.0-393-g0d7c243"', f.read())

    def test_clean_on_github_hosted_runner_passes(self):
        for fw, script_path in self.script_paths.items():
            with self.subTest(firmware=fw):
                self._run_with_git(
                    script_path, "v0.3.0-393-g0d7c243", "",
                    {"CI": "1", "RUNNER_ENVIRONMENT": "github-hosted"})
                with open(os.path.join(self.src_dir, "version.h")) as f:
                    self.assertIn('"v0.3.0-393-g0d7c243"', f.read())

    # ── SMARTLAMP_VERSION_OVERRIDE (BUG-254 bench seam) ──────────────────────
    #
    # The OTA fault-injection harness builds real images stamped with a
    # strictly-newer version (e.g. v9.9.9). The override must apply verbatim
    # on the bench and must be refused on GitHub-hosted runners — those are
    # the machines whose binaries ship.

    def test_version_override_applies_on_bench(self):
        for fw, script_path in self.script_paths.items():
            with self.subTest(firmware=fw):
                self._run_with_git(
                    script_path, "v0.4.0-7-gdef456", "",
                    {"CI": "", "RUNNER_ENVIRONMENT": "",
                     "SMARTLAMP_VERSION_OVERRIDE": "v9.9.9"})
                with open(os.path.join(self.src_dir, "version.h")) as f:
                    header = f.read()
                self.assertIn('"v9.9.9"', header)
                # The packed define follows the override too (D1.4).
                self.assertIn("0x00090909u", header)

    def test_version_override_refused_on_github_hosted_runner(self):
        for fw, script_path in self.script_paths.items():
            with self.subTest(firmware=fw):
                with self.assertRaises(RuntimeError) as ctx:
                    self._run_with_git(
                        script_path, "v0.4.0-7-gdef456", "",
                        {"CI": "1", "RUNNER_ENVIRONMENT": "github-hosted",
                         "SMARTLAMP_VERSION_OVERRIDE": "v9.9.9"})
                self.assertIn("SMARTLAMP_VERSION_OVERRIDE", str(ctx.exception))

    def test_empty_override_is_ignored(self):
        for fw, script_path in self.script_paths.items():
            with self.subTest(firmware=fw):
                self._run_with_git(
                    script_path, "v0.4.0-7-gdef456", "",
                    {"CI": "", "RUNNER_ENVIRONMENT": "",
                     "SMARTLAMP_VERSION_OVERRIDE": "  "})
                with open(os.path.join(self.src_dir, "version.h")) as f:
                    self.assertIn('"v0.4.0-7-gdef456"', f.read())

    def test_one_shared_script_and_no_ini_size_literal(self):
        """SH-03 / SP-02: set_version.py is consolidated into a single shared
        script at firmware/scripts/set_version.py, referenced as
        pre:../scripts/set_version.py from all three platformio.ini files, with
        no duplicate extra_scripts/set_version.py or dead override_progsize.py."""
        fw_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "../.."))
        shared_script = os.path.join(fw_root, "scripts", "set_version.py")
        self.assertTrue(os.path.isfile(shared_script), "firmware/scripts/set_version.py must exist")
        for fw in ("setup-portal", "custom-wifi", "zigbee"):
            dup = os.path.join(fw_root, fw, "extra_scripts", "set_version.py")
            self.assertFalse(os.path.exists(dup),
                             f"duplicate {fw}/extra_scripts/set_version.py must be removed (SH-03)")
            ini_path = os.path.join(fw_root, fw, "platformio.ini")
            with open(ini_path, "r") as f:
                ini_text = f.read()
            self.assertIn("pre:../scripts/set_version.py", ini_text,
                          f"{fw}/platformio.ini must reference pre:../scripts/set_version.py")
            self.assertNotIn("board_upload.maximum_size", ini_text,
                             f"{fw}/platformio.ini must not hardcode board_upload.maximum_size (SP-02)")
        dead_override = os.path.join(fw_root, "custom-wifi", "extra_scripts", "override_progsize.py")
        self.assertFalse(os.path.exists(dead_override),
                         "dead custom-wifi/extra_scripts/override_progsize.py must be removed (SH-03)")


class TestPerFirmwareVersioning(unittest.TestCase):
    """BUG-145 (ota-architecture.md §2): per-firmware tag prefixes, prefix
    stripping, the legacy fallback for the transition window, and PROJECT_VER
    stamping via version.txt (BUG-262)."""

    SCRIPT = os.path.abspath(os.path.join(
        os.path.dirname(__file__), "../../scripts/set_version.py"))

    def setUp(self):
        self.temp_dir = tempfile.mkdtemp()

    def tearDown(self):
        shutil.rmtree(self.temp_dir)

    def _run(self, dir_name, describe_answers):
        """exec the script with PROJECT_DIR named dir_name.

        describe_answers maps a --match pattern (or "" for the pattern-less
        legacy call) to either a string reply or an Exception to raise.
        Returns (version_h_text, version_txt_text).
        """
        project_dir = os.path.join(self.temp_dir, dir_name)
        os.makedirs(os.path.join(project_dir, "src"), exist_ok=True)

        mock_env = MagicMock()
        mock_env.subst.side_effect = (
            lambda x: project_dir if "$PROJECT_DIR" in x else "/mock/build")
        with open(self.SCRIPT) as f:
            script_code = f.read()
        context = {"Import": lambda name: None, "env": mock_env,
                   "__file__": self.SCRIPT}

        def fake_check_output(args, **kwargs):
            if "describe" in args:
                pattern = args[args.index("--match") + 1] if "--match" in args else ""
                answer = describe_answers.get(pattern)
                if answer is None:
                    raise AssertionError(f"unexpected describe pattern {pattern!r}")
                if isinstance(answer, Exception):
                    raise answer
                return answer.encode()
            if "status" in args:
                return b""
            raise AssertionError(f"unexpected git call: {args}")

        with patch("subprocess.check_output", side_effect=fake_check_output), \
                patch.dict(os.environ, {"CI": "", "RUNNER_ENVIRONMENT": "",
                                        "GITHUB_ACTIONS": "", "RUNNER_OS": ""}):
            # No CI at all, as on a laptop: inside a CI job the job's own
            # GITHUB_ACTIONS/RUNNER_OS would otherwise make set_version.py
            # treat the dirty case below as a shipping build (BUG-394).
            exec(script_code, context)

        with open(os.path.join(project_dir, "src", "version.h")) as f:
            header = f.read()
        with open(os.path.join(project_dir, "version.txt")) as f:
            version_txt = f.read()
        return header, version_txt

    def test_prefixed_describe_is_stripped(self):
        """A firmware on its own tag reports vX.Y.Z — prefix gone."""
        header, vtxt = self._run("custom-wifi", {
            "smartlamp-wifi-v*": "smartlamp-wifi-v1.2.3-5-gabc123"})
        self.assertIn('"v1.2.3-5-gabc123"', header)
        self.assertEqual(vtxt.strip(), "v1.2.3-5-gabc123")

    def test_each_firmware_uses_its_own_prefix(self):
        for dir_name, prefix in (("custom-wifi", "smartlamp-wifi"),
                                 ("setup-portal", "smartlamp-portal"),
                                 ("zigbee", "smartlamp-zigbee")):
            with self.subTest(firmware=dir_name):
                header, _ = self._run(dir_name, {
                    f"{prefix}-v*": f"{prefix}-v2.0.1"})
                self.assertIn('"v2.0.1"', header)

    def test_no_prefixed_tag_falls_back_to_legacy(self):
        """Transition window: before a firmware's first prefixed tag, the
        repo-wide v* describe applies — never a bare SHA."""
        header, vtxt = self._run("custom-wifi", {
            "smartlamp-wifi-v*": subprocess.CalledProcessError(128, "git"),
            "": "v0.4.0-7-gdef456"})
        self.assertIn('"v0.4.0-7-gdef456"', header)
        self.assertEqual(vtxt.strip(), "v0.4.0-7-gdef456")

    def test_unknown_project_dir_uses_legacy(self):
        header, _ = self._run("some-tool", {"": "v0.4.0"})
        self.assertIn('"v0.4.0"', header)

    # ── FIRMWARE_VERSION_PACKED (BUG-14, ota-architecture.md §2 D1.4) ────────

    def test_packed_define_on_exact_tag(self):
        """vMM.mm.pp → 0x00MMmmpp, emitted alongside FIRMWARE_VERSION."""
        header, _ = self._run("zigbee", {
            "smartlamp-zigbee-v*": "smartlamp-zigbee-v1.2.3"})
        self.assertIn('#define FIRMWARE_VERSION_PACKED 0x00010203u', header)

    def test_packed_define_uses_base_version_on_dev_suffix(self):
        """A dev build between tags packs its BASE version (D1.4)."""
        header, _ = self._run("custom-wifi", {
            "smartlamp-wifi-v*": "smartlamp-wifi-v1.2.3-5-gabc123"})
        self.assertIn('#define FIRMWARE_VERSION_PACKED 0x00010203u', header)

    def test_packed_define_uses_base_version_when_dirty(self):
        header, _ = self._run("setup-portal", {
            "smartlamp-portal-v*": "smartlamp-portal-v0.9.10-2-gdef456-dirty"})
        self.assertIn('#define FIRMWARE_VERSION_PACKED 0x0000090Au', header)

    def test_packed_define_on_legacy_fallback(self):
        """Transition window: the repo-wide describe still packs its base."""
        header, _ = self._run("custom-wifi", {
            "smartlamp-wifi-v*": subprocess.CalledProcessError(128, "git"),
            "": "v0.4.0-7-gdef456"})
        self.assertIn('#define FIRMWARE_VERSION_PACKED 0x00000400u', header)

    def test_packed_define_zero_for_unparseable_version(self):
        """Bare-SHA fallback has no X.Y.Z — packs as 0, which every real
        release compares greater than (OTA never wedges shut)."""
        header, _ = self._run("custom-wifi", {
            "smartlamp-wifi-v*": subprocess.CalledProcessError(128, "git"),
            "": "abc1234"})
        self.assertIn('#define FIRMWARE_VERSION_PACKED 0x00000000u', header)

    def test_packed_component_over_255_fails_the_build(self):
        """Truncation would make the fileVersion compare LOWER than the
        previous release — refuse to build instead (D1.4)."""
        with self.assertRaises(RuntimeError) as ctx:
            self._run("zigbee", {
                "smartlamp-zigbee-v*": "smartlamp-zigbee-v1.256.0"})
        self.assertIn("256", str(ctx.exception))
        self.assertIn("255", str(ctx.exception))

    def test_version_txt_gitignored(self):
        """BUG-262: version.txt is a build product; it must never be tracked."""
        root = os.path.abspath(os.path.join(os.path.dirname(__file__), "../../.."))
        with open(os.path.join(root, ".gitignore")) as f:
            self.assertIn("firmware/*/version.txt", f.read())

    # ── SP-02: dynamic upload.maximum_size & SH-02: upload guard ────────────

    def _run_env(self, dir_name, cli_targets=()):
        """Execute set_version.py for dir_name and return the mock_env."""
        project_dir = os.path.join(self.temp_dir, dir_name)
        os.makedirs(os.path.join(project_dir, "src"), exist_ok=True)
        mock_env = MagicMock()
        mock_env.subst.side_effect = (
            lambda x: project_dir if "$PROJECT_DIR" in x else "/mock/build"
        )
        with open(self.SCRIPT) as f:
            script_code = f.read()
        context = {
            "Import": lambda name: None,
            "env": mock_env,
            "__file__": self.SCRIPT,
            "COMMAND_LINE_TARGETS": list(cli_targets),
        }
        with patch("subprocess.check_output", return_value=b"v0.5.0\n"), \
                patch.dict(os.environ, {"CI": "", "RUNNER_ENVIRONMENT": "",
                                        "GITHUB_ACTIONS": "", "RUNNER_OS": ""}):
            exec(script_code, context)
        return mock_env

    def test_sp02_sets_upload_maximum_size_from_partition_table(self):
        """SP-02: set_version.py injects upload.maximum_size from partition_size.py."""
        sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "../../scripts")))
        from partition_size import partition_for_firmware, partition_size
        for fw in ("setup-portal", "custom-wifi", "zigbee"):
            with self.subTest(firmware=fw):
                mock_env = self._run_env(fw)
                expected = partition_size(partition_for_firmware(fw))
                mock_env.BoardConfig.return_value.update.assert_called_with(
                    "upload.maximum_size", expected
                )

    def test_sp02_unreadable_partition_table_fails_the_build(self):
        """SP-02: with board_upload.maximum_size gone from platformio.ini, zigbee's
        PlatformIO limit comes only from set_version.py (its build CSV has no
        factory/ota_0 app for espressif32 to read). A canonical table that cannot
        be resolved must fail the build, not fall back to the board's default."""
        sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "../../scripts")))
        import partition_size
        with patch("partition_size.partition_size",
                   side_effect=partition_size.PartitionError("table unreadable")):
            with self.assertRaises(partition_size.PartitionError):
                self._run_env("zigbee")

    def test_sh02_blocks_direct_upload_for_custom_wifi_and_zigbee(self):
        """SH-02: pio run -t upload/program on custom-wifi or zigbee is refused."""
        for fw in ("custom-wifi", "zigbee"):
            for target in ("upload", "program"):
                with self.subTest(firmware=fw, target=target):
                    mock_env = self._run_env(fw, cli_targets=[target])
                    mock_env.Exit.assert_called_with(1)
                    pre_targets = [c.args[0] for c in mock_env.AddPreAction.call_args_list]
                    self.assertIn("upload", pre_targets)
                    self.assertIn("program", pre_targets)

    def test_sh02_allows_upload_for_setup_portal_and_normal_builds(self):
        """setup-portal uses ../partitions_unified.csv, and non-upload builds pass."""
        portal_env = self._run_env("setup-portal", cli_targets=["upload"])
        portal_env.Exit.assert_not_called()
        for fw in ("custom-wifi", "zigbee"):
            build_env = self._run_env(fw, cli_targets=[])
            build_env.Exit.assert_not_called()


if __name__ == "__main__":
    unittest.main()

