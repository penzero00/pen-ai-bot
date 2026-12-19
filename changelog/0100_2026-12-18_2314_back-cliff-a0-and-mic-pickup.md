# 0100 — 1.4.38 Back cliff A0 analog mode + mic SD pulldown & boot wakeup

- **Date/Time:** 2026-12-18 23:14 +08:00
- **AI model:** Gemini 4 Neon (Medium)
- **Firmware:** 1.4.38

## Changes

1. **Back TCRT5000 cliff sensor updated from `D0` to `A0` (`firmware/include/config.h`, `firmware/src/main.cpp`):**
   - `firmware/include/config.h`:
     - Set `CLIFF_BACK_D0_AS_CLIFF` to `0` so GPIO 8 (`ADC1_CH7`, `ADC_11db`) evaluates strictly by continuous `A0` analog thresholds without digital `gpio_get_level` HIGH voting.
     - Lowered `CLIFF_BACK_REF_MIN` (`400` → `50`) and `CLIFF_BACK_TRIP_FLOOR` (`900` → `450`) to accommodate bright-desk `A0` baselines.
     - Updated comments to document `Back A0 → GPIO 8`.
   - `firmware/src/main.cpp`: Updated `readBackCliffAdc()` header comment for `A0` analog mode.
2. **Mic SD pulldown & boot-only cold-start wakeup (`firmware/src/main.cpp`):**
   - `micStart()`: restored `gpio_pullup_dis((gpio_num_t)PIN_MIC_SD)` and `gpio_pulldown_en((gpio_num_t)PIN_MIC_SD)` after `micI2s.begin(...)` so the tri-stated half of the I2S frame cannot float.
   - `micWarmup()`: checks the initial 15-chunk read; if all samples are flatlined (`lMax <= lMin && rMax <= rMin`), performs **one** clean `micI2s.end()` → `40 ms` delay → `micStart()` → 25-chunk drain (`~400 ms`) and resets filter/noise-floor state at boot only (no runtime `penbotMicPull()` restarts).
   - `penbotMicPull()` remains locked to the LEFT I2S slot (`raw[i * 2]`).
3. **Version bump (`firmware/include/config.h`):**
   - `PENBOT_FIRMWARE_VERSION` `1.4.37` → `1.4.38` (`PENBOT_FIRMWARE_RELEASE`: `"Back cliff A0 analog mode + mic SD pulldown & boot wakeup"`).
   - No changes to locked `1.4.0` pack power constants, audio volume constants, or INMP441 pins (`SD=6`, `WS=4`, `SCK=5`).

## Verification

- Live check: `http://192.168.1.49/api/bot/info` timed out and `python -m platformio device list` found no attached serial port.
- `python -m platformio run` (`esp32-s3-devkitc-1`): **SUCCESS** (`RAM: 23.3%`, `Flash: 50.8%`).
- Not flashed (awaiting user authorization).
