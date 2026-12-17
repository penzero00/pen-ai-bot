# 0058 — 1.3.96 Fixed motor LEDC channels + back cliff stuck-rail guard

- **Date/Time:** 2026-12-17 18:00 +08:00
- **AI model:** Claude Opus 5.5

## Root cause

1. **Intermittent web/idle wheels:** motors used auto-picked `ledcAttach` channels. TFT BLK claims ch0 (timer 0, 5 kHz) first, so `AIN1` landed on ch1 (same timer 0). On top of that, the 1.3.95 `motorPwmReclaim()` re-ran `ledcAttach` on all four IN pins on every drive start and neck release, which reshuffled channels/timers vs ESP32Servo (timer 3), so wheels sometimes worked and sometimes didn't.
2. **Back cliff false red zone:** GPIO 8 pinned at ~4095 mid-run was treated as a real cliff forever; the stuck-rail guard only armed at boot.

## Fix

- Motors pinned with `ledcAttachChannel` to ch2–5 (timers 1–2, 1 kHz) via `MOT_LEDC_CH_*`; attached once at boot.
- `motorPwmReclaim()` now only re-attaches a pin whose periman bus is no longer LEDC (logs `[Motor] GPIO.. lost LEDC`), never reshuffles.
- `readBackCliffAdc(frontOnDesk)`: rail (≥`CLIFF_BACK_STUCK_HIGH`) for `CLIFF_BACK_STUCK_RUN_MS` 2500 ms while front reads desk → back sensor marked faulted and ignored (logs `[Cliff] BL ... stuck at rail`). Re-trusted after `CLIFF_BACK_FAULT_CLEAR_MS` 600 ms below rail. ADC_11db path unchanged.
- No wheel duty, BLK, Wi‑Fi, or audio constants changed.

## Caveats

- While the back sensor is faulted, lift (both-sensor) detection falls back to front only, and reversing off an edge is not guarded. Re-tune the back pot / clean the TCRT / check wiring if the fault log appears.

## Verification

- `python -m platformio run` — SUCCESS (RAM 22.6%, Flash 50.1%). Not flashed (needs user auth); battery-only validation pending.
