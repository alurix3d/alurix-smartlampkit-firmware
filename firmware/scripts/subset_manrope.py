#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Regenerate the Manrope subset the firmware pages embed.

Run by hand when the pages need a character or weight the subset lacks; the
build never runs it, it only embeds the committed output. Needs fontTools and
brotli (`pip install fonttools brotli`), which the firmware build does not.

    python3 firmware/scripts/subset_manrope.py

Input:  firmware/shared/web/manrope-variable-latin.woff2
        (Fontsource @fontsource-variable/manrope 5.3.0, the file the launch
        site serves, wght 200-800)
Output: firmware/shared/web/manrope-subset.woff2

The subset keeps printable ASCII plus the punctuation the pages use, and the
whole weight axis: limiting it to the pages' 400-700 with fontTools'
instancer saved under 1 KB and broke the advance widths at 600 and 700. A character
outside it (an accented device name, an emoji) still renders, from the
system font. Name records 0 and 13-14 (copyright, license, license URL) stay
in the file: that is how this copy carries its OFL notice.
"""

import os
import sys

from fontTools import subset
from fontTools.ttLib import TTFont

FONTS = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                     "..", "shared", "web")
SOURCE = os.path.join(FONTS, "manrope-variable-latin.woff2")
OUTPUT = os.path.join(FONTS, "manrope-subset.woff2")

# Printable ASCII; nbsp; section, copyright, degree, middle dot; non-breaking
# hyphen (&#8209;), en and em dash, curly quotes, bullet, ellipsis.
UNICODES = ("U+0020-007E,U+00A0,U+00A7,U+00A9,U+00B0,U+00B7,U+2011,U+2013,"
            "U+2014,U+2018,U+2019,U+201C,U+201D,U+2022,U+2026")


def main():
    # No fresh head.modified stamp: the same input gives the same bytes.
    font = TTFont(SOURCE, recalcTimestamp=False)
    options = subset.Options()
    options.flavor = "woff2"
    options.layout_features = ["kern", "liga", "calt", "ccmp", "locl", "mark", "mkmk"]
    options.name_IDs = [0, 1, 2, 3, 4, 5, 6, 13, 14]
    options.notdef_outline = False
    # Keep the hinting: without it Chrome lays the text out wider than the
    # site's copy (measured at 400-700) and spaces some letter pairs apart.
    options.desubroutinize = True
    subsetter = subset.Subsetter(options)
    subsetter.populate(unicodes=subset.parse_unicodes(UNICODES))
    subsetter.subset(font)
    font.flavor = "woff2"
    font.save(OUTPUT)
    print(f"{OUTPUT}: {os.path.getsize(OUTPUT)} bytes "
          f"(source {os.path.getsize(SOURCE)})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
