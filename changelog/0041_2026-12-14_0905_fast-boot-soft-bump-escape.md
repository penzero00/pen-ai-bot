# 1.3.80 — Fast Pack Eyes + Soft Bump Escape (No Reverse Brownout)

- **Date & Time:** 2026-12-14 09:05 +08:00
- **AI Model:** Cursor Grok 4.5
- **Authorization:** User: 15s black screen before eyes; bump into object → die/reboot; boot at maximum speed; fix reboots.

## Root Causes

1. **Slow boot:** Pack held `SLPIN` + waited for full STA join (~15s+) before first eyes.
2. **Bump reboot:** Dual N20 equal-reverse at high travel slammed VM while face/SPI/neck still active.

## Summary of Changes

- **Fast boot:** Eyes at boot BLK immediately after short soak; wait SoftAP only (max 5s); Core0 delay 400ms; cut Wi‑Fi/sensor soaks; settle 3.5s (motors quiet, face already up).
- **Soft escape:** Pack reverse capped at `WHEEL_ESCAPE_TRAVEL_PCT_BAT` (18); stagger second wheel; dim BLK + release neck first; slightly less hair-trigger ultrasonic confirm; shorter scare pulse.

## Verification Status

- `python -m platformio run` (`esp32-s3-devkitc-1`) → **SUCCESS**. Not flashed.
