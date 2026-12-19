# 0102 — 1.4.40 Back A0 auto-cal ADC_11db (screw-free) + voice-turn hardware lock

- **Date/Time:** 2026-12-18 23:35 +08:00
- **AI model:** Gemini 4 Neon (Medium)
- **Firmware:** 1.4.40

## Changes

1. **Back TCRT5000 `A0` (`GPIO 8`) screw-free auto-calibration (`firmware/include/config.h`, `firmware/src/main.cpp`):**
   - `A0` outputs the raw IR phototransistor voltage directly and is **independent** of the TCRT5000 comparator potentiometer screw / `D0` indicator LED (which is why only the VCC LED is on while `A0` still works).
   - Switched `bindBackCliffGpio()` back to `ADC_11db` and added `readBackCliffA0Median()` + `readBackCliffA0State(frontOnDesk, &backRaw11)`.
   - Auto-calibrates `gBackA0DeskRef` at boot (`CLIFF_BACK_REF_MIN = 50` .. `CLIFF_BACK_REF_MAX = 3600`, fallback `700`), trips on pure analog `A0` (`raw11 > trip` where `trip = min(3850, max(350, ref + 260))`, `clear = trip - 100`, `CLIFF_BACK_D0_AS_CLIFF = 0`), keeps the `>= 4050` stuck-rail safety guard (`2500 ms` while front=desk), and always publishes the live `backRaw11` (`0..4095`) to `globalTelemetry.cliffBackMm`.
2. **Hardware lockdown across `TRANSCRIBING → THINKING → SPEAKING` (`firmware/include/ai_voice.h`, `firmware/src/main.cpp`, `firmware/src/ai_voice.cpp`):**
   - Added `penbotMarkVoiceTurnLock(ms)` / `penbotClearVoiceTurnLock()` / `penbotVoiceTurnLocked()` (`25 s` safety ceiling).
   - Engaged on clip entry into `TRANSCRIBING`, held through `THINKING` and `SPEAKING` (including `"yes"` wake ack and web-injected chat replies), and cleared on every turn completion, local command, or early exit (`!sttOk`, weak wake, `!wantChat`, `hardFail`).
   - Core 1 `TaskCore1Hardware` adds `turnLock = penbotVoiceTurnLocked() && !voiceDriveActive` to `powerLock` (parking wheels, detaching neck, clearing `idleAction`, while keeping cliff/ultrasonic safety armed), and gates `cuePlaybackAllowed()` / `penbotServiceEmotionCues()` / Core 1 emotion cue triggers on `!penbotVoiceTurnLocked()`. Core 0 `{"voice":{...}}` reports `locked` while `penbotVoiceSessionHold() || penbotVoiceTurnLocked()`.
3. **Version bump (`firmware/include/config.h`):**
   - `PENBOT_FIRMWARE_VERSION` `1.4.39` → `1.4.40`. No locked `1.4.0` pack power constants or audio volume constants altered.

## Verification

- `python -m platformio run` (`esp32-s3-devkitc-1`): **SUCCESS** (`RAM: 23.3%`, `Flash: 50.9%`).
- Not flashed (awaiting user authorization).
