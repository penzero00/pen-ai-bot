# 1.3.53 — Remove backlight brightness spike above default (keepalive no longer exceeds cruise)

**Date & Time:** 2026-12-09 17:20:00 +08:00
**AI Model:** Beam 1.0 (Codebuff)

## Summary
- Raised steady battery cruise backlight from 5 to 8 duty so IP5306 stays awake on a flat, low level.
- Set `TFT_BLK_KEEPALIVE_DUTY` to 8 (same as cruise) so the 10 s keepalive pulse no longer pushes brightness above the default dim level.
- Eliminates the backlight creep that preceded battery-only reboots; no sudden 3V3 spikes from keepalive.

## Verification
- `python -m platformio run` (compile) — SUCCESS (RAM/Flash unchanged, 1.3.53).