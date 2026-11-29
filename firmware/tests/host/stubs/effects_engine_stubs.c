// SPDX-License-Identifier: GPL-3.0-only
/**
 * Effects Engine for host suites that link it as a separate object
 *
 * Once a copy of effects_engine.c's metadata and name tables ("must match
 * effects_engine.c"); now the real engine, compiled through
 * effects_engine_host.h, so test_effects_render and test_preset_json see the
 * shipped tables and state logic with nothing duplicated (SH-21).
 */

#include "effects_engine_host.h"
