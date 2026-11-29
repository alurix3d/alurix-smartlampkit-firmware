#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""BUG-234: the portal's AP-vs-STA context must come from the firmware, not
from the hostname the browser happened to use.

The DNS hijack that powers the captive portal means the OS captive-portal
assistant opens the page under a foreign hostname (captive.apple.com,
connectivitycheck.gstatic.com, ...). A context check of the form
`window.location.hostname === '192.168.4.1'` therefore fails on the most
common real-user path, and the goodbye screen's Lamp IP block silently never
renders. The firmware knows which interface served the request; /api/status
reports it as `is_ap`, and the page derives its context from that. The
hostname test may survive only as the initial fallback for the case where
/api/status never answers.

Static cross-layer check, no hardware required — companion device test:
test_acceptance_portal.py::test_status_is_ap_under_foreign_hostname.

Run standalone:

    python3 firmware/tests/host/test_portal_ap_context.py
"""

import re
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
HTML = (REPO / "firmware/setup-portal/src/html/setup.html").read_text()
MAIN_C = (REPO / "firmware/setup-portal/src/main.c").read_text()


class PortalApContextTests(unittest.TestCase):
    def test_status_serves_is_ap(self):
        """BUG-234: /api/status must carry an is_ap field."""
        self.assertIn('"is_ap"', MAIN_C,
                      "portal main.c does not serve is_ap in /api/status")

    def test_is_ap_is_derived_per_request_from_the_socket(self):
        """The same httpd serves both netifs, so is_ap must be resolved from
        the request's own socket, not from boot-time state or the Host
        header (which is exactly what BUG-234 proved unreliable)."""
        handler = MAIN_C[MAIN_C.index("status_get_handler"):]
        handler = handler[:handler.index("\n}")]
        self.assertIn("req_arrived_on_ap(req)", handler,
                      "is_ap is not derived from the request")
        # BUG-377: the lookup moved into a helper shared with GET /.
        helper = MAIN_C[MAIN_C.index("static bool req_arrived_on_ap"):]
        helper = helper[:helper.index("\n}")]
        self.assertIn("httpd_req_to_sockfd", helper,
                      "is_ap is not derived from the request socket")
        self.assertIn("getsockname", helper,
                      "is_ap is not derived from the socket's local address")

    def test_page_derives_context_from_status_response(self):
        """The page must overwrite isApContext from the is_ap field of a
        parsed /api/status response."""
        self.assertRegex(
            HTML,
            r"isApContext\s*=\s*\(?\s*\w+\.is_ap\s*===?\s*1",
            "setup.html never assigns isApContext from a status response")

    def test_hostname_check_survives_only_as_fallback_initializer(self):
        """The bare hostname equality may only seed the variable (fallback
        for a dead /api/status); nothing else may branch on it."""
        occurrences = re.findall(
            r"window\.location\.hostname\s*===?\s*'192\.168\.4\.1'", HTML)
        self.assertLessEqual(
            len(occurrences), 1,
            "hostname === '192.168.4.1' is used beyond the fallback initializer")
        if occurrences:
            self.assertRegex(
                HTML,
                r"var\s+isApContext\s*=\s*\(window\.location\.hostname",
                "the surviving hostname check is not the isApContext initializer")


if __name__ == "__main__":
    raise SystemExit(0 if unittest.main(exit=False).result.wasSuccessful()
                     else 1)
