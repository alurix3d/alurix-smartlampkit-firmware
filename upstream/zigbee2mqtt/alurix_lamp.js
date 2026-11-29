// Alurix Smart Lamp Kit — Zigbee2MQTT external converter (BUG-45)
//
// Device recognition for the zigbee firmware (firmware/zigbee/). Until this
// definition is merged upstream into Koenkk/zigbee-herdsman-converters
// (§3.4 rung 2, at open-source launch), beta testers load it as a Z2M
// external converter — see upstream/README.md for the one-line config.
//
// Every identity string below is what the firmware actually advertises
// (firmware/zigbee/src/zb_identity.h + main.c zigbee_create_endpoint):
//   - Basic ModelIdentifier:    "Alurix-Lamp-01"  (ALURIX_ZB_MODEL_IDENTIFIER)
//   - Basic ManufacturerName:   "Alurix"          (MANUFACTURER_NAME, main.c)
//   - Color capabilities 0x19:  HS (bit 0) + XY (bit 3) + CT (bit 4)
//   - CT range 153–333 mireds:  CT_MIRED_MIN/MAX (6500 K – 3000 K native
//                               warm-white die)
//   - Temperature Measurement:  PCB temperature (§5.3), reported in °C
//   - OTA Upgrade cluster (client role), manufacturerCode 0xFA2C /
//     imageType 0x1010 — `ota: true` makes Z2M query its OTA index with the
//     manufacturerCode/imageType/fileVersion the device itself reports, so
//     updates are keyed to our identity with no extra configuration here.
//
// API style mirrored from a current in-tree definition:
// https://raw.githubusercontent.com/Koenkk/zigbee-herdsman-converters/master/src/devices/gledopto.ts
// (fetched 2026-08-26 — `zigbeeModel` + `ota: true` + modernExtend
// `m.light({colorTemp, color})` / `m.identify()`).

import * as m from "zigbee-herdsman-converters/lib/modernExtend";

export default {
    zigbeeModel: ["Alurix-Lamp-01"],
    fingerprint: [{modelID: "Alurix-Lamp-01", manufacturerName: "Alurix"}],
    model: "Smart Lamp Kit",
    vendor: "Alurix",
    description: "50 mm RGBW ring lamp",
    // Z2M resolves OTA images from its index by the manufacturerCode
    // (0xFA2C) and imageType (0x1010) the device's OTA cluster reports.
    ota: true,
    extend: [
        // HS + XY + CT per color_capabilities 0x19; CT clamped to the
        // firmware's physical 153–333 mired range.
        m.light({colorTemp: {range: [153, 333]}, color: {modes: ["xy", "hs"]}}),
        m.identify(),
        // msTemperatureMeasurement carries the PCB temperature (thermal
        // protection diagnostics), not room temperature.
        m.temperature(),
    ],
};
