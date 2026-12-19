# pen-ai-bot (Cyber-Cube Mini) — Master Hardware Pinout & Direct Wiring Specification

Comprehensive hardware pinout, electrical specification, and direct assembly guide for the **ESP32-S3 DevKitC-1 (N16R8)** microcontroller (16MB Flash, 8MB Octal PSRAM).

This guide is designed for **permanent direct assembly** (point-to-point soldering, perfboard/protoboard, custom PCB, or crimped wire harnesses). It does **not** use a solderless breadboard, which is unsuitable for compact desktop robots due to high contact resistance and motor current spikes.

**Revision focus:** As-soldered **DRV8833** harness (`AIN1=12`, `AIN2=13`, `BIN1=10`, `BIN2=9`, `STBY=48`); cliff Front **D0 on GPIO 14**, cliff Back **D0 on GPIO 8** (same analogRead path; GPIO 41/47 unused; GPIO 38 is DevKit RGB — unused); head VL53L0X removed; TFT `BLK` on **GPIO 11**. Sound cluster stays locked to **GPIO 4 / 5 / 6 / 7 / 15 / 16**.

Source of truth in firmware: `firmware/include/config.h`.

---

## 1. ESP32-S3 DevKitC-1 Official Physical Header Pinout

Official 44-pin header layout for the **ESP32-S3 DevKitC-1** board (USB ports facing downward).
- **Left Header (J1)**: 22 pins
- **Right Header (J3)**: 22 pins

> [!CAUTION]
> **Silkscreen Labels vs. Counting Pins:**
> Always read the white text printed on the PCB (`12`, `11`, `9`, etc.).
> Counting pins from the top is NOT the same as the GPIO number (e.g., physical Pin 10 is GPIO 17, while GPIO 10 is physical Pin 16).

```text
                               ESP32-S3 DevKitC-1 (Top View)
                                        ┌───────────┐
                                        │    PCB    │
                                        │  ANTENNA  │
                                        └───────────┘
               LEFT HEADER (J1)                               RIGHT HEADER (J3)
     [Pin 1 ]  3V3  ── 3.3V Power Out            [Pin 1 ]  GND  ── Common Ground
     [Pin 2 ]  3V3  ── 3.3V Power Out            [Pin 2 ]  TX   ── GPIO 43 (UART0 TX)
     [Pin 3 ]  RST  ── Reset (CHIP_PU)           [Pin 3 ]  RX   ── GPIO 44 (UART0 RX)
     [Pin 4 ]  4    ── GPIO 4  [Mic WS]          [Pin 4 ]  1    ── GPIO 1  [Ultrasonic TRIG]
     [Pin 5 ]  5    ── GPIO 5  [Mic SCK]         [Pin 5 ]  2    ── GPIO 2  [Touch Screw]
     [Pin 6 ]  6    ── GPIO 6  [Mic SD]          [Pin 6 ]  42   ── GPIO 42 [Ultrasonic ECHO]
     [Pin 7 ]  7    ── GPIO 7  [Amp DIN]         [Pin 7 ]  41   ── GPIO 41 (open — no ADC)
     [Pin 8 ]  15   ── GPIO 15 [Amp BCLK]        [Pin 8 ]  40   ── GPIO 40 [TFT RST]
     [Pin 9 ]  16   ── GPIO 16 [Amp LRC]         [Pin 9 ]  39   ── GPIO 39 [TFT DC]
     [Pin 10]  17   ── GPIO 17 [TFT SCK]         [Pin 10]  38   ── GPIO 38 (RGB LED — unused)
     [Pin 11]  18   ── GPIO 18 [TFT MOSI]        [Pin 11]  37   ── [PSRAM DQS - DO NOT USE]
     [Pin 12]  8    ── GPIO 8  [Cliff Back D0]   [Pin 12]  36   ── [PSRAM D7  - DO NOT USE]
     [Pin 13]  3    ── [Strapping - DO NOT USE]  [Pin 13]  35   ── [PSRAM D6  - DO NOT USE]
     [Pin 14]  46   ── [Strapping - DO NOT USE]  [Pin 14]  0    ── [BOOT Btn  - DO NOT USE]
     [Pin 15]  9    ── GPIO 9  [Mot BIN2]        [Pin 15]  45   ── [Strapping - DO NOT USE]
     [Pin 16]  10   ── GPIO 10 [Mot BIN1]        [Pin 16]  48   ── GPIO 48 [Motor STBY]
     [Pin 17]  11   ── GPIO 11 [TFT BLK]         [Pin 17]  47   ── GPIO 47 (SPICLK — leave open)
     [Pin 18]  12   ── GPIO 12 [Mot AIN1]        [Pin 18]  21   ── GPIO 21 [Neck Pan Servo]
     [Pin 19]  13   ── GPIO 13 [Mot AIN2]        [Pin 19]  20   ── GPIO 20 (USB D+)
     [Pin 20]  14   ── GPIO 14 [Cliff Front]     [Pin 20]  19   ── GPIO 19 (USB D-)
     [Pin 21]  5V   ── 5V VBUS Input             [Pin 21]  GND  ── Common Ground
     [Pin 22]  GND  ── Common Ground             [Pin 22]  GND  ── Common Ground
                                        ┌───────────┐
                                        │ USB │ USB │
                                        └───────────┘
```

---

## 2. Master Pin Mapping Table (Sorted by GPIO)

| GPIO | Software Macro | Subsystem | Target Component Pin | Board Header Pin | Direction | Signal Type | Power Rail |
| :---: | :--- | :--- | :--- | :--- | :---: | :--- | :---: |
| **GPIO 1** | `PIN_USONIC_TRIG` | Obstacle Sensing | HC-SR04 / HC-SR04P `TRIG` | **Right J3 Pin 4** | Output | 10µs Digital Pulse | 3.3V Logic |
| **GPIO 2** | `PIN_TOUCH_PAD` | Touch Sensor | Top Brass Standoff Screw | **Right J3 Pin 5** | Input | `TOUCH2` Capacitive | 3.3V Logic |
| **GPIO 4** | `PIN_MIC_WS` | Ears (Microphone) | INMP441 / MSM261 `WS` | **Left J1 Pin 4** | Output | I2S0 Word Select | 3.3V Logic |
| **GPIO 5** | `PIN_MIC_SCK` | Ears (Microphone) | INMP441 / MSM261 `SCK` | **Left J1 Pin 5** | Output | I2S0 Bit Clock | 3.3V Logic |
| **GPIO 6** | `PIN_MIC_SD` | Ears (Microphone) | INMP441 / MSM261 `SD` | **Left J1 Pin 6** | Input | I2S0 Serial Data | 3.3V Logic |
| **GPIO 7** | `PIN_AMP_DIN` | Mouth (Audio Amp) | MAX98357A `DIN` | **Left J1 Pin 7** | Output | I2S1 Audio Data | 3.3V Logic |
| **GPIO 8** | `PIN_CLIFF_BACK_L` | Edge Safety | Back TCRT5000 `D0` | **Left J1 Pin 12** (silkscreen `8`) | Input | AnalogRead of D0 (`ADC_2_5db`, desk ~315 / cliff >320) | 3.3V Logic |
| **GPIO 9** | `PIN_MOT_BIN2` | N20 Drive (Right) | DRV8833 `BIN2` | **Left J1 Pin 15** (silkscreen `9`) | Output | PWM / Direction | 3.3V Logic |
| **GPIO 10** | `PIN_MOT_BIN1` | N20 Drive (Right) | DRV8833 `BIN1` | **Left J1 Pin 16** (silkscreen `10`) | Output | PWM / Direction | 3.3V Logic |
| **GPIO 11** | `PIN_TFT_BLK` | Face Display | 1.3" IPS ST7789 Pin 7 (`BLK`) | **Left J1 Pin 17** (silkscreen `11`) | Output | Backlight Enable (HIGH) | 3.3V Logic |
| **GPIO 12** | `PIN_MOT_AIN1` | N20 Drive (Left) | DRV8833 `AIN1` | **Left J1 Pin 18** (silkscreen `12`) | Output | PWM / Direction | 3.3V Logic |
| **GPIO 13** | `PIN_MOT_AIN2` | N20 Drive (Left) | DRV8833 `AIN2` | **Left J1 Pin 19** (silkscreen `13`) | Output | PWM / Direction | 3.3V Logic |
| **GPIO 14** | `PIN_CLIFF_FRONT_R` | Edge Safety | Front TCRT5000 `D0` | **Left J1 Pin 20** (silkscreen `14`) | Input | AnalogRead of D0 (`ADC_2_5db`, desk ~315 / cliff >320) | 3.3V Logic |
| **GPIO 15** | `PIN_AMP_BCLK` | Mouth (Audio Amp) | MAX98357A `BCLK` | **Left J1 Pin 8** | Output | I2S1 Bit Clock | 3.3V Logic |
| **GPIO 16** | `PIN_AMP_LRC` | Mouth (Audio Amp) | MAX98357A `LRC` | **Left J1 Pin 9** | Output | I2S1 Word Select | 3.3V Logic |
| **GPIO 17** | `PIN_TFT_SCK` | Face Display | 1.3" IPS ST7789 Pin 3 (`SCK`) | **Left J1 Pin 10** | Output | SPI SCLK Clock | 3.3V Logic |
| **GPIO 18** | `PIN_TFT_MOSI` | Face Display | 1.3" IPS ST7789 Pin 4 (`SDA`) | **Left J1 Pin 11** | Output | SPI MOSI Data | 3.3V Logic |
| **GPIO 21** | `PIN_SERVO_NECK_PAN` | Head Gimbal | 180° Micro Servo Pan PWM | **Right J3 Pin 18** | Output | 50Hz PWM Pulse | 3.3V Signal / 5V VDD |
| **GPIO 38** | *(unused)* | DevKit RGB LED | Do **not** wire TCRT here | **Right J3 Pin 10** (silkscreen `38`) | — | WS2812 onboard | — |
| **GPIO 39** | `PIN_TFT_DC` | Face Display | 1.3" IPS ST7789 Pin 6 (`DC`) | **Right J3 Pin 9** | Output | SPI Command/Data | 3.3V Logic |
| **GPIO 40** | `PIN_TFT_RST` | Face Display | 1.3" IPS ST7789 Pin 5 (`RES`) | **Right J3 Pin 8** | Output | SPI Reset (Active Low) | 3.3V Logic |
| **GPIO 41** | *(unused)* | JTAG MTDI | Do **not** wire TCRT here | **Right J3 Pin 7** (silkscreen `41`) | — | No ADC; pad fights digital D0 | — |
| **GPIO 42** | `PIN_USONIC_ECHO` | Obstacle Sensing | HC-SR04 / HC-SR04P `ECHO` | **Right J3 Pin 6** | Input | Digital Pulse Width | 3.3V Logic |
| **GPIO 47** | *(unused)* | Flash clock pad | Do **not** wire TCRT here | **Right J3 Pin 17** (silkscreen `47`) | — | `SPICLK_P` fights D0 LED | — |
| **GPIO 48** | `PIN_MOT_STBY` | N20 Drive Enable | DRV8833 `STBY` | **Right J3 Pin 16** | Output | HIGH = motors enabled | 3.3V Logic |

### Sound cluster (locked)

| GPIO | Role |
| :---: | :--- |
| **4** | Mic `WS` |
| **5** | Mic `SCK` |
| **6** | Mic `SD` |
| **7** | Amp `DIN` |
| **15** | Amp `BCLK` |
| **16** | Amp `LRC` |

### N20 + DRV8833 cluster (as-soldered harness)

| GPIO | DRV8833 pad | Motor |
| :---: | :--- | :--- |
| **12** | `AIN1` | Left (AO1 / AO2) |
| **13** | `AIN2` | Left |
| **10** | `BIN1` | Right (BO1 / BO2) |
| **9** | `BIN2` | Right |
| **48** | `STBY` | Enable (add 10k pulldown to GND) |

This DRV8833 breakout has **3× NC** (leave open), **no PWMA/PWMB**, and **no VCC pad**. Power is **VM = battery +**, **GND = star ground**. PWM speed on the AIN/BIN pins. Firmware holds `STBY` LOW at boot/idle (drive-on-demand).

**Displaced peripherals (must rewire if still on old pins):**

| Was | Now | Function |
| :---: | :---: | :--- |
| GPIO 9 | **GPIO 14** | Cliff Front TCRT5000 `D0` |
| GPIO 10 | **GPIO 11** | TFT `BLK` (or hard-wire to `3V3`) |

---

## 3. Two-Tier Physical Structural Breakdown

```text
 ┌────────────────────────────────────────────────────────────────────────┐
 │                      TIER 2: HEAD & TOP SHELL                          │
 │                                                                        │
 │  • ESP32-S3 DevKitC-1 (Core Microcontroller)                           │
 │  • ST7789 1.3" IPS Display (Face) ──── SCK17 MOSI18 DC39 RST40 BLK11 │
 │  • (head VL53L0X removed — GPIO 8 is back cliff D0)                    │
 │  • INMP441 MEMS Microphone (Ears) ──── SD6 / WS4 / SCK5                │
 │  • Top Brass Standoff Screw       ──── GPIO 2 (TOUCH2)                 │
 └────────────────────────────────────┬───────────────────────────────────┘
                                      │
         FLEXIBLE NECK PASS-THROUGH HARNESS (AWG 28/30 Silicone Wire)
         • 5V Boost Rail (Red) → ESP32 5V + Neck servo
         • 3V3 → mic + MAX98357A (as built)
         • Common Ground GND (Black)
         • Motor logic: AIN1/2 (12/13), BIN1/2 (10/9), STBY (48)
         • I2S Audio Out: Amp BCLK (15), LRC (16), DIN (7)
         • Ultrasonic: TRIG (1), ECHO (42)
         • Cliff IR: Front D0 (14), Back D0 (8)
         • Pack SoC: IP5306 boost LED bar (no ADC)
         • Neck Pan PWM: GPIO 21
                                      │
 ┌────────────────────────────────────┴───────────────────────────────────┐
 │                      TIER 1: LOWER DRIVE CHASSIS                       │
 │                                                                        │
 │  • 1S LiPo / 18650 Battery (3.7V - 4.2V)                               │
 │  • IP5306 Type-C 5V boost (K button) → ESP32 5V + neck servo           │
 │  • Mic + MAX98357A on ESP32 3V3 (as built)                            │
 │  • DRV8833 dual H-bridge + 0.1µF + 470µF on VM–GND                    │
 │  • 2x N20 3V gear motors (AO1/AO2, BO1/BO2) — VM from battery +        │
 │  • 1x 180° Positional Micro Servo (Neck Pan Gimbal) on 5V boost        │
 │  • MAX98357A 3W Class-D Amp + 8Ω 2-3W Miniature Speaker                │
 │  • HC-SR04 / HC-SR04P Ultrasonic Sensor (Front Body Bumper)           │
 │  • 2x TCRT5000 IR (Front GPIO 14, Back GPIO 8)                        │
 │  • Pack SoC via IP5306 boost LEDs (+ optional external LED gauge)      │
 └────────────────────────────────────────────────────────────────────────┘
```

---

## 4. Power Distribution

With N20s on raw battery (via DRV8833 `VM`), the **ESP32 + neck servo** on 5V, and the mic + amp on ESP32 3V3 as built, a **single IP5306 Type-C boost** is enough for the 5V rail.

### 4.1 System Power Topology

```text
  [ 1S 3.7V - 4.2V Li-Ion / 18650 Battery ]
           │                         │
        (Red +, short fat wire)  (Black −, star GND)
           │                         │
     ┌─────┴──────────────┬──────────┼──────────────────────────────┐
     │                    │          │                              │
     ▼                    ▼          ▼                              │
┌──────────────┐   ┌────────────┐  DRV8833 VM = battery +           │
│ IP5306       │   │ LED gauge  │   1000µF 16V at driver (or BAT±)  │
│ Type-C Boost │   │ + / −      │   10µF 50V next to it if you can  │
│ BAT+ / BAT−  │   └────────────┘  KEEP a 1000µF here — this is OK  │
│ 5V OUT pads: 10µF 50V only (NOT the 1000µF)                       │
│ 5V+ ─┬─► ESP32 5V pin     (optional 100µF if the 5V wire is long) │
│      └─► Neck servo       470µF 10V AT THE SERVO                  │
│ 3V3  ─┬─► mic VDD + MAX98357A VIN (as built)                      │
│       └─► optional 10µF at the amp (not 470/1000µF on 3V3)        │
│ 5V− ──► Star GND                                                  │
└──────────────┘                                                    │
                                                                    │
  ★ CENTRAL STAR GROUND ────────────────────────────────────────────┘
```

### 4.2 IP5306 Type-C Module Pads

| Module Pad | Connects To | Notes |
| :--- | :--- | :--- |
| **BAT+ / +** | Battery `(+)` | Always live |
| **BAT− / −** | Star GND | Always live |
| **5V +** | ESP32 `5V`, neck servo red | Switched by **K**. Amp is on **3V3**, not 5V. |
| **5V −** | Star GND | Must share ESP32 GND |
| **K** | Momentary button to GND | Short = on; double/long = off (clone-dependent) |

### 4.3 Power Rules (why it still brownouts if you only match the GPIO table)

GPIO mapping is necessary but not sufficient. IP5306 + ESP32-S3 N16R8 + servo + N20s fail unless **rails, caps, and load timing** match the datasheets:

1. **Split rails (Adafruit / TI / Espressif):** N20s drink from **battery VM**. ESP32 + neck servo use **IP5306 5V**; mic + amp use ESP32 **3V3** as built. Share **GND only**. Never put motors on 5V (boost 2.1 A + servo stall + Wi‑Fi TX = cutoff).
2. **1000µF on BAT+ / BAT− (battery side of the booster) — KEEP IT.** That rail is the cell, not the boost output. It helps motors + the booster together. **Only move a 1000µF if it is soldered on the 5V OUT pads.** A dead 1000µF on 5V OUT at K-on can look like a short (IP5306 OCP ~3.5 A / 150 µs) and the module hiccups. 5V OUT wants a **small** cap (your **10µF 50V**). Servo bulk is the **470µF 10V at the servo**, not on the booster.
3. **Parts you have (no 0.1µF needed to run):**

| Your part | Put it here | Do not put it here |
| :--- | :--- | :--- |
| **1000µF 16V** | Battery / `BAT±` **or** DRV8833 `VM`–GND (same + as the cell) | IP5306 **5V OUT** pads |
| **470µF 10V** | Neck servo red–black **at the servo** | VM / battery (10 V is tight for motor spikes) |
| **100µF 50V** | ESP32 **5V** pin to GND | — |
| **10µF 50V** | IP5306 **5V OUT** + to − (replaces a 1000µF there) | — |
| **10µF 400V** | MAX98357A VIN–GND on **3V3** (as built) | Not on 5V; never a 470/1000µF on 3V3 |

   A 0.1µF ceramic is nicer for motor PWM noise later; without it, park a **10µF** close to VM or 5V instead.
4. **IP5306 light-load sleep:** default clones cut 5V after ~32 s if Iload < 45–70 mA. Firmware now keeps TFT + Wi‑Fi as a keep-alive. **GPIO 8 is back cliff D0** — do not wire IP5306 KEY there. Use an always-boost `IP5306_CK` / I2C `reg0x00[1]=1` module if needed. A 68Ω 1W bleed on 5V also works but wastes ~0.4 W.
5. **Never overlap inrush:** firmware freezes the neck while wheels move, staggers dual-wheel starts, coasts before reverse, delays SoftAP, skips pack splash/greeting. Do not add a boot chime + motors + STA join at the same instant.
6. **STBY:** GPIO 48 + **10k to GND**. USB-C on the ESP32 and Type-C on the booster at the same time backfeeds 5V and drops the CDC COM port (ghost COM5/COM7).
7. **Pack cell:** ≥ ~3.6 V under load. A tired 18650 + enamel-wire VM drop sags below IP5306 3.0 V UVLO even if the GPIO table is perfect. Use short fat VM/GND leads, not magnet wire, for battery and motor power.

---

## 5. Direct Wiring by Component

### 5.1 Face Display (1.3" IPS TFT ST7789 240×240 — 7-Pin Module)

Header order on the display: `VCC, GND, SCK, SDA, RES, DC, BLK`.

| Display Pin | Label | ESP32-S3 Target | Header |
| :---: | :---: | :--- | :--- |
| **1** | `VCC` | **`3V3`** | J1 Pin 1/2 |
| **2** | `GND` | **`GND`** | J1 Pin 22 |
| **3** | `SCK` | **`GPIO 17`** | J1 Pin 10 (silkscreen `17`) |
| **4** | `SDA` | **`GPIO 18`** | J1 Pin 11 (silkscreen `18`) |
| **5** | `RES` | **`GPIO 40`** | J3 Pin 8 (silkscreen `40`) |
| **6** | `DC` | **`GPIO 39`** | J3 Pin 9 (silkscreen `39`) |
| **7** | `BLK` | **`GPIO 11`** (or hard-wire `3V3`) | J1 Pin 17 (silkscreen `11`) |

> `BLK` moved off GPIO 10 so that pin can host DRV8833 `BIN1`.

---

### 5.2 N20 Wheels + DRV8833 (MCXK-E) Dual Motor Driver

*Location: Tier 1 chassis — as-soldered logic harness on GPIO 12 / 13 / 10 / 9 + STBY 48.*

| DRV8833 Pad | Connects To | Notes |
| :--- | :--- | :--- |
| **AIN1** | **GPIO 12** | Left forward PWM |
| **AIN2** | **GPIO 13** | Left reverse PWM |
| **BIN1** | **GPIO 10** | Right forward PWM |
| **BIN2** | **GPIO 9** | Right reverse PWM |
| **STBY** | **GPIO 48** (+ 10k to GND) | HIGH only while driving |
| **VM** | Battery **+** | Motor power (not 5V) |
| **GND** (any / both used) | Star GND | All three GND pads are common |
| **AO1 / AO2** | Left N20 red / black | Swap pair if direction wrong |
| **BO1 / BO2** | Right N20 red / black | Swap pair if direction wrong |
| **NC** (×3) | *Leave open* | No connect |
| **0.1µF ceramic** | VM pin → GND | TI local bypass (right on the pad) |
| **470µF 16V** | `+` → VM, `−` → GND | Bulk at the driver (100µF is too small for two N20s) |

#### Truth table (per motor)

| INx1 | INx2 | Result |
| :---: | :---: | :--- |
| PWM | LOW | Forward (duty = speed) |
| LOW | PWM | Reverse (duty = speed) |
| LOW | LOW | Coast / stop |
| HIGH | HIGH | Brake |

---

### 5.3 Neck Pan Servo (180°)

| Wire | Target |
| :--- | :--- |
| Brown / Black (GND) | Star GND |
| Red (VCC) | IP5306 **5V +** with **470–1000µF 10V across servo VCC–GND at the servo** (not on the boost pad) |
| Signal | **GPIO 21** (Right J3 Pin 18) |

---

### 5.4 Head Laser Distance Sensor (removed)

VL53L0X is uninstalled. **GPIO 8** is back TCRT `D0`. **GPIO 41** is left open.

**Obstacle sensing:** body ultrasonic **GPIO 1 / 42** only.

---

### 5.5 Ears — Microphone (INMP441 / MSM261 I2S)

| Module Pin | Target | Notes |
| :--- | :--- | :--- |
| **VDD** | **`3V3`** | Clean logic power |
| **GND** | **`GND`** | Audio ground |
| **SD** | **`GPIO 6`** | Sound cluster (as-soldered) |
| **WS** | **`GPIO 4`** | Sound cluster (as-soldered) |
| **SCK** | **`GPIO 5`** | Sound cluster (as-soldered) |
| **L/R** | **`GND`** | Left channel |

---

### 5.6 Mouth — Audio Amplifier (MAX98357A) & Speaker

| Module Pin | Target | Notes |
| :--- | :--- | :--- |
| **VIN** | ESP32 **`3V3`** (as built, with the mic) | Optional **10µF** at the amp. Do not hang 470/1000µF on 3V3. |
| **GND** | Star GND | Must share ESP32 GND |
| **DIN** | **`GPIO 7`** | Sound cluster |
| **BCLK** | **`GPIO 15`** | Sound cluster |
| **LRC** | **`GPIO 16`** | Sound cluster |
| **GAIN** | **`GND`** | 12 dB |
| **SD_MODE** | **`3V3`** | LEFT channel; never float / never GND |
| **SPK+ / SPK−** | Speaker | BTL — never tie SPK− to GND |

---

### 5.7 Front Chassis Ultrasonic (HC-SR04 / HC-SR04P)

| Sensor Pin | Target | Notes |
| :--- | :--- | :--- |
| **VCC** | **`3V3`** (HC-SR04P) or **5V** (classic HC-SR04) | |
| **GND** | Star GND | |
| **TRIG** | **`GPIO 1`** | |
| **ECHO** | **`GPIO 42`** | Moved off GPIO 5 (mic SCK) |

---

### 5.8 Edge Cliff & Grab Sensors (2× TCRT5000 IR)

Diagonal placement: **right-front** + **left-back**.

| Sensor | Module `D0` | Notes |
| :--- | :--- | :--- |
| **Front** | **`GPIO 14`** | Air → reverse. Left J1 Pin 20 (silkscreen `14`). AnalogRead desk ~315 / cliff >320. |
| **Back** | **`GPIO 8`** | Air → forward. Left J1 Pin 12 (silkscreen `8`). Same D0 analogRead as front. Leave 41 and 47 open. |
| **VCC / GND** | **`3V3` / star GND** | Both modules |

DevKitC-1 v1.1 RGB LED **is GPIO 38** — leave 38 disconnected. Covering the module with a fingertip can still look like the desk (IR reflects off skin); hang the IR pair over the table edge or put a dark gap under it to see ~400 mm.

---

### 5.9 Capacitive Touch Standoff

- Brass standoff → **`GPIO 2`** (`TOUCH2`, Right J3 Pin 5).  
- Moved off GPIO 4 (now mic `WS`).

---

### 5.10 Battery / Fuel Gauge

No ESP32 ADC. Read pack level from the **IP5306 boost LED bar** (and optional external 1S LED gauge across battery `+` / `−`).

---

## 6. Forbidden & Restricted Pins Check

When soldering or connecting wires, **NEVER** wire any peripheral to these pins:

- ❌ **GPIO 0, 3, 45, 46**: ESP32-S3 boot strapping pins. Wiring peripherals here causes boot failures.
- ❌ **GPIO 26 through 32**: Internal high-speed Octal SPI Flash bus.
- ❌ **GPIO 33 through 37**: Internal 8MB Octal PSRAM bus (N16R8).
- ❌ **GPIO 19, 20**: Reserved for native USB CDC / JTAG serial flashing.
- ❌ **DRV8833 NC pads**: leave unconnected.
