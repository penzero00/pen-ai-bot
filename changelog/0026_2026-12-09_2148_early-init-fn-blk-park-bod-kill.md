# 1.3.65 — Ultra-Early `ESP_SYSTEM_INIT_FN` Pin Park & BOD Level-7 Kill Before PSRAM/NVS

- **Date & Time:** 2026-12-09 21:48:00 +08:00
- **AI Model:** Gemini 4 Neon (Medium)

## Root Cause Found in Arduino-ESP32 `sdkconfig`

- Inspection of `framework-arduinoespressif32-esp32s3-libs/sdkconfig` and `esp32-hal-misc.c` showed that Arduino-ESP32 runs `psramInit()` (`ESP_SYSTEM_INIT_FN` priority `99`), `esp_brownout_init` (`CONFIG_ESP_BROWNOUT_DET_LVL=7`, priority `104`), and `nvs_flash_init()` at `240 MHz` **before** `initVariant()` ever executes.
- During that ~450 ms window, `PIN_TFT_BLK` (GPIO 11) floated HIGH (100% backlight ~75 mA) alongside `240 MHz` PSRAM/Flash boot while BOD Level 7 was active, causing pre-welcome backlight flashes and battery brownout loops.

## Summary of Changes

- **Ultra-Early Boot Guard ([main.cpp](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/src/main.cpp), [config.h](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/include/config.h)):**
  - Bumped `PENBOT_FIRMWARE_VERSION` to `1.3.65`.
  - Added `penbotParkBootPinsEarly()` (via direct `gpio_reset_pin` / `gpio_set_direction` / `gpio_set_level` on `PIN_TFT_BLK`, `PIN_MOT_*`, `PIN_AMP_*`, `PIN_SERVO_NECK_PAN`, `PIN_USONIC_TRIG`) and registered two `ESP_SYSTEM_INIT_FN` hooks: priority `98` (`penbot_pre_psram_guard`, runs *before* `psramInit()`) and priority `105` (`penbot_post_bod_guard`, kills BOD Level 7 right *after* `esp_brownout_init`).
  - Dropped CPU to `80 MHz` (`BOOT_PACK_CPU_MHZ`) inside `initVariant()` before `setup()`.
  - Passed `-1` for RST to `new Adafruit_ST7789(customSpi, -1, PIN_TFT_DC, -1)` in `NativeST7789Display::init()` so the ST7789 charge pump is not double-reset.
- **Locked subsystems untouched:** No GPIO pinout, Wi-Fi SSID/channel/TX-power/join/scan logic, or `AMP_*` voice volume constants were modified.

## Verification Status

- `python -m platformio run` (`esp32-s3-devkitc-1`) → **SUCCESS** (`RAM: 22.6% / 74,116 B`, `Flash: 50.1% / 2,100,682 B`).
- `python -m platformio device list` → No serial device currently connected (unplugged). Plug the ESP32-S3 into USB to flash `1.3.65`.
