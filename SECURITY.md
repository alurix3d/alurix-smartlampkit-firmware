# Security Policy

The Alurix Smart Lamp Kit is a development board that ships with open-source firmware. Its security model is designed around three principles: protect updates downloaded from our server, trust the local network the lamp runs on, and never lock the hardware so you can always build and install your own firmware.

This document explains how to report a vulnerability and documents the intentional trade-offs you should understand before placing a lamp on your network.

## Reporting a vulnerability

Email **support@alurix.io** with "Security" in the subject line. Do not open a public issue, pull request, or discussion for a security vulnerability.

Include as much of the following as you can:

- Which firmware and version you tested (Setup Portal, Local Wi-Fi Control, ESPHome, or Zigbee)
- Step-by-step reproduction instructions and what an attacker gains
- The access required: within Wi-Fi range, on the same local network, or physical access to the board

We will confirm receipt of your report, share our plan for addressing it, and notify you when a fix is released. We credit reporters in the release notes unless you ask us not to.

## Supported versions

Security fixes are published in the latest release of each firmware. We do not backport patches to older releases; updating to the latest release applies the fix.

## What we want to hear about

- Remote code execution or crashes triggered by network, Zigbee, or USB input
- Any way to read a stored Wi-Fi password back from the lamp over the network
- Any path that lets someone outside radio range or outside your local network reach the lamp
- Update verification failures, such as firmware accepted over an invalid TLS certificate or with a mismatched hash
- The setup Wi-Fi network remaining active longer than documented below
- Any secret or private detail committed to this repository

## Intentional design choices

The behaviors below are deliberate design decisions, not vulnerabilities. Review them before deploying a lamp on your network.

### The setup network is open

When a lamp has no working Wi-Fi configuration, it broadcasts an open Wi-Fi access point named `Alurix-XXXX` with no password. Anyone within Wi-Fi range can join it and:

- Open the setup page over plain HTTP
- View the list of Wi-Fi networks the lamp detects
- Choose a firmware image and enter Wi-Fi credentials

**Your Wi-Fi password travels unencrypted when you submit it on the setup page.** Someone within radio range during setup could capture it. Perform initial setup in a private environment, and if you believe your password was exposed, change your Wi-Fi password.

The setup network is open because the lamp has no display to show a per-board password, and the setup portal is the recovery path when a lamp cannot reach your network.

- A factory-fresh lamp keeps the setup network active while powered until setup is completed.
- Once the lamp connects to your Wi-Fi network, the setup network shuts down after 5 minutes with no connected devices and no activity. A factory reset opens it again.
- The setup page never sends a stored Wi-Fi password back to a browser.

### No local network authentication

- **Local Wi-Fi Control:** The web interface, REST API, and USB Serial API require no login. Anyone on your local network (or connected over USB) can control the lamp, change its settings, switch it to another Wi-Fi network, factory reset it, or start a firmware update from our update server.
- **ESPHome:** The firmware has no ESPHome API encryption key and no OTA password. Anyone on your local network can control the lamp or install custom firmware on it.
- **Zigbee:** The lamp joins a Zigbee network through your coordinator without an install code.

If you do not trust every person and device on your main network, place the lamp on an isolated network or IoT VLAN.

### Firmware is not signed and flash is not encrypted

Firmware images are unsigned, and Secure Boot and flash encryption are disabled. This hardware is built to run whatever firmware its owner chooses, and GPL-3.0-only requires that owners remain able to install modified builds.

- **Update authenticity and integrity:** Updates fetched from `ota.alurix.io` use HTTPS validated against a fixed root certificate bundle (`firmware/shared/certs/alurix_ca_bundle.pem`). That TLS check is the only proof an update came from Alurix. After download, the Setup Portal and Local Wi-Fi Control firmwares verify a SHA-256 hash, the ESPHome firmware verifies an MD5 hash, and the Zigbee firmware uses the integrity check built into its Zigbee OTA format.
- **Physical access:** Your Wi-Fi password is stored unencrypted in the board's flash memory, so anyone with physical access to the board can extract it. Perform a factory reset to erase stored credentials before giving away or disposing of a lamp.

### Network connections and privacy

The firmware collects no telemetry.

- A lamp contacts `ota.alurix.io` only when checking for or downloading a firmware update. The Setup Portal and Local Wi-Fi Control firmwares send the device MAC address, firmware name, and firmware version with update requests.
- The ESPHome firmware contacts public NTP servers to synchronize its clock.
- Any other outbound connection—such as a remote syslog server—occurs only if you configure it.
