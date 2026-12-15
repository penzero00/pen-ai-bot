# 1.3.60 — Keep Welcome Animation, Remove Boot-Loop LCD Overlay, Restore IN/IN Wheels & Fast Sensor Arming

- **Date & Time:** 2026-12-09 20:25:00 +08:00
- **AI Model:** Gemini 4 Neon (Medium)

## Summary of Changes

- **Boot Welcome Animation Mandate ([AGENTS.md](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/AGENTS.md), [config.h](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/include/config.h), [main.cpp](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/src/main.cpp)):**
  - Added a strict directive in [AGENTS.md](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/AGENTS.md) forbidding removal or skipping of the boot welcome animation (`playWelcomeBootAnimation()` / `BOOT_PACK_LIGHT_WELCOME = 1`).
  - Re-enabled `BOOT_PACK_LIGHT_WELCOME = 1` in [config.h](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/include/config.h) (`BOOT_PACK_WELCOME_MS = 1800`) and removed the post-splash black-frame wipe and `400 ms` + `300 ms` dark pauses inside `playWelcomeBootAnimation()` so the welcome animation hands off cleanly to `EMOTION_IDLE` eyes.
- **Removed Boot-Loop LCD Diagnostics & ~15s Boot Stall ([main.cpp](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/src/main.cpp), [config.h](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/include/config.h)):**
  - Removed `renderBootDiagnostics()`, `crashLoop` / `safeBoot` LCD screen blocks in `TaskCore1Hardware`, and the `4.5 s` / `12 s` `safeExtra` Core 0 delays in `setup()`.
  - Raised `TFT_BLK_DUTY_BOOT_PACK` from `4` to `8` (matching `TFT_BLK_DUTY_BAT = 8` at `5 kHz` PWM) and kept `BLK = 0` during `ST7789` hardware reset + `300 ms` pre-charge soak, eliminating low-duty LED flicker and multi-step brightness pumping.
- **Restored Working Wheels & Fast Sensor Arming ([main.cpp](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/src/main.cpp), [config.h](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/include/config.h)):**
  - Restored proven IN/IN `digitalWrite` pairing in `motorPwmAttach()`, `writeMotorPair()`, and `holdMotorsOff()` (matching `1.3.37` / `wheel_diag_main.cpp`) so 3V N20 motors are no longer starved below breakaway voltage by 20 kHz low-duty PWM or LEDC channel conflicts.
  - Changed `networkStable` in `TaskCore1Hardware` from `networkReady && (homeWifiConnected() || nowMs >= 30000)` to `networkReady`, and tightened `BOOT_PACK_CORE0_DELAY_MS` (`2400`), `BOOT_PACK_SETTLE_MS` (`3000`), `BOOT_PACK_NECK_DELAY_MS` (`5000`), and `BOOT_COMPANION_ARM_MS` (`1500`) so cliff, ultrasonic, touch, and wheel control arm within ~3s of `networkReady` even without house Wi-Fi.
- **Locked subsystems untouched:** No GPIO pinout, Wi-Fi SSID/channel/TX-power/join/scan logic, or audio/voice volume constants were modified.

## Verification Status

- `python -m platformio run` (`esp32-s3-devkitc-1`) → **SUCCESS** (`RAM: 22.6% / 74,124 B`, `Flash: 50.1% / 2,100,922 B`).
- `python -m platformio device list` → No serial device currently connected; plug the ESP32-S3 into USB and run `python -m platformio run --target upload` to flash `1.3.60`.
