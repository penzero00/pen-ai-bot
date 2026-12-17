# 0052 — 1.3.90 Flat BLK hard-pin + web-RC priority

- **Date/Time:** 2026-12-16 10:00 +08:00
- **AI model:** Cursor Grok 4.5

## Changes

- Pack backlight: `setBacklightDuty` hard-pins `TFT_BLK_DUTY_BAT` only (no raise path, no live-loop 0↔N flicker that looks like a brightness surge before reboot).
- Web RC feel: disable sustain micro-coast on manual drive; manual ease **0.88**; shorter manual dual stagger **25 ms**.
- Web priority: SoftAP station present or stick input suppresses idle/fidget/roam wheel autonomy; `DRIVE_CMD_TIMEOUT_MS` **1800**.
- Docs lock → **1.3.90**.

## Capacitors (note)

Firmware cannot “maximize” 1000µF storage — caps sit at rail voltage. Best use is exclusive loads + recharge windows so the VM bulk is not emptied by stacked amp/servo/wheels. Do not move 1000µF onto IP5306 5V OUT.

## Verification

- `python -m platformio run` (compile only; flash needs user auth)
