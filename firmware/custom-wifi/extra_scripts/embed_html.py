# SPDX-License-Identifier: GPL-3.0-only
"""
embed_html.py — Pre-build script that converts HTML files into C header
files so they can be compiled directly into the firmware binary.

Processes:
  - src/html/setup.html   → src/html/setup_html.h
  - src/html/control.html → src/html/control_html.h

Both headers are tracked. The build regenerates them before set_version.py
runs, so a page edited without its header committed alongside it makes the
tree dirty and the CI build refuses the version — commit the regenerated
header with the page. test_custom_wifi_embedded_html.py checks the pair too.
"""
import re
import io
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
    # Imported by the host tests (test_custom_wifi_embedded_html.py).
    env = None

html_files = [
    ("src/html/setup.html",   "src/html/setup_html.h",   "setup_html"),
    ("src/html/control.html", "src/html/control_html.h", "control_html"),
]


def minify(text):
    """Drop what the browser never uses before the page is embedded (CW-18).

    Comments (HTML <!-- -->, CSS/JS /* */), indentation, trailing whitespace
    and blank lines. Line breaks are kept, so JS automatic semicolon insertion
    and // comments behave exactly as in the source. The same filter as the
    setup portal's (firmware/setup-portal/extra_scripts/embed_html.py, SP-19).

    This is a text filter, not a parser: it would corrupt a string literal
    containing "/*" or "<!--", and it strips leading whitespace inside
    template literals. test_custom_wifi_embedded_html.py fails if either
    page ever holds such a literal.
    """
    text = re.sub(r"<!--[\s\S]*?-->", "", text)
    text = re.sub(r"/\*[\s\S]*?\*/", "", text)
    lines = (line.strip() for line in text.splitlines())
    return "\n".join(line for line in lines if line) + "\n"


def gzipped(content):
    """Compress reproducibly: mtime=0 and GzipFile's fixed OS byte keep the
    committed header identical on every platform (see the setup portal's
    embed_html.py for why gzip.compress() is not used)."""
    buffer = io.BytesIO()
    with gzip.GzipFile(fileobj=buffer, mode="wb", mtime=0) as gz:
        gz.write(content)
    return buffer.getvalue()


def header_for(var_name, content):
    """The C header the build writes for one page's gzipped, minified bytes.
    web_server.c serves them with Content-Encoding: gzip."""
    hex_array = ", ".join([f"0x{b:02x}" for b in content])
    return f"""// AUTO-GENERATED - DO NOT EDIT
#pragma once
#include <stddef.h>
#include <stdint.h>

const uint8_t {var_name}[] = {{ {hex_array} }};
const size_t {var_name}_len = {len(content)};
"""


def main():
    for html_path, header_path, var_name in html_files:
        try:
            with open(html_path, "rb") as f:
                raw = f.read()

            content = gzipped(minify(inline_fonts(raw.decode("utf-8"))).encode("utf-8"))

            with open(header_path, "w") as f:
                f.write(header_for(var_name, content))

            print(f"[embed_html] Generated {header_path} "
                  f"({len(content)} bytes, down from {len(raw)})")
        except FileNotFoundError:
            print(f"[embed_html] Skipping {html_path} (not found)")
        except Exception as e:
            print(f"[embed_html] Error generating {header_path}: {e}")


if env is not None:
    main()
