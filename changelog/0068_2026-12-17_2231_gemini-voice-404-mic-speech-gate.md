# 0068 — 1.4.7 Gemini voice 404, speech-only mic trigger, 3 s listen window

- **Date/Time:** 2026-12-17 22:31 +08:00
- **AI model:** Claude Fable 5.2
- **Firmware:** 1.4.7

## Why

- The robot answers (text on web UI and display) but plays no sound. The
  user's Gemini usage page shows 9 requests with **6 × 404 NotFound**. The
  firmware tries two hard-coded Gemini speech model names per reply; both
  missing would give exactly this pattern (not confirmed on serial).
- Speech-to-text still reported "Chewey" when it was not said.
- The mic opened on noise/static and cut recordings short.

## Changes (`firmware/src/ai_voice.cpp`, normal and diag builds)

- **Gemini voice model discovery.** Once per boot `geminiTtsSay()` asks
  `GET /v1beta/models` which speech (`tts`) models the key can use ("flash"
  ones first) and uses those; the built-in names are only a fallback.
- **Gemini speech-to-text** uses the alias `gemini-flash-lite-latest` instead
  of the dated `gemini-2.0-flash-lite`.
- **No wake-name hint to Whisper.** The `prompt` field ("<name> robot, also
  Chewy Chewey Cheewee") is removed; Whisper copied it into transcripts on
  unclear audio. Wake-name aliases still match its spellings.
- **Speech-only trigger.** A recording starts only after 0.30 s (0.20 s in a
  session) of sound that is both above the level threshold and has a
  speech-like zero-crossing rate (< 0.30); was 0.18 s / 0.12 s on level alone.
- **3 s listen window.** Once started, the mic stays open at least 3 s, then
  ends after 0.5 s of quiet, hard cap 4 s (`kMax` 3.2 s → 4.2 s). The quiet
  tail is trimmed to 0.3 s before upload. Clip quality (rms / zero-crossing)
  is measured on the loud frames only. Unforced clips need ≥ 0.35 s of voice.
- **Voice status line** now ends with `played <sec> pk<peak> vol<%>`, or
  `NO AUDIO` / `BAD AUDIO FORMAT` when the provider answered but nothing
  playable reached the speaker (previously reported as "played").
- `firmware/include/config.h`: version 1.4.7.
- No Wi-Fi, volume, pin or locked power constants changed.

## Verification

- `python -m platformio run -e voice-diag` — SUCCESS (Flash 49.1%).
- `python -m platformio run -e esp32-s3-devkitc-1` — SUCCESS (Flash 50.4%).
- Not flashed and not run on hardware. Model discovery, the
  `gemini-flash-lite-latest` alias and the mic thresholds are untested live.
