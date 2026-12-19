# 0089 — 1.4.29 Restore 1.3.100 wake pickup: Whisper name hint + plain VAD

- **Date/Time:** 2026-12-18 12:47 +08:00
- **AI model:** Claude Opus 5.5 (Claude Code)

## Root cause
I compared `ai_voice.cpp` with 1.3.100 (commit `90b56c5`, when voice wake worked). The wake path has since lost or tightened several things:
1. **The Whisper `prompt` hint with the wake name was removed** (1.4.x). Without it, Groq Whisper never spells the made-up word "Chuwi" ("too we", "you we", "shoo-ee" …), so `mentionsBotName` never matched. This is the main cause.
2. A ZCR "speech-like" gate (< 0.30 / < 0.32) was added on arming and on voiced counting. It undercounts quiet or "ch"-led speech.
3. The end-of-speech silence was raised from 0.30 s to 0.55 s.

## Changes (`firmware/src/ai_voice.cpp`)
- The Whisper multipart request sends the prompt `Chuwi, the robot.` again. The hint-echo filter also rejects transcripts containing "the robot", so noise that only repeats the hint cannot fake a wake.
- Arming and voiced counting use plain `penbotMicVoiced()` again (1.3.100 behaviour). Hiss is still rejected on the finished clip (rms/zcr gate, idle thin gate, STT confidence, weak name-only gate).
- End-of-speech silence is back to **0.30 s**.
- Kept from 1.4.25–1.4.28: relaxed name confidence, wake/chat lock with sensors in safe zone, voice-drive exception.
- `PENBOT_FIRMWARE_VERSION` 1.4.28 → 1.4.29.

No changes to Wi-Fi, amp volume, pack power constants or pins.

## Verification
- `python -m platformio run`: SUCCESS.
- Serial capture on the UART port (COM5) returned 0 bytes, even after an RTS reset, so no log was available. Not yet flashed.
