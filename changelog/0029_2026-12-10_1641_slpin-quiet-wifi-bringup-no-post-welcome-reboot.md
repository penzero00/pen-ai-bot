# 1.3.68 — ST7789 `SLPIN` + `BLK=0` + Core 1 Idle Across Wi-Fi Bring-Up (Fix Post-Welcome Battery Reboot)

- **Date & Time:** 2026-12-10 16:41 +08:00
- **AI Model:** Gemini 4 Neon (High)

## Root Cause Addressed

- `v1.3.67` eliminated the pre-welcome flicker/shutdown so the robot now completes `setup()` and `playWelcomeBootAnimation()` on battery, then rebooted immediately afterward when Core 1 pushed an `EMOTION_IDLE` frame with the ST7789 charge pump active and Core 0 stacked `WiFi.mode()` PHY RF calibration, `WiFi.softAP()`, and `WiFi.begin()` on the 3.3V/5V rail.

## Summary of Changes

- **[config.h](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/include/config.h):**
  - Bumped `PENBOT_FIRMWARE_VERSION` to `1.3.68` and updated `PENBOT_FIRMWARE_RELEASE`.
- **[main.cpp](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/src/main.cpp):**
  - **`NativeST7789Display::setPanelSleep(bool)`:** Added `driver->enableDisplay(!sleep)` + `driver->enableSleep(sleep)` (`DISPOFF` + `SLPIN` cuts ST7789 internal VGH/VGL/AVDD charge pumps and glass bias during Wi-Fi bring-up while preserving GRAM; `SLPOUT` + `DISPON` wakes cleanly).
  - **`playWelcomeBootAnimation()` & `TaskCore1Hardware()`:** On battery (`pack`), ramped `BLK` down to `0` at the end of welcome (`250 ms` settle), skipped the pre-Wi-Fi `EMOTION_IDLE` PSRAM→SPI frame, put the ST7789 into `SLPIN` with `BLK=0` for a `600 ms` capacitor soak before releasing `displayReadySemaphore`, kept Core 1 in `200 ms` `WAITI` idle (refreshing `disableBrownoutDetector()` every 5 ticks) across `networkReady || gWifiConnecting || gWifiJoinQuietLoads`, and woke the panel with `setPanelSleep(false)` + `150 ms` `SLPOUT` settle before rendering the first `EMOTION_IDLE` frame at `TFT_BLK_DUTY_BOOT_PACK`.
  - **Staged RF capacitor soaks (Wi-Fi logic untouched):** Added `400 ms` soak on battery before `startPenBotSoftAP()`, increased `startPenBotSoftAP()` post-`WiFi.mode()` soak from `200 ms` to `700 ms`, added `800 ms` soak before `WiFi.begin()` in `TaskCore0Network()`, and increased post-SoftAP settle before `micWarmup()`/`talkEngineStart()` from `800 ms` to `1500 ms` when `!wantSta`.
- **Preserved from `v1.3.66`/`v1.3.67` & locked subsystems untouched:** Kept `80 MHz` early CPU, silent `BLK` + `TFT_RST` boot park, `BOOT_PACK_LIGHT_WELCOME = 1`, battery-safe emotion cues, all GPIO pins, Wi-Fi SSID/channel/TX-power/join/scan logic, and `AMP_*` volume constants unchanged.

## Verification Status

- `python -m platformio run` (`esp32-s3-devkitc-1`) → **SUCCESS** (`RAM: 22.6% / 74,116 B`, `Flash: 50.1% / 2,102,726 B`).
- Not flashed by agent (user flashes manually).
