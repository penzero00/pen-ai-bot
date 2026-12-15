# 1.3.44 — Restore Wheels & Sound Volumes, Fix Back Cliff ADC & Audio/Neck Exclusion

- **Date & Time:** 2026-12-09 11:42:40 +08:00
- **AI Model:** Gemini 4 Hydrogen (Medium)

## Changes
- **Protect Sound / AI Voice Volume (`AGENTS.md`, `firmware/include/config.h`):**
  - Updated `AGENTS.md` to forbid unapproved changes to sound/AI voice volume constants alongside Wi-Fi and networking.
  - Restored `AMP_CLEAN_PEAK_BAT` (`13000`), `AMP_VOICE_VOL_BAT` (`88`), `AMP_CUE_PEAK_BAT` (`5600`), and `BOOT_PACK_JINGLE_SCALE` (`0.50f`).
- **Restore Proven Wheel Drive (`firmware/src/main.cpp`, `firmware/include/config.h`):**
  - Restored `writeMotorPair()` IN/IN `digitalWrite` drive and original `WHEEL_*` constants so wheels spin reliably as before.
- **Strict Audio/Neck/Wheel Power Exclusion (`firmware/src/main.cpp`):**
  - Added `gNeckActiveNow` and updated `penbotBeginAudio()` to wait until both `gWheelsActiveNow` and `gNeckActiveNow` are `false` (plus `60 ms` settle) before starting speaker output.
  - Deferred `bootEmotionRequested` until `neckReadyAt + 800 ms` and `!gWifiConnecting`.
- **Back Cliff & Ultrasonic Fixes (`firmware/src/main.cpp`, `firmware/include/config.h`):**
  - Switched `readBackCliffAdc()` (`GPIO 8`, `ADC1_CH7`) to `readCliffAdcMedian(PIN_CLIFF_BACK_L)` (`ADC_2_5db`), matching the front cliff sensor (`GPIO 14`) per `AGENTS.md`.
  - Increased `USONIC_TIMEOUT_US` (`12000`), `USONIC_MAX_MM` (`2000`), and set `USONIC_CLOSE_CONFIRM` (`3`) for reliable ultrasonic detection.

## Verification
- `python -m platformio run` compiled cleanly (`esp32-s3-devkitc-1`, `RAM: 22.6%`, `Flash: 50.0%`).
