# 0056 — 1.3.94 Idle fidget/roam restored

- **Date/Time:** 2026-12-17 17:10 +08:00
- **AI model:** Cursor Grok 4.5

## Root cause

1.3.90 SoftAP “web priority” treated any SoftAP client as owning the wheels, so idle fidget/roam never ran while the phone was on PenBot-Setup. Auto travel caps (**26–28%**) were also below breakaway.

## Fix

- `canAutonomize` again only blocked by **active userDriving** (stick / timeout), not SoftAP station count alone.
- Auto/idle power & travel floors raised to breakaway (**48%**); auto mix max **42**.
- Keeps 1.3.93 breakaway restore for web + idle motion.

## Verification

- `python -m platformio run` (compile only; flash needs user auth)
