# 1.3.55 — Real PWM on DRV8833 IN pins (actual battery power-surge fix)

**Date & Time:** 2026-12-09 20:35:00 +08:00
**AI Model:** DeepSeek V4.1 Flash Efficient (Codebuff)

## Summary

- **Root cause found:** `writeMotorPair()` in `firmware/src/main.cpp` accepted a
  signed duty value but only used its *sign* (`digitalWrite(HIGH/LOW)`), so every
  wheel start drove the N20 at 100% battery voltage. All the existing battery
  caps — `WHEEL_POWER_PCT_BAT` (48), `WHEEL_DUAL_POWER_PCT_BAT` (40),
  `WHEEL_SPIN_POWER_PCT_BAT` (36), `WHEEL_*_BAT_WIFI_HOLD`, the 32–36% travel
  floors and the soft-start ramp — were dead code for a magnitude that never
  reached the pins.
- That full-voltage dual-N20 stall inrush sagged the 1S cell under the IP5306
  boost's input, collapsing 5V and the ESP32 3.3V LDO. This explains why the
  reboot also happened with a charger on the booster: the charger only feeds the
  battery/boost input, while the motor current spike still comes off the pack.
- **Fix:** added a single `writeMotorPair()` (file scope) that attaches LEDC PWM
  on `AIN1/AIN2/BIN1/BIN2` at `MOT_PWM_HZ` (20 kHz) / `MOT_PWM_BITS` (8) and
  drives the magnitude with `ledcWrite()` (+duty = IN1 PWM, −duty = IN2 PWM,
  0 = both LOW coast). Removed the sign-only lambda inside `TaskCore1Hardware`.
- Added a hard pack ceiling inside `writeMotorPair()`: on battery, no code path
  may command more than `WHEEL_POWER_PCT_BAT` duty, so a future regression in
  the mix/ease math cannot reintroduce full-battery drive.
- `holdMotorsOff()` now clears the PWM outputs when the driver is already
  attached (still uses `digitalWrite(LOW)` during early boot before attach).
- No Wi-Fi/network, audio/voice volume, backlight, or timing constants changed.

## Verification

- `python -m platformio run` → **SUCCESS** (RAM 22.6%, Flash 50.1%).
- Not flashed/tested on the robot in this session: the wheel duty limits now
  actually reach the DRV8833, so the expected on-battery behavior is slower but
  stronger-starting wheels with far lower VM inrush. Confirm on pack and check
  that autonomous nibbles / cliff escape still move the robot.
