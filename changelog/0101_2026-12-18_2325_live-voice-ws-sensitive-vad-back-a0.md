# 0101 — 1.4.39 Live voice WS in Core 0 + sensitive Chuwi VAD + Back A0 matches Front

- **Date/Time:** 2026-12-18 23:25 +08:00
- **AI model:** Gemini 4 Neon (Medium)
- **Firmware:** 1.4.39

## Root causes

1. **Web chat stuck at `"Waiting for robot…"` with empty mic bar:** `voiceLiveTask` (which sent `{"voice":{...}}` WebSocket packets) was removed in `1.4.37`, leaving the `#voiceLive` panel in `web-dashboard/` without updates.
2. **Faint sound & lone `"Chuwi"` ignored:** `voiceThreshold` (`120.0f` floor) and clip RMS gates (`115.0f` / `125.0f`) dropped softer desk-distance speech, and resetting `voiceN = 0` at capture start discarded the initial `0.22 s` of `"Chuwi"` so short utterances failed `voiceN >= 0.22 s`.
3. **Back cliff sensor stuck at `0 mm` on `A0`:** `readBackCliffAdc()` used `ADC_11db` + `gBackCliffRaw11` + `gBackCliffStuckHigh` (`raw11`), while the user switched back sensor wiring to `A0` and requested the exact same `ADC_2_5db` path as front (`GPIO 14`).

## Changes

- `firmware/src/main.cpp`, `firmware/include/ai_voice.h`, `firmware/src/ai_voice.cpp`:
  - Restored `VoiceLive` / `aiVoiceLive()` / `penbotAmpPlaying()` and pushed `{"voice":{...}}` inside `TaskCore0Network` (only when `ws.count() > 0`, on stage/lock/convo changes or every `200 ms`) — zero extra FreeRTOS tasks.
  - Lowered `voiceThreshold` / `penbotMicVoiced()` floor from `120.0f` to `75.0f` (preserving `noiseFloor * 1.9f` tracking and `< 0.30f` / `< 0.32f` ZCR hiss filters).
  - In `TaskAiVoice`: set idle `startNeed` to `0.16 s`, carried `voiceRun` into `voiceN` on capture start, and lowered clip/name-only RMS floors to `75.0f` / `85.0f`.
  - Updated `bindBackCliffGpio()`, `TaskCore1Hardware` boot calibration, live loop, serial logs, and `globalTelemetry.cliffBackMm` to use `readCliffAdcMedian(PIN_CLIFF_BACK_L)` (`ADC_2_5db`, `CLIFF_ADC_DESK_MAX = 320`, `CLIFF_ADC_HYST = 12`) identically to `PIN_CLIFF_FRONT_R`. Removed `readBackCliffRaw11Median()` / `readBackCliffAdc()`.
- `firmware/include/config.h`:
  - Updated Back `A0` comments for `ADC_2_5db` parity with Front, and bumped `PENBOT_FIRMWARE_VERSION` `1.4.38` → `1.4.39`.
  - No locked `1.4.0` pack power constants or audio volume constants altered.

## Verification

- `python -m platformio run` (`esp32-s3-devkitc-1`): **SUCCESS** (`RAM: 23.3%`, `Flash: 50.8%`).
- Not flashed (awaiting user authorization).
