# 0072 — 1.4.11 Stable listen / record / STT (no overlap with speak)

- **Date/Time:** 2026-12-17 23:35 +08:00
- **AI model:** Claude Fable 5.2
- **Firmware:** 1.4.11

## Why

Listening and transcribing overlapped: short mid-phrase pauses ended the
clip early (often name-only), then the follow-up was spoken while STT/TTS
ran and was cut or missed. Screen also returned to LISTENING before the
turn finished.

## Changes (`firmware/src/ai_voice.cpp`)

- **One phrase per turn:** end only after ≥1.5 s idle / ≥1.2 s in-session,
  ≥0.50 s voiced audio, and **0.75 s** of quiet. Hard cap ~4 s. Removed the
  secondary early-end path that cut commands around 2.2 s.
- **Speech-like silence:** mid-capture silence uses the same speech-like
  gate as arming so brief VAD dips do not close the clip.
- **Busy lock:** from clip end through STT/chat/TTS the stage stays
  BUSY → TRANSCRIBING → THINKING → SPEAKING; `penbotMarkEarBusy(15 s)`
  blocks a new capture. LISTENING only after the turn + settle gap
  (~0.9–1.1 s after speak / wake “yes”).
- **Pre-roll** ~0.3 s (`kPre` 4800) so the wake name is kept.
- Version 1.4.11. No pin / volume / Wi-Fi / locked power constant changes.

## Verification

- `python -m platformio run -e voice-diag` — SUCCESS (Flash 49.2%).
- `python -m platformio run -e esp32-s3-devkitc-1` — SUCCESS (Flash 50.4%).
- Not flashed / not run on hardware.
