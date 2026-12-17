---
name: penbot-power-hardware
description: Use when editing or debugging PenBot ESP32-S3 boot sequence, battery power management, ST7789 display/backlight, procedural eye states/HUD (EMOTION_*, drawBatteryHud), DRV8833/N20 motors, SG90 neck servo, TCRT5000/HC-SR04/touch sensors, MAX98357A amp/INMP441 mic, FreeRTOS Core 0/1 tasks, PSRAM/Flash platformio.ini config, or WDT/boot-loop diagnostics.
---

# PenBot Power, Hardware, FreeRTOS & Display Spec

Before editing any boot, backlight, audio/cue, motor, neck servo, sensor, or timing code, check `working-power-management-reference.md` and `firmware/include/config.h`.

## 1. Procedural Eye States & HUD Rules (ST7789 240×240)

All facial expressions are rendered procedurally at **60FPS** inside a `240x240` 16-bit `TFT_eSprite` allocated in PSRAM (`firmware/src/main.cpp` and mirrored in `web-dashboard/index.html`):

1. **Upper-Right Battery HUD (`drawBatteryHud`)**: Every frame renders the compact battery icon (reduced length: `27px`) with the percentage number (`88%`) centered directly **inside** the battery in the top-right corner (`x: 204–231, y: 8–22`). **DO NOT** display Pan/Tilt degree text on the LCD.
2. **`EMOTION_IDLE` (`0`)**: Neon cyan rounded rectangles with natural blinking every ~2.1 seconds and subtle sine-wave breathing.
3. **`EMOTION_HAPPY` (`1`)**: Emerald green curved anime arc eyes (`^ ^`) rendered directly with thick curved strokes/arcs, zero black cutout residue. Triggered via AI response or tapping the GPIO 2 brass screw.
4. **`EMOTION_ANGRY` (`2`)**: Crimson red eyes with sharp diagonal upper-brow slants and smooth rounded corners, rendered directly with zero black cutout residue.
5. **`EMOTION_THINKING` (`3`)**: Warm gold alternating big and small eyes looking above, switching which eye is raised every ~2.6 seconds (`tick / 160`), centered in place horizontally (`X: 38, 138`) with natural idle-style blinking (`tick % 130 < 5`). **NO eyebrow, NO mouth, and NO top loading dots.**
6. **`EMOTION_SLEEP` (`4`)**: Dim slate closed eye lines with a floating, fading **`z Z Z` snoring animation** drifting upward from the right eye.
7. **`EMOTION_SCARED_CLIFF` (`5`)**: Single-edge cliff red-zone — **hold** escape while still red (front → reverse, back → forward). Face: high-frequency shivering cyan **`> <`** (no mouth/pupils). Both sensors red for **`LIFT_SCARED_MS` (1500)** also shows scared (wheels stop while held).
8. **`EMOTION_DIZZY_PICKUP` (`6`)**: Both TCRT red for **`LIFT_DIZZY_MS` (5000)** — opposite-spin wheel kicks + counter-rotating magenta spiral eyes (**no mouth / no halo stars**).

## 2. Battery-Only Power-First Mandate (STRICT)

- **Every firmware, UI-command, sensor, audio, display, or motion change MUST be designed and verified against the battery-only (`!usb_serial_jtag_is_connected()`, 1S Li-ion + IP5306 5V boost + 3.3V LDO) state FIRST — never assume USB 5V headroom.**
- Before editing boot, backlight, audio/cue, motor, neck servo, sensor, or timing code, check `working-power-management-reference.md` **§0 (LOCKED 1.4.0)** and `AGENTS.md` → **LOCKED Pack Power Management**. Do not regress those constants without explicit user authorization + pack re-validation.
- Ensure:
  1. **Single heavy rail at a time on pack:** Never overlap `MAX98357A` speaker output (`3V3`), `ST7789` full-frame PSRAM→SPI pushes / elevated `BLK` (`3V3`), `SG90` neck servo (`5V`), and dual `N20` motors (`VM`).
  2. **Flat pack BLK (1.3.86):** `TFT_BLK_DUTY_BAT == DRIVE == AUDIO == KEEPALIVE == **4**`. Instant dim only; **never** climb brightness after motion (4→14 spike → reboot). Dim to floor *before* `DRV8833 STBY` goes `HIGH`; both wheels start together with identical duty (no stagger/trim on normal drive; only cliff/wall escape staggers `40 ms`, non-blocking); keep eye SPI frozen while wheels are driven and throttled for `PACK_POST_MOTION_EYE_MS` after stop. Safety faces (scared/dizzy/angry) are the one exception: they push every `500 ms` with the motors coasted for the push.
  3. **IP5306 keep-alive & LDO safety:** Never introduce brightness pulses above pack cruise, or SoftAP web RC at full dual/spin without radio-hold + sustain derate (after **1400** ms → cruise duties). Idle, touch, lift and escape moves run at the **42%** auto floor (`WHEEL_AUTO_BREAKAWAY_PCT`), never at web duty (that switched the pack off within 5 minutes).

## 3. FreeRTOS Core Separation (STRICT)

- **Core 0 (`TaskCore0Network`):** Handles Wi-Fi connection, SoftAP (`PenBot-Setup`), `ESPAsyncWebServer`, WebSocket JSON parsing, NVS `VoiceConfig` / API-key storage, and HTTPS AI API calls.
- **Core 1 (`TaskCore1Hardware`):** Runs a deterministic `60Hz` (`16ms`) loop polling `TCRT5000` cliff/pickup states first, HC-SR04 distance second, updating `ESP32Servo` PWM with cubic easing (`easeValue`), and pushing the `240x240` PSRAM sprite to the `ST7789` screen.
- **NO Cross-Core Race Conditions:** Core 0 and Core 1 must communicate exclusively via `cmdQueue` (`xQueueSend` / `xQueueReceive`) and `telemetryMutex` (`xSemaphoreTake`).
- **Zero `delay()` in Tasks:** Never call blocking `delay()` inside `AsyncWebServer` callbacks. Use `vTaskDelay(pdMS_TO_TICKS(ms))` inside FreeRTOS tasks.

## 4. Power & Memory Safety Mandates

- **PSRAM & Flash Allocation:** Always enable `-DBOARD_HAS_PSRAM`, `board_build.arduino.memory_type = dio_opi`, and `board_build.flash_mode = dio` in `platformio.ini` (supporting XMC Flash while enabling full 8MB Octal PSRAM) so the 115KB `240x240` 16-bit display sprite lives in the 8MB Octal PSRAM instead of exhausting internal SRAM.
- **Servo Slew-Rate Limiting:** Never snap the neck servo (`GPIO 21`) instantaneously across wide angles; always interpolate via `easeValue()`. Freeze pan while wheels move on pack so VM and 5V inrush never stack.
- **N20 / DRV8833:** Continuous high-floor LEDC (~1 kHz on fixed channels 2–5 via `ledcAttachChannel`; web breakaway `WHEEL_BREAKAWAY_PCT` 50, auto/escape floor `WHEEL_AUTO_BREAKAWAY_PCT` 42, pack ceiling `WHEEL_POWER_PCT_BAT` 68). L/R duty always identical. **Never** auto-pick motor LEDC channels or re-attach all pins per drive edge. **Never** always-ON sign-only digitalWrite (surge reboot). **Never** low-duty LEDC-only (dead wheels). **Never** 60Hz frame-chop (jerky + peaks). SoftAP hold + sustain derate + micro-coast on long RC (see §0 / 1.3.89).
- **Hard rail exclusivity:** amp/mic (`penbotAudioHold`/`penbotEarBusy`), neck servo (`gNeckActiveNow`), and wheels (`gWheelsActiveNow` / `penbotMotionHold`) must never overlap on pack. Mic capture aborts when motion starts; wheels refuse start while audio/ear owns the rail; neck detaches before drive.
- **Audio owns the drivetrain:** Any speaker output (cloud voice or local emotion cue) takes the audio power lock (`penbotBeginAudio`/`penbotAudioHold`). Core 1 must stop wheels, release the neck servo, dim BLK, and throttle Wi-Fi TX for the whole playback. **On battery, emotion cues are ON since 1.4.1** (`PENBOT_CUES_ON_PACK = 1`, user-authorized, pending battery validation; set 0 for face-only). Sequence is fixed: **trigger → park wheels + neck → face → sound → only then the emotion's wheel/neck action** (`cueMotionHold` feeds `powerLock`; Core 0 starts the amp only when `!penbotMotionHold()`). Boot jingle, boot-happy cue and ack chirp stay off. A single-edge cliff/wall escape is never delayed by a cue: it moves first and cancels any queued cue. Cue tones stay >= ~300 Hz and under `AMP_CUE_PEAK_BAT` — sub-250 Hz sweeps just rattle the 3W speaker into static.
- **Audio owns the sensors too:** While any sound/AI voice owns the rail (`penbotAudioHold()` / `penbotEarBusy()` / `penbotCueHold()`), non-critical sensors (ultrasonic pings, capacitive touch, cliff ADC reads) are suppressed/defaulted and motor/servo arming waits. Cliff safety detection stays armed so a table edge is never ignored, but pings and touch scans do not add inrush on top of the amp. Boot waits for the welcome jingle to finish before cliff/touch calibration, motor init, and neck PWM attach.
- **Power bulk caps:** **1000µF 16V** on battery/`VM`. **10µF** on IP5306 **5V OUT**. **470µF 10V at the neck servo**. Mic + MAX98357A stay on **3V3** as built (optional 10µF at the amp; never 470/1000µF on 3V3). Firmware peak-caps pack voice so the ESP32 LDO does not sag. Do not claim a hardware power improvement without measurements; do not add large capacitors to the IP5306 5 V output without a verified design change.
- **Pack-only online:** Robot must stay up on battery with charger unplugged. Soft-boot on pack (fixed **160 MHz**, nearly-off BLK during TFT/PSRAM bring-up, **skip splash/beep**, delay Core0/Wi‑Fi, defer neck PWM). Never run the branded PSRAM welcome animation on pack — it brownout-loops IP5306.
- **Pack Boot + rail (1.4.1):** `BOOT_PACK_SKIP_WELCOME = 1` (no boot-time splash). `BOOT_PACK_LIGHT_WELCOME = 1` = silent welcome inside the live loop after SoftAP is up, at BLK 4 and the settle eye cadence. Boot jingle / ack chirp stay off. **Pack BLK flat at 4** (`BAT == DRIVE == AUDIO == KEEPALIVE`). Pack Wi‑Fi TX stays in the low band (`~8.5–11 dBm`); do not restore 18–20 dBm on battery. Never show boot-loop diagnostic text screens on the LCD. Back cliff stays `ADC_11db` pot-tuned — never force front’s `ADC_2_5db` path.

## 5. Firmware Triage Order

For ESP32-S3 `INT_WDT`, `TASK_WDT`, or boot loops, check in this exact order:
1. Recent `git diff`
2. ISRs / timers / critical sections (`portENTER_CRITICAL`, `noInterrupts`, `attachInterrupt`)
3. Peripheral init order and power/brownout config
4. `platformio.ini` build flags
