# 1.3.74 — Rail Stability: Onboard RGB LED Off + No Backlight Keepalive Spike

- **Date & Time:** 2026-12-13 23:00 +08:00
- **AI Model:** DeepSeek V4.1 Flash Efficient (Codebuff)
- **Authorization:** User reported that the ESP32 board LEDs also flicker, then after a stable moment the LCD flickers and the whole robot shuts off.

## Root Cause Addressed

- **GPIO 38 (onboard WS2812 RGB data)** was set as `GPIO_FLOATING`. A floating data line makes the RGB LED show random bright colors, which pulse 3V3 and add visible rail flicker. It is now input with a pulldown: the LED stays off and the pin is never driven.
- **`TFT_BLK_KEEPALIVE_DUTY` (30) was above `TFT_BLK_DUTY_BAT` (24)**, so every 10 s the backlight brightened for 300 ms. That is a brightness spike and a 3V3 current step, matching "stable for a moment, then flicker, then off". The reference (1.3.43) and changelog 0014 both say the keepalive must not exceed cruise.

## Summary of Changes

- **[main.cpp](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/src/main.cpp):** GPIO 38 pull mode `GPIO_FLOATING` → `GPIO_PULLDOWN_ONLY`.
- **[config.h](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/include/config.h):** `TFT_BLK_KEEPALIVE_DUTY` 30 → 24 (equal to cruise, no visual step). Version `1.3.74`.
- Kept from 1.3.72/1.3.73: pack emotion cues OFF, single static dim pack welcome, 1200 ms pre-Wi-Fi cap soak.

## Verification Status

- `python -m platformio run` (`esp32-s3-devkitc-1`) → **SUCCESS**.
- Not flashed by agent. If the whole board (including its own LEDs) still cuts off, the cause is the supply, not firmware: charge the 1S cell fully and check the pack voltage and the IP5306 boost. `ESP_RST_BROWNOUT` in the serial log means 3V3 sag; a log that just stops means the boost cut 5 V.
