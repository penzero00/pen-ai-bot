# 1.3.70 — Battery-Safe Wi-Fi TX Power Caps (`10–13 dBm`), `HT20` & SoftAP→STA Staging

- **Date & Time:** 2026-12-10 17:00 +08:00
- **AI Model:** Gemini 4 Neon (High)
- **Authorization:** User explicitly authorized tuning Wi-Fi TX-power caps and network timing to resolve the post-welcome battery reboot.

## Root Cause Addressed

- By elimination across `v1.3.67`–`v1.3.69` (with display, neck, motors, amp, mic, and sensors off/idle), the post-welcome battery-only reboot was isolated to the Wi-Fi radio bring-up (`WiFi.mode()` / `WiFi.softAP()` / `WiFi.begin()`) spiking `18–20 dBm` (`72–80 qdBm`) on the `3.3V` rail.

## Summary of Changes

- **[config.h](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/include/config.h):**
  - Bumped `PENBOT_FIRMWARE_VERSION` to `1.3.70` and updated `PENBOT_FIRMWARE_RELEASE`.
  - Lowered `WIFI_COUNTRY_MAX_TX_DBM` from `20` to `13` (`13 dBm` regulatory ceiling).
  - Lowered battery TX power constants: `WIFI_TX_DRIVE_BAT_QDBM = 40` (`10 dBm`), `WIFI_TX_NECK_BAT_QDBM = 40` (`10 dBm`), `WIFI_TX_IDLE_QDBM = 44` (`11 dBm`), `WIFI_TX_JOIN_QDBM = 52` (`13 dBm`), `WIFI_TX_HOLD_QDBM = 48` (`12 dBm`), and `WIFI_TX_USB_QDBM = 60` (`15 dBm`).
- **[main.cpp](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/src/main.cpp):**
  - **`penbotWifiModeSafe()`:** Immediately after `WiFi.mode(mode)` succeeds (`mode != WIFI_OFF`), clamped `esp_wifi_set_max_tx_power()` to `WIFI_TX_IDLE_QDBM` (`11 dBm` on pack) / `WIFI_TX_USB_QDBM` (`15 dBm` on USB) and enforced `WIFI_BW_HT20` on `WIFI_IF_AP` and `WIFI_IF_STA`.
  - **`TaskCore0Network()`:** Increased the battery capacitor soak between `startPenBotSoftAP()` and `WiFi.begin()` from `800 ms` to `1500 ms`.
- **Preserved & locked subsystems untouched:** Kept fixed `160 MHz` clock, silent early pin park + cold-cap soaks, `BOOT_PACK_LIGHT_WELCOME = 1`, `v1.3.66` battery-safe emotion cues, `PENBOT_AP_*` identity/channel, SoftAP+STA coexistence logic, all GPIO pins, and `AMP_*` volume constants unchanged.

## Verification Status

- `python -m platformio run` (`esp32-s3-devkitc-1`) → **SUCCESS** (`RAM: 22.6% / 74,116 B`, `Flash: 50.1% / 2,103,402 B`).
- Not flashed by agent (user flashes manually).
