# 1.3.69 — Fixed `160 MHz` Proven Battery Clock & Visible Dim Eyes Across Staged Wi-Fi Bring-Up

- **Date & Time:** 2026-12-10 16:48 +08:00
- **AI Model:** Gemini 4 Neon (High)

## Root Cause Addressed

- `80 MHz` (`v1.3.64`–`v1.3.68`) doubled the duration of `WiFi.mode()` → `register_chipv7_phy()` RF calibration (~350–400 ms continuous draw vs ~170 ms at `160 MHz`) and exposed Wi-Fi/SoftAP/NVS critical sections to Arduino-ESP32 `dio_opi`'s `300 ms` `TIMERG1` `INT_WDT`. Every known battery-stable build (`1.3.23` → `1.3.54`) ran at fixed `160 MHz`.
- `v1.3.68`'s `SLPIN` + `BLK=0` after welcome also blanked the display before the post-welcome Wi-Fi bring-up.

## Summary of Changes

- **[platformio.ini](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/platformio.ini):**
  - Updated `board_build.f_cpu` under `[env:esp32-s3-devkitc-1]` from `80000000L` to `160000000L` (keeping `board_build.f_flash = 80000000L`).
- **[config.h](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/include/config.h):**
  - Bumped `PENBOT_FIRMWARE_VERSION` to `1.3.69` and updated `PENBOT_FIRMWARE_RELEASE`.
  - Restored `CPU_MHZ_BAT = 160`, `CPU_MHZ_DRIVE_BAT = 160`, `BOOT_PACK_CPU_MHZ = 160`, and `BOOT_PACK_PHY_CPU_MHZ = 160`.
- **[main.cpp](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/src/main.cpp):**
  - **`penbotWifiModeSafe()`:** Removed the `TIMERG1` register disable/re-enable workaround (unneeded at `160 MHz`), keeping `disableBrownoutDetector()` immediately before and after `WiFi.mode()`.
  - **`playWelcomeBootAnimation()` & `TaskCore1Hardware()`:** Removed `setPanelSleep()`; ramped pack backlight to `TFT_BLK_DUTY_BOOT_PACK` (`4`) with a `350 ms` soak after welcome, painted `EMOTION_IDLE` once at `TFT_BLK_DUTY_BOOT_PACK` and soaked `600 ms` before releasing `displayReadySemaphore`, and kept Core 1 in `200 ms` `WAITI` idle (refreshing `disableBrownoutDetector()` every 5 ticks, zero SPI transfers) across Wi-Fi bring-up.
  - **`TaskCore0Network()`:** Kept all staged RF capacitor recovery soaks (`400 ms` before `startPenBotSoftAP()`, `700 ms` inside `startPenBotSoftAP()`, `800 ms` before `WiFi.begin()`, `2500 / 1500 ms` before `micWarmup()`/`talkEngineStart()`) and added a `250 ms` battery gap between `talkEngineStart()` and `aiVoiceStart()`.
- **Preserved & locked subsystems untouched:** Kept `v1.3.67` silent early pin park + cold-cap soaks, `BOOT_PACK_LIGHT_WELCOME = 1`, `v1.3.66` battery-safe emotion cues, all GPIO pins, Wi-Fi SSID/channel/TX-power/join/scan logic, and `AMP_*` volume constants unchanged.

## Verification Status

- `python -m platformio run` (`esp32-s3-devkitc-1`) → **SUCCESS** (`RAM: 22.6% / 74,116 B`, `Flash: 50.1% / 2,102,382 B`).
- Not flashed by agent (user flashes manually).
