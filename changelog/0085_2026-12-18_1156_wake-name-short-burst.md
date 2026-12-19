# 0085 — 1.4.25 Wake name: accept short "Chuwi" bursts

- **Date/Time:** 2026-12-18 11:56 +08:00
- **AI model:** Claude Opus 5.5 (Claude Code)

## Root cause
A spoken "Chuwi" was dropped before speech-to-text could match the name:
- Only tonal chunks (ZCR < 0.32) count toward `voiceN`. The "ch" fricative never counts, so "Chuwi" adds only ~0.2–0.26 s of voiced audio.
- An idle capture could only end early after 0.40 s of voiced audio, so a short name padded out to the 3 s cap, and the extra noise made Whisper guess.
- The idle wake gate (≥0.28 s voiced and rms ≥130) and the name-only gate (rms ≥140) then rejected the clip (`Wake ignored (too thin)` / `Name-only ignored`).

## Changes (`firmware/src/ai_voice.cpp`)
- Idle capture now ends early after **0.25 s** of voiced audio (conversation/forced capture stays at 0.40 s).
- Idle wake gate: voiced ≥ **0.22 s**, rms ≥ **115** (was 0.28 s / 130).
- Name-only wake gate: voiced ≥ **0.22 s**, rms ≥ **125** (was 0.28 s / 140).
- Hiss rejection unchanged (`rms < 100 || zcr > 0.35`); alias matching unchanged.
- `PENBOT_FIRMWARE_VERSION` 1.4.24 → 1.4.25.

No Wi-Fi, amp volume, power, motor or pin changes.

## Verification
- `python -m platformio run`: see session result.
- Not yet tested on hardware. Say "Chuwi" at desk distance and watch for `[CMD] Name wake — yes` in serial; check that room noise does not cause false "yes" replies.
