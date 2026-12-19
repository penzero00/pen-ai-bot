# 0106 — 1.4.43 Loosen mic sensitivity (+12 dB 24-bit shift & softer VAD/RMS gates)

- **Date/Time:** 2026-12-19 22:25 +08:00
- **AI model:** Gemini 4 Neon (High)
- **Firmware:** 1.4.43

## Changes

- `firmware/src/main.cpp`:
  - `processCleanAudio()`: changed `raw32 >> 16` → `raw32 >> 14` (+12 dB lossless gain from the lower bits of the INMP441 24-bit I2S frame).
  - Raised `noiseFloor` upper clamp (`600.0f` → `900.0f`) to track higher-gain room ambient cleanly.
  - Lowered `voiceThreshold` / `penbotMicVoiced()` from `fmaxf(150.0f, noiseFloor * 2.4f)` to `fmaxf(80.0f, noiseFloor * 1.8f)`.
- `firmware/src/ai_voice.cpp` (`TaskAiVoice`):
  - Loosened ZCR bands (`0.02f..0.34f` arming, `0.02f..0.35f` capturing).
  - Lowered idle `startNeed` (`0.22 s` → `0.16 s`).
  - Lowered clip/wake RMS floors (`130.0f` → `70.0f`; short-burst `< 0.1 s` floor `170.0f` → `110.0f`; `voiceN >= 0.14 s`; `zcr` `0.02f..0.35f`).
- `firmware/include/config.h`:
  - Bumped `PENBOT_FIRMWARE_VERSION` `1.4.42` → `1.4.43`. No locked `1.4.0` pack power constants or audio volume constants altered.

## Hardware caveat

- No ESP32-S3 COM port was attached during this run. If `hardware-test` (raw `driver/i2s_std.h` with **zero** VAD/filters) still reports `Lpp: 0 Rpp: 0 wL:00000000` after reattaching the `0.1 µF` cap and resoldering all pads, software gain cannot amplify an all-zero stream — the INMP441 IC itself is dead and must be replaced.

## Verification

- `python -m platformio run` (`esp32-s3-devkitc-1`): **SUCCESS** (`RAM: 23.3%`, `Flash: 50.9%`).
- Not flashed (no COM port attached; awaiting user authorization).
