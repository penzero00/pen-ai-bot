# 0104 — 1.4.42 Anti-static VAD + stay LISTENING until Chuwi + lock hardware in RECORDING

- **Date/Time:** 2026-12-18 23:51 +08:00
- **AI model:** Gemini 4 Neon (Medium)
- **Firmware:** 1.4.42

## Root causes

1. **Static noise triggering false captures:** `voiceThreshold` (`75.0f`) and `rms < 75.0f` / `chunkZc` gates admitted ambient switching hiss/static, and `gDiagStage = "RECORDING"` fired at idle capture start before `"Chuwi"` was ever matched.
2. **Follow-up `RECORDING` lock:** `inConvo` capture start didn't immediately set `penbotMarkVoiceTurnLock(...)`, and background idle wake checks toggled `gDiagStage` out of `LISTENING` on non-wake noise.

## Changes

- `firmware/src/main.cpp`:
  - Raised `voiceThreshold` / `penbotMicVoiced()` floor from `fmaxf(75.0f, noiseFloor * 1.9f)` to `fmaxf(150.0f, noiseFloor * 2.4f)` to reject ambient static/hiss.
- `firmware/src/ai_voice.cpp` (`TaskAiVoice`):
  - Enforced band-pass zero-crossing speech gates (`0.03f..0.28f` arming, `0.025f..0.30f` capturing) to drop both DC/hum and broadband static.
  - Raised idle `startNeed` to `0.22 s` and clip/name-only RMS floors to `130.0f` (`170.0f` for short `< 0.1 s` bursts, `zcr <= 0.32f`, `voiceN >= 0.18 s`).
  - Kept `gDiagStage` in `"LISTENING"` during silent background idle wake checks until `"Chuwi"` actually matches (or `inConvo` / `forced` `RECORDING` starts).
  - Engaged `penbotMarkVoiceTurnLock(25000u)` on `inConvo` capture start too, keeping all other hardware locked throughout `RECORDING` (`1.5 s` end silence) → `TRANSCRIBING` → `THINKING` → `SPEAKING`.
- `firmware/include/config.h`:
  - Bumped `PENBOT_FIRMWARE_VERSION` `1.4.41` → `1.4.42`. No locked `1.4.0` pack power constants or audio volume constants altered.

## Verification

- `python -m platformio run` (`esp32-s3-devkitc-1`): **SUCCESS** (`RAM: 23.3%`, `Flash: 50.9%`).
- Not flashed (awaiting user authorization).
