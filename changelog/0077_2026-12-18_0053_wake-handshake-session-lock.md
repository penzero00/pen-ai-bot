# 0077 — 1.4.16 Chuwi handshake + conversation motion lock

- **Date/Time:** 2026-12-18 00:53 +08:00
- **AI model:** Cursor Grok 4.6
- **Firmware:** 1.4.16

## Why

Wake name was hard to trigger on main firmware: idle fidget aborted
captures, short “Chuwi” clips were dropped as too thin, and wheels/neck
could start again in the middle of a conversation. User asked for
always-listen mic (no overlap with wheels/servo, same rule as the
speaker), then **yes → record**, with motion locked until the reply and
**5 seconds of silence**.

## Changes

- Mic I2S stays armed for the wake name whenever house Wi-Fi + a key are
  up. Capture still skips while wheels/servo actually run (no rail stack).
- Speech starts a `penbotVoiceSessionHold` that parks wheels/neck like
  audio. Core 1 `powerLock` includes it. Cliff/wall escape still wins if
  the amp is idle.
- Name-only wake says **“yes”** then force-records the command.
- Follow-up window is **5 s of silence** after talking (`VOICE_SESSION_MS`).
  Speech in that window continues the chat (no wake name). Then motion
  unlocks.
- Shorter wake clip (0.50 s min / 0.40 s quiet; thin gate 0.16 s).
- No neck wiggle during a live conversation. Cues/snore wait out the session.
- Pack BLK, wheel LEDC, Wi-Fi TX, and volume peaks unchanged.

## Verification

- `python -m platformio run -e esp32-s3-devkitc-1` — SUCCESS (RAM 23.0%, Flash 50.5%).
- Not flashed (needs user auth).
