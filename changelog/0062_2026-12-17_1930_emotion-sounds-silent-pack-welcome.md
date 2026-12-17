# 0062 — 1.4.1 Emotion sounds (sound first, then move) + silent pack welcome

- **Date/Time:** 2026-12-17 19:30 +08:00
- **AI model:** Claude Opus 5.5

## Request

Re-apply emotion sounds and the welcome animation (no sound) without disturbing the stable 1.4.0 power management or the anti-overlap setup. Sequence: on trigger, eye display + sound first; when the sound has finished, eyes with servo or wheels follow.

## Changes

### Emotion sounds
- `PENBOT_CUES_ON_PACK` 0→1; `AMP_CUE_PEAK` / `AMP_CUE_PEAK_BAT` restored from the stub value 1 to their original 7600 / 5600. No voice volume constants touched.
- `cuePlaybackAllowed`, `penbotRequestEmotionCue`, `penbotPlayEmotionCue`, `penbotServiceEmotionCues` un-stubbed.
- Core 1 sequencer restored and tightened: on an emotion change (happy / angry / thinking / scared / dizzy) it calls `writeStopMotors()` + `releaseNeck()`, sets `powerLock` for the rest of the tick, draws the face, then queues the cue.
- `powerLock` now includes `cueMotionHold` (hold window `cueMs + CUE_MOTION_SETTLE_MS` 250, a queued cue, or a playing cue), so wheels and neck stay parked until the sound ends.
- Core 0 only starts a queued cue or snore when `!penbotMotionHold()` (wheels off, neck off, cap-recharge window over).
- Cliff/wall escape still moves first: it aborts a playing cue and now also clears a queued one (`gCueReq`), so a cue cannot start over an escape. The scared chirp plays once the escape has finished.
- Emotion changes during voice/mic activity show face-only (chirp dropped, not replayed). Boot "happy" face stays silent for 3 s. Boot jingle and ack chirp remain off.
- Sleep snore gated by new `PENBOT_SLEEP_SNORE` (1).
- Cue BLK stays 4 (flat).

### Welcome animation (silent)
- `BOOT_PACK_LIGHT_WELCOME` 0→1, `BOOT_PACK_WELCOME_MS` 1800→2400. `BOOT_PACK_SKIP_WELCOME` stays 1: nothing is drawn during boot bring-up.
- On pack the animation runs inside the live loop once `networkReady`, replacing the eye frames it would otherwise draw: same BLK (4), same push gating (`pushEyes`, settle cadence), no amp. It is dropped immediately on a safety face, power lock, wheel activity, clock or Spotify overlay.
- USB welcome unchanged (already silent).

## Not verified

- Compile only. No battery test of: each emotion chirp, chirp followed by its wheel/neck action, cliff escape during a chirp, snore during naps, pack welcome during SoftAP start.
- Rollback: `PENBOT_CUES_ON_PACK 0`, `PENBOT_SLEEP_SNORE 0`, `BOOT_PACK_LIGHT_WELCOME 0`.

## Verification

- `python -m platformio run` — SUCCESS (RAM 22.6%, Flash 50.2%). Not flashed (needs user auth).
