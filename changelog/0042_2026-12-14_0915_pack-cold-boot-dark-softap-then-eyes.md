# 1.3.81 — Pack Cold-Boot: Dark SoftAP First, Then Eyes

- **Date & Time:** 2026-12-14 09:15 +08:00
- **AI Model:** Cursor Grok 4.5
- **Authorization:** User: "battery power not powering esp32"

## Root Cause

`1.3.80` showed eyes (PSRAM→SPI + BLK) immediately, then Core 0 started SoftAP RF cal within ~400 ms on cold caps. That stack trips IP5306 OCP — board never stays up on battery (“not powering”).

## Summary of Changes

- Pack: `BLK=0` + panel sleep until SoftAP `networkReady` (max 8 s), short cap soak, then first eyes at boot floor.
- `BOOT_PACK_CORE0_DELAY_MS` **1200**, Wi‑Fi delay **400**, settle/neck staging restored a bit.
- Soft bump-escape caps from `1.3.80` kept. Version `1.3.81`.

Expected: ~2–4 s dark, then dim eyes, robot stays powered.

## Verification Status

- `python -m platformio run` (`esp32-s3-devkitc-1`) → **SUCCESS**. Not flashed.
