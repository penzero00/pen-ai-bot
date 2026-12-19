#pragma once

// ============================================================================
// PEN-AI-BOT (CYBER-CUBE MINI) — MASTER ESP32-S3 (N16R8) PINOUT
// ============================================================================
// CRITICAL SAFETY: Never assign to Strapping Pins (0, 3, 45, 46)
// or Octal PSRAM/Flash Pins (26-32).

// --- 1. FACE DISPLAY (1.3" IPS TFT ST7789 240x240 SPI - 7-PIN & 8-PIN) ---
// BLK moved to GPIO 11 — GPIO 10 is DRV8833 BIN1 (as-soldered motor harness).
#define PIN_TFT_SCK         17  // SCL / SCK Hardware SPI Clock
#define PIN_TFT_MOSI        18  // SDA / MOSI Hardware SPI Data
#define PIN_TFT_DC          39  // DC / Data-Command Selector
#define PIN_TFT_RST         40  // RES / Reset (Active Low)
#define PIN_TFT_BLK         11  // BLK / Backlight (or hard-wire BLK to 3V3)
#define PIN_TFT_CS          -1  // No CS pin on 7-pin displays (CS is tied to GND internally)

// --- 2. AUDIO SYSTEM (I2S INMP441 MIC & MAX98357A AMP) ---
// Locked sound cluster: GPIO 4, 5, 6, 7, 15, 16 (mic + amp).
// As-soldered mic I2S (user-confirmed 2026-12-17): SD=6, WS=4, SCK=5.
#define PIN_MIC_SD          6   // INMP441 / MSM261 SD
#define PIN_MIC_WS          4   // INMP441 / MSM261 WS
#define PIN_MIC_SCK         5   // INMP441 / MSM261 SCK

#define PIN_AMP_BCLK        15  // Bit Clock (MAX98357A BCLK)
#define PIN_AMP_LRC         16  // Left/Right Word Select Clock (MAX98357A LRC)
#define PIN_AMP_DIN         7   // Data In (MAX98357A DIN)

// Amp uses I2S port 1 (mic owns port 0). SD_MODE tied to VIN/3V3 = LEFT channel only
// (datasheet: logic-high SD selects left word). Always put audio on LEFT (and duplicate
// to RIGHT for floating-SD / mono-mix modules).
// Hardware (as built): GAIN -> GND (12 dB), SD -> 3V3, VIN -> ESP32 3V3 with mic.
// Mic: INMP441 L/R tied to GND → left slot of a 32-bit stereo frame.
// Amp: SD_MODE tied to 3V3 → LEFT channel. Firmware duplicates L=R.
// GAIN strapped to GND (12 dB). Pack voice is peak-capped so the 3.3V LDO does not sag.
#define I2S_MIC_PORT_NUM    0
#define I2S_AMP_PORT_NUM    1
#define MIC_SAMPLE_RATE_HZ  16000
#define AMP_SAMPLE_RATE_HZ  16000  // MAX98357A playback rate
#define AMP_BOOT_BEEP_HZ    880
#define AMP_BOOT_BEEP_MS    400
#define AMP_CLEAN_PEAK      18000  // USB: clear without clipping
#define AMP_CLEAN_PEAK_BAT  13000  // pack: audible phrases without slamming 3V3
#define AMP_VOICE_GAIN_NUM  26     // legacy clip lift (cloud TTS normalises itself)
#define AMP_VOICE_GAIN_DEN  10
#define AMP_VOICE_VOL_BAT    88    // cap dashboard volume while on pack
// Emotion-cue amp caps (1.4.1: restored to their original values, user-authorized).
#define AMP_CUE_PEAK        7600   // cute cues stay below voice headroom
#define AMP_CUE_PEAK_BAT    5600   // pack cues: amp only — wheels/neck held until done

// ST7789 MADCTL orientation. Module was physically turned top→right (CW);
// rotate content one step left (CCW) from the old upside-down mount (2→1).
#define TFT_ROTATION        1
#define TFT_FACE_ROTATE_DEG 0
#define TFT_FACE_ROTATE_SCALE 1.0f

// Boot welcome splash (ST7789) — model brand stays penbot; wake name is Chuwi.
#define PENBOT_MODEL_VERSION   "penbot v1"
#define PENBOT_WAKE_NAME       "Chuwi"
#define PENBOT_FIRMWARE_NAME   "PenBot Core Multi-Provider AI"
#define PENBOT_FIRMWARE_VERSION "1.4.43"
#define PENBOT_FIRMWARE_RELEASE "Loosen mic sensitivity (+12dB 24-bit shift & softer VAD/RMS gates)"
// Mic + speaker diagnostic build (env:voice-diag sets this to 1). Normal
// firmware must leave it 0.
#ifndef PENBOT_VOICE_DIAG
#define PENBOT_VOICE_DIAG 0
#endif

// 1.4.1 (user-authorized): emotion cues back on pack, strictly sequenced —
// face + sound first, wheels/neck only after the sound ends. Boot jingle, boot
// happy cue and ack chirp stay OFF. Set 0 to return to face-only on pack.
#define PENBOT_CUES_ON_PACK 1
#define CUE_MOTION_SETTLE_MS  250   // quiet gap after a cue before wheels/neck
#define CUE_MIN_GAP_MS        900   // min spacing between emotion cues
#define PENBOT_SLEEP_SNORE    1     // soft nap chirp every ~5 s while asleep; 0 = silent naps
#define BOOT_WELCOME_MS        3400
#define BOOT_PACK_WIFI_DELAY_MS 400
// Core 1 parks BLK/motors first; then Core 0 brings SoftAP (RF is the big surge).
#define BOOT_PACK_CORE0_DELAY_MS 1200


// --- 3. SAFETY & INTERACTION SENSORS ---
// Touch moved off GPIO 4 (now mic WS) → TOUCH2 on GPIO 2.
// Entire brass head frame is the electrode (Dupont to GPIO 2). No live nets on frame.
#define PIN_TOUCH_PAD       2   // Capacitive Touch 2 — brass head-frame electrode
#define PIN_USONIC_TRIG     1   // Ultrasonic Trigger (Mounted in front of robot body)
#define PIN_USONIC_ECHO     42  // Ultrasonic Echo (was GPIO 5 — now mic WS)
#define USONIC_ENABLED      1   // Primary forward obstacle stop (body HC-SR04)
#define USONIC_MAX_MM       2000 // desk range
#define USONIC_MIN_MM       20   // a hand on the transducer is closer than 5 cm
#define SENSOR_STALE_MS     2800 // Prefer last-good; never jump to "blind"
#define USONIC_TIMEOUT_US   12000 // ~2 m max; reliable echo capture
#define USONIC_MEDIAN_N     5
#define USONIC_PING_GAP_MS  60   // faster red-zone reaction
#define USONIC_SPIKE_MM     220  // ignore one-off FAR jumps; closer is allowed
#define USONIC_SPIKE_CONFIRM 2
#define USONIC_FAIL_AS_CLOSE 6   // only after several misses, and only if already close

// Dual TCRT5000 cliff sensors:
//   Front D0 → GPIO 14 (ADC_2_5db)   Back A0 → GPIO 8 (ADC_11db, auto-cal)
// GPIO 8 is the only leftover ADC pin (1–20). GPIO 41 has no ADC (JTAG MTDI).
// GPIO 47 is SPICLK_P — do not use. GPIO 38 is the DevKit RGB — NEVER use.
// Hardware: front TCRT D0 on silkscreen 14 (Left J1 Pin 20).
//            back TCRT A0 on silkscreen 8  (Left J1 Pin 12). Leave 41/47 open.
#define PIN_CLIFF_FRONT_R   14
#define PIN_CLIFF_BACK_L    8
#define PIN_CLIFF_CENTER_D0 PIN_CLIFF_FRONT_R  // legacy alias
#define PIN_CLIFF_LEFT_D0   PIN_CLIFF_BACK_L
#define PIN_CLIFF_RIGHT_D0  PIN_CLIFF_FRONT_R
// Physical mount (as built):
//   Front (GPIO 14): under HC-SR04, angled down-forward at the desk.
//   Back  (GPIO 8): rear-corner frame, ~1.5 cm, ~45° down/outboard
// Escape: RF cliff → reverse; BL air → forward; both → grab.
// Front ADC GPIO 14: 12-bit ADC_2_5db (~0–1.25 V):
//   ~315  = desk SAFE (not red). Anything <= 320 is desk.
//   >320  = lost desk / incoming cliff (CLIFF / red).
// Back A0 GPIO 8: continuous analog voltage (independent of D0 pot/LED) on
// ADC_11db (0..3.1 V), auto-calibrated to desk baseline at boot; cliff rises.
#define CLIFF_DESK_MM       0
#define CLIFF_AIR_MM        400
#define CLIFF_ADC_DESK_MAX  320   // <=320 SAFE (315 is desk); >320 CLIFF
#define CLIFF_ADC_HYST      12    // clear cliff only after under 308
#define CLIFF_BACK_SCALE_DESK    280   // mapped desk band (below DESK_MAX-HYST)
#define CLIFF_BACK_REF_DEFAULT   700   // fallback A0 desk baseline (raw11)
#define CLIFF_BACK_REF_MIN       50    // A0 on bright desks can read below 400
#define CLIFF_BACK_REF_MAX       3600  // allow high desk baselines; only rail is stuck
#define CLIFF_BACK_TRIP_DELTA    260   // cliff trip offset above learned desk ref
#define CLIFF_BACK_TRIP_FLOOR    350   // A0 analog floor for light or dark desks
#define CLIFF_BACK_TRIP_CEIL     3850
#define CLIFF_BACK_CLEAR_HYST    100   // clear only after clearly back on desk
#define CLIFF_BACK_STUCK_HIGH    4050  // true 3.3V rail only
#define CLIFF_BACK_STUCK_CLEAR   3500
#define CLIFF_BACK_STUCK_RUN_MS  2500  // rail this long while front=desk → sensor fault, ignore back
#define CLIFF_BACK_FAULT_CLEAR_MS 600  // must read below rail this long to re-trust back
#define CLIFF_BACK_D0_AS_CLIFF   0     // A0 analog mode on GPIO 8 (disable D0 digital vote)
#define CLIFF_BACK_11DB_MV       3100
#define CLIFF_BACK_25DB_MV       1250
#define CLIFF_BACK_MV_TRIP       400
#define CLIFF_ACTIVE_HIGH   1
#define CLIFF_EDGE_MS       40  // arm escape quickly once in red zone
#define CLIFF_SAMPLE_N      5
#define CLIFF_SAMPLE_NEED   3   // >=3 of 5 = trip (finger cover or table drop)
#define CLIFF_HOLD_FRAMES   4   // ~64ms: motor vibration must not false-scare
#define CLIFF_BACK_HOLD_FRAMES 3   // ~48ms: snappy back edge (super-sensitive)
#define CLIFF_ESCAPE_SPEED  24  // Matched dual-wheel escape nibble
#define CLIFF_ESCAPE_HOLD_MS 220 // keep extending escape while still in red zone
#define CLIFF_CAL_SAMPLES   40  // boot desk samples to learn back ref11
#define SCARED_LONG_MS      1100 // prolonged scare → thinking + neck search
#define SCARED_NECK_PAN_DEG 20  // inside 65° right / 135° left window
#define SCARED_FACE_HOLD_MS 700  // brief scared latch so face returns to idle quickly

// Battery ADC retired — fuel gauge is the IP5306 LED bar on the 5V booster.
#define PIN_BATTERY_ADC             (-1)
#define BATTERY_DIVIDER_TOP_KOHM    10
#define BATTERY_DIVIDER_BOT_KOHM    10
#define BATTERY_EMPTY_MV            3300
#define BATTERY_FULL_MV             4200
#define BATTERY_CAL_SCALE_NUM       1000
#define BATTERY_CAL_SCALE_DEN       1000
#define BATTERY_CAL_OFFSET_MV       0
#define BATTERY_ADC_SAMPLES         32
#define BATTERY_EMA_NUM             1
#define BATTERY_EMA_DEN             12
#define BATTERY_PCT_STEP            1
#define BATTERY_PCT_HYSTERESIS      1
#define BATTERY_PCT_CATCHUP         8
#define BATTERY_DRIVE_HOLD          1
#define BATTERY_PCT_BOOT_SNAP_MS    8000
#define BATTERY_CHARGE_ON_DELTA_MV    120
#define BATTERY_CHARGE_HOLD_DELTA_MV   50
#define BATTERY_CHARGE_ON_HITS          4
#define BATTERY_CHARGE_OFF_HITS         6
#define BATTERY_CHARGE_BOOT_GUARD_MS 5000
#define BATTERY_CHARGE_HAPPY_MS       2200
#define PIN_CHARGE_SENSE            (-1)
#define CHARGE_SENSE_ACTIVE_LOW     1

// --- 4. DRIVE: N20 MOTORS + DRV8833 (MCXK-E) + NECK SERVO ---
// CRITICAL HARDWARE SPECIFICATION FOR ESP32-S3 (N16R8):
// GPIO 33 to 37 are permanently bonded to the internal 8MB Octal PSRAM bus!
// Never use GPIO 0, 3, 45, 46 (strapping) or GPIO 19/20 (USB D±).
//
// DRV8833 breakout (3× NC, no PWMA/PWMB, no VCC pad) — as-soldered harness:
//   AIN1=12, AIN2=13, BIN1=10, BIN2=9, STBY=48
//   PWM on INx1 / INx2; STBY HIGH only while driving (LOW = motors off).
//   VM ← battery +, GND ← star ground.
//
// POWER BULK CAPS (on-hand parts: 1000µF 16V, 470µF 10V, 100µF 50V, 10µF 50V, 10µF 400V):
//   • 1000µF 16V → battery / IP5306 BAT± / DRV8833 VM  (KEEP on the cell. Not 5V OUT.)
//   • 10µF 50V   → IP5306 5V OUT pads only
//   • 470µF 10V  → neck servo VCC–GND at the servo
//   • 100µF 50V  → ESP32 5V pin
//   • 10µF 400V  → MAX98357A VIN on 3V3 (as built; never 470/1000µF on 3V3)
// A 1000µF on 5V OUT at K-on can trip boost OCP. Same 1000µF on BAT± is correct.
#define PIN_MOT_AIN1        12  // Left N20 AIN1 (as soldered)
#define PIN_MOT_AIN2        13  // Left N20 AIN2 (as soldered)
#define PIN_MOT_BIN1        10  // Right N20 forward PWM (BO1/BO2)
#define PIN_MOT_BIN2        9   // Right N20 reverse PWM
#define PIN_MOT_STBY        48  // HIGH = driver on; 10k pulldown to GND recommended
// Left motor is electrically reversed vs chassis (AIN1=12 FWD-command was reverse).
// Invert so FWD = AIN2 (GPIO 13) HIGH, REV = AIN1 (GPIO 12) HIGH.
#define MOT_INVERT_LEFT     1
#define MOT_INVERT_RIGHT    0
// Duty scale for mix math (0..MOT_PWM_MAX). Drive path uses continuous
// high-floor LEDC PWM (1.3.89): smooth torque, pack-capped duty (never 100%),
// breakaway floor so N20s actually move. Do NOT regress to sign-only full-ON
// or low-duty LEDC, and do NOT use 60Hz frame-chop (jerky + high peak).
#define MOT_PWM_HZ          1000
#define MOT_PWM_BITS        8
#define MOT_PWM_MAX         ((1 << MOT_PWM_BITS) - 1)
#define MOT_LEDC_CH_AIN1    2   // timer 1 (ch0 = BLK timer 0, servo = timer 3)
#define MOT_LEDC_CH_AIN2    3
#define MOT_LEDC_CH_BIN1    4   // timer 2
#define MOT_LEDC_CH_BIN2    5
#define WHEEL_BREAKAWAY_PCT 50  // min continuous duty% when moving on pack (N20 stiction)
// Legacy aliases: forward-leg pins (AIN1 / BIN1). Prefer PIN_MOT_* in new code.
#define PIN_SERVO_WHEEL_L   PIN_MOT_AIN1
#define PIN_SERVO_WHEEL_R   PIN_MOT_BIN1
#define PIN_SERVO_NECK_PAN  21  // 180° Neck Pan
// GPIO 38 = DevKit RGB LED only — do not wire sensors here
// GPIO 14 = cliff FRONT D0 (ADC_2_5db)
// GPIO 8  = cliff BACK A0 (ADC_11db auto-cal at boot). GPIO 41/47 left open.

// --- 5. KINEMATICS & SAFETY THRESHOLDS ---
// Red-zone at ~10 cm (well outside HC-SR04's <3 cm physical blind zone).
#define USONIC_STOP_DIST_MM 120  // Body HC-SR04 → SCARED / reverse (~12 cm)
#define WALL_STOP_DIST_MM   USONIC_STOP_DIST_MM // legacy alias (body)
#define WALL_CLEAR_DIST_MM  200  // drop the close latch once obstacle clears
// Scare/escape: short soft equal-reverse. Hard dual reverse was browning pack.
#define WALL_SCARE_REVS     0.22f
#define WALL_SCARE_MS       380
#define WALL_CLOSE_HOLD_MS  180
#define WALL_CLOSE_GAP_MS   80
#define WALL_CLEAR_HOLD_MS  220
#define USONIC_CLOSE_CONFIRM 5  // less hair-trigger on single bump glitches
#define WALL_REV_SPEED      18  // Soft equal reverse (must move, not slam)
#define WALL_REV_PAUSE_MS   900
// Pack escape travel — dual N20 reverse is the worst VM surge.
// 1.4.0: 18–22% at 1 kHz never broke N20 stiction, so wall/cliff escapes
// did not move. Escape now uses the auto floor (still below web duty).
#define WHEEL_AUTO_REV_TRAVEL_PCT  42
#define WHEEL_ESCAPE_TRAVEL_PCT_BAT 42
// Autonomy wheel motion: gentle bit-by-bit. 2.0 revs is a NEVER-EXCEED cap,
// not a target — normal actions are a small fraction of one turn.
#define WHEEL_AUTO_MAX_REVS        2.0f
#define WHEEL_AUTO_NIBBLE_REVS_MIN 0.18f
#define WHEEL_AUTO_NIBBLE_REVS_MAX 0.45f
#define WHEEL_SERVO_FULL_RPM       55   // ~SG90 continuous at full travel
// Idle/auto nibbles must reach breakaway or random moves look dead on pack.
// 1.3.99: idle + sensor/touch-triggered moves run at 42% (web stays 50%+).
#define WHEEL_AUTO_BREAKAWAY_PCT   42
#define WHEEL_AUTO_MAX_MIX         48
#define WHEEL_AUTO_MAX_TRAVEL_PCT  42
#define WHEEL_AUTO_POWER_PCT       44
#define WHEEL_R_REV_MATCH_PCT  100  // equal L/R on escape reverse (was 115)
#define CLIFF_REV_SPEED     WALL_REV_SPEED
#define NAV_SECTOR_PAN_DELTA_DEG  25  // stay inside 65° right / 135° left
#define NAV_SCAN_SETTLE_MS        300
#define NAV_TURN_SPEED            12
#define NAV_CREEP_SPEED           12
#define NAV_ESCAPE_REV_SPEED      WALL_REV_SPEED
#define NAV_ESCAPE_REV_MS         WALL_SCARE_MS
#define NAV_ESCAPE_TURN_MS        0
#define NAV_RESCAN_MS             4500
// Brass head-frame capacitive touch on GPIO2 (TOUCH2).
// A tap or finger on the brass must fire; a parked rubber-sleeve wire is
// folded into rest so it does not look like a hold.
#define TOUCH_CHG_TIMES         700  // less sensitive — nearby objects must not pan
#define TOUCH_BASELINE_SAMPLES  40
#define TOUCH_SETTLE_MS         300
#define TOUCH_SAMPLES_PER_POLL  4
#define TOUCH_DELTA_COUNTS      2200  // real finger on brass — ignore nearby objects
#define TOUCH_DELTA_PCT_NUM     18    // 18% of rest
#define TOUCH_DELTA_PCT_DEN     100
#define TOUCH_CONFIRM_SAMPLES   6     // ~100 ms — wire/objects must not pan
#define TOUCH_DEBOUNCE_MS       100
#define TOUCH_RELEASE_SAMPLES   4
#define TOUCH_BASELINE_DIV      8     // fold idle / wire bias fast
#define TOUCH_STEADY_MS         120   // stable extra C (sleeve on brass) → rest
#define TOUCH_STEADY_JITTER     450
#define TOUCH_WIRE_SWING_MAX    1800  // below this + steady = wire, not a hand
#define TOUCH_HAPPY_MS          1400  // light tap: happy face + one pan, no rotate
#define TOUCH_PAN_MS            700   // one-shot neck bump on tap, then center
#define TOUCH_HOLD_SPIN_MS      3000  // hold brass 3s → start rotate
#define TOUCH_SPIN_MS           3000  // rotate 3s then stop (even if still held)
#define TOUCH_SULK_REVERSE_MS   500
#define TOUCH_DOUBLE_TAP_MS     450   // 2 taps → force mic listen (still name-gated)
#define EMO_REACT_MS            1100
// Must stay inside right travel (CENTER−MIN = 25°). 48° used to slam into NECK_PAN_MIN.
#define EMO_REACT_PAN_DEG       16
#define CLIFF_REVERSE_MS       360   // initial escape pulse; held while red-zone
#define LIFT_SCARED_MS         1500  // both cliffs red 1.5s → scared face
#define LIFT_DIZZY_MS          5000  // held in air 5s → dizzy + wheel rotate
#define PICKUP_DEBOUNCE_MS     LIFT_DIZZY_MS
#define CLIFF_PANIC_PAN_DEG 18
#define DIZZY_PAN_DEG       18
#define SCARED_WHEEL_JITTER 0
#define DIZZY_WHEEL_KICK    16  // Opposite-spin struggle while lifted 5s+
#define SULK_REVERSE_SPEED  10
#define TOUCH_SPIN_SPEED    12  // Soft in-place rotate when touch held ~5s

// Playful idle autonomy — brief, bounded, pack-safe N20 + DRV8833 motion.
#define IDLE_SLEEP_AFTER_MS       240000  // 4 min quiet before a nap
#define IDLE_ACTION_MIN_MS        1400
#define IDLE_ACTION_MAX_MS        3200
#define IDLE_WIGGLE_MS            2200
#define IDLE_THINK_MS             1400
#define IDLE_SHUFFLE_MS           220
#define IDLE_ROAM_MS              200
#define IDLE_SPIN_MS              180
#define IDLE_EXPLORE_MS           200
#define IDLE_SLEEP_MS_MIN         10000
#define IDLE_SLEEP_MS_EXTRA       6000
#define IDLE_WIGGLE_PAN_DEG       20  // right only has −25° of travel
#define IDLE_SHUFFLE_SPEED        22
#define IDLE_ROAM_SPEED           22
#define IDLE_SPIN_SPEED           22
#define IDLE_FIDGET_SPEED         24
#define IDLE_FIDGET_MS_MIN        380
#define IDLE_FIDGET_MS_MAX        720
#define IDLE_EXPLORE_SPEED        22
// No idle spoken chatter — AI speaks only after user voice / web inject.
#define USER_EMOTION_HOLD_MS      3500
// SoftAP identity is FIXED — wake name is Chuwi; Wi-Fi SSID stays PenBot-Setup.
#define PENBOT_AP_SSID            "PenBot-Setup"
#define PENBOT_AP_PASS            "12345678"
// Working SoftAP+STA builds used a fixed 2.4 GHz SoftAP channel (see 30ed02f8).
#define PENBOT_AP_CHANNEL         6
// Match the robot's default Philippines locale so 2.4 GHz channels 12–13
// are available when a home router selects them.
#define WIFI_COUNTRY_CODE         "PH"
#define WIFI_COUNTRY_FIRST_CH     1
#define WIFI_COUNTRY_CHANNELS     13
#define WIFI_COUNTRY_MAX_TX_DBM   11

// After the spoken reply: 5 s of silence ends the conversation (motion unlocks).
#define VOICE_SESSION_MS          5000
// Thinking face max hold while waiting on cloud (also cleared on idle/ignore).
#define VOICE_THINK_HOLD_MS       2500
// Digital clock overlay after "what time is it" / keyword "time".
#define CLOCK_SHOW_MS             8000  // after speak — needs time on the ST7789
// Spotify-style now-playing overlay after voice "play …".
#define SPOTIFY_SHOW_MS           12000

// Retired SG90 continuous-servo pulse table (kept for reference only).
// Live drive path uses DRV8833 duty on AIN1/AIN2 + BIN1/BIN2 (see MOT_PWM_*).
//   Left  (AIN1/AIN2 @ GPIO 12/13, MOT_INVERT_LEFT): PWM reverse / forward
//   Right (BIN1/BIN2 @ GPIO 10/9):  PWM forward / reverse
//   STBY  (GPIO 48): HIGH only while a wheel command is active
#define WHEEL_L_FWD_US      1500
#define WHEEL_L_REV_US      450
#define WHEEL_L_NEUTRAL_US  1000
#define WHEEL_R_FWD_US      420
#define WHEEL_R_REV_US      1200
#define WHEEL_R_NEUTRAL_US  800
// Soft PWM travel caps — N20s on battery via DRV8833 LEDC; keep inrush within
// what the VM bulk can absorb (STBY on-demand + staggered start + exclusivity).
// 1.3.93: breakaway must be high enough to move; SoftAP surge limited by ease/
// stagger/micro-coast — NOT by running below breakaway (that made wheels dead).
#define WHEEL_POWER_PCT_BAT      68  // max continuous duty%; never 100%
#define WHEEL_POWER_PCT_USB      82
#define WHEEL_DUAL_POWER_PCT_BAT 60  // both N20s continuous duty%
#define WHEEL_SPIN_POWER_PCT_BAT 56  // opposite-spin continuous duty%
#define WHEEL_DUAL_MIN_TRAVEL_PCT 50 // >= breakaway continuous floor
// Long web-RC holds: cruise near breakaway (not below) + micro-coast for soak.
#define WHEEL_SUSTAIN_DERATE_MS           1400
#define WHEEL_DUAL_SUSTAIN_PCT_BAT        52
#define WHEEL_SPIN_SUSTAIN_PCT_BAT        50
#define WHEEL_DUAL_SUSTAIN_MIN_TRAVEL_PCT 50
#define WHEEL_MANUAL_MIX_CAP_BAT          72
// Periodic micro-coast so VM bulk recharges (pack SoftAP web needs this).
#define WHEEL_SUSTAIN_COAST_EVERY_MS      1400
#define WHEEL_SUSTAIN_COAST_MS            70
#define WHEEL_SUSTAIN_COAST_MANUAL        1  // web RC: brief soak, not chop
// Ease factor per ~16ms frame (1.0 = instant). Soft enough for pack, firm for move.
#define WHEEL_EASE_BAT           0.16f
#define WHEEL_EASE_MANUAL_BAT    0.55f
#define WHEEL_EASE_USB           0.35f
#define WHEEL_EASE_SAFE          0.25f
// Same-direction dual stagger (auto only). Manual/web = 0 — staggering the
// right half with softScaleR=0 left the right wheel looking permanently stuck.
#define WHEEL_STAGGER_MS         0   // 1.3.99: L/R start together (50 ms lag veered short idle moves)
#define WHEEL_STAGGER_MS_MANUAL  0
#define WHEEL_STAGGER_SAFE_MS    40
#define WHEEL_L_FWD_MIN_TRAVEL_PCT  50
#define WHEEL_L_REV_MIN_TRAVEL_PCT  50
#define WHEEL_R_FWD_MIN_TRAVEL_PCT  50
#define WHEEL_R_REV_MIN_TRAVEL_PCT  50// Pack plug-reverse coast (sudden stick flip) — dual plug is worst surge.
#define WHEEL_PLUG_COAST_MS_BAT       100
#define WHEEL_PLUG_COAST_DUAL_MS_BAT  140
#define WHEEL_PLUG_COAST_MS_USB       40
// Pack-safe TX (1.3.70/71): SoftAP+STA + eyes already load 3V3; 18–20 dBm
// join/idle was re-introduced in 1.3.76 and trips IP5306/LDO on battery.
#define WIFI_TX_DRIVE_BAT_QDBM   34  // 8.5 dBm while N20s pull pack
#define WIFI_TX_NECK_BAT_QDBM    34  // 8.5 dBm while neck loads 5V
#define WIFI_TX_IDLE_QDBM        36  // 9 dBm SoftAP/STA idle on pack
#define WIFI_TX_JOIN_QDBM        44  // 11 dBm during scan/join on pack
#define WIFI_TX_USB_QDBM         60  // 15 dBm when USB-powered
// Keep PenBot-Setup SoftAP up while joining the house router in AP+STA.
// Dropping SoftAP disconnects the phone from the dashboard — never do that.
// Boot: SoftAP first, pause amp/servo/wheels, join saved Wi-Fi within ~5–8s.
#define WIFI_STA_JOIN_TIMEOUT_MS    18000
#define WIFI_BOOT_JOIN_BUDGET_MS    16000
#define WIFI_STA_UP_CONFIRM_HITS     2  // ~100 ms at 50 Hz before icon / telemetry
#define WIFI_STA_LOSS_GRACE_MS       2500  // brief beacon blip only; real drops clear icon now
#define WIFI_RETRY_BASE_MS           1500
#define WIFI_RETRY_MAX_MS            10000
#define WIFI_JOIN_DISCONNECT_SETTLE_MS 300
// After this many reason-15 failures, join STA-only then restore SoftAP.
#define WIFI_HANDSHAKE_STA_ONLY_AFTER  2
// Manual Connect saves NVS then reboots; boot quiet-join avoids SoftAP reason-15.
#define WIFI_REBOOT_AFTER_SAVE_MS      2200
// Once linked, never let drive/voice/neck TX cuts drop SoftAP+STA.
#define WIFI_TX_HOLD_QDBM        40  // 10 dBm floor while house STA is up
// Soften pack wheel duty when SoftAP client and/or house STA are up.
// Keep >= breakaway so web RC still moves; surge limited by ease/stagger/coast.
#define WHEEL_POWER_PCT_BAT_WIFI_HOLD 60
#define WHEEL_DUAL_POWER_PCT_BAT_WIFI_HOLD 56
#define WHEEL_SPIN_POWER_PCT_BAT_WIFI_HOLD 52
#define NECK_FREEZE_WHILE_WHEELS_BAT true
#define NECK_FREEZE_DURING_WIFI_JOIN_BAT true
#define NECK_FREEZE_DURING_AUDIO_BAT true
#define NECK_FREEZE_WHILE_WIFI_HOLD_BAT true
#define CPU_MHZ_USB              160
// Fixed 160 MHz on pack: 80 MHz doubles WiFi.mode() PHY cal time and trips
// TIMERG1 INT_WDT (looks like a power cut). Proven band 1.3.23→1.3.54 / 1.3.69.
#define CPU_MHZ_BAT              160
#define CPU_MHZ_DRIVE_BAT        160
#define BOOT_PACK_CPU_MHZ        160
#define BOOT_PACK_PHY_CPU_MHZ    160
#define BOOT_PACK_SKIP_AMP_BEEP  1
#define BOOT_PACK_SKIP_WELCOME   1   // pack MUST skip PSRAM splash (IP5306 brownout loop)
// 1.4.1 (user-authorized): silent pack welcome. NOT the boot-time splash
// (SKIP_WELCOME stays 1). It plays inside the live loop after SoftAP is up, in
// place of the settle-period eye frames: same BLK (4), same push cadence
// (BOOT_PACK_EYE_PERIOD_MS), no sound, motors/neck still parked.
#define BOOT_PACK_LIGHT_WELCOME  1
#define BOOT_PACK_WELCOME_MS     2400
#define BOOT_PACK_SETTLE_MS      5000  // quiet motors after SoftAP+eyes
#define BOOT_PACK_SKIP_GREETING  1   // spoken greeting + SoftAP together trips boost OCP
#define BOOT_PACK_WELCOME_LATER_MS 0
#define BOOT_PACK_NECK_DELAY_MS  6500

#define BOOT_COMPANION_ARM_MS    3000  // USB+pack: ignore touch/scare/spin until sensors rest
// Cheap IP5306 (no I2C) cuts 5V after ~32s if load < 45–70 mA.
// Do not wire IP5306 KEY to GPIO 8 (back cliff) or GPIO 47 (SPICLK_P).
// Leave -1 (TFT floor + Wi-Fi is the software keep-alive).
#define PIN_IP5306_KEY           (-1)
#define IP5306_KEY_PULSE_MS      50
#define IP5306_KEY_PERIOD_MS     20000
#define PAIRING_QR_AUTO_DISMISS_MS 10000 // first-setup QR only; auto-return to eyes
#define BOOT_PACK_TFT_SPI_HZ     8000000
#define TFT_SPI_HZ_USB           20000000
#define BOOT_PACK_EYE_PERIOD_MS  80   // ~12 FPS during settle
// Power policy (IP5306 Type-C boost + K button):
// - Normal run: K-button ON (boost 5V). Pack-only (charger unplugged) preferred.
// - Charge-while-off: plug IP5306 Type-C, then press K to cut 5V — pack still charges.
// - Many IP5306 clones AUTO-ENABLE 5V when Type-C is plugged (powers whole robot).
//   Firmware charge-nap deep-sleeps after shutting motors/TFT/WiFi so light-load
//   cutoff can drop 5V while charging continues. Wake = K cycle / power restore.
// - Flash via ESP32 USB (esptool). Avoid ESP USB + booster Type-C together.
// Deep sleep / charge nap disabled (use hardware K-button on IP5306).
#define PENBOT_ALLOW_CHARGE_SLEEP  0
#define PENBOT_CHARGE_WHILE_OFF    0
#define PENBOT_CHARGE_BOOT_SLEEP_MS  0
// Stop wheels if no fresh motion packet arrives (phone drop / stuck stick).
// Web stick priority window — idle/fidget must not reclaim wheels on brief gaps.
#define DRIVE_CMD_TIMEOUT_MS     1800
// Release neck hold-current quickly after settling (on-demand servo power = 0 mA idle).
#define NECK_RELEASE_SETTLE_DEG  2.5f
#define NECK_RELEASE_IDLE_MS     450
#define NECK_RELEASE_ONLY_CENTER 0  // release hold PWM after settling at any angle
#define NECK_AUTO_CENTER_MS      1500  // hold a commanded angle this long, then return to center
#define NECK_AUTO_CENTER_WATCHDOG_MS 8000 // never arrived (frozen) → center anyway
// Eye push cadence: full 60FPS on USB idle; throttle on pack / drive.
#define EYE_PERIOD_USB_MS        16   // ~60 FPS
#define EYE_PERIOD_BAT_MS        65   // ~15 FPS — smooth eyes, lower 3.3V SPI draw
#define EYE_PERIOD_DRIVE_BAT_MS  220  // less SPI while N20s + SoftAP share 3V3
#define EYE_PERIOD_SUSTAIN_DRIVE_BAT_MS 280
// Scared/dizzy/angry face during a pack escape: wheels coast for each push.
#define EYE_SAFETY_PUSH_BAT_MS   500  // refresh interval while escaping
#define EYE_SAFETY_COAST_MS      12   // STBY-low settle before the SPI push
// --- Post-1.3.37 cue eye cadence (COMMENTED — 1.3.37 had voice-only audio lock) ---
// #define EYE_PERIOD_CUE_MS        80
// #define EYE_PERIOD_CUE_BAT_MS    140
#define EYE_PERIOD_CUE_MS        80   // stub (cues disabled)
#define EYE_PERIOD_CUE_BAT_MS    140
// Pack BLK: 5 kHz avoids 250 Hz strobe; cruise stays modest. Keepalive MUST
// equal cruise — any step above BAT (1.3.76 used 72 vs 28) spikes 3V3 every
// 10 s and matches "stable a moment, then flicker, then off" (changelog 0035).
#define TFT_BLK_PWM_HZ           5000
#define TFT_BLK_DUTY_WELCOME     150  // USB splash only, then drop
// --- Post-1.3.37 pack splash / jingle BLK (COMMENTED OUT) ---
// #define TFT_BLK_DUTY_WELCOME_PACK 6
// #define TFT_BLK_DUTY_WELCOME_PACK_AUDIO 4
// #define BOOT_PACK_JINGLE_SCALE 0.50f
#define TFT_BLK_DUTY_WELCOME_PACK 4   // unused when LIGHT_WELCOME=0 / SKIP_WELCOME=1
#define TFT_BLK_DUTY_WELCOME_PACK_AUDIO 4
#define BOOT_PACK_JINGLE_SCALE 0.0f   // jingle disabled (1.3.37 had none)
#define TFT_BLK_DUTY_USB         36   // dim after welcome
#define TFT_BLK_DUTY_BOOT_PACK   4    // nearly off during PSRAM/SPI bring-up on pack
// Pack BLK is FLAT: cruise == drive == audio == keepalive == boot floor.
// Any step up after wheels/audio (4→14) is the visible spike → IP5306 reboot.
#define TFT_BLK_DUTY_BAT         4    // MUST equal DRIVE/AUDIO (no pack raise ever)
#define TFT_BLK_DUTY_DRIVE_BAT   4    // floor while wheels or neck move
#define TFT_BLK_DUTY_AUDIO       4    // floor while speaking so 3V3/amp stay clear
// --- Post-1.3.37 cue BLK (COMMENTED — use AUDIO floor only) ---
// #define TFT_BLK_DUTY_CUE         22
// #define TFT_BLK_DUTY_CUE_BAT     4
#define TFT_BLK_DUTY_CUE         4
#define TFT_BLK_DUTY_CUE_BAT     4
#define TFT_BLK_KEEPALIVE_DUTY   4    // MUST equal TFT_BLK_DUTY_BAT (no brightness spike)
#define TFT_BLK_KEEPALIVE_MS     280
#define TFT_BLK_KEEPALIVE_PERIOD_MS 10000
// After any pack drive/audio/neck: keep SPI/neck quiet this long (rail recover).
#define TFT_BLK_RAISE_HOLD_MS    2500
#define TFT_BLK_PACK_RAISE_STEP_MS 250  // if BAT ever > floor, +1 only this slow
#define PACK_POST_MOTION_CAP_MS  1200  // VM/5V bulk recharge after wheels stop
#define PACK_POST_MOTION_EYE_MS  2500  // keep eye SPI throttled after wheels stop
// Neck on IP5306 5V + 470–1000µF: visible pan, slew-limited (no snaps).
// Freeze pan while wheels move on pack so VM + 5V inrush never stack.
#define NECK_PAN_EASE            0.07f
#define NECK_PAN_EASE_BAT        0.05f
#define NECK_MAX_STEP_DEG        2.0f  // softer increments — no aggressive right snaps
#define NECK_STEP_MS             180   // slower slew reduces shared-rail spikes
#define NECK_LIMIT_SOFT_ZONE_DEG 12.0f // slow further when approaching pan stops
// Serial telemetry spam wastes CPU/flash wait — keep quiet on pack.
#define SERIAL_TELEMETRY_MS      0    // 0 = disabled loop alive print
#define NECK_SERVO_MIN_US   500
#define NECK_SERVO_MAX_US   2400
#define NECK_PAN_CENTER     90
#define NECK_PAN_MIN        65   // right stop: −25° from center (KEEP)
#define NECK_PAN_MAX        135  // left stop (KEEP)
#define NECK_TILT_CENTER    90
