# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Alurix
"""
LampSerial — the Alurix Smart Lamp Kit REST API, over USB.

The device serves the *same* API on USB that it serves over HTTP: same paths,
methods, bodies, status codes and error messages. USB adds one thing, a
line-framing envelope:

    ->  {"id": 1, "method": "POST", "path": "/api/state", "body": {"on": true}}
    <-  {"id": 1, "status": 200, "body": {...}}

So anything the HTTP reference documents works here unchanged.

Because the port stays open, a host can also subscribe to change events
(API reference §5.9)::

    ->  {"id": 2, "subscribe": ["state"]}
    <-  {"id": 2, "status": 200, "body": {"events": ["state"], "seq": 0}}
    <-  {"event": "state", "seq": 1, "data": {...}}

Three framing rules make this reliable, and all three exist because the device
shares this stream with its log output:

  1. A line that starts with '{' and parses as a frame is a frame. Anything
     else is log text — including the ESP-IDF boot banner, which arrives
     before anything you send.
  2. Replies are correlated by ``id``, not by arrival order.
  3. Pending input is discarded on open, because whatever is sitting in the
     kernel buffer belongs to whoever had the port last.
"""

from __future__ import annotations

import collections
import json
import platform
import time

try:
    import serial
    import serial.tools.list_ports
except ImportError as exc:  # pragma: no cover - import guard
    raise SystemExit(
        "pyserial is required: pip install pyserial"
    ) from exc


#: The ESP32-C6's built-in USB Serial/JTAG controller. Not board-specific —
#: any C6 (or C3/S3) shows up as this, which is why an ambiguous match is
#: refused rather than guessed.
ESP_VID = 0x303A
ESP_PID = 0x1001

DEFAULT_BAUD = 115200


class LampError(Exception):
    """Transport-level failure: no device, no reply, unusable frame."""


class AmbiguousPortError(LampError):
    """More than one candidate device — say which one you meant."""


def find_ports():
    """Every attached device that looks like an ESP32 USB Serial/JTAG port."""
    return [
        p.device
        for p in serial.tools.list_ports.comports()
        if p.vid == ESP_VID and p.pid == ESP_PID
    ]


def _open_port_for(port, baudrate, timeout):
    """Open the lamp's serial port the way this OS needs it opened.

    The DTR/RTS handling is platform-split, and the split is measured rather
    than assumed (bench Mac + Raspberry Pi 5, 2026-09-08):

                              plain open        dtr/rts de-asserted
        macOS                 no reset  OK      RESETS the board
        Linux                 held in reset     boots and runs

    On the ESP32-C6 those lines drive EN and GPIO9 — the pair esptool drives
    to force download mode — and the USB Serial/JTAG peripheral reacts to
    transitions, not levels, so which transitions each OS produces at open()
    is what decides the outcome.

    Hence: touch the lines ONLY on Linux, where leaving them alone means the
    port enumerates and opens cleanly while the CPU never runs at all — a
    board that looks present and is silent. macOS keeps the behaviour every
    HIL run to date has relied on.

    (On Linux the board still reboots on each open, because the kernel raises
    the lines inside open(2) before any of this runs. That is not fixable
    from userspace — clearing HUPCL and holding a keeper descriptor were both
    measured and neither helps — so it is documented for users instead, and
    USB-12 asserts recovery there rather than monotonic uptime.)
    """
    if platform.system() != "Linux":
        return serial.Serial(port, baudrate, timeout=timeout)

    handle = serial.Serial()
    handle.port = port
    handle.baudrate = baudrate
    handle.timeout = timeout
    handle.dtr = False
    handle.rts = False
    handle.open()
    return handle


class LampSerial:
    """A connection to one lamp.

    Usage::

        with LampSerial() as lamp:
            status, body = lamp.request("GET", "/api/info")
    """

    def __init__(self, port=None, timeout=2.0, baudrate=DEFAULT_BAUD):
        self.port = port
        self.timeout = timeout
        self.baudrate = baudrate
        self._serial = None
        self._next_id = 1
        self._rx = b""
        #: Non-frame lines seen while waiting for replies, newest last.
        self.log_lines = []
        #: Event frames that arrived while waiting for something else.
        self._events = collections.deque()

    # -- lifecycle --------------------------------------------------------

    def open(self):
        if self._serial is not None:
            return self

        port = self.port or self._resolve_port()

        # How the port is opened is platform-specific; see _open_port_for().
        self._serial = _open_port_for(port, self.baudrate, self.timeout)
        self.port = port

        # Whatever is buffered predates us: a previous session's replies, or
        # the boot banner. Correlating against it would be guesswork.
        time.sleep(0.05)
        self._serial.reset_input_buffer()
        self._rx = b""
        return self

    def close(self):
        if self._serial is not None:
            self._serial.close()
            self._serial = None

    def __enter__(self):
        return self.open()

    def __exit__(self, *exc):
        self.close()
        return False

    @staticmethod
    def _resolve_port():
        candidates = find_ports()
        if not candidates:
            raise LampError(
                "No ESP32 USB Serial/JTAG device found. Connect the lamp, or "
                "pass --port."
            )
        if len(candidates) > 1:
            raise AmbiguousPortError(
                "Several ESP32 serial ports are attached "
                f"({', '.join(candidates)}) — refusing to guess. Pass --port."
            )
        return candidates[0]

    # -- requests ---------------------------------------------------------

    def request(self, method, path, body=None, timeout=None):
        """Send one request and return ``(status, body)``.

        ``body`` is the decoded JSON body on success, or ``{"error": "..."}``
        for a failing status — the device sends an error envelope on both
        transports, so this shape does not depend on how you connected.
        """
        if self._serial is None:
            self.open()

        req_id = self._next_id
        self._next_id += 1

        frame = {"id": req_id, "method": method.upper(), "path": path}
        if body is not None:
            frame["body"] = body

        line = json.dumps(frame, separators=(",", ":")) + "\n"
        self._serial.write(line.encode("utf-8"))
        self._serial.flush()

        return self._await_reply(req_id, timeout if timeout is not None else self.timeout)

    def subscribe(self, events, timeout=None):
        """Subscribe to change events (``"state"``, ``"thermal"``, ``"boot"``).

        Replaces any earlier subscription; an empty list ends it. Returns
        ``(status, body)`` like :meth:`request`; on success ``body["seq"]`` is
        the sequence number the next event will follow.
        """
        if self._serial is None:
            self.open()
        req_id = self._next_id
        self._next_id += 1
        line = json.dumps({"id": req_id, "subscribe": list(events)},
                          separators=(",", ":")) + "\n"
        self._serial.write(line.encode("utf-8"))
        self._serial.flush()
        return self._await_reply(req_id, timeout if timeout is not None else self.timeout)

    def next_event(self, timeout=1.0):
        """The next event frame as a dict (``event``, ``seq``, ``data``), or
        None if none arrives within ``timeout`` seconds."""
        if self._events:
            return self._events.popleft()
        if self._serial is None:
            self.open()
        deadline = time.monotonic() + timeout
        while True:
            text = self._read_line(deadline)
            if text is None:
                return None
            if not text:
                continue
            event = _as_event(text)
            if event is not None:
                return event
            if _as_frame(text) is None:
                self.log_lines.append(text)

    def _read_line(self, deadline):
        """Next complete line, or None once `deadline` passes.

        Lines are reassembled here rather than taken from readline(), which
        returns a PARTIAL line when its timeout expires mid-line. A frame
        split across two reads would otherwise fail to parse, be filed as log
        output, and the reply lost — the failure looks like an unresponsive
        lamp and is entirely on the host side.
        """
        while True:
            newline = self._rx.find(b"\n")
            if newline >= 0:
                line, self._rx = self._rx[:newline], self._rx[newline + 1:]
                return line.decode("utf-8", errors="replace").strip()

            remaining = deadline - time.monotonic()
            if remaining <= 0:
                return None

            # read(n) blocks until n bytes arrive OR the timeout expires, so
            # asking for a fixed 256 costs the FULL timeout on every reply
            # that is shorter than that — which is every reply. Ask for what
            # is already buffered, or one byte, so this returns the moment
            # the device answers. (Measured on a Rev B board: 205 ms per
            # request with read(256), ~4 ms with this.)
            try:
                pending = self._serial.in_waiting
            except (AttributeError, OSError):
                pending = 0
            self._serial.timeout = min(remaining, 0.2)
            chunk = self._serial.read(max(1, pending))
            if chunk:
                self._rx += chunk

    def _await_reply(self, req_id, timeout):
        deadline = time.monotonic() + timeout
        while True:
            text = self._read_line(deadline)
            if text is None:
                break
            if not text:
                continue

            event = _as_event(text)
            if event is not None:
                # Arrived while waiting for a reply: keep it for next_event().
                self._events.append(event)
                continue

            reply = _as_frame(text)
            if reply is None:
                # Log output, or a reply to somebody else's request. Keep it —
                # `alurix-lamp --verbose` and `monitor` both surface it.
                self.log_lines.append(text)
                continue

            if reply.get("id") != req_id:
                # A stale reply from a previous, timed-out request. Drop it
                # rather than mis-attributing it to this one.
                continue

            status = reply.get("status", 0)
            if "error" in reply:
                return status, {"error": reply["error"]}
            return status, reply.get("body")

        raise LampError(
            f"No reply to request {req_id} within {timeout:.1f}s. If the lamp "
            "has just booted, wait_ready() retries for you."
        )

    def wait_ready(self, timeout=10.0, interval=0.25, attempt_timeout=1.0):
        """Poll ``GET /api/info`` until the API answers.

        The API starts a little after the device does, and a request that
        arrives before it is up gets no reply at all. Retrying is the
        documented way in.

        `interval` is the gap BETWEEN attempts; `attempt_timeout` is how long
        each one waits for a reply. Conflating the two makes every attempt
        time out before the lamp — which answers in single-digit
        milliseconds when it is up and not at all when it is not — has any
        chance to reply.
        """
        deadline = time.monotonic() + timeout
        last = None
        while time.monotonic() < deadline:
            remaining = deadline - time.monotonic()
            try:
                status, body = self.request(
                    "GET", "/api/info",
                    timeout=max(0.05, min(attempt_timeout, remaining)))
                if status == 200:
                    return body
            except LampError as exc:
                last = exc
            time.sleep(interval)
        raise LampError(f"Lamp did not answer within {timeout:.0f}s ({last})")

    def read_logs(self, duration=1.0):
        """Collect non-frame lines for `duration` seconds."""
        lines = []
        deadline = time.monotonic() + duration
        while True:
            text = self._read_line(deadline)
            if text is None:
                break
            if not text:
                continue
            event = _as_event(text)
            if event is not None:
                self._events.append(event)
            elif _as_frame(text) is None:
                lines.append(text)
        return lines


def _as_frame(text):
    """Return the decoded frame, or None if this line is not one.

    A frame is a JSON object carrying ``status``. The ``{`` check first is not
    just an optimisation: it keeps json.loads() away from log lines, which are
    the overwhelming majority of what arrives on this stream.
    """
    if not text.startswith("{"):
        return None
    try:
        obj = json.loads(text)
    except ValueError:
        return None
    if isinstance(obj, dict) and "status" in obj:
        return obj
    return None


def _as_event(text):
    """Return the decoded event frame, or None if this line is not one.

    An event is a JSON object carrying ``event`` (API reference §5.9). It has
    no ``status``, so :func:`_as_frame` never mistakes it for a reply.
    """
    if not text.startswith("{"):
        return None
    try:
        obj = json.loads(text)
    except ValueError:
        return None
    if isinstance(obj, dict) and "event" in obj and "status" not in obj:
        return obj
    return None
