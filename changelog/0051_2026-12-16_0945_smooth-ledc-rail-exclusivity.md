# 0051 — 1.3.89 Smooth high-floor LEDC + hard rail exclusivity

- **Date/Time:** 2026-12-16 09:45 +08:00
- **AI model:** Cursor Grok 4.5

## Changes

- Replaced 60 Hz Bresenham frame-chop motor drive with continuous ~1 kHz LEDC PWM and a pack breakaway floor (`WHEEL_BREAKAWAY_PCT` 52) so wheels move smoothly without full-ON surge.
- Pack duty ceilings updated for continuous PWM (power 62 / dual 55 / spin 50; SoftAP-STA hold + sustain derate; periodic 70 ms micro-coast every 900 ms on long dual/spin).
- Hard exclusivity: amp/mic (`penbotAudioHold` / `penbotEarBusy` / `penbotCueHold`), neck servo, and N20s never overlap — `penbotMotionHold()`, neck released before drive, mic capture blocked/aborted during motion/audio.
- Docs lock bumped to **1.3.89** (`AGENTS.md`, `working-power-management-reference.md` §0, `penbot-power-hardware` skill).

## Verification

- `python -m platformio run` (compile only; no flash without user auth)
