# 1.3.64 — `80 MHz` Low-Current Battery Boot + `TIMERG1` `INT_WDT`-Safe `WiFi.mode()`

- **Date & Time:** 2026-12-09 21:32:00 +08:00
- **AI Model:** Gemini 4 Neon (Medium)

## Summary of Changes

- **Resolved the `80 MHz` vs `160 MHz` Battery-Only Catch-22 ([config.h](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/include/config.h), [main.cpp](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/src/main.cpp)):**
  - `160 MHz` CPU + `WiFi.mode()` RF calibration spikes ~55 mA higher on the `3.3V` LDO than `80 MHz`, while `80 MHz` previously tripped Arduino-ESP32 `dio_opi`'s `300 ms` `TIMERG1` `ESP_RST_INT_WDT` inside `register_chipv7_phy()`.
  - Restored `BOOT_PACK_CPU_MHZ = 80`, `BOOT_PACK_PHY_CPU_MHZ = 80`, `CPU_MHZ_BAT = 80`, and `CPU_MHZ_DRIVE_BAT = 80` in [config.h](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/include/config.h).
  - Added `penbotWifiModeSafe(wifi_mode_t mode)` in [main.cpp](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/src/main.cpp) (`TIMERG1.wdtwprotect.val = 0x50D83AA1u` + clears `TIMERG1.wdtconfig0.wdt_en` strictly across `WiFi.mode(...)`, then feeds and restores `TIMERG1` immediately on return) and routed all 5 `WiFi.mode(...)` call sites through it.
- **Preserved zero-flicker welcome & proven peripherals:**
  - Kept dark `BLK = 0` across `tft.init()` and `450 ms` pre-welcome soak, `5 kHz` PWM soft-ramped `0 → 12 → 4` welcome animation (`BOOT_PACK_LIGHT_WELCOME = 1`), `12 MHz` pack SPI, `150 ms` `setup()` cap recovery soaks, proven IN/IN `digitalWrite` wheel drive, and prompt sensor arming (`networkStable = networkReady`).
- **Locked subsystems untouched:** No GPIO pinout, Wi-Fi SSID/channel/TX-power/join/scan logic, or `AMP_*` voice volume constants were modified.

## Verification Status

- `python -m platformio run` (`esp32-s3-devkitc-1`) → **SUCCESS** (`RAM: 22.6% / 74,116 B`, `Flash: 50.1% / 2,100,402 B`).
- `python -m platformio device list` → Detected `COM7` (`USB VID:PID=303A:1001`).
- `python -m platformio run --target upload --upload-port COM7` → **SUCCESS** (`29.97 s`, hash verified, hard reset via RTS). Ready to unplug USB and test on battery-only power.
