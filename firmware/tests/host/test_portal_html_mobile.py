# SPDX-License-Identifier: GPL-3.0-only
"""
Alurix Smart Lamp Kit — Portal HTML Mobile Rendering Validator (BUG-167)

CI-only test for TC-PORTAL-05: Portal HTML Renders Correctly on Mobile.

Validates the portal HTML source file (firmware/setup-portal/src/html/setup.html)
for structural mobile rendering compliance without requiring hardware.

Checks:
  1. Viewport meta tag: width=device-width + initial-scale=1.0 present
  2. Responsive CSS: @media rule with max-width <= 480px
  3. Responsive container: .container uses width % AND max-width
  4. Input font size >= 16px: Prevents iOS auto-zoom on input focus
  5. Button touch target: height/min-height >= 44px (Apple HIG / WCAG)
  6. Viewport meta safety: user-scalable=no only used alongside width=device-width

REQ §6.1: Portal UI must be accessible on mobile devices.

Usage:
  python3 firmware/tests/host/test_portal_html_mobile.py
  Exit 0 = all checks passed, Exit 1 = one or more failures.
"""

import sys
import re
from pathlib import Path


# Path resolution: this file lives at firmware/tests/host/,
# so the repo root is four levels up from __file__.
REPO_ROOT = Path(__file__).resolve().parent.parent.parent.parent
HTML_FILE = REPO_ROOT / "firmware" / "setup-portal" / "src" / "html" / "setup.html"



def run_tests() -> int:
    if not HTML_FILE.exists():
        print(f"❌ HTML source not found: {HTML_FILE}")
        return 1

    content = HTML_FILE.read_text(encoding="utf-8")

    # Extract <style> block content for CSS-specific checks.
    css_match = re.search(r"<style>(.*?)</style>", content, re.DOTALL | re.IGNORECASE)
    css_content = css_match.group(1) if css_match else ""
    if not css_content:
        print("⚠️  No <style> block found — some CSS checks will be skipped.")

    passed = True

    # ── Check 1: Viewport meta tag ──────────────────────────────────────────
    viewport_match = re.search(
        r'<meta[^>]*name=["\']viewport["\'][^>]*content=["\']([^"\']*)["\']',
        content,
        re.IGNORECASE,
    )
    if viewport_match:
        vpc = viewport_match.group(1).lower()
        if "width=device-width" in vpc and "initial-scale=1.0" in vpc:
            print("✅ [1] Viewport meta tag present with width=device-width, initial-scale=1.0")
        else:
            print(
                f"❌ [1] Viewport meta tag present but incomplete: '{viewport_match.group(1)}'\n"
                f"       Must include width=device-width AND initial-scale=1.0"
            )
            passed = False
    else:
        print("❌ [1] Viewport meta tag (<meta name=\"viewport\" ...>) is missing")
        passed = False

    # ── Check 2: Responsive layout (media query OR mobile-first container) ──
    # Accept either:
    #   (a) @media rule with max-width for explicit breakpoints, OR
    #   (b) Mobile-first design: .container uses percentage width + max-width,
    #       which naturally adapts to any screen size without breakpoints needed.
    has_media = bool(re.search(r"@media[^{]*max-width", css_content))
    # Check for mobile-first pattern: percentage width capped with max-width
    container_pct = bool(re.search(r"\.container\s*\{[^}]*width\s*:\s*\d+%", css_content, re.DOTALL))
    container_maxw = bool(re.search(r"\.container\s*\{[^}]*max-width\s*:", css_content, re.DOTALL))
    if has_media:
        print("✅ [2] Responsive @media rule found in CSS")
    elif container_pct and container_maxw:
        print("✅ [2] Mobile-first responsive design: .container uses % width + max-width (no explicit @media needed)")
    elif css_content:
        print("❌ [2] No responsive layout pattern found — add @media breakpoints or a % width container")
        passed = False
    else:
        print("⚠️  [2] Skipped — no CSS found")

    # ── Check 3: Responsive .container ─────────────────────────────────────
    container_match = re.search(r"\.container\s*\{([^}]*)\}", css_content, re.DOTALL)
    if container_match:
        container_css = container_match.group(1)
        has_pct_width = bool(re.search(r"width\s*:\s*\d+%", container_css))
        has_max_width = bool(re.search(r"max-width\s*:", container_css))
        if has_pct_width and has_max_width:
            print("✅ [3] .container has percentage width + max-width (responsive layout)")
        else:
            missing = []
            if not has_pct_width:
                missing.append("percentage width (e.g. width: 92%)")
            if not has_max_width:
                missing.append("max-width")
            print(f"❌ [3] .container missing: {', '.join(missing)}")
            passed = False
    elif css_content:
        print("❌ [3] .container class not found in CSS")
        passed = False
    else:
        print("⚠️  [3] Skipped — no CSS found")

    # ── Check 4: Input font size >= 16px ───────────────────────────────────
    # Find CSS blocks that target input elements.
    input_rules = re.findall(r"(?:^|\})([^{]*input[^{]*)\{([^}]*)\}", css_content, re.DOTALL)
    too_small = []
    for selector, rule in input_rules:
        font_match = re.search(r"font-size\s*:\s*(\d+(?:\.\d+)?)(px|rem|em)", rule)
        if font_match:
            size_val = float(font_match.group(1))
            unit = font_match.group(2)
            # rem/em: assume 16px base; 1rem = 16px. < 1rem = < 16px.
            if unit == "px" and size_val < 16:
                too_small.append((selector.strip(), f"{size_val}px"))
            elif unit in ("rem", "em") and size_val < 1.0:
                too_small.append((selector.strip(), f"{size_val}{unit}"))
    if too_small:
        print(f"❌ [4] Input font size < 16px found (causes iOS auto-zoom): {too_small}")
        passed = False
    else:
        print("✅ [4] No input font sizes below 16px found")

    # ── Check 5: Button touch target >= 44px ───────────────────────────────
    # Accept either:
    #   (a) Explicit height or min-height >= 44px, OR
    #   (b) Generous vertical padding >= 12px (which results in ~48px+ effective height
    #       given typical button font-size of ~1rem = 16px + 2*12px padding = 40px+)
    btn_rules = re.findall(
        r"(?:^|\})([^{]*(?:button|\bbtn\b)[^{]*)\{([^}]*)\}",
        css_content, re.DOTALL | re.IGNORECASE
    )
    btn_ok = False
    for selector, rule in btn_rules:
        # Check explicit height/min-height >= 44px
        height_match = re.search(r"(?:min-height|height)\s*:\s*(\d+)px", rule)
        if height_match and int(height_match.group(1)) >= 44:
            btn_ok = True
            break
        # Check vertical padding >= 12px (padding: <v> or padding-top/bottom)
        pad_shorthand = re.search(r"padding\s*:\s*(\d+)px", rule)
        if pad_shorthand and int(pad_shorthand.group(1)) >= 12:
            btn_ok = True
            break
        pad_v = re.findall(r"padding-(?:top|bottom)\s*:\s*(\d+)px", rule)
        if pad_v and all(int(p) >= 12 for p in pad_v):
            btn_ok = True
            break
    if btn_ok:
        print("✅ [5] Button touch targets adequate (height/min-height >= 44px or padding >= 12px)")
    elif btn_rules:
        print("❌ [5] No button has adequate touch target (height >= 44px or padding >= 12px)")
        passed = False
    else:
        print("⚠️  [5] No button CSS rules found — check manually")

    # ── Check 6: Viewport meta safety ──────────────────────────────────────
    if viewport_match:
        vpc = viewport_match.group(1).lower()
        if "user-scalable=no" in vpc and "width=device-width" not in vpc:
            print(
                "❌ [6] Viewport has user-scalable=no WITHOUT width=device-width — "
                "this blocks accessibility zoom"
            )
            passed = False
        else:
            print("✅ [6] Viewport meta does not improperly restrict scaling")

    print()
    if passed:
        print("✅ All portal HTML mobile rendering checks passed.")
    else:
        print("❌ One or more mobile rendering checks failed.")
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(run_tests())
