# 1.3.86 — Pack Flat BLK (No Brightness Spike → Reboot)

- **Date & Time:** 2026-12-15 10:15:00 +08:00
- **AI Model:** Cursor Grok 4.5

## Root Cause
After long web wheel holds, BLK climbed from drive floor (**4**) toward pack cruise (**14**). Visible brightness jump + SoftAP/eye SPI resume stacked on recovering VM → IP5306 cut → reboot.

## Changes
- Pack BLK is **flat**: `BAT == DRIVE == AUDIO == KEEPALIVE == BOOT == 4` (no raise target).
- `setBacklightDuty` on pack refuses raises during wheels/neck/audio/Wi‑Fi join/cap recharge/SoftAP client; any future climb is +1 / 250 ms only.
- Post-motion: **2.5 s** raise/eye-SPI hold, **1.2 s** cap recharge, neck released on stop (no SG90 attach spike).

## Verification
- `python -m platformio run` (compile only; flash needs user auth).
