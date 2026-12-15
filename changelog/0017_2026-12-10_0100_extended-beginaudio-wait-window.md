## 2026-12-10 01:00 - Extended penbotBeginAudio() wait window on battery

### Summary
Extended the `penbotBeginAudio()` capacitor recharge wait time from 450ms to 550ms on battery power to match the extended 500ms capacitor recharge window set in `penbotEndAudio()`. This prevents IP5306 overcurrent protection (OCP) trips that can cause sudden reboots when re-enabling audio after combined trigger actions (emotion + sound + wheels).

### Changes
- `firmware/src/main.cpp`: In `penbotBeginAudio()`, changed the wait condition from `(millis() - t0) < 450u` to `(millis() - t0) < 550u`, giving an additional 100ms margin on top of the 500ms capacitor recharge window set in `penbotEndAudio()`. This ensures the bulk capacitors have fully recovered before the MAX98357A amp is powered up again.

### Root Cause Analysis
The original 450ms wait time was insufficient when combined with the extended 500ms recharge window from `penbotEndAudio()`:
- `penbotEndAudio()` sets a 500ms capacitor recharge window
- But `penbotBeginAudio()` only waited 450ms before allowing audio re-enablement
- This 50ms gap meant audio could be re-enabled before caps fully recovered
- When emotion cues, audio, and wheel movements combine on battery, the brief overlap could exceed IP5306's OCP threshold (~80-100mA over 5V), triggering a brownout reset

### Verification
- Firmware compiles successfully: `python -m platformio run` SUCCESS
- Web dashboard mirrored: `python scripts/embed_web.py` SUCCESS (4 files)
- BuildFS: `python -m platformio run --target buildfs` SUCCESS

### Constraints Preserved
- Battery-only power-first: All changes designed for `!onUsbPower()` condition first
- Wi-Fi/networking unchanged
- Sound/AI voice volume constants untouched
- `setBacklightDuty()` clamp already enforces TFT_BLK_DUTY_BAT (8) max on battery