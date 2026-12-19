# 0098 — 1.4.36 Fix `micRecover()` wakeup pop loop, STT noise fallback, and `HTTP 503` 10s freeze

- **Date/Time:** 2026-12-18 15:23 +08:00
- **AI model:** Gemini 4 Neon
- **Firmware:** 1.4.36

## Root causes (observed on live `192.168.1.49` `/api/bot/info`, v1.4.35)

1. **Self-inflicted `micRecover()` pop loop (`firmware/src/main.cpp`):**
   - `recoveries: 8` in 156 s: `micRecover()` restarted `I2S_NUM_0` every ~12.5 s when flatlined (`ppL == 0 && ppR == 0` for 2.5 s) and drained only 8 frames (128 ms) — shorter than INMP441's ~300 ms wakeup settle — injecting `ppL=21845` / `micEnv=344` wakeup pops that triggered false clips.
2. **Whisper noise-reject fell through to Gemini `HTTP 503` × 5 keys (`firmware/src/ai_voice.cpp`):**
   - `groq: ignored noise (hint echoed back)` fell back to `gemini-flash-lite-latest`, which hit `HTTP 503`. Because `isKeyLimitStatus()` included `503`, it retried all 5 Gemini keys (`loopAgeMs: 10355 ms`) and returned `sttOk = false` (`TRANSCRIBING` → `LISTENING` without speaking `"yes"`).
3. **Gemini STT returned `""` on `"Chuwi"` & STT pinned to slow Gemini:**
   - Removing `"Chuwi"` completely from `sttGeminiHeardOnly()` caused Gemini to return empty `""` on the non-English wake name; `gSttWinner` also kept STT pinned on Gemini instead of preferring fast Groq Whisper first.

## Changes

- `firmware/src/main.cpp`:
  - `micRecover()` now drains 25 chunks (400 ms) and resets `noiseFloor = 60.0f` afterward so INMP441 wakeup pops never reach `TaskAiVoice`.
  - `penbotMicPull()` requires 5 s of flatline, backs off (`10 s → 30 s → 60 s`), and caps at 3 consecutive recoveries until live signal returns (`gMicRecoverStreak`).
- `firmware/src/ai_voice.cpp`:
  - Restricted `isKeyLimitStatus()` to per-key quota/auth (`429`, `401`, `403`) so server-wide `503` fails over immediately instead of retrying 5 keys (`answerCloudText` uses `isKeyLimitStatus()` for key retry too).
  - Added `noiseRejected` out-param to `sttWhisperOnce()` / `sttRunEngine()` so `sttTranscribe()` prefers Groq Whisper first and stops immediately when Whisper `HTTP 200` already rejected a clip as noise.
  - Balanced `sttGeminiHeardOnly()` prompt so clearly spoken `"Chuwi"`/`"chewy"` transcribes as `"Chuwi"` while silence/noise returns `""`.
  - Tuned clip & name-only low-ZCR floor (`0.025`, `used >= 1536`, name-only `rms >= 125`) to admit deeper voices while still dropping `zcr=0.01` DC glitches.
- `firmware/include/config.h`: bumped `PENBOT_FIRMWARE_VERSION` `1.4.35` → `1.4.36`.

No changes to locked pins (`SD=6`, `WS=4`, `SCK=5`), Wi-Fi/SoftAP/STA/TX-power, amp volume constants, pack BLK, or wheel/servo power locks.

## Verification

- `python -m platformio run -e voice-diag` — see session report.
- `python -m platformio run` — see session report.
- Not flashed (awaiting user authorization).
