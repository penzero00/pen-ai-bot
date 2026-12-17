# 0063 — 1.4.2 Neck auto-center, wake-name capture, reboot breadcrumb

- **Date/Time:** 2026-12-17 20:20 +08:00
- **AI model:** Claude Opus 5.5

## Report

1.4.1 works as expected but rebooted once on its own (cause unknown). Neck must not stay parked where it rotated: return to center after 1.5 s. AI voice + mic must follow the no-overlap rules, respond fast, and hear the wake name.

## Changes

### Neck
- `NECK_AUTO_CENTER_MS` 1500: after the neck reaches a commanded angle it holds 1.5 s, then eases back to center until a new angle is commanded. `NECK_AUTO_CENTER_WATCHDOG_MS` 8000 centers it if it was frozen (wheels/audio) and never arrived. Slew, ease and release rules unchanged.
- Neck is frozen while a voice listen hold is active.

### Voice / mic (pipeline already existed; these are gating fixes)
- New `penbotMotorsActive()` (wheels or neck physically driven). The mic gates in `ai_voice.cpp` use it instead of `penbotMotionHold()`, so the post-motion cap-recharge tail (700–1200 ms after every idle move) no longer deafens the mic. Mic still never records while wheels/servo run or the amp is live. The amp still waits on the full `penbotMotionHold()`.
- Listen hold is now requested on early idle speech (100 ms voiced) and for the whole capture, not only inside a session, so an idle fidget/neck wiggle cannot abort the wake phrase mid-word.
- Removed the blocking "hmm" thinking chirp in front of every cloud request in `answerCloudText` (about 0.5 s plus rail wait per reply once cues were re-enabled).
- No provider, model, prompt, token, Wi‑Fi or volume settings changed.

### Reboot diagnosis
- RTC no-init breadcrumb (`gCrumb`): Core 1 records uptime, emotion and which rail was active (wheels / neck / voice / cue / mic / usb) every frame. On the next boot it is printed (`[Setup] State before reset: ...`) and exposed in `/api/bot/info` as `lastReset`, `lastResetState`, `uptimeSec`. "no record" means the pack lost power completely.

### Version numbering (20:15 +08:00)
- Rule from the user: each version part tops out at 99 (`1.3.99` → `1.4.0`, `1.99.99` → `2.0.0`). The builds first numbered 1.3.100 / 1.3.101 / 1.3.102 in this session are renumbered **1.4.0 / 1.4.1 / 1.4.2** across `config.h`, code comments, `AGENTS.md`, the power reference, the power skill and changelogs 0061–0063. Rule added to `AGENTS.md`.

## Not verified

- Compile only. No device test of wake-name pickup, reply latency, neck auto-center, or the breadcrumb. The 1.4.1 reboot is not diagnosed or fixed.

## Verification

- `python -m platformio run` — SUCCESS (RAM 22.7%, Flash 50.3%). Not flashed (needs user auth).
