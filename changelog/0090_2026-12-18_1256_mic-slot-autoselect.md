# 0090 — 1.4.30 Mic: auto-select the live I2S slot; raw mic levels in /api/bot/info

- **Date/Time:** 2026-12-18 12:56 +08:00
- **AI model:** Claude Opus 5.5 (Claude Code)

## Root cause (measured on the robot over Wi-Fi)
`GET /api/bot/info` on 1.4.29 after 236 s uptime, with the user calling "Chuwi" repeatedly:
`micEnv=0 micFloor=25 clips=0`, unchanged across repeated polls.
- `micFloor=25` is the clamped minimum, so the filter chain runs. `micEnv=0` means every processed sample is exactly zero. No capture ever started, so STT and the name match never ran. **The wake failures in 1.4.25–1.4.29 came from the mic delivering silence, not from the wake logic.**
- `penbotMicPull` read only the **left** I2S slot (`raw[i*2]`). An L/R→GND INMP441 can show up on either slot of the ESP32-S3 stereo frame.
- The pins match the as-soldered pads: SD=6, WS=4, SCK=5 (`setPins(5, 4, -1, 6)`). No other code uses GPIO 4/5/6.

## Changes (`firmware/src/main.cpp`)
- `penbotMicPull` measures the raw peak-to-peak of **both** slots on every read and switches (sticky, 4× hysteresis) to whichever slot carries signal. The switch is logged as `[Mic] Signal on RIGHT/LEFT slot`.
- `/api/bot/info` gains `mic: {ready, slot, rawPpL, rawPpR, frames}`, so the mic can be checked over Wi-Fi without a serial cable.
- `PENBOT_FIRMWARE_VERSION` 1.4.29 → 1.4.30.

If `rawPpL` and `rawPpR` both stay at 0 while speaking, the SD line carries no data. That is a hardware/solder issue on GPIO 6, the mic's 3V3/GND, or L/R; firmware cannot fix it.

## Verification
- `python -m platformio run`: SUCCESS.
- After flashing: `curl http://<robot-ip>/api/bot/info` and check that `mic.rawPpL`/`rawPpR` are non-zero and `micEnv` rises when you speak.
