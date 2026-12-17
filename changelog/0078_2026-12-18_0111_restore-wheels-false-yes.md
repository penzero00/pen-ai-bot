# 0078 — 1.4.17 Restore wheels; no lock until a real wake

- **Date/Time:** 2026-12-18 01:11 +08:00
- **AI model:** Cursor Grok 4.6
- **Firmware:** 1.4.17

## Why

1.4.16 parked the drivetrain on any mic capture (`voiceSession` + `earBusy`
in `powerLock` / `setWheels`). Web RC, idle fidget and danger-zone escapes
died even when PenBot had not said “yes”. Room noise also made Whisper
guess “Chewy” and speak “yes”.

## Changes

- Mic listen / STT no longer zero the wheels. Only a live speaker
  (`penbotAudioHold` / cue) parks N20s + neck.
- Voice session only stops idle fidget, never web stick or cliff/wall.
- Idle name-hunt does not call listen-hold or ear-busy.
- Stronger wake gate so hiss is not treated as “Chuwi”.
- Pack BLK, wheel LEDC, Wi-Fi TX, volume peaks unchanged.

## Verification

- `python -m platformio run -e esp32-s3-devkitc-1` — SUCCESS (RAM 23.0%, Flash 50.5%).
- Not flashed (needs user auth). The board still has 1.4.16 until upload.
