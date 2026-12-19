# 0093 — 1.4.33 Mic I2S0 flatline recovery + clean Chuwi pre-roll and voiceN wake capture

- **Date/Time:** 2026-12-18 13:35 +08:00
- **AI model:** Gemini 4 Neon
- **Firmware:** 1.4.33

## Root cause (measured on live robot `192.168.1.49`, v1.4.32)

Live `GET /api/bot/info` (uptime 654 s) reported:
`mic: {ready:true, slot:"left", rawPpL:0, rawPpR:0, frames:9804032, rawWord:0, signalSeen:true}`, `micEnv=0`, `micFloor=25`, `clips=2`, `heard="thank you [no name]"` (Groq Whisper HTTP 200 `ns 0.00 lp -0.95`).

1. **Mic stream flatlined after boot & never recovered (`firmware/src/main.cpp`):**
   - `signalSeen: true` and `clips: 2` showed the mic delivered audio earlier in the boot, then stalled at exact `0x00000000` (`rawWord=0`, `rawPpL=0`, `rawPpR=0`, `micEnv=0`). `micStart()` only ran once at boot and never power-cycled the I2S0 clock (`micI2s.end()` + SCK low + `micStart()`) to recover an INMP441/MSM261 latch-up or I2S0 RX DMA desync.
   - `gMicPpL = (gMicPpL * 15 + ppL) / 16` truncated `ppL`/`ppR` values in `1..15` to `0`, hiding quiet/moderate mic signal and preventing slot auto-selection on moderate levels.
   - `gMicSignalSeen` was sticky-since-boot, keeping `voiceLiveTask` reporting `micOk: true` after the stream flatlined, and `gMicRawWord` omitted the right slot.

2. **Wake-name capture sequence bugs (`firmware/src/ai_voice.cpp`):**
   - `TaskAiVoice` kept `penbotMicKeepFull(false)` while filling `pre[]` and enabled it only after `voiceRun >= 0.15 s`, gating out the `"Ch-"` onset in `pre[]` and causing a mid-word gain jump.
   - `voiceN` was reset to `0` when `capturing` started, discarding the arming burst already copied from `pre[]`, forcing short `"Chuwi"` utterances either to pad out with silence (Whisper `"thank you"` hallucinations) or trip `"too thin"` / `"weak clip"` drops.
   - `pre[]` was filled before checking `penbotEarBusy() || motionBusy || penbotAudioHold() || penbotCueHold()`, letting motor/speaker audio leak into the next pre-roll, and stale I2S0 RX DMA frames were never flushed after blocking STT/TTS calls.

## Changes

- `firmware/include/ai_voice.h`: declared `penbotMicFlush()`.
- `firmware/src/main.cpp`:
  - Added `micRecover()` (runs only when `!penbotAudioHold() && !penbotMotorsActive() && !penbotCueHold()`; tears down `micI2s`, pulls `PIN_MIC_SCK` low for 35 ms, restarts `micStart()` on locked pins `SD=6/WS=4/SCK=5`, drains 8 frames, resets IIR/VAD filter state, increments `gMicRecoveries`) triggered after 2.5 s of continuous all-zero frames (10 s cooldown).
  - Added `penbotMicFlush()` to drain stale I2S0 RX DMA frames after blocking STT/TTS calls.
  - Fixed `gMicPpL`/`gMicPpR` decay with ceiling division (`+ 7) / 8`), added `penbotMicSignalLive()` (3 s window), `gMicRawWordR`, `signalLive`, and `recoveries` in `/api/bot/info` and `micOk` in `voiceLiveTask`.
- `firmware/src/ai_voice.cpp`:
  - Raised pre-roll `kPre` from `4000` (0.25 s) to `6400` (0.40 s) and kept `penbotMicKeepFull(true)` active in `TaskAiVoice` so `pre[]` preserves the ungated `"Ch-"` onset without changing VAD threshold math.
  - Moved busy/motion/ear-busy gate checks before writing `pre[]` and cleared `pre[]` when blocked.
  - Lowered `startNeed` to `0.10 s`, carried `voiceRun` into `voiceN` on capture start (`voiceN = min(voiceRun, preFilled)`), tuned idle capture thresholds (`enoughVoice` 0.24 s, `minCapMs` 550 ms, `silenceEnd` 0.35 s), and called `penbotMicFlush()` after blocking TTS/STT/voice-test operations.
- `firmware/include/config.h`: bumped `PENBOT_FIRMWARE_VERSION` `1.4.32` → `1.4.33`.

No changes to locked pins (`SD=6`, `WS=4`, `SCK=5`), Wi-Fi/SoftAP/STA/TX-power, amp volume constants, pack BLK, or wheel/servo power locks.

## Verification

- `python -m platformio run` — see session report.
- `python -m platformio run -e voice-diag` — see session report.
- Not flashed (awaiting user authorization). After flashing, check `GET /api/bot/info` for `mic.signalLive`, `mic.rawPpL`, `mic.rawWord`, `mic.recoveries`, and say `"Chuwi"` to confirm `clips`/`heard`. If `mic.recoveries > 0` with `signalLive: false` persists after flashing, that confirms an intermittent hardware/solder/3V3 fault on the mic.
