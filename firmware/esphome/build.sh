#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-only
# Alurix Smart Lamp Kit — ESPHome build helper
# Handles the esp_adc CMakeLists dependency before compilation, and injects
# the tag-derived project version (BUG-7, ota-architecture.md §3.3 / D7.4).
#
# Usage:
#   ./build.sh                              # production firmware (what CI builds)
#   ./build.sh alurix-smart-lamp-kit.test.yaml   # BUG-215 bench-only test build
#   ./build.sh alurix-smart-lamp-kit.test.yaml -s ota_manifest_url http://...
#                                           # BUG-277 bench build against the
#                                           # OTA fixture; extra args after the
#                                           # yaml pass straight to esphome
#
# SMARTLAMP_VERSION_OVERRIDE (bench seam, BUG-277): stamps the given version
# instead of the git-derived one, so the EH-OTA variant images can be
# version-distinguishable. Refused for the production yaml — a shipped build
# must never carry a fake version (same rule as set_version.py's seam).
#
# The test overlay inherits the node name from the production YAML, so both
# builds share one .esphome build directory. Switching between them changes
# build flags and therefore forces a rebuild — expected, not a fault.
set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"

# ESPHome 2026.7 and later do not compile this firmware (BUG-394): install it
# with pip install 'esphome<2026.7'. CI pins the same cap in build.yml and
# release.yml; test_export_public_snapshot.py keeps them in step.
ESPHOME_VERSION="$(esphome version)"
ESPHOME_VERSION="${ESPHOME_VERSION#Version: }"
IFS=. read -r ESPHOME_YEAR ESPHOME_MONTH _ <<< "$ESPHOME_VERSION"
if ! [[ "$ESPHOME_YEAR" =~ ^[0-9]+$ && "$ESPHOME_MONTH" =~ ^[0-9]+$ ]]; then
    echo "[build] ERROR: cannot read the ESPHome version from: $ESPHOME_VERSION" >&2
    exit 1
fi
if (( ESPHOME_YEAR > 2026 || (ESPHOME_YEAR == 2026 && ESPHOME_MONTH >= 7) )); then
    echo "[build] ERROR: ESPHome $ESPHOME_VERSION cannot build this firmware." >&2
    echo "        Install a supported one: pip install 'esphome<2026.7'" >&2
    exit 1
fi

YAML="${1:-alurix-smart-lamp-kit.yaml}"
if [ $# -gt 0 ]; then shift; fi
EXTRA_ARGS=("$@")
BUILD_CMAKE="$SCRIPT_DIR/.esphome/build/alurix-smart-lamp-kit/src/CMakeLists.txt"
SRC_CMAKE="$SCRIPT_DIR/CMakeLists.txt"

if [ ! -f "$SCRIPT_DIR/$YAML" ]; then
    echo "[build] ERROR: no such config: $SCRIPT_DIR/$YAML" >&2
    exit 1
fi

# ── Version injection (BUG-7 / D7.4) ────────────────────────────────────────
# The displayed firmware version is never hand-typed in the YAML: it is
# derived from git (smartlamp-esphome-v* tags, same semantics as the other
# firmwares' set_version.py) and passed in as the project_version
# substitution, which becomes esphome.project.version and the compiled-in
# ESPHOME_PROJECT_VERSION. A tag-exact build carries the bare X.Y.Z — the
# exact string the CDN manifest carries, which the http_request update
# platform compares by string equality (BUG-224). A dev build (no tag, or
# commits past one) carries the full describe and simply never matches a
# manifest version — truthful in HA's UI. The derivation script never fails
# the build: with no tags at all it falls back to a bare SHA.
VERSION="$(python3 "$SCRIPT_DIR/../scripts/esphome_project_version.py")"
if [ -n "${SMARTLAMP_VERSION_OVERRIDE:-}" ]; then
    if [ "$YAML" = "alurix-smart-lamp-kit.yaml" ]; then
        echo "[build] ERROR: SMARTLAMP_VERSION_OVERRIDE is a bench seam for" >&2
        echo "        the TEST overlay only — a production build must carry" >&2
        echo "        its git-derived version (BUG-277)." >&2
        exit 1
    fi
    VERSION="$SMARTLAMP_VERSION_OVERRIDE"
    echo "[build] Project version OVERRIDDEN (bench seam): $VERSION"
else
    echo "[build] Project version: $VERSION"
fi

echo "[build] Building $YAML"

# BUG-429: drop a built CA bundle that is not exactly alurix_ca_bundle.pem.
# The PlatformIO builder generates x509_crt_bundle only when it is missing, so
# a reused .esphome build tree (the HIL runner's, a bench's) would otherwise
# keep the ESP-IDF CMN bundle, AAA root included. Nothing to do on a fresh tree.
python3 "$SCRIPT_DIR/../scripts/ca_bundle.py" heal "$SCRIPT_DIR"

# Run ESPHome codegen first to create the build directory
echo "[build] Running ESPHome compile..."
esphome -s project_version "$VERSION" "${EXTRA_ARGS[@]}" compile "$SCRIPT_DIR/$YAML" 2>&1 || true

# Install our CMakeLists.txt (REQUIRES esp_adc) and ALWAYS touch it, even when
# the build tree already carries it. The source list is a CMake GLOB, and a
# glob is evaluated only at configure time: on a reused build tree (CI's
# actions/cache, the HIL runner's persistent workspace) a file newly added to
# the YAML `includes:` list is copied into src/ but never compiled, and the
# link fails with `undefined reference` — the same stale-graph trap
# docs/esp32-build-config.md describes for PlatformIO, seen live on PR #295
# (lamp_boot_count.c / lamp_heap_monitor.c). Touching the CMakeLists makes
# CMake reconfigure and re-glob on every build; the cost is one configure.
if [ -f "$BUILD_CMAKE" ]; then
    if ! grep -q "REQUIRES" "$BUILD_CMAKE"; then
        echo "[build] Patching CMakeLists.txt with REQUIRES esp_adc..."
    fi
    cp "$SRC_CMAKE" "$BUILD_CMAKE"
    touch "$BUILD_CMAKE"
    echo "[build] CMakeLists.txt refreshed — forcing a reconfigure so new src/ files are globbed"
fi

# Re-run to compile with the patched CMakeLists
esphome -s project_version "$VERSION" "${EXTRA_ARGS[@]}" compile "$SCRIPT_DIR/$YAML"
