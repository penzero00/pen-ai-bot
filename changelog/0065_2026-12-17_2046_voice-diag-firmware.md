# 0065 — 1.4.4 Mic + speaker diagnostic firmware (`voice-diag`)

- **Date/Time:** 2026-12-17 20:46 +08:00
- **AI model:** Claude Fable 5.2
- **Firmware:** 1.4.4

## Why

AI voice is silent on the robot, the wake name is not detected, and the web
voice test does nothing. A dedicated build was requested that shows what the
mic heard and speaks it back using the saved AI voice configuration.

## Changes

- `platformio.ini`: new `[env:voice-diag]` — extends the normal env and adds
  `-DPENBOT_VOICE_DIAG=1`. `upload_port` stays unset.
- `firmware/include/config.h`: version 1.4.4; `PENBOT_VOICE_DIAG` defaults to 0
  (normal firmware behaviour is unchanged).
- `firmware/src/main.cpp` (diag build only):
  - Core 1 skips the whole behaviour loop: wheels and neck stay off, no idle
    moves, no emotion cues. Only the amp/mic rail is ever active.
  - New `renderVoiceDiagScreen()` status page: home Wi-Fi, AI provider, volume,
    stage (SPEAKER TEST / LISTENING / RECORDING / TRANSCRIBING / SPEAKING), live
    mic level bar with speech-threshold marker, clip count, **HEARD** text,
    last speech-to-text result, last voice (speaker) result.
  - The local `onUsbPower` lambda in the Core 1 task is no longer referenced;
    its 13 call sites now call `penbotUsbRail()` directly (same function it
    wrapped — no behaviour change).
- `firmware/src/ai_voice.cpp`:
  - `aiVoiceDiagSnap()` + stage tracking for the screen (`ai_voice.h`:
    `VoiceDiagSnap`).
  - Diag build only: always listening (ignores the listen setting), plays the
    built-in "Hello" clip once ~6 s after boot (speaker check with no internet),
    then every speech clip → saved speech-to-text provider → shown on screen →
    spoken back through the saved AI voice (`talkSay`). No wake name, no AI
    chat, no commands.
- No Wi-Fi, TX power, audio volume, pin, or locked power constants changed.

## Verification

- `python -m platformio run -e voice-diag` — SUCCESS (Flash 49.0%).
- `python -m platformio run -e esp32-s3-devkitc-1` — SUCCESS (Flash 50.3%).
- Not flashed and not run on hardware (`platformio device list` showed no port).
