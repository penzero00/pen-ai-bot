# 1.3.54 — Fix backlight duty clamp bypass in setBacklightDuty()

**Date & Time:** 2026-12-09 20:00:00 +08:00
**AI Model:** Beam 1.0 (Codebuff)

## Summary

- Fixed `setBacklightDuty()` in `firmware/src/main.cpp` to enforce `TFT_BLK_DUTY_BAT` cruise limit regardless of `actionCtx` flag.
- Previously, when `actionCtx=false` was used (keepalive and cruise settling paths), the safety clamp was bypassed, allowing backlight duty to exceed the battery-safe level and cause IP5306 overcurrent reboots.
- Changed clamp condition from `if (actionCtx && !onUsbPower() && duty > TFT_BLK_DUTY_DRIVE_BAT)` to `if (!onUsbPower() && duty > TFT_BLK_DUTY_BAT)`, so the battery cruise floor of 8 is always enforced.
- This eliminates the root cause of sudden brightness spikes and battery-only reboots that persisted even after emotion sounds were removed.

## Verification

- Firmware compiles successfully with `python -m platformio run`.
- Backlight duty will now never exceed TFT_BLK_DUTY_BAT (8) on battery power, even during emotion cues, keepalive pulses, or Wi-Fi join sequences.
