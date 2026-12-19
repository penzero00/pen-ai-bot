# 0099 — 1.4.37 Restore wake mic VAD/I2S and battery power stability

- **Date/Time:** 2026-12-18 22:26 +08:00
- **AI model:** Gemini 4 Neon (Medium)
- **Firmware:** 1.4.37

## Root causes (regressions vs 1.4.24 `847c1a2`)

1. **Wake-name ("Chuwi") mic pickup broken & constant false TLS uploads:**
   - `firmware/src/ai_voice.cpp`: Replacing the upper zero-crossing-rate filter (`(float)chunkZc / (float)n < 0.30f` / `0.32f`) with `chunkZc >= 5` and leaving `penbotMicKeepFull(true)` permanently ON at idle allowed broadband hiss/static/LDO ripple to pass `speechLike`, triggering constant false captures and HTTPS STT uploads.
   - `firmware/src/main.cpp`: `micRecover()` inside `penbotMicPull()` tore down and restarted `I2S_NUM_0` on quiet streams (causing DC wakeup pops) and `micStart()` added `gpio_pulldown_en(PIN_MIC_SD)` after `micI2s.begin()`.
   - `firmware/src/ai_voice.cpp`: `noiseRejected` short-circuited `sttTranscribe()` even on `inConvo || forced` Whisper confidence rejections, and capture timing was inflated (`4.2s` max, `0.40s` pre-roll, `1.0–1.2s` min).
2. **Battery-pack power stability regressed:**
   - `firmware/src/main.cpp`: Added a continuous Core 0 FreeRTOS task `voiceLiveTask` (4 KB stack) in `setup()`.
   - `firmware/src/main.cpp` & `firmware/src/ai_voice.cpp`: Added `wakeLock` into `TaskCore1Hardware` `powerLock` (disabling cliff/ultrasonic safety sensors), added 30 s `beginChatLock()`/`endChatLock()` holds, and called `penbotRequestListenHold()` during idle name hunt (`voiceRun >= 800`), constantly toggling locks and spiking Wi-Fi TX current on battery.

## Changes

- `firmware/src/main.cpp`:
  - Restored `micStart()` without `gpio_pullup_dis` / `gpio_pulldown_en` on `PIN_MIC_SD`.
  - Removed `micRecover()` and its auto-recovery trigger from `penbotMicPull()` (keeping passive telemetry fields and reporting `recoveries = 0` in `/api/bot/info`).
  - Removed `voiceLiveTask` (and `penbotAmpPlaying`) and its `xTaskCreatePinnedToCore` call in `setup()`.
  - Reverted `wakeLock` from `TaskCore1Hardware` `powerLock` (restored `powerLock = penbotAudioHold() || cueMotionHold` and full-time cliff/ultrasonic/lift safety sensing).
- `firmware/src/ai_voice.cpp` & `firmware/include/ai_voice.h`:
  - Removed `beginChatLock()`, `endChatLock()`, `if (inConvo) penbotMarkVoiceSession(1500u)`, and unused `aiVoiceLive()` / `VoiceLive`.
  - Restored `penbotMicKeepFull(false)` at idle (only `true` while `capturing`), `1.4.24` ZCR upper bounds (`< 0.30f` idle / `< 0.32f` capture), and `1.4.24` capture timings (`kMax = 3.2s`, `kPre = 0.25s`, `startNeed = 0.22s` idle / `0.12s` in-convo, `voiceN = 0` start, `0.40s` `enoughVoice`, `800/900ms` min, `0.55s` end silence, `3.0s` cap, `2.5s` forced cap).
  - Restored `penbotRequestListenHold()` gating to `inConvo` only (`inConvo && voiceRun >= 1600`).
  - Preserved `aiAdvanceKeyOnLimit` multi-key instant failover, Whisper `"Chuwi, the robot."` prompt + echo filter, relaxed `mentionsBotName` Whisper confidence thresholds (`0.90f` / `-1.80f`), and refined `sttTranscribe()` so silence/hint-echo skips fallback while `inConvo || forced` low-confidence Whisper rejections can still fall back to Gemini STT.
- `firmware/include/config.h`: bumped `PENBOT_FIRMWARE_VERSION` `1.4.36` → `1.4.37` (`PENBOT_FIRMWARE_RELEASE`: `"Restore wake mic VAD/I2S and battery power stability"`). No locked `1.4.0` pack power constants or audio volume constants were altered.

## Verification

- `python -m platformio run` — **SUCCESS** (`esp32-s3-devkitc-1`, RAM 23.3%, Flash 50.8%).
- Not flashed (awaiting user authorization).
