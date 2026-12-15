# 1.3.57 — On-screen boot-crash diagnostics, crash-loop safe boot, radio-staged TFT

**Date & Time:** 2026-12-09 21:45:00 +08:00
**AI Model:** DeepSeek V4.1 Flash Efficient (Codebuff)

## Reported state after 1.3.56

Battery only (no DevKit USB, charger unplugged): backlight flickers a few times, the
robot enters a boot loop, and it reboots around Wi-Fi connect — endlessly, never stable.
Because BOD is disabled and a panic looks identical to a rail collapse from the outside,
the reset cause could not be established.

## Changes

1. **Boot-cycle tracking in RTC no-init memory** (`gRtcBootCount`, `gRtcLastReason`,
   `gRtcBootStage`): survives resets, cleared by removing power. Stage markers at
   SETUP → DISPLAY → CORE1 → SPLASH → CORE0 → WIFI AP → WIFI JOIN → AUDIO → STABLE.
2. **On-screen crash report**: when the previous boot did not reach STABLE, Core 1 paints
   `BOOT LOOP` / `RESET <reason>` / `STAGE <last stage>` / `BOOTS <n>` at the dim 18
   duty level for 4.5 s (9 s in safe boot) before any radio/amp work. A brownout and a
   panic now report differently on the LCD, no serial console needed.
3. **Crash-loop safe boot** (boot #4 onward): welcome splash and jingle are skipped and
   `TaskCore0Network` creation is deferred an extra 12 s, so the reset report is readable
   and the Wi-Fi burst cannot kill the attempt before it is shown.
4. **Stability latch**: 15 s of uptime with the network up resets the boot counter and
   marks the boot STABLE, so normal power cycles always start clean.
5. **No TFT SPI during radio bring-up**: `pushEyes` is now suppressed while
   `gWifiConnecting || gWifiJoinQuietLoads`. Previously a 115 KB PSRAM→SPI push every
   80 ms was running *underneath* the Wi-Fi TX burst — the largest avoidable 3V3 spike
   at the exact moment the pack collapsed.
6. **Audio staged further from the join** on pack: `micWarmup()` / `talkEngineStart()`
   now start 2500 ms (was 400 ms) after the Wi-Fi join, instead of stacking mic I2S +
   amp engine on the association current.

No Wi-Fi/network configuration, TX power, volume constants, pin assignments or NVS keys
were changed — only power staging and diagnostics.

7. **Token-consumption contract made universal**: added
   `AGENTS.md` → `### Execution & Investigation Budget (ABSOLUTE)` (3-call hypothesis
   cap, source-only inspection boundary, ESP32-S3 watchdog/boot-loop triage order,
   root-cause-first output format, no repeat work, verification stays intact) plus a
   "load `penbot-token-efficiency` for every task, else follow the budget inline" line
   in Agent Continuity. The skill now points back to `AGENTS.md` as the authoritative
   copy so the two cannot drift. `AGENTS.md` is read by every agent chat, so the rules
   no longer depend on a client that supports skills or on the `penbot-firmware` agent.

## Verification

- `python -m platformio run` → **SUCCESS** (57.5 s).
- Not flashed/tested on hardware in this session. How to read the result on the robot:
  - `RESET BROWNOUT` → the rail really is collapsing (pack wiring / boost / cell).
  - `RESET PANIC` or `TASK WDT` → software crash; the `STAGE` line names the last
    subsystem reached.
  - `RESET POWERON` + `BOOTS 1` → clean power cycle, no crash history.
  - If it stays alive in SAFE BOOT but dies once `RADIO DEFERRED` ends, the Wi-Fi radio
    current is the trigger.
