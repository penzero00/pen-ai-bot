# 1.3.56 — Battery-first power classification (false USB mode was the reboot cause)

**Date & Time:** 2026-12-09 21:10:00 +08:00
**AI Model:** DeepSeek V4.1 Flash Efficient (Codebuff)

## Symptom reported

On battery only (no DevKit USB cable, charger unplugged): ~20 s of dark screen with
blinking backlight and speaker static → welcome animation → 3–4 s later the panel goes
to **full brightness** and the robot reboots → bootloop repeating splash + reboot.
No wheel motion at all before the crash.

## Root cause

`usb_serial_jtag_is_connected()` was the single power-rail classifier in all 17 call
sites (`pack`, `packBoot`, `onUsbPower`, CPU clock, Core 0 delay, backlight clamp,
amp gain path). On this N16R8 devkit that flag reports connected when the
USB-Serial-JTAG peripheral is merely enabled — no host, no VBUS provided. With the
flag stuck true on a battery-only boot, the firmware ran the **USB** power profile on a
1S + IP5306 rail:

- `TFT_BLK_DUTY_WELCOME` (**150**, full brightness) instead of `TFT_BLK_DUTY_WELCOME_PACK` (**18**)
- CPU **160 MHz** instead of `BOOT_PACK_CPU_MHZ` (**80**)
- backlight battery clamp bypassed at runtime (`TFT_BLK_DUTY_USB` 36 / cue 22)
- boot jingle started **concurrently** with the PSRAM→SPI splash
- Core 0 Wi-Fi started with **no** `BOOT_PACK_CORE0_DELAY_MS` staging

That combination is the documented IP5306 brownout/OCP loop — and it explains why every
earlier "pack" fix (brightness clamps, staged init, delayed Wi-Fi, cue removal) had no
effect: the pack path was never taken.

The ~20 s dark window is consistent with `LittleFS.begin(true)` mounting/formatting an
invalid image while `BLK` floated high (see below) and with the board resetting before
`setup()` finished.

## Changes

1. **`penbotUsbRail()`** (`firmware/src/main.cpp`) — new single classifier. Returns
   `false` (battery) unless a developer opts in with `PENBOT_USB_POWER_ASSUME=1`. Every
   previous `usb_serial_jtag_is_connected()` power decision now routes through it, so on
   this robot the pack policy is always active: light 18-duty splash, sequential jingle
   at BLK 4, 80 MHz CPU, Wi-Fi delayed, staged sensor/DRV8833/neck bring-up, backlight
   clamp enforced.
2. **Backlight off at the earliest hook** — `initVariant()` and the top of `setup()` now
   drive `PIN_TFT_BLK` LOW *before* `LittleFS.begin()`/`prefs.begin()`. The ST7789 BLK
   input floats high at reset, so the panel previously sat at full backlight through ROM
   boot and the entire filesystem mount/format window.
3. **Amp pins parked LOW** at the top of `setup()` (`BCLK`/`LRC`/`DIN`) so the
   always-enabled MAX98357A (SD tied to 3V3) does not amplify floating-clock noise into
   static before the I2S driver starts.

No Wi-Fi/network logic, no volume constants (`AMP_*`, `BOOT_PACK_JINGLE_SCALE`), and no
pin assignments changed.

## Verification

- `python -m platformio run` → **SUCCESS** (RAM 22.6%, Flash 50.1%).
- Not flashed/tested on hardware in this session. Expected on battery: dim 18-duty
  splash only (never full brightness), no boot jingle before the picture, no amp static,
  Wi-Fi after ~5.2 s, wheels/neck late. If a full-brightness splash still appears, the
  pack path is not being taken and that must be re-investigated.
