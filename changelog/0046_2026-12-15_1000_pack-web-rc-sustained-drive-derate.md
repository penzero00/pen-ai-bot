# 1.3.85 — Pack Web-RC Sustained Drive Derate (No Long-Spin Reboot)

- **Date & Time:** 2026-12-15 10:00:00 +08:00
- **AI Model:** Cursor Grok 4.5

## Changes
- SoftAP phone clients now get the same pack wheel radio-hold caps as house STA (was SoftAP-only RC at full dual/spin duty → IP5306 brownout reboot on long continuous spin).
- Continuous dual/spin on pack derates after **1.6 s** to cruise duties (`dual 24%` / `spin 20%`, lower travel floor) so long web pedal holds stay alive.
- Pack manual mix capped at **58**, softer ease, lower baseline dual/spin caps; eye SPI slows further during sustained drive (`140`→`220` ms).

## Verification
- `python -m platformio run` (compile only; flash needs user auth).
