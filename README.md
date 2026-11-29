# Alurix Smart Lamp Kit — Firmware

Open-source firmware for the **Alurix Smart Lamp Kit**, an ESP32-C6 LED lamp
development board designed as a drop-in replacement for the Bambu Lab LED Lamp
Kit-001: 11 SK6812 RGBW LEDs, Wi-Fi or Zigbee 3.0 control, and a built-in
captive setup portal.

If you just want to install official prebuilt firmware on a board without
building from source, use the web flasher at [flash.alurix.io](https://flash.alurix.io)
or the lamp's built-in over-the-air updater.

**License: GPL-3.0-only** — see [COPYING](COPYING), which covers the entire
repository. C/C++, Python, shell, and YAML source files also carry
`SPDX-License-Identifier: GPL-3.0-only` headers.

## How the four firmwares work together

All four firmwares share one 4 MB flash layout defined in
[firmware/partitions_unified.csv](firmware/partitions_unified.csv): a permanent
`factory` partition that holds **Setup Portal**, plus two symmetric runtime OTA
slots (`ota_0` and `ota_1`) that hold your active firmware and receive
over-the-air updates. Every binary size limit is resolved from that partition
table at build time by `firmware/scripts/partition_size.py`.

On first boot—or after a factory reset (holding the user button for 10
seconds)—the lamp boots **Setup Portal** and opens a Wi-Fi setup network named
`Alurix-XXXX`. From the setup page you choose which runtime firmware to run,
enter Wi-Fi credentials if needed, pick an enclosure thermal profile, and
switch into that firmware. Setup Portal stays in the `factory` partition as a
permanent recovery image.

| Firmware | Directory | Role |
|---|---|---|
| **Setup Portal** | `firmware/setup-portal/` | Permanent `factory`-partition onboarding and recovery image: captive setup page, Wi-Fi provisioning, enclosure thermal profile, and runtime firmware selection |
| **Local Wi-Fi Control** | `firmware/custom-wifi/` | Standalone Wi-Fi firmware with a built-in web interface, local HTTP REST API, USB Serial API, lighting effects engine, presets, thermal protection, and OTA updates |
| **ESPHome** | `firmware/esphome/` | ESPHome firmware for native Home Assistant integration over the ESPHome API, with matching effects, thermal protection, and OTA updates; see [firmware/esphome/README.md](firmware/esphome/README.md) |
| **Zigbee** | `firmware/zigbee/` | Zigbee 3.0 router and Home Automation Color Dimmable Light (On/Off, Level, Color, Scenes, Groups, Identify, PCB temperature sensor, and Zigbee OTA); tested with Home Assistant ZHA and Zigbee2MQTT—see [upstream/README.md](upstream/README.md) |

## Repository layout

In addition to the four firmware directories above, this repository includes
the shared component, host tests, and supporting tools needed to build and use
the firmware:

| Path | Purpose |
|---|---|
| `firmware/shared/` | Shared ESP-IDF component: effects engine, color math, thermal protection, button handling, NVS and GPIO contracts (`lamp_nvs.h`, `lamp_gpio.h`), and the OTA download engine |
| `firmware/tools/usb-api/` | Reference Python client and `alurix-lamp` CLI for controlling Local Wi-Fi Control over USB serial; see [firmware/tools/usb-api/README.md](firmware/tools/usb-api/README.md) |
| `firmware/scripts/` | Build and packaging scripts: Git version injection (`set_version.py`, `esphome_project_version.py`), partition-size checks (`partition_size.py`, `check_size.py`), rollback bootloader and flash-bundle assembly (`build_managed_bootloader.py`, `compose_bundle.py`), and Zigbee `.ota` packaging (`build_zigbee_ota.py`) |
| `firmware/partitions_unified.csv` | Canonical 4 MB flash partition table |
| `firmware/tests/host/` | Host unit tests (Unity C suites and Python contract suites) that run without hardware |
| `upstream/` | Zigbee2MQTT external converter (`zigbee2mqtt/alurix_lamp.js`) and Home Assistant ZHA cluster notes; see [upstream/README.md](upstream/README.md) |

## Building from source

### Prerequisites

| Tool | Version | Notes |
|---|---|---|
| Python | 3.11 to 3.13 | PlatformIO fails on a fresh install under Python 3.14. Built and tested on Python 3.13. |
| [PlatformIO Core](https://docs.platformio.org/en/latest/core/installation/index.html) | current | Installs the pinned ESP-IDF toolchain on first build. Needs `pip` in its Python environment. |
| [ESPHome](https://esphome.io/guides/installing_esphome.html) | `esphome<2026.7` | ESPHome 2026.7 and later do not compile this firmware; `build.sh` refuses them. |
| CMake, Make, and a C compiler | CMake 3.14+ | Host unit tests only (CMake fetches Unity and cJSON on first run). |

Create a virtual environment and install the firmware toolchains:

```sh
python3.13 -m venv .venv && . .venv/bin/activate
pip install platformio 'esphome<2026.7'
```

> **Note:** Do not run a PlatformIO build and an ESPHome build at the same
> time—they share a toolchain directory.

### PlatformIO firmwares (Setup Portal, Local Wi-Fi Control, Zigbee)

```sh
cd firmware/setup-portal   # or firmware/custom-wifi, firmware/zigbee
pio run
```

Each build writes `firmware.bin` to `.pio/build/esp32-c6-devkitc-1/` and checks
its size against `firmware/partitions_unified.csv`.

Direct `pio run -t upload` is intentionally blocked for `custom-wifi` and
`zigbee`: their `platformio.ini` files reference build-only single-slot
partition CSVs for size checking, so a direct PlatformIO upload would overwrite
the unified partition table at `0x8000`. To flash your own build over USB, see
[Flashing your own build](#flashing-your-own-build) below.

### ESPHome firmware

```sh
cd firmware/esphome
./build.sh
```

Always use `./build.sh` instead of calling `esphome compile` directly—it checks
the ESPHome version cap, derives the firmware version from Git tags, ensures
the CA bundle matches `firmware/shared/certs/alurix_ca_bundle.pem`, applies the
required `CMakeLists.txt` patch, and compiles the image. See
[firmware/esphome/README.md](firmware/esphome/README.md) for details and
flashing instructions.

### Flashing your own build

With the virtual environment above active (`esptool` is installed with
`'esphome<2026.7'`), build Setup Portal (for the bootloader and unified
partition table) plus any runtime firmware you want to flash:

```sh
(cd firmware/setup-portal && pio run)   # produces bootloader.bin, partitions.bin (the unified table), firmware.bin
(cd firmware/custom-wifi && pio run)    # or firmware/zigbee; for ESPHome: cd firmware/esphome && ./build.sh
```

PlatformIO outputs are in `<firmware dir>/.pio/build/esp32-c6-devkitc-1/`. The
ESPHome image is
`firmware/esphome/.esphome/build/alurix-smart-lamp-kit/.pioenvs/alurix-smart-lamp-kit/firmware.bin`.

Run the commands below from `firmware/` with `PORT` set to your board's USB
serial port and `B=.pio/build/esp32-c6-devkitc-1`:

**Factory image (Setup Portal only):**

```sh
esptool --chip esp32c6 --port $PORT --baud 460800 write-flash --erase-all   0x0 setup-portal/$B/bootloader.bin 0x8000 setup-portal/$B/partitions.bin 0x10000 setup-portal/$B/firmware.bin
```

`--erase-all` erases the whole flash, including saved settings. On reboot, the
board starts Setup Portal and opens the `Alurix-XXXX` setup network.

**Setup Portal plus your own runtime firmware, booting straight into it:**

```sh
esptool --chip esp32c6 --port $PORT --baud 460800 write-flash --erase-all   0x0 setup-portal/$B/bootloader.bin 0x8000 setup-portal/$B/partitions.bin   0x10000 setup-portal/$B/firmware.bin 0x110000 custom-wifi/$B/firmware.bin
export IDF_PATH="${PLATFORMIO_CORE_DIR:-$HOME/.platformio}/packages/framework-espidf"
python $IDF_PATH/components/app_update/otatool.py --port $PORT switch_ota_partition --slot 0
```

- **Slot offsets:** Flash Local Wi-Fi Control or ESPHome at `0x110000` and
  select it with `--slot 0`; flash Zigbee at `0x250000` and select it with
  `--slot 1`.
- **Boot selection:** Without the `otatool.py` step the board boots Setup
  Portal, because the boot selection (`otadata`) is empty; you can start the
  runtime firmware from the setup page instead. `otatool.py` fails with
  `ModuleNotFoundError: No module named 'parttool'` unless `IDF_PATH` is set as
  shown.
- **Updating an existing layout:** On a board that already has this partition
  layout, write only the new runtime image at its offset (without
  `--erase-all`) and run the `otatool.py` command. For Setup Portal alone,
  `pio run -t upload` in `firmware/setup-portal/` works without erasing saved
  settings or the other slots.

### Host unit tests

```sh
cd firmware/tests/host
make test
```

This builds and runs the Unity C test suites and the self-contained Python
contract suites on your machine—no lamp hardware is required.

### Version strings

Firmware versions are never hardcoded in source files. Build scripts
(`firmware/scripts/set_version.py` and `firmware/scripts/esphome_project_version.py`)
derive each firmware's version at build time using `git describe` against its
own tag prefix:

- `smartlamp-portal-v*` — Setup Portal
- `smartlamp-wifi-v*` — Local Wi-Fi Control
- `smartlamp-esphome-v*` — ESPHome
- `smartlamp-zigbee-v*` — Zigbee

On a tagged commit, PlatformIO builds report `vX.Y.Z` and ESPHome builds report
`X.Y.Z` (matching its update manifest). Commits past a tag append
`-N-g<hash>`, and uncommitted edits append `-dirty`. On a checkout without
those tags—including a fresh clone made before release tags are pushed or a
shallow clone without tags—builds report the bare commit hash instead of a
`vX.Y.Z` version. That is expected; official release builds are made from
clean, tagged commits.

## Getting help, security, and contributing

- **Bug reports and feature requests:** Open a GitHub issue using the provided
  templates, and include the firmware name and version.
- **Security vulnerabilities:** Do **not** open a public issue. Follow
  [SECURITY.md](SECURITY.md) and email **support@alurix.io** with "Security" in
  the subject line. Read [SECURITY.md](SECURITY.md) before putting a lamp on
  your network—it also documents intentional design choices, including the open
  `Alurix-XXXX` setup network, lack of local-network authentication, and
  unsigned, unencrypted flash so owners can always install custom builds.
- **Orders and hardware support:** Email **support@alurix.io** for help with an
  order or hardware rather than firmware source code.
- **Contributing:** Read [CONTRIBUTING.md](CONTRIBUTING.md) before opening a
  pull request. Every commit requires a Developer Certificate of Origin
  (`git commit -s`) sign-off.

### How this repository is published

This repository is a **one-way snapshot mirror** of the firmware tree from a
private development repository (which also holds unpublished hardware designs,
internal tooling, and infrastructure). Each snapshot commit replaces the tree
wholesale; [EXPORT_MANIFEST.json](EXPORT_MANIFEST.json) records the source
commit (`35a7da01cc2274ddc1e14c28f262fe2906c41d2e` for this snapshot) and a SHA-256 hash for every file.

Issues and pull requests are welcome. Pull requests are not merged directly on
GitHub—accepted changes are imported into the development repository via
`git cherry-pick` (preserving your Git authorship), tested on hardware, and
published here in a later snapshot. Source comments occasionally reference
internal `BUG-NNN` tracking numbers or `docs/` paths from the private
repository; you do not need those references to build, test, or modify the
firmware.

## License, third-party notices, and trademarks

- **License:** This repository is licensed under **GPL-3.0-only**—see
  [COPYING](COPYING), which covers the entire repository. C/C++, Python, shell,
  and YAML source files also carry `SPDX-License-Identifier: GPL-3.0-only`
  headers.
- **Third-party code:** [THIRD_PARTY_NOTICES](THIRD_PARTY_NOTICES) lists the
  ESP-IDF components, libraries, fonts, root certificates, and test frameworks
  this firmware builds on, along with their licenses and upstream sources.
- **Trademarks:** "Alurix" and the Alurix logo are
  **not** licensed under the GPL. You may build, modify, and redistribute this
  firmware under GPL-3.0-only, but you may not use the Alurix name or branding
  to identify your builds (GPLv3 §7(e)). Alurix is not affiliated with or
  endorsed by Bambu Lab; Bambu Lab is a trademark of its owner.
