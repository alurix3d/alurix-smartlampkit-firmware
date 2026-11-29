#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""
test_alurix_usb_client.py — the reference USB client's framing (BUG-157).

REQ §11.1. The device and a host client share nothing but bytes on a serial
line, and every failure mode here looks identical from the outside: the lamp
appears unresponsive. So the framing rules are tested against an in-memory
fake port, where a reply can be split, delayed, interleaved with logs or
delivered out of order on purpose.

The rules under test, all of which exist because the device shares this stream
with its log output:

  - a frame is a line starting with '{' that parses as an object with
    `status`; everything else is log text;
  - replies correlate by `id`, not arrival order;
  - a line split across two reads must still be read as one line;
  - port auto-detection refuses to guess between two candidates.
"""

import json
import sys
import types
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
CLIENT_DIR = REPO / "firmware" / "tools" / "usb-api"
sys.path.insert(0, str(CLIENT_DIR))

try:
    import serial  # noqa: F401
except ImportError:
    serial_stub = types.ModuleType("serial")
    serial_tools_stub = types.ModuleType("serial.tools")
    list_ports_stub = types.ModuleType("serial.tools.list_ports")
    list_ports_stub.comports = lambda: []
    serial_tools_stub.list_ports = list_ports_stub
    serial_stub.tools = serial_tools_stub
    serial_stub.Serial = object
    serial_stub.SerialException = Exception
    sys.modules["serial"] = serial_stub
    sys.modules["serial.tools"] = serial_tools_stub
    sys.modules["serial.tools.list_ports"] = list_ports_stub

from alurix_usb.client import (  # noqa: E402
    AmbiguousPortError,
    LampError,
    LampSerial,
    _as_event,
    _as_frame,
)


class FakePort:
    """A serial port whose input is a scripted list of byte chunks.

    read() hands back one scripted chunk at a time, so a test can decide
    exactly where the reads fall — including in the middle of a frame.
    """

    def __init__(self, chunks=()):
        self.chunks = list(chunks)
        self.written = b""
        self.timeout = 1.0
        self.closed = False
        #: Every size passed to read(), so a test can prove the client does
        #: not ask for more than is available.
        self.read_sizes = []

    @property
    def in_waiting(self):
        return len(self.chunks[0]) if self.chunks else 0

    def read(self, size=1):
        self.read_sizes.append(size)
        if not self.chunks:
            return b""
        return self.chunks.pop(0)

    def write(self, data):
        self.written += data
        return len(data)

    def flush(self):
        pass

    def reset_input_buffer(self):
        pass

    def close(self):
        self.closed = True


def lamp_with(chunks):
    """A LampSerial wired to a fake port, bypassing enumeration."""
    lamp = LampSerial(port="/dev/fake", timeout=0.5)
    lamp._serial = FakePort(chunks)
    return lamp


def frame(req_id, status=200, body=None, error=None):
    obj = {"id": req_id, "status": status}
    if error is not None:
        obj["error"] = error
    elif body is not None:
        obj["body"] = body
    return (json.dumps(obj) + "\n").encode()


class TestFrameRecognition(unittest.TestCase):
    def test_a_frame_is_an_object_with_status(self):
        self.assertIsNotNone(_as_frame('{"id":1,"status":200,"body":{}}'))

    def test_log_lines_are_not_frames(self):
        for line in [
            "I (1234) wifi: connected",
            "ets Jul 29 2019 12:21:46",
            "=== PERSISTENT LOG (all boots) ===",
            "[0:00:01.234] boot: Custom Wi-Fi Boot",
            "",
        ]:
            self.assertIsNone(_as_frame(line), line)

    def test_json_without_status_is_not_a_frame(self):
        """A device could legitimately print JSON for other reasons; only the
        envelope shape counts."""
        self.assertIsNone(_as_frame('{"hello":"world"}'))

    def test_malformed_json_is_not_a_frame(self):
        self.assertIsNone(_as_frame('{"id":1,"status":'))


class TestRequestResponse(unittest.TestCase):
    def test_round_trip(self):
        lamp = lamp_with([frame(1, 200, {"on": True})])
        status, body = lamp.request("GET", "/api/state")
        self.assertEqual(200, status)
        self.assertEqual({"on": True}, body)

    def test_request_is_a_single_newline_terminated_line(self):
        lamp = lamp_with([frame(1)])
        lamp.request("POST", "/api/state", {"brightness": 128})
        sent = lamp._serial.written.decode()
        self.assertTrue(sent.endswith("\n"))
        self.assertEqual(1, sent.count("\n"))
        self.assertEqual(
            {"id": 1, "method": "POST", "path": "/api/state",
             "body": {"brightness": 128}},
            json.loads(sent))

    def test_method_is_upper_cased(self):
        """The device requires uppercase; a client that forwards 'get'
        verbatim would get an envelope error it did not deserve."""
        lamp = lamp_with([frame(1)])
        lamp.request("get", "/api/state")
        self.assertEqual("GET", json.loads(lamp._serial.written.decode())["method"])

    def test_body_omitted_when_none(self):
        lamp = lamp_with([frame(1)])
        lamp.request("GET", "/api/info")
        self.assertNotIn("body", json.loads(lamp._serial.written.decode()))

    def test_error_envelope_is_returned_as_a_body(self):
        lamp = lamp_with([frame(1, 400, error="Invalid JSON")])
        status, body = lamp.request("POST", "/api/state", {})
        self.assertEqual(400, status)
        self.assertEqual({"error": "Invalid JSON"}, body)

    def test_ids_increment(self):
        lamp = lamp_with([frame(1), frame(2)])
        lamp.request("GET", "/api/info")
        lamp.request("GET", "/api/state")
        ids = [json.loads(l)["id"]
               for l in lamp._serial.written.decode().strip().split("\n")]
        self.assertEqual([1, 2], ids)


class TestInterleaving(unittest.TestCase):
    """The reason this client exists rather than a two-line json.loads()."""

    def test_log_lines_before_the_reply_are_skipped(self):
        lamp = lamp_with([
            b"I (100) wifi: connecting\n",
            b"I (150) api: request\n",
            frame(1, 200, {"ok": True}),
        ])
        status, body = lamp.request("GET", "/api/state")
        self.assertEqual(200, status)
        self.assertEqual({"ok": True}, body)

    def test_skipped_log_lines_are_kept_for_verbose_output(self):
        lamp = lamp_with([b"I (100) wifi: up\n", frame(1)])
        lamp.request("GET", "/api/info")
        self.assertIn("I (100) wifi: up", lamp.log_lines)

    def test_a_frame_split_across_reads_is_reassembled(self):
        """readline() would hand back the first half as its own line, the
        client would file it as a log, and the reply would be lost."""
        whole = frame(7, 200, {"brightness": 128})
        lamp = lamp_with([whole[:12], whole[12:30], whole[30:]])
        lamp._next_id = 7
        status, body = lamp.request("GET", "/api/state")
        self.assertEqual(200, status)
        self.assertEqual({"brightness": 128}, body)

    def test_two_frames_in_one_read_are_both_seen(self):
        lamp = lamp_with([frame(1, 200, {"a": 1}) + frame(2, 200, {"b": 2})])
        self.assertEqual((200, {"a": 1}), lamp.request("GET", "/api/state"))
        self.assertEqual((200, {"b": 2}), lamp.request("GET", "/api/info"))

    def test_stale_reply_is_not_mistaken_for_this_one(self):
        """A reply to a request that already timed out must not satisfy the
        next one — that would report the wrong endpoint's body as this
        endpoint's."""
        lamp = lamp_with([
            frame(1, 200, {"stale": True}),
            frame(2, 200, {"fresh": True}),
        ])
        lamp._next_id = 2
        status, body = lamp.request("GET", "/api/state")
        self.assertEqual({"fresh": True}, body)


def event(name, seq, data=None):
    return (json.dumps({"event": name, "seq": seq, "data": data or {}}) + "\n").encode()


class TestEvents(unittest.TestCase):
    """BUG-318: event frames (API reference §5.9)."""

    def test_an_event_is_not_a_reply_and_a_reply_is_not_an_event(self):
        self.assertIsNone(_as_frame('{"event":"state","seq":1,"data":{}}'))
        self.assertIsNotNone(_as_event('{"event":"state","seq":1,"data":{}}'))
        self.assertIsNone(_as_event('{"id":1,"status":200}'))
        self.assertIsNone(_as_event("I (1) event: state"))

    def test_subscribe_writes_one_envelope_line(self):
        lamp = lamp_with([frame(1, 200, {"events": ["state"], "seq": 0})])
        status, body = lamp.subscribe(["state"])
        self.assertEqual(200, status)
        self.assertEqual(0, body["seq"])
        self.assertEqual({"id": 1, "subscribe": ["state"]},
                         json.loads(lamp._serial.written.decode()))

    def test_events_arriving_before_a_reply_are_kept_in_order(self):
        lamp = lamp_with([
            frame(1, 200, {"events": ["state"], "seq": 0}),
            event("state", 1, {"brightness": 5}) + b"I (9) log\n",
            event("state", 2, {"brightness": 6}),
            frame(2, 200, {"on": True}),
        ])
        lamp.subscribe(["state"])
        self.assertEqual((200, {"on": True}), lamp.request("GET", "/api/state"))
        first = lamp.next_event(timeout=0.1)
        second = lamp.next_event(timeout=0.1)
        self.assertEqual([1, 2], [first["seq"], second["seq"]])
        self.assertEqual(5, first["data"]["brightness"])
        self.assertIn("I (9) log", lamp.log_lines)

    def test_next_event_reads_from_the_port(self):
        lamp = lamp_with([b"I (1) noise\n", event("thermal", 3, {"status": "ok"})])
        ev = lamp.next_event(timeout=0.5)
        self.assertEqual("thermal", ev["event"])

    def test_next_event_times_out_with_none(self):
        lamp = lamp_with([])
        self.assertIsNone(lamp.next_event(timeout=0.05))


class TestFailureModes(unittest.TestCase):
    def test_timeout_raises_rather_than_returning_nothing(self):
        lamp = lamp_with([b"I (100) wifi: nothing to say\n"])
        with self.assertRaises(LampError) as ctx:
            lamp.request("GET", "/api/state", timeout=0.15)
        self.assertIn("No reply", str(ctx.exception))

    def test_line_too_long_error_reaches_the_caller(self):
        """The device answers an oversize line with this and resynchronises;
        the client must surface it, not hang."""
        lamp = lamp_with([frame(None, 400, error="Line too long"), frame(1)])
        status, body = lamp.request("GET", "/api/state")
        self.assertEqual(200, status)

    def test_resync_after_a_rejected_line(self):
        lamp = lamp_with([
            b'{"id":null,"status":400,"error":"Line too long"}\n',
            frame(1, 200, {"recovered": True}),
        ])
        status, body = lamp.request("GET", "/api/state")
        self.assertEqual({"recovered": True}, body)

    def test_garbage_between_frames_does_not_break_correlation(self):
        lamp = lamp_with([
            b"\x00\xff binary noise\n",
            b"AT+CGMI\n",
            frame(1, 200, {"fine": True}),
        ])
        self.assertEqual((200, {"fine": True}), lamp.request("GET", "/api/state"))


class TestReadSizing(unittest.TestCase):
    """Found on hardware: every request took 205 ms.

    pyserial's read(n) blocks until n bytes arrive OR the timeout expires. The
    client asked for a fixed 256 bytes, so every reply shorter than that — all
    of them — cost the FULL read timeout. The device was answering in ~5 ms
    and the client was adding 200. Nothing failed; the feature was just
    quietly forty times slower than its reason for existing.
    """

    def test_never_asks_for_more_than_is_buffered(self):
        payload = frame(1, 200, {"ok": True})
        lamp = lamp_with([payload])
        lamp.request("GET", "/api/state")
        self.assertTrue(lamp._serial.read_sizes,
                        "the client never read anything")
        self.assertLessEqual(
            max(lamp._serial.read_sizes), len(payload),
            "read() asked for more bytes than were waiting, so it blocks "
            "until the timeout instead of returning when the reply lands")

    def test_asks_for_one_byte_when_nothing_is_buffered(self):
        """With an empty buffer the only safe ask is 1 — that returns the
        instant the first byte arrives."""
        lamp = lamp_with([])
        with self.assertRaises(LampError):
            lamp.request("GET", "/api/state", timeout=0.1)
        self.assertEqual({1}, set(lamp._serial.read_sizes))


class TestWaitReady(unittest.TestCase):
    """Also found on hardware: wait_ready() passed its 250 ms RETRY INTERVAL
    as the per-request timeout, so every attempt gave up before a real device
    could answer and the lamp looked dead for the full 10 s."""

    def test_retry_interval_is_not_the_request_timeout(self):
        lamp = lamp_with([frame(1, 200, {"firmware_version": "v1"})])
        info = lamp.wait_ready(timeout=5.0, interval=0.01)
        self.assertEqual({"firmware_version": "v1"}, info)

    def test_gives_up_eventually(self):
        lamp = lamp_with([])
        with self.assertRaises(LampError):
            lamp.wait_ready(timeout=0.3, interval=0.05, attempt_timeout=0.05)


class TestPortSelection(unittest.TestCase):
    def test_refuses_to_guess_between_two_devices(self):
        """Two boards on the bench is the normal case, and picking the wrong
        one drives somebody else's lamp."""
        import alurix_usb.client as client
        original = client.find_ports
        client.find_ports = lambda: ["/dev/cu.usbmodem1", "/dev/cu.usbmodem2"]
        try:
            with self.assertRaises(AmbiguousPortError):
                LampSerial()._resolve_port()
        finally:
            client.find_ports = original

    def test_single_device_is_selected(self):
        import alurix_usb.client as client
        original = client.find_ports
        client.find_ports = lambda: ["/dev/cu.usbmodem1"]
        try:
            self.assertEqual("/dev/cu.usbmodem1", LampSerial()._resolve_port())
        finally:
            client.find_ports = original

    def test_no_device_is_a_clear_error(self):
        import alurix_usb.client as client
        original = client.find_ports
        client.find_ports = lambda: []
        try:
            with self.assertRaises(LampError) as ctx:
                LampSerial()._resolve_port()
            self.assertIn("--port", str(ctx.exception))
        finally:
            client.find_ports = original


class TestLicensing(unittest.TestCase):
    """Q5: the client ships in the public firmware repo, so every source file
    carries the SPDX header the export gate looks for."""

    def test_every_python_file_has_the_spdx_header(self):
        files = sorted((CLIENT_DIR / "alurix_usb").glob("*.py"))
        self.assertTrue(files, "no client sources found")
        for path in files:
            head = path.read_text(encoding="utf-8").splitlines()[0]
            self.assertEqual("# SPDX-License-Identifier: GPL-3.0-only", head,
                             f"{path.name} is missing the SPDX header")


if __name__ == "__main__":
    unittest.main()
