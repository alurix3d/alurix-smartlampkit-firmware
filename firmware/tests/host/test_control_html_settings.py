#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""
Alurix Smart Lamp Kit — Web UI Settings & HTML Compliance Test
REQ §6.2, §6.3: Validates control.html structure, mobile viewport compliance,
touch target heights, thermal subtitle text, dropdown language, and total
absence of OTA references/buttons.
"""

import os
import re
import sys
import unittest
from html.parser import HTMLParser

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "../.."))
HTML_PATH = os.path.join(REPO_ROOT, "custom-wifi/src/html/control.html")

# Tags that never carry a closing tag, so the ancestry stack must not push them.
VOID_TAGS = {"area", "base", "br", "col", "embed", "hr", "img", "input",
             "link", "meta", "param", "source", "track", "wbr"}


class _AncestryParser(HTMLParser):
    """Records, for every element carrying an id, the ids of its ancestors."""

    def __init__(self):
        super().__init__(convert_charrefs=True)
        self._stack = []
        self.ancestors = {}   # id -> [ancestor ids, outermost first]

    def handle_starttag(self, tag, attrs):
        attrs = dict(attrs)
        el_id = attrs.get("id")
        if el_id:
            self.ancestors[el_id] = [i for i in self._stack if i is not None]
        if tag not in VOID_TAGS:
            self._stack.append(el_id)

    def handle_startendtag(self, tag, attrs):
        attrs = dict(attrs)
        if attrs.get("id"):
            self.ancestors[attrs["id"]] = [i for i in self._stack if i is not None]

    def handle_endtag(self, tag):
        if tag not in VOID_TAGS and self._stack:
            self._stack.pop()


class TestControlHtmlSettings(unittest.TestCase):

    @classmethod
    def setUpClass(cls):
        cls.assertTrue(os.path.exists(HTML_PATH), f"HTML file missing at {HTML_PATH}")
        with open(HTML_PATH, "r", encoding="utf-8") as f:
            cls.html = f.read()
        parser = _AncestryParser()
        parser.feed(cls.html)
        cls.ancestors = parser.ancestors

    def test_viewport_meta_tag(self):
        """REQ §6.2: Mobile viewport meta compliance."""
        self.assertIn("viewport", self.html)
        self.assertIn("width=device-width", self.html)
        self.assertIn("initial-scale=1.0", self.html)

    def test_required_element_ids(self):
        """REQ §6.2: Ensure all key component IDs exist in control.html."""
        required_ids = [
            "tabCtrlBtn", "tabSettingsBtn", "tabCtrlPane", "tabSettingsPane",
            "cardDevice", "cardWifi", "cardThermal", "cardSystem",
            "powerBtn", "powerState", "powerSub",
            "deviceNameInput", "powerOnSelect", "deviceSaveNote",
            "wifiSsidDisplay", "ipModeDhcp", "ipModeStatic", "staticIpContainer",
            "staticIpInput", "netmaskInput", "gatewayInput", "dnsInput", "saveWifiBtn",
            "tempReadoutVal", "tempStatusBadge", "tempCapVal", "tempThrottleBanner",
            "thermModeProfile", "thermModeCustom", "enclosureSelect", "custThreshInput", "saveThermalBtn",
            "rebootBtn", "resetBtn", "rebootModal", "resetModal",
            "rebootConfirmBtn", "rebootCancelBtn", "resetConfirmBtn", "resetCancelBtn",
            "diagAccordion", "diagFwVer", "diagBuildTime", "diagIdfVer", "diagMac", "diagIp",
            "diagHeap", "diagMinHeap", "diagFlash", "diagBootMetrics",
            "eventLogBox", "refreshLogsBtn", "downloadLogsBtn"
        ]
        for elem_id in required_ids:
            self.assertIn(f"id=\"{elem_id}\"", self.html, f"Missing element ID: #{elem_id}")

    def test_touch_target_heights(self):
        """REQ §6.2: Verify touch target height rules in CSS (>=44px)."""
        self.assertIn("min-height: 44px", self.html)

    def test_thermal_subtitle_text(self):
        """REQ §6.3: Thermal protection card exact subtitle text match."""
        expected_subtitle = "Automatic LED dimming will occur if device exceeds the maximum temperature for the selected enclosure material."
        self.assertIn(expected_subtitle, self.html)

    def test_enclosure_profile_dropdown_language(self):
        """REQ §6.3: Enclosure dropdown option labels match setup portal."""
        self.assertIn(">PLA<", self.html)
        self.assertIn(">High-Temp Material (PETG, ABS, ASA, etc.)<", self.html)
        self.assertIn("value=\"pla\"", self.html)
        self.assertIn("value=\"high-temp\"", self.html)

    def test_custom_threshold_stops_where_the_firmware_does(self):
        """BUG-471 (D10): the input's max is the temperature the firmware
        applies at most, and the page reads and saves through one clamp, since
        a number input's max does not stop a typed value on its own."""
        header = os.path.join(REPO_ROOT, "shared/include/thermal_manager.h")
        with open(header) as f:
            applied_max = re.search(
                r"#define THERMAL_CUSTOM_MAX_TEMP\s+(\d+)\.0f", f.read()).group(1)
        tag = re.search(r'<input[^>]*id="custThreshInput"[^>]*>', self.html).group(0)
        self.assertIn(f'max="{applied_max}"', tag)
        self.assertRegex(self.html, rf"Math\.min\({applied_max},")
        self.assertIn("clampCustThresh(c.custom_thresh)", self.html)
        save = self._fn("saveThermalConfig")
        self.assertIn("const thresh = clampCustThresh(threshInput.value);", save)
        self.assertIn("custom_thresh: thresh", save)
        self.assertIn('clampCustThresh(threshInput.value)', self.html)

    def test_thermal_mode_radios(self):
        """REQ §6.3: Mutually exclusive thermal mode controls."""
        self.assertIn("Preset Enclosure Profile", self.html)
        self.assertIn("Custom Temperature Threshold", self.html)

    # ------------------------------------------------------------------
    # OTA update client (BUG-11 / BUG-31 — ota-architecture §3.2, D6)
    #
    # Supersedes the old BUG-29 "absence of OTA references" test: Phase 4
    # deliberately adds the update UI that BUG-29's scope once excluded.
    # ------------------------------------------------------------------

    def test_update_card_elements_present(self):
        """BUG-31: Settings carries the Firmware Update card and its controls."""
        for elem_id in ("cardUpdate", "updCurrentVer", "updLastCheck",
                        "updAvailableBox", "updNewVer", "updSummary",
                        "updInstallBtn", "updCheckBtn",
                        "updProgressBox", "updProgressBar", "updStatusText",
                        "updError"):
            self.assertIn(f'id="{elem_id}"', self.html, f"Missing update element #{elem_id}")
        self.assertIn("tabSettingsPane", self.ancestors.get("cardUpdate", []),
                      "#cardUpdate belongs in the Settings pane")

    def test_update_banner_outside_panes(self):
        """D6.2: the update banner must survive tab switches — outside both panes."""
        for elem_id in ("updateBanner", "updateBannerVer", "updateBannerDismiss"):
            self.assertIn(f'id="{elem_id}"', self.html, f"Missing banner element #{elem_id}")
        for pane in ("tabCtrlPane", "tabSettingsPane"):
            self.assertNotIn(pane, self.ancestors["updateBanner"],
                             f"#updateBanner is trapped inside #{pane}")

    def test_control_page_carries_no_ota_disclaimer(self):
        """BUG-442 D14: this legal text belongs on the flash sites, not in the
        product."""
        self.assertNotIn("ota-disclaimer", self.html)
        self.assertNotIn("own risk", self.html)

    def test_update_check_fires_on_page_load(self):
        """D6.1: opening the web UI triggers a (firmware-capped) update check."""
        init = re.search(r'document\.addEventListener\("DOMContentLoaded".*?\n\}\);',
                         self.html, re.DOTALL)
        self.assertIsNotNone(init, "DOMContentLoaded init block not found")
        self.assertIn("checkForUpdates(false)", init.group(0),
                      "Page load must fire the non-forced update check")
        # The manual button bypasses the cap (force=true).
        self.assertIn("checkForUpdates(true)", self.html)
        self.assertIn('apiPost("update/check"', self.html)

    def test_update_dismissal_is_wired(self):
        """D6.2: dismissing posts the dismissed version to the firmware."""
        self.assertIn('apiPost("update/dismiss"', self.html)
        self.assertIn("function dismissUpdate(", self.html)

    def test_install_failure_shows_plain_error(self):
        """D6.5: a failed install shows an error and restores the controls —
        the running firmware is untouched."""
        self.assertIn("Update failed:", self.html)
        install = re.search(r"updInstallPollTimer = setInterval\((.*?)\n  \}, 1000\);",
                            self.html, re.DOTALL)
        self.assertIsNotNone(install, "install status poll not found")
        body = install.group(1)
        self.assertIn('inst.state === "error"', body)
        # errBox is the #updError element captured in installUpdate()'s closure.
        self.assertIn("errBox", body)
        self.assertIn('getElementById("updError")', self.html)

    # ------------------------------------------------------------------
    # BUG-358 batch: the 2026-09-14 beta-tester OTA report
    # ------------------------------------------------------------------

    def _fn(self, name):
        """Body of a top-level function declared as `[async ]function name(`."""
        m = re.search(r"(?:async )?function " + re.escape(name) + r"\(.*?\n\}\n", self.html, re.DOTALL)
        self.assertIsNotNone(m, f"function {name}() not found")
        return m.group(0)

    def test_api_helper_rejects_on_http_error_with_device_reason(self):
        """BUG-345: api() checks r.ok and rejects with the device's {"error"};
        before, a 400 on dismiss toasted success and a 500 on save said
        'saved'."""
        body = self._fn("api")
        self.assertIn("r.ok", body)
        self.assertIn("throw new Error", body)
        self.assertIn("j.error", body)
        # The callers that used to swallow the reason now show it. The Lamp card
        # saves itself and says only that it couldn't, on the card.
        for fn in ("saveWifiConfig", "saveThermalConfig", "dismissUpdate"):
            self.assertIn("e.message", self._fn(fn), f"{fn} must surface e.message")
        self.assertIn("e.message", self._fn("checkForUpdates"))

    def test_reboot_class_actions_disabled_while_installing(self):
        """BUG-347: Reboot Lamp, Factory Reset and Update Wi-Fi are disabled
        while a download runs (the firmware also refuses them with 409), and
        the card offers Cancel Update instead."""
        lock = self._fn("setSystemActionsLocked")
        for btn in ("rebootBtn", "resetBtn", "updateWifiBtn"):
            self.assertIn(f'"{btn}"', lock)
        self.assertIn("setSystemActionsLocked(true)", self._fn("showInstallProgressUI"))
        self.assertIn("setSystemActionsLocked(false)", self._fn("hideInstallProgressUI"))
        self.assertIn('id="updCancelBtn"', self.html)
        self.assertIn("cardUpdate", self.ancestors.get("updCancelBtn", []),
                      "Cancel Update belongs in the update card")
        self.assertIn('apiPost("update/cancel"', self._fn("cancelUpdate"))
        # A refused reboot reaches the user instead of toasting "Rebooting".
        self.assertIn("e.message", self._fn("confirmReboot"))
        self.assertIn("e.message", self._fn("confirmReset"))
        self.assertIn(".btn:disabled", self.html)

    def test_dim_is_announced_before_the_click(self):
        """BUG-347: the expectation line sits under the Install button, in the
        available box, before anything starts; the progress box repeats the
        dim once it is running."""
        self.assertIn('id="updExpectation"', self.html)
        self.assertIn("updAvailableBox", self.ancestors.get("updExpectation", []),
                      "the expectation line must be visible before the click")
        exp = re.search(r'id="updExpectation"[^>]*>(.*?)</div>', self.html, re.DOTALL).group(1)
        self.assertIn("The lamp will dim while the update is applied.", exp)
        self.assertIn("Keep it powered", exp)
        self.assertIn("updProgressBox", self.ancestors.get("updProgressDetail", []))
        progress = self.html[self.html.index('id="updProgressBox"'):self.html.index('id="updProgressBox"') + 1400]
        self.assertIn("The lamp will dim while the update is applied.", progress)

    def test_progress_card_does_not_look_frozen(self):
        """BUG-347: a sweeping bar while connecting, and a locally ticking
        elapsed counter between (possibly late) status polls."""
        self.assertIn(".progress-fill.indeterminate", self.html)
        self.assertIn("@keyframes sweep", self.html)
        self.assertIn('id="updElapsed"', self.html)
        self.assertIn("setInterval(tickElapsed, 1000)", self._fn("showInstallProgressUI"))
        self.assertIn('"indeterminate"', self._fn("renderInstallProgress"))

    def test_in_progress_install_renders_on_every_status_refresh(self):
        """BUG-354: renderUpdateStatus() reads install.state / reboot_pending
        and shows the live card with the shared poll loop — a reload, a
        second tab or a second phone never sees an enabled Install button
        over a running download."""
        render = self._fn("renderUpdateStatus")
        self.assertIn("installActive(st)", render)
        self.assertIn("showInstallProgressUI()", render)
        self.assertIn("startInstallPoll()", render)
        active = self._fn("installActive")
        for state in ("connecting", "downloading", "verifying", "complete"):
            self.assertIn(f'"{state}"', self.html)
        self.assertIn("reboot_pending", active)
        # The poll loop is shared, not private to the click.
        self.assertIn("function startInstallPoll(", self.html)
        self.assertIn("startInstallPoll()", self._fn("installUpdate"))
        self.assertNotIn("Starting download…", self.html)

    def test_install_retries_the_forced_check_and_words_failure_as_an_action(self):
        """BUG-355: one transient re-check failure must not block the install
        — up to three forced checks with backoff, 'Verifying update…'
        throughout, then an actionable message with the reason under it."""
        inst = self._fn("installUpdate")
        self.assertIn("attempt < 3", inst)
        self.assertIn("Verifying update…", inst)
        self.assertIn("Couldn't reach the update server. Check the lamp's internet "
                      "connection and try again.", inst)
        self.assertIn("lastErr", inst)
        self.assertNotIn("Couldn't re-verify the update", self.html)

    def test_stalled_download_says_so_and_give_up_offers_try_again(self):
        """BUG-356: after the 2nd retry the heading changes and names the
        cause; the engine's 3-minute give-up reads as a plain failure and
        the button becomes Try Again."""
        render = self._fn("renderInstallProgress")
        self.assertIn("Connection problem, still trying (attempt", render)
        self.assertIn("retry_cause", render)
        self.assertIn('"stalled"', render)
        err = self._fn("installErrorText")
        self.assertIn("No progress for", err)
        self.assertIn("couldn't reach the update server", err)
        self.assertIn("The lamp keeps running its current firmware.", err)
        poll = self._fn("startInstallPoll")
        self.assertIn('"Try Again"', poll)
        self.assertIn("installErrorText(inst)", poll)

    # ------------------------------------------------------------------
    # Regression tests for the Settings-screen punch list
    # ------------------------------------------------------------------

    def test_settings_pane_is_not_nested_inside_control_pane(self):
        """REQ §6.3: The Settings tab pane must be a sibling of the Control pane.

        Regression: a missing </div> after the Effect card left #tabSettingsPane inside
        #tabCtrlPane. Switching tabs then set display:block on a pane whose ancestor was
        display:none, so the entire Settings screen rendered blank with zero layout height.
        """
        self.assertIn("tabSettingsPane", self.ancestors, "#tabSettingsPane not found")
        self.assertNotIn(
            "tabCtrlPane", self.ancestors["tabSettingsPane"],
            "#tabSettingsPane is nested inside #tabCtrlPane — the Settings tab will render blank",
        )

    def test_cards_are_direct_children_of_their_panes(self):
        """REQ §6.2/§6.3: Cards must not nest inside one another.

        The same missing </div> also made the Presets card a child of the Effect card.
        """
        for card in ("briCard", "colorCard", "fxCard", "ctrlThermalCard"):
            self.assertIn(card, self.ancestors, f"#{card} not found")
            self.assertIn("tabCtrlPane", self.ancestors[card],
                          f"#{card} is not inside the Control pane")
        for card in ("cardDevice", "cardWifi", "cardThermal", "cardUpdate", "cardSystem"):
            self.assertIn("tabSettingsPane", self.ancestors[card],
                          f"#{card} is not inside the Settings pane")
        # No card may contain another card.
        cards = ["briCard", "colorCard", "fxCard", "ctrlThermalCard",
                 "cardDevice", "cardWifi", "cardThermal", "cardUpdate", "cardSystem"]
        for card in cards:
            nested = [a for a in self.ancestors[card] if a in cards]
            self.assertEqual(nested, [], f"#{card} is nested inside card(s) {nested}")

    def test_toast_is_outside_both_tab_panes(self):
        """Toast and modals must not live inside a pane, or they vanish with it.

        The Wi-Fi modal additionally must be outside #tabSettingsPane so its
        inputs don't trip the settings dirty-tracking delegation.
        """
        for elem in ("toast", "rebootModal", "resetModal", "wifiModal"):
            self.assertIn(elem, self.ancestors, f"#{elem} not found")
            for pane in ("tabCtrlPane", "tabSettingsPane"):
                self.assertNotIn(pane, self.ancestors[elem],
                                 f"#{elem} is trapped inside #{pane}")

    def test_presets_have_no_ui_surface(self):
        """2026-08 punch list: presets are API/ZCL-only — no Web UI card."""
        for stale_id in ("presetCard", "presetsList", "presetNameInput",
                         "presetSlotSelect", "savePresetBtn"):
            self.assertNotIn(f'id="{stale_id}"', self.html,
                             f"Presets UI resurfaced: #{stale_id}")
        for stale_fn in ("loadPresets", "saveCurrentPreset", "activatePreset"):
            self.assertNotIn(f"function {stale_fn}(", self.html,
                             f"Presets UI code resurfaced: {stale_fn}()")

    def test_tab_is_remembered_across_reload(self):
        """2026-08 punch list: reloading on Settings must not bounce to Lamp."""
        self.assertIn("location.hash", self.html,
                      "showTab()/init must persist and restore the active tab")
        self.assertIn("#settings", self.html)

    def test_unsaved_settings_warn_before_unload(self):
        """2026-08 punch list: a pending settings edit must trigger the standard
        browser leave-page warning. Unsaved is worked out from the fields against
        what the lamp last confirmed (behavior: control_settings.test.mjs)."""
        guard = self._fn("bindDirtyTracking")
        self.assertIn('"beforeunload"', guard)
        self.assertIn("if (unsavedSettings())", guard)
        unsaved = self._fn("unsavedSettings")
        for check in ("deviceUnsaved()", "wifiUnsaved()", "thermalUnsaved()"):
            self.assertIn(check, unsaved)

    def test_tab_label_is_lamp(self):
        """2026-08 punch list: the first tab is labelled Lamp, not Control."""
        btn = re.search(r'<button[^>]*id="tabCtrlBtn"[^>]*>(.*?)</button>', self.html)
        self.assertIsNotNone(btn, "#tabCtrlBtn not found")
        self.assertEqual(btn.group(1).strip(), "Lamp")

    def test_footer_has_no_version_or_heap(self):
        """2026-08 punch list: version and free-heap left the persistent footer;
        both remain available under Diagnostics & System Info."""
        for stale_id in ("infoVersion", "infoHeap"):
            self.assertNotIn(f'id="{stale_id}"', self.html,
                             f"Footer readout resurfaced: #{stale_id}")
        self.assertIn('id="diagFwVer"', self.html)
        self.assertIn('id="diagHeap"', self.html)

    def test_wifi_update_flow_present(self):
        """BUG-194: Settings offers a Wi-Fi update flow over scan + connect."""
        self.assertIn('id="updateWifiBtn"', self.html)
        self.assertIn("cardWifi", self.ancestors.get("updateWifiBtn", []),
                      "#updateWifiBtn belongs in the Wi-Fi card")
        for elem_id in ("wifiStepScan", "wifiStepPass", "wifiStepConfirm", "wifiStepDone",
                        "wifiPassInput", "wifiConnectBtn"):
            self.assertIn(f'id="{elem_id}"', self.html, f"Missing Wi-Fi flow element #{elem_id}")
        self.assertIn('api("wifi/scan")', self.html)
        self.assertIn('apiPost("wifi/connect"', self.html)
        # The confirm step must be honest about the failure fallback.
        confirm = re.search(r'<div id="wifiStepConfirm".*?</div>\s*</div>', self.html, re.DOTALL)
        self.assertIsNotNone(confirm, "#wifiStepConfirm not found")
        self.assertIn("reboot", confirm.group(0).lower())

    def test_power_button_icon_is_visible(self):
        """2026-08 punch list: the power glyph must be a real IEC power symbol.

        Regression: the original path ended in `a7.5 7.5 0 1 1 0 0` — a
        zero-length arc that renders nothing, leaving just a bare line.
        """
        btn = re.search(r'<button[^>]*id="powerBtn".*?</button>', self.html, re.DOTALL)
        self.assertIsNotNone(btn, "#powerBtn not found")
        # No degenerate arcs (arc command whose endpoint offset is 0 0).
        self.assertNotRegex(btn.group(0), r"[aA][\d. ]+ 0 [01] [01] 0 0[\"' ]",
                            "power icon contains a zero-length arc that renders nothing")
        # Expect two strokes: the broken-circle arc and the vertical stem.
        self.assertEqual(len(re.findall(r"<path", btn.group(0))), 2,
                         "power icon should be arc + stem")

    def test_radio_option_css_beats_form_group_label(self):
        """Radio rows must keep flex alignment.

        Regression: `.form-group label { display: block }` (specificity 0,1,1) silently
        overrode `.radio-option { display: flex }` (0,1,0), so align-items and gap stopped
        applying and the radio sat above its label.
        """
        self.assertIn(".form-group label.radio-option", self.html,
                      "Radio option CSS must match `.form-group label` specificity")

    def test_thermal_mode_containers_are_toggled(self):
        """REQ §4.3: Preset-profile and custom-threshold controls are mutually exclusive."""
        for elem_id in ("enclosureContainer", "custThreshContainer"):
            self.assertIn(f'id="{elem_id}"', self.html, f"Missing #{elem_id}")
        toggle = re.search(r"function toggleThermMode\(\)\s*\{(.*?)\n\}", self.html, re.DOTALL)
        self.assertIsNotNone(toggle, "toggleThermMode() not found")
        body = toggle.group(1)
        for elem_id in ("enclosureContainer", "custThreshContainer"):
            self.assertIn(elem_id, body,
                          f"toggleThermMode() must show/hide #{elem_id}, not just disable a field")
        self.assertIn("style.display", body,
                      "toggleThermMode() must toggle visibility — disabling alone is too weak a cue")

    def test_control_tab_has_thermal_readout(self):
        """REQ §6.2: The Control interface shows current temperature and thermal status."""
        for elem_id in ("ctrlTempVal", "ctrlTempBadge", "ctrlTempCap"):
            self.assertIn(f'id="{elem_id}"', self.html, f"Missing Control-tab thermal element #{elem_id}")
        # Both readouts must be driven by the same shared render path, so neither goes stale.
        self.assertIn("function renderThermal(", self.html)
        render = re.search(r"function renderThermal\(t\)\s*\{(.*?)\n\}\n", self.html, re.DOTALL)
        self.assertIsNotNone(render, "renderThermal() not found")
        for elem_id in ("tempReadoutVal", "ctrlTempVal"):
            self.assertIn(elem_id, render.group(1),
                          f"renderThermal() must update #{elem_id}")

    def test_thermal_readout_refreshes_without_reload(self):
        """REQ §6.2: Temperature must stay current with no user-initiated page refresh."""
        self.assertRegex(self.html, r"setInterval\(\s*loadInfo\s*,\s*\d+\s*\)",
                         "loadInfo() must be polled on an interval")
        self.assertIn("renderThermal(d.thermal)", self.html,
                      "The polled loadInfo() must feed the thermal renderer")

    def test_diagnostics_reports_uptime(self):
        """REQ §6.3: Device info includes uptime alongside MAC, IP, heap and flash."""
        self.assertIn('id="diagUptime"', self.html)
        self.assertIn("fmtUptime(", self.html)

    def test_power_button_has_accessible_name(self):
        """The power toggle must expose a name and pressed state to assistive tech."""
        btn = re.search(r'<button[^>]*id="powerBtn".*?</button>', self.html, re.DOTALL)
        self.assertIsNotNone(btn, "#powerBtn not found")
        self.assertIn("aria-label", btn.group(0))
        self.assertIn("aria-pressed", btn.group(0))

    def test_radio_inputs_have_accessible_names(self):
        """Radio inputs must not be announced by their bare value."""
        for elem_id, label in (("ipModeDhcp", "DHCP (Automatic)"),
                               ("ipModeStatic", "Static IP"),
                               ("thermModeProfile", "Preset Enclosure Profile (recommended)"),
                               ("thermModeCustom", "Custom Temperature Threshold")):
            tag = re.search(rf'<input[^>]*id="{elem_id}"[^>]*>', self.html)
            self.assertIsNotNone(tag, f"#{elem_id} not found")
            self.assertIn(f'aria-label="{label}"', tag.group(0),
                          f"#{elem_id} needs an explicit aria-label")

    def test_device_name_is_reflected_in_ui(self):
        """The user's device name must replace the hardcoded brand name where the lamp is named."""
        self.assertIn('id="deviceNameDisplay"', self.html)
        self.assertIn("function applyDeviceName(", self.html)
        apply_name = self._fn("applyDeviceName")
        # Modals must reference the device, not a hardcoded product name.
        for modal_id, text_id in (("rebootModal", "rebootModalText"), ("resetModal", "resetModalText")):
            modal = re.search(rf'<div class="modal-backdrop" id="{modal_id}">(.*?)\n</div>',
                              self.html, re.DOTALL)
            self.assertIsNotNone(modal, f"#{modal_id} not found")
            self.assertIn(f'id="{text_id}"', modal.group(1),
                          f"#{modal_id} copy must use the configured device name")
            self.assertRegex(apply_name, rf'getElementById\("{text_id}"\)\.textContent = msg\("[^"]*\{{name\}}',
                             f"#{modal_id} copy must use the configured device name")

    def test_save_handlers_report_failure(self):
        """A failed save must tell the user rather than fail silently."""
        for fn in ("saveWifiConfig", "saveThermalConfig"):
            body = re.search(rf"async function {fn}\(\)\s*\{{(.*?)\n\}}", self.html, re.DOTALL)
            self.assertIsNotNone(body, f"{fn}() not found")
            self.assertIn("catch", body.group(1), f"{fn}() must handle a failed request")
            self.assertRegex(body.group(1), r"toast\(\s*msg\(\s*[\"']Couldn't",
                             f"{fn}() must surface a failure toast")
        device = self._fn("saveDeviceConfig")
        self.assertIn("catch", device)
        self.assertIn('showDeviceNote("Couldn\'t save. Try again", true)', device,
                      "the Lamp card says on the card that it couldn't save")

    def test_download_logs_saves_a_support_bundle(self):
        """BUG-357: Download Logs saves a file instead of opening the raw
        /api/log in a new tab. The bundle carries the device summary and the
        update status ahead of the log, and is named alurix-<mac>-<stamp>.log."""
        self.assertIn('onclick="downloadLogs()"', self.html)
        body = self._fn("downloadLogs")
        self.assertNotIn("window.open", body)
        for ep in ("/api/info", "/api/update/status", "/api/log"):
            self.assertIn(f'"{ep}"', body, f"downloadLogs() must fetch {ep}")
        self.assertIn("new Blob(", body)
        self.assertIn("URL.createObjectURL", body)
        self.assertIn("URL.revokeObjectURL", body)
        self.assertRegex(body, r'\.download\s*=\s*"alurix-".*\.log"',
                         "the saved file must be named alurix-<...>.log")
        self.assertIn("=== UPDATE STATUS ===", body)
        self.assertIn("=== EVENT LOG ===", body)
        self.assertRegex(body, r"toast\(\s*msg\(\s*[\"']Couldn't",
                         "a failed download must surface a toast")

    def test_color_mode_hint_is_not_hardcoded(self):
        """The colour pane must not assert the white channel is off without checking."""
        self.assertIn('id="colorModeHint"', self.html)
        self.assertIn("white channel at", self.html,
                      "Colour hint must reflect a lit white channel")

    def test_wifi_connect_distinguishes_http_refusal_from_socket_drop(self):
        """CW-16: wifiConnect() must surface HTTP 4xx/5xx refusals (e.g. 409 during OTA)
        instead of unconditionally transitioning to the reboot goodbye screen."""
        api_fn = self._fn("api")
        self.assertIn("err.httpStatus = r.status", api_fn)
        wifi_fn = self._fn("wifiConnect")
        self.assertIn("e.httpStatus", wifi_fn)
        self.assertIn("Couldn't update Wi-Fi:", wifi_fn)
        confirm = re.search(r'<div id="wifiStepConfirm".*?</div>\s*</div>', self.html, re.DOTALL)
        self.assertIsNotNone(confirm)
        self.assertIn("a minute or two", confirm.group(0))

    def test_setup_html_has_no_unwired_error_banner(self):
        """CW-16: setup.html must not contain a dead #error-banner DOM stub."""
        setup_path = os.path.join(REPO_ROOT, "custom-wifi/src/html/setup.html")
        with open(setup_path, "r", encoding="utf-8") as f:
            setup_html = f.read()
        self.assertNotIn('id="error-banner"', setup_html)

    def test_empty_device_name_is_not_sent(self):
        """CW-17: the lamp ignores an empty device_name (CW-13g), so the page
        must refuse to save one rather than show a name the lamp does not have.
        It must not reload the whole config either: that would overwrite
        unsaved edits in the other Settings cards."""
        body_fn = self._fn("deviceSaveBody")
        self.assertIn("if (!name ||", body_fn, "an empty name gives no body to send")
        save_dev = self._fn("saveDeviceConfig")
        guard = save_dev.index("if (!body) return;")
        self.assertLess(guard, save_dev.index('apiPost("config"'),
                        "the empty-name guard must run before the POST")
        self.assertNotIn("loadConfig()", save_dev)

    def test_poll_pauses_while_hidden_or_dragging_and_effects_disable_color_card(self):
        """CW-17: background tabs and active slider drags must not clobber UI state,
        and palette-driven effects (color_user_settable === false) dim the Color card."""
        poll_fn = self._fn("pollState")
        self.assertIn("document.hidden", poll_fn)
        self.assertIn("sliderDragging", poll_fn)
        info_fn = self._fn("loadInfo")
        self.assertIn("document.hidden", info_fn)
        meta_fn = self._fn("updateEffectMetaUI")
        self.assertIn("color_user_settable === false", meta_fn)
        self.assertIn("colorCard", meta_fn)

    def test_only_static_ip_and_custom_threshold_wait_for_save(self):
        """Each Save button sits inside the container its mode shows, so it is
        only on screen for a static IP address or a custom threshold."""
        for btn, container in (("saveWifiBtn", "staticIpContainer"),
                               ("saveThermalBtn", "custThreshContainer")):
            self.assertIn(container, self.ancestors.get(btn, []),
                          f"#{btn} must live inside #{container}")
        for btn, label in (("saveWifiBtn", "Save Static IP Settings"),
                           ("saveThermalBtn", "Save Custom Threshold")):
            tag = re.search(rf'<button[^>]*id="{btn}"[^>]*>(.*?)</button>', self.html)
            self.assertEqual(tag.group(1), label)

if __name__ == "__main__":
    unittest.main()
