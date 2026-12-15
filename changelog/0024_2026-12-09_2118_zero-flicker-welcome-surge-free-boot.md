# 1.3.63 — Zero-Flicker Dark Pre-Welcome Boot & Surge-Free Battery Bring-Up

- **Date & Time:** 2026-12-09 21:18:00 +08:00
- **AI Model:** Gemini 4 Neon (Medium)

## Summary of Changes

- **Zero Flicker Before Welcome Animation ([config.h](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/include/config.h), [main.cpp](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/src/main.cpp)):**
  - Held `PIN_TFT_BLK = 0` from `initVariant()` across `tft.init()` and Core 1's `450 ms` pre-welcome capacitor soak so the panel stays completely dark until frame `0` of `renderWelcomeAnimation` is already painted in ST7789 GRAM.
  - Switched `TFT_BLK_PWM_HZ` to `5000` (`5 kHz` flicker-free carrier) and soft-ramped `BLK` up (`0 → 12` in `+2` steps per `25 ms`) into the `BOOT_PACK_LIGHT_WELCOME = 1` welcome animation, then soft-ramped down (`12 → 4` in `-2` steps per `20 ms`) into a `600 ms` zero-SPI capacitor soak before `EMOTION_IDLE` and Core 0 Wi-Fi bring-up.
- **Surge & Spike Elimination Across Boot and Runtime ([config.h](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/include/config.h), [main.cpp](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/src/main.cpp)):**
  - Added `150 ms` capacitor recovery delays in `setup()` around `LittleFS.begin()` / `prefs.begin()`, `tft.init()`, and `tft.fillScreen(TFT_BLACK)` so flash mount, ST7789 internal booster, and PSRAM allocation never stack.
  - Lowered pack welcome SPI clock (`BOOT_PACK_TFT_SPI_HZ = 12000000`), paced welcome frames gently (`72 ms` interval), and set `BOOT_PACK_CORE0_DELAY_MS = 4200` so Core 0 never starts Wi-Fi mid-welcome.
  - Set steady IP5306-safe cruise/keepalive backlight (`TFT_BLK_DUTY_BAT = 14`, `TFT_BLK_KEEPALIVE_DUTY = 16`) with `+1` duty per `80 ms` creep in `setBacklightDuty()`.
  - Kept fixed `160 MHz` CPU clock, voice-only audio lock on battery (`penbotRequestEmotionCue()` disabled on pack), proven IN/IN `digitalWrite` wheel drive, `+6 s` deferred AI link check, and prompt sensor arming (`networkStable = networkReady`, `BOOT_PACK_SETTLE_MS = 7000`, `BOOT_PACK_NECK_DELAY_MS = 9500`, `BOOT_COMPANION_ARM_MS = 3000`).
- **Locked subsystems untouched:** No GPIO pinout, Wi-Fi SSID/channel/TX-power/join/scan logic, or `AMP_*` voice volume constants were modified.

## Verification Status

- `python -m platformio run` (`esp32-s3-devkitc-1`) → **SUCCESS** (`RAM: 22.6% / 74,116 B`, `Flash: 50.1% / 2,100,214 B`).
- `python -m platformio device list` → No serial device currently connected; plug the ESP32-S3 into USB and run `python -m platformio run --target upload` to flash `1.3.63`.
