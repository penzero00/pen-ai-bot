# 1.3.67 — Cold-Start Battery Boot Current Reduction (`80 MHz` Early CPU, Silent Pin Park & `TFT_RST` Hold, Cold-Cap Soaks)

- **Date & Time:** 2026-12-10 16:18 +08:00
- **AI Model:** Gemini 4 Neon (High)

## Root Cause Addressed

- `v1.3.66` booted normally on USB but still flickered and shut down on battery-only power (same `penbotUsbRail() == false` code path), isolating the failure to **cold-start current sag** across `initArduino()`, `ESP_SYSTEM_INIT_FN`, `LittleFS.begin()`, `tft.init()`, and `playWelcomeBootAnimation()` before the battery bulk capacitors stabilized.

## Summary of Changes

- **[platformio.ini](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/platformio.ini):**
  - Added `board_build.f_cpu = 80000000L` under `[env:esp32-s3-devkitc-1]` so `initArduino()` brings the ESP32-S3 up at `80 MHz` immediately (kept `board_build.f_flash = 80000000L` because `framework-arduinoespressif32-esp32s3-libs` ships `bootloader_dio_80m.elf`).
- **[config.h](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/include/config.h):**
  - Bumped `PENBOT_FIRMWARE_VERSION` to `1.3.67` and updated `PENBOT_FIRMWARE_RELEASE`.
  - Set `BOOT_PACK_CORE0_DELAY_MS = 3500`, `BOOT_PACK_TFT_SPI_HZ = 8000000` (`8 MHz`), `TFT_BLK_DUTY_WELCOME_PACK = 12`, `TFT_BLK_DUTY_BOOT_PACK = 4`, `TFT_BLK_DUTY_BAT = 20`, `TFT_BLK_KEEPALIVE_DUTY = 28`, and `TFT_BLK_KEEPALIVE_MS = 300`.
- **[main.cpp](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/src/main.cpp):**
  - **`penbotParkBootPinsEarly()`:** Added `(gpio_num_t)PIN_TFT_RST` to `lowPins[]` so the ST7789 internal charge pump stays off until `tft.init()`, and replaced `gpio_config(&io)` (which emits `ESP_LOGI` UART output during priority `98` pre-PSRAM init) with silent direct `gpio_set_level`, `gpio_pullup_dis`, `gpio_pulldown_en`, and `gpio_set_direction` calls.
  - **`setup()`:** Held `PIN_TFT_RST` LOW during a `500 ms` cold-start capacitor pre-charge soak (`!penbotUsbRail()`), guarded `LittleFS.begin()` with two read-only attempts (`LittleFS.begin(false)` + `250 ms` delay) before falling back to `LittleFS.begin(true)`, added `250 ms` soaks after `prefs.begin()` and `tft.init()`, and removed the redundant `tft.fillScreen(TFT_BLACK)` call after `tft.init()`.
  - **`NativeST7789Display::init()` & `playWelcomeBootAnimation()`:** Added `150 ms` pack soak after `driver->enableDisplay(false)` (before GRAM clear), `100 ms` after `fillScreen(ST77XX_BLACK)`, and `80 ms` after `driver->enableDisplay(true)` (before PSRAM `ps_malloc`/`memset`); paced pack welcome frames to `95 ms` with a `500 ms` post-welcome cap soak.
- **Preserved from `v1.3.66` & locked subsystems untouched:** Kept all Wi-Fi/Core 1 reboot guards, `penbotBeginAudio()` battery settle, `setBacklightDuty()` ramp, battery-safe emotion cues (`penbotRequestEmotionCue`, `penbotPlayEmotionCue`, `penbotServiceEmotionCues`), `BOOT_PACK_LIGHT_WELCOME = 1`, all GPIO pins, Wi-Fi/SoftAP/TX-power logic, and `AMP_*` volume constants unchanged.

## Verification Status

- `python -m platformio run` (`esp32-s3-devkitc-1`) → **SUCCESS** (`RAM: 22.6% / 74,116 B`, `Flash: 50.1% / 2,102,510 B`).
- Not flashed by agent (user flashes manually).
