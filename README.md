# pen-ai-bot (Cyber-Cube Mini)

> **Autonomous ESP32-S3 Desktop Robot Companion & Embedded Web OS**  
> Full-stack embedded robotics monolith combining a dual-core FreeRTOS C++ firmware with a zero-app glassmorphic Web OS served directly from ESP32-S3 flash memory via LittleFS.

---

## Overview

**pen-ai-bot** is an ultra-compact, low-profile autonomous desktop companion robot built around the **ESP32-S3 (N16R8)** microcontroller (`240MHz Dual-Core Xtensa LX7`, `16MB Quad/Octal Flash`, `8MB Octal PSRAM`). Engineered with a stacked, two-tier structural architecture, it features real-time voice interactions, expressive 60FPS procedural facial animations, dual-sensor obstacle avoidance, cliff drop-off safety, mid-air grab detection, and an embedded responsive web dashboard.

* **Embedded Web OS (No Cloud / No App Required):** Hosts a glassmorphic single-page control panel served directly from internal LittleFS (`http://192.168.4.1` or `http://penbot.local`). Includes live 60FPS Canvas facial mirror, interactive QR onboarding, RC motor control, AI voice tuner, and OTA firmware updater.
* **Dual-Core FreeRTOS Partitioning:** Strict separation between time-critical Wi-Fi / WebSocket server operations (**Core 0**) and real-time 60Hz kinematics, procedural eye rendering, and sensor polling (**Core 1**).
* **Forward Spatial Awareness:**
  * **Body Ultrasonic (HC-SR04):** Mounted in the front chassis; constantly monitors the robot's forward movement path. Head VL53L0X laser is removed.
* **Tabletop Safety & Kinematics:** 2x TCRT5000 IR sensors prevent edge falls (`SCARED` emergency reverse) and detect when the robot is lifted off the desk (`DIZZY` wheel safety shutdown).

---

## Hardware Specifications & Locked Pinout

> [!IMPORTANT]
> Never reassign these GPIO pins or use ESP32-S3 strapping pins (`GPIO 0, 3, 45, 46`) or internal Octal Flash/PSRAM pins (`GPIO 26–32`).

| Subsystem | Hardware Component | GPIO Pin(s) | Power Rail & Electrical Notes |
| :--- | :--- | :--- | :--- |
| **Face Display** | 1.3" IPS TFT (`ST7789` 240×240) | `SCK`: **17**, `MOSI`: **18**, `DC`: **39**, `RST`: **40**, `BLK`: **11** | `3.3V` rail. CS tied to GND on 7-pin modules. |
| **Ears (Mic)** | INMP441 / MSM261 I2S Mic | `SD`: **6**, `WS`: **4**, `SCK`: **5** | Sound cluster with amp. `3.3V`. `L/R` → `GND`. As-soldered. |
| **Mouth (Amp)** | MAX98357A I2S Class-D Amp | `BCLK`: **15**, `LRC`: **16**, `DIN`: **7** | Sound cluster **4/5/6/7/15/16**. **3.3V as built** for VIN. |
| **Touch Sensor** | Top Brass Standoff Screw | `TOUCH2`: **GPIO 2** | Capacitive touch (moved off GPIO 4). |
| **Head Laser (ToF)**| *(removed)* | GPIO **8** open; **41** reused | VL53L0X uninstalled. |
| **Body Ultrasonic** | HC-SR04 / HC-SR04P Ultrasonic | `TRIG`: **1**, `ECHO`: **42** | `3.3V` or `5V`. Front chassis. |
| **Cliff & Grab IR** | 2x TCRT5000 (RF + BL) | Front: **14**, Back: **8** | Both D0 analogRead, desk ~315 / cliff >320. Leave 41 and 47 open. |
| **Battery / SoC** | IP5306 boost LED bar | *(no ADC)* | Pack level from booster LEDs. |
| **Wake Name** | Fixed voice trigger | **Chuwi** | Model brand **penbot**. Aliases: chewy/chewey/cheewee. |
| **Drive Wheels** | 2x N20 3V + DRV8833 | `AIN1/2`: **12/13**, `BIN1/2`: **10/9**, `STBY`: **48** | `VM`←battery +. **0.1µF+470µF** on VM. Neck 1000µF at servo; 10–22µF at boost. |
| **Neck Gimbal** | 1x 180° Micro Servo (Pan Only) | Neck Pan: **21** | **5V boost** rail. |

---

## Procedural Eye States (ST7789 240×240 IPS)

All facial expressions are rendered procedurally at **60FPS** inside a 16-bit `TFT_eSprite` allocated in 8MB Octal PSRAM:

| Emotion | Visual Behavior | Description |
| :--- | :--- | :--- |
| **IDLE (`0`)** | Neon Cyan (`#00f2fe`) | Rounded rectangles with natural blinking every ~2.1s and sine-wave breathing. |
| **HAPPY (`1`)** | Emerald Green (`#34d399`) | Clean curved anime arc eyes (`^ ^`) drawn with smooth glowing strokes (zero black cutouts). |
| **ANGRY (`2`)** | Crimson Red (`#f43f5e`) | Angled brow slants with smooth rounded corners drawn directly with zero residue. |
| **THINK (`3`)** | Warm Gold (`#fbbf24`) | Alternating big and small eyes looking above, switching which eye is raised every ~2.6s, centered in place with natural idle blinking (no eyebrows, no mouth). |
| **SLEEP (`4`)** | Dim Slate (`#64748b`) | Closed horizontal slit eye lines with floating, fading `z Z Z` snoring particles. |
| **SCARED (`5`)** | Electric Cyan (`#00f2fe`) | High-frequency shivering anime `> <` wincing chevrons triggered on tabletop drop-off detection. |
| **DIZZY (`6`)** | Neon Magenta (`#e879f9`) | Counter-rotating dual logarithmic spiral eyes triggered when robot is lifted in mid-air. |
| **Battery HUD**| Upper-Right HUD | Compact `27px` battery frame with percentage (`88%`) centered directly inside the battery. |

---

## Project Structure

```text
pen-ai-bot/
├── AGENTS.md                         # Master architecture & AI agent directives
├── platformio.ini                    # PlatformIO ESP32-S3 N16R8 build config
├── partitions_16MB.csv               # 16MB partition layout (4MB App / 8MB LittleFS / NVS)
├── firmware/
│   ├── include/
│   │   ├── config.h                  # Master hardware pinout macros & safety thresholds
│   │   ├── qrcode.h                  # Embedded QR code matrix engine
│   │   └── state.h                   # Thread-safe structs, queues, and telemetry definitions
│   ├── src/
│   │   └── main.cpp                  # Dual-core FreeRTOS orchestrator
│   └── data/                         # Compiled assets uploaded to ESP32 LittleFS
│       └── index.html                # Embedded Cyber-Dashboard SPA
├── scripts/
│   ├── embed_web.py                  # Automatic LittleFS asset sync hook
│   └── fix_ide_intellisense.py       # Clangd sysroot & IntelliSense sync
└── web-dashboard/
    └── index.html                    # Glassmorphic dashboard & 60FPS canvas simulator
```

---

## Quick Start & Flashing Guide

### Prerequisites
* [PlatformIO Core (CLI)](https://platformio.org/install/cli) or PlatformIO IDE extension in VS Code.
* Python 3.9+

### 1. Build & Compile Firmware
```bash
# Compile the dual-core C++ FreeRTOS firmware
python -m platformio run
```

### 2. Upload Web Dashboard to LittleFS
```bash
# Bundles web-dashboard/index.html into littlefs.bin and flashes to ESP32-S3 flash
python -m platformio run --target uploadfs
```

### 3. Flash Firmware via USB
```bash
# Flashes compiled firmware.bin over USB-CDC
python -m platformio run --target upload
```

---

## Initial Setup & Web OS Pairing

1. **Power On:** Connect the robot to a 5V USB power source (or onboard LiPo battery).
2. **Access Point Mode:** If no Wi-Fi credentials are saved, the robot broadcasts a Wi-Fi hotspot:
   * **SSID:** `PenBot-Setup` (or custom name)
   * **Password:** `12345678`
   * **Setup URL:** `http://192.168.4.1` or `http://penbot.local`
3. **Onboarding QR Screen:** The 1.3" IPS screen displays a pairing QR code. Scan it with a smartphone camera to automatically connect to the Wi-Fi AP.
4. **Dashboard:** Configure home Wi-Fi credentials, adjust AI voice personas/pitch/rate, drive wheels via the virtual joystick, and perform OTA firmware updates wirelessly.

---

## AI Provider Configuration

Provider credentials are stored separately in ESP32 NVS and the dashboard exposes only configured/saved status. The selected provider remains the primary; failed requests can try other saved providers without changing that selection. Voice and text requests share this fallback behavior. Gemini uses its native API, Groq and other compatible providers use their respective configured chat endpoint, and Azure AI Foundry uses its own `/openai/v1/chat/completions` adapter with the `api-key` header and a configurable model/deployment name.

The configured model/deployment is attempted first. When a provider reports a model-unavailable, rate-limit, or quota error, automatic model retry candidates are:

- Gemini: configured model → `gemini-2.5-flash` → `gemini-2.0-flash-lite` → `gemini-flash-latest`
- Groq: configured model → `llama-3.3-70b-versatile` → `llama-3.1-8b-instant`
- OpenAI: configured model → `gpt-4.1-mini` → `gpt-4o-mini` → `gpt-4o`
- DeepSeek: configured model → `deepseek-chat` → `deepseek-reasoner`

Azure deployments and custom endpoints are not guessed; configure the deployment/model that exists on that provider. Other adapters without a provider-specific candidate list use only their configured model. Usage telemetry reports response token counts and only shows a limit percentage when real limit/remaining data is returned. GitHub Models is retired and is not included. GitHub Copilot is available only through the separate LAN-hosted `@microsoft/copilot-sdk` relay documented in `services/copilot-relay/README.md`; it is not a direct Copilot REST API. Azure AI Foundry and Copilot voice requests use the existing public Whisper STT helper, so microphone audio leaves the LAN for transcription.

## License

MIT License. Designed and built with ❤️ for autonomous desktop companion robotics.
