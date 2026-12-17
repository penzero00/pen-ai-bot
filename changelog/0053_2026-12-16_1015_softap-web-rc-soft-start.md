# 0053 — 1.3.91 SoftAP web-RC soft-start (no dual inrush reboot)

- **Date/Time:** 2026-12-16 10:15 +08:00
- **AI model:** Cursor Grok 4.5

## Root cause

1.3.90 SoftAP web RC used near-instant ease (**0.88**), short stagger (**25 ms**), dual continuous ≥**50%**, and **no** micro-coast — dual N20 inrush + SoftAP + eyes collapsed IP5306.

## Changes

- Pack duties lowered (breakaway **40**, dual **42**, SoftAP hold dual **38** / spin **34**).
- Manual ease **0.22**, stagger **90 ms**; plug-reverse coast **120/160 ms**.
- Sustain derate at **900 ms**; SoftAP web micro-coast **1100×90 ms** re-enabled.
- Eye SPI during drive **220/280 ms**.
- Docs lock → **1.3.91**.

## Verification

- `python -m platformio run` (compile only; flash needs user auth)
