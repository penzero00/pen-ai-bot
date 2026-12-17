# 0071 — 1.4.10 Faster voice + voice-diag wake-name AI chat

- **Date/Time:** 2026-12-17 23:15 +08:00
- **AI model:** Claude Fable 5.2
- **Firmware:** 1.4.10

## Why

Voice and mic work after Groq Orpheus terms were accepted, but replies felt
slow (forced 3 s listen window + Gemini speech 404 before Groq). User also
asked the diagnostic build to run real wake-name AI chat (Chuwi / aliases)
instead of only echoing the transcript.

## Changes

- **End-of-speech:** end after ≥0.8 s once there is ≥0.35 s voiced audio and
  0.35 s quiet (hard cap 2.5 s). Removed the forced 3 s hold.
- **Speech start:** ~0.18 s idle / ~0.12 s in-session (speech-like gate kept).
- **Voice engine order:** Groq Orpheus first when a Groq key exists (Gemini
  stays the chat brain; skips free-tier speech 404).
- **Spoken length:** TTS trim ~140 characters (faster Orpheus).
- **`voice-diag`:** after STT, uses the same wake-name → local yes → AI chat →
  speak path as normal firmware. Screen still shows transcript / STT / TTS.
  Placeholder: "say Chuwi / Chewy + a question".
- Version 1.4.10. No pin / volume / Wi-Fi / locked power constant changes
  (mic map remains SD=6 WS=4 SCK=5 from 1.4.9).

## Verification

- `python -m platformio run -e voice-diag` — SUCCESS (Flash 49.2%).
- `python -m platformio run -e esp32-s3-devkitc-1` — SUCCESS (Flash 50.4%).
- Not flashed / not run on hardware.
