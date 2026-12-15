# 1.3.78 — Pack Boot: BLK=0 + SLPIN Through Wi‑Fi (No Early Eyes/SPI)

- **Date & Time:** 2026-12-14 08:45 +08:00
- **AI Model:** Cursor Grok 4.5
- **Authorization:** User: on battery power-on, green/backlight flickers 10–15 s then dies. GPIO 38 is not used on the current soldered harness.

## Root Cause

Pack boot was raising TFT backlight and pushing an eye frame **before** SoftAP/STA PHY calibration. ST7789 charge pumps + Wi‑Fi RF on 3V3 for ~10–15 s → rail collapse → total shutdown. (GPIO 38 is not a robot pin in this build; fix is display/Wi‑Fi sequencing, not RGB.)

## Summary of Changes

- **`main.cpp`:** Pack welcome keeps `BLK=0` with no SPI push. Before `displayReady`, put ST7789 in `SLPIN`/`DISPOFF`. Core 1 idles (no eye SPI) until network settle, then wakes panel and paints first eyes at `TFT_BLK_DUTY_BOOT_PACK`.
- **`config.h`:** Version `1.3.78`. Emotion cues remain off; keepalive/TX rail fixes from `1.3.77` kept.

## Verification Status

- `python -m platformio run` (`esp32-s3-devkitc-1`) → **SUCCESS**. Not flashed.
