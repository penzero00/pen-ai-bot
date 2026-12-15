# 1.3.84 — Cliff Red-Zone Hold Escape + Super-Sensitive Back Sensor

- **Date & Time:** 2026-12-14 17:35:00 +08:00
- **AI Model:** Cursor Grok 4.5

## Changes
- Single-edge cliff escape now **holds while still in red zone** (extend every frame): front → reverse, back → forward. Re-arms when the edge returns after desk clear (no one-shot latch/cooldown).
- Back TCRT `ADC_11db` made **super-sensitive**: trip `ref+280` / floor `900`, hold 3 frames, D0 HIGH also votes cliff; stuck-high only on true rail `≥4000`.
- Lift timings: both red **1.5 s → scared**, **5 s → dizzy + opposite-spin wheels** (`DIZZY_WHEEL_KICK` 16).

## Verification
- `python -m platformio run` (compile only; flash needs user auth).
