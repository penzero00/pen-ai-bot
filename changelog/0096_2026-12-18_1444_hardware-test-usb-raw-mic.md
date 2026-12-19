# 0096 — Enable native USB CDC & raw I2S0 logging on `hardware-test`

- **Date/Time:** 2026-12-18 14:44 +08:00
- **AI model:** Gemini 4 Neon
- **Environment:** `hardware-test` (`firmware/src/diag_main.cpp`)

## Why

User requested a bare-metal A/B check (`hardware-test`, no Wi-Fi/ADC/touch/motors/servo/AI) over the native USB port to confirm whether anything in the main firmware is blocking the mic (`SD=6`, `WS=4`, `SCK=5`).

## Changes

- `platformio.ini`: enabled `-DARDUINO_USB_MODE=1` and `-DARDUINO_USB_CDC_ON_BOOT=1` (plus `-DRGB_BUILTIN=-1`) on `[env:hardware-test]` so `Serial` routes to the native USB CDC port.
- `firmware/src/diag_main.cpp`:
  - Logged `[Mic] Bare-metal I2S0 ready/FAILED SD=6 WS=4 SCK=5` in `setup()`.
  - Computed raw L/R peak-to-peak (`Lpp`, `Rpp`) and 32-bit hex words (`wL`, `wR`) on every chunk and logged `[RecordVU] ...` every 250 ms.

## Verification

- `python -m platformio run -e hardware-test --target upload` & live USB serial capture — see session report.
