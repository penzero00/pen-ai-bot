# 1.3.49 — IP5306 Cruise Floor, Zero-Inrush I2S Idle, Live GPIO 8 Telemetry & Blinking-Cliff Cooldown

- **Date & Time:** 2026-12-09 15:41:24 +08:00
- **AI Model:** Gemini 4 Hydrogen (Medium)

## Changes
- **IP5306 Light-Load Shutdown & Zero-Inrush Audio Idle (`firmware/include/config.h`, `firmware/src/main.cpp`):**
  - Restored `TFT_BLK_DUTY_BAT = 24` and `TFT_BLK_KEEPALIVE_DUTY = 36` (with `+1` / `60 ms` upward slew and `gCapRechargeUntilMs` guard) so idle 5V draw stays safely above IP5306's `45–70 mA` auto-off threshold without sudden brightness spikes.
  - Removed `ampStop()` (`ampI2s.end()` + `ampI2s.begin()`) cycling that caused repeated `MAX98357A` wake-up inrush spikes on `3V3`; instead `I2S1` stays initialized once and flushes `256` zero frames (`0 DC`) after every cue/TTS.
- **Back Cliff Sensor Live Telemetry & Blinking-LED Cooldown (`firmware/src/main.cpp`):**
  - Exposed raw `gBackCliffRaw11` (`0..4095` at `ADC_11db`) on `globalTelemetry.cliffBackMm` for live dashboard potentiometer tuning instead of a static `400`.
  - Added a `1200 ms` `cliffEscapeCooldownUntil` guard on `cliffEscapeLatched` so a blinking/unadjusted back `TCRT5000` LED cannot endlessly spam forward wheel bursts and `SCARED` cues.

## Verification
- `python -m platformio run` compiled cleanly (`esp32-s3-devkitc-1`, `RAM: 22.6%`, `Flash: 50.1%`).
