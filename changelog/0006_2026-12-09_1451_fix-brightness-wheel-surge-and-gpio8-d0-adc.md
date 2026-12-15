# 1.3.47 — Fix Simultaneous Brightness-Up + Wheel Surge & GPIO 8 D0 ADC Periman Drop

- **Date & Time:** 2026-12-09 14:51:00 +08:00
- **AI Model:** Gemini 4 Carbon (Medium)

## Root Cause & Changes
- **Why Display Suddenly Brightened Along With Wheel Movements & Rebooted (`firmware/src/main.cpp`, `firmware/include/config.h`):**
  - Holding `BLK = 5` throughout the 9-second `packSettling` window meant that on the exact tick `packSettling` ended, three loads fired simultaneously: (1) `BLK` ramped up from `5 -> 28`, (2) `companionArmed` unlocked the false-triggered back-cliff forward wheel escape (`manualDrive = true`, bypassing `WHEEL_STAGGER_MS` so both N20 motors slammed to 100% stall current simultaneously), and (3) `neckReadyAt` (`9000 ms`) attached the SG90 servo on 5V.
  - **Fix:**
    - Settle `BLK` smoothly to `TFT_BLK_DUTY_BAT` (`24`, with `TFT_BLK_KEEPALIVE_DUTY = 26`) right after `networkReady` while wheels and neck are still locked off (`1.3.37` rule), and drop `BLK` to `TFT_BLK_DUTY_DRIVE_BAT` (`5`) **inside `setWheels()` / `writeEqualReverseDuty()` before `setMotorEnable(true)`** so the display always dims *before* wheels draw current.
    - Enforce `40–70 ms` left-then-right dual-wheel start stagger on **all** battery wheel starts from rest (`!usb && dual && !dualWasActive`, including `cliffAdvancing`, `IDLE_ROAM_SPEED`, `WHEEL_FIDGET`, `equalRevLock`, and `oppositeSpin`) so `DRV8833` never hits the `1000 µF` `VM` cap with 2x simultaneous stall inrush.
    - Offset `BOOT_PACK_NECK_DELAY_MS` to `11500 ms` (`+2.5 s` after `BOOT_PACK_SETTLE_MS = 9000 ms`) so settle end and servo attach never coincide.
- **Why Back Cliff (`GPIO 8`, `D0` Same as Front `GPIO 14`) False-Triggered (`firmware/src/main.cpp`):**
  - Two Arduino-ESP32 3.x bugs broke `GPIO 8` ADC: (1) `bindBackCliffGpio()` called `gpio_config()` which forced `FUNC_GPIO` on `IO_MUX_GPIO8_REG` and dropped ADC routing (explicitly warned against in `touch_diag_main.cpp` line 148), and (2) `digitalRead(PIN_CLIFF_BACK_L)` in the 60Hz loop invoked Arduino 3.x `periman` (`ESP32_BUS_TYPE_GPIO`), detaching `ADC_ONESHOOT` every frame.
  - **Fix:** Removed `gpio_config()` from `bindFrontCliffGpio()` and `bindBackCliffGpio()`, replaced `digitalRead()` with `gpio_get_level()` (matching `touch_diag_main.cpp`), and used the exact same `ADC_2_5db` `readCliffAdcMedian(PIN_CLIFF_BACK_L)` `D0` path as front `GPIO 14` (`<= 650` LM393 `D0 LOW` = desk `280`, `> 850` `D0 HIGH` = cliff `400`).

## Verification
- `python -m platformio run` compiled cleanly (`esp32-s3-devkitc-1`, `RAM: 22.6%`, `Flash: 50.1%`).
