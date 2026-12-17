# 0074 — 1.4.13 False “(move)” on “how to go” + snappier STT/capture

- **Date/Time:** 2026-12-17 23:59 +08:00
- **AI model:** Claude Fable 5.2
- **Firmware:** 1.4.13

## Why

“How to go” (and similar chat) matched the local drive handler because bare
`hasWord("go")` treated any sentence with “go” as forward motion, and the UI
showed `(move)`. User also wants nearer-to-instant voice replies.

## Changes

- **Move matcher:** ignore ask-ish phrases (`how`/`what`/`why`/…/`how to`);
  bare `go`/`move` only for short orders (≤4 words). Questions go to AI chat.
- Local move phase text: `(move)` → `okay`.
- **Faster turn:** end-of-speech ~1.0 s min + 0.55 s quiet (cap ~3 s); STT
  budgets 7–8 s; max two STT engines; re-arm ~0.5–0.7 s after speak.
- Version 1.4.13. True “instant” is still limited by cloud STT + chat + TTS
  round trips (~1–3 s each when healthy).

## Verification

- `python -m platformio run -e esp32-s3-devkitc-1` — SUCCESS
- `python -m platformio run -e voice-diag` — SUCCESS
- Not flashed / not run on hardware.
