# SPDX-License-Identifier: GPL-3.0-only
"""
pio_ca_bundle_heal.py — PlatformIO pre-build extra script (BUG-429)

PlatformIO's ESP-IDF builder writes $BUILD_DIR/x509_crt_bundle only when the
file is missing, so a reused build directory keeps whatever bundle it first
generated. After the switch to alurix_ca_bundle.pem that meant the old CMN
bundle, AAA root included, in every bench and developer build (bench 2,
2026-10-23). This deletes a bundle that is not exactly the committed PEM before
the builder runs, so it is regenerated. A fresh checkout (CI, releases) has
nothing to delete.

Registered from setup-portal's and custom-wifi's platformio.ini as:

    extra_scripts =
        pre:../scripts/pio_ca_bundle_heal.py
"""

import os
import sys

Import("env")  # noqa: F821 — PlatformIO injects this

# PlatformIO exec()s extra scripts, so __file__ is not defined: find this
# directory from the project, as check_size.py does.
sys.path.insert(0, os.path.join(env["PROJECT_DIR"], os.pardir, "scripts"))  # noqa: F821

import ca_bundle  # noqa: E402

for _path in ca_bundle.heal(env["PROJECT_DIR"], ca_bundle.BUNDLE_PEM.read_text()):  # noqa: F821
    print(f"[ca_bundle] removed stale {_path}; the build regenerates it (BUG-429)")
