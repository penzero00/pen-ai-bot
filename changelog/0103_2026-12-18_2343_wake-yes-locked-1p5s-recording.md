# 0103 — 1.4.41 Wake Chuwi → yes → locked 1.5s-silence recording → transcribe → speak

- **Date/Time:** 2026-12-18 23:43 +08:00
- **AI model:** Gemini 4 Neon (Medium)
- **Firmware:** 1.4.41

## Changes

- `firmware/src/ai_voice.cpp` (`TaskAiVoice`):
  - Enlarged PSRAM capture buffer `kMax` (`3.2 s` → `6.2 s`) to hold full command speech plus `1.5 s` of trailing silence.
  - Tuned idle wake capture (`startNeed = 0.14 s`, `minCapMs = 650 ms`, `silenceEnd = 0.45 s`, `hardCap = 3.0 s`, `voiceN >= 0.14 s`, name-only `rms >= 80.0f`) so `"Chuwi"` / aliases (`chewy`/`chewey`/`cheewee`) wake quickly.
  - Kept `voiceTurnLock` held continuously from wake detection → `"yes"` reply → forced `RECORDING` → `TRANSCRIBING` → `THINKING` → `SPEAKING`, releasing only when speaking finishes or on silence/abort/rejection (`penbotClearVoiceTurnLock()`).
  - Set command/follow-up `RECORDING` (`inConvo || forced`) to wait for **`1.5 s` of silence** (`silenceEnd = 16000 * 15 / 10`, `minCapMs = 800 ms`, `hardCap = 6.0 s`, or `4.5 s` if no speech follows `"yes"`) before trimming trailing silence and moving to `TRANSCRIBING`.
- `firmware/include/config.h`:
  - Bumped `PENBOT_FIRMWARE_VERSION` `1.4.40` → `1.4.41`. No locked `1.4.0` pack power constants or audio volume constants altered.

## Hardware note (Back sensor `A0` still `0 mm` & dead LED)

- If `cliffBackMm` still reads `0 mm` after flashing `1.4.40`+, GPIO 8 is physically reading `~0 V` (e.g., GPIO 8 is still connected to `D0` instead of `A0` with the pot maxed CCW, or the `A0` wire/module is open/shorted to GND). Firmware cannot illuminate the module's comparator `D0` LED or measure a voltage that is `0 V` at the pin.

## Verification

- `python -m platformio run` (`esp32-s3-devkitc-1`): **SUCCESS** (`RAM: 23.3%`, `Flash: 50.9%`).
- Not flashed (awaiting user authorization).
