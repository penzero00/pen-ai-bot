# 1.3.45 — Fix Battery Power Outage (3.3V LDO & IP5306), Ultrasonic Close-Pass & Back Cliff 11dB ADC

- **Date & Time:** 2026-12-09 14:28:00 +08:00
- **AI Model:** Gemini 4 Carbon (Medium)

## Changes
- **Fix 3.3V LDO Overload During Emotion Cues & Boot Jingle (`firmware/src/main.cpp`):**
  - Preserved all AI voice & sound volume constants (`AMP_CLEAN_PEAK*`, `AMP_VOICE_VOL_BAT`, `AMP_CUE_PEAK*`, `BOOT_PACK_JINGLE_SCALE`, `penbotAmpPlay`) untouched per `AGENTS.md`.
  - Shaped local synthetic sine cues (`cuePlayNotes`) on battery with a natural bell/chime decay envelope (full initial attack loudness, decaying smoothly across each note instead of a flat 100%-duty sine wave that folds back the DevKit's 3.3V LDO), added a `2 ms` inter-note rail-recovery yield on pack, and flushed `256` zero frames (`16 ms`) at the end of `cuePlayNotes()` and `penbotPlayPcm()` so `MAX98357A` holds zero DC offset on 3V3.
  - Throttled `playWelcomeBootAnimation()` frame cadence on battery to `64 ms` while the concurrent welcome jingle is playing (`40 ms` once finished).
- **Fix IP5306 32-Second Light-Load Shutoff & Backlight Steps (`firmware/include/config.h`, `firmware/src/main.cpp`):**
  - Restored `TFT_BLK_DUTY_BAT` (`26`) and `TFT_BLK_KEEPALIVE_DUTY` (`60` every `8000 ms` when idle) so total 5V current stays above IP5306's `45–70 mA` auto-off floor.
  - Added smooth upward slew limiting (`+3` duty per frame on battery) in `setBacklightDuty()` so brightness transitions never step-load the 3.3V rail.
- **Unbroken Audio / Drivetrain Power Lock (`firmware/src/main.cpp`):**
  - Added `penbotCuePending()` to `powerLock` and `attachNeck()` so wheels and neck stay off from the instant Core 1 requests an emotion cue until Core 0 finishes playback.
  - Added a `180 ms` post-audio cooldown (`gAudioCooldownUntilMs`) on battery in `penbotEndAudio()`/`penbotAudioHold()` so rails recharge before wheels or neck re-engage, and waited for `!gWifiConnecting` + `800 ms` settle before 1-by-1 post-network hardware bring-up.
- **Ultrasonic & Back Cliff Sensor Fixes (`firmware/src/main.cpp`, `firmware/include/config.h`):**
  - Fixed ultrasonic spike filter so `USONIC_SPIKE_MM` only gates sudden **far** jumps (`sampleMm > lastGoodUsonicMm`), allowing approaching hands/obstacles (`sampleMm < lastGoodUsonicMm`) immediately without rejection; cleared ROM JTAG pull-up on `GPIO 42`; raised `USONIC_STOP_DIST_MM` to `100 mm` (`WALL_CLEAR_DIST_MM = 170 mm`) outside HC-SR04's `<3 cm` physical blind zone.
  - Switched `readBackCliffAdc()` (`GPIO 8`, `ADC1_CH7`) to `ADC_11db` median with `CLIFF_BACK_ADC_DESK_MAX` (`2500`) + `150`-count hysteresis scaled onto `0..280`, handling the back module's `~1300 mV` desk resting level without `ADC_2_5db` saturation (`1.25 V`) or `digitalRead` indeterminate-threshold glitches.

## Verification
- `python -m platformio run` compiled cleanly (`esp32-s3-devkitc-1`, `RAM: 22.6%`, `Flash: 50.1%`).
