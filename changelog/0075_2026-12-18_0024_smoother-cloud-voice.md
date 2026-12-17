# 0075 — 1.4.14 Smoother cloud voice (stereo fold, no over-boost)

- **Date/Time:** 2026-12-18 00:24 +08:00
- **AI model:** Claude Fable 5.2
- **Firmware:** 1.4.14

## Why

User: AI speech became static but still audible, even while charging, after
an earlier voice-diag build where mic + speaker (boot Hello) sounded smooth.

Hello is local 44.1 kHz PCM at 1.2×. Later replies play Groq Orpheus WAV
with up to +12 dB then pack peak-clip — that hash is not charger-only.
Stereo WAV counted as mono would also sound like static.

## Changes

- WAV: read channel count; mix stereo to mono before play.
- Cloud decode gain: loud clips (peak ≥ 8000, typical Orpheus) cap at 1.2×
  like Hello; quiet Gemini clips still may boost.
- No change to `AMP_CLEAN_PEAK*`, `AMP_VOICE_VOL_BAT`, or `penbotAmpPlay`
  scaling. Version 1.4.14.

## Verification

- `python -m platformio run -e voice-diag` — SUCCESS
- `python -m platformio run -e esp32-s3-devkitc-1` — SUCCESS
- Not flashed / not run on hardware.
