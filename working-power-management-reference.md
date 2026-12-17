# Working Power Management Reference

## 0. LOCKED CURRENT STABLE — **1.4.0** (DO NOT REGRESS)

**This section is authoritative for live firmware.** Historical §1–9 below explain *why* (1.3.37 soft-boot ancestor + emotion-cue regressions). Agents must maintain **1.4.0** values unless the user explicitly authorizes a change **and** re-validates on battery-only pack.

| Item | Locked value |
| :--- | :--- |
| **Current lock build** | **1.4.0** — user-confirmed stable on battery (2026-12-17): fixed motor LEDC channels, equal L/R duty, 42% auto/escape floor, safety face during escape |
| Soft-boot ancestor | **1.3.37** (skip splash / no cue amp on pack) |
| Spec pointers | `AGENTS.md` → **LOCKED Pack Power Management**; skill `penbot-power-hardware` |
| Changelogs | `0061` (safety face + escape), `0060` (equal duty + auto floor), `0058` (fixed LEDC channels + back cliff guard), `0051` (smooth LEDC + exclusivity), `0050` (frame-chop lesson), `0049` (PWM lessons), `0040`–`0048` (BLK / web-RC) |

### 0.0 Exact surge / dead-wheel / jerk bugs (must never return)

| Bad path | Result |
| :--- | :--- |
| Sign-only `digitalWrite` (always FULL ON) | Wheels work; **100%** dual current → pack surge reboot |
| Low-duty LEDC PWM only (1.3.87) | Pack quieter; N20s **below breakaway** → wheels dead |
| 60Hz Bresenham frame-chop (1.3.88) | Average capped; **jerky** motion + high peak pulses; still reboots if rails overlap |
| Amp/mic + wheels + neck overlap | Sudden pack spike → IP5306 reboot |
| Running continuous LEDC below breakaway (~30–40%) | N20s dead / barely move (1.3.92 over-correction) |
| Full-frame eye SPI while N20s run | 3V3 SPI + VM dual → pack collapse |
| Auto-picked `ledcAttach` channels + re-attach on every drive edge (1.3.95) | AIN1 shared BLK's timer; channels reshuffled → wheels worked only sometimes |
| Per-wheel trim / `WHEEL_R_REV_MATCH_PCT` 115 / 50 ms right-wheel start stagger | L/R unequal; right wheel lagged or felt slow |
| Idle fidget / roam / touch / lift moves run as `manualDrive=true` (web duty 50–56%) | Full pack switched off within 5 minutes idle |
| Escape reverse capped at 18–22% | Below N20 stiction at 1 kHz → robot never left the red zone |
| Blocking `vTaskDelay` per frame in `writeEqualReverseDuty` | Core 1 loop ~18 Hz during escapes |
| All eye pushes blocked while wheels hot | Scared/dizzy face only appeared after the escape ended |
| Back cliff pinned at 4095 mid-run | Permanent false red zone until reboot |

**Locked fix (1.4.0):** continuous **~1 kHz LEDC** on fixed channels **2–5**; web/manual breakaway floor **50%**; idle/touch/lift/escape floor **42%** (`WHEEL_AUTO_BREAKAWAY_PCT`, passed with `allowSoft`); identical L/R duty and simultaneous start; SoftAP cruise ≥ breakaway with ease/micro-coast; **hard exclusivity**; eye SPI frozen while wheels hot on pack **except** safety faces, which push with the motors coasted.

### 0.1 Flat pack backlight (no brightness spike → reboot)

| Constant | Value | Rule |
| :--- | :--- | :--- |
| `TFT_BLK_DUTY_BAT` | **4** | Must equal DRIVE / AUDIO / KEEPALIVE / BOOT_PACK / CUE* |
| `TFT_BLK_DUTY_DRIVE_BAT` | **4** | Dim before `STBY` HIGH |
| `TFT_BLK_DUTY_AUDIO` | **4** | While `penbotAudioHold` |
| `TFT_BLK_KEEPALIVE_DUTY` | **4** | No 10 s brightness pulse above cruise |
| `TFT_BLK_RAISE_HOLD_MS` | **2500** | After wheels/neck/audio |
| `PACK_POST_MOTION_CAP_MS` | **1200** | Cap recharge after stop |
| `PACK_POST_MOTION_EYE_MS` | **2500** | Keep eye SPI throttled after stop (`gPostMotionEyeHold`) |

**Symptom if broken:** face brightness suddenly rises → reboot. Cause: climbing BLK (e.g. 4→14) while SoftAP/eyes/VM recover. **Fix:** keep pack BLK flat; `setBacklightDuty` instant-dim only on pack; refuse raises during wheels/neck/audio/Wi‑Fi join/cap recharge/SoftAP client.

### 0.2 Pack boot / cues

| Constant | Value |
| :--- | :--- |
| `BOOT_PACK_SKIP_WELCOME` | **1** |
| `BOOT_PACK_LIGHT_WELCOME` | **1** (1.4.1, pending battery validation) — silent welcome in the live loop after SoftAP is up; BLK 4, settle eye cadence, `BOOT_PACK_WELCOME_MS` **2400**; boot-time splash still skipped |
| `BOOT_PACK_SKIP_AMP_BEEP` / `SKIP_GREETING` | **1** |
| `PENBOT_CUES_ON_PACK` | **1** (1.4.1, pending battery validation) — emotion chirps on, sound-first: park wheels + neck → face → cue → motion only after the sound ends + `CUE_MOTION_SETTLE_MS` **250**. Amp starts only when `!penbotMotionHold()`. Cliff/wall escape moves first and cancels a queued cue. Boot jingle / boot-happy cue / ack chirp stay off. `AMP_CUE_PEAK` **7600** / `_BAT` **5600**. Set **0** to return to face-only if the pack misbehaves. |
| `BOOT_PACK_CPU_MHZ` / `PHY` | **160** |
| Pack cold path | BLK=0 / dark SoftAP first, then eyes — never splash + Wi‑Fi + eyes together |

### 0.3 Wheels / web RC (long continuous spin)

| Constant | Value |
| :--- | :--- |
| `MOT_PWM_HZ` | **1000** |
| Motor LEDC channels | `MOT_LEDC_CH_*` **2 / 3 / 4 / 5** (timers 1–2); ch0 = BLK, timer 3 = servo; attach once at boot |
| `WHEEL_BREAKAWAY_PCT` (web/manual floor) | **50** |
| `WHEEL_POWER_PCT_BAT` | **68** |
| `WHEEL_DUAL_POWER_PCT_BAT` / `SPIN` | **60** / **56** |
| SoftAP **or** STA hold | **60** / dual **56** / spin **52** |
| Sustain after **1400** ms dual/spin | dual **52** / spin **50** / min travel **50** |
| SoftAP micro-coast | every **1400** ms × **70** ms (manual included) |
| Manual ease / stagger | **0.55** / **0** ms |
| Plug-reverse coast | **100** / dual **140** ms on pack |
| `WHEEL_MANUAL_MIX_CAP_BAT` | **72** |
| Per-wheel min travel (L/R, FWD/REV) | **50** each — identical |
| `WHEEL_AUTO_BREAKAWAY_PCT` (idle / touch / lift / escape floor) | **42** |
| `WHEEL_AUTO_MAX_TRAVEL_PCT` / `POWER` / `MAX_MIX` | **42** / **44** / **48** |
| `WHEEL_AUTO_REV_TRAVEL_PCT` / `WHEEL_ESCAPE_TRAVEL_PCT_BAT` | **42** / **42** (soft ramp from 12) |
| `WHEEL_R_REV_MATCH_PCT` | **100** |
| `WHEEL_STAGGER_MS` / `WHEEL_STAGGER_SAFE_MS` | **0** / **40** (escape only, non-blocking) |
| Eye push while driving | `EYE_PERIOD_DRIVE_BAT_MS` **220** / sustain **280**; safety face every **500** ms with **12** ms motor coast |
| L/R equality | No trim, no match factor, both wheels start together |
| Opposite-spin | Never stagger one wheel; LEFT/RIGHT = FWD+REV |
| Exclusivity | `penbotMotionHold` blocks mic/amp; audio/ear blocks wheels; neck released before drive |

SoftAP phone clients **must** get radio-hold caps (not full dual/spin). Long pedal holds derate after 1.4 s. **1.3.90 lesson:** ease 0.88 with no micro-coast on SoftAP dual = reboot. Idle, touch, lift and escape moves must call `setWheels(..., manualDrive=false, ...)` so they never run at web duty.

### 0.4 Wi‑Fi TX (pack)

Drive/neck **34** (8.5 dBm), idle **36**, join **44**, STA hold floor **40**. **Do not** restore 18–20 dBm on battery.

### 0.5 Cliffs / lift (behavior lock)

| Rule | Behavior |
| :--- | :--- |
| Front GPIO 14 | `ADC_2_5db`, desk ≤320 |
| Back GPIO 8 | `ADC_11db` pot-tuned (desk ~600–700); **not** front’s 2.5dB path |
| Single-edge red zone | **Hold** escape while still red: front → reverse, back → forward; re-arm after desk clear |
| Both red | **1.5 s** → scared; **5 s** → dizzy + opposite wheel spin |
| Safety face timing | Scared/dizzy/angry face is drawn when it triggers (motors coasted for the push), not after the escape ends |
| Escape drive | **42%** equal L/R (`WHEEL_ESCAPE_TRAVEL_PCT_BAT`), soft ramp, no blocking delay in the escape write |
| Back sensor fault | Rail ≥**4000** for **2500** ms while front = desk → back ignored; re-trusted after **600** ms below rail (`CLIFF_BACK_STUCK_RUN_MS` / `CLIFF_BACK_FAULT_CLEAR_MS`) |

### 0.6 Validation before any power/BLK/wheel/TX change

Battery-only, charger unplugged: (1) cold boot SoftAP, (2) long continuous web FWD/REV/rotate ≥30 s, (3) front/back cliff hold escape, (4) lift scared then dizzy, (5) confirm **no** brightness jump before any reboot, (6) idle soak ≥20 min with random moves (pack must not switch off), (7) wall red zone: scared face appears while it backs away, (8) straight FWD/REV tracks without one wheel lagging.

---

## Historical context (pre–emotion sound / 1.3.37)

Use the sections below to restore or debug pack reboots after emotion cue / welcome-jingle experiments. They summarize the **soft-boot ancestor** from agent work **before** cute emotion sound effects. Prefer **§0** for current constants.

| Item | Value |
| :--- | :--- |
| **Historical stable band** | **1.3.23 → 1.3.37** (verified on battery, Dec 7 2026) |
| **Soft-boot ancestor** | **1.3.37** — pack soft-boot, skip bright splash, no brownout loop |
| **Wi‑Fi + NVS baseline** | **1.3.31** (documented in `AGENTS.md` — do not regress SoftAP/STA) |
| **Regression starts** | User-added emotion chirps (~Dec 8), then **1.3.41+** cue sequencer, **1.3.42** melodic cues, **1.3.43** concurrent pack welcome+jingle |

**Source conversations:** [Copilot fixes update](70e039b3-c0dd-4215-9eca-e7771391bb59) (power/Wi‑Fi/neck/boot), [Emotion sound regression](2ad2800f-4695-4ebd-9666-2bd6fbb9f9d9) (what broke and what was attempted after).

---

## 1. Design goal

On **1S battery + IP5306 boost**, only **one heavy rail** should draw hard at a time:

- **3V3:** ESP32, mic, MAX98357A, TFT SPI + backlight  
- **5V (IP5306 OUT):** neck servo  
- **VM (battery + bulk caps):** dual N20 via DRV8833  

Overlapping **amp + wheels + neck + bright TFT** triggers **OCP / brownout → sudden reboot** (Wi‑Fi and SoftAP restart with the chip).

Pre–emotion-sound firmware solved this with **voice-only audio lock** and **strict boot staging**, not with extra cue playback paths.

---

## 2. What worked (must preserve or restore)

### 2.1 Audio power lock — **cloud voice / TTS only**

| Mechanism | Behavior |
| :--- | :--- |
| `penbotBeginAudio()` / `penbotEndAudio()` | Reference-counted; sets `gPowerShedFlags \|= POWER_SHED_AUDIO`. |
| `penbotAudioHold()` | True while any voice playback holds the lock. |
| `talk.cpp` | **Every** `talkSay()` wraps `penbotCloudTtsSay()` with `Begin`/`End` — no bypass. |
| **Core 1 while `penbotAudioHold()`** | Wheels commanded **0**; `STBY` **LOW**; neck **frozen** on pack (`NECK_FREEZE_DURING_AUDIO_BAT`); BLK → `TFT_BLK_DUTY_AUDIO` (**4**); eye SPI throttled; **ultrasonic pings skipped**; touch scans suppressed where implemented; `setWifiDriveLoad()` treats audio like drive load on pack. |
| **Mic** | `penbotEarBusy()` also blocks motion; listen arms only when ear/amp idle. |

There was **no** `penbotCueHold()`, **no** `cueMotionHoldUntil`, **no** `penbotRequestEmotionCue()` on boot, and **no** scheduled wheel action tied to chirp length.

Emotions were **face (+ optional neck)** and **wheels only when not in `penbotAudioHold()`** — not sound-then-move queues.

### 2.2 Pack boot — **soft-boot, no bright PSRAM splash**

Proven in **1.3.37** after `BOOT_PACK_SKIP_WELCOME 0` caused brownout loops:

| Constant / behavior | Working value |
| :--- | :--- |
| `BOOT_PACK_CPU_MHZ` | **80** |
| `BOOT_PACK_SKIP_AMP_BEEP` | **1** |
| `BOOT_PACK_SKIP_WELCOME` | **1** (pack must not run full USB-style splash during PSRAM bring-up) |
| `BOOT_PACK_SKIP_GREETING` | **1** (spoken greeting + SoftAP = OCP) |
| `BOOT_PACK_WIFI_DELAY_MS` | **800** |
| `BOOT_PACK_CORE0_DELAY_MS` | **3200** |
| `BOOT_PACK_SETTLE_MS` | **9000** (wheels / idle motion quiet through join window) |
| `BOOT_PACK_NECK_DELAY_MS` | **9000** |
| `TFT_BLK_DUTY_BOOT_PACK` | **4** (nearly off during bring-up) |
| `TFT_BLK_DUTY_BAT` | **28** (raise only **after** first live eye frame) |
| Pack welcome UI | **Skip** branded animation on pack; USB keeps full `BOOT_WELCOME_MS` splash. |

**Must not (pre-cue era):**

- Run **bright** `TFT_BLK_DUTY_WELCOME` (**150**) on pack with PSRAM sprite animation.  
- Play **boot jingle concurrent** with pack splash (`BootJingle` task + animation together) — that pairing appeared in **1.3.43** and fights 3V3.  
- Enable `BOOT_PACK_LIGHT_WELCOME` + concurrent audio unless you re-validate on real pack (AGENTS.md later allowed **sequential** splash **then** jingle only).

### 2.3 Core 1 staged hardware bring-up (after network)

Stable flow in `TaskCore1Hardware`:

1. Pack: dim BLK → skip splash → render **first** `EMOTION_IDLE` frame → signal `displayReadySemaphore`.  
2. Wait for `networkReady` (eyes only, throttled `BOOT_PACK_EYE_PERIOD_MS` on pack).  
3. **Then** enable subsystems with **~200 ms gaps** on pack: cliffs → touch cal → ultrasonic pins → **DRV8833** (STBY low) → **neck servo last** (`BOOT_PACK_NECK_DELAY_MS` / `neckReadyAt`).  
4. `packSettling` / `BOOT_PACK_SETTLE_MS`: **motors off**, no idle nibbles, reduced eye FPS.

Cliff ADC safety stayed **armed** during audio; only **non-critical** sensors were shed.

### 2.4 Motors (DRV8833)

| Rule | Detail |
| :--- | :--- |
| `STBY` (GPIO 48) | **LOW** at boot and whenever wheels idle; **HIGH** only while commanding motion. |
| Drive style (proven before PWM experiments) | **IN/IN `digitalWrite`** pairing in `writeMotorPair` with soft ease + stagger — restored in changelog **0003** after PWM/high-duty regressions. |
| Pack duty caps | `WHEEL_POWER_PCT_BAT` **48**; dual **40**; opposite spin **36**; extra caps when STA up: `WHEEL_*_BAT_WIFI_HOLD` **36 / 32 / 28**. |
| Stagger | `WHEEL_STAGGER_MS` **70** (pack dual start: left then right). |
| Audio | `penbotAudioHold()` → **never** stack drive on speech (`return` early in drive paths). |

### 2.5 Neck servo (GPIO 21, IP5306 5V)

| Rule | Detail |
| :--- | :--- |
| Slew | `NECK_MAX_STEP_DEG` **2.0**, `NECK_STEP_MS` **180**, `neckPanFromOffset()` — no slam into `NECK_PAN_MIN` (65). |
| Freeze on pack | `NECK_FREEZE_WHILE_WHEELS_BAT`, `NECK_FREEZE_DURING_WIFI_JOIN_BAT`, `NECK_FREEZE_DURING_AUDIO_BAT`, `NECK_FREEZE_WHILE_WIFI_HOLD_BAT` all **true**. |
| Release | Detach after settle (`NECK_RELEASE_IDLE_MS`) to cut hold current. |
| `EMO_REACT_PAN_DEG` | **16** max (not 48°). |

### 2.6 Wi‑Fi vs power (stable from 1.3.23 / 1.3.31)

Do **not** change join/scan/SoftAP logic when fixing power. Stable ideas that **coexist** with power policy:

- While house STA is linked, avoid TX cuts that drop SoftAP+STA (`WIFI_TX_HOLD_QDBM` floor).  
- `setWifiDriveLoad(!onUsb && (wheelsMoving \|\| penbotAudioHold()))` — voice counts as load on pack.  
- No `WiFi.mode()` / mid-session join while phone on `PenBot-Setup`.

See **`AGENTS.md` → Working Configuration** for SSID, channel, probe, NVS keys.

### 2.7 Voice volume (stable user-tuned band)

From **1.3.33** onward (user wanted audible voice without pack collapse); re-affirmed in changelog **0003**:

| Constant | Working value |
| :--- | :--- |
| `AMP_CLEAN_PEAK` | **18000** |
| `AMP_CLEAN_PEAK_BAT` | **13000** |
| `AMP_VOICE_GAIN_NUM` / `DEN` | **26** / **10** |
| `AMP_VOICE_VOL_BAT` | **88** |
| `AMP_SAMPLE_RATE_HZ` | **16000** (also mic-related paths) |

**No `AMP_CUE_*` in the critical path** before emotion sounds — cues did not exist.

### 2.8 Backlight + IP5306 keepalive

| Constant | Pre-cue typical |
| :--- | :--- |
| `TFT_BLK_DUTY_DRIVE_BAT` | **5** |
| `TFT_BLK_DUTY_AUDIO` | **4** |
| `TFT_BLK_KEEPALIVE_DUTY` / `MS` / `PERIOD_MS` | **72** / **280** / **10000** (later tuned down to **16** / **280** / **10000** in 1.3.43 — lower keepalive pulse = less 3V3 spike) |

### 2.9 Brownout

`disableBrownoutDetector()` on Core 1 for pack life — **servo inrush can trip BOD** even when policy is correct. This is a safety net, not permission to overlap loads.

---

## 3. What emotion sound effects added (likely reboot triggers)

When comparing to current `main.cpp` / `config.h`, these **post–1.3.37** additions are the usual suspects:

| Addition | Risk |
| :--- | :--- |
| `CueNote` tables + `cuePlayNotes()` / `penbotPlayEmotionCue()` | Extra amp bursts; `penbotBeginAudio` during cues extends power lock. |
| `penbotCueHold()` + `TFT_BLK_DUTY_CUE_BAT` (**8–22**) | Brighter face during cue vs `TFT_BLK_DUTY_AUDIO` (**4**). |
| `cueMotionHoldUntil` + emotion wheel actions | Longer “lock” windows; bugs can hold wheels zero **or** release early and overlap amp+motors. |
| `penbotRequestEmotionCue()` on **boot** happy | Amp + Wi‑Fi join + companion motion on same boot window. |
| `bootWelcomeJingleTask` **concurrent** with pack splash (**1.3.43**) | Amp + TFT SPI + BLK together on 3V3. |
| Sub-**~300 Hz** cue tones (early angry/think cues) | Speaker rattles / higher effective current on MAX98357A. |
| `gCueAbort` / cliff override complexity | Needed for safety, but easy to get ordering wrong vs `powerLock`. |
| `penbotPlayAckChirp()` in `talk.cpp` | Extra local chirps after failed TTS — more amp time on pack. |
| PWM motor drive + high `WHEEL_AUTO_POWER_PCT` (**60** in 1.3.43 changelog) | VM sag; **0003** reverted to proven IN/IN caps. |
| `penbotBeginAudio()` wait on `gWheelsActiveNow` / `gNeckActiveNow` | Good idea (**1.3.44**), but cues must **always** call `Begin`/`End` symmetrically or lock sticks. |

User report ([2ad2800f](2ad2800f-4695-4ebd-9666-2bd6fbb9f9d9)): only **happy** chirp behaved; **welcome missing on boot**; **random reboots** after emotion sounds — consistent with overlapping amp + motion + brighter boot path.

---

## 4. MUST DO (checklist for recovery)

1. **Single owner of the rail:** While `penbotAudioHold() \|\| penbotEarBusy()` (and any cue hold if you keep cues), wheels **0**, `STBY` **low**, neck frozen on pack, BLK at audio/drive floor.  
2. **Pack boot:** No bright full splash; defer motors/servo/neck until `networkReady` + settle; Core 0 delayed on pack.  
3. **Sound then move (if keeping emotion cues):** Face + cue first, **then** wheel action — **never** amp + dual N20 + neck together; cliff escape **must not** wait on chirp.  
4. **Voice path:** Keep `talk.cpp` wrapped in `penbotBeginAudio` / `penbotEndAudio`.  
5. **DRV8833:** STBY on-demand; stagger dual wheels on pack; respect `WHEEL_DUAL_POWER_PCT_BAT` and Wi‑Fi-hold caps.  
6. **Protect volumes:** Do not change `AMP_CLEAN_PEAK*`, `AMP_VOICE_VOL_BAT`, or Wi‑Fi timing unless the user explicitly approves (see `AGENTS.md`).  
7. **If reverting cues temporarily:** Remove boot `penbotRequestEmotionCue`, emotion-triggered `cuePlayNotes`, and concurrent welcome jingle; keep procedural eyes only — should match **1.3.37** stability for debugging.  
8. **Hardware (unchanged):** **1000µF** on VM/battery, **470µF** at neck servo, **10µF** on IP5306 5V OUT; mic/amp on **3V3** — no large caps on 3V3.

---

## 5. MUST NOT (regression list)

| Do not | Why |
| :--- | :--- |
| Raise pack `TFT_BLK_DUTY_BAT` above **4** or unequal to DRIVE/AUDIO/KEEPALIVE | Brightness jump → reboot (**1.3.86** lock). |
| SoftAP web RC at full dual/spin without radio-hold + sustain derate | Long pedal hold brownout (**1.3.85**). |
| Make back cliff use front `ADC_2_5db` | Pot max-CCW saturates 2.5dB (**1.3.83/84**). |
| Run USB welcome brightness + PSRAM sprite on pack | Documented brownout loop (**1.3.37**). |
| Play boot jingle **during** pack splash animation | 1.3.43 concurrent path; cues stay **off** on pack. |
| Spin wheels or move neck during cloud TTS / cue without hold | IP5306 OCP / ESP reset. |
| Raise `TFT_BLK_DUTY_WELCOME_PACK` toward USB levels during amp activity | 3V3 collapse. |
| Use low-frequency emotion cues (&lt; ~300 Hz) | Rattle + wasted current on 3W speaker. |
| Stack spoken boot greeting on pack with SoftAP bring-up | `BOOT_PACK_SKIP_GREETING` exists for this. |
| PWM both N20s at high duty on pack without proven VM headroom | Changelog **0002/0003** regression. |
| Call `WiFi.begin` / `WiFi.mode()` while phone on SoftAP | SoftAP flap; unrelated but masquerades as “power” reboot. |
| Put **1000µF** on IP5306 boost pad | OCP hiccup (use at servo/VM only). |
| Restore pack Wi‑Fi TX to 18–20 dBm | Pack rail collapse with SoftAP+eyes. |

---

## 6. Key files (pre-cue vs current)

| File | Stable-era role |
| :--- | :--- |
| `firmware/include/config.h` | Boot pack flags, BLK duties, wheel/audio peaks, neck freeze macros, Wi‑Fi TX caps. |
| `firmware/src/main.cpp` | `penbotBeginAudio`/`Hold`, Core 1 loop power lock, `packSettling`, staged init, `writeMotorPair`, BLK policy. |
| `firmware/src/talk.cpp` | TTS ↔ audio hold only (no ack chirp chain in earliest stable). |
| `firmware/include/ai_voice.h` | Declares `penbotBeginAudio`, `penbotEndAudio`, `penbotAudioHold` — **no** cue API in stable baseline. |
| `AGENTS.md` | Pack-only online, audio owns drivetrain (added/refined after 1.3.37). |

Current tree also has: `CueNote` arrays (~line 651+), `cuePlayNotes`, `bootWelcomeJingleTask`, `penbotPlayAckChirp`, `gCueAbort`, `gNeckActiveNow` gate in `penbotBeginAudio` — treat as **post-baseline** when diffing.

---

## 7. Suggested git-less diff strategy

1. Search for `penbotRequestEmotionCue`, `cueMotionHold`, `penbotCueHold`, `BootJingle`, `AMP_CUE`, `BOOT_PACK_LIGHT_WELCOME`, `TFT_BLK_DUTY_WELCOME_PACK_AUDIO`.  
2. Compare boot path in `playWelcomeBootAnimation()` and `TaskCore1Hardware` to **1.3.37** rules in §2.2–2.3.  
3. Confirm `powerLock` in Core 1 loop uses **`penbotAudioHold() \|\| penbotEarBusy()`** only if testing cue-free build.  
4. On pack: serial should show **“Pack soft-boot — skip welcome”** (or sequential light welcome **without** concurrent jingle) before motors init.  
5. Re-run `python -m platformio run` after changes; flash with auto-detected port per `AGENTS.md`.

---

## 8. Related changelogs in this repo

| File | Note |
| :--- | :--- |
| `changelog/0002_*` | Concurrent welcome+jingle, PWM wheels, lower BLK — **power regressions**. |
| `changelog/0003_*` | Restored voice peaks + IN/IN wheels + audio/neck wait — **partial recovery**. |
| `changelog/0001_*` | **1.3.42** emotion cue feature list — **after** stable baseline. |

---

## 9. One-line summary

**Locked now (1.3.86):** flat pack BLK at **4**, SoftAP/STA wheel radio-hold + sustain derate, cues off, skip pack splash, low TX — see **§0**.

**Before emotion sounds (1.3.37):** pack stayed up by **skipping the bright boot splash**, **staging hardware after Wi‑Fi**, and **freezing wheels/neck/dimming TFT whenever cloud voice held `penbotAudioHold()`** — with **no** emotion chirp sequencer competing for the same 3V3/VM budget.

**After emotion sounds:** keep cues **off** on pack (`PENBOT_CUES_ON_PACK = 0`). Re-introducing cues requires user auth + §0 validation; never concurrent with wheel/servo inrush or BLK raise.