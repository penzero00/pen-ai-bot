# 1.3.71 — `80 MHz` Low-Current Battery Clock + `8.5–11 dBm` `HT20` Wi-Fi + `TIMERG1`-Safe `WiFi.mode()`/`WiFi.softAP()`

- **Date & Time:** 2026-12-10 17:08 +08:00
- **AI Model:** Gemini 4 Neon (High)
- **Authorization:** User explicitly authorized Wi-Fi TX-power and network timing adjustments.

## Root Cause Addressed

- `v1.3.67` ran `80 MHz` (eliminating the pre-welcome flicker) but still pulled `18–20 dBm` Wi-Fi TX spikes; `v1.3.70` lowered Wi-Fi TX to `10–13 dBm` but ran `160 MHz` (reintroducing the 5–8 s pre-welcome flicker and +55 mA CPU draw during Wi-Fi calibration).
- `v1.3.71` combines **both** reductions (`80 MHz` early + cruise clock AND `8.5–11 dBm` `HT20` Wi-Fi TX caps) while pausing `TIMERG1` `INT_WDT` across both `WiFi.mode()` and `WiFi.softAP()` so `80 MHz` PHY/AP bring-up never triggers `ESP_RST_INT_WDT`.

## Summary of Changes

- **[platformio.ini](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/platformio.ini):**
  - Restored `board_build.f_cpu = 80000000L` under `[env:esp32-s3-devkitc-1]` (keeping `board_build.f_flash = 80000000L`).
- **[config.h](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/include/config.h):**
  - Bumped `PENBOT_FIRMWARE_VERSION` to `1.3.71` and updated `PENBOT_FIRMWARE_RELEASE`.
  - Lowered `WIFI_COUNTRY_MAX_TX_DBM` to `11` and battery TX caps to `WIFI_TX_DRIVE_BAT_QDBM = 34` (`8.5 dBm`), `WIFI_TX_NECK_BAT_QDBM = 34` (`8.5 dBm`), `WIFI_TX_IDLE_QDBM = 36` (`9 dBm`), `WIFI_TX_JOIN_QDBM = 44` (`11 dBm`), `WIFI_TX_HOLD_QDBM = 40` (`10 dBm`), and `WIFI_TX_USB_QDBM = 60` (`15 dBm`).
  - Restored `CPU_MHZ_BAT = 80`, `CPU_MHZ_DRIVE_BAT = 80`, `BOOT_PACK_CPU_MHZ = 80`, `BOOT_PACK_PHY_CPU_MHZ = 80`, `BOOT_PACK_SETTLE_MS = 9000` (`1.3.37` anchor), `BOOT_PACK_NECK_DELAY_MS = 11000`, `TFT_BLK_DUTY_BAT = 24`, and `TFT_BLK_KEEPALIVE_DUTY = 30`.
- **[main.cpp](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/src/main.cpp):**
  - Added `penbotPauseIntWdt()` and `penbotResumeIntWdt(uint32_t)` helpers and wrapped both `WiFi.softAP()` (in `assertSoftApConfig()`) and `WiFi.mode()` (in `penbotWifiModeSafe()`) with `disableBrownoutDetector()` + `TIMERG1` pause/resume, followed by immediate `9 dBm` TX clamp and `HT20` enforcement.
- **Preserved & locked subsystems untouched:** Kept `v1.3.67` silent early pin park + cold-cap soaks, visible dim eyes (`TFT_BLK_DUTY_BOOT_PACK = 4`) across Wi-Fi bring-up, `BOOT_PACK_LIGHT_WELCOME = 1`, `v1.3.66` battery-safe emotion cues, `PENBOT_AP_*` identity/channel, SoftAP+STA coexistence logic, all GPIO pins, and `AMP_*` volume constants unchanged.

## Verification Status

- `python -m platformio run` (`esp32-s3-devkitc-1`) → **SUCCESS** (`RAM: 22.6% / 74,116 B`, `Flash: 50.2% / 2,103,686 B`).
- Not flashed by agent (user flashes manually).
