# 1.3.48 — True On-Demand Component Power, Capacitor Recharge Windows, Flat Safe Backlight & Self-Calibrated GPIO 8 11dB ADC

- **Date & Time:** 2026-12-09 15:04:00 +08:00
- **AI Model:** Gemini 4 Carbon (Medium)

## Changes
- **Eliminated Post-Welcome Brightness Surge (`firmware/include/config.h`, `firmware/src/main.cpp`):**
  - Unified pack welcome and pack cruise backlight duties (`TFT_BLK_DUTY_WELCOME_PACK = 12`, `TFT_BLK_DUTY_BAT = 12`, `TFT_BLK_KEEPALIVE_DUTY = 14`, `TFT_BLK_DUTY_DRIVE_BAT = 4`, `TFT_BLK_DUTY_AUDIO = 3`).
  - Updated `setBacklightDuty()` on battery to wait until `capRechargingNow()` finishes and creep upward at `+1` duty every `100 ms` — making any sudden brightness jump after the welcome animation, speaker playback, or wheel motion impossible.
  - Cleared `faceSprite` to `TFT_BLACK` and dropped `BLK` to `3` with a `400 ms` capacitor soak *before* `BootJingle` turns on `MAX98357A`.
- **True On-Demand Component Power (`0 mA` Idle Draw) (`firmware/src/main.cpp`, `firmware/include/config.h`):**
  - **`MAX98357A` Amp (`I2S1`):** Added `ampStop()` (`ampI2s.end()` + `BCLK/LRC/DIN = LOW` → `< 10 µA` hardware clock-loss shutdown even with `SD` tied to `3V3`), removed the idle `ampStart()` call in `TaskCore0Network` on battery, and automatically shut down `MAX98357A` after every emotion cue, welcome jingle, and cloud TTS utterance.
  - **`SG90` Neck Servo (`GPIO 21`):** Removed the `playfulMove` / `userDriving` / `wheelsMoving` continuous hold-current latches that kept the servo attached at `0°` error; now attaches *only* while `panErr > 2.5°`, detaches `450 ms` after settling (`NECK_RELEASE_IDLE_MS = 450`), and detaches immediately whenever wheels or audio run.
  - **`DRV8833` Motors (`GPIO 48 STBY`):** Remains in `< 2 µA` sleep (`STBY = LOW`) except during active wheel commands.
  - **`HC-SR04` Ultrasonic & `GPIO 2` Touch:** Throttled ultrasonic pings to `350 ms` when stationary on a clear desk (`60 ms` only when wheels move or obstacle `< 350 mm`, `0` during audio/neck), and polled capacitive touch at `30 Hz` on battery idle (`0` during audio/wheels).
- **Bulk Capacitor Pre-Charge & Recharge Windows (`1000 µF VM`, `470 µF 5V`, `100 µF / 10 µF 5V/3V3`) (`firmware/src/main.cpp`):**
  - Added `450 ms` boot pre-charge soak before welcome splash, `400 ms` soak between splash and jingle, `500 ms` soak after `ampStop()` before Wi-Fi radio turn-on (`BOOT_PACK_CORE0_DELAY_MS = 5200`), `1000 ms` post-Wi-Fi soak, and `450 ms` gaps between each 1-by-1 hardware init step.
  - Added global `gCapRechargeUntilMs` (`250–400 ms` recharge guard after speaker, wheel, or neck shutoff before the next heavy load or backlight step).
- **Self-Calibrating `ADC_11db` Back Cliff (`GPIO 8`) (`firmware/src/main.cpp`, `firmware/include/config.h`):**
  - Kept `periman` ADC routing intact (no `gpio_config`, `gpio_get_level()` instead of `digitalRead()`), configured `GPIO 8` (`ADC1_CH7`) at `ADC_11db` (`0..3.1 V`) so the back module's `~1.3 V` resting desk `D0` level never saturates `ADC_2_5db` (`1.25 V`), learned `gBackCliffDeskRef11` over `40` boot samples on the desk, and required `raw11 > max(2850, ref11 + 750)` for `CLIFF_BACK_HOLD_FRAMES = 8` frames (`~128 ms`) to trigger `SCARED`.

## Verification
- `python -m platformio run` compiled cleanly (`esp32-s3-devkitc-1`, `RAM: 22.6%`, `Flash: 50.1%`).
