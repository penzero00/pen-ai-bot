# 1.3.72 — Battery-Only Stability: Pack Emotion Cues OFF (1.3.37 Baseline)

- **Date & Time:** 2026-12-13 22:17 +08:00
- **AI Model:** DeepSeek V4.1 Flash Efficient (Codebuff)
- **Authorization:** User asked to fix the battery-only boot loop/shutdown using `working-power-management-reference.md`, and allowed changing skill/features if needed.

## Root Cause Addressed

- The 1.3.37 anchor held the pack up with **voice-only** audio (`penbotAudioHold()`) and **no cue sequencer**. The current tree still auto-played emotion cues on battery: boot happy chirp after settle, a chirp on every emotion change, and a sleep snore every 5.2 s.
- Each cue powers `MAX98357A` on 3V3 while Wi-Fi/PSRAM/motion run, so the IP5306 boost bites into OCP and the ESP32 reboots. Reboot → boot happy cue again → boot loop. This matches reference §3 (`penbotRequestEmotionCue()` on boot happy) and §4.7 (remove emotion-triggered cue playback to get 1.3.37 stability).

## Summary of Changes

- **[config.h](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/include/config.h):**
  - Bumped `PENBOT_FIRMWARE_VERSION` to `1.3.72` and updated `PENBOT_FIRMWARE_RELEASE`.
  - Added `PENBOT_CUES_ON_PACK 0` — pack emotion cues are opt-in off; voice/TTS is unchanged.
  - Lowered `TFT_BLK_DUTY_WELCOME_PACK` from `12` to `6` to cut 3V3 backlight current during PSRAM bring-up. The light welcome animation (`BOOT_PACK_LIGHT_WELCOME = 1`) stays intact.
- **[main.cpp](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/src/main.cpp):**
  - Added `cuePlaybackAllowed()` gate. It returns `penbotUsbRail()` unless `PENBOT_CUES_ON_PACK` is set (this device is battery-only, so cues stay off).
  - `penbotRequestEmotionCue()` and `cuePlayNotes()` return early when cues are not allowed — no amp power-up, no `penbotBeginAudio`, no `gCuePowerHold`.
  - Core 1 emotion-change cue block now requires `cuePlaybackAllowed()`, so `cueMotionHoldUntil` is never set on pack (wheels are not held).
- **Unchanged:** voice volume constants (`AMP_CLEAN_PEAK*`, `AMP_VOICE_VOL_BAT`, `penbotAmpPlay` scaling), Wi-Fi timing/TX, boot staging (`BOOT_PACK_SETTLE_MS = 9000`, `BOOT_PACK_NECK_DELAY_MS = 11000`), `BOOT_PACK_LIGHT_WELCOME = 1`, and all GPIO pins.

## Verification Status

- `python -m platformio run` (`esp32-s3-devkitc-1`) → **SUCCESS** (`RAM: 22.6%`, `Flash: 50.2%`).
- Not flashed by agent. Battery-only boot and reboot behavior needs a manual pack test.
