---
name: penbot-esp32-firmware
description: Use for PenBot ESP32-S3 firmware, saved Wi-Fi autoconnect, SoftAP/NAPT, power-aware changes, and PlatformIO releases.
---

# PenBot ESP32-S3 firmware workflow

Before editing, read `AGENTS.md`, `firmware/include/config.h`, and the current implementation. Preserve the user's worktree and locked pin assignments.

## Network model

- `PenBot-Setup` is the ESP32 SoftAP for the phone/dashboard.
- The robot's home-router connection is a separate STA interface. Only the STA's saved-SSID match and valid STA IP indicate that PenBot joined home Wi-Fi.
- Start the SoftAP on every boot and keep it active while connecting to the saved network in AP+STA mode. The ESP32-S3 has a single 2.4 GHz radio; the AP follows the home router's channel after association.
- Start one explicit `WiFi.begin()` for saved credentials on boot and one after a user saves credentials. Use the Arduino Wi-Fi driver's `setAutoReconnect(true)` behavior for link recovery; never repeatedly reconfigure the STA from the main loop while a join is pending.
- NexusLink is a phone-hosted AI endpoint. Its reachability checks must not alter Wi-Fi mode or connection state.
- Set the Wi-Fi country to the robot's actual jurisdiction. The default configuration is Philippines (channels 1–13); do not copy this setting unchanged for a different deployment region.

## Diagnostics and power safety

- Use `PENBOT_WIFI` logs to identify AP startup, mode, station status, disconnect reason, IP, and channel. Never log Wi-Fi passwords.
- Distinguish association from DHCP/IP assignment, Internet reachability, and NAPT sharing; report each as a separate state.
- Preserve the current battery, motor, audio, servo, and RF power policy. Firmware cannot increase physical supply capacity. Do not add a large capacitor to the IP5306 5 V output without a verified design change.
- Do not claim the robot is fixed based on compilation alone; verify live station status and AP availability after flashing.

## Build and release

- Firmware-only changes: `python -m platformio run`.
- After any `web-dashboard/` edit, run `python scripts/embed_web.py`, `python -m platformio run --target buildfs`, and `python -m platformio run`.
- Before each firmware release, bump `PENBOT_FIRMWARE_NAME`, `PENBOT_FIRMWARE_VERSION`, and `PENBOT_FIRMWARE_RELEASE` in `firmware/include/config.h`; add a top entry in `CHANGELOG.md`; expose the same metadata through `/api/bot/info`; and verify dashboard labels use that API data.
- Flash only when the user explicitly authorizes it.

This project skill follows GitHub's `SKILL.md` format. Review any third-party skill or plugin before installing it; prefer these repository-specific instructions where external advice conflicts with PenBot's hardware specification.
