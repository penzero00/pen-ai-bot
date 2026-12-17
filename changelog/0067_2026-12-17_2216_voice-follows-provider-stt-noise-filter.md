# 0067 — 1.4.6 AI voice follows the active provider, Groq voice request, STT noise filter

- **Date/Time:** 2026-12-17 22:16 +08:00
- **AI model:** Claude Fable 5.2
- **Firmware:** 1.4.6

## Why

`voice-diag` 1.4.5 on the robot showed: mic OK (`MIC DATA OK (left slot)`),
speech-to-text `groq whisper-large-v3-turbo HTTP 200`, voice
`groq canopylabs/orpheus-v1-english HTTP 400` — so nothing was spoken. The
transcript shown ("cshewwi, also chewywi") was not spoken by the user: it is
Whisper repeating its own hint text on a noise clip. The user also asked that
the voice always comes from the active AI provider (Gemini active → Gemini).

## Changes (`firmware/src/ai_voice.cpp`, normal and diag builds)

- **Voice follows the active provider.** `ttsBuildCandidates()` keeps the
  active provider's engine first. The "last engine that worked" shortcut now
  only reorders the fallbacks and can no longer jump ahead of the active one.
  Other saved keys remain as fallback when the active provider has no voice
  service or its request fails.
- **Groq voice request.**
  - Body reduced to `model`, `input`, `voice`, `response_format` (dropped
    `sample_rate` and `speed`) — suspected cause of the HTTP 400, not confirmed.
  - Input clipped to 200 characters at a word boundary.
  - Retired `playai-tts` attempt removed; Orpheus is the only Groq model tried.
  - Voice presets 1–5 map to Orpheus voices `hannah/autumn/diana/hannah/autumn`.
  - On failure the status line shows Groq's own error message, or
    "accept the Orpheus model terms in the Groq console" when that is the reason.
- **Speech-to-text noise filter (`sttWhisperOnce`).**
  - Request adds `response_format=verbose_json` and `temperature=0`.
  - Clip is rejected when the best segment has `no_speech_prob > 0.60` or
    `avg_logprob < -1.00`; values are shown on the status line (`ns` / `lp`)
    and on serial. Endpoints that return no segments behave as before.
  - Transcripts that echo the wake-name hint ("… robot, also Che…") are
    rejected.
- `firmware/include/config.h`: version 1.4.6.
- No Wi-Fi, volume, pin or locked power constants changed.

## Verification

- `python -m platformio run -e voice-diag` — SUCCESS (Flash 49.1%).
- `python -m platformio run -e esp32-s3-devkitc-1` — SUCCESS (Flash 50.4%).
- Not flashed and not run on hardware. The Groq 400 fix and the noise
  thresholds are untested against the live service.
