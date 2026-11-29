# alurix-usb — Control Your Lamp Over USB

Reference Python client and CLI (`alurix-lamp`) for the Alurix Smart Lamp Kit's **USB Serial API** (served by the Local Wi-Fi Control firmware in `firmware/custom-wifi/`).

The lamp exposes the same REST API over USB that it serves over HTTP—the same routes, methods, request/response bodies, and handler status codes and error messages (defined in `firmware/custom-wifi/src/api_core.c`), wrapped in a single-line JSON envelope. (`GET /api/coredump` and `DELETE /api/coredump` are HTTP-only and return `405` over USB; envelope-parsing errors and query strings also differ slightly—see §5.4 of the API reference.) The full API reference, covering every endpoint and the USB serial transport, is at https://alurix.io/pages/local-wifi-api.

USB requires no Wi-Fi setup, no network discovery, and no extra drivers on macOS, Linux, or Windows 10+. Plug the lamp into a computer or Raspberry Pi and it enumerates as a standard USB CDC serial port with single-digit-millisecond round-trip latency—ideal for desktop automation, build-status indicators, or host-driven animations.

## Installation

Requires **Python 3.9 or later** and `pyserial>=3.5`. From this directory (`firmware/tools/usb-api/`):

```bash
pip install -e .
```

(`pip install -e .` installs `pyserial` automatically; you can also run `pip install pyserial` beforehand.)

## Command-line usage

```bash
alurix-lamp ports                          # List attached ESP32 USB Serial/JTAG ports
alurix-lamp info                           # Firmware and device info
alurix-lamp state --on --brightness 128
alurix-lamp state --color 255,80,0
alurix-lamp state --mireds 333 --transition 1000
alurix-lamp presets activate 3
alurix-lamp pixels 255,0,0 0,255,0 0,0,255
alurix-lamp notify set --color 255,0,0 --effect pulse --duration 3000
alurix-lamp raw POST /api/state '{"on": false}'
alurix-lamp monitor                        # Stream device log lines
alurix-lamp events state thermal           # Stream change events (one JSON object per line)
```

- The response JSON body is printed to stdout.
- Pass `--verbose` to print device log lines received while waiting to stderr.
- Pass `--port <device>` when multiple ESP32 USB Serial/JTAG boards are attached.
- **Exit codes:** `0` for a 2xx API response, `1` for a non-2xx API response (or when `ports` finds no device), and `2` for transport, port-selection, or invalid-JSON errors.

```bash
alurix-lamp state --on > /dev/null || echo "Lamp rejected the command"
```

## Python library

```python
from alurix_usb import LampSerial

with LampSerial() as lamp:
    lamp.wait_ready()  # Wait for the API if the lamp just booted
    status, info = lamp.request("GET", "/api/info")
    print(info["firmware_version"])

    lamp.request("POST", "/api/state", {"brightness": 64, "color": [255, 80, 0, 0]})
```

`request()` returns `(status, body)`. On error responses, `body` uses the same `{"error": "..."}` structure as the HTTP API, so error handling works identically across both transports.

### Streaming animations

Round-trip latency over USB is a few milliseconds (measured at 5.1 ms median, 5.5 ms p95 over 300 consecutive requests on a Rev B board), fast enough to drive smooth frame updates from the host:

```python
import time
from alurix_usb import LampSerial

with LampSerial() as lamp:
    lamp.wait_ready()
    for i in range(300):
        lamp.request(
            "POST",
            "/api/pixels",
            {"pixels": [[(i * 8) % 256, 0, 0, 0]] * 11},
        )
        time.sleep(1 / 30)
```

### Subscribing to change events

Instead of polling `GET /api/state`, hold the serial connection open and subscribe to unsolicited `state`, `thermal`, and `boot` events:

```python
from alurix_usb import LampSerial

with LampSerial() as lamp:
    lamp.wait_ready()
    status, body = lamp.subscribe(["state", "thermal", "boot"])
    seq = body["seq"]
    while True:
        ev = lamp.next_event(timeout=5.0)
        if ev is None:
            continue
        if ev["seq"] != seq + 1:
            print("missed", ev["seq"] - seq - 1, "event(s)")
        seq = ev["seq"]
        print(ev["event"], ev["data"])
```

Immediately after subscribing, the lamp sends a baseline snapshot (`boot`, then the current `state` and `thermal`). Any events that arrive while `request()` is waiting for a reply are queued in order for subsequent `next_event()` calls. If the lamp cannot deliver an event (for example, if the host closes the port or stops reading), it ends the subscription automatically; subscribe again after reconnecting.

## Wire protocol and framing rules

If you are implementing your own client in another language, keep these rules in mind—the USB serial stream carries both API frames and ESP-IDF log output:

- **Identifying frames:** Any line starting with `{` that parses as a JSON object containing a `status` field is a reply frame; one containing an `event` field (without `status`) is a subscribed event frame. All other lines—including the ESP-IDF boot banner—are log output. The firmware synchronizes log writes so a normal log line never splits a frame.
- **Sending requests:** Only lines beginning with `{` are routed to the JSON API parser. Other lines are treated as console input (and ignored if unrecognized), so non-JSON probes such as `AT` commands do not generate error frames. A line that starts with `{` but is not valid JSON returns a `400` error envelope.
- **Request correlation:** Match replies using the optional `id` field (integer or string, echoed verbatim or `null` if omitted) rather than arrival order.
- **Flush on open:** Discard buffered serial input immediately after opening the port, as it may contain stale output from a prior session.
- **Startup retries:** After a reboot, poll `GET /api/info` every 250 ms for up to 10 seconds (`wait_ready()` does this). Requests sent before the USB API starts receive no reply.
- **Maximum line length:** Requests longer than 1024 bytes (default `CONFIG_SMARTLAMP_USB_API_MAX_LINE`) return a `400` error (`Line too long`) and the remainder of the line is discarded to the next newline so the stream resynchronizes.
- **DTR/RTS handling:** Never toggle DTR or RTS after opening the port, because the ESP32-C6 USB Serial/JTAG controller watches transitions on those lines for bootloader reset sequences. How you open the port depends on the operating system (see `alurix_usb/client.py`): on Linux, leaving DTR/RTS asserted holds the chip in reset, so `LampSerial` opens the port with both set to `False`; on macOS, a plain open leaves the lamp running while explicitly de-asserting DTR/RTS triggers a reset.

## Platform notes

### Linux

- **Opening the port reboots the lamp.** The Linux kernel raises DTR/RTS inside `open()` before userspace code runs, which triggers the ESP32-C6 reset lines. Neither clearing `HUPCL` nor holding a secondary file descriptor prevents this. **Open the port once and keep it open**—use `LampSerial` in a long-lived process rather than invoking `alurix-lamp` repeatedly in a shell loop, and call `wait_ready()` after connecting. macOS and Windows do not reboot on open.
- **Serial port permissions:** Add your user to the `dialout` group, then log out and back in:

  ```bash
  sudo usermod -aG dialout "$USER"
  ```

- **ModemManager:** On some distributions, `ModemManager` probes new `ttyACM*` devices with `AT` commands. Because the firmware ignores non-`{` lines and `LampSerial` flushes buffered input on open, these probes are harmless, though you can stop the service if you prefer:

  ```bash
  sudo systemctl stop ModemManager
  ```

### macOS

The board appears as `/dev/cu.usbmodem*`. Always use the `cu.*` device rather than `tty.*`—opening `tty.*` blocks waiting for carrier detect.

### Windows

The board appears as a standard `COMn` port with no extra driver required on Windows 10 or later. Windows has not been part of the automated hardware validation matrix for this release; `pyserial` handles the platform differences, and bug reports for any port-naming issues are welcome.

## USB power budget

Driving all 11 SK6812 RGBW LEDs at full white alongside the radio can exceed a computer's or single-board computer's USB current limit. For example, a Raspberry Pi 4 shares roughly 1.2 A across all USB ports, and a Raspberry Pi 5 limits USB peripheral current to 600 mA unless it detects a 5 A power supply.

When powering the lamp directly from a host USB port instead of a dedicated power supply, keep `brightness` at or below `64`, or connect through a powered USB hub.

## License

**GPL-3.0-only**, matching the firmware it controls.
