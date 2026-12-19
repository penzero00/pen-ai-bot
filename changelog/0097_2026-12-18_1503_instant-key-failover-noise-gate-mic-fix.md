# 0097 — 1.4.35 Instant Gemini/Groq API-key failover on limit + anti-glitch noise gate + internal mic fixes

- **Date/Time:** 2026-12-18 15:03 +08:00
- **AI model:** Gemini 4 Neon
- **Firmware:** 1.4.35

## Root causes (observed on live `COM7` logs in 1.4.34)

1. **Delayed rate-limit key rotation:** `sttWhisperOnce`, `sttGeminiHeardOnly`, `groqTtsOnce`, `geminiTtsSay`, and `answerCloudText` did not try the remaining saved API key slots (`0..4`) of the active provider on `HTTP 429`/`503`/`401`/`403`; instead they put the provider into a 90 s cooldown or failed over to another provider until the next turn.
2. **Noise / DC glitches caused false `"Chuwi"` wakes:** `[AI] Clip 30944 samples voice 5120 rms 1995 zcr 0.01` passed the clip gate (which only checked high ZCR `> 0.35`, not low ZCR `< 0.035` or high crest factor) and was sent to `gemini-flash-lite-latest`, whose prompt mentioned `"Chuwi"` and returned `heard="chuwi [name ok]"`.
3. **Internal mic driver bugs (`firmware/src/main.cpp`):**
   - `[Mic] Signal on RIGHT slot (L=850 R=32768) — switching` switched `penbotMicPull()` onto the tri-stated right slot (`L/R → GND` is fixed to LEFT), silencing `micEnv` to `0`.
   - `PIN_MIC_SD` (GPIO 6) floated without an internal pull-down, allowing `0xFFFFFFFF` / `R=32768` spikes on the tri-stated half of the I2S frame.
   - `micRecover()` only checked `0x00000000` (not stuck `0xFFFFFFFF`) and drove `PIN_MIC_SCK` via `pinMode` instead of clean `micI2s.end()` + `micStart()`.
   - `renderVoiceDiagScreen()` showed `"WAITING FOR MIC DATA"` while I2S reads paused during AI cloud calls.

## Changes

- `firmware/src/ai_voice.cpp`:
  - Added `isKeyLimitStatus()`, `providerActiveSlot()`, and `aiAdvanceKeyOnLimit()` to switch instantaneously to the next saved Gemini/Groq API key slot (clearing provider cooldowns and retrying within the same call) across `sttWhisperOnce()`, `sttGeminiHeardOnly()`, `answerCloudText()`, `geminiTtsSay()`, and `groqTtsSay()`.
  - Required `chunkZc >= 5` in VAD arming/voicing to block DC steps while keeping `"ch"` fricatives intact; tightened clip gate (`rms >= 115`, `0.035 <= zcr <= 0.34`, `used >= 2048`, `crest <= 7.5` for short clips) and bare name-only gate (`rms >= 130`, `0.04 <= zcr <= 0.32`, `used >= 2048`), with `penbotMicFlush()` on rejected clips.
  - Removed wake-name prompt bias in `sttGeminiHeardOnly()` so silence/noise returns empty `""`.
- `firmware/src/main.cpp`:
  - Enabled internal pull-down on `PIN_MIC_SD` inside `micStart()`.
  - Locked `penbotMicPull()` to the LEFT slot (`gMicSlot = 0`) and triggered `micRecover()` on any continuous flatline (`ppL == 0 && ppR == 0` for `>= 2500 ms`, including stuck `0xFFFFFFFF` and `0x00000000`), using clean `micI2s.end()` + delay + `micStart()`.
  - Updated `renderVoiceDiagScreen()` to show `"MIC PAUSED (AI BUSY)"` during `BUSY`/`TRANSCRIBING`/`THINKING`/`SPEAKING` instead of `"WAITING FOR MIC DATA"`.
- `firmware/include/config.h`: bumped `PENBOT_FIRMWARE_VERSION` `1.4.34` → `1.4.35`.

No changes to locked pins (`SD=6`, `WS=4`, `SCK=5`), Wi-Fi/SoftAP/STA/TX-power, amp volume constants, pack BLK, or wheel/servo power locks.

## Verification

- `python -m platformio run` — see session report.
- `python -m platformio run -e voice-diag` — see session report.
- Not flashed (awaiting user authorization).
