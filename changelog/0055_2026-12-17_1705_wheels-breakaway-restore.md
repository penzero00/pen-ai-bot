# 0055 — 1.3.93 Wheels move again (breakaway restore)

- **Date/Time:** 2026-12-17 17:05 +08:00
- **AI model:** Cursor Grok 4.5

## Root cause

1.3.92 removed the pack breakaway floor and left SoftAP/sustain duties at **30–38%** continuous LEDC — below N20 stiction. Soft-scale also shrunk the travel min on early frames, so web RC felt dead.

## Fix

- Restore breakaway floor **48%** in `writeMotorPair` for normal drive; cliff/wall escape keeps `allowSoft` below breakaway.
- SoftAP/manual cruise ≥ breakaway (dual hold **50%**, sustain **48%**); surge limited by ease **0.38**, stagger **60 ms**, micro-coast — not by under-powered PWM.
- Pack mix mins no longer scale with softScale (always ≥ breakaway once commanded).

## Verification

- `python -m platformio run` (compile only; flash needs user auth)
