# 1.3.52 — Lowest Default LED Brightness, Persistent Ultrasonic Danger Zone, Welcome Jingle Removed, Realtime Ultrasonic

**Date & Time:** 2026-12-09 17:10 +08:00
**AI Model:** Beam 1.0 (Freebuff)

## Summary
- Set the default (battery cruise) TFT backlight duty to the lowest level (`TFT_BLK_DUTY_BAT = 5`) to conserve power; IP5306 keepalive pulse still maintains the auto-off floor.
- Danger zone now stays active as long as the ultrasonic trigger remains in the red zone: the reverse window extends every frame while blocked, so backing no longer stops after a single nibble; sector scan is suppressed while actively reversing.
- Removed the welcome animation jingle sound (`bootWelcomeJingleTask` no longer plays `kWelcomeCue`); `bootJingleDone` is set immediately so Core 1 arming is not delayed.
- Restored realtime ultrasonic sensing by pinging at the fast cadence (`USONIC_PING_GAP_MS`, 60 ms) whenever the power rail is free, instead of throttling to 350 ms when idle.

## Verification
- `python -m platformio run` succeeded (RAM 22.6%, Flash 50.1%).
- Hardware flashing and live telemetry verification still required (no physical ESP32-S3 available in this session).