# 0069 — 1.4.8 Gemini voice 404 → Groq speech fallback

- **Date/Time:** 2026-12-17 22:52 +08:00
- **AI model:** Claude Fable 5.2
- **Firmware:** 1.4.8

## Why

Gemini chat works (text on web/robot) but the speaker stays silent. The user's
Gemini usage page shows clusters of **404 NotFound** on speech requests. Boot
Hello still plays, so the amp is fine. Cloud voice was failing while Gemini
remained the active chat provider.

## Changes (`firmware/src/ai_voice.cpp`)

- Gemini chat stays the active brain; only **spoken voice** falls back.
- After Gemini speech returns 404 for this key, skip Gemini TTS for the rest
  of the boot and use Groq/OpenAI for speech.
- Dropped invalid model id `gemini-2.5-flash-tts` (always 404).
- Stronger Groq key pickup for voice (including legacy prefs via
  `fillSpeechFallback`).
- Longer download window for Groq Orpheus (~18 s / ~12 s) so clips are not
  cut off.
- Candidate list size 2 → 3.
- Version 1.4.8.

## Verification

- `python -m platformio run -e voice-diag` — SUCCESS (Flash 49.1%; earlier
  parallel build hit a one-off linker fail, clean rebuild OK).
- `python -m platformio run -e esp32-s3-devkitc-1` — SUCCESS (Flash 50.4%).
- Not flashed / not run on hardware.
