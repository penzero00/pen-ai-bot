# 0060 — 1.3.99 Equal L/R wheel duty; idle/sensor moves at 42%

- **Date/Time:** 2026-12-17 18:20 +08:00
- **AI model:** Claude Opus 5.5

## Why

- User requirement: both wheels must always get equal spin and power; the 1.3.97 right trim made the right wheel feel slow.
- User report: from a full charge, the pack switches off completely (booster LEDs dark) within 5 minutes when left idle; the committed 1.3.86 build ran ~3 h. User authorized lowering idle and sensor/touch-triggered wheel power, keeping web control responsive and balanced.

## Findings

- Idle fidget, idle roam, touch spin, dizzy kick and the back-cliff forward escape all called `setWheels(..., manualDrive=true)`, so unattended moves ran at web duty (50–56%, ease 0.55) instead of auto duty. 1.3.86 ran them at <=28%.
- Auto same-direction starts delayed the right wheel by `WHEEL_STAGGER_MS` 50 ms; on 180–720 ms idle moves that is a visible right-wheel lag.

## Changes

- Removed `WHEEL_TRIM_R_PCT` and its trim block (1.3.98): L and R always get identical duty.
- New `WHEEL_AUTO_BREAKAWAY_PCT` 42; `WHEEL_AUTO_MAX_TRAVEL_PCT` 52→42, `WHEEL_AUTO_POWER_PCT` 52→44. `setWheels` uses this floor for non-manual moves and passes `allowSoft` so `writeMotorPair` does not re-lift them to 50%.
- Fidget, idle roam, touch spin, dizzy kick, back-cliff forward now call `setWheels` as auto. Fidget/touch/dizzy pass `softAutoReverse=false` so reverse nibbles use the 42% floor rather than the 18% soft escape pulse.
- `WHEEL_STAGGER_MS` 50→0 (both wheels start together; auto duty is now below the web duty that already starts unstaggered). Cliff/wall reverse stagger (`WHEEL_STAGGER_SAFE_MS` 40) unchanged.
- Web/manual path untouched: breakaway 50, caps 60/56/52, ease 0.55, stagger 0.
- No BLK / Wi‑Fi / audio constants changed.

## Open

- The 5-minute pack-off cause is a hypothesis (idle moves at web duty tripping the IP5306), not confirmed. Needs a battery-only idle soak on this build.
- AGENTS.md / power reference wheel tables still list 1.3.94 values (stagger 60/70, auto values) and need a refresh once this build is validated.
- Any right-wheel lag that remains at equal duty is mechanical or wiring.

## Verification

- `python -m platformio run` — SUCCESS (RAM 22.6%, Flash 50.1%). Not flashed (needs user auth); no battery or web-RC validation.
