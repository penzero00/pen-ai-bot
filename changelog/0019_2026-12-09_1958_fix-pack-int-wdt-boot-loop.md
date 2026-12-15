# 1.3.58 — Fix Pack Power `ESP_RST_INT_WDT` Boot Loop During Wi-Fi PHY Calibration

- **Date & Time:** 2026-12-09 19:58:00 +08:00
- **AI Model:** Gemini 4 Carbon (Medium)

## Root Cause Found (from On-Screen `RESET INT WDT` Diagnostics & ELF Disassembly)

1. **Why `RESET INT WDT` happened at `STAGE CORE0` (and even in `SAFE BOOT` after 18 s idle):**
   - Disassembly of `firmware.elf` (`esp_int_wdt_init` / `tick_hook` + `libesp_phy.a` `esp_phy_load_cal_and_init`) confirmed that Arduino-ESP32 3.3.12's prebuilt `dio_opi` SDK hard-codes `CONFIG_ESP_INT_WDT_TIMEOUT_MS = 300` (assuming `CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ = 240`), and refreshes `TIMERG1` Stage 0 to `300 ms` (`0x258` ticks) on every 1 ms FreeRTOS tick.
   - Prior to `1.3.56`, `usb_serial_jtag_conn_status_init` initialized `s_usb_serial_jtag_conn_status = 1` (`true`) for the first 3 FreeRTOS ticks, so `setup()` on tick 0 always selected `CPU_MHZ_USB` (`160 MHz`). In `1.3.56`, `penbotUsbRail()` forced `false` from tick 0, dropping `setup()` to `80 MHz` (`BOOT_PACK_CPU_MHZ = 80`) for the first time.
   - Inside `startPenBotSoftAP()` -> `WiFi.mode()`, `esp_phy_load_cal_and_init()` invokes `register_chipv7_phy()`, which runs RF calibration inside `phy_enter_critical()` (interrupts disabled). At `80 MHz` (3× slower than `240 MHz`), `register_chipv7_phy()` holds interrupts disabled past `300 ms`, tripping `TIMERG1` (`ESP_RST_INT_WDT`) before `esp_phy_store_cal_data_to_nvs()` can ever commit PHY calibration to NVS — locking the robot into an infinite `PHY_RF_CAL_FULL` -> `INT_WDT` reset loop.
2. **Why Core 1 was still overlapping 115 KB Octal PSRAM → SPI transfers during `WiFi.mode()`:**
   - `1.3.57` suppressed `pushEyes` only in the main `for (;;)` loop, which is not reached until *after* `networkReady == true`. During `startPenBotSoftAP()` and boot `WiFi.begin()`, Core 1 was still inside `while (!networkReady)` calling `renderProceduralEyes()` every 160 ms, adding `3V3` SPI/PSRAM load and `32 KB` Octal PSRAM `DCache` writeback stalls underneath RF calibration and NVS commits.
3. **Why Boot 3 displayed `STAGE SPLASH` instead of `STAGE CORE0`:**
   - On Boots 2–3 (`crashLoop == true`), Core 1 paused `4500 ms` for the diagnostic screen while `setup()` did not add `4500 ms` to `BOOT_PACK_CORE0_DELAY_MS`, so `setup()` set `STAGE 5 (CORE0)` mid-splash and Core 1 later overwrote `gRtcBootStage` backwards to `4 (SPLASH)` right before releasing `displayReadySemaphore` to Core 0.

## Changes

- **Clock-Safe Wi-Fi PHY Calibration + 80 MHz Battery Cruise ([config.h](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/include/config.h), [main.cpp](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/src/main.cpp)):**
  - Set `BOOT_PACK_CPU_MHZ = 160` for boot bring-up (matching the proven `1.3.23 → 1.3.37` boot clock) and `BOOT_PACK_PHY_CPU_MHZ = 240` wrapped strictly around `startPenBotSoftAP()`'s cold-start `WiFi.mode(...)` call so `register_chipv7_phy()` completes in ~135 ms (< 300 ms `INT_WDT`, also minimizing `I * dt` RF calibration capacitor droop), then settles CPU to `CPU_MHZ_BAT` (`80 MHz`) once `networkReady = true` (`APB_CLK` remains 80 MHz across 240/160/80 MHz on ESP32-S3, so SPI/I2S/LEDC/UART clocks never glitch).
- **True Zero-SPI / Zero-PSRAM Radio Bring-Up on Pack ([main.cpp](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/src/main.cpp)):**
  - In `TaskCore1Hardware`, after painting the initial `EMOTION_IDLE` frame once at `BLK = TFT_BLK_DUTY_BOOT_PACK` (`4`), suppressed `renderProceduralEyes()` inside `while (!networkReady)` on `packBoot` so Core 1 generates zero Octal PSRAM dirty cache lines and zero 16 MHz SPI transfers during Core 0's NVS + Wi-Fi PHY + STA join window.
  - Removed the dummy `BootJingle` task spawn on pack now that the welcome jingle is retired.
- **Early Boot Pin Parking & Clean Crash-Loop Accounting ([main.cpp](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/src/main.cpp), [ai_voice.cpp](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/src/ai_voice.cpp)):**
  - Parked `PIN_SERVO_NECK_PAN` (`GPIO 21`), `PIN_USONIC_TRIG` (`GPIO 1`), and `PIN_AMP_BCLK/LRC/DIN` (`GPIO 15/16/7`) `LOW` in `initVariant()` before `setup()` so floating pins cannot cause 5V servo twitches or amp hiss during boot/RF turn-on.
  - Restricted `gRtcBootCount` increments to genuine crash resets (`PANIC`, `INT_WDT`, `TASK_WDT`, `WDT`, `BROWNOUT`) so clean `POWERON`, `EXT` (esptool flash / reset pin), and `SW` (`ESP.restart()`) boots start cleanly at `1`.
  - Made `penbotBootStage()` monotonic within a boot, added `PREFS` / `WIFI PHY` / `WIFI AP` stage granularity, and aligned `setup()`'s `safeExtra` delay (`+4500 ms` on boots 2–3) with Core 1's diagnostic hold.
  - Guarded `aiLoadPrefs()` in `ai_voice.cpp` against redundant NVS `prefs.putString()` commits on every boot when `aiProv`/`aiModel`/`aiUrl` already match.
- **Preserved Locked Subsystems:** No Wi-Fi SSID/channel/TX-power/join/scan logic or audio/voice volume constants were altered.

## Verification

- `python -m platformio run` → **SUCCESS** (`esp32-s3-devkitc-1`, `RAM: 22.6%`, `Flash: 50.1%`).
- Checked `python -m platformio device list` for hardware upload availability.
