# 0057 — 1.3.95 Both wheels drive (no right-stagger stall)

- **Date/Time:** 2026-12-17 17:15 +08:00
- **AI model:** Cursor Grok 4.5

## Root cause

1. Pack dual stagger zeroed `softScaleR` for the whole stagger window, so the right half often never caught up (looked stuck; left-only limp crawl).
2. ESP32Servo neck attach/detach can steal LEDC from `BIN1`/`BIN2` (GPIO 10/9), leaving only AIN (left) PWM alive.
3. Web duties were still soft after the anti-reboot cuts → felt too slow.

## Fix

- Manual/web stagger **0**; auto stagger no longer zeros `softScaleR` (snap to left when right joins).
- `motorPwmReclaim()` after neck release and on each drive start edge.
- Higher pack web cruise (dual hold ~56%, breakaway 50%, manual ease 0.55).

## Verification

- `python -m platformio run` (compile only; flash needs user auth)
