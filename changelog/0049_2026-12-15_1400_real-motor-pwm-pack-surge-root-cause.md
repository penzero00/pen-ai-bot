# 1.3.87 — Real Motor PWM (Exact Pack Surge Root Cause)

- **Date & Time:** 2026-12-15 14:00:00 +08:00
- **AI Model:** Cursor Grok 4.5

## Root Cause
`writeMotorPair()` accepted signed duty but only used the **sign** (`digitalWrite HIGH/LOW`). Every web-RC / dual-wheel command drove both N20s at **100% battery voltage**. All `WHEEL_*_PCT_*`, SoftAP hold caps, and sustain derate were dead code. Sustained full-on dual current sagged the 1S/IP5306 rail → visible TFT/LED flicker (“brightness spike”) → reboot. Same bug previously fixed in **1.3.55** (`changelog/0016_*`) then regressed when IN/IN digitalWrite was restored for breakaway.

## Fix
- LEDC PWM on AIN1/AIN2/BIN1/BIN2 at **5 kHz** / 8-bit (not 20 kHz starve).
- Duty magnitude applied via `ledcWrite`; pack hard ceiling `WHEEL_POWER_PCT_BAT`.
- `holdMotorsOff` clears PWM without `pinMode` after attach (avoids LEDC detach).
- Docs/AGENTS/skill: ban sign-only digitalWrite regression.

## Verification
- `python -m platformio run` (compile only; flash needs user auth).
- On pack: long SoftAP rotate/FWD should stay up; wheels may feel softer but must still move.
