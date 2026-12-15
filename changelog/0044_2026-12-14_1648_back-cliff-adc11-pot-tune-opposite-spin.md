# 1.3.83 — Back Cliff ADC_11db Pot-Tuned + Opposite-Spin No Stagger

- **Date & Time:** 2026-12-14 16:48:00 +08:00
- **AI Model:** Cursor Grok 4.5

## Changes
- Reverted back TCRT (GPIO 8) away from front’s `ADC_2_5db` path — pot max-CCW desk sits ~600–700 raw at `ADC_11db` and saturates 2.5dB.
- Restored `readBackCliffRaw11Median` / `readBackCliffAdc` with boot-learned `gBackCliffDeskRef11`, stuck-high suppress, and pot-tuned trip (`ref + 1000`, floor `1800`, ceil `3750`, clear hyst `250`, hold 8 frames).
- Dashboard `cliffBackMm` is raw `ADC_11db` again for live pot tuning.
- Cliff escape kept directional: **front danger → both reverse**, **back danger → both forward**.
- Rotate LEFT/RIGHT stays one wheel FWD + other REV; opposite-spin never staggers, and wall/cliff gates no longer zero one half into a locked wheel.

## Verification
- `python -m platformio run` (compile only; flash needs user auth).
