#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Host tests for esphome_project_version.py (BUG-7, D7.4).

The ESPHome build's project version must mirror set_version.py's
get_firmware_version semantics (prefixed smartlamp-esphome-v* describe,
legacy v* fallback, dirty suffix) and then normalize for ESPHome's
string-equality update check: tag-exact → bare X.Y.Z, dev → full describe
body, no-tags → bare SHA.

Each case builds a throwaway git repo so the shapes are the real ones git
produces, not hand-typed fixtures.
"""

import os
import shutil
import subprocess
import sys
import tempfile
import unittest

SCRIPTS = os.path.abspath(
    os.path.join(os.path.dirname(__file__), "..", "..", "scripts"))
sys.path.insert(0, SCRIPTS)

from esphome_project_version import (  # noqa: E402
    describe_version,
    project_version,
)


def _git(repo, *args):
    subprocess.check_output(
        ["git", "-c", "user.email=t@t", "-c", "user.name=t"] + list(args),
        cwd=repo, stderr=subprocess.STDOUT)


class EsphomeProjectVersionTest(unittest.TestCase):
    def setUp(self):
        self.repo = tempfile.mkdtemp(prefix="epv-test-")
        self.env = os.environ.copy()
        self.env.pop("GIT_DIR", None)
        self.env.pop("GIT_WORK_TREE", None)
        _git(self.repo, "init", "-q")
        self._commit("one")

    def tearDown(self):
        shutil.rmtree(self.repo, ignore_errors=True)

    def _commit(self, name):
        with open(os.path.join(self.repo, name), "w") as f:
            f.write(name)
        _git(self.repo, "add", ".")
        _git(self.repo, "commit", "-q", "-m", name)

    def _pv(self):
        return project_version(self.repo, self.env)

    def _describe(self):
        return describe_version(self.repo, self.env)

    def test_tag_exact_is_bare_semver(self):
        """A tag-exact build emits bare X.Y.Z — the exact string the
        esphome manifest dialect carries (string-equality, D7.1)."""
        _git(self.repo, "tag", "-a", "smartlamp-esphome-v1.2.0", "-m", "r")
        self.assertEqual(self._describe(), "v1.2.0")
        self.assertEqual(self._pv(), "1.2.0")

    def test_commits_after_tag_carry_full_describe(self):
        """Dev builds keep the -N-g<hash> suffix (minus the leading 'v') so
        they never string-match a manifest version."""
        _git(self.repo, "tag", "-a", "smartlamp-esphome-v1.2.0", "-m", "r")
        self._commit("two")
        v = self._pv()
        self.assertRegex(v, r"^1\.2\.0-1-g[0-9a-f]+$")

    def test_dirty_suffix(self):
        """Uncommitted tracked changes append -dirty, same as set_version."""
        _git(self.repo, "tag", "-a", "smartlamp-esphome-v1.2.0", "-m", "r")
        with open(os.path.join(self.repo, "one"), "w") as f:
            f.write("changed")
        self.assertEqual(self._pv(), "1.2.0-dirty")

    def test_legacy_fallback_without_prefixed_tag(self):
        """Until the first smartlamp-esphome tag exists, the legacy
        repo-wide v* describe applies (transition fallback, BUG-145)."""
        _git(self.repo, "tag", "-a", "v0.4.0", "-m", "legacy")
        self._commit("two")
        v = self._pv()
        self.assertRegex(v, r"^0\.4\.0-1-g[0-9a-f]+$")

    def test_prefixed_tag_wins_over_legacy(self):
        """A prefixed tag beats the legacy fallback even when both match."""
        _git(self.repo, "tag", "-a", "v0.4.0", "-m", "legacy")
        _git(self.repo, "tag", "-a", "smartlamp-esphome-v1.0.0", "-m", "r")
        self.assertEqual(self._pv(), "1.0.0")

    def test_other_firmware_prefix_is_never_stripped(self):
        """A smartlamp-zigbee tag must never be presented as an esphome
        release version (per-firmware versioning, BUG-145). Note the
        mirrored set_version.py semantics: the legacy fallback describe
        has NO match pattern, so another firmware's tag can surface in the
        transition window — but only verbatim (prefix intact, so it can
        never string-match an esphome manifest), never stripped to bare
        X.Y.Z as if it were ours."""
        _git(self.repo, "tag", "-a", "smartlamp-zigbee-v2.0.0", "-m", "z")
        v = self._pv()
        self.assertNotEqual(v, "2.0.0")
        self.assertIn("smartlamp-zigbee", v)

    def test_no_tags_falls_back_to_bare_sha(self):
        """With no tags at all, the --always SHA passes through untouched
        (never string-matches any manifest — correct for an unversioned
        bench build)."""
        v = self._pv()
        self.assertRegex(v, r"^[0-9a-f]{7,}$")

    def test_cli_prints_version(self):
        out = subprocess.check_output(
            [sys.executable,
             os.path.join(SCRIPTS, "esphome_project_version.py"),
             "--repo-root", self.repo],
            env=self.env).decode().strip()
        self.assertEqual(out, self._pv())

    def test_build_sh_invokes_helper_and_injects_substitution(self):
        """Contract with build.sh: it derives the version via this helper
        and injects it with `esphome -s project_version` on every compile
        invocation (D7.4 — the YAML value is never what ships)."""
        build_sh = os.path.join(
            SCRIPTS, "..", "esphome", "build.sh")
        with open(build_sh) as f:
            content = f.read()
        self.assertIn("esphome_project_version.py", content)
        self.assertEqual(
            content.count(
                '-s project_version "$VERSION" "${EXTRA_ARGS[@]}" compile'),
            2,
            "both esphome compile invocations must inject the version "
            "(BUG-277 added pass-through extra args after it)")
        # BUG-277: the bench version-override seam must refuse the
        # production yaml — a shipped build never carries a fake version.
        self.assertIn('SMARTLAMP_VERSION_OVERRIDE', content)
        self.assertIn('alurix-smart-lamp-kit.yaml" ]; then', content)

    def test_yaml_has_no_hand_typed_release_version(self):
        """BUG-7: the YAML substitution must be the 0.0.0-dev sentinel, not
        a hand-typed release number."""
        yaml_path = os.path.join(SCRIPTS, "..", "esphome",
                                 "alurix-smart-lamp-kit.yaml")
        with open(yaml_path) as f:
            content = f.read()
        self.assertIn('project_version: "0.0.0-dev"', content)


if __name__ == "__main__":
    unittest.main()
