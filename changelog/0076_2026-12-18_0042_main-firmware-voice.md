# 0076 — 1.4.15 Main firmware Chuwi voice (mic + speaker + AI)

- **Date/Time:** 2026-12-18 00:42 +08:00
- **AI model:** Cursor Grok 4.6
- **Firmware:** 1.4.15

## Why

User: put the working diagnostic AI voice into the **main** firmware so mic,
speaker, and Chuwi wake-name chat work with wheels/neck still on, without
regressing the locked pack power rail.

## Changes

- Default env (`esp32-s3-devkitc-1`) already compiled the proven `ai_voice.cpp`
  path (as-soldered mic SD=6/WS=4/SCK=5, Groq Orpheus TTS, Gemini chat
  failover, wake-name gate). `voice-diag` remains motors-off + status page only.
- Main: if an API key is saved, listen is forced on (same as working diag),
  and NVS `aiListen` is restored to 1 if it had been off.
- Listen-hold while capturing is 4 s so idle fidget cannot abort a ~3 s
  utterance. Wheels/neck still stop for `penbotBeginAudio` / `penbotEarBusy`.
- **Not changed:** pack BLK=4, wheel LEDC/breakaway/ease, Wi-Fi TX, audio
  volume peaks, cue sound-first sequence, amp/mic/servo/N20 exclusivity.
- No boot Hello on pack (boot jingle / greeting stay off). Dashboard Voice
  Test still plays the local Hello clip; cloud replies use `talkSay`.

## Verification

- `python -m platformio run -e esp32-s3-devkitc-1` — SUCCESS (RAM 23.0%, Flash 50.4%).
- Not flashed (needs user auth). Flash **default env**, not `-e voice-diag`.
