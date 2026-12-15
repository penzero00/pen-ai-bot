#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>

enum EyeEmotion : uint8_t {
    EMOTION_IDLE = 0,
    EMOTION_HAPPY,
    EMOTION_ANGRY,
    EMOTION_THINKING,
    EMOTION_SLEEP,
    EMOTION_SCARED_CLIFF,
    EMOTION_DIZZY_PICKUP
};

enum DriveMode : uint8_t {
    MODE_MANUAL = 0,
    MODE_AUTONOMOUS,
    MODE_EMERGENCY_CLIFF,
    MODE_SUSPENDED_AIR
};

// Exclusive wheel behaviors — never mix these in one frame.
enum WheelMode : uint8_t {
    WHEEL_STOP = 0,         // Both off
    WHEEL_MANUAL,           // Web UI tank/joystick
    WHEEL_EQUAL_REVERSE,    // Scare / cliff / escape / sulk — both reverse together
    WHEEL_EQUAL_FORWARD,    // Purposeful roam — both forward together
    WHEEL_FIDGET,           // Random alternating pattern only
    WHEEL_TOUCH_SPIN,       // Long-press in-place rotate
    WHEEL_DIZZY_KICK        // Airborne struggle
};

// Command packet passed from Core 0 (Web/AI) -> Core 1 (Hardware)
struct RobotCommand {
    int8_t joyX;          // -100 to +100
    int8_t joyY;          // -100 to +100
    uint8_t targetPan;    // NECK_PAN_MIN to NECK_PAN_MAX (65° right … 135° left)
    uint8_t targetTilt;   // Unused (pan only). Kept for dashboard compatibility.
    EyeEmotion emotion;
    DriveMode mode;
    bool triggerMacro;
    bool showPairingQr;   // When true, renders QR pairing screen on ST7789
    bool directDrive;     // true: wheelLeft/wheelRight are tank speeds (−100..100)
    int8_t wheelLeft;
    int8_t wheelRight;
    uint8_t flags;        // CMD_FLAG_EMOTION_ONLY keeps wheels and pan
    uint16_t holdMs;      // Voice-move duration. Dashboard heartbeats cannot cancel it early.
};

// Face-only update from the AI task. Drive packets must not clear it.
#define CMD_FLAG_EMOTION_ONLY 0x01
// Spoken drive. Holds tank speeds for holdMs, then stops.
#define CMD_FLAG_VOICE_MOVE 0x02
// Heard speech. Core 1 holds autonomous wheels still for holdMs.
#define CMD_FLAG_VOICE_LISTEN 0x04
// Short neck wiggle after an emotional AI reply (KST-style react).
#define CMD_FLAG_NECK_REACT 0x08

// Customizable AI Voice Configuration stored in NVS
struct VoiceConfig {
    char voiceName[24];   // "Voice 1" .. "Voice 5"
    float pitch;          // 0.5 to 2.0 — higher is brighter
    float speed;          // 0.7 to 1.5 — higher is faster
    uint8_t volume;       // 0 to 100
    uint8_t preset;       // 1..5 formant color
};

// Cloud brain settings stored in NVS. The key never goes out on telemetry.
struct AiSettings {
    char provider[16];
    char model[48];
    char baseUrl[96];
    char apiKey[160];
    char prompt[300];
    bool listen;
};

// Region label + POSIX TZ string for NTP localtime (NVS).
struct TimeConfig {
    char region[48];     // e.g. "Philippines (Manila)"
    char timezone[56];   // e.g. "PHT-8" (POSIX; UTC+8)
};

// Live telemetry shared from Core 1 (Sensors) -> Core 0 (WebSocket 10Hz Broadcast)
struct RobotTelemetry {
    uint16_t tofDistanceMm;      // unused (head laser removed)
    uint16_t usonicDistanceMm;   // Front Body Ultrasonic Distance (HC-SR04)
    bool cliffLeftTriggered;
    bool cliffRightTriggered;
    uint8_t cliffFrontRaw;       // GPIO 14 digital 0/1 (LOW/HIGH)
    uint8_t cliffBackRaw;        // GPIO 8 digital 0/1 (LOW/HIGH)
    uint16_t cliffFrontMm;       // 0 mm desk … CLIFF_AIR_MM air/cliff
    uint16_t cliffBackMm;
    bool pickedUpAirborne;
    bool touchActive;
    uint8_t currentPan;
    uint8_t currentTilt;
    int8_t wheelLeftSpeed;
    int8_t wheelRightSpeed;
    EyeEmotion currentEmotion;
    DriveMode currentMode;
    uint32_t freePsramBytes;
    uint8_t batteryPercent;  // 0–100 from 1S pack OCV LUT
    uint16_t batteryMv;      // Smoothed pack voltage (mV) for debug / HUD
    bool batteryValid;       // false when sense pin is unwired / out of range
    bool batteryCharging;    // TP4056 charging (never ESP COM)
    bool wifiConnected;
    char wifiIp[16];
    char wifiSsid[32];
    bool isApMode;
    bool showPairingQr;
    bool showClock;          // Digital clock overlay active (5s after time ask)
    bool showSpotify;        // Now-playing overlay after voice "play …"
    char spotifyTitle[48];
    char spotifyArtist[40];
    char botName[32];
};

extern QueueHandle_t cmdQueue;
extern SemaphoreHandle_t telemetryMutex;
extern RobotTelemetry globalTelemetry;
extern VoiceConfig globalVoiceConfig;
extern AiSettings globalAiSettings;
extern TimeConfig globalTimeConfig;
extern char globalBotName[32];
extern volatile uint32_t clockShowUntilMs;
extern volatile uint32_t spotifyShowUntilMs;
