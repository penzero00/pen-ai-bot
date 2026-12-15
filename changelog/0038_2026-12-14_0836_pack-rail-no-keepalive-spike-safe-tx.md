# 1.3.77 — Pack Rail Stability: No Keepalive Spike, Safe TX, 160 MHz Wi‑Fi

- **Date & Time:** 2026-12-14 08:36 +08:00
- **AI Model:** Cursor Grok 4.5
- **Authorization:** User: battery is not giving stable power to the ESP32; no hardware issue.

## Root Cause

`1.3.76` hard-restored literal 1.3.37 constants that are unsafe with today’s SoftAP+STA+eyes load:

1. **`TFT_BLK_KEEPALIVE_DUTY` (72) ≫ `TFT_BLK_DUTY_BAT` (28)** — every 10 s a 280 ms backlight step spikes 3V3 (same failure mode as changelog 0035).
2. **Pack Wi‑Fi TX 18–20 dBm** — RF + SoftAP + SPI eyes overload the IP5306/LDO.
3. **80 MHz pack CPU** — doubles `WiFi.mode()` PHY calibration time and can trip `TIMERG1` `INT_WDT` (looks like a power cut).

Emotion cues remain commented out.

## Summary of Changes

- **`config.h`:** `TFT_BLK_DUTY_BAT`/`KEEPALIVE` = **24/24**, PWM **5 kHz**; pack TX **34/34/36/44** + hold **40**; fixed **160 MHz** battery/boot clocks. Version `1.3.77`.
- **`AGENTS.md` + power skill:** Keepalive must equal cruise; do not restore 18–20 dBm pack TX.

## Verification Status

- `python -m platformio run` (`esp32-s3-devkitc-1`) → **SUCCESS** (`RAM: 22.6%`, `Flash: 50.0%`). Not flashed.
