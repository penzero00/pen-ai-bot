# 1.3.43 — Battery Power Safety, Sensor Fixes & PWM Motor Drive

- **Date & Time:** 2026-12-09 11:32:21 +08:00
- **AI Model:** Gemini 4 Hydrogen (Medium)

## Changes
- **Concurrent Welcome + Jingle & Staged Bring-Up (`firmware/src/main.cpp`, `firmware/include/config.h`):**
  - Run welcome animation and boot jingle concurrently with split pack backlight (`TFT_BLK_DUTY_WELCOME_PACK_AUDIO = 12`) and gentle jingle scale (`0.30f`, `AMP_CUE_PEAK_BAT = 4200`).
  - Keep all other hardware off until `networkReady == true`, then initialize cliffs, touch, ultrasonic, DRV8833 motors, and neck servo 1-by-1 with `200 ms` gaps.
  - Increased `BootJingle` task stack from `4096` to `8192` bytes and halved `penbotAmpPlay()` stack buffer (`out[512]`).
  - Added `gCueAbort` so a cliff/wall emergency aborts an active emotion cue before engaging motors.
- **Backlight & Power Stability (`firmware/include/config.h`, `firmware/src/main.cpp`):**
  - Lowered `TFT_BLK_DUTY_BAT` (`12`), `TFT_BLK_DUTY_CUE_BAT` (`8`), and `TFT_BLK_KEEPALIVE_DUTY` (`16`) to prevent post-boot brightness spikes on battery.
  - Kept `packSettling` at `TFT_BLK_DUTY_DRIVE_BAT` (`5`).
- **Wi-Fi Protection (`AGENTS.md`):**
  - Added strict directive forbidding unapproved changes to Wi-Fi/networking code, TX power, join/scan/SoftAP logic, or network timing.
- **Sensor Fixes (`firmware/src/main.cpp`, `firmware/include/config.h`):**
  - Fixed back cliff (`GPIO 8`) permanent red-zone latch by setting `CLIFF_BACK_SCALE_DESK = 280` (below `CLIFF_ADC_DESK_MAX - CLIFF_ADC_HYST = 308`) and removing boot polarity auto-inversion.
  - Enabled ultrasonic (`PIN_USONIC_TRIG/ECHO`) once `networkReady && !packSettling`, lowered minimum echo to `50 µs`, and sped up far-jump `usonicEma` recovery.
  - Raised `TOUCH_STEADY_JITTER` (`450`) and `TOUCH_WIRE_SWING_MAX` (`1800`) and added a 12s stuck-touch re-baseline guard on `GPIO 2` to stop false touch + happy+rotate triggers.
- **Motor PWM Drive (`firmware/src/main.cpp`, `firmware/include/config.h`):**
  - Enabled 20 kHz LEDC PWM on DRV8833 motor pins (`writeMotorPair`) with `52–68%` battery duty floors (`WHEEL_AUTO_POWER_PCT = 60`, `WHEEL_DUAL_POWER_PCT_BAT = 62`, `WHEEL_SPIN_POWER_PCT_BAT = 58`) and `35 ms` opposite-spin stagger on battery.

## Verification
- `python -m platformio run` compiled cleanly (`esp32-s3-devkitc-1`, `RAM: 22.6%`, `Flash: 50.0%`).
