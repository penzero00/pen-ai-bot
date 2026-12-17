# 0061 — 1.3.100 Scared face during escape; escape reverse actually moves

- **Date/Time:** 2026-12-17 18:50 +08:00
- **AI model:** Claude Opus 5.5

## Report

Wheels stable on 1.3.99. Ultrasonic reads correctly, but the red-zone reaction (reverse + scared face) does not behave; on lift the scared sequence only appears after the cliff sensor settles back in the safe zone.

## Root cause

1. `wheelsHot` (added in the power audit) blocked every eye push while the N20s were active on pack. Any escape turns the wheels on in the same tick the emotion changes, so the scared/dizzy face could not be drawn until the wheels stopped, i.e. after the sensor was already safe.
2. Wall/cliff reverse escape was capped at `WHEEL_ESCAPE_TRAVEL_PCT_BAT` 18% (target `WHEEL_AUTO_REV_TRAVEL_PCT` 22%) with `allowSoft`. At 1 kHz that is under N20 stiction, so the robot did not back away and stayed in the red zone.
3. `writeEqualReverseDuty` ran a blocking `vTaskDelay(WHEEL_STAGGER_SAFE_MS)` on every frame of an escape, dropping the Core 1 sensor/servo loop to roughly 18 Hz while escaping.
4. `WHEEL_R_REV_MATCH_PCT` 115 gave the right wheel 15% more duty than the left on escape reverse.

## Fix

- Safety faces (scared cliff / dizzy pickup / angry) push while wheels are hot: on emotion change and then every `EYE_SAFETY_PUSH_BAT_MS` 500 ms. The motors are coasted (`STBY` low, `EYE_SAFETY_COAST_MS` 12 ms settle) for each push, so full-frame SPI still never overlaps live N20 drive; `setWheels` re-asserts on the next frame. Non-safety faces stay blocked while driving.
- `WHEEL_AUTO_REV_TRAVEL_PCT` 22→42, `WHEEL_ESCAPE_TRAVEL_PCT_BAT` 18→42 (same as `WHEEL_AUTO_BREAKAWAY_PCT`, below web duty). Soft ramp from 12% kept.
- Removed the per-frame blocking stagger delay; the start stagger still comes from the caller's `staggerRight` window.
- `WHEEL_R_REV_MATCH_PCT` 115→100 (equal L/R).
- No BLK / Wi‑Fi / audio constants changed.

## Lock update (18:55 +08:00)

User confirmed 1.3.100 stable on battery and authorized re-locking. `AGENTS.md` (LOCKED Pack Power Management), `working-power-management-reference.md` §0 and `.agents/skills/penbot-power-hardware/SKILL.md` now carry the 1.3.100 values and the new bans (no L/R trim or stagger, fixed motor LEDC channels, auto/escape floor 42%, safety-face push with motor coast, back-cliff fault guard). Docs only; no firmware change.

## Verification

- `python -m platformio run` — SUCCESS (RAM 22.6%, Flash 50.1%). Not flashed (needs user auth); no battery validation of wall escape, cliff escape or lift.
