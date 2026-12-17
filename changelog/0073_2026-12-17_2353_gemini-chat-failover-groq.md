# 0073 — 1.4.12 Gemini chat 503 → Groq failover (no silent “busy”)

- **Date/Time:** 2026-12-17 23:53 +08:00
- **AI model:** Claude Fable 5.2
- **Firmware:** 1.4.12

## Why

Asking a normal chat question (e.g. biggest planet) made the robot say
**“busy.”** Dashboards showed Gemini **503** and Groq **429**. Chat used a
hard ~9 s deadline: a slow Gemini failure burned the window so Groq never
finished, and the spoken fallback collapsed to a bare “busy.”

## Changes

- On text-provider failure, give the next saved provider a fresh ~10 s window.
- Final failure speaks **“cloud busy try again”** instead of only “busy.”
- Version 1.4.12.

## Verification

- `python -m platformio run -e esp32-s3-devkitc-1` — SUCCESS
- `python -m platformio run -e voice-diag` — SUCCESS
- Not flashed / not run on hardware.
