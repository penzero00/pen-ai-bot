# 1.3.82 — Back Cliff Same ADC_2_5db Path as Front

- **Date & Time:** 2026-12-14 16:25 +08:00
- **AI Model:** Cursor Grok 4.5
- **Authorization:** User: pack more stable; back sensor improving (both greens, 4095→600+); make back the same config as front.

## Summary of Changes

- Back GPIO 8 uses the same `readCliffAdcMedian` + `ADC_2_5db` + `CLIFF_ADC_DESK_MAX`/`HYST` path as front GPIO 14.
- Removed the old ADC_11db remap / stuck-high / ref learning path.
- Back hold frames match front. Telemetry `cliffBackMm` is the raw 2.5dB ADC (desk ~315).

## Verification Status

- `python -m platformio run` → **SUCCESS**. Not flashed.
