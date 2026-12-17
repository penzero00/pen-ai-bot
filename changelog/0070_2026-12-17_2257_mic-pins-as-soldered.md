# 0070 — 1.4.9 Mic I2S pins match as-soldered wiring

- **Date/Time:** 2026-12-17 22:57 +08:00
- **AI model:** Claude Fable 5.2
- **Firmware:** 1.4.9

## Why

Voice-diag reported `NO SIGNAL`. User confirmed the mic is wired
`SD→GPIO6`, `WS→GPIO4`, `SCK→GPIO5` (VDD 3V3, GND and L/R to central
ground). Firmware still expected the old map `SD4 / WS5 / SCK6`. User
asked to update firmware to the current wiring (not rewire the robot).

## Changes

- `firmware/include/config.h`: `PIN_MIC_SD=6`, `PIN_MIC_WS=4`,
  `PIN_MIC_SCK=5`; version 1.4.9.
- Locked pinout docs updated to match: `AGENTS.md`, `README.md`,
  `PIN_MAPPING.md`, `sound_diag_main.cpp` comment.
- Same GPIO set (4/5/6); only the three signal roles swapped. Amp pins
  unchanged. No volume / Wi-Fi / power constants changed.

## Verification

- `python -m platformio run -e voice-diag` — SUCCESS (Flash 49.1%).
- `python -m platformio run -e esp32-s3-devkitc-1` — SUCCESS (Flash 50.4%).
- Not flashed / not run on hardware.
