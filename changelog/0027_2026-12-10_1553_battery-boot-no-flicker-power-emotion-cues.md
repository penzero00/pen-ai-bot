# 1.3.66 — Glitch-Free First-Boot Display, IP5306 Keepalive, Wi-Fi/Core 1 Reboot Guards & Battery Emotion Cues

- **Date & Time:** 2026-12-10 15:53 +08:00
- **AI Model:** Gemini 4 Neon (High)

## Root Causes Addressed

1. **First-boot 20–30 s display flicker & IP5306 shutdown:**
   - `penbotParkBootPinsEarly()` in [main.cpp](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/src/main.cpp) called `gpio_reset_pin()` (which enables the internal pull-up) before configuring output direction and level `0`, allowing brief pull-up glitches on `PIN_TFT_BLK`, `PIN_MOT_STBY`, and `PIN_SERVO_NECK_PAN`.
   - `NativeST7789Display::init()` attached LEDC before `driver->init()` / `driver->fillScreen(ST77XX_BLACK)` and did not disable panel display output (`DISPOFF`) during GRAM clear.
   - `BOOT_PACK_CORE0_DELAY_MS = 4200` + `TFT_BLK_DUTY_BOOT_PACK = 4` + `TFT_BLK_DUTY_BAT = 14` + `TFT_BLK_KEEPALIVE_DUTY = 16` with `+1 / 80 ms` creep prevented the `280 ms` IP5306 keepalive pulse from raising pack load above the ~45–70 mA ~32 s auto-shutoff threshold.
2. **Post-flicker battery reboot triggers & rail contention:**
   - `TaskCore1Hardware` timed out waiting on `networkReady` at `25000 ms`, which could expire before `TaskCore0Network` finished boot STA auto-join + reason-15 retry.
   - `TaskCore0Network` called `startPenBotSoftAP()` before setting `gWifiJoinQuietLoads = true`, `penbotWifiModeSafe()` did not re-assert `disableBrownoutDetector()` around `WiFi.mode()` or feed `TIMERG1` before pausing it, Core 1's network wait did not refresh `disableBrownoutDetector()`, and Step 1–2 calibration loops used `delay()` instead of `vTaskDelay()`.
   - `penbotBeginAudio()`'s `550 ms` wait cap could expire while Core 1 wheel/neck stop and `capRechargingNow()` (`350–500 ms`) were still settling.
3. **Emotion sounds silenced on battery:**
   - `penbotRequestEmotionCue()` returned early whenever `!penbotUsbRail()` (always `false` on battery-first builds), and cue playback lacked `networkReady` / `gWifiConnecting` / `gWifiJoinQuietLoads` / `capRechargingNow()` gating and atomic `gCuePowerHold` handoff.

## Summary of Changes

- **[config.h](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/include/config.h):**
  - Bumped `PENBOT_FIRMWARE_VERSION` to `1.3.66`.
  - Tuned `BOOT_PACK_CORE0_DELAY_MS` to `2800` ms, `TFT_BLK_DUTY_WELCOME_PACK` to `18`, `TFT_BLK_DUTY_BOOT_PACK` to `8`, `TFT_BLK_DUTY_BAT` to `24`, `TFT_BLK_KEEPALIVE_DUTY` to `34`, and `TFT_BLK_KEEPALIVE_MS` to `320` ms.
- **[main.cpp](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/firmware/src/main.cpp):**
  - **Glitch-free boot pin park & ST7789 init:** Updated `penbotParkBootPinsEarly()` to drive `0` and configure `gpio_config_t` output with pull-up disabled and pull-down enabled; updated `NativeST7789Display::init()` to hold `PIN_TFT_BLK` LOW via GPIO across `RST`, wrap `driver->fillScreen(ST77XX_BLACK)` with `driver->enableDisplay(false)`/`true`, and attach LEDC only after PSRAM buffer allocation; smoothed `playWelcomeBootAnimation()` pack ramp (`20 ms` steps, `350 ms` soak).
  - **Power & reboot guards:** Re-asserted `disableBrownoutDetector()` and pre-fed `TIMERG1` in `penbotWifiModeSafe()`; wrapped `startPenBotSoftAP()` in `gWifiJoinQuietLoads` when `!wantSta`; extended Core 1's `networkReady || gWifiConnecting || gWifiJoinQuietLoads` wait to `42000 ms` with periodic `disableBrownoutDetector()` and `vTaskDelay()` in Step 1–2 calibration; updated `setBacklightDuty()` to step `+2 / 25 ms` for cruise/keepalive (`!actionCtx`) and `+1 / 50 ms` for action recovery while still honoring `capRechargingNow()`; extended `penbotBeginAudio()` battery settle wait to `900 ms` with `disableBrownoutDetector()`.
  - **Battery-safe emotion cues:** Re-enabled `penbotRequestEmotionCue()` on battery while gating `penbotRequestEmotionCue()`, `penbotPlayEmotionCue()`, `penbotServiceEmotionCues()`, and Core 1's cue trigger on `networkReady && !gWifiConnecting && !gWifiJoinQuietLoads` (plus `!packSettling` on Core 1 and `!capRechargingNow()` on Core 0); set `gCuePowerHold = true` atomically before clearing `gCueReq` (with safe fallback clear) and extended `cueMotionHoldUntil` by `+250 ms` while keeping cliff escape override (`gCueAbort`) intact.
- **Locked subsystems untouched:** No GPIO pinout, Wi-Fi SSID/channel/TX-power/join/scan logic, or `AMP_*` volume constants were modified, and `playWelcomeBootAnimation()` / `BOOT_PACK_LIGHT_WELCOME = 1` remain active.

## Verification Status

- `python -m platformio run` (`esp32-s3-devkitc-1`) → **SUCCESS** (`RAM: 22.6% / 74,116 B`, `Flash: 50.1% / 2,102,430 B`).
- `python -m platformio device list` → Checked attached serial ports; awaiting user authorization / hardware test on battery-only power.
