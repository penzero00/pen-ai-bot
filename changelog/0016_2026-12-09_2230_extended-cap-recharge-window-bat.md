## 2026-12-09 22:30 - Extended capacitor recharge window on battery

### Summary
Extended the capacitor recharge window from 250ms to 500ms in `penbotEndAudio()` when on battery power. This prevents IP5306 overcurrent protection (OCP) trips that can cause sudden reboots when multiple heavy subsystems activate simultaneously (emotion cues + sound + wheel movement).

### Changes
- `firmware/src/main.cpp`: In `penbotEndAudio()`, when `pack` is true (battery mode), the audio cooldown window is now set to 250ms + an additional 500ms capacitor recharge window (`noteCapRechargeWindow(500u)`), instead of just 250ms. This gives the bulk capacitors (1000uF VM + 470uF 5V + 100uF/10uF 5V/3V3) more time to recharge to peak voltage before the next heavy rail or backlight step activates.

### Root Cause Analysis
The original 250ms window was insufficient when:
1. Emotion cue plays (sets backlight to TFT_BLK_DUTY_CUE=22, then clamped to 8)
2. Audio cue plays simultaneously (MAX98357A draws peak current)
3. Wheels start moving (DRV8833 inrush + VM bulk cap demand)

All three heavy loads together could exceed IP5306's OCP threshold (~80-100mA over 5V), triggering a brownout reset. The extended 500ms recharge window ensures capacitors fully recover between audio sessions on battery.

### Verification
- Firmware compiles successfully: `python -m platformio run` SUCCESS
- Web dashboard mirrored: `python scripts/embed_web.py` SUCCESS (4 files)
- BuildFS: `python -m platformio run --target buildfs` SUCCESS

### Constraints Preserved
- Battery-only power-first: All changes designed for `!onUsbPower()` condition first
- Wi-Fi/networking unchanged
- Sound/AI voice volume constants untouched
- `setBacklightDuty()` clamp already enforces TFT_BLK_DUTY_BAT (8) max on battery