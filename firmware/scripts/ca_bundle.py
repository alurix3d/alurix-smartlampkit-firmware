#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""
Alurix Smart Lamp Kit — the firmware's TLS trust store (BUG-429)

Every shipped firmware that speaks HTTPS (setup-portal, custom-wifi, ESPHome)
verifies ota.alurix.io against ESP-IDF's compressed certificate bundle. Until
BUG-429 that was ESP-IDF's "common" (CMN) selection, which includes Sectigo's
AAA Certificate Services. In October 2026 the keys of eight eMudhra
intermediates were compromised (Mozilla bug 2083449), and AAA directly
cross-signs six of them for TLS. ESP-IDF's bundle verifier checks neither
revocation nor anything past "is the issuer of the top certificate the server
sent in the bundle, and does its key verify the signature", so with AAA
present a forged certificate for ota.alurix.io was accepted. OTA images carry
no signature of their own (ota-architecture.md §9), so that meant arbitrary
firmware on any hostile network.

The firmwares now build with CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_DEFAULT_NONE and
a custom bundle, firmware/shared/certs/alurix_ca_bundle.pem, which this script
generates: ESP-IDF's CMN selection, cut from its cacrt_all.pem, minus DENIED.
The roots are the ones the firmware already trusted, so reachability is
unchanged apart from AAA.

Usage:
    ca_bundle.py generate --idf <framework-espidf dir> [--store <CA file>] [--out <pem>]
        Regenerate the committed PEM. --store (default: the host's CA store)
        must still hold every selected root; a root Mozilla has since removed
        fails the run rather than shipping.
    ca_bundle.py check-pem [<pem>]
        The committed PEM holds no denied root.
    ca_bundle.py heal <firmware dir> [--pem <pem>]
        Delete any built x509_crt_bundle that is not exactly the PEM, so the
        next build regenerates it. PlatformIO's ESP-IDF builder generates the
        bundle only when the file is missing (espidf.py
        generate_mbedtls_bundle), so a reused build directory kept the old CMN
        bundle, AAA included, after the switch: seen on bench 2, 2026-10-23.
        Runs before every PlatformIO build (pio_ca_bundle_heal.py) and in
        firmware/esphome/build.sh.
    ca_bundle.py check-build <firmware dir> [--pem <pem>]
        The x509_crt_bundle a build embedded is exactly the committed PEM: same
        roots, no denied root. Run after every build in CI; the directory name
        is the firmware, and one outside HTTPS_FIRMWARES is skipped.

Stdlib only: CI's quality job and the build jobs do not install
`cryptography`, and this only needs to read DER, not verify signatures.

Exit codes: 0 = OK, 1 = check failed, 2 = usage or I/O error.
"""

import argparse
import base64
import csv
import hashlib
import re
import struct
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
BUNDLE_PEM = REPO / "firmware" / "shared" / "certs" / "alurix_ca_bundle.pem"
DEFAULT_STORE = Path("/etc/ssl/certs/ca-certificates.crt")

# Shipped firmwares with an HTTPS client, so a bundle that matters. zigbee
# takes OTA over the Zigbee network and the bench tools never ship; check-build
# skips them, which lets CI run it after every build without a list of its own.
HTTPS_FIRMWARES = ("setup-portal", "custom-wifi", "esphome")

# Roots that must never be in the firmware bundle, by SHA-256 of the DER.
DENIED = {
    "D7A7A0FB5D7E2731D771E9484EBCDEF71D5F0C3E0A2948782BC83EE0EA699EF4":
        "AAA Certificate Services (Sectigo/Comodo): cross-signs the compromised "
        "eMudhra G3B/G3C intermediates (BUG-429, Mozilla bug 2083449)",
    "86A1ECBA089C4A8D3BBE2734C612BA341D813E043CF9E8A862CD5C57A36BBE6B":
        "emSign ECC Root CA - G3: root of the compromised eMudhra intermediates "
        "(BUG-429)",
}
# Any root whose subject names this organisation is refused too, so a new
# eMudhra root or a switch to the FULL bundle cannot reintroduce the chain.
DENIED_SUBJECT_MARKERS = (b"eMudhra",)

# CMN roots Mozilla has since retired on schedule (age or policy, not
# compromise), kept so BUG-429 changes nothing but AAA. GlobalSign Root CA is
# load-bearing: ota.alurix.io's chain (checked 2026-10-23) is WE1 -> GTS Root R4
# cross-signed by GlobalSign Root CA, and esp_crt_bundle anchors on the issuer
# of the top certificate the server sends, so dropping it cuts lamps off from
# OTA. `generate` fails on any other selected root the reference store lacks,
# so a new retirement is a decision, not a silent carry-over.
RETIRED_BUT_KEPT = {
    "EBD41040E4BB3EC742C9E381D31EF2A41A48B6685C96E7CEF3C1DF6CD4331C99":
        "GlobalSign Root CA: anchors ota.alurix.io's live chain",
    "16AF57A9F676B0AB126095AA5EBADEF22AB31119D644AC95CD4B93DBF3F26AEB":
        "Baltimore CyberTrust Root",
    "C3846BF24B9E93CA64274C0EC67C1ECC5E024FFCACD2D74019350E81FE546AE4":
        "Go Daddy Class 2 CA",
    "1465FA205397B876FAA6F0A9958E5590E40FCC7FAA4FB7C2C8677521FB5FB658":
        "Starfield Class 2 CA",
    "3E9099B5015E8F486C00BCEA9D111EE721FABA355A89BCF1DF69561E3DC6325C":
        "DigiCert Assured ID Root CA",
    "4348A0E9444C78CB265E058D5E8944B4D84F9662BD26DB257F8934A443C70161":
        "DigiCert Global Root CA",
    "7431E5F4C3C1CE4690774F0B61E05440883BA9A01ED00BA6ABD7806ED3B118CF":
        "DigiCert High Assurance EV Root CA",
    "0C2CD63DF7806FA399EDE809116B575BF87989F06518F9808C860503178BAF66":
        "COMODO Certification Authority",
    "8D25CD97229DBF70356BDA4EB3CC734031E24CF00FAFCFD32DC76EB5841C7EA8":
        "GTS Root R2 (2016 issue)",
}

_PEM = re.compile(
    r"-----BEGIN CERTIFICATE-----\n(.+?)-----END CERTIFICATE-----", re.S)


# --- DER, just far enough to find the subject, issuer and key -------------

def _tlv(buf, pos):
    """Return (tag, header_len, content_len) of the element at pos."""
    tag = buf[pos]
    first = buf[pos + 1]
    if first < 0x80:
        return tag, 2, first
    n = first & 0x7F
    return tag, 2 + n, int.from_bytes(buf[pos + 2:pos + 2 + n], "big")


def _children(buf, pos):
    """Yield (start, end) of each element inside the constructed one at pos."""
    _, hl, ln = _tlv(buf, pos)
    cur, end = pos + hl, pos + hl + ln
    while cur < end:
        _, chl, cln = _tlv(buf, cur)
        yield cur, cur + chl + cln
        cur += chl + cln


def cert_fields(der):
    """Return {issuer, subject, spki} as raw DER bytes for one certificate.

    Raw subject DER and SubjectPublicKeyInfo DER are exactly what
    gen_crt_bundle.py stores per root and what esp_crt_bundle matches a
    certificate's issuer against.
    """
    tbs_start, _ = next(_children(der, 0))
    parts = [der[s:e] for s, e in _children(der, tbs_start)]
    if parts[0][0] == 0xA0:     # explicit [0] version
        parts = parts[1:]
    # serial, signature, issuer, validity, subject, subjectPublicKeyInfo
    return {"issuer": parts[2], "subject": parts[4], "spki": parts[5]}


def fingerprint(der):
    return hashlib.sha256(der).hexdigest().upper()


def pem_certs(text):
    """Every certificate in a PEM text, as DER."""
    return [base64.b64decode("".join(b.split())) for b in _PEM.findall(text)]


def to_pem(der):
    b64 = base64.b64encode(der).decode()
    lines = [b64[i:i + 64] for i in range(0, len(b64), 64)]
    return "-----BEGIN CERTIFICATE-----\n" + "\n".join(lines) + "\n-----END CERTIFICATE-----\n"


def denied_reason(der):
    """Why this root may not be in the bundle, or None."""
    reason = DENIED.get(fingerprint(der))
    if reason:
        return reason
    subject = cert_fields(der)["subject"]
    for marker in DENIED_SUBJECT_MARKERS:
        if marker in subject:
            return f"subject names {marker.decode()} (BUG-429)"
    return None


def bundle_entries(blob):
    """Parse ESP-IDF's x509_crt_bundle into a list of (subject, spki) DER.

    Layout (gen_crt_bundle.py create_bundle): N little-endian u32 offsets, the
    first of which is 4*N, then per root <HH name_len, key_len>, name, key.
    """
    if len(blob) < 4:
        raise ValueError("bundle too short")
    count = struct.unpack_from("<L", blob, 0)[0] // 4
    offsets = struct.unpack_from(f"<{count}L", blob, 0)
    entries = []
    for off in offsets:
        name_len, key_len = struct.unpack_from("<HH", blob, off)
        name = blob[off + 4:off + 4 + name_len]
        key = blob[off + 4 + name_len:off + 4 + name_len + key_len]
        if len(key) != key_len:
            raise ValueError(f"bundle entry at {off} runs past the end")
        entries.append((name, key))
    return entries


# --- generate -------------------------------------------------------------

def cmn_selection(cacrt_all_text, cmn_csv_text):
    """ESP-IDF's CMN selection: [(name, der)] in cacrt_all.pem order.

    Same matching as gen_crt_bundle.py add_with_filter: the line naming each
    certificate in cacrt_all.pem against column two of the CSV.
    """
    rows = list(csv.reader(cmn_csv_text.splitlines()))[1:]
    wanted = {r[1] for r in rows if len(r) > 1}
    found = re.findall(r"(^.+?)\n(=+\n[\s\S]+?END CERTIFICATE-----\n)",
                       cacrt_all_text, re.MULTILINE)
    picked = [(name, pem_certs(body)[0]) for name, body in found if name in wanted]
    missing = wanted - {n for n, _ in picked}
    if missing:
        raise ValueError(f"CMN names not found in cacrt_all.pem: {sorted(missing)}")
    return picked


def generate(idf_dir, store_text):
    """Return (pem_text, kept, dropped) for the firmware bundle."""
    crt_dir = Path(idf_dir) / "components" / "mbedtls" / "esp_crt_bundle"
    cacrt_all = (crt_dir / "cacrt_all.pem").read_text(encoding="utf-8")
    cmn_csv = (crt_dir / "cmn_crt_authorities.csv").read_text(encoding="utf-8")
    version = (Path(idf_dir) / "version.txt").read_text().strip() \
        if (Path(idf_dir) / "version.txt").exists() else "unknown"
    mozilla = re.search(r"Certificate data from Mozilla as of: (.+)", cacrt_all)

    in_store = {fingerprint(d) for d in pem_certs(store_text)}
    kept, dropped, retired = [], [], []
    for name, der in cmn_selection(cacrt_all, cmn_csv):
        reason = denied_reason(der)
        if reason:
            dropped.append((name, der, reason))
            continue
        kept.append((name, der))
        if fingerprint(der) in in_store:
            continue
        if fingerprint(der) in RETIRED_BUT_KEPT:
            retired.append(name)
        else:
            raise ValueError(
                f"{name} ({fingerprint(der)}) is in ESP-IDF's CMN list but not in "
                "the reference CA store: Mozilla may have removed it. Decide "
                "whether to deny it or add it to RETIRED_BUT_KEPT.")

    out = [
        "# Alurix Smart Lamp Kit: the firmware's trusted TLS roots (BUG-429)",
        "#",
        "# GENERATED by firmware/scripts/ca_bundle.py generate. Do not edit by hand.",
        f"# Source: ESP-IDF {version} esp_crt_bundle, CMN selection",
        f"# (cmn_crt_authorities.csv); Mozilla data as of "
        f"{mozilla.group(1).strip() if mozilla else 'unknown'}.",
        "# Every root below was in the reference CA store at generation except",
        "# these, which Mozilla retired on schedule (RETIRED_BUT_KEPT says why):",
        *[f"#   {n}" for n in retired],
        "#",
        "# Removed from the CMN selection:",
    ]
    for name, der, reason in dropped:
        out.append(f"#   {name}  SHA-256 {fingerprint(der)}")
        out.append(f"#     {reason}")
    out.append("")
    for name, der in kept:
        out.append(f"# {name}")
        out.append(f"# SHA-256 {fingerprint(der)}")
        out.append(to_pem(der))
    return "\n".join(out), kept, dropped


# --- checks ---------------------------------------------------------------

def check_pem(text):
    """Return a list of problems with a bundle PEM (empty = OK)."""
    certs = pem_certs(text)
    if not certs:
        return ["no certificates"]
    problems = []
    for der in certs:
        reason = denied_reason(der)
        if reason:
            problems.append(f"denied root {fingerprint(der)}: {reason}")
    return problems


def find_built_bundle(firmware_dir):
    """The x509_crt_bundle(s) a PlatformIO or ESPHome build left behind."""
    root = Path(firmware_dir)
    hits = []
    for sub in (".pio/build", ".esphome/build"):
        base = root / sub
        if base.is_dir():
            hits += [p for p in base.rglob("x509_crt_bundle") if p.is_file()]
    return sorted(hits)


def check_build(blob, pem_text):
    """Return problems comparing a built bundle against the committed PEM."""
    try:
        built = set(bundle_entries(blob))
    except (ValueError, struct.error) as e:
        return [f"cannot parse x509_crt_bundle: {e}"]
    expected = {}
    for der in pem_certs(pem_text):
        f = cert_fields(der)
        expected[(f["subject"], f["spki"])] = der
    problems = []
    for subject, _ in sorted(built - set(expected)):
        problems.append(f"root not in alurix_ca_bundle.pem: {_printable(subject)}")
    for subject, _ in sorted(set(expected) - built):
        problems.append(f"root missing from the build: {_printable(subject)}")
    return problems


def heal(firmware_dir, pem_text):
    """Delete stale built bundles (and their generated .S); return the paths."""
    removed = []
    for path in find_built_bundle(firmware_dir):
        if not check_build(path.read_bytes(), pem_text):
            continue
        for stale in (path, path.with_name(path.name + ".S")):
            if stale.exists():
                stale.unlink()
                removed.append(stale)
    return removed


def _printable(name_der):
    """Best-effort readable form of a DER Name: its printable string values."""
    vals = re.findall(rb"[\x0c\x13\x16]([\x01-\x7f])([\x20-\x7e]+)", name_der)
    text = [v.decode("ascii", "replace") for n, v in vals if n[0] == len(v)]
    return ", ".join(text) or name_der.hex()


# --- CLI ------------------------------------------------------------------

def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    g = sub.add_parser("generate")
    g.add_argument("--idf", required=True, help="framework-espidf directory")
    g.add_argument("--store", default=str(DEFAULT_STORE))
    g.add_argument("--out", default=str(BUNDLE_PEM))
    c = sub.add_parser("check-pem")
    c.add_argument("pem", nargs="?", default=str(BUNDLE_PEM))
    h = sub.add_parser("heal")
    h.add_argument("firmware_dir")
    h.add_argument("--pem", default=str(BUNDLE_PEM))
    b = sub.add_parser("check-build")
    b.add_argument("firmware_dir")
    b.add_argument("--pem", default=str(BUNDLE_PEM))
    args = ap.parse_args(argv)

    try:
        if args.cmd == "generate":
            text, kept, dropped = generate(args.idf, Path(args.store).read_text())
            Path(args.out).write_text(text)
            print(f"[ca_bundle] wrote {args.out}: {len(kept)} roots, "
                  f"{len(dropped)} removed ({', '.join(n for n, _, _ in dropped)})")
            return 0
        pem_text = Path(args.pem).read_text()
        if args.cmd == "heal":
            if Path(args.firmware_dir).resolve().name not in HTTPS_FIRMWARES:
                return 0
            for path in heal(args.firmware_dir, pem_text):
                print(f"[ca_bundle] removed stale {path}; the build regenerates it")
            return 0
        if args.cmd == "check-pem":
            problems = check_pem(pem_text)
            label = args.pem
        else:
            firmware = Path(args.firmware_dir).resolve().name
            if firmware not in HTTPS_FIRMWARES:
                print(f"[ca_bundle] {firmware}: no HTTPS client, no bundle to check")
                return 0
            bundles = find_built_bundle(args.firmware_dir)
            if not bundles:
                print(f"[ca_bundle] ❌ no x509_crt_bundle under {args.firmware_dir} — "
                      "did the build run, and with CONFIG_MBEDTLS_CERTIFICATE_BUNDLE?")
                return 1
            problems = []
            for path in bundles:
                problems += [f"{path}: {p}" for p in check_build(path.read_bytes(), pem_text)]
            label = ", ".join(str(p) for p in bundles)
    except (OSError, ValueError) as e:
        print(f"[ca_bundle] {e}")
        return 2

    if problems:
        print(f"[ca_bundle] ❌ {label}:")
        for p in problems:
            print(f"    {p}")
        print("    The firmware must trust exactly firmware/shared/certs/alurix_ca_bundle.pem "
              "(BUG-429). Check the build used CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_DEFAULT_NONE "
              "with the custom bundle, and that a stale sdkconfig did not survive.")
        return 1
    what = "no denied root" if args.cmd == "check-pem" else \
        "matches alurix_ca_bundle.pem, no denied root"
    print(f"[ca_bundle] ✅ {label}: {what}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
