# Zigbee Ecosystem Files (`upstream/`)

This directory holds device-recognition files and integration notes for Zigbee2MQTT and Home Assistant ZHA.

| Component | Target project | Status |
|---|---|---|
| `zigbee2mqtt/alurix_lamp.js` | [Koenkk/zigbee-herdsman-converters](https://github.com/Koenkk/zigbee-herdsman-converters) (`src/devices/`) | External converter for Zigbee2MQTT (destined for upstream submission): light with XY/HS color and 153–333 mired CT, Identify, PCB temperature sensor, and `ota: true` |
| *(No ZHA quirk)* | [zigpy/zha-device-handlers](https://github.com/zigpy/zha-device-handlers) | Not required—see the cluster analysis below |

## Firmware identity constants

The Zigbee converter repeats the exact identity advertised by the Zigbee firmware (`firmware/zigbee/src/zb_identity.h`, `firmware/zigbee/src/main.c`, and `firmware/shared/include/color_math.h`):

- **Model ID:** `Alurix-Lamp-01`
- **Manufacturer name:** `Alurix`
- **OTA manufacturer code:** `0xFA2C`
- **OTA image type:** `0x1010`
- **Color temperature range:** `153–333` mireds (`6500 K–3000 K`)

## Using the Zigbee2MQTT external converter

Until `alurix_lamp.js` is merged into `zigbee-herdsman-converters`, you can load it directly in Zigbee2MQTT 2.x as an external converter:

1. Copy `zigbee2mqtt/alurix_lamp.js` into the `external_converters/` folder inside your Zigbee2MQTT data directory (create the directory if it does not exist), for example:
   `/opt/zigbee2mqtt/data/external_converters/alurix_lamp.js`

   Zigbee2MQTT 2.x auto-loads every file placed in `external_converters/` (the top-level `external_converters:` YAML list was removed in Zigbee2MQTT 2.0).

2. If you run **Zigbee2MQTT 2.11 or newer**, external JavaScript loading is disabled by default. Enable it in `configuration.yaml`:

   ```yaml
   advanced:
     enable_external_js: true
   ```

3. Restart Zigbee2MQTT and pair (or re-pair) the lamp. It will appear as **Alurix Smart Lamp Kit** with light, identify, and PCB temperature entities.

   *(Zigbee2MQTT 1.x only: place `alurix_lamp.js` beside `configuration.yaml` and list it under a top-level `external_converters:` key.)*

4. **Enable over-the-air updates (before upstream OTA index merge):** Add Alurix's OTA index to `configuration.yaml`:

   ```yaml
   ota:
     zigbee_ota_override_index_location: https://ota.alurix.io/zigbee/index.json
   ```

   Zigbee2MQTT automatically matches entries using the manufacturer code (`0xFA2C`), image type (`0x1010`), and firmware version reported by the lamp's OTA Upgrade cluster—no per-device configuration is required.

Once the converter is merged into `Koenkk/zigbee-herdsman-converters`, steps 1 and 2 will no longer be needed. Once the OTA entry is merged into `Koenkk/zigbee-OTA`, step 4 will no longer be needed either.

## Why no ZHA quirk is needed

**No zha-device-handlers quirk is needed** for Home Assistant ZHA.

ZHA quirks exist to work around devices that deviate from the Zigbee Cluster Library (ZCL) specification (for example, manufacturer-specific attributes or non-standard clusters). The Alurix Zigbee firmware (`firmware/zigbee/src/main.c`, `zigbee_create_endpoint()`) builds on ESP-Zigbee-SDK's standard Home Automation *Color Dimmable Light* endpoint and uses standard clusters throughout:

| Cluster | Firmware implementation | ZHA support |
|---|---|---|
| Basic (`0x0000`) | Standard attributes plus `SWBuildID` | Native |
| Identify (`0x0003`), Groups (`0x0004`), Scenes (`0x0005`) | Standard | Native |
| On/Off (`0x0006`) | Standard plus `StartUpOnOff` (`0x4003`) | Native |
| Level Control (`0x0008`) | Standard | Native |
| Color Control (`0x0300`) | Standard `ColorCapabilities` `0x19` (HS + XY + CT) and physical CT limits (`153–333` mireds) | Native (ZHA reads capabilities and mired limits directly) |
| Temperature Measurement (`0x0402`) | Standard server reporting PCB temperature | Native temperature sensor |
| OTA Upgrade (`0x0019`, client) | Standard client variable set | Native (`zigpy` matches images by manufacturer code and image type) |

The firmware exposes no manufacturer-specific clusters or attributes—the enclosure thermal profile is chosen during setup and read from NVS rather than exposed over Basic. ZHA automatically provides light control (brightness, XY/HS color, and clamped color temperature), Identify, PCB temperature sensing, and OTA updates with no custom quirk.

If a future firmware release introduces any manufacturer-specific cluster or attribute, a corresponding quirk would be needed at that time.

## Automated checks

`firmware/tests/host/test_upstream_files.py` verifies that `zigbee2mqtt/alurix_lamp.js` is valid ESM JavaScript and that its model identifier, manufacturer name, color modes, OTA setting, and color-temperature mired range match the firmware source.
