# pen-ai-bot (Cyber-Cube Mini) — Agent Core Spec

ESP32-S3 DevKitC-1 (**N16R8**: 16MB Flash, 8MB Octal PSRAM) desk robot (`penbot`, wake name **Chuwi**, aliases `chewy`/`chewey`/`cheewee`). C++17 Arduino/FreeRTOS (**Core 0**: Wi-Fi/WS/AI/Audio, **Core 1**: 60Hz sensors/servos/`TFT_eSPI` eyes) + LittleFS Web OS (`web-dashboard/` mirrored to `firmware/data/`). Baseline: `PENBOT_FIRMWARE_VERSION >= 1.4.3` (power lock). Remote: `https://github.com/penzero00/pen-ai-bot.git` (`main`).

## Master Hardware Pinout (LOCKED)

**CRITICAL:** Never reassign these pins or use strapping pins (`GPIO 0, 3, 45, 46`), Octal Flash/PSRAM pins (`GPIO 26–37`, incl. 33–37 bonded to PSRAM), `GPIO 38` (RGB), `GPIO 41` (no ADC/JTAG MTDI), or `GPIO 47` (`SPICLK_P`).

| Subsystem | Component | GPIO Pin(s) | Notes |
| :--- | :--- | :--- | :--- |
| Face Display | ST7789 240×240 IPS | `SCK`:17 `MOSI`:18 `DC`:39 `RST`:40 `BLK`:11 (or 3V3) | CS tied to GND |
| Ears (Mic) | INMP441 / MSM261 I2S | `SD`:6 `WS`:4 `SCK`:5 | 3V3, L/R→GND, GND→GND (`I2S_NUM_0`); user-confirmed fixed 2026-12-18 — never probe/retry other pins |
| Mouth (Amp) | MAX98357A I2S Amp | `BCLK`:15 `LRC`:16 `DIN`:7 | GAIN→GND (12dB), SD→3V3, VIN on 3V3 (`I2S_NUM_1`) |
| Touch | Top Brass Screw | `TOUCH2`:2 | — |
| Head ToF | *(removed)* | 41 open | VL53L0X uninstalled; GPIO 8 is back TCRT |
| Ultrasonic | HC-SR04 / HC-SR04P | `TRIG`:1 `ECHO`:42 | — |
| Cliff & Grab | 2× TCRT5000 (RF+BL) | Front `D0`:14 Back `D0`:8 | Front `ADC_2_5db` desk~315; Back pot-tuned `ADC_11db` desk~600–700 / cliff→rail; both=grabbed |
| Battery Sense | IP5306 LED bar | *(no ADC)* | Pack SoC from booster LEDs |
| Wake Name | Voice trigger | **Chuwi** | Brand stays **penbot** |
| Drive Wheels | 2× N20 3V + DRV8833 | `AIN1`:12 `AIN2`:13 `BIN1`:10 `BIN2`:9 `STBY`:48 | `VM`←battery+ (not 5V), no PWMA/PWMB |
| Neck Gimbal | 1× 180° Micro Servo | Pan:21 | On IP5306 5V, 470–1000µF at servo |

## Key Paths

- Firmware: `firmware/include/{config.h,state.h}`, `firmware/src/{main.cpp,ai_voice.cpp}`
- Web UI: `web-dashboard/{index.html,desktop/,mobile/}` (edit here only); `firmware/data/` (mirror via `scripts/embed_web.py`)
- Services/Build: `services/copilot-relay/`, `platformio.ini`, `partitions_16MB.csv`

## Execution & Investigation Budget (ABSOLUTE)

- **3-call hypothesis cap:** Max **3** read/search calls before stating root cause/hypothesis/fix; hard stop at **5** to report and ask before digging deeper.
- **Source-only boundary:** Inspect only project sources (`firmware/src/`, `firmware/include/`, `web-dashboard/`, `scripts/`, `services/`, `platformio.ini`, `partitions_16MB.csv`, `sdkconfig*`). NEVER disassemble `.elf` or inspect `.pio/` / `esp-idf` archives.
- **Targeted slices only:** Locate symbols first, then read only the needed line range. Never read full multi-thousand-line files (`main.cpp`, `ai_voice.cpp`, `web-dashboard/*/index.html`, `human_voice.h`). Search `web-dashboard/`, not `firmware/data/`.
- **Output & no-repeat rules:** State root cause + exact diff/fix **first** (no preambles, full-file reprints, or closing summaries). Do not re-read unchanged files or re-run passing checks.
- **Verification & continuity:** Token savings NEVER justify skipping builds/checks or dropping pin/power invariants. If credits exhaust, hand off findings, changes, and validation status cleanly.

## Hard Safety & Do-Not-Touch Guardrails

- **Wi-Fi & Audio Volume Lock:** Do NOT alter Wi-Fi/SoftAP/STA/TX-power/network timing or audio/voice volume constants (`AMP_CLEAN_PEAK*`, `AMP_VOICE_VOL_BAT`, `AMP_CUE_PEAK*`, `BOOT_PACK_JINGLE_SCALE`, `penbotAmpPlay` scaling) unless explicitly allowed.
- **Battery-Only Power-First:** Design/verify for battery-only (`!usb_serial_jtag_is_connected()`) FIRST; never overlap heavy rails (`MAX98357A`, `ST7789`, `SG90`, `N20`). Load `penbot-power-hardware` and check [working-power-management-reference.md](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/working-power-management-reference.md) before editing boot/backlight/audio/motor/servo/sensor/timing code.
- **Web UI Parity:** Mirror `web-dashboard/` → `firmware/data/` via `python scripts/embed_web.py` and verify with `buildfs` + `pio run`.
- **Serial Port & Flashing:** Never hard-code `COM5` or fixed ports; leave `upload_port` unset. Run `python -m platformio device list` first (`--upload-port <port>` per-run only if needed). Never flash without explicit user authorization.
- **Version Numbering:** `PENBOT_FIRMWARE_VERSION` is `MAJOR.MINOR.PATCH` and each of MINOR and PATCH tops out at **99**. After `x.y.99` comes `x.(y+1).0`; after `x.99.99` comes `(x+1).0.0`. Never write a three-digit part (no `1.3.100`).
- **Changelog Discipline:** Sessions modifying firmware, web dashboard, or build/config MUST add `changelog/00XX_YYYY-MM-DD_HHMM_<topic>.md` (Date/Time+TZ, human-readable AI model, changes, verification) and index it in `CHANGELOG.md`.

## LOCKED Pack Power Management (1.4.0 — DO NOT REGRESS)

**Authority:** [working-power-management-reference.md](file:///c:/Users/user/Documents/Personal_Projects/pen-ai-bot/working-power-management-reference.md) §0 + this section. Changing any value below requires **explicit user authorization** and pack re-validation (battery-only, SoftAP web RC long spin, cliff escape, lift scared/dizzy). Historical 1.3.37 is the soft-boot ancestor; **1.4.0 is the current locked rail** (user-confirmed stable on battery 2026-12-17).

### Absolute bans (pack)
- Never raise TFT BLK after motion/audio (`4→14` brightness jump → IP5306 reboot). Pack live loop: **hard-pin** `TFT_BLK_DUTY_BAT` only (no raise path, no 0↔4 flicker).
- **Never use sign-only always-ON `digitalWrite`** (100% surge reboot). **Never use low-duty LEDC-only** (N20s die below breakaway). **Never use 60Hz frame-chop** (jerky + high peaks). Locked drive: **continuous ~1 kHz LEDC** with breakaway floor `WHEEL_BREAKAWAY_PCT` and pack ceiling `WHEEL_POWER_PCT_BAT`.
- **Hard exclusivity:** amp/mic, neck servo, and N20s must never draw at the same time (`penbotMotionHold` / `penbotAudioHold` / `penbotEarBusy`).
- **Web RC priority:** Active stick / recent drive timeout suppresses idle fidget; SoftAP connected alone does **not** kill random idle moves.
- **Never SoftAP web dual with near-instant ease (0.88) and no micro-coast** (1.3.90 reboot). Pack SoftAP web: ease **0.55**, radio-hold duties, early sustain derate, micro-coast.
- **L/R always equal:** never add per-wheel trim, match factors, or a start stagger on normal drive (`WHEEL_STAGGER_MS` / `_MANUAL` **0**, `WHEEL_R_REV_MATCH_PCT` **100**).
- **Fixed motor LEDC channels:** `ledcAttachChannel` ch **2–5** (timers 1–2); ch0/timer 0 = BLK, timer 3 = neck servo. Never auto-pick channels or re-attach all four pins per drive edge; `motorPwmReclaim` re-attaches only a pin that lost its LEDC bus.
- Never full-frame eye SPI while N20s are driven on pack. Exception: safety faces (scared/dizzy/angry) push on emotion change and every `EYE_SAFETY_PUSH_BAT_MS` **500** ms with the motors coasted (`STBY` low, `EYE_SAFETY_COAST_MS` **12**) for the push.
- Web/manual drive **must** use breakaway floor **50%**. Idle, touch/lift reactions and cliff/wall escapes use the auto floor **42%** (`WHEEL_AUTO_BREAKAWAY_PCT`); never run them at web duty (5‑minute pack cut-off) or below ~40% (18–22% does not move the N20s).
- Never block inside `writeEqualReverseDuty` (per-frame `vTaskDelay` slowed the Core 1 loop to ~18 Hz during escapes).
- Back cliff pinned at rail ≥**4000** for **2500** ms while front reads desk = sensor fault → ignored until **600** ms below rail.
- **Emotion cues on pack (1.4.1, `PENBOT_CUES_ON_PACK = 1`) are strictly sound-first:** on trigger Core 1 parks wheels + neck, draws the face, queues the cue; motion stays locked (`cueMotionHold` in `powerLock`) until the sound ends + `CUE_MOTION_SETTLE_MS`. Core 0 starts the amp only when `!penbotMotionHold()`. Never play a cue while wheels/neck run; single-edge cliff/wall escapes move first and cancel any queued cue. Boot jingle, boot-happy cue and ack chirp stay OFF.
- Never run the **boot-time** PSRAM welcome splash on pack (`BOOT_PACK_SKIP_WELCOME = 1`). The silent pack welcome (`BOOT_PACK_LIGHT_WELCOME = 1`) runs only in the live loop after SoftAP is up, at BLK 4 and the settle eye cadence, with no sound.
- Never restore pack Wi‑Fi TX to 18–20 dBm.
- Never stack amp + wheels + neck + bright TFT / full eye SPI on the same tick.
- Never make back cliff share front’s `ADC_2_5db` path (pot max-CCW needs `ADC_11db`).

### Locked constants (`firmware/include/config.h`)
| Domain | Locked values |
| :--- | :--- |
| **BLK (flat)** | `TFT_BLK_DUTY_BAT == DRIVE == AUDIO == KEEPALIVE == BOOT_PACK == CUE* == **4**` |
| **BLK hold** | `TFT_BLK_RAISE_HOLD_MS **2500**`; `PACK_POST_MOTION_CAP_MS **1200**`; `PACK_POST_MOTION_EYE_MS **2500**`; raise step **250** ms if ever climbing |
| **Cues / boot** | `PENBOT_CUES_ON_PACK **1**` (pending battery validation); `AMP_CUE_PEAK **7600**` / `_BAT **5600**`; `CUE_MOTION_SETTLE_MS **250**`; `CUE_MIN_GAP_MS **900**`; `PENBOT_SLEEP_SNORE **1**`; `BOOT_PACK_SKIP_WELCOME **1**`; `BOOT_PACK_LIGHT_WELCOME **1**` (`BOOT_PACK_WELCOME_MS **2400**`, silent); `BOOT_PACK_SKIP_AMP_BEEP **1**`; `BOOT_PACK_SKIP_GREETING **1**`; CPU **160** MHz |
| **Wheels pack** | LEDC **1000** Hz, ch **2–5**; breakaway **50**; power **68**; dual **60**; spin **56**; SoftAP/STA hold **60/56/52**; sustain after **1400** ms → dual/spin/min **52/50/50**; micro-coast every **1400** ms × **70** ms; manual ease **0.55** / stagger **0**; mix cap **72**; plug coast **100/140** ms |
| **Wheels auto** | Idle/touch/lift/escape floor **42** (`WHEEL_AUTO_BREAKAWAY_PCT`); auto max travel **42** / power **44** / max mix **48**; escape + auto reverse travel **42**; `WHEEL_R_REV_MATCH_PCT` **100**; `WHEEL_STAGGER_MS` **0**; escape-only `WHEEL_STAGGER_SAFE_MS` **40** |
| **Wi‑Fi TX pack** | Drive/neck **34** (8.5 dBm); idle **36**; join **44**; STA hold floor **40** — not 18–20 dBm |
| **Eyes on drive** | `EYE_PERIOD_DRIVE_BAT_MS **220**`; sustain **280**; keep throttled through `gPostMotionEyeHold`; safety-face push **500** ms with **12** ms motor coast |
| **Cliff** | Front `ADC_2_5db` desk≤320; back `ADC_11db` pot-tuned (desk~600–700, trip `ref+280` / floor 900, D0 votes); front red → reverse hold; back red → forward hold; lift **1500** ms scared / **5000** ms dizzy |
| **Rotate** | LEFT/RIGHT = one FWD + one REV; never stagger opposite-spin; never zero one half into a locked wheel |

### `setBacklightDuty` / drive invariants (`main.cpp`)
- Pack: **instant dim only**; refuse raises while wheels/neck/audio/Wi‑Fi join/cap recharge/SoftAP client.
- SoftAP clients use the same wheel radio-hold caps as house STA (long web RC must not run full dual/spin duty).
- Dim BLK **before** `STBY` HIGH; release neck before wheels; both wheels start together on normal drive (only cliff/wall escape staggers, `WHEEL_STAGGER_SAFE_MS` **40**, non-blocking).
- `writeMotorPair`: continuous LEDC; pack hard-ceiling `WHEEL_POWER_PCT_BAT`; breakaway floor `WHEEL_BREAKAWAY_PCT` unless `allowSoft` (auto moves and escapes carry their own 42% floor from `setWheels`).

## Build & Flash Commands

```bash
python scripts/embed_web.py                  # Mirror web-dashboard/ -> firmware/data/
python -m platformio run                     # Compile firmware
python -m platformio run --target buildfs    # Build LittleFS image (after web edits)
python -m platformio device list             # Detect ESP32 port before flashing
python -m platformio run --target uploadfs   # Flash LittleFS (user auth required)
python -m platformio run --target upload     # Flash firmware (user auth required)
```

## On-Demand Skills (`.agents/skills/`) — Progressive Disclosure

Load a skill **only** when the task touches its domain (do NOT preload all skills every turn):
- `penbot-power-hardware`: Boot, battery power, ST7789/eye states (`EMOTION_*`, `drawBatteryHud`), FreeRTOS Core 0/1 IPC, PSRAM/Flash flags, motors/servo/audio locks, `INT_WDT`/`TASK_WDT` triage.
- `penbot-wifi-ai-web`: `PenBot-Setup` SoftAP/STA invariants, `PENBOT_WIFI` diagnostics, NVS AI secrets, Copilot relay PAT setup, Web UI parity, release checklist.
- `penbot-token-efficiency`: Bot-side LLM/STT/relay token tuning (`ai_voice.cpp`, `services/copilot-relay`, `recordAiUsage`) and multi-step execution efficiency.
