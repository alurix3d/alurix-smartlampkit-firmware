#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""BUG-5: the setup portal must display the build version in its HTML UI.

Static cross-layer check, no hardware required: the footer element exists in
the HTML, the page's own JS fills it from the /api/status response, and the
portal firmware actually serves firmware_version in that response. Breaking
any link in that chain silently blanks the footer — the page hides it until
a version arrives, so nothing else would fail.

Run standalone:

    python3 firmware/tests/host/test_portal_version_footer.py
"""

import re
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
HTML = (REPO / "firmware/setup-portal/src/html/setup.html").read_text()
MAIN_C = (REPO / "firmware/setup-portal/src/main.c").read_text()


class PortalVersionFooterTests(unittest.TestCase):
    def test_footer_element_exists(self):
        """BUG-5: a fw-version element must be present in the portal HTML."""
        self.assertIn('id="fw-version"', HTML)

    def test_footer_is_outside_the_step_divs(self):
        """The footer must be visible on EVERY step of the flow, so it has to
        sit between the last step's close and the container's close."""
        footer = HTML.index('id="fw-version"')
        container_close = HTML.index("</div><!-- .container -->")
        last_step = max(m.start() for m in re.finditer(r'class="step[" ]', HTML))
        self.assertGreater(footer, last_step)
        self.assertLess(footer, container_close)

    def test_page_fills_footer_from_status_response(self):
        """The version comes from the /api/status fetch the page already
        makes — no extra request, and the JS must reference the same field
        the firmware serves."""
        self.assertIn("statusData.firmware_version", HTML)
        wiring = re.search(
            r"getElementById\('fw-version'\)", HTML)
        self.assertIsNotNone(wiring, "nothing writes into #fw-version")

    def test_firmware_serves_the_field_the_page_reads(self):
        """/api/status must carry firmware_version (FIRMWARE_VERSION is
        injected by set_version.py at build time)."""
        self.assertRegex(
            MAIN_C,
            r'"firmware_version",\s*FIRMWARE_VERSION',
            "portal main.c no longer serves firmware_version in /api/status")


if __name__ == "__main__":
    raise SystemExit(0 if unittest.main(exit=False).result.wasSuccessful()
                     else 1)
