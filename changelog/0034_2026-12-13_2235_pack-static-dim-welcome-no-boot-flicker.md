# 1.3.73 — Pack Boot: Single Static Dim Welcome (No Animated PSRAM Splash)

- **Date & Time:** 2026-12-13 22:35 +08:00
- **AI Model:** DeepSeek V4.1 Flash Efficient (Codebuff)
- **Authorization:** User reported "flicker during boot, then everything shuts off" and asked to fix the battery power problem.

## Root Cause Addressed

- `playWelcomeBootAnimation()` ran the **animated** branded splash on pack: ~19 full `240x240` PSRAM sprite pushes at 8 MHz SPI over 1800 ms, plus a BLK ramp 0→6→4.
- `working-power-management-reference.md` §2.2 / §5 documents this exact path as the IP5306 brownout loop on battery. This code ignored the existing `BOOT_PACK_SKIP_WELCOME` flag.
- Two smaller boot loads were also trimmed: a longer cap soak before Wi-Fi PHY calibration, which is the largest boot current spike after the TFT.

## Summary of Changes

- **[main.cpp](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/src/main.cpp):**
  - Pack branch of `playWelcomeBootAnimation()` now paints **one static welcome frame** with BLK=0, then holds it for `BOOT_PACK_WELCOME_MS` at `TFT_BLK_DUTY_BOOT_PACK` (4). No animation loop, no BLK ramp, no repeated SPI pushes. USB still gets the full animated splash + jingle.
  - `playWelcomeBootAnimation()` and `BOOT_PACK_LIGHT_WELCOME = 1` stay intact; the welcome screen is still shown.
  - Post-idle cap soak before `displayReadySemaphore` (and Wi-Fi start) raised 600 ms → 1200 ms.
- **[config.h](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/include/config.h):**
  - Version `1.3.73`; release note updated. `PENBOT_CUES_ON_PACK 0` and `TFT_BLK_DUTY_WELCOME_PACK = 6` from 1.3.72 stay.

## Verification Status

- `python -m platformio run` (`esp32-s3-devkitc-1`) → **SUCCESS** (`Flash: 50.2%`).
- Not flashed by agent. Needs a battery-only boot test. If boot still cuts off, check battery charge level and the serial reset reason (`ESP_RST_BROWNOUT` = 3V3/LDO sag, no log + hard off = IP5306 boost cut).
