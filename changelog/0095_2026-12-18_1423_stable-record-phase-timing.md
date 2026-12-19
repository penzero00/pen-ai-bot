# 0095 — 1.4.34 Stable recording window + stuck-high mic live check

- **Date/Time:** 2026-12-18 14:23 +08:00
- **AI model:** Gemini 4 Neon
- **Firmware:** 1.4.34

## Why

1. **Listening/recording phase cut off prematurely:** `minCapMs` (550 ms idle / 700 ms in-convo) and `silenceEnd` (350 ms) ended capture right after `"Chuwi"` or on short mid-sentence pauses before the user finished speaking, jumping straight to `TRANSCRIBING`. In addition, `listenNowFlag` ignored `nextListenMs` (starting forced recording at 0 ms on `"yes"` echo) and `startNeed` (0.10 s) armed too eagerly on brief glitches.
2. **Stuck-HIGH false live status:** `penbotMicPull()` treated `anyNonZero` (`0xFFFFFFFF` / `-1`) as `gMicLastLiveMs`, reporting `signalLive: true` even when `ppL == 0 && ppR == 0` on a floating/stuck-high `SD` line.

## Changes

- `firmware/src/ai_voice.cpp`:
  - Expanded `kMax` from `3.2 s` (`51200`) to `4.2 s` (`67200`).
  - Made `listenNowFlag` wait for `nextListenMs` (`>= 0`) and increased post-`"yes"` `nextListenMs` settle gap to `450 ms`.
  - Restored `startNeed` to `0.15 s` idle / `0.12 s` in-convo, `enoughVoice` to `0.25 s` idle / `0.35 s` command, `minCapMs` to `1000 ms` idle / `1200 ms` command, `silenceEnd` to `0.60 s` idle / `0.75 s` command, hard cap to `4000 ms`, and forced silence timeout to `3500 ms`.
- `firmware/src/main.cpp`:
  - Updated `penbotMicPull()` so `gMicLastLiveMs` advances only when `ppL > 0 || ppR > 0` (varying signal); stuck-HIGH (`0xFFFFFFFF` with `ppL == 0 && ppR == 0`) still resets `gMicZeroSinceMs` without reporting live signal.
- `firmware/include/config.h`: bumped `PENBOT_FIRMWARE_VERSION` `1.4.33` → `1.4.34`.

No changes to locked pins (`SD=6`, `WS=4`, `SCK=5`), Wi-Fi/SoftAP/STA/TX-power, amp volume constants, pack BLK, or wheel/servo power locks.

## Verification

- `python -m platformio run -e voice-diag` — see session report.
- `python -m platformio run` — see session report.
- Not flashed (awaiting user authorization).
