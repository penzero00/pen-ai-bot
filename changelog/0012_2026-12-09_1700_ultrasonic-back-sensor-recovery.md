# 0012 — Ultrasonic + back cliff sensor recovery

- **Date & Time:** 2026-12-09 17:00:00 +08:00
- **AI Model:** Beam 1.0 (Codebuff)

## Summary

- Relaxed the ultrasonic ping gate in `TaskCore1Hardware`: pings are now suppressed only while the neck servo is actively moving/shedding power (`gNeckPowerShedNow`) instead of whenever it is merely attached (`gNeckActiveNow`), so HC-SR04 keeps reporting on battery/idle.
- Fixed back TCRT baseline learning in `bindBackCliffGpio()` calibration: allow resting desk ADC_11db levels up to `CLIFF_BACK_REF_MAX` instead of clamping any baseline above 2600 to the default (which made `trip11` too low and the sensor read as permanently cliff/dead). Stuck-high suppression now only triggers on a true rail reading (>=3900) and clears once the sensor drops to <=3200.
- Added a guard in the Core 0 network loop that clears a stuck `gWifiJoinQuietLoads` flag when `gWifiConnecting` is false, preventing Core 1 from stranding ultrasonic readiness.
- Bumped firmware to 1.3.51.

## Verification

- `python -m platformio run` succeeded (RAM 22.6%, Flash 50.1%).
```