# Alurix Smart Lamp Kit — ESPHome Firmware

ESPHome firmware for the Alurix Smart Lamp Kit, providing native Home Assistant integration over the ESPHome API.

## Prerequisites

- **Python 3.11 to 3.13** (ESPHome and its PlatformIO toolchain do not build cleanly on a fresh Python 3.14 install).
- **[ESPHome CLI](https://esphome.io/guides/installing_esphome.html) `<2026.7`**:

  ```bash
  pip install 'esphome<2026.7'
  ```

  `alurix-smart-lamp-kit.yaml` requires ESPHome `2025.5.0` or newer, and ESPHome `2026.7` and later cannot compile this firmware. `./build.sh` checks the installed version and stops if it is out of range.
- **Home Assistant** with the ESPHome integration enabled.

## Building

Run the build script from this directory (`firmware/esphome/`):

```bash
./build.sh
```

Always use `./build.sh` instead of calling `esphome compile` directly. The script:

1. Verifies that the installed ESPHome version satisfies `esphome<2026.7`.
2. Derives the firmware version from Git tags via `../scripts/esphome_project_version.py` and passes it as the `project_version` substitution.
3. Ensures any cached CA bundle matches `firmware/shared/certs/alurix_ca_bundle.pem`.
4. Runs ESPHome code generation, copies this directory's `CMakeLists.txt` (which adds `REQUIRES driver esp_adc` needed by `lamp_adc_helper.h`) into `.esphome/build/alurix-smart-lamp-kit/src/CMakeLists.txt`, and compiles the final image.

On a fresh build tree, `./build.sh` prints a compile error about missing `esp_adc/adc_oneshot.h` on its first pass before copying `CMakeLists.txt` and succeeding on the second pass—that first error is expected.

Do not run `./build.sh` at the same time as a PlatformIO build (`pio run`) in another firmware directory—ESPHome and PlatformIO share the same toolchain directory.

## Flashing

Do **not** use `esphome upload` over USB. It writes ESPHome's own bootloader, ESPHome's default partition table at `0x8000`, and the app at `0x10000`, replacing the unified partition layout and erasing Setup Portal so the board can no longer factory-reset into the setup page.

On a board that already has the unified partition layout, flash the image from this directory (`firmware/esphome/`) with `PORT` set to your board's USB serial port:

```sh
esptool --chip esp32c6 --port $PORT write-flash 0x110000 .esphome/build/alurix-smart-lamp-kit/.pioenvs/alurix-smart-lamp-kit/firmware.bin
export IDF_PATH="${PLATFORMIO_CORE_DIR:-$HOME/.platformio}/packages/framework-espidf"
python $IDF_PATH/components/app_update/otatool.py --port $PORT switch_ota_partition --slot 0
```

`IDF_PATH` must be set as shown, or `otatool.py` fails with `ModuleNotFoundError: No module named 'parttool'`.

On a board that does not yet have the unified layout—or to recover a board already flashed with `esphome upload`—flash the factory image recipe in the root [README](../../README.md#flashing-your-own-build) first to restore the unified partition table and Setup Portal.

## Architecture notes

- **Effects:** Lighting effects are implemented directly in `alurix-smart-lamp-kit.yaml` as `addressable_lambda` C++ blocks, matching the shared C effects library.
- **Thermal management:** Temperature protection uses template entities, global state variables, and calculation scripts sharing the same 2-second sampling cadence and glitch-filtering logic as the other firmwares.

## License

This firmware is licensed under **GPL-3.0-only**. Because the YAML configuration and inline C++ lambdas compile into the ESPHome binary, they are part of that GPL-3.0-only work and are published here with it.
