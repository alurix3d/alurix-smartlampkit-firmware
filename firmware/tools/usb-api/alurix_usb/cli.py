# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Alurix
"""
alurix-lamp — drive a lamp over USB from a shell.

Every verb is a thin wrapper over one API call, and `raw` reaches anything
the verbs do not. Output is the JSON body on stdout; the exit code is 0 for a
2xx status and 1 for anything else, so shell scripts can branch on it.
"""

from __future__ import annotations

import argparse
import json
import sys

from .client import AmbiguousPortError, LampError, LampSerial, find_ports


def _emit(status, body, verbose_lines=None):
    if verbose_lines:
        for line in verbose_lines:
            print(f"# {line}", file=sys.stderr)
    if body is not None:
        print(json.dumps(body, indent=2))
    return 0 if 200 <= status < 300 else 1


def _colour(text):
    """Parse `r,g,b,w` (or `r,g,b`, w defaulting to 0) into the API's array."""
    parts = [p.strip() for p in text.split(",")]
    if len(parts) not in (3, 4):
        raise argparse.ArgumentTypeError(
            "color must be 'r,g,b' or 'r,g,b,w', each 0-255"
        )
    try:
        vals = [int(p) for p in parts]
    except ValueError:
        raise argparse.ArgumentTypeError("color components must be integers")
    if any(v < 0 or v > 255 for v in vals):
        raise argparse.ArgumentTypeError("color components must be 0-255")
    if len(vals) == 3:
        vals.append(0)
    return vals


def build_parser():
    p = argparse.ArgumentParser(
        prog="alurix-lamp",
        description="Control an Alurix Smart Lamp Kit over USB.",
    )
    p.add_argument("--port", help="Serial port (auto-detected when unambiguous)")
    p.add_argument("--timeout", type=float, default=2.0, help="Reply timeout (s)")
    p.add_argument("--ready-timeout", type=float, default=15.0,
                   help="How long to wait for the API after connecting. On "
                        "Linux, opening the port reboots the lamp, so this "
                        "covers its boot time (s)")
    p.add_argument("--verbose", action="store_true",
                   help="Print non-frame lines (device logs) to stderr")
    sub = p.add_subparsers(dest="cmd", required=True)

    sub.add_parser("ports", help="List candidate serial ports and exit")
    sub.add_parser("info", help="GET /api/info")
    sub.add_parser("effects", help="GET /api/effects")
    sub.add_parser("log", help="GET /api/log (plain text)")
    sub.add_parser("reboot", help="POST /api/reboot")

    state = sub.add_parser("state", help="Read or change the lamp state")
    state.add_argument("--on", dest="on", action="store_true", default=None)
    state.add_argument("--off", dest="on", action="store_false")
    state.add_argument("--brightness", type=int, help="0-255")
    state.add_argument("--effect", type=int, help="Effect id")
    state.add_argument("--color", type=_colour, help="r,g,b[,w]")
    state.add_argument("--mireds", type=int, help="153 (6500K) - 333 (3000K)")
    state.add_argument("--transition", type=int, help="Fade duration in ms")

    presets = sub.add_parser("presets", help="List, save, activate or delete presets")
    presets.add_argument("action", nargs="?", default="list",
                         choices=["list", "save", "activate", "delete"])
    presets.add_argument("slot", nargs="?", type=int, help="1-16")
    presets.add_argument("--name", help="Preset name (save)")

    pixels = sub.add_parser("pixels", help="Read or set individual LEDs")
    pixels.add_argument("colors", nargs="*", type=_colour,
                        help="One r,g,b[,w] per LED, from index 0")

    notify = sub.add_parser("notify", help="List, raise or clear notifications")
    notify.add_argument("action", nargs="?", default="list",
                        choices=["list", "set", "clear"])
    notify.add_argument("--color", type=_colour)
    notify.add_argument("--effect", choices=["solid", "pulse", "flash", "wipe"])
    notify.add_argument("--duration", type=int, help="ms; 0 = persistent")
    notify.add_argument("--priority", type=int, help="1-254")
    notify.add_argument("--all", action="store_true", help="Clear every slot")

    config = sub.add_parser("config", help="Read or write persistent config")
    config.add_argument("--device-name")
    config.add_argument("--power-on-mode", type=int, choices=[0, 1, 2])
    config.add_argument("--enclosure", choices=["pla", "high-temp"])

    raw = sub.add_parser("raw", help="Send any request")
    raw.add_argument("method", choices=["GET", "POST", "DELETE"])
    raw.add_argument("path")
    raw.add_argument("body", nargs="?", help="JSON body")

    monitor = sub.add_parser("monitor", help="Print device log lines")
    monitor.add_argument("--seconds", type=float, default=0,
                         help="Stop after N seconds (default: until Ctrl-C)")

    events = sub.add_parser("events",
                            help="Subscribe to change events and print them as JSON lines")
    events.add_argument("names", nargs="*", default=["state", "thermal", "boot"],
                        choices=["state", "thermal", "boot"],
                        help="Events to subscribe to (default: all)")
    events.add_argument("--seconds", type=float, default=0,
                        help="Stop after N seconds (default: until Ctrl-C)")

    return p


def _state_body(args):
    body = {}
    if args.on is not None:
        body["on"] = args.on
    if args.brightness is not None:
        body["brightness"] = args.brightness
    if args.effect is not None:
        body["effect"] = args.effect
    if args.color is not None:
        body["color"] = args.color
    if args.mireds is not None:
        body["white"] = {"mireds": args.mireds}
    if args.transition is not None:
        body["transition"] = args.transition
    return body


def _dispatch(lamp, args):
    """Return (status, body) for a parsed command."""
    if args.cmd == "info":
        return lamp.request("GET", "/api/info")
    if args.cmd == "effects":
        return lamp.request("GET", "/api/effects")
    if args.cmd == "log":
        return lamp.request("GET", "/api/log", timeout=max(args.timeout, 10.0))
    if args.cmd == "reboot":
        return lamp.request("POST", "/api/reboot")

    if args.cmd == "state":
        body = _state_body(args)
        if not body:
            return lamp.request("GET", "/api/state")
        return lamp.request("POST", "/api/state", body)

    if args.cmd == "presets":
        if args.action == "list":
            return lamp.request("GET", "/api/presets")
        if args.slot is None:
            raise SystemExit(f"presets {args.action} needs a slot number (1-16)")
        if args.action == "save":
            return lamp.request("POST", f"/api/presets/{args.slot}",
                                {"name": args.name or f"Preset {args.slot}"})
        if args.action == "activate":
            return lamp.request("POST", f"/api/presets/{args.slot}/activate")
        return lamp.request("DELETE", f"/api/presets/{args.slot}")

    if args.cmd == "pixels":
        if not args.colors:
            return lamp.request("GET", "/api/pixels")
        return lamp.request("POST", "/api/pixels", {"pixels": args.colors})

    if args.cmd == "notify":
        if args.action == "list":
            return lamp.request("GET", "/api/notify")
        if args.action == "clear":
            body = {"all": True} if args.all else {"priority": args.priority or 100}
            return lamp.request("DELETE", "/api/notify", body)
        if args.color is None:
            raise SystemExit("notify set needs --color")
        body = {"color": args.color}
        for key, value in (("effect", args.effect),
                           ("duration", args.duration),
                           ("priority", args.priority)):
            if value is not None:
                body[key] = value
        return lamp.request("POST", "/api/notify", body)

    if args.cmd == "config":
        body = {}
        if args.device_name is not None:
            body["device_name"] = args.device_name
        if args.power_on_mode is not None:
            body["power_on_mode"] = args.power_on_mode
        if args.enclosure is not None:
            body["enclosure"] = args.enclosure
        if not body:
            return lamp.request("GET", "/api/config")
        return lamp.request("POST", "/api/config", body)

    if args.cmd == "raw":
        body = json.loads(args.body) if args.body else None
        return lamp.request(args.method, args.path, body)

    raise SystemExit(f"Unhandled command {args.cmd!r}")


def _monitor(lamp, seconds):
    import time
    deadline = time.monotonic() + seconds if seconds else None
    try:
        while deadline is None or time.monotonic() < deadline:
            for line in lamp.read_logs(duration=0.5):
                print(line, flush=True)
    except KeyboardInterrupt:
        pass
    return 0


def _events(lamp, names, seconds):
    import time
    status, body = lamp.subscribe(names)
    if status != 200:
        return _emit(status, body)
    deadline = time.monotonic() + seconds if seconds else None
    try:
        while deadline is None or time.monotonic() < deadline:
            ev = lamp.next_event(timeout=0.5)
            if ev is not None:
                print(json.dumps(ev), flush=True)
    except KeyboardInterrupt:
        pass
    finally:
        try:
            lamp.subscribe([])
        except LampError:
            pass
    return 0


def main(argv=None):
    args = build_parser().parse_args(argv)

    if args.cmd == "ports":
        ports = find_ports()
        for port in ports:
            print(port)
        if not ports:
            print("No ESP32 USB Serial/JTAG device found.", file=sys.stderr)
            return 1
        return 0

    try:
        with LampSerial(port=args.port, timeout=args.timeout) as lamp:
            # Wait for the API before issuing anything.
            #
            # On Linux the kernel raises DTR/RTS during open(), which reboots
            # the lamp — so a one-shot CLI resets the very device it is about
            # to talk to, and a plain request() times out before the board has
            # finished booting. Costs nothing on macOS, where the first poll
            # succeeds immediately. See the README's platform notes: a program
            # doing more than one thing should hold the connection open
            # instead of paying this per command.
            lamp.wait_ready(timeout=args.ready_timeout)

            if args.cmd == "monitor":
                return _monitor(lamp, args.seconds)
            if args.cmd == "events":
                return _events(lamp, args.names, args.seconds)
            status, body = _dispatch(lamp, args)
            return _emit(status, body,
                         lamp.log_lines if args.verbose else None)
    except AmbiguousPortError as exc:
        print(f"{exc}\nAttached: {', '.join(find_ports())}", file=sys.stderr)
        return 2
    except LampError as exc:
        print(str(exc), file=sys.stderr)
        return 2
    except json.JSONDecodeError as exc:
        print(f"Body is not valid JSON: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
