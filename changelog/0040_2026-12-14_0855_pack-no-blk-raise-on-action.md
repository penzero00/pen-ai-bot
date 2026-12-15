# 1.3.79 — Pack: No Backlight Raise on Action / Settle

- **Date & Time:** 2026-12-14 08:55 +08:00
- **AI Model:** Cursor Grok 4.5
- **Authorization:** User: still flickers on boot (eventually starts); when an action triggers, brightness jumps up then die/reboot. Asked if capacitors.

## Root Cause

Not primarily capacitors. Firmware was **raising TFT BLK** (drive floor → cruise) at the same time as wheel/neck/settle loads. Visible “brightness suddenly goes up” → 3V3 step + residual motor current → IP5306 cut → reboot. Caps help VM/servo inrush; they cannot absorb a deliberate BLK climb stacked on motion.

## Summary of Changes

- **`config.h`:** Pack cruise `TFT_BLK_DUTY_BAT`/`KEEPALIVE` **14**; drive floor **4**; `TFT_BLK_RAISE_HOLD_MS` **900**. Version `1.3.79`.
- **`main.cpp`:** Instant dim only; pack BLK raises blocked during settle, motion, audio, cap recharge, and 900 ms after motion. Slow +1/80 ms climb when allowed. Post-stop cap window 700 ms. Loop starts at boot floor, not cruise.

## Verification Status

- `python -m platformio run` (`esp32-s3-devkitc-1`) → **SUCCESS**. Not flashed.
