# 0054 — 1.3.92 Power audit: breakaway lift + eye/wheel stacking

- **Date/Time:** 2026-12-16 10:20 +08:00
- **AI model:** Cursor Grok 4.5

## Honesty

Not “finally fixed” until battery-only SoftAP web RC is validated. Audit found real remaining firmware bugs that would still reboot pack even with 1.3.91 constants.

## Bugs found + fixed

1. **`writeMotorPair` forced every non-zero duty up to `WHEEL_BREAKAWAY_PCT`** — undid SoftAP sustain (34%), escape (18%), and spin-hold (34%) by lifting them back to ~40% continuous.
2. **Full-frame eye SPI while N20s ran** — stacked 3V3 PSRAM→SPI with VM dual drive; also re-asserted motors on the same tick after SPI.
3. Pack **manual** now always uses radio-hold caps (not only when SoftAP station count > 0).
4. Pack dual **micro-coast** applies to all manual drive, not SoftAP-only.

## Verification

- `python -m platformio run` (compile only; flash needs user auth)
- Pack validation still required: SoftAP web FWD/REV/rotate ≥30 s, sudden stick flips, cliff escape
