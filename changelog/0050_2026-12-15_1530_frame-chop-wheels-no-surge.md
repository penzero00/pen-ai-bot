# 1.3.88 — Frame-Chop Wheels (Move Without Pack Surge)

- **Date & Time:** 2026-12-15 15:30:00 +08:00
- **AI Model:** Cursor Grok 4.5

## Root Cause
- **1.3.87 LEDC PWM:** duty caps worked electrically but N20s often stayed below breakaway → wheels dead.
- **Pre-PWM digitalWrite:** wheels moved but always 100% ON → pack surge reboot.

## Fix
- Bresenham **frame-chop**: full-voltage ON frames, coast otherwise; average ON% tracks `WHEEL_*_PCT`.
- Pack ceiling `WHEEL_POWER_PCT_BAT` **55%**; breakaway floor **42%**; SoftAP/sustain derates still apply.
- Faster manual ease so breakaway ON% is reached quickly.
- Docs ban both always-ON and low-duty-LEDC-only regressions.

## Verification
- `python -m platformio run` (compile only; flash needs user auth).
