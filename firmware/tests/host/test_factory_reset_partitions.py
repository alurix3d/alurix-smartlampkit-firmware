#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""BUG-184: Static verification that factory reset is consolidated and complete.

REQ §9.3: Factory reset must erase NVS, LittleFS, coredump, and otadata.
REQ §14: Factory reset is the credential protection mechanism.
"""
import os, sys, re

REPO = os.path.abspath(os.path.join(os.path.dirname(__file__), "../../.."))

def test_lamp_reset_header_exists():
    path = os.path.join(REPO, "firmware/shared/include/lamp_reset.h")
    assert os.path.exists(path), f"lamp_reset.h not found at {path}"
    content = open(path).read()
    assert "lamp_factory_reset" in content
    assert "lamp_factory_erase_all" in content

def test_lamp_reset_c_exists():
    path = os.path.join(REPO, "firmware/shared/src/lamp_reset.c")
    assert os.path.exists(path), f"lamp_reset.c not found at {path}"
    content = open(path).read()
    assert "lamp_factory_erase_storage()" in content, (
        "lamp_factory_erase_all() must run the shared storage erasure")

def test_storage_erasure_is_complete():
    """REQ §9.3: NVS, LittleFS, coredump and otadata."""
    path = os.path.join(REPO, "firmware/shared/src/lamp_reset_storage.c")
    assert os.path.exists(path), f"lamp_reset_storage.c not found at {path}"
    content = open(path).read()
    assert "nvs_flash_erase" in content
    assert "littlefs" in content
    assert "COREDUMP" in content
    assert "DATA_OTA" in content

def test_storage_erasure_links_without_the_effects_engine():
    """BUG-379: the setup portal calls it and does not link the effects
    engine (tens of KB it has no room for)."""
    content = open(os.path.join(REPO, "firmware/shared/src/lamp_reset_storage.c")).read()
    assert "effects_engine" not in content
    assert "led_strip" not in content

def test_setup_portal_button_hold_runs_the_shared_erasure():
    """BUG-379 / REQ §7: the 10 s hold is a factory reset in the portal too,
    with the same erasure as the runtime firmwares — never a private copy."""
    content = open(os.path.join(REPO, "firmware/setup-portal/src/main.c")).read()
    assert "portal_button_update(" in content, "the portal never polls the button"
    assert "LAMP_GPIO_BUTTON" in content
    assert "lamp_factory_erase_storage()" in content
    assert "nvs_flash_erase()" not in content.split("void app_main")[0], (
        "the portal must not carry its own erasure")

def test_no_custom_wifi_button_handler():
    path = os.path.join(REPO, "firmware/custom-wifi/src/button_handler.c")
    assert not os.path.exists(path), f"Duplicate button_handler.c still exists: {path}"

def test_shared_button_handler_uses_lamp_factory_reset():
    path = os.path.join(REPO, "firmware/shared/src/button_handler.c")
    content = open(path).read()
    assert "lamp_factory_reset" in content, "button_handler.c must call lamp_factory_reset()"
    assert "nvs_flash_erase" not in content, "button_handler.c must not have inline nvs_flash_erase()"

def test_api_handlers_uses_lamp_factory_reset():
    path = os.path.join(REPO, "firmware/custom-wifi/src/api_handlers.c")
    content = open(path).read()
    assert "lamp_factory_reset" in content, "api_handlers.c must call lamp_factory_reset()"

def test_esphome_erases_all_partitions():
    """EH-04 / REQ §9.3: ESPHome links shared lamp_reset_storage.c and calls
    lamp_factory_erase_storage_checked() rather than carrying a private inline erase."""
    path = os.path.join(REPO, "firmware/esphome/alurix-smart-lamp-kit.yaml")
    content = open(path).read()
    assert "../shared/src/lamp_reset_storage.c" in content
    assert "lamp_factory_erase_storage_checked()" in content
    assert "LAMP_GPIO_STATUS_LED" in content
    assert "(gpio_num_t)18" not in content

if __name__ == "__main__":
    tests = [v for k, v in globals().items() if k.startswith("test_")]
    failures = []
    for t in tests:
        try:
            t()
            print(f"  PASS  {t.__name__}")
        except AssertionError as e:
            print(f"  FAIL  {t.__name__}: {e}")
            failures.append(t.__name__)
    print()
    if failures:
        print(f"FAILED: {len(failures)}/{len(tests)} tests")
        sys.exit(1)
    print(f"All {len(tests)} tests passed.")
