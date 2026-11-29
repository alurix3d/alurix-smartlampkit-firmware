# SPDX-License-Identifier: GPL-3.0-only
"""Puts the web font into a page at build time, so the page source stays readable.

A page names the font with the token below inside a data: URL, for example
``src: url(data:font/woff2;base64,@MANROPE_WOFF2@)``. Both firmwares' embed_html.py
call inline_fonts() before minifying, and the string-review capture does the same, so
what a reviewer sees is what ships. The font is OFL-1.1 (OFL.txt beside it);
firmware/scripts/subset_manrope.py makes the subset from the site's file beside it.
"""
import base64
from pathlib import Path

HERE = Path(__file__).resolve().parent
FONTS = {"@MANROPE_WOFF2@": HERE / "manrope-subset.woff2"}


def inline_fonts(text):
    """Return text with every font token replaced by the font's base64 bytes."""
    for token, path in FONTS.items():
        if token in text:
            text = text.replace(token, base64.b64encode(path.read_bytes()).decode("ascii"))
    return text
