# SPDX-License-Identifier: GPL-3.0-only
import io
import os
import re
import gzip
import sys
from pathlib import Path

# PlatformIO runs extra scripts from the project directory without __file__;
# the host tests load this file by path, from anywhere.
try:
    _HERE = Path(__file__).resolve().parent
except NameError:
    _HERE = Path("extra_scripts").resolve()
sys.path.insert(0, str(_HERE.parents[1] / "shared" / "web"))
from inline_fonts import inline_fonts  # noqa: E402 -- path set just above

try:
    Import("env")  # noqa: F821 -- provided by PlatformIO/SCons
except NameError:
    # Imported by the host tests (test_portal_handoff_page.py) for minify().
    env = None

html_path = "src/html/setup.html"
header_path = "src/html/setup_html.h"


def minify(text):
    """Drop what the browser never uses before the page is gzipped (SP-19).

    Comments (HTML <!-- -->, CSS/JS /* */), indentation, trailing whitespace
    and blank lines -- about 5 KB of the compressed page, which is flash in
    the factory partition. Line breaks are kept, so JS automatic semicolon
    insertion and // comments behave exactly as in the source.

    This is a text filter, not a parser: it would corrupt a string literal
    containing "/*" or "<!--". The page suite runs against the decompressed
    header as well as the source (page/shipped_page.test.mjs), so a page edit
    that trips that fails the host tests instead of shipping.
    """
    text = re.sub(r"<!--[\s\S]*?-->", "", text)
    text = re.sub(r"/\*[\s\S]*?\*/", "", text)
    lines = (line.strip() for line in text.splitlines())
    return "\n".join(line for line in lines if line) + "\n"


def main():
    with open(html_path, "rb") as f:
        content = f.read()

    page = minify(inline_fonts(content.decode("utf-8"))).encode("utf-8")

    # Compress the HTML content reproducibly.
    #
    # gzip's header embeds a timestamp, so the default gzip.compress(content)
    # produced a byte-different blob on every rebuild for identical HTML --
    # which dirtied the working tree every build, since this header is
    # committed.
    #
    # GzipFile(mtime=0) rather than gzip.compress(content, mtime=0): on
    # CPython 3.11 (the version PlatformIO and CI both use) the latter takes a
    # zlib fast path that stamps a platform-specific OS byte -- 0x13 on macOS,
    # 0x03 on Linux -- so a local build and a GitHub Linux runner would not
    # agree. Whether that fast path is taken varies by CPython version, which
    # is itself the reason to write the header explicitly rather than rely on
    # it. GzipFile emits OS=0xff ("unknown") on every platform and version.
    buffer = io.BytesIO()
    with gzip.GzipFile(fileobj=buffer, mode="wb", mtime=0) as gz:
        gz.write(page)
    compressed_content = buffer.getvalue()

    # Generate C header
    hex_array = ", ".join([f"0x{b:02x}" for b in compressed_content])
    c_code = f"""// AUTO-GENERATED - DO NOT EDIT
#pragma once
#include <stddef.h>
#include <stdint.h>

const uint8_t setup_html_gz[] = {{ {hex_array} }};
const size_t setup_html_gz_len = {len(compressed_content)};
"""

    with open(header_path, "w") as f:
        f.write(c_code)

    print(f"[embed_html] Successfully generated {header_path} ({len(compressed_content)} bytes, down from {len(content)})")


if env is not None:
    try:
        main()
    except Exception as e:
        print(f"[embed_html] Error generating header: {e}")
