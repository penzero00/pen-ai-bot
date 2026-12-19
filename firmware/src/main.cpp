#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp32-hal-periman.h"
#include <math.h>

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <LittleFS.h>
#include <DNSServer.h>
#include <Preferences.h>
#include <Update.h>
#include <time.h>
#include <ArduinoJson.h>
#include <ESP32Servo.h>
#include <ESPAsyncWebServer.h>

#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#include <SPI.h>
#include <ESP_I2S.h>

#include "config.h"
#include "qrcode.h"
#include "state.h"
#include "ai_voice.h"
#include "human_voice.h"
#include "hello_pcm.h"

#include "driver/usb_serial_jtag.h"
#include "driver/gpio.h"
#include "soc/io_mux_reg.h"
#include "soc/usb_serial_jtag_reg.h"
#include "esp_rom_gpio.h"
#include "soc/gpio_sig_map.h"
#include "esp_wifi.h"
#include "esp_system.h"
#include "soc/rtc_cntl_reg.h"
#include "soc/timer_group_struct.h"
#include "soc/timer_group_reg.h"
#include "hal/brownout_ll.h"
#include "esp_private/startup_internal.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// Kill software brownout reset as early as possible. Stock sdkconfig uses DET_LVL 7
// (very sensitive); pack/USB sag during PSRAM/TFT bring-up reboots before setup().
static void disableBrownoutDetector(void) {
  brownout_ll_intr_clear();
  brownout_ll_intr_enable(false);
  brownout_ll_reset_config(false, 0, BROWNOUT_RESET_LEVEL_SYSTEM);
  brownout_ll_ana_reset_enable(false);
  brownout_ll_bod_enable(false);
  WRITE_PERI_REG(RTC_CNTL_BROWN_OUT_REG, 0);
}

// ============================================================================
// POWER RAIL CLASSIFICATION (battery-first)
// ============================================================================
// `usb_serial_jtag_is_connected()` is NOT a reliable "USB power available"
// signal on this N16R8 devkit: the USB-Serial-JTAG peripheral reports connected
// when it is merely enabled, with no host and no USB power at all. Every power
// guard in this file keyed off it, so a false positive silently turned the
// whole robot into "USB mode" on a 1S cell + IP5306 rail:
//   - TFT_BLK_DUTY_WELCOME (150) bright splash instead of 18
//   - CPU 160 MHz instead of 80, backlight clamp disabled (duty up to 36+)
//   - boot jingle started concurrently with the PSRAM->SPI splash
//   - Core 0 Wi-Fi started with no BOOT_PACK_CORE0_DELAY_MS staging
// That is the documented brownout/OCP loop. This robot is a battery device, so
// the rail is classified as pack unless a developer deliberately opts in.
#ifndef PENBOT_USB_POWER_ASSUME
#define PENBOT_USB_POWER_ASSUME 0
#endif
static inline bool penbotUsbRail(void) {
#if PENBOT_USB_POWER_ASSUME
  return usb_serial_jtag_is_connected();
#else
  return false; // battery-only power-first: never trust the USB flag
#endif
}

// DRV8833 IN/IN high-floor LEDC drive (1.3.89).
// History:
//  - Sign-only digitalWrite (always FULL ON) → wheels worked, pack surge reboot.
//  - Low-duty LEDC (1.3.87) → pack OK, N20s below breakaway (dead).
//  - 60Hz Bresenham frame-chop (1.3.88) → capped average, but jerky + high peaks.
// Fix: continuous ~1 kHz LEDC with breakaway floor + pack ceiling, plus hard
// exclusivity vs amp/mic/servo so rails never stack on IP5306.
static bool gMotorPinsReady = false;

static void motorCoastPair(uint8_t pinIn1, uint8_t pinIn2) {
  if (!gMotorPinsReady) {
    pinMode(pinIn1, OUTPUT);
    pinMode(pinIn2, OUTPUT);
    digitalWrite(pinIn1, LOW);
    digitalWrite(pinIn2, LOW);
    return;
  }
  ledcWrite(pinIn1, 0);
  ledcWrite(pinIn2, 0);
}

// Fixed LEDC channels: ch0/timer0 = TFT BLK (5 kHz), ch2-5/timers 1-2 = N20
// (1 kHz), timer 3 = ESP32Servo neck (50 Hz). Auto-picked channels put AIN1 on
// BLK's timer and re-attaching on every drive edge reshuffled them.
static const uint8_t kMotorPins[4] = {PIN_MOT_AIN1, PIN_MOT_AIN2, PIN_MOT_BIN1,
                                      PIN_MOT_BIN2};
static const uint8_t kMotorCh[4] = {MOT_LEDC_CH_AIN1, MOT_LEDC_CH_AIN2,
                                    MOT_LEDC_CH_BIN1, MOT_LEDC_CH_BIN2};

static bool motorPinAttach(uint8_t i) {
  const bool ok = ledcAttachChannel(kMotorPins[i], MOT_PWM_HZ, MOT_PWM_BITS,
                                    kMotorCh[i]);
  ledcWrite(kMotorPins[i], 0);
  if (!ok) {
    Serial.printf("[Motor] LEDC attach FAILED GPIO%u ch%u\n",
                  (unsigned)kMotorPins[i], (unsigned)kMotorCh[i]);
  }
  return ok;
}

static void motorPwmAttach(void) {
  bool ok = true;
  for (uint8_t i = 0; i < 4; i++) ok = motorPinAttach(i) && ok;
  gMotorPinsReady = true;
  if (ok) Serial.println("[Motor] LEDC ch2-5 @1kHz attached");
}

// Re-attach only pins that actually lost their LEDC bus (never reshuffle).
static void motorPwmReclaim(void) {
  if (!gMotorPinsReady) {
    motorPwmAttach();
    return;
  }
  for (uint8_t i = 0; i < 4; i++) {
    if (perimanGetPinBusType(kMotorPins[i]) != ESP32_BUS_TYPE_LEDC) {
      Serial.printf("[Motor] GPIO%u lost LEDC -> reattach\n",
                    (unsigned)kMotorPins[i]);
      motorPinAttach(i);
    }
  }
}

// signedDuty magnitude 0..MOT_PWM_MAX → continuous LEDC duty. + = INx1, - = INx2.
// allowSoft: cliff/wall escape may stay below breakaway (intentional soft pulse).
// Normal drive always lifts to WHEEL_BREAKAWAY_PCT so N20s actually move (1.3.93).
static void writeMotorPair(uint8_t pinIn1, uint8_t pinIn2, int signedDuty,
                           bool allowSoft = false) {
  if (!gMotorPinsReady) {
    motorPwmAttach();
  }
  if (signedDuty == 0) {
    motorCoastPair(pinIn1, pinIn2);
    return;
  }

  int mag = abs(signedDuty);
  if (mag > MOT_PWM_MAX) mag = MOT_PWM_MAX;
  int pct = (mag * 100 + (MOT_PWM_MAX / 2)) / MOT_PWM_MAX;
  if (pct < 1) pct = 1;

  const bool pack = !penbotUsbRail();
  if (pack) {
    if (pct > (int)WHEEL_POWER_PCT_BAT) pct = (int)WHEEL_POWER_PCT_BAT;
    if (!allowSoft && pct < (int)WHEEL_BREAKAWAY_PCT)
      pct = (int)WHEEL_BREAKAWAY_PCT;
  } else if (pct > (int)WHEEL_POWER_PCT_USB) {
    pct = (int)WHEEL_POWER_PCT_USB;
  }
  mag = (pct * MOT_PWM_MAX) / 100;
  if (mag < 1) mag = 1;
  if (mag > MOT_PWM_MAX) mag = MOT_PWM_MAX;

  const uint8_t drivePin = (signedDuty > 0) ? pinIn1 : pinIn2;
  const uint8_t idlePin = (signedDuty > 0) ? pinIn2 : pinIn1;
  ledcWrite(idlePin, 0);
  ledcWrite(drivePin, (uint32_t)mag);
}

// Hold DRV8833 off ASAP — floating AIN/BIN + STBY floating HIGH spins a wheel at boot.
static void holdMotorsOff(void) {
  pinMode(PIN_MOT_STBY, OUTPUT);
  digitalWrite(PIN_MOT_STBY, LOW);
  if (gMotorPinsReady) {
    motorCoastPair(PIN_MOT_AIN1, PIN_MOT_AIN2);
    motorCoastPair(PIN_MOT_BIN1, PIN_MOT_BIN2);
  } else {
    pinMode(PIN_MOT_AIN1, OUTPUT);
    pinMode(PIN_MOT_AIN2, OUTPUT);
    pinMode(PIN_MOT_BIN1, OUTPUT);
    pinMode(PIN_MOT_BIN2, OUTPUT);
    digitalWrite(PIN_MOT_AIN1, LOW);
    digitalWrite(PIN_MOT_AIN2, LOW);
    digitalWrite(PIN_MOT_BIN1, LOW);
    digitalWrite(PIN_MOT_BIN2, LOW);
  }
}

static void penbotParkBootPinsEarly(void) {
  disableBrownoutDetector();
  const gpio_num_t lowPins[] = {
      (gpio_num_t)PIN_TFT_BLK,
      (gpio_num_t)PIN_TFT_RST,
      (gpio_num_t)PIN_MOT_STBY,
      (gpio_num_t)PIN_MOT_AIN1,
      (gpio_num_t)PIN_MOT_AIN2,
      (gpio_num_t)PIN_MOT_BIN1,
      (gpio_num_t)PIN_MOT_BIN2,
      (gpio_num_t)PIN_AMP_BCLK,
      (gpio_num_t)PIN_AMP_LRC,
      (gpio_num_t)PIN_AMP_DIN,
      (gpio_num_t)PIN_SERVO_NECK_PAN,
      (gpio_num_t)PIN_USONIC_TRIG,
  };
  for (gpio_num_t pin : lowPins) {
    gpio_set_level(pin, 0);
    gpio_pullup_dis(pin);
    gpio_pulldown_en(pin);
    gpio_set_direction(pin, GPIO_MODE_OUTPUT);
    gpio_set_level(pin, 0);
  }
}

ESP_SYSTEM_INIT_FN(penbot_pre_psram_guard, CORE, BIT(0), 98) {
  penbotParkBootPinsEarly();
  return ESP_OK;
}

ESP_SYSTEM_INIT_FN(penbot_post_bod_guard, CORE, BIT(0), 105) {
  disableBrownoutDetector();
  return ESP_OK;
}

// Runs from Arduino initArduino() before setup().
void initVariant(void) {
  disableBrownoutDetector();
  setCpuFrequencyMhz((uint32_t)(penbotUsbRail() ? CPU_MHZ_USB : BOOT_PACK_CPU_MHZ));
  holdMotorsOff();
  // The ST7789 BLK input floats HIGH at reset, so the panel sits at FULL
  // backlight through the ROM boot and (on a bad filesystem) the whole LittleFS
  // mount/format. Drive it off before anything else can run.
  pinMode(PIN_TFT_BLK, OUTPUT);
  digitalWrite(PIN_TFT_BLK, LOW);
  // Park MAX98357A I2S pins, neck servo PWM pin, and ultrasonic trigger LOW
  // immediately so floating inputs cannot cause boot static or 5V servo twitch.
  pinMode(PIN_AMP_BCLK, OUTPUT);
  digitalWrite(PIN_AMP_BCLK, LOW);
  pinMode(PIN_AMP_LRC, OUTPUT);
  digitalWrite(PIN_AMP_LRC, LOW);
  pinMode(PIN_AMP_DIN, OUTPUT);
  digitalWrite(PIN_AMP_DIN, LOW);
  pinMode(PIN_SERVO_NECK_PAN, OUTPUT);
  digitalWrite(PIN_SERVO_NECK_PAN, LOW);
  pinMode(PIN_USONIC_TRIG, OUTPUT);
  digitalWrite(PIN_USONIC_TRIG, LOW);
}

extern "C" void __attribute__((constructor(101))) penbot_early_bod_off(void) {
  disableBrownoutDetector();
}

static const char *resetReasonName(void) {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "POWERON";
    case ESP_RST_EXT: return "EXT";
    case ESP_RST_SW: return "SW";
    case ESP_RST_PANIC: return "PANIC";
    case ESP_RST_INT_WDT: return "INT_WDT";
    case ESP_RST_TASK_WDT: return "TASK_WDT";
    case ESP_RST_WDT: return "WDT";
    case ESP_RST_DEEPSLEEP: return "DEEPSLEEP";
    case ESP_RST_BROWNOUT: return "BROWNOUT";
    case ESP_RST_SDIO: return "SDIO";
    default: return "OTHER";
  }
}

// Reboot breadcrumb: what owned the rail on the last frame before a reset.
// Lives in RTC no-init RAM, so it survives a chip reset but not a full power
// loss. "no record" after a reboot therefore means the pack itself cut out.
struct PenbotCrumb {
  uint32_t magic;
  uint32_t upMs;
  uint8_t flags;    // b0 wheels b1 neck b2 voice/amp b3 cue b4 mic/ear b5 usb
  uint8_t emotion;
  uint8_t pad[2];
};
#define PENBOT_CRUMB_MAGIC 0x50454E42u
RTC_NOINIT_ATTR static PenbotCrumb gCrumb;
static char gLastResetState[96] = "unknown";

static void penbotCrumbLoadAtBoot(void) {
  if (gCrumb.magic == PENBOT_CRUMB_MAGIC) {
    const uint8_t f = gCrumb.flags;
    snprintf(gLastResetState, sizeof(gLastResetState),
             "up %lus%s%s%s%s%s%s emotion=%u",
             (unsigned long)(gCrumb.upMs / 1000u), (f & 0x01) ? " wheels" : "",
             (f & 0x02) ? " neck" : "", (f & 0x04) ? " voice" : "",
             (f & 0x08) ? " cue" : "", (f & 0x10) ? " mic" : "",
             (f & 0x20) ? " usb" : " battery", (unsigned)gCrumb.emotion);
  } else {
    strlcpy(gLastResetState, "no record (full power loss or first boot)",
            sizeof(gLastResetState));
  }
  gCrumb.magic = PENBOT_CRUMB_MAGIC;
  gCrumb.upMs = 0;
  gCrumb.flags = 0;
  gCrumb.emotion = 0;
}

#ifndef TFT_BLACK
#define TFT_BLACK 0x0000
#endif
#ifndef TFT_WHITE
#define TFT_WHITE 0xFFFF
#endif

#define MC_DATUM 1
#define TC_DATUM 2

class NativeST7789Display : public Adafruit_GFX {
public:
  uint16_t* buffer = nullptr;
  uint8_t textDatum = 0;
  SPIClass* customSpi = nullptr;
  Adafruit_ST7789* driver = nullptr;

  NativeST7789Display() : Adafruit_GFX(240, 240) {}

  void init() {
    // Keep BLK completely OFF (0) across hardware RST and initial GRAM clear so
    // the ST7789 uninitialized white reset state never flashes on boot.
    const bool pack = !penbotUsbRail();
    pinMode(PIN_TFT_BLK, OUTPUT);
    digitalWrite(PIN_TFT_BLK, LOW);

    pinMode(PIN_TFT_RST, OUTPUT);
    digitalWrite(PIN_TFT_RST, HIGH);
    delay(pack ? 30 : 10);
    digitalWrite(PIN_TFT_RST, LOW);
    delay(pack ? 40 : 20);
    digitalWrite(PIN_TFT_RST, HIGH);
    delay(pack ? 200 : 120);

    customSpi = new SPIClass(FSPI);
    customSpi->begin(PIN_TFT_SCK, -1, PIN_TFT_MOSI, -1);
    // RST already pulsed above; pass -1 so Adafruit_ST7789 does not double-pulse the panel booster.
    driver = new Adafruit_ST7789(customSpi, -1, PIN_TFT_DC, -1);
    driver->init(240, 240, SPI_MODE3);
    driver->enableDisplay(false);
    if (pack) delay(150);
    driver->setSPISpeed(pack ? BOOT_PACK_TFT_SPI_HZ : TFT_SPI_HZ_USB);
    driver->setRotation(TFT_ROTATION);
    driver->fillScreen(ST77XX_BLACK);
    if (pack) delay(100);
    driver->enableDisplay(true);
    if (pack) delay(80);

    if (psramFound()) {
      buffer = (uint16_t*)ps_malloc(240 * 240 * sizeof(uint16_t));
    }
    if (!buffer) {
      buffer = (uint16_t*)malloc(240 * 240 * sizeof(uint16_t));
    }
    if (buffer) {
      memset(buffer, 0, 240 * 240 * sizeof(uint16_t));
    }
    // Keep BLK at 0 on pack until Core 1 has pushed the first clean eye frame;
    // USB lights only after GRAM is cleared black.
    ledcAttach(PIN_TFT_BLK, TFT_BLK_PWM_HZ, 8);
    ledcWrite(PIN_TFT_BLK, pack ? 0 : TFT_BLK_DUTY_USB);
  }

  // Cut ST7789 charge pumps (VGH/VGL/AVDD) during pack Wi-Fi RF cal so the
  // panel does not fight SoftAP/STA on 3V3. GRAM is preserved across sleep.
  void setPanelSleep(bool sleep) {
    if (!driver) return;
    driver->enableDisplay(!sleep);
    driver->enableSleep(sleep);
  }

  void drawPixel(int16_t x, int16_t y, uint16_t color) override {
    if (x < 0 || x >= 240 || y < 0 || y >= 240 || !buffer) return;
    buffer[y * 240 + x] = color;
  }

  void fillSprite(uint16_t color) {
    if (!buffer) return;
    for (int i = 0; i < 240 * 240; i++) buffer[i] = color;
  }

  void fillScreen(uint16_t color) override {
    fillSprite(color);
  }

  void setTextDatum(uint8_t d) {
    textDatum = d;
  }

  void drawString(const char* str, int16_t x, int16_t y, uint8_t size = 1) {
    int16_t x1, y1;
    uint16_t w, h;
    setTextSize(size);
    getTextBounds(str, 0, 0, &x1, &y1, &w, &h);
    int16_t px = x;
    int16_t py = y;
    if (textDatum == MC_DATUM) {
      px = x - w / 2;
      py = y - h / 2;
    } else if (textDatum == TC_DATUM) {
      px = x - w / 2;
      py = y;
    }
    setCursor(px, py);
    print(str);
  }

  void drawWideLine(int16_t x0, int16_t y0, int16_t x1, int16_t y1, float w, uint16_t color) {
    int thickness = (int)w;
    if (thickness < 1) thickness = 1;
    int half = thickness / 2;
    for (int i = -half; i <= half; i++) {
      drawLine(x0 + i, y0, x1 + i, y1, color);
      drawLine(x0, y0 + i, x1, y1 + i, color);
    }
  }

  // Thick stroke along a canvas-style arc (0° = +x, clockwise because y grows down).
  void strokeArc(int16_t cx, int16_t cy, int16_t radius, float a0deg, float a1deg, float thick, uint16_t color) {
    const float deg = 0.0174532925f;
    float a0 = a0deg * deg;
    float a1 = a1deg * deg;
    const float step = 7.0f * deg;
    int16_t px = cx + (int16_t)(cosf(a0) * radius);
    int16_t py = cy + (int16_t)(sinf(a0) * radius);
    for (float a = a0 + step; a <= a1 + 0.0001f; a += step) {
      float aa = (a > a1) ? a1 : a;
      int16_t x = cx + (int16_t)(cosf(aa) * radius);
      int16_t y = cy + (int16_t)(sinf(aa) * radius);
      drawWideLine(px, py, x, y, thick, color);
      px = x;
      py = y;
      if (aa >= a1) break;
    }
  }

  void fillConvex(const int16_t* xs, const int16_t* ys, int n, uint16_t color) {
    if (n < 3) return;
    int32_t cx = 0, cy = 0;
    for (int i = 0; i < n; i++) {
      cx += xs[i];
      cy += ys[i];
    }
    cx /= n;
    cy /= n;
    for (int i = 0; i < n; i++) {
      int j = (i + 1) % n;
      fillTriangle((int16_t)cx, (int16_t)cy, xs[i], ys[i], xs[j], ys[j], color);
    }
  }

  void drawArc(int16_t cx, int16_t cy, int16_t r0, int16_t r1, float a0, float a1, uint16_t color) {
    float rad0 = a0 * 0.0174532925f;
    float rad1 = a1 * 0.0174532925f;
    int maxR = max(r0, r1);
    float step = (maxR > 0) ? (1.0f / (float)maxR) : 0.05f;
    for (float a = rad0; a <= rad1; a += step) {
      float ca = cos(a);
      float sa = sin(a);
      for (int16_t r = min(r0, r1); r <= max(r0, r1); r++) {
        drawPixel(cx + (int16_t)(ca * r), cy + (int16_t)(sa * r), color);
      }
    }
  }

  void pushSprite(int32_t = 0, int32_t = 0) {
    if (!driver || !buffer) return;
    // Keep SPI clock in a safe band — brownouts mid-transfer leave a black
    // panel while BLK PWM stays lit (looks like "display died, backlight on").
    static uint32_t lastSpiGuardMs = 0;
    const uint32_t nowSpi = millis();
    if (lastSpiGuardMs == 0 || (nowSpi - lastSpiGuardMs) > 2000u) {
      lastSpiGuardMs = nowSpi;
      const bool pack = !penbotUsbRail();
      driver->setSPISpeed(pack ? BOOT_PACK_TFT_SPI_HZ : TFT_SPI_HZ_USB);
    }
#if (TFT_FACE_ROTATE_DEG != 0)
    // Software face tilt (main firmware only). LUT maps each dest pixel → src.
    static uint16_t *rotBuf = nullptr;
    static uint16_t *srcMap = nullptr;  // 240*240 packed src index (or 0xFFFF = black)
    if (!rotBuf || !srcMap) {
      if (psramFound()) {
        if (!rotBuf) rotBuf = (uint16_t *)ps_malloc(240 * 240 * sizeof(uint16_t));
        if (!srcMap) srcMap = (uint16_t *)ps_malloc(240 * 240 * sizeof(uint16_t));
      }
      if (!rotBuf) rotBuf = (uint16_t *)malloc(240 * 240 * sizeof(uint16_t));
      if (!srcMap) srcMap = (uint16_t *)malloc(240 * 240 * sizeof(uint16_t));
      if (!rotBuf || !srcMap) {
        driver->drawRGBBitmap(0, 0, buffer, 240, 240);
        return;
      }
      const float ang = (float)TFT_FACE_ROTATE_DEG * 0.01745329252f;
      const float ca = cosf(ang);
      const float sa = sinf(ang);
      const float scale =
          (TFT_FACE_ROTATE_SCALE > 0.05f) ? (float)TFT_FACE_ROTATE_SCALE : 1.0f;
      const float invScale = 1.0f / scale;
      const float cx = 119.5f;
      const float cy = 119.5f;
      for (int y = 0; y < 240; y++) {
        for (int x = 0; x < 240; x++) {
          const float dx = ((float)x - cx) * invScale;
          const float dy = ((float)y - cy) * invScale;
          const int ix = (int)lroundf(cx + dx * ca + dy * sa);
          const int iy = (int)lroundf(cy - dx * sa + dy * ca);
          srcMap[y * 240 + x] =
              (ix >= 0 && ix < 240 && iy >= 0 && iy < 240)
                  ? (uint16_t)(iy * 240 + ix)
                  : (uint16_t)0xFFFF;
        }
      }
    }
    for (int i = 0; i < 240 * 240; i++) {
      const uint16_t m = srcMap[i];
      rotBuf[i] = (m == 0xFFFF) ? (uint16_t)0 : buffer[m];
    }
    driver->drawRGBBitmap(0, 0, rotBuf, 240, 240);
#else
    driver->drawRGBBitmap(0, 0, buffer, 240, 240);
#endif
  }
};

// Global RTOS synchronization primitives & customizable bot profile
QueueHandle_t cmdQueue;
QueueHandle_t wifiConnectQueue;
SemaphoreHandle_t telemetryMutex;
SemaphoreHandle_t displayReadySemaphore;

struct WifiConnectRequest {
  char ssid[33];
  char pass[65];
  bool forget;
  bool reuseSavedPass;
};

enum class WifiScanPhase : uint8_t { Idle, Queued, Running, Complete, Failed };

struct WifiScanStatus {
  WifiScanPhase phase;
  int error;
};

static portMUX_TYPE gWifiScanMux = portMUX_INITIALIZER_UNLOCKED;
static WifiScanPhase gWifiScanPhase = WifiScanPhase::Idle;
static int gWifiScanError = 0;

// Mic I2S0 + amp I2S1. Same begin() arguments as the validated hardware test.
static I2SClass micI2s(I2S_NUM_0);
static I2SClass ampI2s(I2S_NUM_1);
static bool ampReady = false;
static bool micReady = false;
// One speaker, several callers (AI task cues, loop/serial cloud voice). Keep
// I2S writes serialized so two tasks can never interleave samples (static) or
// stack two amp envelopes on the 3V3 rail.
static SemaphoreHandle_t ampMutex = nullptr;

static bool ampMutexTake(TickType_t wait) {
  if (!ampMutex) ampMutex = xSemaphoreCreateMutex();
  if (!ampMutex) return false;
  return xSemaphoreTake(ampMutex, wait) == pdTRUE;
}

static void ampMutexGive() {
  if (ampMutex) xSemaphoreGive(ampMutex);
}

static bool ampStart() {
  if (ampReady) return true;

  ampI2s.setPins(PIN_AMP_BCLK, PIN_AMP_LRC, PIN_AMP_DIN);
  if (!ampI2s.begin(I2S_MODE_STD, AMP_SAMPLE_RATE_HZ, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO)) {
    Serial.printf("[Amp] ESP_I2S begin failed, err=%d\n", ampI2s.lastError());
    return false;
  }

  ampReady = true;
  return true;
}

// Mic wiring is FIXED (user-confirmed 2026-12-18): SD=GPIO6, SCK=GPIO5,
// WS=GPIO4, L/R→GND, GND→GND. Never probe or retry other pins.
static volatile bool gMicSignalSeen = false;      // any non-constant data since boot
static volatile uint32_t gMicLastLiveMs = 0;    // last non-zero/non-constant mic frame
static volatile int32_t gMicRawWord = 0;        // last raw 32-bit left word
static volatile int32_t gMicRawWordR = 0;       // last raw 32-bit right word

static bool penbotMicSignalLive() {
  const uint32_t last = gMicLastLiveMs;
  return last != 0 && (uint32_t)(millis() - last) <= 3000u;
}

static bool micStart() {
  if (micReady) return true;
  micI2s.setPins(PIN_MIC_SCK, PIN_MIC_WS, -1, PIN_MIC_SD);
  if (!micI2s.begin(I2S_MODE_STD, MIC_SAMPLE_RATE_HZ, I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO)) {
    Serial.printf("[Mic] ESP_I2S begin failed, err=%d\n", micI2s.lastError());
    return false;
  }
  gpio_pullup_dis((gpio_num_t)PIN_MIC_SD);
  gpio_pulldown_en((gpio_num_t)PIN_MIC_SD);
  micReady = true;
  Serial.println("[Mic] INMP441 ready (I2S0, 16 kHz, 32-bit stereo, left slot).");
  return true;
}

static void ampPlayTone(int freqHz, int durationMs, int16_t amplitude) {
  if (!ampReady) return;

  const uint32_t sampleRate = AMP_SAMPLE_RATE_HZ;
  const int framesPerBuf = 256;
  int16_t buffer[512];
  float phase = 0.0f;
  const float step = 2.0f * (float)M_PI * (float)freqHz / (float)sampleRate;
  int16_t peak = amplitude;
  if (peak > AMP_CLEAN_PEAK) peak = AMP_CLEAN_PEAK;
  if (peak < 0) peak = 0;
  unsigned long startT = millis();

  while ((int)(millis() - startT) < durationMs) {
    for (int i = 0; i < framesPerBuf; i++) {
      int16_t sample = (int16_t)(sinf(phase) * (float)peak);
      buffer[i * 2] = sample;      // LEFT  (SD@3V3)
      buffer[i * 2 + 1] = sample;  // RIGHT (floating-SD / mono-mix modules)
      phase += step;
      if (phase >= 2.0f * (float)M_PI) phase -= 2.0f * (float)M_PI;
    }
    ampI2s.write(buffer, sizeof(buffer));
  }
}

void penbotPlayPcm(const int16_t* pcm, size_t count, int srcHz, int gainNum, int gainDen) {
  if (!ampStart() || !pcm || count < 2) return;
  // Voice waits for the speaker: a short cue may finish first, never mix.
  if (!ampMutexTake(portMAX_DELAY)) return;
  if (srcHz < 4000) srcHz = AMP_SAMPLE_RATE_HZ;
  if (gainDen < 1) gainDen = 1;
  const uint32_t playMs = (uint32_t)((count * 1000u) / (uint32_t)srcHz) + 120u;
  penbotMarkEarBusy(playMs);
  int peakSrc = 1;
  for (size_t i = 0; i < count; i++) {
    int a = abs((int)pcm[i]);
    if (a > peakSrc) peakSrc = a;
  }
  const bool pack = !penbotUsbRail();
  const int peakLim = pack ? AMP_CLEAN_PEAK_BAT : AMP_CLEAN_PEAK;
  int gNum = gainNum;
  int gDen = gainDen;
  // Keep phrases audible; still peak-cap so pack 3V3 / USB do not clip-fuzz.
  if (peakSrc > 0 && gNum > 0) {
    const int wantPeak = (peakLim * 8) / 10;
    if ((peakSrc * gNum) / gDen > wantPeak) {
      gNum = (wantPeak * gDen) / peakSrc;
      if (gNum < 1) gNum = 1;
    }
  }
  const float step = (float)srcHz / (float)AMP_SAMPLE_RATE_HZ;
  float idx = 0.0f;
  const int last = (int)count - 2;
  int16_t block[512];
  int filled = 0;
  unsigned outN = 0;
  const unsigned fadeN = pack ? 240u : 160u;  // ~15 ms pack / ~10 ms USB
  while ((int)idx < last) {
    const int i = (int)idx;
    const float f = idx - (float)i;
    int s = (int)lroundf((1.0f - f) * (float)pcm[i] + f * (float)pcm[i + 1]);
    s = (s * gNum) / gDen;
    if (outN < fadeN) s = (s * (int)outN) / (int)fadeN;
    if (s > peakLim) s = peakLim;
    if (s < -peakLim) s = -peakLim;
    block[filled++] = (int16_t)s;
    outN++;
    if (filled >= 512) {
      penbotAmpPlay(block, (size_t)filled);
      filled = 0;
    }
    idx += step;
  }
  if (filled > 0) penbotAmpPlay(block, (size_t)filled);
  memset(block, 0, 256 * sizeof(int16_t));
  penbotAmpPlay(block, 256); // zero I2S DMA tail so MAX98357A holds 0 DC on 3V3
  ampMutexGive();
}

void penbotPlayClearVoiceTest() {
  if (!ampStart()) {
    Serial.println("[Voice] Amp not ready for voice test.");
    return;
  }
  Serial.println("[Voice] Local female voice test (no API, no wake name).");
  penbotBeginAudio();
  // Same AriaNeural "Hello" clip as the sound-diag voice test.
  penbotPlayPcm(HELLO_PCM, HELLO_SAMPLE_COUNT, HELLO_SAMPLE_RATE, 12, 10);
  penbotEndAudio();
}

static void playHumanVoiceGreeting() {
  if (!ampStart()) return;
  penbotPlayPcm(humanVoicePcm, HUMAN_VOICE_SAMPLE_COUNT, HUMAN_VOICE_SAMPLE_RATE,
                10, 10);
}

static void ampBootBeep() {
  if (!ampStart()) {
    Serial.println("[Amp] Boot chime skipped — I2S init failed.");
    return;
  }
  // Melodic chime only — no spoken AI greeting (speech is user-triggered only).
  ampPlayTone(523, 110, 4200); // C5
  delay(20);
  ampPlayTone(659, 110, 4500); // E5
  delay(20);
  ampPlayTone(784, 110, 4800); // G5
  delay(20);
  ampPlayTone(1046, 220, 5200); // C6
  Serial.println("[Amp] Boot chime played.");
}

// ============================================================================
// MIC PATH — same filters as the validated repeater test (16 kHz, left slot)
// 280 Hz HPF, 60/120 Hz notches, 4 kHz LPF, noise-floor VAD, soft ceiling.
// ============================================================================
static constexpr float hp_b0 = 0.92519066f, hp_b1 = -1.85038132f, hp_b2 = 0.92519066f;
static constexpr float hp_a1 = -1.84477713f, hp_a2 = 0.85598551f;
static float hpd1 = 0.0f, hpd2 = 0.0f;
static constexpr float lp_b0 = 0.29289322f, lp_b1 = 0.58578644f, lp_b2 = 0.29289322f;
static constexpr float lp_a1 = 0.0f, lp_a2 = 0.17157288f;
static float lpd1 = 0.0f, lpd2 = 0.0f;
static constexpr float nb0 = 0.99608873f, nb1 = -1.99162449f, nb2 = 0.99608873f;
static constexpr float na1 = -1.99162449f, na2 = 0.99217746f;
static float nd1 = 0.0f, nd2 = 0.0f;
static constexpr float n120_b0 = 0.99221008f, n120_b1 = -1.98221721f, n120_b2 = 0.99221008f;
static constexpr float n120_a1 = -1.98221721f, n120_a2 = 0.98442017f;
static float n120_d1 = 0.0f, n120_d2 = 0.0f;
static float noiseFloor = 60.0f, shortEnv = 0.0f, vadGain = 0.0f, agcEnv = 0.0f, agcGain = 2.0f;
// When capturing for Gemini, keep the full waveform (VAD gate would zero speech gaps).
static volatile bool micKeepFull = false;
static int vadHoldSamples = 0;

static int16_t processCleanAudio(int32_t raw32) {
  // INMP441 outputs 24-bit audio left-aligned in a 32-bit slot; >> 14 gives
  // lossless +12 dB gain using the real lower bits (vs >> 16).
  float x = (float)(raw32 >> 14);
  float yh = hp_b0 * x + hpd1;
  hpd1 = hp_b1 * x - hp_a1 * yh + hpd2;
  hpd2 = hp_b2 * x - hp_a2 * yh;
  float yn60 = nb0 * yh + nd1;
  nd1 = nb1 * yh - na1 * yn60 + nd2;
  nd2 = nb2 * yh - na2 * yn60;
  float yn120 = n120_b0 * yn60 + n120_d1;
  n120_d1 = n120_b1 * yn60 - n120_a1 * yn120 + n120_d2;
  n120_d2 = n120_b2 * yn60 - n120_a2 * yn120;
  float ybp = lp_b0 * yn120 + lpd1;
  lpd1 = lp_b1 * yn120 - lp_a1 * ybp + lpd2;
  lpd2 = lp_b2 * yn120 - lp_a2 * ybp;

  float absSample = fabsf(ybp);
  shortEnv += (absSample - shortEnv) * 0.02f;
  if (shortEnv < noiseFloor) noiseFloor += (shortEnv - noiseFloor) * 0.04f;
  else noiseFloor += (shortEnv - noiseFloor) * 0.00025f;
  noiseFloor = constrain(noiseFloor, 25.0f, 900.0f);

  // Relaxed gate: catch softer / desk-distance speech reliably.
  float voiceThreshold = fmaxf(80.0f, noiseFloor * 1.8f);
  float targetVad = 0.0f;
  if (shortEnv > voiceThreshold) {
    vadHoldSamples = 2400;  // ~150ms hold
    targetVad = 1.0f;
  } else if (vadHoldSamples > 0) {
    vadHoldSamples--;
    targetVad = 1.0f;
  }
  if (targetVad > vadGain) vadGain += (targetVad - vadGain) * 0.05f;
  else vadGain += (targetVad - vadGain) * 0.003f;

  // Cloud capture: send the full waveform so Gemini can hear clearly.
  float gate = micKeepFull ? 1.0f : vadGain;
  float cleanVoice = ybp * gate;
  float absVoice = fabsf(cleanVoice);
  if (absVoice > agcEnv) agcEnv += (absVoice - agcEnv) * 0.05f;
  else agcEnv += (absVoice - agcEnv) * 0.0015f;

  float targetGain = micKeepFull ? 3.0f : 1.0f;
  if (agcEnv > 100.0f) {
    targetGain = (micKeepFull ? 18000.0f : 12000.0f) / (agcEnv + 350.0f);
    if (targetGain > (micKeepFull ? 7.0f : 4.2f)) targetGain = micKeepFull ? 7.0f : 4.2f;
    if (targetGain < 0.8f) targetGain = 0.8f;
  }
  agcGain += (targetGain - agcGain) * 0.008f;
  float out = cleanVoice * agcGain;
  if (out > 11000.0f) {
    float over = out - 11000.0f;
    out = 11000.0f + over / (1.0f + over / 2500.0f);
  } else if (out < -11000.0f) {
    float over = -out - 11000.0f;
    out = -(11000.0f + over / (1.0f + over / 2500.0f));
  }
  return (int16_t)constrain((int)out, -13500, 13500);
}

static void micWarmup() {
  if (!micStart()) return;
  static int32_t warmBuf[256 * 2];
  int32_t lMin = INT32_MAX, lMax = INT32_MIN, rMin = INT32_MAX, rMax = INT32_MIN;
  size_t totalFrames = 0;
  for (int k = 0; k < 15; k++) {
    size_t bytes = micI2s.readBytes((char*)warmBuf, sizeof(warmBuf));
    size_t frames = bytes / (2 * sizeof(int32_t));
    totalFrames += frames;
    for (size_t i = 0; i < frames; i++) {
      const int32_t l = warmBuf[i * 2] >> 16, r = warmBuf[i * 2 + 1] >> 16;
      if (l < lMin) lMin = l;
      if (l > lMax) lMax = l;
      if (r < rMin) rMin = r;
      if (r > rMax) rMax = r;
      processCleanAudio(warmBuf[i * 2]);
    }
  }
  const bool flatline = (totalFrames == 0) || (lMax <= lMin && rMax <= rMin);
  if (flatline) {
    Serial.println("[Mic] Boot stream flatlined — performing single I2S0 wakeup restart");
    micI2s.end();
    micReady = false;
    vTaskDelay(pdMS_TO_TICKS(40));
    if (!micStart()) return;
    for (int k = 0; k < 25; k++) {
      micI2s.readBytes((char*)warmBuf, sizeof(warmBuf));
    }
    hpd1 = hpd2 = lpd1 = lpd2 = nd1 = nd2 = n120_d1 = n120_d2 = 0.0f;
    shortEnv = 0.0f;
    noiseFloor = 60.0f;
    vadHoldSamples = 0;
    for (int k = 0; k < 15; k++) {
      size_t bytes = micI2s.readBytes((char*)warmBuf, sizeof(warmBuf));
      size_t frames = bytes / (2 * sizeof(int32_t));
      for (size_t i = 0; i < frames; i++) processCleanAudio(warmBuf[i * 2]);
    }
  }
  Serial.printf("[Mic] Noise floor armed at %.0f\n", noiseFloor);
}

void penbotMicFlush() {
  if (!micReady) return;
  static int32_t flushBuf[256 * 2];
  for (int k = 0; k < 6; k++) {
    size_t got = micI2s.readBytes((char*)flushBuf, sizeof(flushBuf));
    if (got == 0) break;
  }
  shortEnv = 0.0f;
  vadHoldSamples = 0;
}

#if PENBOT_VOICE_DIAG
static volatile int32_t gMicRawPpL = 0, gMicRawPpR = 0;      // peak-to-peak, raw >> 16
static volatile int32_t gMicRawLastL = 0, gMicRawLastR = 0;  // one raw 32-bit word per slot
static volatile uint32_t gMicRawFrames = 0;
#endif

static volatile int32_t gMicPpL = 0, gMicPpR = 0;  // smoothed raw peak-to-peak
static volatile uint8_t gMicSlot = 0;              // 0 = left, 1 = right
static volatile uint32_t gMicFramesTotal = 0;

size_t penbotMicPull(int16_t* dst, size_t maxSamples) {
  if (!micReady || !dst || maxSamples == 0) return 0;
  static int32_t raw[256 * 2];
  size_t want = maxSamples;
  if (want > 256) want = 256;
  size_t bytes = micI2s.readBytes((char*)raw, want * 2 * sizeof(int32_t));
  size_t frames = bytes / (2 * sizeof(int32_t));
#if PENBOT_VOICE_DIAG
  // Raw, unfiltered view of both I2S slots so a dead data line, a stuck line
  // and "mic answering on the right slot" can be told apart on screen.
  if (frames > 0) {
    int32_t lMin = INT32_MAX, lMax = INT32_MIN, rMin = INT32_MAX, rMax = INT32_MIN;
    for (size_t i = 0; i < frames; i++) {
      const int32_t l = raw[i * 2] >> 16, r = raw[i * 2 + 1] >> 16;
      if (l < lMin) lMin = l;
      if (l > lMax) lMax = l;
      if (r < rMin) rMin = r;
      if (r > rMax) rMax = r;
    }
    const int32_t ppL = lMax - lMin, ppR = rMax - rMin;
    // fast attack, slow release so short sounds stay visible
    gMicRawPpL = ppL > gMicRawPpL ? ppL : gMicRawPpL - (gMicRawPpL - ppL) / 8;
    gMicRawPpR = ppR > gMicRawPpR ? ppR : gMicRawPpR - (gMicRawPpR - ppR) / 8;
    gMicRawLastL = raw[0];
    gMicRawLastR = raw[1];
    gMicRawFrames += (uint32_t)frames;
  }
#endif
  if (frames > 0) {
    int32_t lMin = INT32_MAX, lMax = INT32_MIN, rMin = INT32_MAX, rMax = INT32_MIN;
    for (size_t i = 0; i < frames; i++) {
      const int32_t rawL = raw[i * 2], rawR = raw[i * 2 + 1];
      const int32_t l = rawL >> 16, r = rawR >> 16;
      if (l < lMin) lMin = l;
      if (l > lMax) lMax = l;
      if (r < rMin) rMin = r;
      if (r > rMax) rMax = r;
    }
    const int32_t ppL = lMax - lMin, ppR = rMax - rMin;
    // Fast attack, smooth release with ceiling division so small pp (1..15) never truncates to 0.
    gMicPpL = (ppL > gMicPpL) ? ppL : (gMicPpL - (gMicPpL - ppL + 7) / 8);
    gMicPpR = (ppR > gMicPpR) ? ppR : (gMicPpR - (gMicPpR - ppR + 7) / 8);
    gMicFramesTotal += (uint32_t)frames;
    gMicRawWord = raw[0];
    gMicRawWordR = raw[1];
    if (ppL > 0 || ppR > 0) {
      gMicSignalSeen = true;
      gMicLastLiveMs = millis();
    }
    // L/R is wired to GND (LEFT slot fixed). Never let a floating right-slot
    // spike switch audio away from the wired slot.
    gMicSlot = 0;
  }
  for (size_t i = 0; i < frames; i++) dst[i] = processCleanAudio(raw[i * 2]);
  return frames;
}

bool penbotMicVoiced() {
  float thr = fmaxf(80.0f, noiseFloor * 1.8f);
  return shortEnv > thr || vadHoldSamples > 0;
}

float penbotMicEnv() { return shortEnv; }
float penbotMicFloor() { return noiseFloor; }

void penbotMicKeepFull(bool on) { micKeepFull = on; }

static volatile uint32_t earBusyUntil = 0;

void penbotMarkEarBusy(uint32_t ms) {
  uint32_t until = millis() + ms;
  if ((int32_t)(until - earBusyUntil) > 0) earBusyUntil = until;
}

void penbotClearEarBusy() { earBusyUntil = 0; }

bool penbotEarBusy() {
  return (int32_t)(millis() - earBusyUntil) < 0;
}

static volatile uint32_t voiceSessionUntil = 0;

void penbotMarkVoiceSession(uint32_t ms) {
  uint32_t until = millis() + ms;
  if ((int32_t)(until - voiceSessionUntil) > 0) voiceSessionUntil = until;
}

void penbotClearVoiceSession() { voiceSessionUntil = 0; }

bool penbotVoiceSessionHold() {
  return (int32_t)(millis() - voiceSessionUntil) < 0;
}

static volatile uint32_t voiceTurnLockUntil = 0;

void penbotMarkVoiceTurnLock(uint32_t ms) {
  uint32_t until = millis() + ms;
  if (until == 0) until = 1;
  voiceTurnLockUntil = until;
}

void penbotClearVoiceTurnLock() { voiceTurnLockUntil = 0; }

bool penbotVoiceTurnLocked() {
  const uint32_t until = voiceTurnLockUntil;
  return until != 0 && (int32_t)(millis() - until) < 0;
}

bool penbotAmpEnsure() { return ampStart(); }

void penbotAmpPlay(const int16_t* mono, size_t count) {
  if (!ampStart() || !mono || count == 0) return;
  float vol = (float)globalVoiceConfig.volume / 100.0f;
  if (vol < 0.1f) vol = 0.1f;
  if (vol > 1.0f) vol = 1.0f;
  const bool pack = !penbotUsbRail();
  if (pack) {
    const float packCap = (float)AMP_VOICE_VOL_BAT / 100.0f;
    if (vol > packCap) vol = packCap;
  }
  const int peak = pack ? AMP_CLEAN_PEAK_BAT : AMP_CLEAN_PEAK;
  size_t i = 0;
  while (i < count) {
    int16_t out[512];
    size_t chunk = count - i;
    if (chunk > 256) chunk = 256;
    for (size_t k = 0; k < chunk; k++) {
      int sample = (int)lroundf((float)mono[i + k] * vol);
      if (sample > peak) sample = peak;
      if (sample < -peak) sample = -peak;
      out[k * 2] = (int16_t)sample;
      out[k * 2 + 1] = (int16_t)sample;
    }
    ampI2s.write(out, chunk * 2 * sizeof(int16_t));
    i += chunk;
  }
}

// ---------------------------------------------------------------------------
// Cute emotion cues — short local motifs, no cloud voice.
// Core 0 owns the MAX98357A, so Core 1 (face/sensors) only queues a request;
// Core 0 services it between mic reads. Every cue is skipped while speech or
// another cue owns the speaker, so voice and cues never overlap.
// ---------------------------------------------------------------------------
struct CueNote {
  float f0;        // start Hz
  float f1;        // end Hz — stay >= ~300 Hz: the 3W speaker turns sub-250 Hz
                   // sweeps into cone rattle that sounds like static
  uint16_t ms;     // note length
  uint16_t amp;    // peak before the dashboard volume scale
  float harm;      // 2nd-harmonic mix 0..0.4 (brightness, never fuzz)
  float vibHz;     // 0 = steady pitch
  float vibDepth;  // fractional wobble (0.02 = ±2%)
  uint16_t gapMs;  // silence after the note
};

// All emotion cues stay in the happy "cute chirp" band (>= ~440 Hz).
// Sub-~300 Hz sweeps only rattle the 3W cone into static on pack.
// Happy giggle — proven reference motif.
static const CueNote kHappyCue[] = {
    {988.0f, 1319.0f, 70, 5600, 0.18f, 14.0f, 0.010f, 40},
    {1175.0f, 1568.0f, 70, 5800, 0.18f, 18.0f, 0.012f, 40},
    {1397.0f, 1865.0f, 90, 5400, 0.16f, 22.0f, 0.014f, 0},
};
// Angry — same chirp family, stamped descending "nah-nah-nah".
static const CueNote kAngryCue[] = {
    {988.0f, 784.0f, 70, 5600, 0.18f, 12.0f, 0.010f, 35},
    {880.0f, 659.0f, 70, 5400, 0.18f, 12.0f, 0.010f, 35},
    {784.0f, 523.0f, 100, 5200, 0.16f, 10.0f, 0.010f, 0},
};
// Thinking — soft rising "hmm?" question ticks.
static const CueNote kThinkCue[] = {
    {659.0f, 784.0f, 110, 4800, 0.12f, 0.0f, 0.0f, 45},
    {740.0f, 988.0f, 150, 4600, 0.12f, 0.0f, 0.0f, 0},
};
// Scared — rapid high flutter, then a quick settle.
static const CueNote kScaredCue[] = {
    {1046.0f, 1397.0f, 55, 5400, 0.14f, 20.0f, 0.018f, 20},
    {1319.0f, 988.0f, 55, 5200, 0.14f, 18.0f, 0.016f, 20},
    {1175.0f, 784.0f, 90, 5000, 0.14f, 14.0f, 0.014f, 0},
};
// Dizzy — happy-style chirps on a left/right seesaw rhythm.
static const CueNote kDizzyCue[] = {
    {784.0f, 1046.0f, 65, 5200, 0.14f, 10.0f, 0.022f, 30},
    {1046.0f, 659.0f, 65, 5000, 0.14f, 10.0f, 0.022f, 30},
    {740.0f, 1175.0f, 65, 5000, 0.14f, 10.0f, 0.022f, 30},
    {1175.0f, 784.0f, 90, 4800, 0.14f, 10.0f, 0.022f, 0},
};
// Sleep — soft lullaby steps (still above the static band).
static const CueNote kSleepCue[] = {
    {659.0f, 523.0f, 260, 3600, 0.06f, 0.0f, 0.0f, 70},
    {587.0f, 440.0f, 340, 3200, 0.06f, 0.0f, 0.0f, 0},
};
static const CueNote kWelcomeCue[] = {
    {523.0f, 523.0f, 100, 4400, 0.12f, 0.0f, 0.0f, 18},
    {659.0f, 659.0f, 100, 4600, 0.12f, 0.0f, 0.0f, 18},
    {784.0f, 784.0f, 100, 4800, 0.12f, 0.0f, 0.0f, 18},
    {1047.0f, 1047.0f, 140, 5000, 0.12f, 0.0f, 0.0f, 18},
    {880.0f, 1175.0f, 180, 4600, 0.12f, 0.0f, 0.0f, 0},
};
// Tiny local ack when cloud TTS is down (wake "yes" / short replies).
static const CueNote kAckCue[] = {
    {988.0f, 1319.0f, 70, 5200, 0.16f, 14.0f, 0.010f, 35},
    {1175.0f, 1568.0f, 90, 5000, 0.16f, 16.0f, 0.012f, 0},
};

static const CueNote* cueNotesFor(uint8_t emotion, size_t* count) {
  switch (emotion) {
    case EMOTION_HAPPY:
      *count = sizeof(kHappyCue) / sizeof(kHappyCue[0]);
      return kHappyCue;
    case EMOTION_ANGRY:
      *count = sizeof(kAngryCue) / sizeof(kAngryCue[0]);
      return kAngryCue;
    case EMOTION_THINKING:
      *count = sizeof(kThinkCue) / sizeof(kThinkCue[0]);
      return kThinkCue;
    case EMOTION_SCARED_CLIFF:
      *count = sizeof(kScaredCue) / sizeof(kScaredCue[0]);
      return kScaredCue;
    case EMOTION_DIZZY_PICKUP:
      *count = sizeof(kDizzyCue) / sizeof(kDizzyCue[0]);
      return kDizzyCue;
    case EMOTION_SLEEP:
      *count = sizeof(kSleepCue) / sizeof(kSleepCue[0]);
      return kSleepCue;
    default:
      *count = 0;
      return nullptr;
  }
}

// Length of the cue incl. its power-lock settle + tail. Core 1 uses this so
// wheels/servo stay still until the sound has finished before moving.
static uint16_t cueDurationMs(uint8_t emotion) {
  size_t count = 0;
  const CueNote* notes = cueNotesFor(emotion, &count);
  uint32_t ms = 160u;
  for (size_t i = 0; i < count; i++) ms += notes[i].ms + notes[i].gapMs;
  if (ms > 1500u) ms = 1500u;
  return (uint16_t)ms;
}

static volatile uint8_t gCueReq = 0xFF;
static volatile uint32_t gCueReqAtMs = 0;
// Read by Core 1 so the face keeps animating (dim, not frozen) during a cue.
static volatile bool gCuePowerHold = false;
// Set by Core 1 if a cliff/wall emergency needs the drivetrain immediately.
static volatile bool gCueAbort = false;
// Set once the boot welcome jingle has finished playing, so Core 1 can defer
// sensor calibration / motor arming until the amp is quiet (power safety).
static volatile bool bootJingleDone = false;

extern volatile bool networkReady;
static bool wifiBusyForCues();
static bool capRechargingNow();

// 1.4.1: emotion cues re-enabled (pack via PENBOT_CUES_ON_PACK). A cue owns
// the rail: Core 1 parks wheels + neck from the request until the sound ends.
static inline bool cuePlaybackAllowed() {
#if PENBOT_CUES_ON_PACK
  return true;
#else
  return penbotUsbRail();
#endif
}

void penbotRequestEmotionCue(uint8_t emotion) {
  if (!cuePlaybackAllowed()) return;
  if (!networkReady || wifiBusyForCues()) return;
  gCueReqAtMs = millis();
  gCueReq = emotion;
}

static void cuePlayNotes(const CueNote* notes, size_t count, float ampScale = 1.0f,
                        bool allowWhileVoice = false) {
  if (!cuePlaybackAllowed() || penbotVoiceTurnLocked()) return;  // pack/voice-turn gate
  if (!notes || count == 0 || penbotEarBusy()) return;
  // Voice always owns the amp: never start an emotion cue on top of a spoken
  // line (or the cue lands as a stray chirp between words).
  if (!allowWhileVoice && penbotAudioHold()) return;
  if (ampScale < 0.0f) ampScale = 0.0f;
  if (ampScale > 1.0f) ampScale = 1.0f;
  // Cues are optional: if voice owns the speaker, drop the cue instead of
  // waiting (voice always wins the amp).
  if (!ampMutexTake(0)) return;
  uint32_t totalMs = 0;
  for (size_t i = 0; i < count; i++) totalMs += notes[i].ms + notes[i].gapMs;
  penbotMarkEarBusy(totalMs + 200u);
  // A cue owns the audio power budget for its whole length: wheels, neck,
  // backlight and Wi-Fi TX drop out BEFORE ampStart() powers MAX98357A.
  gCueAbort = false;
  gCuePowerHold = true;
  penbotBeginAudio();
  if (!ampStart()) {
    penbotEndAudio();
    gCuePowerHold = false;
    penbotClearEarBusy();
    ampMutexGive();
    return;
  }
  const bool pack = !penbotUsbRail();
  const float cueCeil = (float)(pack ? AMP_CUE_PEAK_BAT : AMP_CUE_PEAK);
  const float sr = (float)AMP_SAMPLE_RATE_HZ;
  const float twoPi = 6.2831853f;
  int16_t block[256];
  for (size_t n = 0; n < count && !gCueAbort; n++) {
    const CueNote& nt = notes[n];
    uint32_t frames = (uint32_t)((uint64_t)nt.ms * (uint64_t)AMP_SAMPLE_RATE_HZ / 1000ULL);
    if (frames < 16) frames = 16;
    const uint32_t attack = (uint32_t)(AMP_SAMPLE_RATE_HZ * 8 / 1000);
    const uint32_t release = (uint32_t)(AMP_SAMPLE_RATE_HZ * 35 / 1000);
    float phase = 0.0f;
    uint32_t done = 0;
    while (done < frames && !gCueAbort) {
      size_t chunk = (size_t)(frames - done);
      if (chunk > 256) chunk = 256;
      for (size_t k = 0; k < chunk; k++) {
        const uint32_t s = done + (uint32_t)k;
        const float p = (float)s / (float)frames;
        float f = nt.f0 + (nt.f1 - nt.f0) * p;
        if (nt.vibHz > 0.0f) {
          f *= 1.0f + nt.vibDepth * sinf(twoPi * nt.vibHz * (float)s / sr);
        }
        phase += twoPi * f / sr;
        if (phase > twoPi) phase -= twoPi;
        float env = 1.0f;
        if (s < attack) env = (float)s / (float)attack;
        else if (frames - s < release) env = (float)(frames - s) / (float)release;
        if (pack && s >= attack) {
          // Natural chime/bell decay on pack: keeps full initial attack loudness
          // while preventing flat continuous-sine LDO overload on 3V3.
          const float sustainSpan = (float)(frames > attack ? (frames - attack) : 1u);
          const float decayP = (float)(s - attack) / sustainSpan;
          env *= (1.0f - 0.66f * decayP);
        }
        float v = sinf(phase) + nt.harm * sinf(phase * 2.0f);
        v *= 1.0f / (1.0f + nt.harm * 0.6f);
        float out = (float)nt.amp * ampScale * env * v;
        if (out > cueCeil) out = cueCeil;
        if (out < -cueCeil) out = -cueCeil;
        block[k] = (int16_t)out;
      }
      penbotAmpPlay(block, chunk);
      done += (uint32_t)chunk;
    }
    if (n + 1 < count && !gCueAbort) {
      size_t left = (size_t)((uint32_t)AMP_SAMPLE_RATE_HZ * nt.gapMs / 1000u);
      memset(block, 0, sizeof(block));
      while (left && !gCueAbort) {
        size_t c = left > 256 ? 256 : left;
        penbotAmpPlay(block, c);
        left -= c;
      }
      if (pack) vTaskDelay(pdMS_TO_TICKS(2));
    }
  }
  memset(block, 0, sizeof(block));
  penbotAmpPlay(block, 256); // flush DMA to 0 so MAX98357A idles cleanly at 0 DC
  penbotEndAudio();
  gCuePowerHold = false;
  gCueAbort = false;
  ampMutexGive();
}

// On USB the jingle rides along with the splash; on pack it runs sequentially
// right after the splash with BLK at TFT_BLK_DUTY_AUDIO (4) and zero SPI pushes
// (per working-power-management-reference.md §2.2 & §5).
static void bootWelcomeJingleTask(void*) {
  // Welcome animation jingle removed (power/UX): no sound during boot splash.
  bootJingleDone = true;
  vTaskDelete(NULL);
}

void penbotPlayAckChirp() {
  // 1.3.37 restore — local ack chirp (post–emotion-sound AI voice path) OFF.
  return;
  /*
  if (xPortGetCoreID() != 0) {
    penbotRequestEmotionCue((uint8_t)EMOTION_HAPPY);
    return;
  }
  if (penbotEarBusy()) return;
  cuePlayNotes(kAckCue, sizeof(kAckCue) / sizeof(kAckCue[0]), 1.0f, true);
  */
}

void penbotPlayEmotionCue(uint8_t emotion) {
  if (xPortGetCoreID() != 0) {
    penbotRequestEmotionCue(emotion);
    return;
  }
  if (!networkReady || wifiBusyForCues()) return;
  if (penbotEarBusy()) return;
  size_t count = 0;
  const CueNote* notes = cueNotesFor(emotion, &count);
  if (notes && count) cuePlayNotes(notes, count);
}

void penbotServiceEmotionCues() {
  if (!cuePlaybackAllowed()) return;
  if (xPortGetCoreID() != 0) return;
  if (!networkReady || wifiBusyForCues()) return;
  const uint8_t req = gCueReq;
  if (req != 0xFF) {
    const uint32_t ageMs = (uint32_t)(millis() - gCueReqAtMs);
    if (ageMs >= 1800UL) {
      gCueReq = 0xFF;
    } else if (!penbotEarBusy() && !penbotAudioHold() &&
               !penbotVoiceSessionHold() && !penbotVoiceTurnLocked() &&
               !penbotMotionHold() &&
               (penbotUsbRail() || !capRechargingNow())) {
      // Amp only wakes once wheels + neck are really off and VM has recovered.
      gCuePowerHold = true;
      gCueReq = 0xFF;
      penbotPlayEmotionCue(req);
      if (!penbotAudioHold()) gCuePowerHold = false;
    }
  }

#if PENBOT_SLEEP_SNORE
  static uint32_t nextSnoreMs = 0;
  bool sleeping = false;
  if (telemetryMutex && xSemaphoreTake(telemetryMutex, 0) == pdTRUE) {
    sleeping = (globalTelemetry.currentEmotion == EMOTION_SLEEP);
    xSemaphoreGive(telemetryMutex);
  }
  if (!sleeping) {
    nextSnoreMs = 0;
    return;
  }
  if (!penbotEarBusy() && !penbotAudioHold() && !penbotVoiceSessionHold() &&
      !penbotVoiceTurnLocked() && !penbotMotionHold() &&
      (penbotUsbRail() || !capRechargingNow()) &&
      (nextSnoreMs == 0 || (int32_t)(millis() - nextSnoreMs) >= 0)) {
    penbotPlayEmotionCue((uint8_t)EMOTION_SLEEP);
    nextSnoreMs = millis() + 5200UL;
  }
#endif
}

static volatile bool gWheelsActiveNow = false;
static volatile bool gNeckActiveNow = false;
static volatile bool gNeckPowerShedNow = false;
static volatile bool gPostMotionEyeHold = false;
static volatile bool gWifiConnecting = false;
static volatile bool gWifiJoinQuietLoads = false;
static bool wifiBusyForCues() {
  return gWifiConnecting || gWifiJoinQuietLoads;
}
static volatile uint8_t gPowerShedFlags = 0;
static volatile bool gStaInternetChecked = false;
static volatile bool gStaInternetAvailable = false;
static volatile bool gApInternetShared = false;
static volatile bool gSoftApUp = false;
static portMUX_TYPE gSavedWifiSsidMux = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE gWifiDisconnectReasonMux = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE gWifiJoinRadioPowerMux = portMUX_INITIALIZER_UNLOCKED;
static char gSavedWifiSsid[33] = {};
static int gLastWifiDisconnectReason = -1;
static bool gHomeWifiConnected = false;
static bool gWifiJoinRadioPowerRequired = false;
static uint32_t gStaJoinUntilMs = 0;
static bool gWifiDisconnectEventPending = false;
static int8_t gSavedWifiChannel = 0;
static volatile int8_t gPendingHomeChannel = 0;
static uint32_t gStaJoinStartedMs = 0;
static uint8_t gHandshakeFailStreak = 0;
static bool gStaOnlyJoinActive = false;  // SoftAP paused only for reason-15 recovery
static uint32_t gWifiRebootAtMs = 0;     // manual Connect → save → reboot → boot auto-join
#define POWER_SHED_AUDIO 0x01

static void setWifiJoinRadioPowerRequired(bool required) {
  portENTER_CRITICAL(&gWifiJoinRadioPowerMux);
  gWifiJoinRadioPowerRequired = required;
  portEXIT_CRITICAL(&gWifiJoinRadioPowerMux);
}

static bool wifiJoinRadioPowerRequired() {
  portENTER_CRITICAL(&gWifiJoinRadioPowerMux);
  const bool required = gWifiJoinRadioPowerRequired;
  portEXIT_CRITICAL(&gWifiJoinRadioPowerMux);
  return required;
}

static WifiScanStatus getWifiScanStatus() {
  portENTER_CRITICAL(&gWifiScanMux);
  const WifiScanStatus status = {gWifiScanPhase, gWifiScanError};
  portEXIT_CRITICAL(&gWifiScanMux);
  return status;
}

static void setWifiScanStatus(WifiScanPhase phase, int error = 0) {
  portENTER_CRITICAL(&gWifiScanMux);
  gWifiScanPhase = phase;
  gWifiScanError = error;
  portEXIT_CRITICAL(&gWifiScanMux);
}

static void setLastWifiDisconnectReason(int reason) {
  portENTER_CRITICAL(&gWifiDisconnectReasonMux);
  gLastWifiDisconnectReason = reason;
  if (reason < 0) gWifiDisconnectEventPending = false;
  portEXIT_CRITICAL(&gWifiDisconnectReasonMux);
}

static void noteWifiStaDisconnected(int reason) {
  portENTER_CRITICAL(&gWifiDisconnectReasonMux);
  gLastWifiDisconnectReason = reason;
  gWifiDisconnectEventPending = true;
  portEXIT_CRITICAL(&gWifiDisconnectReasonMux);
}

static bool takeWifiStaDisconnectedEvent() {
  portENTER_CRITICAL(&gWifiDisconnectReasonMux);
  const bool pending = gWifiDisconnectEventPending;
  gWifiDisconnectEventPending = false;
  portEXIT_CRITICAL(&gWifiDisconnectReasonMux);
  return pending;
}

static int lastWifiDisconnectReason() {
  portENTER_CRITICAL(&gWifiDisconnectReasonMux);
  const int reason = gLastWifiDisconnectReason;
  portEXIT_CRITICAL(&gWifiDisconnectReasonMux);
  return reason;
}

static portMUX_TYPE gAudioHoldMux = portMUX_INITIALIZER_UNLOCKED;
static volatile uint8_t gAudioHoldUsers = 0;
static volatile uint32_t gAudioCooldownUntilMs = 0;
// Global capacitor recharge window (1000uF VM + 470uF 5V + 100uF/10uF 5V/3V3):
// whenever ANY heavy rail finishes, wait for caps to recharge to peak voltage
// before letting the next heavy rail or backlight step turn on!
static volatile uint32_t gCapRechargeUntilMs = 0;

static void noteCapRechargeWindow(uint32_t ms) {
  const uint32_t until = millis() + ms;
  if ((int32_t)(until - gCapRechargeUntilMs) > 0) gCapRechargeUntilMs = until;
}

static bool capRechargingNow() {
  const uint32_t u = gCapRechargeUntilMs;
  return u != 0 && (int32_t)(millis() - u) < 0;
}

bool penbotMotionHold() {
  return gWheelsActiveNow || gNeckActiveNow ||
         (gCapRechargeUntilMs != 0 &&
          (int32_t)(millis() - gCapRechargeUntilMs) < 0);
}

// Motors physically running (no cap-recharge tail). The mic draws ~1 mA, so it
// only has to stay off while wheels/servo actually move — not during the
// quiet recovery window that the amp must wait out.
bool penbotMotorsActive() { return gWheelsActiveNow || gNeckActiveNow; }

void penbotBeginAudio() {
  disableBrownoutDetector();
  // Reference-counted: voice and a cue can briefly overlap in the callers'
  // bookkeeping, and the last one out must be the one that releases the lock.
  portENTER_CRITICAL(&gAudioHoldMux);
  if (gAudioHoldUsers < UINT8_MAX) gAudioHoldUsers++;
  gPowerShedFlags = (uint8_t)(gPowerShedFlags | POWER_SHED_AUDIO);
  portEXIT_CRITICAL(&gAudioHoldMux);
  const bool pack = !penbotUsbRail();
  // Core 1 owns PIN_TFT_BLK exclusively and drops BLK to TFT_BLK_DUTY_AUDIO (4)
  // on its next <=16ms tick during the >=100ms pre-amp hold below (avoids
  // cross-core LEDC register races).
  // Wait until Core 1 has actually dropped STBY, detached neck, AND bulk caps
  // have recharged from any prior wheel/servo move before powering MAX98357A.
  // On battery, allow up to 900ms so wheel/neck stop + cap recharge finish cleanly.
  const uint32_t t0 = millis();
  while ((gWheelsActiveNow || gNeckActiveNow || (pack && capRechargingNow())) &&
         (millis() - t0) < (pack ? 1200u : 550u)) {
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  vTaskDelay(pdMS_TO_TICKS(pack ? 100 : 40));
}

void penbotEndAudio() {
  const bool pack = !penbotUsbRail();
  bool lastOut = false;
  portENTER_CRITICAL(&gAudioHoldMux);
  if (gAudioHoldUsers > 0) gAudioHoldUsers--;
  if (gAudioHoldUsers == 0) {
    gPowerShedFlags = (uint8_t)(gPowerShedFlags & ~POWER_SHED_AUDIO);
    if (pack) {
      gAudioCooldownUntilMs = millis() + 250u;
      noteCapRechargeWindow(500u);  // Extended recharge on battery to prevent OCP trips
    } else {
      gAudioCooldownUntilMs = millis() + 250u;
    }
    lastOut = true;
  }
  portEXIT_CRITICAL(&gAudioHoldMux);
}

bool penbotAudioHold() {
  if ((gPowerShedFlags & POWER_SHED_AUDIO) != 0) return true;
  const uint32_t cd = gAudioCooldownUntilMs;
  return cd != 0 && (int32_t)(millis() - cd) < 0;
}

bool penbotCueHold() { return gCuePowerHold; }

static bool penbotCuePending() {
  return gCueReq != 0xFF && (uint32_t)(millis() - gCueReqAtMs) < 1800UL;
}

void penbotSetEmotion(EyeEmotion emotion) {
  RobotCommand cmd = {};
  cmd.emotion = emotion;
  cmd.flags = CMD_FLAG_EMOTION_ONLY;
  cmd.targetPan = NECK_PAN_CENTER;
  cmd.targetTilt = NECK_TILT_CENTER;
  if (cmdQueue) xQueueSend(cmdQueue, &cmd, 0);
}

void penbotNeckReact() {
  RobotCommand cmd = {};
  cmd.flags = CMD_FLAG_NECK_REACT;
  cmd.targetPan = NECK_PAN_CENTER;
  cmd.targetTilt = NECK_TILT_CENTER;
  if (cmdQueue) xQueueSend(cmdQueue, &cmd, 0);
}

void penbotRequestListenHold() {
  RobotCommand cmd = {};
  cmd.flags = CMD_FLAG_VOICE_LISTEN;
  cmd.holdMs = 4000;  // cover a full ~3 s capture so idle fidget cannot abort STT
  if (cmdQueue) xQueueSend(cmdQueue, &cmd, 0);
}

// Now-playing buffers (Core 0 AI write / Core 1 render).
static char gSpotifyTitle[48] = "";
static char gSpotifyArtist[40] = "";
static portMUX_TYPE spotifyMux = portMUX_INITIALIZER_UNLOCKED;

void penbotShowClock(uint32_t holdMs) {
  if (holdMs == 0) holdMs = (uint32_t)CLOCK_SHOW_MS;
  clockShowUntilMs = millis() + holdMs;
  spotifyShowUntilMs = 0;  // clock wins over music card
}

void penbotShowSpotify(const char* title, const char* artist, uint32_t holdMs) {
  if (holdMs == 0) holdMs = (uint32_t)SPOTIFY_SHOW_MS;
  portENTER_CRITICAL(&spotifyMux);
  if (title && title[0]) {
    strlcpy(gSpotifyTitle, title, sizeof(gSpotifyTitle));
  } else {
    strlcpy(gSpotifyTitle, "Music", sizeof(gSpotifyTitle));
  }
  if (artist && artist[0]) {
    strlcpy(gSpotifyArtist, artist, sizeof(gSpotifyArtist));
  } else {
    strlcpy(gSpotifyArtist, "Spotify", sizeof(gSpotifyArtist));
  }
  portEXIT_CRITICAL(&spotifyMux);
  clockShowUntilMs = 0;
  spotifyShowUntilMs = millis() + holdMs;
}

void penbotApplyTimezone() {
  // POSIX: "PHT-8" = UTC+8 (Manila). Sign is opposite of the usual UTC+N label.
  const char* tz = globalTimeConfig.timezone[0] ? globalTimeConfig.timezone : "PHT-8";
  setenv("TZ", tz, 1);
  tzset();
  Serial.printf("[Time] TZ=%s  region=%s\n", tz, globalTimeConfig.region);
}

bool penbotTimeReady() {
  time_t now = time(nullptr);
  return now > 1700000000;  // NTP settled (after ~2023)
}

bool penbotFormatClock12(char* buf, size_t len) {
  if (!buf || len < 8) return false;
  struct tm ti;
  if (!getLocalTime(&ti, 0) || !penbotTimeReady()) {
    strlcpy(buf, "--:-- --", len);
    return false;
  }
  int h12 = ti.tm_hour % 12;
  if (h12 == 0) h12 = 12;
  snprintf(buf, len, "%d:%02d %s", h12, ti.tm_min, (ti.tm_hour < 12) ? "AM" : "PM");
  return true;
}

bool penbotFormatClockSpoken(char* buf, size_t len) {
  if (!buf || len < 12) return false;
  if (!penbotTimeReady()) {
    strlcpy(buf, "no time yet", len);
    return false;
  }
  struct tm ti;
  if (!getLocalTime(&ti, 0)) {
    strlcpy(buf, "no time yet", len);
    return false;
  }
  static const char* hours[] = {"twelve", "one", "two",   "three", "four",   "five",
                                "six",    "seven", "eight", "nine",  "ten",    "eleven"};
  static const char* ones[] = {"",     "one", "two",   "three", "four",
                               "five", "six", "seven", "eight", "nine"};
  static const char* teens[] = {"ten",     "eleven",  "twelve",    "thirteen", "fourteen",
                                "fifteen", "sixteen", "seventeen", "eighteen", "nineteen"};
  static const char* tens[] = {"", "", "twenty", "thirty", "forty", "fifty"};
  int h12 = ti.tm_hour % 12;  // 0..11 → twelve..eleven
  const char* ampm = (ti.tm_hour < 12) ? "am" : "pm";
  int m = ti.tm_min;
  if (m == 0) {
    snprintf(buf, len, "its %s oclock %s", hours[h12], ampm);
  } else if (m < 10) {
    snprintf(buf, len, "its %s o %s %s", hours[h12], ones[m], ampm);
  } else if (m < 20) {
    snprintf(buf, len, "its %s %s %s", hours[h12], teens[m - 10], ampm);
  } else if ((m % 10) == 0) {
    snprintf(buf, len, "its %s %s %s", hours[h12], tens[m / 10], ampm);
  } else {
    snprintf(buf, len, "its %s %s %s %s", hours[h12], tens[m / 10], ones[m % 10], ampm);
  }
  return true;
}

static volatile bool ntpStarted = false;

static void startNtpIfNeeded() {
  if (!WiFi.isConnected()) return;
  const char* tz = globalTimeConfig.timezone[0] ? globalTimeConfig.timezone : "PHT-8";
  if (!ntpStarted) {
    // configTime(0,0,...) overwrites TZ back to UTC on ESP32 Arduino — use configTzTime.
    configTzTime(tz, "pool.ntp.org", "time.nist.gov", "time.google.com");
    ntpStarted = true;
    Serial.printf("[Time] NTP started TZ=%s region=%s\n", tz, globalTimeConfig.region);
  } else {
    // Keep POSIX TZ in sync if the dashboard changed region after NTP was up.
    penbotApplyTimezone();
  }
}

void penbotVoiceDrive(int8_t left, int8_t right, uint16_t holdMs) {
  if (penbotAudioHold()) return;  // never stack drive on speech
  RobotCommand cmd = {};
  cmd.flags = CMD_FLAG_VOICE_MOVE;
  cmd.directDrive = true;
  cmd.wheelLeft = left;
  cmd.wheelRight = right;
  cmd.holdMs = holdMs;
  cmd.targetPan = NECK_PAN_CENTER;
  cmd.targetTilt = NECK_TILT_CENTER;
  cmd.emotion = (left == 0 && right == 0) ? EMOTION_IDLE : EMOTION_HAPPY;
  if (cmdQueue) xQueueSend(cmdQueue, &cmd, 0);
}

volatile bool voiceTestReq = false;
char globalBotName[32] = PENBOT_WAKE_NAME;
volatile bool networkReady = false;

RobotTelemetry globalTelemetry = {
    2000,                  // tofDistanceMm (unused — head laser removed)
    800,                   // usonicDistanceMm (Front Body Ultrasonic)
    false,                 // cliffLeftTriggered
    false,                 // cliffRightTriggered
    0,                     // cliffFrontRaw
    0,                     // cliffBackRaw
    0,                     // cliffFrontMm
    0,                     // cliffBackMm
    false,                 // pickedUpAirborne
    false,                 // touchActive
    90,                    // currentPan
    90,                    // currentTilt
    0,                     // wheelLeftSpeed
    0,                     // wheelRightSpeed
    EMOTION_IDLE,          // currentEmotion
    MODE_MANUAL,           // currentMode
    0,                     // freePsramBytes
    0,                     // batteryPercent
    0,                     // batteryMv
    false,                 // batteryValid (no ADC on this build)
    false,                 // batteryCharging
    false,                 // wifiConnected
    "192.168.4.1",         // wifiIp
    "PenBot-Setup",        // wifiSsid
    true,                  // isApMode
    false,                 // showPairingQr
    false,                 // showClock
    false,                 // showSpotify
    "",                    // spotifyTitle
    "",                    // spotifyArtist
    PENBOT_WAKE_NAME       // botName (wake); model brand stays penbot
};
VoiceConfig globalVoiceConfig = {"Voice 1", 1.00f, 0.92f, 70, 4};
TimeConfig globalTimeConfig = {"Philippines (Manila)", "PHT-8"};
volatile uint32_t clockShowUntilMs = 0;
volatile uint32_t spotifyShowUntilMs = 0;

// Hardware instances (Core 1) — Panning only, no tilting
NativeST7789Display faceSprite;
NativeST7789Display& tft = faceSprite;
Servo servoWheelL, servoWheelR, servoNeckPan;

// Network instances (Core 0)
AsyncWebServer server(80);
AsyncWebSocket ws("/ws");

static void notifyVoicePhase(const char* phase) {
  aiSetPhase(phase, nullptr, nullptr);
  if (ws.count() == 0) return;
  JsonDocument note;
  note["voicePhase"] = phase;
  String payload;
  serializeJson(note, payload);
  ws.textAll(payload);
}

bool penbotAmpPlaying() { return (gPowerShedFlags & POWER_SHED_AUDIO) != 0; }

// Same 3-second record-then-playback path as the validated mic/speaker test.
void penbotRunVoiceLoopback() {
  if (!micStart() || !ampStart()) {
    notifyVoicePhase("error");
    Serial.println("[Voice] Mic or amp not ready.");
    return;
  }

  constexpr size_t total = MIC_SAMPLE_RATE_HZ * 3;
  int16_t* buf = (int16_t*)ps_malloc(total * sizeof(int16_t));
  if (!buf) buf = (int16_t*)malloc(total * sizeof(int16_t));
  if (!buf) {
    notifyVoicePhase("error");
    Serial.println("[Voice] No buffer for loopback.");
    return;
  }

  notifyVoicePhase("record");
  Serial.println("[Voice] Recording 3s — speak now.");
  size_t recorded = 0;
  static int32_t raw[256 * 2];
  while (recorded < total) {
    size_t bytes = micI2s.readBytes((char*)raw, sizeof(raw));
    size_t frames = bytes / (2 * sizeof(int32_t));
    if (frames == 0) {
      vTaskDelay(pdMS_TO_TICKS(2));
      continue;
    }
    for (size_t i = 0; i < frames && recorded < total; i++) {
      buf[recorded++] = processCleanAudio(raw[i * 2]);
    }
  }

  const size_t fade = 160;
  for (size_t i = 0; i < fade && i < recorded; i++) {
    float factor = 0.5f * (1.0f - cosf((float)i / (float)fade * (float)M_PI));
    buf[i] = (int16_t)(buf[i] * factor);
    buf[recorded - 1 - i] = (int16_t)(buf[recorded - 1 - i] * factor);
  }

  notifyVoicePhase("play");
  Serial.println("[Voice] Playing back on the speaker.");
  size_t played = 0;
  while (played < recorded) {
    size_t chunk = 256;
    if (played + chunk > recorded) chunk = recorded - played;
    int16_t out[512];
    for (size_t i = 0; i < chunk; i++) {
      int16_t sample = buf[played + i];
      out[i * 2] = sample;
      out[i * 2 + 1] = sample;
    }
    ampI2s.write(out, chunk * 2 * sizeof(int16_t));
    played += chunk;
  }

  free(buf);
  notifyVoicePhase("idle");
  Serial.println("[Voice] Loopback done.");
}
Preferences prefs;
DNSServer dnsServer;

static bool currentHomeWifiConnected();  // defined below; SoftAP join needs it

static int homeStaChannel() {
  wifi_ap_record_t apInfo;
  memset(&apInfo, 0, sizeof(apInfo));
  if (esp_wifi_sta_get_ap_info(&apInfo) == ESP_OK && apInfo.primary >= 1) {
    return apInfo.primary;
  }
  return 0;
}

static void configureWifiCountry() {
  static bool configured = false;
  if (configured) return;

  wifi_country_t country = {};
  strlcpy(country.cc, WIFI_COUNTRY_CODE, sizeof(country.cc));
  country.schan = WIFI_COUNTRY_FIRST_CH;
  country.nchan = WIFI_COUNTRY_CHANNELS;
  country.max_tx_power = WIFI_COUNTRY_MAX_TX_DBM;
  country.policy = WIFI_COUNTRY_POLICY_MANUAL;
  const esp_err_t result = esp_wifi_set_country(&country);
  if (result == ESP_OK) {
    configured = true;
    Serial.printf("[WiFi] Country %s configured for channels %u-%u.\n",
                  country.cc, country.schan,
                  (unsigned)(country.schan + country.nchan - 1));
  } else {
    Serial.printf("[WiFi] Country configuration failed: %s\n",
                  esp_err_to_name(result));
  }
}

static void applyHomeWifiRadio(bool drivingBat) {
  const bool usb = penbotUsbRail();
  const bool joinPowerRequired =
      gWifiConnecting || (!drivingBat && wifiJoinRadioPowerRequired());
  int8_t qdbm = usb ? WIFI_TX_USB_QDBM
                    : (joinPowerRequired ? WIFI_TX_JOIN_QDBM
                                         : (drivingBat ? WIFI_TX_DRIVE_BAT_QDBM
                                                       : WIFI_TX_IDLE_QDBM));
  // House Wi-Fi linked: keep SoftAP+STA above the hold floor through drive,
  // neck, voice, and AI spikes — never modem-sleep the radio.
  if (!usb && gHomeWifiConnected && qdbm < (int8_t)WIFI_TX_HOLD_QDBM) {
    qdbm = (int8_t)WIFI_TX_HOLD_QDBM;
  }
  WiFi.setSleep(false);
  esp_wifi_set_ps(WIFI_PS_NONE);
  esp_wifi_set_max_tx_power(qdbm);
#if defined(WIFI_BAND_MODE_2G_ONLY)
  esp_wifi_set_band_mode(WIFI_BAND_MODE_2G_ONLY);
#endif
}

// PenBot-Setup SoftAP stays up for the phone. House Wi-Fi joins beside it
// in AP+STA. Never softAPdisconnect / tear SoftAP down to join.
// CRITICAL: never call WiFi.mode() while house STA is *linked* — that radio
// restart drops a live link on page refresh. When NOT linked, WiFi.mode(
// WIFI_AP_STA) is required — enableSTA() alone leaves WIFI_AP and join fails.
// SoftAP client freeze: while a phone is on PenBot-Setup, never scan / retune /
// WiFi.begin / softAPdisconnect — those drop the SoftAP association in a loop.
static int softApClientCount() {
  if ((WiFi.getMode() & WIFI_AP) == 0) return 0;
  return (int)WiFi.softAPgetStationNum();
}

static bool softApHasPhoneClient() {
  return softApClientCount() > 0;
}

static uint32_t penbotPauseIntWdt() {
  constexpr uint32_t kTimgWdtWkey = 0x50D83AA1u;
  TIMERG1.wdtwprotect.val = kTimgWdtWkey;
  TIMERG1.wdtfeed.val = 1;
  const uint32_t prevEn = TIMERG1.wdtconfig0.wdt_en;
  TIMERG1.wdtconfig0.wdt_en = 0;
  TIMERG1.wdtwprotect.val = 0;
  return prevEn;
}

static void penbotResumeIntWdt(uint32_t prevEn) {
  constexpr uint32_t kTimgWdtWkey = 0x50D83AA1u;
  TIMERG1.wdtwprotect.val = kTimgWdtWkey;
  TIMERG1.wdtfeed.val = 1;
  TIMERG1.wdtconfig0.wdt_en = prevEn;
  TIMERG1.wdtwprotect.val = 0;
}

static void assertSoftApConfig(const char *apSsid, int channel, int maxSta) {
  IPAddress apIp(192, 168, 4, 1);
  IPAddress apGw(192, 168, 4, 1);
  IPAddress apMask(255, 255, 255, 0);
  WiFi.softAPConfig(apIp, apGw, apMask);
  disableBrownoutDetector();
  const uint32_t prevWdt = penbotPauseIntWdt();
  WiFi.softAP(apSsid, PENBOT_AP_PASS, channel, 0, maxSta);
  penbotResumeIntWdt(prevWdt);
  disableBrownoutDetector();
  IPAddress leaseStart(192, 168, 4, 2);
  IPAddress dns(8, 8, 8, 8);
  WiFi.AP.config(apIp, apGw, apMask, leaseStart, dns);
}

// At 80 MHz battery cruise (~55 mA lower 3.3V draw), pause TIMERG1 strictly
// across WiFi.mode() / WiFi.softAP() so register_chipv7_phy() cannot trip
// Arduino-ESP32 dio_opi's 300ms INT_WDT.
static bool penbotWifiModeSafe(wifi_mode_t mode) {
  disableBrownoutDetector();
  const uint32_t prevWdt = penbotPauseIntWdt();
  const bool ok = WiFi.mode(mode);
  penbotResumeIntWdt(prevWdt);
  if (ok && mode != WIFI_OFF) {
    esp_wifi_set_max_tx_power(penbotUsbRail() ? WIFI_TX_USB_QDBM
                                              : WIFI_TX_IDLE_QDBM);
    if ((mode & WIFI_AP) != 0) esp_wifi_set_bandwidth(WIFI_IF_AP, WIFI_BW_HT20);
    if ((mode & WIFI_STA) != 0) esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW_HT20);
  }
  disableBrownoutDetector();
  return ok;
}

static void startPenBotSoftAP(const char *apSsid, bool withSta = false) {
  const bool pack = !penbotUsbRail();
  const bool homeLinked = currentHomeWifiConnected();
  const bool staLinked =
      (WiFi.getMode() & WIFI_STA) != 0 && WiFi.status() == WL_CONNECTED;
  int channel = PENBOT_AP_CHANNEL;
  // Only pin SoftAP to a saved house channel AFTER we are linked — pinning
  // SoftAP to a stale channel before join causes reason-15 handshake failures.
  if (homeLinked && gSavedWifiChannel >= 1 &&
      gSavedWifiChannel <= WIFI_COUNTRY_CHANNELS) {
    channel = gSavedWifiChannel;
  }
  const int maxSta = pack ? 2 : 4;
  const bool wantApSta =
      withSta || staLinked || homeLinked || gWifiConnecting || gHomeWifiConnected;
  const wifi_mode_t modeNow = WiFi.getMode();
  const bool apModeOn = (modeNow & WIFI_AP) != 0;
  const bool staModeOn = (modeNow & WIFI_STA) != 0;

  // SoftAP already up + house linked: never WiFi.mode() — only keep SoftAP.
  if (apModeOn && homeLinked) {
    if (WiFi.softAPIP() == IPAddress(0, 0, 0, 0)) {
      assertSoftApConfig(apSsid, channel, maxSta);
    }
    WiFi.setSleep(false);
    applyHomeWifiRadio(false);
    gSoftApUp = WiFi.softAPIP() != IPAddress(0, 0, 0, 0);
    Serial.printf("[PENBOT_WIFI] ap=keep_linked ssid=%s ip=%s ch=%d mode=%d\n",
                  apSsid, WiFi.softAPIP().toString().c_str(), channel,
                  (int)WiFi.getMode());
    Serial.flush();
    return;
  }

  // SoftAP up but STA not linked: upgrade to WIFI_AP_STA if needed (join path).
  // Never WiFi.mode()/softAP() while a phone is associated — that flaps SoftAP.
  if (apModeOn) {
    if (wantApSta && !staModeOn) {
      if (softApHasPhoneClient()) {
        Serial.printf("[PENBOT_WIFI] ap=freeze_no_mode_change clients=%d\n",
                      softApClientCount());
      } else {
        WiFi.persistent(false);
        WiFi.setSleep(false);
        penbotWifiModeSafe(WIFI_AP_STA);
        configureWifiCountry();
        vTaskDelay(pdMS_TO_TICKS(80));
        // Re-assert SoftAP after mode change — keep SSID/IP, fixed ch6 for join.
        assertSoftApConfig(apSsid, PENBOT_AP_CHANNEL, maxSta);
        Serial.printf("[PENBOT_WIFI] ap=upgrade_ap_sta mode=%d\n", (int)WiFi.getMode());
      }
    } else if (WiFi.softAPIP() == IPAddress(0, 0, 0, 0)) {
      assertSoftApConfig(apSsid, channel, maxSta);
    }
    WiFi.setSleep(false);
    applyHomeWifiRadio(false);
    gSoftApUp = WiFi.softAPIP() != IPAddress(0, 0, 0, 0);
    Serial.printf("[PENBOT_WIFI] ap=keep ssid=%s ip=%s ch=%d mode=%d wantSta=%d\n",
                  apSsid, WiFi.softAPIP().toString().c_str(), channel,
                  (int)WiFi.getMode(), wantApSta ? 1 : 0);
    Serial.flush();
    return;
  }

  // STA linked without SoftAP: enable AP beside it — never WiFi.mode().
  if (staLinked || homeLinked) {
    WiFi.enableAP(true);
    assertSoftApConfig(apSsid, channel, maxSta);
    WiFi.setSleep(false);
    applyHomeWifiRadio(false);
    gSoftApUp = WiFi.softAPIP() != IPAddress(0, 0, 0, 0);
    Serial.printf("[PENBOT_WIFI] ap=enable_beside_sta ssid=%s ip=%s ok=%d\n",
                  apSsid, WiFi.softAPIP().toString().c_str(), gSoftApUp ? 1 : 0);
    Serial.flush();
    return;
  }

  // Cold start: SoftAP (+ STA interface if joining).
  WiFi.persistent(false);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(wantApSta);
  penbotWifiModeSafe(wantApSta ? WIFI_AP_STA : WIFI_AP);
  configureWifiCountry();
  applyHomeWifiRadio(false);
  vTaskDelay(pdMS_TO_TICKS(pack ? 700 : 50));
  assertSoftApConfig(apSsid, PENBOT_AP_CHANNEL, maxSta);
  applyHomeWifiRadio(false);
  if (!homeLinked) {
    dnsServer.stop();
    dnsServer.start(53, "*", IPAddress(192, 168, 4, 1));
  }
  gSoftApUp = WiFi.softAPIP() != IPAddress(0, 0, 0, 0);
  Serial.printf("[PENBOT_WIFI] ap=%s ssid=%s ip=%s ch=%d mode=%s status=%d\n",
                gSoftApUp ? "OK" : "FAIL", apSsid,
                WiFi.softAPIP().toString().c_str(), PENBOT_AP_CHANNEL,
                wantApSta ? "AP+STA" : "AP", (int)WiFi.status());
  Serial.flush();
}

static void onWifiArduinoEvent(arduino_event_id_t event, arduino_event_info_t info) {
  if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP) {
    setLastWifiDisconnectReason(-1);
    const int joinedChannel = homeStaChannel();
    if (joinedChannel >= 1 && joinedChannel <= WIFI_COUNTRY_CHANNELS) {
      gPendingHomeChannel = (int8_t)joinedChannel;
    }
    Serial.printf("[PENBOT_WIFI] sta=got_ip ip=%s channel=%d\n",
                  WiFi.localIP().toString().c_str(), joinedChannel);
  } else if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
    noteWifiStaDisconnected((int)info.wifi_sta_disconnected.reason);
    Serial.printf("[PENBOT_WIFI] sta=disconnected reason=%u\n",
                  (unsigned)info.wifi_sta_disconnected.reason);
  }
}

// Optional TP4056 CHRG pin only — never treat ESP USB-Serial/COM as charging.
static bool detectBatteryChargePin(void) {
  return (PIN_CHARGE_SENSE >= 0) &&
         (digitalRead(PIN_CHARGE_SENSE) ==
          (CHARGE_SENSE_ACTIVE_LOW ? LOW : HIGH));
}

#if PIN_BATTERY_ADC >= 0
// Practical 1S LiPo voltage→SoC under light embedded load (PromptKnob-style +
// ibattery-sdk anchors). Interpolated — not linear 3.3→4.2.
static uint8_t batteryMvToPercent(uint32_t vbatMv) {
  static const uint16_t kMv[] = {3300, 3500, 3600, 3700, 3800,
                                 3900, 4000, 4100, 4200};
  static const uint8_t kPct[] = {0, 10, 25, 40, 55, 70, 80, 90, 100};
  constexpr int n = (int)(sizeof(kMv) / sizeof(kMv[0]));
  if (vbatMv <= kMv[0]) return kPct[0];
  if (vbatMv >= kMv[n - 1]) return kPct[n - 1];
  for (int i = 1; i < n; i++) {
    if (vbatMv <= kMv[i]) {
      const uint32_t span = (uint32_t)(kMv[i] - kMv[i - 1]);
      const uint32_t dPct = (uint32_t)(kPct[i] - kPct[i - 1]);
      const uint32_t dMv = vbatMv - kMv[i - 1];
      return (uint8_t)(kPct[i - 1] + (dMv * dPct) / span);
    }
  }
  return 100;
}

// 10k/10k divider → Vbat = 2 × Vadc (+ optional cal).
// Charge ΔV disabled while ESP USB-Serial connected; % always tracks voltage.
static void readBatterySense(uint8_t &pct, bool &valid, bool &charging,
                             uint32_t &vbatMvOut, bool holdDisplay,
                             bool freezeChargeEdge, bool espUsbPowered) {
  static uint32_t emaVbatMv = 0;
  static uint32_t restMv = 0;
  static uint8_t displayPct = 0;
  static bool displayValid = false;
  static uint8_t invalidStreak = 0;
  static bool chargeState = false;
  static uint8_t onHits = 0;
  static uint8_t offHits = 0;
  static uint32_t bootMs = 0;
  static uint32_t lastAdcPinMv = 0;

  if (bootMs == 0) bootMs = millis();

  uint32_t sumMv = 0;
  uint32_t minMv = UINT32_MAX;
  uint32_t maxMv = 0;
  const int n = (int)BATTERY_ADC_SAMPLES;
  for (int i = 0; i < n; i++) {
    uint32_t s = (uint32_t)analogReadMilliVolts(PIN_BATTERY_ADC);
    // Fallback if calibrated mV API returns ~0 on this pin.
    if (s < 20u) {
      const uint32_t raw = (uint32_t)analogRead(PIN_BATTERY_ADC);
      s = (raw * 3100u) / 4095u;
    }
    sumMv += s;
    if (s < minMv) minMv = s;
    if (s > maxMv) maxMv = s;
  }
  uint32_t midMv = sumMv;
  int denom = n;
  if (n >= 6) {
    midMv -= minMv;
    midMv -= maxMv;
    denom = n - 2;
  }
  midMv /= (uint32_t)denom;
  lastAdcPinMv = midMv;

  uint32_t instantVbat =
      (midMv * (uint32_t)(BATTERY_DIVIDER_TOP_KOHM + BATTERY_DIVIDER_BOT_KOHM)) /
      (uint32_t)BATTERY_DIVIDER_BOT_KOHM;
  instantVbat =
      (instantVbat * (uint32_t)BATTERY_CAL_SCALE_NUM) /
          (uint32_t)BATTERY_CAL_SCALE_DEN +
      (uint32_t)BATTERY_CAL_OFFSET_MV;

  const bool sampleOk =
      (midMv >= 50u) && (instantVbat >= 2800u) && (instantVbat <= 4500u);
  if (!sampleOk) {
    if (invalidStreak < 255) invalidStreak++;
    if (invalidStreak >= 8) {
      displayValid = false;
      // Keep last % on the HUD; don't slam to 0 on a bad glitch streak.
      emaVbatMv = 0;
      restMv = 0;
      chargeState = false;
      onHits = 0;
      offHits = 0;
    }
    pct = displayPct;
    valid = displayValid;
    charging = detectBatteryChargePin() || (!espUsbPowered && chargeState);
    vbatMvOut = emaVbatMv ? emaVbatMv : instantVbat;
    return;
  }
  invalidStreak = 0;

  if (emaVbatMv == 0) {
    emaVbatMv = instantVbat;
    restMv = instantVbat;
  } else {
    emaVbatMv =
        (emaVbatMv * (uint32_t)(BATTERY_EMA_DEN - BATTERY_EMA_NUM) +
         instantVbat * (uint32_t)BATTERY_EMA_NUM) /
        (uint32_t)BATTERY_EMA_DEN;
  }
  vbatMvOut = emaVbatMv;

  const bool chrgPin = detectBatteryChargePin();
  const bool bootGuard =
      (millis() - bootMs) < (uint32_t)BATTERY_CHARGE_BOOT_GUARD_MS;
  const bool pctBootSnap =
      (millis() - bootMs) < (uint32_t)BATTERY_PCT_BOOT_SNAP_MS;

  // ESP USB/COM ≠ charger (load-relief voltage rebound).
  if (espUsbPowered) {
    chargeState = false;
    onHits = 0;
    offHits = 0;
    if (!chrgPin && !bootGuard) {
      restMv = (restMv * 15u + emaVbatMv) / 16u;
    }
  } else if (!freezeChargeEdge && !bootGuard) {
    if (!chargeState) {
      restMv = (restMv * 15u + emaVbatMv) / 16u;
      if (chrgPin ||
          emaVbatMv >= restMv + (uint32_t)BATTERY_CHARGE_ON_DELTA_MV) {
        if (onHits < 255) onHits++;
      } else {
        onHits = 0;
      }
      if (onHits >= (uint8_t)BATTERY_CHARGE_ON_HITS) {
        chargeState = true;
        onHits = 0;
        offHits = 0;
      }
    } else {
      const bool stillHigh =
          chrgPin ||
          (emaVbatMv >= restMv + (uint32_t)BATTERY_CHARGE_HOLD_DELTA_MV);
      if (stillHigh) {
        offHits = 0;
      } else if (offHits < 255) {
        offHits++;
      }
      if (!chrgPin && offHits >= (uint8_t)BATTERY_CHARGE_OFF_HITS) {
        chargeState = false;
        restMv = emaVbatMv;
        offHits = 0;
        onHits = 0;
      }
    }
  } else if (!chargeState && !bootGuard) {
    restMv = (restMv * 15u + emaVbatMv) / 16u;
  } else if (bootGuard && !chargeState) {
    restMv = (restMv * 7u + emaVbatMv) / 8u;
  }

  charging = chrgPin || (!espUsbPowered && chargeState);

  const uint8_t rawPct = batteryMvToPercent(emaVbatMv);
  if (!displayValid || pctBootSnap) {
    displayPct = rawPct;
    displayValid = true;
  } else if (!holdDisplay) {
    const int diff = (int)rawPct - (int)displayPct;
    const int adiff = diff < 0 ? -diff : diff;
    if (adiff >= (int)BATTERY_PCT_CATCHUP) {
      // Large error (boot glitch / cal settle): jump to measured life.
      displayPct = rawPct;
    } else if (adiff >= (int)BATTERY_PCT_HYSTERESIS) {
      if (diff > 0) {
        displayPct = (uint8_t)(displayPct + BATTERY_PCT_STEP);
        if (displayPct > rawPct) displayPct = rawPct;
      } else {
        displayPct = (uint8_t)(displayPct - BATTERY_PCT_STEP);
      }
    }
  }

  pct = displayPct;
  valid = true;
  (void)lastAdcPinMv;
}
#endif

static float easeOutCubic(float t) {
  if (t <= 0.0f) return 0.0f;
  if (t >= 1.0f) return 1.0f;
  float u = 1.0f - t;
  return 1.0f - u * u * u;
}

// Web-UI header logo (rounded square with "> 0" eyes), scaled around center.
void drawPenBotLogo(int16_t cx, int16_t cy, float size, uint16_t color) {
  if (size < 8.0f) size = 8.0f;
  const float u = size / 24.0f;
  const int16_t x0 = (int16_t)lroundf(cx - size * 0.5f);
  const int16_t y0 = (int16_t)lroundf(cy - size * 0.5f);
  const int16_t ox = (int16_t)lroundf(2.0f * u);
  const int16_t oy = ox;
  const int16_t ow = (int16_t)lroundf(20.0f * u);
  const int16_t oh = ow;
  int16_t rx = (int16_t)lroundf(5.0f * u);
  if (rx < 1) rx = 1;

  // Soft cyan fill (~12% opacity equivalent on black)
  faceSprite.fillRoundRect(x0 + ox, y0 + oy, ow, oh, rx, 0x0165);

  const int layers = (int)lroundf(fmaxf(1.5f, 2.0f * u));
  for (int i = 0; i < layers; i++) {
    int16_t rr = rx - i;
    if (rr < 1) rr = 1;
    if (ow - 2 * i < 3 || oh - 2 * i < 3) break;
    faceSprite.drawRoundRect(x0 + ox + i, y0 + oy + i, ow - 2 * i, oh - 2 * i, rr,
                             color);
  }

  // Left eye: >
  const float thick = fmaxf(1.5f, 2.2f * u);
  const int16_t lx0 = x0 + (int16_t)lroundf(6.5f * u);
  const int16_t ly0 = y0 + (int16_t)lroundf(8.5f * u);
  const int16_t lx1 = x0 + (int16_t)lroundf(10.5f * u);
  const int16_t ly1 = y0 + (int16_t)lroundf(12.0f * u);
  const int16_t lx2 = x0 + (int16_t)lroundf(6.5f * u);
  const int16_t ly2 = y0 + (int16_t)lroundf(15.5f * u);
  faceSprite.drawWideLine(lx0, ly0, lx1, ly1, thick, color);
  faceSprite.drawWideLine(lx1, ly1, lx2, ly2, thick, color);

  // Right eye: 0
  const int16_t ex = x0 + (int16_t)lroundf(13.5f * u);
  const int16_t ey = y0 + (int16_t)lroundf(8.5f * u);
  const int16_t ew = (int16_t)lroundf(5.0f * u);
  const int16_t eh = (int16_t)lroundf(7.0f * u);
  int16_t er = (int16_t)lroundf(2.5f * u);
  if (er < 1) er = 1;
  for (int i = 0; i < layers; i++) {
    int16_t rr = er - i;
    if (rr < 1) rr = 1;
    if (ew - 2 * i < 3 || eh - 2 * i < 3) break;
    faceSprite.drawRoundRect(ex + i, ey + i, ew - 2 * i, eh - 2 * i, rr, color);
  }
}

// Boot splash: big logo shrinks → "pen" letters pop L→R (group stays centered)
// → "penbot v1" appears below. Returns false when finished.
// Timings scale with durationMs so pack's shorter splash still shows every beat.
bool renderWelcomeAnimation(uint32_t elapsedMs,
                            uint32_t durationMs = (uint32_t)BOOT_WELCOME_MS) {
  const uint16_t colCyan = 0x07FF;  // #00f2fe
  const uint16_t colWhite = TFT_WHITE;
  const uint16_t colDim = 0x8410;   // slate

  const float logoFinal = 34.0f;
  const float logoBig = 118.0f;
  const int16_t brandCy = 108;
  const char *letters = "pen";
  const int letterCount = 3;
  const uint8_t textSize = 3;
  const int16_t charW = 6 * (int16_t)textSize;
  const int16_t gap = 10;

  const uint32_t T_END =
      (durationMs > 0) ? durationMs : (uint32_t)BOOT_WELCOME_MS;
  const float s =
      (float)T_END / (float)((BOOT_WELCOME_MS > 0) ? BOOT_WELCOME_MS : 3400);
  const uint32_t T_SHRINK = (uint32_t)lroundf(750.0f * s);
  const uint32_t T_HOLD = (uint32_t)lroundf(180.0f * s);
  const uint32_t T_LETTER0 = T_SHRINK + T_HOLD;
  const uint32_t T_LETTER_GAP = (uint32_t)lroundf(220.0f * s);
  const uint32_t T_VERSION =
      T_LETTER0 + (uint32_t)letterCount * T_LETTER_GAP +
      (uint32_t)lroundf(260.0f * s);

  if (elapsedMs >= T_END) return false;

  faceSprite.fillSprite(TFT_BLACK);

  float logoSize = logoFinal;
  if (elapsedMs < T_SHRINK) {
    float t = easeOutCubic((float)elapsedMs / (float)T_SHRINK);
    logoSize = logoBig + (logoFinal - logoBig) * t;
  }

  int visible = 0;
  if (elapsedMs >= T_LETTER0) {
    visible = 1 + (int)((elapsedMs - T_LETTER0) / T_LETTER_GAP);
    if (visible > letterCount) visible = letterCount;
  }

  const int16_t textW = (int16_t)(visible * charW);
  const int16_t logoPx = (int16_t)lroundf(logoSize);
  const int16_t groupW =
      (visible > 0) ? (textW + gap + logoPx) : logoPx;
  const int16_t groupLeft = 120 - groupW / 2;
  const int16_t logoCx =
      (visible > 0) ? (groupLeft + textW + gap + logoPx / 2) : 120;

  drawPenBotLogo(logoCx, brandCy, logoSize, colCyan);

  faceSprite.setTextColor(colWhite);
  faceSprite.setTextDatum(MC_DATUM);
  for (int i = 0; i < visible; i++) {
    const uint32_t appearAt = T_LETTER0 + (uint32_t)i * T_LETTER_GAP;
    const uint32_t age = elapsedMs - appearAt;
    int16_t yOff = 0;
    uint8_t size = textSize;
    if (age < 160) {
      float p = easeOutCubic((float)age / 160.0f);
      yOff = (int16_t)lroundf((1.0f - p) * -12.0f);
      size = (p < 0.55f) ? 4 : textSize;
    }
    char ch[2] = {letters[i], '\0'};
    const int16_t lx = groupLeft + i * charW + charW / 2;
    faceSprite.drawString(ch, lx, brandCy + yOff, size);
  }

  if (elapsedMs >= T_VERSION) {
    const uint32_t age = elapsedMs - T_VERSION;
    int16_t yOff = 0;
    if (age < 280) {
      float p = easeOutCubic((float)age / 280.0f);
      yOff = (int16_t)lroundf((1.0f - p) * 10.0f);
    }
    faceSprite.setTextColor(colDim);
    faceSprite.setTextDatum(TC_DATUM);
    faceSprite.drawString(PENBOT_MODEL_VERSION, 120, brandCy + 30 + yOff, 2);
  }

  faceSprite.pushSprite(0, 0);
  return true;
}

#if PENBOT_VOICE_DIAG
// Print text wrapped at `cols` characters; returns the y after the last line.
static int16_t diagWrapPrint(const char* s, int16_t x, int16_t y, uint8_t size,
                             uint8_t cols, uint8_t maxLines, uint16_t color) {
  faceSprite.setTextSize(size);
  faceSprite.setTextColor(color);
  faceSprite.setTextWrap(false);
  const size_t len = strlen(s);
  size_t pos = 0;
  for (uint8_t line = 0; line < maxLines && pos < len; line++) {
    char buf[44];
    size_t n = len - pos;
    if (n > cols) {
      n = cols;
      // break on the last space inside the window when there is one
      for (size_t k = n; k > cols / 2; k--) {
        if (s[pos + k] == ' ') {
          n = k;
          break;
        }
      }
    }
    if (n >= sizeof(buf)) n = sizeof(buf) - 1;
    memcpy(buf, s + pos, n);
    buf[n] = 0;
    faceSprite.setCursor(x, y);
    faceSprite.print(buf);
    y += (int16_t)(8 * size + 2);
    pos += n;
    while (pos < len && s[pos] == ' ') pos++;
  }
  return y;
}

// Status page for the mic + speaker diagnostic build.
static void renderVoiceDiagScreen() {
  VoiceDiagSnap s;
  aiVoiceDiagSnap(&s);
  const uint16_t cBg = 0x0000, cHead = 0x051D, cDim = 0x8410, cOk = 0x07E0,
                 cBad = 0xF800, cWarn = 0xFFE0, cText = 0xFFFF, cCyan = 0x07FF;
  faceSprite.fillSprite(cBg);
  faceSprite.fillRect(0, 0, 240, 22, cHead);
  faceSprite.setTextWrap(false);
  faceSprite.setTextSize(2);
  faceSprite.setTextColor(cText);
  faceSprite.setCursor(6, 3);
  faceSprite.print("VOICE DIAG " PENBOT_FIRMWARE_VERSION);

  char line[64];
  faceSprite.setTextSize(1);
  faceSprite.setCursor(6, 27);
  faceSprite.setTextColor(s.homeWifi ? cOk : cBad);
  faceSprite.print(s.homeWifi ? "Home Wi-Fi: connected" : "Home Wi-Fi: NOT connected");
  snprintf(line, sizeof(line), "AI: %.16s  vol %u%%  %s", s.provider[0] ? s.provider : "(none)",
           (unsigned)globalVoiceConfig.volume, penbotUsbRail() ? "USB" : "battery");
  faceSprite.setCursor(6, 38);
  faceSprite.setTextColor(cDim);
  faceSprite.print(line);

  // Stage
  const bool busy = strcmp(s.stage, "LISTENING") != 0;
  faceSprite.setTextSize(2);
  faceSprite.setTextColor(!s.homeWifi ? cBad : (busy ? cWarn : cOk));
  faceSprite.setCursor(6, 52);
  faceSprite.print(s.homeWifi ? s.stage : "NEED HOME WIFI");

  // Mic level bar with the speech threshold marker
  const int16_t barX = 6, barY = 76, barW = 228, barH = 12;
  const float full = 2400.0f;
  float thr = s.micFloor * 1.9f;
  if (thr < 120.0f) thr = 120.0f;
  int16_t w = (int16_t)((s.micEnv / full) * (float)barW);
  if (w < 0) w = 0;
  if (w > barW) w = barW;
  int16_t tx = (int16_t)((thr / full) * (float)barW);
  if (tx > barW - 1) tx = barW - 1;
  faceSprite.drawRect(barX - 1, barY - 1, barW + 2, barH + 2, cDim);
  faceSprite.fillRect(barX, barY, w, barH, s.micEnv > thr ? cOk : cCyan);
  faceSprite.drawFastVLine(barX + tx, barY - 3, barH + 6, cWarn);
  snprintf(line, sizeof(line), "mic %.0f  speech>%.0f  clips %lu", s.micEnv, thr,
           (unsigned long)s.clips);
  faceSprite.setTextSize(1);
  faceSprite.setTextColor(cDim);
  faceSprite.setCursor(6, 93);
  faceSprite.print(line);

  // Raw mic wiring check: both I2S slots, before any filtering.
  static uint32_t lastFrames = 0, lastFramesMs = 0;
  static bool dataFlowing = false;
  const uint32_t nowMs = millis();
  if (nowMs - lastFramesMs >= 1000u) {
    const uint32_t f = gMicRawFrames;
    dataFlowing = f != lastFrames;
    lastFrames = f;
    lastFramesMs = nowMs;
  }
  const int32_t ppL = gMicRawPpL, ppR = gMicRawPpR;
  const int32_t rawL = gMicRawLastL, rawR = gMicRawLastR;
  const char* verdict;
  uint16_t vColor = cBad;
  if (!micReady) {
    verdict = "MIC I2S DID NOT START";
  } else if (!dataFlowing) {
    const bool aiBusy = strcmp(s.stage, "LISTENING") != 0 && strcmp(s.stage, "RECORDING") != 0;
    verdict = aiBusy ? "MIC PAUSED (AI BUSY)" : "WAITING FOR MIC DATA";
    vColor = aiBusy ? cDim : cWarn;
  } else if (ppL == 0 && ppR == 0) {
    verdict = (rawL == -1 || rawR == -1) ? "SD STUCK HIGH (short to 3V3?)"
                                         : "NO SIGNAL: SD/VDD/GND/WS/SCK";
  } else if (ppL < 4 && ppR >= 4) {
    verdict = "MIC ON RIGHT: L/R NOT AT GND";
  } else if (ppL < 4) {
    verdict = "SIGNAL TOO WEAK / NOISE ONLY";
    vColor = cWarn;
  } else {
    verdict = "MIC DATA OK (left slot)";
    vColor = cOk;
  }
  snprintf(line, sizeof(line), "raw L %ld  R %ld  (%08lX)", (long)ppL, (long)ppR,
           (unsigned long)(uint32_t)rawL);
  faceSprite.setTextColor(cDim);
  faceSprite.setCursor(6, 103);
  faceSprite.print(line);
  faceSprite.setTextColor(vColor);
  faceSprite.setCursor(6, 113);
  faceSprite.print(verdict);
  static uint32_t lastLogMs = 0;
  if (nowMs - lastLogMs >= 2000u) {
    lastLogMs = nowMs;
    Serial.printf("[Diag] mic raw L pp=%ld R pp=%ld wordL=%08lX wordR=%08lX frames=%lu env=%.0f -> %s\n",
                  (long)ppL, (long)ppR, (unsigned long)(uint32_t)rawL,
                  (unsigned long)(uint32_t)rawR, (unsigned long)gMicRawFrames, s.micEnv,
                  verdict);
  }

  // What it heard
  faceSprite.setTextColor(cWarn);
  faceSprite.setCursor(6, 126);
  faceSprite.print("HEARD:");
  diagWrapPrint(s.heard[0] ? s.heard : "(say Chuwi / Chewy + a question)", 6, 136, 2, 19, 2,
                cText);

  // Stage results
  faceSprite.setTextSize(1);
  faceSprite.setTextColor(cWarn);
  faceSprite.setCursor(6, 176);
  faceSprite.print("SPEECH-TO-TEXT:");
  diagWrapPrint(s.stt, 6, 186, 1, 38, 2, cText);
  faceSprite.setTextColor(cWarn);
  faceSprite.setCursor(6, 208);
  faceSprite.print("VOICE (SPEAKER):");
  diagWrapPrint(s.tts, 6, 218, 1, 38, 2, cText);

  faceSprite.pushSprite(0, 0);
}
#endif

void playWelcomeBootAnimation() {
  // Pack: no splash, no SPI push, BLK stays 0. Any early PSRAM→SPI + BLK
  // during SoftAP PHY cal is the 10–15 s flicker-then-die path.
  if (!penbotUsbRail()) {
    Serial.println("[Core 1] Pack soft-boot — skip welcome, BLK=0 (1.3.78).");
    Serial.flush();
    ledcWrite(PIN_TFT_BLK, 0);
    bootJingleDone = true;
    return;
  }
  Serial.println("[Core 1] Boot welcome animation...");
  Serial.flush();
  bootJingleDone = true;  // 1.3.37: no boot jingle / emotion welcome cue
  ledcWrite(PIN_TFT_BLK, TFT_BLK_DUTY_WELCOME);
  const uint32_t startMs = millis();
  const uint32_t welcomeMs = (uint32_t)BOOT_WELCOME_MS;
  while (renderWelcomeAnimation(millis() - startMs, welcomeMs)) {
    vTaskDelay(pdMS_TO_TICKS(16u));
  }
  faceSprite.fillSprite(TFT_BLACK);
  faceSprite.pushSprite(0, 0);
  ledcWrite(PIN_TFT_BLK, TFT_BLK_DUTY_USB);
  Serial.println("[Core 1] Boot welcome done.");
  Serial.flush();
}

// Map a signed offset from center into the configured pan window without
// hard-clipping into the right stop (MIN) — that looked like aggressive snaps.
static uint8_t neckPanFromOffset(float offsetDeg) {
  const float rightRoom = (float)(NECK_PAN_CENTER - NECK_PAN_MIN);
  const float leftRoom = (float)(NECK_PAN_MAX - NECK_PAN_CENTER);
  // Leave a 1° margin so PWM never rides the mechanical stop.
  float lo = -rightRoom + 1.0f;
  float hi = leftRoom - 1.0f;
  if (lo > -2.0f) lo = -2.0f;
  if (hi < 2.0f) hi = 2.0f;
  if (offsetDeg < lo) offsetDeg = lo;
  if (offsetDeg > hi) offsetDeg = hi;
  const int angle = (int)NECK_PAN_CENTER + (int)lroundf(offsetDeg);
  return (uint8_t)constrain(angle, NECK_PAN_MIN, NECK_PAN_MAX);
}

float easeValue(float current, float target, float factor) {
  return current + (target - current) * factor;
}

// ============================================================================
// UPPER-RIGHT STATUS HUD: Wi-Fi (when STA linked) + compact battery
// ============================================================================
void drawWifiIcon(int16_t cx, int16_t cy, uint16_t color) {
  // Dot near battery mid-line; arcs open upward so the glyph sits in y=8..22.
  faceSprite.fillCircle(cx, cy + 4, 2, color);
  for (int r = 5; r <= 11; r += 3) {
    for (int a = 210; a <= 330; a += 6) {
      float rad = a * (float)M_PI / 180.0f;
      int16_t x = cx + (int16_t)(cosf(rad) * r);
      int16_t y = (cy + 5) + (int16_t)(sinf(rad) * r);
      faceSprite.drawPixel(x, y, color);
    }
  }
}

static void drawBatteryChargeBolt(int16_t cx, int16_t cy, uint16_t color) {
  // Tiny lightning bolt centered inside the battery body.
  faceSprite.fillTriangle(cx + 1, cy - 5, cx - 3, cy + 1, cx + 1, cy + 1, color);
  faceSprite.fillTriangle(cx - 1, cy - 1, cx + 3, cy - 1, cx - 1, cy + 5, color);
}

void drawBatteryHud(uint8_t batteryPct, bool batteryOk, bool charging = false) {
  const bool isLow = batteryOk && !charging && batteryPct <= 20;
  const uint16_t batColor = (!batteryOk && !charging) ? 0x8410
                                       : (isLow ? 0xF800 : (charging ? 0x07FF : 0x07E0));

  // Compact battery outer frame (27x14px at 204,8) + terminal nub
  faceSprite.drawRect(204, 8, 27, 14, batColor);
  faceSprite.fillRect(231, 11, 2, 8, batColor);

  // Consistent 4-bar level (no % text — avoids jumpy digits).
  // Bars: 0..4 from SoC. Gap between segments for a clean segmented look.
  uint8_t bars = 0;
  if (batteryOk) {
    if (batteryPct >= 88) bars = 4;
    else if (batteryPct >= 63) bars = 3;
    else if (batteryPct >= 38) bars = 2;
    else if (batteryPct >= 13) bars = 1;
    else bars = 0;
  }
  const uint16_t fillColor = isLow ? 0xF800 : (charging ? 0x07FF : 0x07E0);
  const int16_t barW = 4;
  const int16_t barH = 8;
  const int16_t barY = 11;
  const int16_t gap = 2;
  const int16_t startX = 207;
  for (uint8_t i = 0; i < 4; i++) {
    const int16_t bx = startX + (int16_t)i * (barW + gap);
    if (i < bars) {
      faceSprite.fillRect(bx, barY, barW, barH, fillColor);
    } else {
      faceSprite.drawRect(bx, barY, barW, barH, batColor);
    }
  }

  // Charging: bolt overlays the bars (still no % text).
  if (charging) {
    drawBatteryChargeBolt(217, 15, TFT_WHITE);
  }
}

static void setSavedWifiSsid(const char *ssid) {
  portENTER_CRITICAL(&gSavedWifiSsidMux);
  const bool same =
      ssid && gSavedWifiSsid[0] && strncmp(gSavedWifiSsid, ssid, 32) == 0;
  strlcpy(gSavedWifiSsid, ssid ? ssid : "", sizeof(gSavedWifiSsid));
  // Only clear the linked latch when the saved network actually changes.
  if (!same) gHomeWifiConnected = false;
  portEXIT_CRITICAL(&gSavedWifiSsidMux);
}

static void copySavedWifiSsid(char *ssid, size_t ssidLen) {
  if (!ssid || ssidLen == 0) return;
  portENTER_CRITICAL(&gSavedWifiSsidMux);
  strlcpy(ssid, gSavedWifiSsid, ssidLen);
  portEXIT_CRITICAL(&gSavedWifiSsidMux);
}

static IPAddress robotSoftApIp() {
  IPAddress ap = WiFi.softAPIP();
  if (ap == IPAddress(0, 0, 0, 0)) ap = IPAddress(192, 168, 4, 1);
  return ap;
}

// STA lease IP only. Never treat PenBot-Setup (192.168.4.1) as a home-router link.
// Do not reject the whole 192.168.4.0/24 — some home routers use that LAN.
static IPAddress homeStaIp() {
  const IPAddress ap = robotSoftApIp();
  IPAddress ip = WiFi.STA.localIP();
  if (ip == IPAddress(0, 0, 0, 0) || ip == ap) {
    ip = WiFi.localIP();
  }
  if (ip == IPAddress(0, 0, 0, 0) || ip == ap) {
    return IPAddress(0, 0, 0, 0);
  }
  return ip;
}

static bool copyHomeStaSsid(char *dst, size_t len) {
  if (!dst || len == 0) return false;
  dst[0] = 0;
  wifi_ap_record_t apInfo;
  memset(&apInfo, 0, sizeof(apInfo));
  if (esp_wifi_sta_get_ap_info(&apInfo) == ESP_OK && apInfo.ssid[0]) {
    if (strcmp(reinterpret_cast<const char *>(apInfo.ssid), PENBOT_AP_SSID) != 0) {
      strlcpy(dst, reinterpret_cast<const char *>(apInfo.ssid), len);
      return true;
    }
  }
  // Fallback: Arduino STA SSID (ap_info can lag right after GOT_IP).
  String live = WiFi.SSID();
  if (live.length() > 0 && live != PENBOT_AP_SSID) {
    strlcpy(dst, live.c_str(), len);
    return true;
  }
  return false;
}

static bool currentHomeWifiConnected() {
  const bool staMode =
      (static_cast<uint8_t>(WiFi.getMode()) & static_cast<uint8_t>(WIFI_STA)) != 0;
  if (!staMode || WiFi.status() != WL_CONNECTED) return false;

  char staSsid[33];
  if (!copyHomeStaSsid(staSsid, sizeof(staSsid))) return false;

  char savedSsid[sizeof(gSavedWifiSsid)];
  portENTER_CRITICAL(&gSavedWifiSsidMux);
  strlcpy(savedSsid, gSavedWifiSsid, sizeof(savedSsid));
  portEXIT_CRITICAL(&gSavedWifiSsidMux);
  // If NVS has a saved SSID, require a match. If empty, any real STA SSID counts.
  if (savedSsid[0] && strcmp(savedSsid, PENBOT_AP_SSID) != 0 &&
      strncmp(staSsid, savedSsid, 32) != 0) {
    return false;
  }
  if (!staSsid[0] || strcmp(staSsid, PENBOT_AP_SSID) == 0) return false;

  // Prefer a real STA lease, but keep the link through brief DHCP blips —
  // requiring IP every tick was falsely dropping a live association.
  const IPAddress ip = homeStaIp();
  if (ip == IPAddress(0, 0, 0, 0) && !gHomeWifiConnected) return false;
  return true;
}

static bool savedWifiJoinInFlight() {
  return gStaJoinUntilMs != 0 && (int32_t)(millis() - gStaJoinUntilMs) < 0;
}

static uint32_t savedWifiRetryDelayMs(uint8_t attempt) {
  uint32_t delayMs = WIFI_RETRY_BASE_MS;
  for (uint8_t i = 1; i < attempt && delayMs < WIFI_RETRY_MAX_MS; ++i) {
    delayMs = delayMs > WIFI_RETRY_MAX_MS / 2
                  ? WIFI_RETRY_MAX_MS
                  : delayMs * 2;
  }
  return delayMs > WIFI_RETRY_MAX_MS ? WIFI_RETRY_MAX_MS : delayMs;
}

static void scheduleSavedWifiRetry(uint32_t nowMs, uint8_t &attempts,
                                   uint32_t &retryAtMs) {
  if (attempts < UINT8_MAX) attempts++;
  const uint32_t delayMs = savedWifiRetryDelayMs(attempts);
  retryAtMs = nowMs + delayMs;
  Serial.printf("[PENBOT_WIFI] retry_scheduled attempt=%u delay_ms=%lu reason=%d status=%d\n",
                (unsigned)attempts, (unsigned long)delayMs,
                lastWifiDisconnectReason(), (int)WiFi.status());
}

static void rememberHomeChannel(int channel) {
  if (channel < 1 || channel > WIFI_COUNTRY_CHANNELS) return;
  if (gSavedWifiChannel == (int8_t)channel) return;
  gSavedWifiChannel = (int8_t)channel;
  prefs.putChar("wifiCh", gSavedWifiChannel);
  Serial.printf("[PENBOT_WIFI] channel_saved=%d\n", channel);
}

// Find the 2.4 GHz channel of the house AP. SoftAP must sit on the SAME
// channel or ESP32 AP+STA hits reason 15 (4-way handshake timeout).
static int findHomeWifiChannel(const String &ssid) {
  if (gSavedWifiChannel >= 1 && gSavedWifiChannel <= WIFI_COUNTRY_CHANNELS) {
    return (int)gSavedWifiChannel;
  }
  // Active scan drops SoftAP clients — never scan while the phone is on setup.
  if (softApHasPhoneClient()) {
    Serial.printf("[PENBOT_WIFI] scan_channel skipped clients=%d\n",
                  softApClientCount());
    return 0;
  }
  WiFi.scanDelete();
  const int n = WiFi.scanNetworks(/*async=*/false, /*hidden=*/true);
  int channel = 0;
  for (int i = 0; i < n; i++) {
    if (ssid.equals(WiFi.SSID(i))) {
      channel = WiFi.channel(i);
      break;
    }
  }
  WiFi.scanDelete();
  if (channel >= 1 && channel <= WIFI_COUNTRY_CHANNELS) {
    Serial.printf("[PENBOT_WIFI] scan_channel ssid=\"%s\" ch=%d\n", ssid.c_str(),
                  channel);
  } else {
    Serial.printf("[PENBOT_WIFI] scan_channel ssid=\"%s\" not_found n=%d\n",
                  ssid.c_str(), n);
  }
  return channel;
}

static void retuneSoftApToChannel(const char *apSsid, int channel) {
  if (softApHasPhoneClient()) {
    Serial.printf("[PENBOT_WIFI] softap_retune skipped clients=%d ch=%d\n",
                  softApClientCount(), channel);
    return;
  }
  if (channel < 1 || channel > WIFI_COUNTRY_CHANNELS) channel = PENBOT_AP_CHANNEL;
  const bool pack = !penbotUsbRail();
  const int maxSta = pack ? 2 : 4;
  assertSoftApConfig(apSsid, channel, maxSta);
  gSoftApUp = WiFi.softAPIP() != IPAddress(0, 0, 0, 0);
  Serial.printf("[PENBOT_WIFI] softap_retune ch=%d ip=%s ok=%d\n", channel,
                WiFi.softAPIP().toString().c_str(), gSoftApUp ? 1 : 0);
}

static void restoreSoftApAfterStaOnly(const char *apSsid) {
  if (!gStaOnlyJoinActive) return;
  gStaOnlyJoinActive = false;
  Serial.println("[PENBOT_WIFI] restore_softap after STA-only join");
  startPenBotSoftAP(apSsid, true);
}

static bool startSavedWifiJoin(const String &ssid, const String &pass, bool pack) {
  if (!ssid.length() || currentHomeWifiConnected()) {
    return false;
  }
  if (gWifiConnecting || savedWifiJoinInFlight()) {
    return false;
  }
  (void)pack;

  // Phone on PenBot-Setup: any STA begin/scan/retune flaps SoftAP. Join only
  // after reboot (quiet boot, no SoftAP clients) or when SoftAP is empty.
  if (softApHasPhoneClient()) {
    Serial.printf("[PENBOT_WIFI] sta=frozen_softap_clients=%d ssid=\"%s\"\n",
                  softApClientCount(), ssid.c_str());
    Serial.flush();
    return false;
  }

  // Already associated to this SSID with a real STA IP: wait for confirm hits.
  if (WiFi.status() == WL_CONNECTED) {
    char live[33] = "";
    const IPAddress ip = homeStaIp();
    if (copyHomeStaSsid(live, sizeof(live)) && ssid.equals(live) &&
        ip != IPAddress(0, 0, 0, 0)) {
      gWifiConnecting = true;
      gWifiJoinQuietLoads = true;
      setWifiJoinRadioPowerRequired(true);
      WiFi.setAutoReconnect(true);
      applyHomeWifiRadio(false);
      gStaJoinStartedMs = millis();
      gStaJoinUntilMs = gStaJoinStartedMs + (uint32_t)WIFI_STA_JOIN_TIMEOUT_MS;
      Serial.printf("[PENBOT_WIFI] sta=wait_confirm ssid=\"%s\" ip=%s\n",
                    live, ip.toString().c_str());
      Serial.flush();
      return true;
    }
  }

  gWifiConnecting = true;
  gWifiJoinQuietLoads = true;
  setWifiJoinRadioPowerRequired(true);
  WiFi.persistent(false);
  WiFi.setSleep(false);
  esp_wifi_set_ps(WIFI_PS_NONE);

  // After repeated reason-15: join STA-only (SoftAP back immediately after).
  // SoftAP+STA on mismatched channels is the usual cause of handshake timeout.
  const bool staOnly =
      (gHandshakeFailStreak >= (uint8_t)WIFI_HANDSHAKE_STA_ONLY_AFTER);
  if (staOnly) {
    gStaOnlyJoinActive = true;
    Serial.printf("[PENBOT_WIFI] sta=only_join streak=%u (reason-15 recovery)\n",
                  (unsigned)gHandshakeFailStreak);
    WiFi.setAutoReconnect(false);
    WiFi.softAPdisconnect(true);
    gSoftApUp = false;
    penbotWifiModeSafe(WIFI_STA);
    configureWifiCountry();
    vTaskDelay(pdMS_TO_TICKS(120));
    WiFi.disconnect(false, false);
    vTaskDelay(pdMS_TO_TICKS(WIFI_JOIN_DISCONNECT_SETTLE_MS));
    applyHomeWifiRadio(false);
    setLastWifiDisconnectReason(-1);
    const wl_status_t beginStatus = WiFi.begin(ssid.c_str(), pass.c_str());
    WiFi.setAutoReconnect(true);
    applyHomeWifiRadio(false);
    gStaJoinStartedMs = millis();
    gStaJoinUntilMs = gStaJoinStartedMs + (uint32_t)WIFI_STA_JOIN_TIMEOUT_MS;
    Serial.printf("[PENBOT_WIFI] sta=begin_sta_only ssid=\"%s\" status=%d pass_len=%u\n",
                  ssid.c_str(), (int)beginStatus, (unsigned)pass.length());
    Serial.flush();
    return true;
  }

  // Normal path: SoftAP stays up in AP+STA, retuned to the house AP channel.
  gStaOnlyJoinActive = false;
  startPenBotSoftAP(PENBOT_AP_SSID, true);
  if ((WiFi.getMode() & WIFI_STA) == 0) {
    Serial.println("[PENBOT_WIFI] sta=enable_failed mode_not_ap_sta");
    gWifiConnecting = false;
    gWifiJoinQuietLoads = false;
    setWifiJoinRadioPowerRequired(false);
    return false;
  }

  WiFi.setAutoReconnect(false);
  WiFi.disconnect(false, false);
  vTaskDelay(pdMS_TO_TICKS(WIFI_JOIN_DISCONNECT_SETTLE_MS));

  const int homeCh = findHomeWifiChannel(ssid);
  if (homeCh >= 1) {
    retuneSoftApToChannel(PENBOT_AP_SSID, homeCh);
    vTaskDelay(pdMS_TO_TICKS(80));
  }

  applyHomeWifiRadio(false);
  setLastWifiDisconnectReason(-1);
  const wl_status_t beginStatus = WiFi.begin(ssid.c_str(), pass.c_str());
  WiFi.setAutoReconnect(true);
  applyHomeWifiRadio(false);
  gStaJoinStartedMs = millis();
  gStaJoinUntilMs = gStaJoinStartedMs + (uint32_t)WIFI_STA_JOIN_TIMEOUT_MS;
  Serial.printf("[PENBOT_WIFI] sta=begin ssid=\"%s\" status=%d mode=%d ch=%d pass_len=%u softap=%d\n",
                ssid.c_str(), (int)beginStatus, (int)WiFi.getMode(),
                homeCh, (unsigned)pass.length(), gSoftApUp ? 1 : 0);
  Serial.flush();
  return true;
}

static void ensurePenBotSoftAp(const char *apSsid, bool withSta) {
  const bool apOk = gSoftApUp && (WiFi.getMode() & WIFI_AP) != 0 &&
                    WiFi.softAPIP() != IPAddress(0, 0, 0, 0);
  const bool staOk = !withSta || (WiFi.getMode() & WIFI_STA) != 0;
  if (apOk && staOk) return;
  // Need SoftAP and/or STA interface — startPenBotSoftAP upgrades to AP+STA
  // when withSta and not home-linked.
  startPenBotSoftAP(apSsid, withSta);
}

static void hidePairingQrOnHomeWifi() {
  if (!cmdQueue) return;
  RobotCommand cmd = {};
  cmd.targetPan = NECK_PAN_CENTER;
  cmd.targetTilt = NECK_TILT_CENTER;
  cmd.emotion = EMOTION_IDLE;
  cmd.mode = MODE_MANUAL;
  cmd.showPairingQr = false;
  cmd.flags = CMD_FLAG_EMOTION_ONLY;
  xQueueSend(cmdQueue, &cmd, 0);
}

static bool homeWifiConnected() {
  portENTER_CRITICAL(&gSavedWifiSsidMux);
  const bool connected = gHomeWifiConnected;
  portEXIT_CRITICAL(&gSavedWifiSsidMux);
  return connected;
}

struct StaInternetState {
  bool checked;
  bool available;
};

static StaInternetState getStaInternetState() {
  portENTER_CRITICAL(&gSavedWifiSsidMux);
  const StaInternetState state = {gStaInternetChecked, gStaInternetAvailable};
  portEXIT_CRITICAL(&gSavedWifiSsidMux);
  return state;
}

static void setStaInternetState(bool checked, bool available) {
  portENTER_CRITICAL(&gSavedWifiSsidMux);
  gStaInternetChecked = checked;
  gStaInternetAvailable = checked && available;
  portEXIT_CRITICAL(&gSavedWifiSsidMux);
}

static bool homeWifiInternetAvailable() {
  const StaInternetState internet = getStaInternetState();
  return homeWifiConnected() && internet.checked && internet.available;
}

static void setHomeWifiConnected(bool connected) {
  portENTER_CRITICAL(&gSavedWifiSsidMux);
  gHomeWifiConnected = connected;
  portEXIT_CRITICAL(&gSavedWifiSsidMux);
}

static bool httpProbeLooksOnline(int code) {
  // Many PH ISPs/captive portals rewrite generate_204 to 200/302 instead of 204.
  return code == 204 || code == 200 || code == 301 || code == 302 ||
         code == 303 || code == 307 || code == 308;
}

static void prepareStaInternetRoute() {
  WiFi.STA.setDefault();
  // Always force public DNS — SoftAP captive DNS / broken router DNS
  // commonly make house Wi-Fi look "up" with no Internet.
  WiFi.setDNS(IPAddress(8, 8, 8, 8), IPAddress(1, 1, 1, 1));
  WiFi.setSleep(false);
}

static bool probeStaInternet() {
  if (!homeWifiConnected()) return false;
  prepareStaInternetRoute();
  Serial.printf("[Core 0] Internet probe start ip=%s gw=%s dns=%s rssi=%d\n",
                homeStaIp().toString().c_str(),
                WiFi.gatewayIP().toString().c_str(),
                WiFi.dnsIP().toString().c_str(), WiFi.RSSI());

  // 1) Raw TCP to a public IP — proves L3 Internet without DNS/HTTP quirks.
  {
    WiFiClient tcp;
    tcp.setTimeout(2500);
    if (tcp.connect(IPAddress(1, 1, 1, 1), 80, 2500)) {
      tcp.stop();
      Serial.println("[Core 0] Internet probe OK via TCP 1.1.1.1:80");
      return true;
    }
    if (tcp.connect(IPAddress(8, 8, 8, 8), 53, 2500)) {
      tcp.stop();
      Serial.println("[Core 0] Internet probe OK via TCP 8.8.8.8:53");
      return true;
    }
  }

  // 2) DNS resolve — needed for Gemini/Groq even if generate_204 is blocked.
  {
    IPAddress resolved;
    if (WiFi.hostByName("one.one.one.one", resolved) &&
        resolved != IPAddress(0, 0, 0, 0)) {
      Serial.printf("[Core 0] Internet probe OK via DNS one.one.one.one -> %s\n",
                    resolved.toString().c_str());
      return true;
    }
    if (WiFi.hostByName("dns.google", resolved) &&
        resolved != IPAddress(0, 0, 0, 0)) {
      Serial.printf("[Core 0] Internet probe OK via DNS dns.google -> %s\n",
                    resolved.toString().c_str());
      return true;
    }
  }

  // 3) HTTP connectivity checks (accept common rewrite codes, not only 204).
  static const char *probeUrls[] = {
      "http://connectivitycheck.gstatic.com/generate_204",
      "http://cp.cloudflare.com/generate_204",
      "http://www.msftconnecttest.com/connecttest.txt"};
  for (const char *url : probeUrls) {
    WiFiClient client;
    HTTPClient http;
    http.setConnectTimeout(3500);
    http.setTimeout(3500);
    http.setReuse(false);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    if (!http.begin(client, url)) {
      Serial.printf("[Core 0] Internet probe could not initialize %s\n", url);
      continue;
    }
    const int result = http.GET();
    http.end();
    const bool available = httpProbeLooksOnline(result);
    Serial.printf("[Core 0] Internet probe HTTP %d (%s) at %s\n", result,
                  available ? "available" : "unavailable", url);
    if (available) return true;
  }
  Serial.println("[Core 0] Internet probe FAILED all methods");
  return false;
}

void drawStatusHud(uint8_t /*batteryPct*/, bool /*batteryOk*/ = true,
                   bool /*charging*/ = false) {
  // Battery HUD removed from the ST7789 face (pack SoC stays on IP5306 LEDs).
  // Wi-Fi glyph only when house STA is truly linked (never SoftAP-only / stale).
  if (homeWifiConnected() && homeStaIp() != IPAddress(0, 0, 0, 0)) {
    drawWifiIcon(220, 14, 0x07FF);
  }
}

// Centered 12-hour digital clock (shown for CLOCK_SHOW_MS after a time ask).
void renderDigitalClock(uint8_t batteryPct = 88, bool batteryOk = false, bool charging = false) {
  faceSprite.fillSprite(TFT_BLACK);
  char clockBuf[16];
  penbotFormatClock12(clockBuf, sizeof(clockBuf));
  faceSprite.setTextDatum(MC_DATUM);
  faceSprite.setTextColor(0x07FF, TFT_BLACK);  // neon cyan
  faceSprite.drawString(clockBuf, 120, 118, 4);
  faceSprite.setTextColor(0x7BEF, TFT_BLACK);  // dim slate
  faceSprite.drawString("TIME", 120, 158, 2);
  drawStatusHud(batteryPct, batteryOk, charging);
  faceSprite.pushSprite(0, 0);
}

// Truncate for ST7789 font-2 width (~11px/glyph at size 2 → ~20 chars).
static void spotifyFitLine(const char* src, char* dst, size_t dstLen, size_t maxChars) {
  if (!dst || dstLen == 0) return;
  if (!src || !src[0]) {
    dst[0] = 0;
    return;
  }
  size_t n = 0;
  while (src[n] && n + 1 < dstLen && n < maxChars) {
    dst[n] = src[n];
    n++;
  }
  if (src[n] && n >= 3 && n < dstLen) {
    dst[n - 1] = '.';
    dst[n - 2] = '.';
    dst[n - 3] = '.';
  }
  dst[n] = 0;
}

// Spotify-style now-playing card (voice "play …" → title/artist on ST7789).
void renderSpotifyNowPlaying(uint32_t tick, uint8_t batteryPct = 88, bool batteryOk = false,
                             bool charging = false) {
  faceSprite.fillSprite(TFT_BLACK);

  char title[48];
  char artist[40];
  portENTER_CRITICAL(&spotifyMux);
  strlcpy(title, gSpotifyTitle, sizeof(title));
  strlcpy(artist, gSpotifyArtist, sizeof(artist));
  portEXIT_CRITICAL(&spotifyMux);

  const uint16_t colGreen = 0x1DCA;  // Spotify #1DB954 → RGB565
  const uint16_t colDim = 0x7BEF;
  const uint16_t colMute = 0x4208;

  // Logo disc
  faceSprite.fillCircle(120, 52, 22, colGreen);
  faceSprite.fillCircle(120, 52, 16, TFT_BLACK);
  faceSprite.drawCircle(120, 52, 10, colGreen);
  faceSprite.drawCircle(120, 52, 6, colGreen);
  faceSprite.fillCircle(120, 52, 2, colGreen);

  faceSprite.setTextDatum(TC_DATUM);
  faceSprite.setTextColor(colGreen, TFT_BLACK);
  faceSprite.drawString("SPOTIFY", 120, 80, 2);
  faceSprite.setTextColor(colDim, TFT_BLACK);
  faceSprite.drawString("NOW PLAYING", 120, 100, 1);

  char line[28];
  spotifyFitLine(title, line, sizeof(line), 18);
  faceSprite.setTextColor(TFT_WHITE, TFT_BLACK);
  faceSprite.drawString(line[0] ? line : "Music", 120, 122, 2);

  spotifyFitLine(artist, line, sizeof(line), 20);
  faceSprite.setTextColor(colDim, TFT_BLACK);
  faceSprite.drawString(line[0] ? line : "Spotify", 120, 148, 2);

  // Equalizer bars
  const int16_t barBase = 200;
  const int16_t barW = 10;
  const int16_t gap = 8;
  const int16_t nBars = 7;
  const int16_t totalW = nBars * barW + (nBars - 1) * gap;
  const int16_t startX = (240 - totalW) / 2;
  for (int16_t i = 0; i < nBars; i++) {
    float phase = (float)tick * 0.18f + (float)i * 0.9f;
    int16_t h = 10 + (int16_t)((sinf(phase) * 0.5f + 0.5f) * 28.0f);
    if (h < 6) h = 6;
    if (h > 36) h = 36;
    int16_t x = startX + i * (barW + gap);
    int16_t y = barBase - h;
    uint16_t c = (i == 3) ? colGreen : ((i % 2) ? 0x06E0 : colMute);
    faceSprite.fillRoundRect(x, y, barW, h, 2, c);
  }

  drawStatusHud(batteryPct, batteryOk, charging);
  faceSprite.pushSprite(0, 0);
}

// After house Wi-Fi is up: route ESP32 outbound via STA, and share internet
// to phones still on PenBot-Setup SoftAP (NAPT).
static void enableStaInternetSharing() {
  if (!homeWifiConnected()) return;
  // Stop captive DNS so SoftAP clients use routed DNS; STA is the default
  // outbound path for Gemini/Groq/NTP.
  dnsServer.stop();
  prepareStaInternetRoute();
  WiFi.setAutoReconnect(true);
  bool naptOk = WiFi.AP.enableNAPT(true);
  gApInternetShared = naptOk;
  Serial.printf("[Core 0] House Wi-Fi %s  gw %s  dns=%s/%s  rssi %d  NAPT %s\n",
                WiFi.localIP().toString().c_str(), WiFi.gatewayIP().toString().c_str(),
                WiFi.dnsIP(0).toString().c_str(), WiFi.dnsIP(1).toString().c_str(),
                WiFi.RSSI(), naptOk ? "ON" : "FAIL");
  Serial.flush();
  startNtpIfNeeded();
}

// ============================================================================
// ST7789 240x240 SETUP & PAIRING QR CODE SCREEN (CLEAN, NO EMOJIS)
// ============================================================================
void renderPairingScreen(const char *qrText, const char *ssid,
                         const char *pass, const char *url,
                         uint8_t batteryPct = 88, bool batteryOk = false,
                         bool charging = false) {
  faceSprite.fillSprite(TFT_BLACK);

  // Clean Header banner
  faceSprite.setTextDatum(TC_DATUM);
  faceSprite.setTextColor(0x07FF, TFT_BLACK); // Neon cyan
  char titleBuf[48];
  snprintf(titleBuf, sizeof(titleBuf), "PenBot SETUP");
  faceSprite.drawString(titleBuf, 120, 12, 2);

  drawStatusHud(batteryPct, batteryOk, charging);

  // Generate QR code (Version 3: 29x29 matrix)
  QRCode qrcode;
  uint8_t qrcodeData[256];
  if (qrcode_initText(&qrcode, qrcodeData, 3, ECC_LOW, qrText) == 0) {
    const int moduleScale = 3;
    int qrSize = qrcode.size * moduleScale;
    int startX = (240 - qrSize) / 2;
    int startY = 38;

    // White quiet zone border
    faceSprite.fillRoundRect(startX - 8, startY - 8, qrSize + 16, qrSize + 16, 6,
                             TFT_WHITE);

    for (uint8_t y = 0; y < qrcode.size; y++) {
      for (uint8_t x = 0; x < qrcode.size; x++) {
        if (qrcode_getModule(&qrcode, x, y)) {
          faceSprite.fillRect(startX + x * moduleScale,
                              startY + y * moduleScale, moduleScale,
                              moduleScale, TFT_BLACK);
        }
      }
    }
  }

  // Connection Credentials (Clean text, no emojis)
  faceSprite.setTextDatum(TC_DATUM);
  faceSprite.setTextColor(0xFFE0, TFT_BLACK); // Warm Gold
  char buf[48];
  snprintf(buf, sizeof(buf), "SSID: %s", ssid);
  faceSprite.drawString(buf, 120, 144, 2);

  faceSprite.setTextColor(TFT_WHITE, TFT_BLACK);
  snprintf(buf, sizeof(buf), "PASS: %s", pass);
  faceSprite.drawString(buf, 120, 166, 2);

  faceSprite.setTextColor(0x07E0, TFT_BLACK); // Emerald
  snprintf(buf, sizeof(buf), "URL: %s", url);
  faceSprite.drawString(buf, 120, 188, 2);

  faceSprite.setTextColor(0x7BEF, TFT_BLACK); // Dim slate
  faceSprite.drawString("Scan QR to pair phone", 120, 218, 1);

  faceSprite.pushSprite(0, 0);
}

// ============================================================================
// PROCEDURAL 60FPS EYE RENDERER (PSRAM SPRITE BUFFER)
// ============================================================================
// Face geometry matches web-dashboard mobile/desktop canvas (240×240).
// Colors are the RGB565 equivalents of the dashboard hex values.
void renderProceduralEyes(EyeEmotion emotion, uint32_t tick,
                          uint8_t batteryPct = 88, int16_t lookX = 0,
                          bool batteryOk = false, bool charging = false) {
  faceSprite.fillSprite(TFT_BLACK);

  const uint16_t colCyan = 0x07FF;    // #00f2fe
  const uint16_t colHappy = 0x07E8;   // neon green #00FF55 (not dark emerald)
  const uint16_t colAngry = 0xF1EB;   // #f43f5e
  const uint16_t colThink = 0xFDE4;   // #fbbf24
  const uint16_t colSleep = 0x63B1;   // #64748b
  const uint16_t colDizzy = 0xEBDF;   // #e879f9

  int16_t breath = (emotion == EMOTION_SLEEP)
                       ? (int16_t)(sinf(tick * 0.05f) * 2.5f)
                       : (int16_t)(sinf(tick * 0.08f) * 4.0f);
  // Faster blink for idle / angry / thinking (~1.4s period @ 60FPS).
  bool isBlinking = (tick % 85) < 5;
  if (lookX > 24) lookX = 24;
  if (lookX < -24) lookX = -24;

  auto spiralEye = [&](int16_t cx, int16_t cy, float dir) {
    bool first = true;
    int16_t px = 0, py = 0;
    // Slightly coarser than web (0.15) so Core 1 stays near 60FPS on dizzy.
    for (float a = 0.0f; a < 3.14159265f * 5.5f; a += 0.22f) {
      float r = a * 2.2f;
      float angle = a + (tick * 0.18f * dir);
      int16_t x = cx + (int16_t)(cosf(angle) * r);
      int16_t y = cy + (int16_t)(sinf(angle) * r);
      if (!first) faceSprite.drawWideLine(px, py, x, y, 4.0f, colDizzy);
      first = false;
      px = x;
      py = y;
    }
  };

  if (emotion == EMOTION_DIZZY_PICKUP) {
    int16_t wobbleX = (int16_t)(sinf(tick * 0.22f) * 8.0f);
    spiralEye(70 + wobbleX, 120, 1.0f);
    spiralEye(170 - wobbleX, 120, -1.0f);
    drawStatusHud(batteryPct, batteryOk, charging);
    faceSprite.pushSprite(0, 0);
    return;
  }

  if (emotion == EMOTION_SCARED_CLIFF) {
    // Clean "> <" chevrons: ribbon strokes + round tips (no axis-offset fat ends).
    int16_t jitterX = (tick % 2 == 0) ? -3 : 3;
    int16_t jitterY = (tick % 3 == 0) ? -2 : 2;
    const float w = 11.0f;
    const int16_t r = 5;  // half of stroke — round caps, no square blobs
    auto strokeSeg = [&](int16_t x0, int16_t y0, int16_t x1, int16_t y1, bool cap0, bool cap1) {
      float dx = (float)(x1 - x0);
      float dy = (float)(y1 - y0);
      float len = sqrtf(dx * dx + dy * dy);
      if (len < 1.0f) return;
      float nx = (-dy / len) * (w * 0.5f);
      float ny = (dx / len) * (w * 0.5f);
      int16_t xs[4] = {(int16_t)lroundf((float)x0 + nx), (int16_t)lroundf((float)x0 - nx),
                       (int16_t)lroundf((float)x1 - nx), (int16_t)lroundf((float)x1 + nx)};
      int16_t ys[4] = {(int16_t)lroundf((float)y0 + ny), (int16_t)lroundf((float)y0 - ny),
                       (int16_t)lroundf((float)y1 - ny), (int16_t)lroundf((float)y1 + ny)};
      faceSprite.fillConvex(xs, ys, 4, colCyan);
      if (cap0) faceSprite.fillCircle(x0, y0, r, colCyan);
      if (cap1) faceSprite.fillCircle(x1, y1, r, colCyan);
    };
    // Left >  (same span as before: 46→92→46, y 94→120→146)
    const int16_t lx0 = 46 + jitterX, ly0 = 94 + jitterY;
    const int16_t lxt = 92 + jitterX, lyt = 120 + jitterY;
    const int16_t lx1 = 46 + jitterX, ly1 = 146 + jitterY;
    strokeSeg(lx0, ly0, lxt, lyt, true, false);
    strokeSeg(lxt, lyt, lx1, ly1, false, true);
    faceSprite.fillCircle(lxt, lyt, r, colCyan);  // clean inward tip join
    // Right <
    const int16_t rx0 = 194 - jitterX, ry0 = 94 - jitterY;
    const int16_t rxt = 148 - jitterX, ryt = 120 - jitterY;
    const int16_t rx1 = 194 - jitterX, ry1 = 146 - jitterY;
    strokeSeg(rx0, ry0, rxt, ryt, true, false);
    strokeSeg(rxt, ryt, rx1, ry1, false, true);
    faceSprite.fillCircle(rxt, ryt, r, colCyan);
    drawStatusHud(batteryPct, batteryOk, charging);
    faceSprite.pushSprite(0, 0);
    return;
  }

  if (emotion == EMOTION_THINKING) {
    // Faster big/small swap when head is centered (~1.5s @ 60FPS).
    // When panning, the bigger raised eye leads toward that side.
    int16_t breathOffset = (int16_t)(sinf(tick * 0.05f) * 2.0f);
    const bool switchPhase = ((tick / 90) % 2) == 0;
    bool leftBig;
    if (lookX <= -5) leftBig = true;       // head left → left eye big
    else if (lookX >= 5) leftBig = false;  // head right → right eye big
    else leftBig = !switchPhase;           // center: alternate smoothly
    const int16_t leftX = 38 + lookX;
    const int16_t rightX = 138 + lookX;
    const int16_t leftH = isBlinking ? 6 : (leftBig ? 62 : 36);
    const int16_t leftY =
        isBlinking ? 122 : ((leftBig ? 72 : 94) + breathOffset);
    const int16_t leftRadius = isBlinking ? 3 : (leftBig ? 16 : 12);
    const int16_t rightH = isBlinking ? 6 : (leftBig ? 36 : 62);
    const int16_t rightY =
        isBlinking ? 122 : ((leftBig ? 94 : 72) + breathOffset);
    const int16_t rightRadius = isBlinking ? 3 : (leftBig ? 12 : 16);
    faceSprite.fillRoundRect(leftX, leftY, 62, leftH, leftRadius, colThink);
    faceSprite.fillRoundRect(rightX, rightY, 62, rightH, rightRadius, colThink);
    drawStatusHud(batteryPct, batteryOk, charging);
    faceSprite.pushSprite(0, 0);
    return;
  }

  int16_t leftX = 38 + lookX;
  int16_t rightX = 138 + lookX;

  if (emotion == EMOTION_HAPPY) {
    // Neon ^ arcs spanning the same 64px width as default/idle eyes.
    int16_t archY = (isBlinking ? 122 : 124) + breath;
    if (isBlinking) {
      faceSprite.fillRoundRect(leftX, archY, 64, 6, 3, colHappy);
      faceSprite.fillRoundRect(rightX, archY, 64, 6, 3, colHappy);
    } else {
      // Chord ≈ 64px: r≈36 over ~150° keeps length unified with idle eyes.
      const int16_t cxL = leftX + 32;
      const int16_t cxR = rightX + 32;
      const int16_t cy = archY + 10;
      faceSprite.drawArc(cxL, cy, 28, 36, 195.0f, 345.0f, colHappy);
      faceSprite.drawArc(cxR, cy, 28, 36, 195.0f, 345.0f, colHappy);
    }
    drawStatusHud(batteryPct, batteryOk, charging);
    faceSprite.pushSprite(0, 0);
    return;
  }

  if (emotion == EMOTION_ANGRY) {
    if (isBlinking) {
      faceSprite.fillRoundRect(leftX, 122 + breath, 64, 6, 3, colAngry);
      faceSprite.fillRoundRect(rightX, 122 + breath, 64, 6, 3, colAngry);
    } else {
      const int16_t eyeH = 68;
      int16_t eyeY = 85 + breath;
      int16_t lxs[] = {
          (int16_t)(leftX + 10), (int16_t)(leftX + 64), (int16_t)(leftX + 64),
          (int16_t)(leftX + 48), (int16_t)(leftX + 16), (int16_t)(leftX), (int16_t)leftX};
      int16_t lys[] = {
          (int16_t)(eyeY + 4), (int16_t)(eyeY + 26), (int16_t)(eyeY + eyeH - 16),
          (int16_t)(eyeY + eyeH), (int16_t)(eyeY + eyeH), (int16_t)(eyeY + eyeH - 16),
          (int16_t)(eyeY + 14)};
      int16_t rxs[] = {
          (int16_t)rightX, (int16_t)(rightX + 54), (int16_t)(rightX + 64),
          (int16_t)(rightX + 64), (int16_t)(rightX + 48), (int16_t)(rightX + 16),
          (int16_t)rightX};
      int16_t rys[] = {
          (int16_t)(eyeY + 26), (int16_t)(eyeY + 4), (int16_t)(eyeY + 14),
          (int16_t)(eyeY + eyeH - 16), (int16_t)(eyeY + eyeH), (int16_t)(eyeY + eyeH),
          (int16_t)(eyeY + eyeH - 16)};
      faceSprite.fillConvex(lxs, lys, 7, colAngry);
      faceSprite.fillConvex(rxs, rys, 7, colAngry);
    }
    drawStatusHud(batteryPct, batteryOk, charging);
    faceSprite.pushSprite(0, 0);
    return;
  }

  uint16_t eyeColor = (emotion == EMOTION_SLEEP) ? colSleep : colCyan;
  int16_t eyeH = (isBlinking || emotion == EMOTION_SLEEP) ? 6 : 68;
  int16_t eyeY = ((isBlinking || emotion == EMOTION_SLEEP) ? 122 : 85) + breath;
  int16_t radius = (isBlinking || emotion == EMOTION_SLEEP) ? 3 : 16;
  faceSprite.fillRoundRect(leftX, eyeY, 64, eyeH, radius, eyeColor);
  faceSprite.fillRoundRect(rightX, eyeY, 64, eyeH, radius, eyeColor);

  if (emotion == EMOTION_SLEEP) {
    // Match web: drifting z/Z rising from the right eye.
    for (int i = 0; i < 3; i++) {
      float progress = fmodf((tick * 0.65f + i * 32.0f), 96.0f) / 96.0f;
      int16_t zx = (int16_t)(148 + i * 14 + sinf(progress * 6.2831853f + i) * 6.0f + progress * 22.0f);
      int16_t zy = (int16_t)(108 - progress * 68.0f);
      uint8_t shade = (uint8_t)(180 - progress * 120.0f);
      uint16_t zCol = ((shade & 0xF8) << 8) | ((shade & 0xFC) << 3) | (shade >> 3);
      faceSprite.setTextColor(zCol, TFT_BLACK);
      faceSprite.drawString((i == 0) ? "z" : "Z", zx, zy, (progress > 0.45f) ? 2 : 1);
    }
  }

  drawStatusHud(batteryPct, batteryOk, charging);
  faceSprite.pushSprite(0, 0);
}

static void bindHiZGpio(gpio_num_t pin, uint32_t mux, int func) {
  gpio_hold_dis(pin);
  gpio_config_t conf;
  memset(&conf, 0, sizeof(conf));
  conf.pin_bit_mask = (1ULL << (unsigned)pin);
  conf.mode = GPIO_MODE_INPUT;
  conf.pull_up_en = GPIO_PULLUP_DISABLE;
  conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
  conf.intr_type = GPIO_INTR_DISABLE;
  gpio_config(&conf);
  PIN_FUNC_SELECT(mux, func);
  PIN_INPUT_ENABLE(mux);
  PIN_PULLUP_DIS(mux);
  PIN_PULLDWN_DIS(mux);
  gpio_set_direction(pin, GPIO_MODE_INPUT);
  gpio_set_pull_mode(pin, GPIO_FLOATING);
  gpio_pullup_dis(pin);
  gpio_pulldown_dis(pin);
  esp_rom_gpio_connect_out_signal((uint32_t)pin, SIG_GPIO_OUT_IDX, false, false);
}

// GPIO 47 is SPICLK_P. Leave it high-Z so a leftover D0 Dupont is not driven.
static void releaseGpio47Spiclk() {
  bindHiZGpio(GPIO_NUM_47, IO_MUX_GPIO47_REG, FUNC_SPICLK_P_GPIO47);
}

static uint16_t readCliffAdcMedian(uint8_t pin) {
  analogSetPinAttenuation(pin, ADC_2_5db);
  const int n = 8;
  uint16_t s[16];
  for (int i = 0; i < n; i++) s[i] = (uint16_t)analogRead(pin);
  for (int i = 1; i < n; i++) {
    uint16_t x = s[i];
    int j = i - 1;
    while (j >= 0 && s[j] > x) {
      s[j + 1] = s[j];
      j--;
    }
    s[j + 1] = x;
  }
  return s[n / 2];
}

static uint16_t gBackA0DeskRef = CLIFF_BACK_REF_DEFAULT;
static bool gBackA0StuckHigh = false;

static uint16_t readBackCliffA0Median() {
  analogSetPinAttenuation(PIN_CLIFF_BACK_L, ADC_11db);
  const int n = 8;
  uint16_t s[8];
  for (int i = 0; i < n; i++) s[i] = (uint16_t)analogRead(PIN_CLIFF_BACK_L);
  for (int i = 1; i < n; i++) {
    uint16_t x = s[i];
    int j = i - 1;
    while (j >= 0 && s[j] > x) {
      s[j + 1] = s[j];
      j--;
    }
    s[j + 1] = x;
  }
  return s[n / 2];
}

static uint16_t readBackCliffA0State(bool frontOnDesk, uint16_t* rawOut) {
  // Back TCRT5000 A0 on GPIO 8 (ADC1_CH7), ADC_11db — continuous analog
  // voltage independent of the D0 comparator pot/LED. Auto-calibrated at boot.
  const uint16_t raw11 = readBackCliffA0Median();
  if (rawOut) *rawOut = raw11;
  const uint32_t now = millis();
  static uint32_t railSince = 0;
  static uint32_t offRailSince = 0;
  const bool onRail = raw11 >= (uint16_t)CLIFF_BACK_STUCK_HIGH;
  if (onRail && frontOnDesk) {
    offRailSince = 0;
    if (railSince == 0) railSince = now ? now : 1;
    if (!gBackA0StuckHigh &&
        (now - railSince) >= (uint32_t)CLIFF_BACK_STUCK_RUN_MS) {
      gBackA0StuckHigh = true;
      Serial.printf("[Cliff] BL A0 GPIO%d stuck at rail (%u) %lums while front=desk "
                    "-> back sensor ignored until it reads desk\n",
                    PIN_CLIFF_BACK_L, (unsigned)raw11,
                    (unsigned long)(now - railSince));
    }
  } else {
    railSince = 0;
  }
  if (gBackA0StuckHigh) {
    if (!onRail) {
      if (offRailSince == 0) offRailSince = now ? now : 1;
      if ((now - offRailSince) >= (uint32_t)CLIFF_BACK_FAULT_CLEAR_MS) {
        gBackA0StuckHigh = false;
        offRailSince = 0;
        Serial.printf("[Cliff] BL A0 GPIO%d recovered (%u) -> back sensor trusted\n",
                      PIN_CLIFF_BACK_L, (unsigned)raw11);
      }
    } else {
      offRailSince = 0;
    }
    if (gBackA0StuckHigh) return (uint16_t)CLIFF_BACK_SCALE_DESK;
  }
  uint16_t trip11 =
      (uint16_t)min((int)CLIFF_BACK_TRIP_CEIL,
                    (int)gBackA0DeskRef + (int)CLIFF_BACK_TRIP_DELTA);
  if (trip11 < (uint16_t)CLIFF_BACK_TRIP_FLOOR)
    trip11 = (uint16_t)CLIFF_BACK_TRIP_FLOOR;
  const uint16_t minAboveRef =
      (uint16_t)(gBackA0DeskRef + (uint16_t)CLIFF_BACK_TRIP_DELTA);
  if (trip11 < minAboveRef) trip11 = minAboveRef;
  const uint16_t clear11 =
      (trip11 > (uint16_t)CLIFF_BACK_CLEAR_HYST)
          ? (uint16_t)(trip11 - (uint16_t)CLIFF_BACK_CLEAR_HYST)
          : 0;
  static bool backWasAir = false;
  if (raw11 > trip11) {
    backWasAir = true;
  } else if (raw11 <= clear11) {
    backWasAir = false;
  }
  return backWasAir ? (uint16_t)CLIFF_AIR_MM : (uint16_t)CLIFF_BACK_SCALE_DESK;
}

static void bindFrontCliffGpio() {
  // Keep Arduino periman ADC routing intact — do NOT call gpio_config(FUNC_GPIO).
  gpio_hold_dis((gpio_num_t)PIN_CLIFF_FRONT_R);
  pinMode(PIN_CLIFF_FRONT_R, INPUT);
  gpio_pullup_dis((gpio_num_t)PIN_CLIFF_FRONT_R);
  gpio_pulldown_dis((gpio_num_t)PIN_CLIFF_FRONT_R);
  analogSetPinAttenuation(PIN_CLIFF_FRONT_R, ADC_2_5db);
}

static void bindBackCliffGpio() {
  CLEAR_PERI_REG_MASK(USB_SERIAL_JTAG_CONF0_REG,
                      USB_SERIAL_JTAG_USB_JTAG_BRIDGE_EN);
  bindHiZGpio(GPIO_NUM_41, IO_MUX_GPIO41_REG, FUNC_MTDI_GPIO41);
  // GPIO 8 A0 auto-calibrated ADC_11db (independent of D0 pot/LED).
  gpio_hold_dis((gpio_num_t)PIN_CLIFF_BACK_L);
  pinMode(PIN_CLIFF_BACK_L, INPUT);
  gpio_pullup_dis((gpio_num_t)PIN_CLIFF_BACK_L);
  gpio_pulldown_dis((gpio_num_t)PIN_CLIFF_BACK_L);
  analogSetPinAttenuation(PIN_CLIFF_BACK_L, ADC_11db);
}

// ============================================================================
// CORE 1 TASK: REAL-TIME SAFETY, KINEMATICS & 60FPS TFT EYES
// ============================================================================
void TaskCore1Hardware(void *pvParameters) {
  (void)pvParameters;
  Serial.println("[Core 1] Starting Hardware Init..."); Serial.flush();

  // Keep brownout ISR off for the life of Core 1 — servo inrush on pack can
  // trip the detector even after setup() cleared it.
  disableBrownoutDetector();
  // Re-assert motor hold before the boot splash (can take several seconds).
  holdMotorsOff();

  const bool packBoot = !penbotUsbRail();
  if (packBoot) {
    // Cold pack: BLK=0 + no eye SPI until SoftAP RF cal finishes. Stacking
    // eyes with WiFi.mode() on empty caps is "battery not powering ESP32".
    ledcWrite(PIN_TFT_BLK, 0);
    faceSprite.setPanelSleep(true);
    vTaskDelay(pdMS_TO_TICKS(250));
  }
  playWelcomeBootAnimation();

  if (packBoot) {
    ledcWrite(PIN_TFT_BLK, 0);
    // Let Core 0 start SoftAP while we stay dark (no PSRAM→SPI).
    if (displayReadySemaphore) xSemaphoreGive(displayReadySemaphore);
    Serial.println("[Core 1] Pack: dark SoftAP window (BLK=0, no eyes yet)...");
    Serial.flush();
    const uint32_t netWaitStart = millis();
    uint32_t netTick = 0;
    while (!networkReady && (int32_t)(millis() - netWaitStart) < 8000) {
      if ((netTick % 5u) == 0u) disableBrownoutDetector();
      netTick++;
      vTaskDelay(pdMS_TO_TICKS(50));
    }
    // Caps refill after RF; then first eyes at boot floor (still dim).
    vTaskDelay(pdMS_TO_TICKS(350));
    faceSprite.setPanelSleep(false);
    vTaskDelay(pdMS_TO_TICKS(80));
    renderProceduralEyes(EMOTION_IDLE, 0, 0, 0, false, false);
    ledcWrite(PIN_TFT_BLK, TFT_BLK_DUTY_BOOT_PACK);
    Serial.println("[Core 1] Pack: SoftAP up — eyes on.");
    Serial.flush();
  } else {
    faceSprite.setPanelSleep(false);
    renderProceduralEyes(EMOTION_IDLE, 0, 0, 0, false, false);
    ledcWrite(PIN_TFT_BLK, TFT_BLK_DUTY_USB);
    if (displayReadySemaphore) xSemaphoreGive(displayReadySemaphore);
  }
  const uint32_t packSettleUntil =
      packBoot ? (millis() + (uint32_t)BOOT_PACK_SETTLE_MS) : 0;

  // 1. Dual diagonal cliff IR (1-by-1 bring-up after network).
  releaseGpio47Spiclk();
  analogReadResolution(12);
  analogSetAttenuation(ADC_2_5db);
  bindFrontCliffGpio();
  bindBackCliffGpio();
  if (PIN_CHARGE_SENSE >= 0) {
    pinMode(PIN_CHARGE_SENSE, INPUT_PULLUP);
  }
  {
    uint32_t sumF = 0;
    uint32_t sumB = 0;
    for (int i = 0; i < CLIFF_CAL_SAMPLES; i++) {
      sumF += readCliffAdcMedian(PIN_CLIFF_FRONT_R);
      sumB += readBackCliffA0Median();
      vTaskDelay(pdMS_TO_TICKS(4));
    }
    const uint16_t avgF = (uint16_t)(sumF / (uint32_t)CLIFF_CAL_SAMPLES);
    const uint16_t avgB = (uint16_t)(sumB / (uint32_t)CLIFF_CAL_SAMPLES);
    gBackA0DeskRef = (avgB <= (uint16_t)CLIFF_BACK_REF_MAX)
                         ? avgB
                         : (uint16_t)CLIFF_BACK_REF_DEFAULT;
    if (gBackA0DeskRef < (uint16_t)CLIFF_BACK_REF_MIN)
      gBackA0DeskRef = (uint16_t)CLIFF_BACK_REF_DEFAULT;
    gBackA0StuckHigh = (avgF <= (uint16_t)CLIFF_ADC_DESK_MAX) &&
                       (avgB >= (uint16_t)CLIFF_BACK_STUCK_HIGH);
    Serial.printf(
        "[Core 1] Cliff ADC desk: RF GPIO%d=%u  BL A0 GPIO%d=%u ref=%u%s\n",
        PIN_CLIFF_FRONT_R, (unsigned)avgF, PIN_CLIFF_BACK_L, (unsigned)avgB,
        (unsigned)gBackA0DeskRef,
        gBackA0StuckHigh ? " (STUCK-HIGH suppressed until desk seen)" : "");
  }
#if PIN_BATTERY_ADC >= 0
  analogReadResolution(12);
  analogSetPinAttenuation(PIN_BATTERY_ADC, ADC_11db);
  Serial.printf(
      "[Core 1] Battery ADC GPIO %d (%dk/%dk divider → ×%u).\n",
      PIN_BATTERY_ADC, BATTERY_DIVIDER_TOP_KOHM, BATTERY_DIVIDER_BOT_KOHM,
      (unsigned)((BATTERY_DIVIDER_TOP_KOHM + BATTERY_DIVIDER_BOT_KOHM) /
                 BATTERY_DIVIDER_BOT_KOHM));
#endif
  Serial.flush();
  if (packBoot) vTaskDelay(pdMS_TO_TICKS(80));

  // 2. Capacitive touch: brass head frame on GPIO 2 (after network is up).
  // touchSetConfig MUST run before the first touchRead().
  touchSetConfig((uint32_t)TOUCH_CHG_TIMES, TOUCH_VOLT_LIM_L_0V5,
                 TOUCH_VOLT_LIM_H_2V2);
  vTaskDelay(pdMS_TO_TICKS(TOUCH_SETTLE_MS));
  uint32_t touchBaselineSum = 0;
  for (int i = 0; i < TOUCH_BASELINE_SAMPLES; i++) {
    uint32_t s = 0;
    for (int k = 0; k < TOUCH_SAMPLES_PER_POLL; k++) {
      s += (uint32_t)touchRead(PIN_TOUCH_PAD);
    }
    touchBaselineSum += s / (uint32_t)TOUCH_SAMPLES_PER_POLL;
    vTaskDelay(pdMS_TO_TICKS(8));
  }
  uint32_t touchRestEma =
      touchBaselineSum / (uint32_t)TOUCH_BASELINE_SAMPLES;
  if (touchRestEma < 1u) touchRestEma = 1u;
  const uint32_t touchPctFloor =
      (touchRestEma * (uint32_t)TOUCH_DELTA_PCT_NUM) /
      (uint32_t)TOUCH_DELTA_PCT_DEN;
  Serial.printf(
      "[Core 1] Touch GPIO %d finger-only restEMA=%lu needRise>=%u AND >=%lu%% "
      "chg=%u\n",
      PIN_TOUCH_PAD, (unsigned long)touchRestEma,
      (unsigned)TOUCH_DELTA_COUNTS, (unsigned long)touchPctFloor,
      (unsigned)TOUCH_CHG_TIMES);
  Serial.flush();
  if (packBoot) vTaskDelay(pdMS_TO_TICKS(80));

  // 3. Body ultrasonic (head laser removed). Clear ROM JTAG pull-up on GPIO 42.
  pinMode(PIN_USONIC_TRIG, OUTPUT);
  digitalWrite(PIN_USONIC_TRIG, LOW);
  pinMode(PIN_USONIC_ECHO, INPUT);
  gpio_pullup_dis((gpio_num_t)PIN_USONIC_ECHO);
  gpio_pulldown_dis((gpio_num_t)PIN_USONIC_ECHO);
  Serial.println("[Core 1] Head laser removed — body ultrasonic only.");
  Serial.flush();
  if (packBoot) vTaskDelay(pdMS_TO_TICKS(80));

  // 4. Motors (STBY held off — <2uA sleep until wheels actually move on-demand).
  // Attach motor LEDC channels deterministically here (Timer 1, Ch 1-4) BEFORE
  // ESP32Servo claims Timer 3 (Ch 6-7) so BIN2 (Ch 4) never collides with neck PWM.
  holdMotorsOff();
  motorPwmAttach();
  digitalWrite(PIN_MOT_STBY, LOW);
  Serial.printf(
      "[Core 1] DRV8833 ready (AIN1=%d AIN2=%d BIN1=%d BIN2=%d STBY=%d, "
      "LEDC %dHz maxDuty=%d%% breakaway=%d%% invL=%d invR=%d).\n",
      PIN_MOT_AIN1, PIN_MOT_AIN2, PIN_MOT_BIN1, PIN_MOT_BIN2, PIN_MOT_STBY,
      (int)MOT_PWM_HZ, (int)WHEEL_POWER_PCT_BAT, (int)WHEEL_BREAKAWAY_PCT,
      MOT_INVERT_LEFT, MOT_INVERT_RIGHT);
  Serial.flush();
  if (packBoot) vTaskDelay(pdMS_TO_TICKS(80));

  // 5. Neck servo (attached last after settle).
  ESP32PWM::allocateTimer(3); // Timer 3 (LEDC Ch 6-7); avoids Timer 0 (BLK Ch 0) & Timer 1 (motors Ch 1-4)
  servoNeckPan.setPeriodHertz(50);
  bool neckAttached = false;
  const uint32_t neckReadyAt =
      packBoot ? (millis() + (uint32_t)BOOT_PACK_NECK_DELAY_MS) : millis();
  if (!packBoot) {
    servoNeckPan.attach(PIN_SERVO_NECK_PAN, NECK_SERVO_MIN_US, NECK_SERVO_MAX_US);
    neckAttached = true;
    servoNeckPan.write(NECK_PAN_CENTER);
  } else {
    pinMode(PIN_SERVO_NECK_PAN, OUTPUT);
    digitalWrite(PIN_SERVO_NECK_PAN, LOW);
    Serial.println("[Core 1] Pack boot — neck PWM deferred.");
    Serial.flush();
  }

  float smoothPan = NECK_PAN_CENTER;
  RobotCommand activeCmd = {
      0,           0,    NECK_PAN_CENTER, NECK_TILT_CENTER, EMOTION_IDLE,
      MODE_MANUAL, false, false};
  uint32_t frameTick = 0;
  uint32_t cliffReverseUntil = 0; // also used as cliff escape deadline
  int8_t cliffEscapeDir = 0;     // -1 = reverse (front-R), +1 = forward (back-L)
  uint32_t cliffEdgeSince = 0;
  uint32_t wallScareUntil = 0;
  uint32_t cliffHighSince = 0;
  uint32_t touchHighSince = 0;
  uint32_t touchHappyUntil = 0;
  uint32_t touchPanUntil = 0;
  uint32_t touchSpinUntil = 0;
  bool touchSpinUsed = false;
  uint32_t lastTouchTapMs = 0;
  uint32_t emoReactUntil = 0;
  uint32_t lastMotionCmdMs = 0;
  uint32_t lastUserActivityMs = millis();
  uint32_t lastEyePushMs = 0;
  uint32_t neckSettledSince = 0;
  const uint32_t companionArmAt =
      millis() + (uint32_t)BOOT_COMPANION_ARM_MS;
  uint32_t nextIdleActionMs =
      companionArmAt + 1500u;
  uint32_t scareSinceMs = 0;
  uint32_t idleActionUntil = 0;
  uint32_t userEmotionUntil = 0;
  uint32_t voiceMoveUntil = 0;
  uint32_t voiceListenUntil = 0;
  // Runs until the emotion cue that just started has finished playing, so the
  // wheels/servo wait for the sound instead of moving underneath it.
  uint32_t cueMotionHoldUntil = 0;
  uint32_t sleepGateUntil = 0; // after a nap, require a fresh idle period
  uint32_t sulkReverseUntil = 0;
  uint8_t idleAction = 0; // 0 none, 1 wiggle, 2 think, 3 sleep, 4-12 moves
  int8_t idleWiggleDir = 1;
  int8_t idleFidgetL = 0;
  int8_t idleFidgetR = 0;
  // Wheel burst patterns (pairs flip next time):
  // 0 both-fwd ↔ 1 both-rev | 2 L-fwd ↔ 3 R-fwd | 4 L-rev ↔ 5 R-rev
  int8_t idleFidgetPat = -1;
  bool idleFidgetFlipNext = false;
  // Smart nav: 0=roam, 1=scan settle, 2=decide, 3=turn, 4=escape reverse, 5=creep
  uint8_t snPhase = 0;
  uint8_t snSector = 0; // 0=left 1=center 2=right during scan
  uint16_t snDist[3] = {2000, 2000, 2000};
  uint32_t snPhaseUntil = 0;
  uint32_t snNextScanMs = 0;
  bool angryLatched = false;
  bool wasPickedUp = false;
  bool touchPrev = false;
  uint8_t touchConfirmCount = 0;
  uint8_t touchReleaseCount = 0;
  uint32_t touchSteadySince = 0;
  uint32_t touchLastRaw = 0;
  uint16_t usonicMm = 2000;
  uint16_t lastGoodUsonicMm = 0;
  uint32_t lastUsonicGoodMs = 0;
  int8_t autoWheelL = 0;
  int8_t autoWheelR = 0;
  float smoothWheelL = 0.0f;
  float smoothWheelR = 0.0f;
  uint8_t batteryPct = 0;
  uint32_t batteryMv = 0;
  bool batteryValid = false;   // no ADC → HUD shows --%
  bool batteryCharging = false;
  bool wifiDrivePowerCut = false;
  bool cpuDriveCut = false;
  uint8_t backlightDuty = packBoot ? TFT_BLK_DUTY_BOOT_PACK : TFT_BLK_DUTY_USB;

  auto onUsbPower = []() -> bool { return penbotUsbRail(); };

  // After wheels/neck/audio on pack: do not climb BLK until this deadline.
  uint32_t blkRaiseHoldUntil = 0;
  auto noteBlkRaiseHold = [&](uint32_t ms) {
    const uint32_t until = millis() + ms;
    if ((int32_t)(until - blkRaiseHoldUntil) > 0) blkRaiseHoldUntil = until;
  };

  auto setBacklightDuty = [&](uint8_t duty, bool actionCtx = true) {
    (void)actionCtx;
    // Pack hard lock (1.3.90): BLK is *always* TFT_BLK_DUTY_BAT after eyes-on.
    // Never raise, never dip to 0 in the live loop — 0→4 / 4→N looks like the
    // "sudden brightness" flash that precedes an IP5306 reboot.
    if (!penbotUsbRail()) {
      duty = (uint8_t)TFT_BLK_DUTY_BAT;
      if (duty == backlightDuty) return;
      backlightDuty = duty;
      ledcWrite(PIN_TFT_BLK, backlightDuty);
      return;
    }
    if (duty == backlightDuty) return;
    backlightDuty = duty;
    ledcWrite(PIN_TFT_BLK, backlightDuty);
  };

  auto attachNeck = [&]() {
    if (neckAttached) return;
    // On-demand neck power: never attach while caps are recharging, Wi-Fi is
    // joining, wheels are active, or audio/cues are pending/playing.
    if (!networkReady || gWifiConnecting || gWheelsActiveNow ||
        (!penbotUsbRail() && capRechargingNow()) || penbotAudioHold() ||
        penbotEarBusy() || penbotCuePending()) return;
    if ((int32_t)(millis() - neckReadyAt) < 0) return;
    servoNeckPan.attach(PIN_SERVO_NECK_PAN, NECK_SERVO_MIN_US, NECK_SERVO_MAX_US);
    servoNeckPan.write((int)lroundf(smoothPan));
    neckAttached = true;
    gNeckActiveNow = true;
    Serial.println("[Core 1] Neck servo attached on-demand.");
  };

  auto releaseNeck = [&]() {
    if (!neckAttached) return;
    servoNeckPan.detach();
    pinMode(PIN_SERVO_NECK_PAN, OUTPUT);
    digitalWrite(PIN_SERVO_NECK_PAN, LOW); // 0 mA hold current when idle
    neckAttached = false;
    gNeckActiveNow = false;
    motorPwmReclaim();
    if (!penbotUsbRail()) {
      noteCapRechargeWindow(500u);
      noteBlkRaiseHold(TFT_BLK_RAISE_HOLD_MS);
    }
  };

  auto setWifiDriveLoad = [&](bool drivingBat) {
    // Pack: MIN_MODEM (not MAX) so IP5306 5V load stays above the 45–70 mA
    // auto-off floor. Cache to avoid 60Hz IDF IPC.
    static int lastQdbm = -1;
    static int lastPs = -1;
    const bool usb = penbotUsbRail();
    const int wantPs = (int)WIFI_PS_NONE;  // pack keep-alive > modem sleep savings
    const bool joinPowerRequired =
        gWifiConnecting || (!drivingBat && wifiJoinRadioPowerRequired());
    // While house Wi-Fi is linked, ignore neck/drive TX cuts — SoftAP+STA
    // needs a stable floor through web RC, voice, and AI.
    int wantQdbm =
        usb ? WIFI_TX_USB_QDBM
            : (joinPowerRequired
                   ? WIFI_TX_JOIN_QDBM
                   : (gHomeWifiConnected
                          ? WIFI_TX_HOLD_QDBM
                          : (gNeckPowerShedNow
                                 ? WIFI_TX_NECK_BAT_QDBM
                                 : (drivingBat ? WIFI_TX_DRIVE_BAT_QDBM
                                               : WIFI_TX_IDLE_QDBM))));
    if (!usb && gHomeWifiConnected && wantQdbm < WIFI_TX_HOLD_QDBM) {
      wantQdbm = WIFI_TX_HOLD_QDBM;
    }
    if (wantPs != lastPs) {
      esp_wifi_set_ps((wifi_ps_type_t)wantPs);
      lastPs = wantPs;
    }
    if (wantQdbm != lastQdbm) {
      esp_wifi_set_max_tx_power((int8_t)wantQdbm);
      lastQdbm = wantQdbm;
    }
    wifiDrivePowerCut = drivingBat;
  };

  auto setCpuDriveLoad = [&](bool drivingBat) {
    // Keep CPU frequency fixed after setup() to avoid SPI/I2S/LEDC clock glitches.
    (void)drivingBat;
    cpuDriveCut = !penbotUsbRail();
  };

  auto setMotorEnable = [](bool on) {
    digitalWrite(PIN_MOT_STBY, on ? HIGH : LOW);
  };

  // Continuous high-floor LEDC — duty magnitude → PWM%; breakaway floor moves N20s.

  int holdDutyL = 0;
  int holdDutyR = 0;

  auto mixToSignedDuty = [](int8_t mix, int powerPct, int minTravelPct) -> int {
    if (mix == 0) return 0;
    const int stick = constrain(abs((int)mix), 1, 100);
    int travelPct = (stick * constrain(powerPct, 1, 100)) / 100;
    if (travelPct < minTravelPct) travelPct = minTravelPct;
    if (travelPct > 100) travelPct = 100;
    int duty = (travelPct * MOT_PWM_MAX) / 100;
    if (duty < 1) duty = 1;
    return (mix > 0) ? duty : -duty;
  };

  // How long a continuous wheel may run to complete `revs` turns at travel%.
  // Example: 2.0 revs @ 30% of ~55 RPM ≈ 7270 ms max per auto action.
  auto msForWheelRevs = [&](float revs, int travelPct) -> uint32_t {
    travelPct = constrain(travelPct, 1, 100);
    const float rpm =
        (float)WHEEL_SERVO_FULL_RPM * (float)travelPct / 100.0f;
    if (rpm < 1.0f) return 200;
    const uint32_t ms = (uint32_t)lroundf(revs * 60000.0f / rpm);
    // Soft nibbles only — never long wild spins (2-rev is absolute ceiling).
    const uint32_t maxMs = (uint32_t)lroundf(WHEEL_AUTO_MAX_REVS * 60000.0f /
                                             max(rpm, 1.0f));
    const uint32_t softCap = (maxMs < 2500u) ? maxMs : 2500u;
    return constrain(ms, 80u, softCap);
  };
  auto travelPctForMix = [&](int8_t mix) -> int {
    const int stick = constrain(abs((int)mix), 1, (int)WHEEL_AUTO_MAX_MIX);
    int pct = (stick * (int)WHEEL_AUTO_POWER_PCT) / 100;
    if (pct < 1) pct = 1;
    if (pct > (int)WHEEL_AUTO_MAX_TRAVEL_PCT) pct = (int)WHEEL_AUTO_MAX_TRAVEL_PCT;
    return pct;
  };
  // Tiny nibble duration (~0.12–0.35 turn). 2.0 revs is only the hard cap.
  auto msForAutoWheelAction = [&](int8_t mix) -> uint32_t {
    const float revs =
        WHEEL_AUTO_NIBBLE_REVS_MIN +
        (float)(esp_random() % 1001) / 1000.0f *
            (WHEEL_AUTO_NIBBLE_REVS_MAX - WHEEL_AUTO_NIBBLE_REVS_MIN);
    int pct = travelPctForMix(mix);
    if (pct < 8) pct = 8;
    if (pct > (int)WHEEL_AUTO_MAX_TRAVEL_PCT) pct = (int)WHEEL_AUTO_MAX_TRAVEL_PCT;
    // Prefer short fixed bursts; rev estimate only caps wild overshoot.
    const uint32_t softMs =
        (uint32_t)IDLE_FIDGET_MS_MIN +
        (esp_random() %
         (uint32_t)(IDLE_FIDGET_MS_MAX - IDLE_FIDGET_MS_MIN + 1));
    const uint32_t revMs = msForWheelRevs(revs, pct);
    return min(softMs, revMs);
  };

  // Matched reverse: both halves on INx2 PWM only (never forward leg).
  // Pack escape must stay soft — dual reverse was the bump→brownout path.
  auto writeEqualReverseDuty = [&](int travelPct, bool staggerRight) {
    if (!penbotUsbRail() && travelPct > (int)WHEEL_ESCAPE_TRAVEL_PCT_BAT) {
      travelPct = (int)WHEEL_ESCAPE_TRAVEL_PCT_BAT;
    }
    travelPct = constrain(travelPct, 1, 70);
    int dutyL = (travelPct * MOT_PWM_MAX) / 100;
    int dutyR = (dutyL * (int)WHEEL_R_REV_MATCH_PCT) / 100;
    dutyR = constrain(dutyR, 0, MOT_PWM_MAX);
    if (dutyL < 1) dutyL = 1;
    if (dutyR < 1) dutyR = 1;
    if (!penbotUsbRail()) {
      setBacklightDuty(TFT_BLK_DUTY_DRIVE_BAT);
      noteBlkRaiseHold(TFT_BLK_RAISE_HOLD_MS);
      releaseNeck();
      noteCapRechargeWindow(200u);
    }
    gWheelsActiveNow = true;
    setMotorEnable(true);
    holdDutyL = MOT_INVERT_LEFT ? dutyL : -dutyL;
    holdDutyR = staggerRight ? 0 : (MOT_INVERT_RIGHT ? dutyR : -dutyR);
    // Escape carries its own floor/cap (WHEEL_ESCAPE_TRAVEL_PCT_BAT). Start
    // stagger comes from the caller's staggerRight window — no blocking delay
    // here (a 40 ms delay every frame slowed the whole sensor loop to ~18 Hz).
    writeMotorPair(PIN_MOT_AIN1, PIN_MOT_AIN2, holdDutyL, true);
    writeMotorPair(PIN_MOT_BIN1, PIN_MOT_BIN2, holdDutyR, true);
  };

  auto writeStopMotors = [&]() {
    const bool wasActive = gWheelsActiveNow;
    holdDutyL = 0;
    holdDutyR = 0;
    writeMotorPair(PIN_MOT_AIN1, PIN_MOT_AIN2, 0);
    writeMotorPair(PIN_MOT_BIN1, PIN_MOT_BIN2, 0);
    setMotorEnable(false);
    gWheelsActiveNow = false;
    if (wasActive && !penbotUsbRail()) {
      noteCapRechargeWindow(700u);
      noteBlkRaiseHold(TFT_BLK_RAISE_HOLD_MS);
    }
  };

  // Soft dual-wheel DRV8833 drive: ease + stagger on pack to limit 1S sag.
  // equalRevLock: obstacle/scare — both wheels reverse identically (no yaw).
  // softAutoReverse=false: auto dual-reverse uses the normal auto floor
  // instead of the soft (sub-breakaway) escape pulse — for idle fidgets.
  auto setWheels = [&](int8_t leftMix, int8_t rightMix, bool manualDrive,
                       bool equalRevLock, bool softAutoReverse = true) {
    static float softScaleL = 0.0f;
    static float softScaleR = 0.0f;
    static float softRevTravel = 0.0f;
    static uint32_t dualStaggerUntil = 0;
    static bool dualWasActive = false;
    static int8_t prevDirL = 0;
    static int8_t prevDirR = 0;
    static uint32_t coastUntilMs = 0;
    static uint32_t dualDriveSinceMs = 0;
    static uint32_t sustainCoastUntilMs = 0;
    static uint32_t nextSustainCoastMs = 0;
    static bool wasDrivingBat = false;

    const bool usb = penbotUsbRail();
    // Hard exclusivity: amp/mic/cue own the rail → wheels stay off (cliff escape
    // may abort a cue first in the dispatch path). Never stack N20 + MAX98357A.
    if (penbotAudioHold() || penbotCueHold() ||
        (!usb && !equalRevLock && !gWheelsActiveNow && capRechargingNow())) {
      leftMix = 0;
      rightMix = 0;
    }
    // Servo vs wheels: shed neck before any non-zero drive.
    if ((leftMix != 0 || rightMix != 0) && neckAttached) {
      releaseNeck();
    }
    leftMix = (int8_t)constrain((int)leftMix, -100, 100);
    rightMix = (int8_t)constrain((int)rightMix, -100, 100);
    // Pack web RC: cap stick so long pedal holds don't peg VM at stall heat.
    if (!usb && manualDrive && !equalRevLock) {
      const int cap = (int)WHEEL_MANUAL_MIX_CAP_BAT;
      leftMix = (int8_t)constrain((int)leftMix, -cap, cap);
      rightMix = (int8_t)constrain((int)rightMix, -cap, cap);
    }
    const float ease = usb ? WHEEL_EASE_USB
                           : (manualDrive ? WHEEL_EASE_MANUAL_BAT : WHEEL_EASE_BAT);
    const float easeSafe = usb ? WHEEL_EASE_USB : WHEEL_EASE_SAFE;

    // Never overlap motor inrush with Wi-Fi association RF burst on battery.
    // Manual stick drive still runs so the web RC is not dead during SoftAP/STA.
    if (!usb && gWifiConnecting && !equalRevLock && !manualDrive) {
      leftMix = 0;
      rightMix = 0;
    }

    // Brief coast when reversing a spinning motor so DRV8833 never plugs 2x stall current.
    // Skip on equal-rev scare — the 80ms coast was eating the whole danger-zone pulse.
    const int8_t reqDirL = (leftMix > 0) ? 1 : ((leftMix < 0) ? -1 : 0);
    const int8_t reqDirR = (rightMix > 0) ? 1 : ((rightMix < 0) ? -1 : 0);
    if (!equalRevLock &&
        ((reqDirL != 0 && prevDirL != 0 && reqDirL != prevDirL) ||
         (reqDirR != 0 && prevDirR != 0 && reqDirR != prevDirR))) {
      const bool dualPlug = (reqDirL != 0 && reqDirR != 0);
      const uint32_t plugMs =
          usb ? (uint32_t)WHEEL_PLUG_COAST_MS_USB
              : (dualPlug ? (uint32_t)WHEEL_PLUG_COAST_DUAL_MS_BAT
                          : (uint32_t)WHEEL_PLUG_COAST_MS_BAT);
      coastUntilMs = millis() + plugMs;
      softScaleL = 0.0f;
      softScaleR = 0.0f;
      softRevTravel = 0.0f;
      dualWasActive = false;
    }
    if ((int32_t)(millis() - coastUntilMs) < 0) {
      writeStopMotors();
      smoothWheelL = 0.0f;
      smoothWheelR = 0.0f;
      prevDirL = 0;
      prevDirR = 0;
      return;
    }
    prevDirL = reqDirL;
    prevDirR = reqDirR;

    if (equalRevLock) {
      const int8_t rev =
          (int8_t)(-min((int)WALL_REV_SPEED, (int)WHEEL_AUTO_MAX_MIX));
      leftMix = rev;
      rightMix = rev;
      if (!dualWasActive) {
        dualStaggerUntil = millis() + (usb ? 0u : (uint32_t)WHEEL_STAGGER_SAFE_MS);
      }
      dualWasActive = true;
      const bool eqStaggerR =
          !usb && (int32_t)(millis() - dualStaggerUntil) < 0;
      softRevTravel =
          easeValue(softRevTravel, (float)WHEEL_AUTO_REV_TRAVEL_PCT, easeSafe);
      if (softRevTravel < 12.0f) softRevTravel = 12.0f;
      softScaleL = softScaleR = 1.0f;
      smoothWheelL = (float)leftMix;
      smoothWheelR = (float)rightMix;
      disableBrownoutDetector();
      setWifiDriveLoad(!usb);
      setCpuDriveLoad(!usb);
      writeEqualReverseDuty(max(12, (int)lroundf(softRevTravel)), eqStaggerR);
      return;
    }

    if (!manualDrive) {
      // Autonomy never leaves one wheel stopped. A locked wheel gets dragged
      // and strips the gearbox. Both forward, both reverse, or equal opposite.
      leftMix = (int8_t)constrain((int)leftMix, -WHEEL_AUTO_MAX_MIX,
                                  WHEEL_AUTO_MAX_MIX);
      rightMix = (int8_t)constrain((int)rightMix, -WHEEL_AUTO_MAX_MIX,
                                   WHEEL_AUTO_MAX_MIX);
      if (leftMix == 0 && rightMix != 0) leftMix = (int8_t)(-rightMix);
      else if (rightMix == 0 && leftMix != 0) rightMix = (int8_t)(-leftMix);
      if (leftMix != 0 && rightMix != 0) {
        const int mag = max(abs((int)leftMix), abs((int)rightMix));
        leftMix = (int8_t)((leftMix > 0) ? mag : -mag);
        rightMix = (int8_t)((rightMix > 0) ? mag : -mag);
      }
      // Purposeful dual reverse (scare/roam-back): matched REV together.
      if (softAutoReverse && leftMix < 0 && rightMix < 0) {
        if (!dualWasActive) {
          dualStaggerUntil = millis() + (usb ? 0u : (uint32_t)WHEEL_STAGGER_SAFE_MS);
        }
        dualWasActive = true;
        const bool revStaggerR =
            !usb && (int32_t)(millis() - dualStaggerUntil) < 0;
        softRevTravel =
            easeValue(softRevTravel, (float)WHEEL_AUTO_REV_TRAVEL_PCT, easeSafe);
        softScaleL = softScaleR = 1.0f;
        smoothWheelL = (float)leftMix;
        smoothWheelR = (float)rightMix;
        disableBrownoutDetector();
        setWifiDriveLoad(!usb);
        setCpuDriveLoad(!usb);
        writeEqualReverseDuty(max(6, (int)lroundf(softRevTravel)), revStaggerR);
        return;
      }
    }

    softRevTravel = easeValue(softRevTravel, 0.0f, easeSafe);

    const bool dual = (leftMix != 0) && (rightMix != 0);
    // In-place turn / spin: opposite signs — both wheels MUST move together
    // with matched magnitude (L reverse + R forward = turn left, etc.).
    const bool oppositeSpin =
        dual && ((leftMix > 0) != (rightMix > 0));
    if (dual) {
      const int mag = max(abs((int)leftMix), abs((int)rightMix));
      leftMix = (int8_t)((leftMix > 0) ? mag : -mag);
      rightMix = (int8_t)((rightMix > 0) ? mag : -mag);
    }

    // Stagger same-direction dual starts on pack (auto only; manual stagger=0).
    // Opposite-spin must never stagger — locked wheel strips the gearbox.
    if (!usb && dual && !dualWasActive && !oppositeSpin) {
      const uint32_t stagMs = manualDrive ? (uint32_t)WHEEL_STAGGER_MS_MANUAL
                                          : (uint32_t)WHEEL_STAGGER_MS;
      if (stagMs > 0) dualStaggerUntil = millis() + stagMs;
      else dualStaggerUntil = 0;
    }
    dualWasActive = dual;
    const bool staggerRight =
        dual && !oppositeSpin && !usb && dualStaggerUntil != 0 &&
        (int32_t)(millis() - dualStaggerUntil) < 0;

    const bool driving = (leftMix != 0) || (rightMix != 0);
    if (driving) {
      disableBrownoutDetector();
      if (!wasDrivingBat) motorPwmReclaim();
    }
    wasDrivingBat = driving;
    setWifiDriveLoad(!usb && driving);
    setCpuDriveLoad(!usb && driving);

    // Track continuous dual/spin time for long web-RC derate + micro-coast.
    if (!usb && dual && driving) {
      if (dualDriveSinceMs == 0) {
        dualDriveSinceMs = millis();
        nextSustainCoastMs =
            dualDriveSinceMs + (uint32_t)WHEEL_SUSTAIN_COAST_EVERY_MS;
      }
    } else {
      dualDriveSinceMs = 0;
      nextSustainCoastMs = 0;
      sustainCoastUntilMs = 0;
    }
    const uint32_t dualHeldMs =
        (dualDriveSinceMs != 0) ? (millis() - dualDriveSinceMs) : 0;
    const bool sustainCruise =
        !usb && dual &&
        dualHeldMs >= (uint32_t)WHEEL_SUSTAIN_DERATE_MS;
    // Brief coast pulses during long dual/spin so VM bulk recovers. Pack web
    // RC must soak too (continuous dual without coasts reboots IP5306).
    const bool allowSustainCoast =
        !usb && dual && driving && !equalRevLock &&
        (!manualDrive || (WHEEL_SUSTAIN_COAST_MANUAL != 0));
    if (allowSustainCoast && nextSustainCoastMs != 0 &&
        (int32_t)(millis() - nextSustainCoastMs) >= 0) {
      sustainCoastUntilMs = millis() + (uint32_t)WHEEL_SUSTAIN_COAST_MS;
      nextSustainCoastMs =
          millis() + (uint32_t)WHEEL_SUSTAIN_COAST_EVERY_MS;
    }
    const bool sustainCoasting =
        allowSustainCoast && sustainCoastUntilMs != 0 &&
        (int32_t)(millis() - sustainCoastUntilMs) < 0;

    // Soft scale 0→1 on start; STOP cuts immediately (and drops STBY).
    // Micro-coast keeps softScale so resume is smooth (no re-stagger/inrush).
    // Never zero softScaleR during stagger — that left the right wheel dead
    // after stagger ended (ramp from 0 looked "stuck"). Hold scale, skip write.
    if (!sustainCoasting) {
      if (leftMix == 0) softScaleL = 0.0f;
      else softScaleL = easeValue(softScaleL, 1.0f, ease);
      if (rightMix == 0) softScaleR = 0.0f;
      else if (!staggerRight)
        softScaleR = easeValue(softScaleR, 1.0f, ease);
    }
    // When right joins after stagger, match left immediately.
    if (!staggerRight && dual && !oppositeSpin && softScaleR < softScaleL) {
      softScaleR = softScaleL;
    }
    // Spins share one scale so both halves ramp identically.
    if (oppositeSpin) {
      const float s = max(softScaleL, softScaleR);
      softScaleL = softScaleR = s;
    }

    int powerPct =
        manualDrive ? (usb ? WHEEL_POWER_PCT_USB : WHEEL_POWER_PCT_BAT)
                    : (usb ? WHEEL_AUTO_POWER_PCT : WHEEL_AUTO_POWER_PCT);
    int minL = (leftMix >= 0) ? WHEEL_L_FWD_MIN_TRAVEL_PCT
                              : WHEEL_L_REV_MIN_TRAVEL_PCT;
    int minR = (rightMix >= 0) ? WHEEL_R_FWD_MIN_TRAVEL_PCT
                               : WHEEL_R_REV_MIN_TRAVEL_PCT;
    // Web/manual keeps the full breakaway floor; idle + sensor-triggered moves
    // run on a lower floor so unattended pack time is not spent at web duty.
    const int floorPct = manualDrive ? (int)WHEEL_BREAKAWAY_PCT
                                     : (int)WHEEL_AUTO_BREAKAWAY_PCT;
    if (!manualDrive) {
      minL = max(minL, floorPct);
      minR = max(minR, floorPct);
      minL = min(minL, (int)WHEEL_AUTO_MAX_TRAVEL_PCT);
      minR = min(minR, (int)WHEEL_AUTO_MAX_TRAVEL_PCT);
      powerPct = min(max(powerPct, floorPct), (int)WHEEL_AUTO_POWER_PCT);
    }
    // SoftAP phone dashboard, house STA, or any pack manual stick: radio-hold
    // wheel caps (web RC without a counted SoftAP client still browns pack).
    const bool radioHeavy =
        !usb && (manualDrive || gHomeWifiConnected ||
                 WiFi.softAPgetStationNum() > 0);
    if (radioHeavy) {
      powerPct = min(powerPct, (int)WHEEL_POWER_PCT_BAT_WIFI_HOLD);
    }
    // Dual N20s on pack: cap duty so IP5306 5V / 1S VM don't collapse.
    if (!usb && dual) {
      powerPct = min(powerPct,
                     radioHeavy ? (int)WHEEL_DUAL_POWER_PCT_BAT_WIFI_HOLD
                                : (int)WHEEL_DUAL_POWER_PCT_BAT);
      minL = min(minL, (int)WHEEL_DUAL_MIN_TRAVEL_PCT);
      minR = min(minR, (int)WHEEL_DUAL_MIN_TRAVEL_PCT);
      if (oppositeSpin) {
        powerPct = min(powerPct,
                       radioHeavy ? (int)WHEEL_SPIN_POWER_PCT_BAT_WIFI_HOLD
                                  : (int)WHEEL_SPIN_POWER_PCT_BAT);
      }
      if (sustainCruise) {
        powerPct = min(powerPct,
                       oppositeSpin ? (int)WHEEL_SPIN_SUSTAIN_PCT_BAT
                                    : (int)WHEEL_DUAL_SUSTAIN_PCT_BAT);
        minL = min(minL, (int)WHEEL_DUAL_SUSTAIN_MIN_TRAVEL_PCT);
        minR = min(minR, (int)WHEEL_DUAL_SUSTAIN_MIN_TRAVEL_PCT);
      }
    }
    // Opposite spin: one shared travel floor so L/R duty stays balanced
    // (asymmetric FWD/REV mins were starving one wheel on turns).
    if (oppositeSpin) {
      int spinMin = min(minL, minR);
      if (!manualDrive) {
        spinMin = max(spinMin, floorPct);
        spinMin = min(spinMin, (int)WHEEL_AUTO_MAX_TRAVEL_PCT);
      }
      if (spinMin < 8) spinMin = 8;
      minL = minR = spinMin;
    }

    smoothWheelL = (float)leftMix * softScaleL;
    smoothWheelR = (float)rightMix * softScaleR;

    int dutyL = 0;
    int dutyR = 0;
    // Once a half is commanded, keep travel floor at breakaway (do not scale
    // the min with softScale — that left early frames below stiction).
    if (softScaleL >= 0.04f && leftMix != 0) {
      const int pL = max(1, (int)lroundf((float)powerPct * softScaleL));
      const int mL = usb ? max(1, (int)lroundf((float)minL * softScaleL))
                         : max(minL, floorPct);
      dutyL = mixToSignedDuty(leftMix, max(pL, mL), mL);
    }
    if (softScaleR >= 0.04f && rightMix != 0 && !staggerRight) {
      const int pR = max(1, (int)lroundf((float)powerPct * softScaleR));
      const int mR = usb ? max(1, (int)lroundf((float)minR * softScaleR))
                         : max(minR, floorPct);
      dutyR = mixToSignedDuty(rightMix, max(pR, mR), mR);
    }
    // Final spin balance: identical absolute duty on both halves.
    if (oppositeSpin && dutyL != 0 && dutyR != 0) {
      const int mag = max(abs(dutyL), abs(dutyR));
      dutyL = (dutyL > 0) ? mag : -mag;
      dutyR = (dutyR > 0) ? mag : -mag;
    }
    if (dutyL == 0 && dutyR == 0) {
      writeStopMotors();
    } else if (sustainCoasting) {
      // Cap soak pulse — STBY low briefly, keep gWheelsActive so audio stays blocked.
      holdDutyL = 0;
      holdDutyR = 0;
      writeMotorPair(PIN_MOT_AIN1, PIN_MOT_AIN2, 0);
      writeMotorPair(PIN_MOT_BIN1, PIN_MOT_BIN2, 0);
      setMotorEnable(false);
      gWheelsActiveNow = true;
    } else {
      if (!usb) setBacklightDuty(TFT_BLK_DUTY_DRIVE_BAT); // dim BEFORE STBY goes HIGH
      gWheelsActiveNow = true;
      setMotorEnable(true);
      holdDutyL = MOT_INVERT_LEFT ? -dutyL : dutyL;
      holdDutyR = MOT_INVERT_RIGHT ? -dutyR : dutyR;
      // Auto moves already carry their own (lower) floor — don't re-lift.
      writeMotorPair(PIN_MOT_AIN1, PIN_MOT_AIN2, holdDutyL, !manualDrive);
      writeMotorPair(PIN_MOT_BIN1, PIN_MOT_BIN2, holdDutyR, !manualDrive);
    }
  };

  // Pack stays at boot floor through settle — do NOT climb to cruise here
  // (that brightness jump + first companion action was the reboot trigger).
  setBacklightDuty(packBoot ? TFT_BLK_DUTY_BOOT_PACK : TFT_BLK_DUTY_USB, false);
  if (packBoot) noteBlkRaiseHold(BOOT_PACK_SETTLE_MS + TFT_BLK_RAISE_HOLD_MS);

#if PENBOT_VOICE_DIAG
  // Mic + speaker diagnostic build: no wheels, no neck, no idle behaviour, no
  // emotion cues. Core 1 only keeps the drivetrain off and draws the status
  // page; the voice task (Core 0) records, transcribes and speaks back.
  holdMotorsOff();
  Serial.println("[Diag] VOICE DIAG — wake-name AI chat; motors/neck/idle off.");
  for (;;) {
    disableBrownoutDetector();
    renderVoiceDiagScreen();
    vTaskDelay(pdMS_TO_TICKS(penbotUsbRail() ? 120 : 220));
  }
#endif

  for (;;) {
    const uint32_t frameStartMs = millis();
    frameTick++;
    const bool packSettling =
        gWifiJoinQuietLoads ||
        (packBoot && packSettleUntil != 0 &&
         (int32_t)(millis() - packSettleUntil) < 0);

    // A. Drain command queue — always use the newest packet (drops backlog lag)
    RobotCommand incoming;
    bool gotCmd = false;
    while (xQueueReceive(cmdQueue, &incoming, 0) == pdTRUE) {
      if (incoming.flags & CMD_FLAG_EMOTION_ONLY) {
        activeCmd.emotion = incoming.emotion;
        activeCmd.targetPan = incoming.targetPan;
        activeCmd.showPairingQr = incoming.showPairingQr;
        if (incoming.emotion == EMOTION_IDLE) {
          userEmotionUntil = 0;  // clear stuck think/happy immediately
        } else if (incoming.emotion == EMOTION_THINKING) {
          // Cloud round-trip face — max VOICE_THINK_HOLD_MS; AI clears sooner on done/ignore.
          userEmotionUntil = millis() + (uint32_t)VOICE_THINK_HOLD_MS;
        } else {
          userEmotionUntil = millis() + (uint32_t)USER_EMOTION_HOLD_MS;
        }
        continue;
      }
      if (incoming.flags & CMD_FLAG_VOICE_LISTEN) {
        uint32_t hold = incoming.holdMs ? incoming.holdMs : 4000;
        if (hold < 800) hold = 800;
        if (hold > 8000) hold = 8000;
        voiceListenUntil = millis() + hold;
        continue;
      }
      if (incoming.flags & CMD_FLAG_NECK_REACT) {
        emoReactUntil = millis() + (uint32_t)EMO_REACT_MS;
        continue;
      }
      if (incoming.flags & CMD_FLAG_VOICE_MOVE) {
        if (penbotAudioHold()) continue;
        activeCmd.directDrive = true;
        activeCmd.wheelLeft = incoming.wheelLeft;
        activeCmd.wheelRight = incoming.wheelRight;
        activeCmd.joyX = 0;
        activeCmd.joyY = 0;
        uint32_t hold = incoming.holdMs;
        if (hold < 200) hold = 200;
        if (hold > 2500) hold = 2500;
        if (incoming.wheelLeft == 0 && incoming.wheelRight == 0) {
          voiceMoveUntil = 0;
        } else {
          voiceMoveUntil = millis() + hold;
        }
        lastMotionCmdMs = millis();
        lastUserActivityMs = millis();
        idleAction = 0;
        idleActionUntil = 0;
        gotCmd = true;
        continue;
      }
      const bool stick = incoming.joyX != 0 || incoming.joyY != 0 ||
                         incoming.wheelLeft != 0 || incoming.wheelRight != 0;
      if (!stick && millis() < voiceMoveUntil) continue;
      if (stick) voiceMoveUntil = 0;
      EyeEmotion keptEmotion = activeCmd.emotion;
      uint32_t keptUntil = userEmotionUntil;
      activeCmd = incoming;
      gotCmd = true;
      if (incoming.emotion == EMOTION_IDLE && millis() < keptUntil &&
          keptEmotion != EMOTION_IDLE) {
        activeCmd.emotion = keptEmotion;
      }
    }
    const uint32_t nowMs = millis();
    // Network-stable gate: do not arm companion/idle (which can move motors)
    // until the HTTP server is up and the network has had a chance to settle.
    static bool bootEmotionRequested = false;
    static uint32_t bootEmotionStartMs = 0;
    const bool networkStable = networkReady;
    if (!bootEmotionRequested && networkStable && !packSettling &&
        !gWifiConnecting && (int32_t)(nowMs - (neckReadyAt + 800u)) >= 0 &&
        (int32_t)(nowMs - companionArmAt) >= 0 && !penbotAudioHold() &&
        !penbotEarBusy()) {
      penbotSetEmotion(EMOTION_HAPPY);
      // 1.3.37 restore: no boot happy emotion cue (face only).
      // if (penbotUsbRail()) penbotRequestEmotionCue(EMOTION_HAPPY);
      bootEmotionRequested = true;
      bootEmotionStartMs = nowMs;
    }
    const bool bootEmotionFinished =
        !bootEmotionRequested ||
        (bootEmotionStartMs != 0 && (int32_t)(nowMs - bootEmotionStartMs) > 400 &&
         !penbotEarBusy());
    const bool companionArmed =
        networkStable && bootEmotionFinished && !packSettling &&
        (int32_t)(nowMs - companionArmAt) >= 0;
    // Sound first, then move: from the cue request until the sound has ended
    // (+ settle), wheels and neck stay parked exactly like during voice.
    const bool cueMotionHold =
        (cueMotionHoldUntil != 0 && (int32_t)(nowMs - cueMotionHoldUntil) < 0) ||
        penbotCuePending() || penbotCueHold();
    // Voice session parks idle fidget only (see voiceListenUntil). Do NOT put
    // it on powerLock — that zeroed web RC / danger / idle on false wakes.
    // Amp/cues own the drivetrain. Mic listen / STT must NOT — that froze
    // web RC, idle fidget and the danger zone before any "yes" was spoken.
    const bool voiceDriveActive =
        voiceMoveUntil != 0 && (int32_t)(nowMs - voiceMoveUntil) < 0;
    const bool turnLock = penbotVoiceTurnLocked() && !voiceDriveActive;
    bool powerLock = penbotAudioHold() || cueMotionHold || turnLock;
    if (turnLock) {
      idleAction = 0;
      idleActionUntil = 0;
    }
    if (powerLock) {
      voiceMoveUntil = 0;
      activeCmd.wheelLeft = 0;
      activeCmd.wheelRight = 0;
      activeCmd.joyX = 0;
      activeCmd.joyY = 0;
      activeCmd.directDrive = false;
    }
    if (voiceMoveUntil && nowMs >= voiceMoveUntil) {
      voiceMoveUntil = 0;
      activeCmd.wheelLeft = 0;
      activeCmd.wheelRight = 0;
      activeCmd.joyX = 0;
      activeCmd.joyY = 0;
      activeCmd.directDrive = false;
    } else if (nowMs < voiceMoveUntil) {
      lastMotionCmdMs = nowMs;
      activeCmd.directDrive = true;
    }
    // Fresh web/app pan away from center (slider). Used so idle still homes to 90°.
    static uint8_t lastUserPan = NECK_PAN_CENTER;
    static uint32_t lastUserPanMs = 0;
    if (gotCmd) {
      lastUserPan = activeCmd.targetPan;
      if (abs((int)lastUserPan - (int)NECK_PAN_CENTER) > 1) {
        lastUserPanMs = nowMs;
      } else {
        lastUserPanMs = 0;
      }
      const bool motionPacket =
          activeCmd.joyX != 0 || activeCmd.joyY != 0 ||
          activeCmd.wheelLeft != 0 || activeCmd.wheelRight != 0;
      if (motionPacket) {
        lastMotionCmdMs = nowMs;
        lastUserActivityMs = nowMs;
        sleepGateUntil = nowMs + (uint32_t)IDLE_SLEEP_AFTER_MS;
        idleAction = 0;
        idleActionUntil = 0;
      }
      if (activeCmd.emotion != EMOTION_IDLE &&
          activeCmd.emotion != EMOTION_SLEEP) {
        userEmotionUntil = nowMs + (uint32_t)USER_EMOTION_HOLD_MS;
        lastUserActivityMs = nowMs;
        idleAction = 0;
        idleActionUntil = 0;
      }
      if (activeCmd.showPairingQr) {
        idleAction = 0;
        idleActionUntil = 0;
      }
    }
    // Auto-dismiss QR pairing screen after timeout so eyes/idle/safety run.
    static uint32_t qrShownAtMs = 0;
    if (activeCmd.showPairingQr) {
      if (qrShownAtMs == 0) qrShownAtMs = nowMs;
      else if ((nowMs - qrShownAtMs) >= (uint32_t)PAIRING_QR_AUTO_DISMISS_MS) {
        activeCmd.showPairingQr = false;
        qrShownAtMs = 0;
        lastUserActivityMs = nowMs;
        Serial.println("[Core 1] Pairing QR auto-dismissed — resuming live eyes & autonomy.");
      }
    } else {
      qrShownAtMs = 0;
    }

    // Motion packets expire so a dropped phone / stuck stick cannot keep
    // driving the servos (KST-style timed stop).
    if (lastMotionCmdMs != 0 &&
        (nowMs - lastMotionCmdMs) > (uint32_t)DRIVE_CMD_TIMEOUT_MS) {
      activeCmd.joyX = 0;
      activeCmd.joyY = 0;
      activeCmd.wheelLeft = 0;
      activeCmd.wheelRight = 0;
      activeCmd.directDrive = false;
    }

    // B. Cliffs: front D0 (GPIO 14, ADC_2_5db) + back A0 (GPIO 8, ADC_11db auto-cal).
    uint16_t frontAdc = 315;
    uint16_t backAdc = CLIFF_BACK_SCALE_DESK;
    uint16_t backRaw11 = gBackA0DeskRef;
    const bool audioBusy = penbotAudioHold() || penbotEarBusy() || penbotCueHold();
    if (networkReady) {
      frontAdc = readCliffAdcMedian(PIN_CLIFF_FRONT_R);
      backAdc = readBackCliffA0State(frontAdc <= (uint16_t)CLIFF_ADC_DESK_MAX,
                                     &backRaw11);
    }
    // gpio_get_level (not digitalRead) so periman keeps ADC on GPIO 14 / 8.
    const uint8_t cliffFrontRaw = (uint8_t)gpio_get_level((gpio_num_t)PIN_CLIFF_FRONT_R);
    const uint8_t cliffBackRaw = (uint8_t)gpio_get_level((gpio_num_t)PIN_CLIFF_BACK_L);
    static bool frontAdcCliff = false;
    static bool backAdcCliff = false;
    if (frontAdc > (uint16_t)CLIFF_ADC_DESK_MAX) frontAdcCliff = true;
    else if (frontAdc + (uint16_t)CLIFF_ADC_HYST <=
             (uint16_t)CLIFF_ADC_DESK_MAX)
      frontAdcCliff = false;
    if (backAdc > (uint16_t)CLIFF_ADC_DESK_MAX) backAdcCliff = true;
    else if (backAdc + (uint16_t)CLIFF_ADC_HYST <=
             (uint16_t)CLIFF_ADC_DESK_MAX)
      backAdcCliff = false;
    const bool frontVote = frontAdcCliff;
    const bool backVote = backAdcCliff;
    static uint8_t frontHold = 0;
    static uint8_t backHold = 0;
    if (frontVote) {
      if (frontHold < 255) frontHold++;
    } else {
      frontHold = 0;
    }
    if (backVote) {
      if (backHold < 255) backHold++;
    } else {
      backHold = 0;
    }
    const bool cliffFront = frontHold >= (uint8_t)CLIFF_HOLD_FRAMES;
    const bool cliffBack = backHold >= (uint8_t)CLIFF_BACK_HOLD_FRAMES;
    static uint8_t bothAirHold = 0;
    if (frontAdcCliff && backAdcCliff) {
      if (bothAirHold < 255) bothAirHold++;
    } else {
      bothAirHold = 0;
    }
    const bool cliffAny = cliffFront || cliffBack;
    const bool cliffBoth =
        (cliffFront && cliffBack) || (bothAirHold >= 3);
    if ((frameTick % 90) == 0) {
      Serial.printf(
          "[Cliff] RF GPIO%d adc=%u %s trip=%d  BL A0 GPIO%d raw11=%u %s trip=%d\n",
          PIN_CLIFF_FRONT_R, (unsigned)frontAdc,
          frontAdcCliff ? "CLIFF" : "DESK",
          cliffFront ? 1 : 0, PIN_CLIFF_BACK_L, (unsigned)backRaw11,
          backAdcCliff ? "CLIFF" : "DESK",
          cliffBack ? 1 : 0);
    }
    static uint32_t cliffAirLostSince = 0;
    if (!companionArmed) {
      frontHold = 0;
      backHold = 0;
      bothAirHold = 0;
      cliffEdgeSince = 0;
      cliffHighSince = 0;
      cliffAirLostSince = 0;
      cliffReverseUntil = 0;
      cliffEscapeDir = 0;
    } else {
      if (cliffAny && !cliffBoth) {
        if (cliffEdgeSince == 0) cliffEdgeSince = nowMs;
      } else {
        cliffEdgeSince = 0;
      }
      if (cliffBoth) {
        if (cliffHighSince == 0) cliffHighSince = nowMs;
        cliffAirLostSince = 0;
        // If both sensors just went airborne (lift), cancel any brief single-edge escape.
        cliffReverseUntil = 0;
        cliffEscapeDir = 0;
      } else if (cliffHighSince != 0) {
        if (cliffAirLostSince == 0) cliffAirLostSince = nowMs;
        else if ((nowMs - cliffAirLostSince) >= 180u) {
          cliffHighSince = 0;
          cliffAirLostSince = 0;
        }
      }
    }
    const bool cliffAirActive = cliffBoth || (cliffHighSince != 0);
    const uint32_t edgeMs =
        (cliffEdgeSince != 0) ? (nowMs - cliffEdgeSince) : 0;
    const uint32_t airMs =
        (cliffHighSince != 0) ? (nowMs - cliffHighSince) : 0;
    const bool cliffEdgeArmed =
        companionArmed && cliffAny && !cliffAirActive &&
        edgeMs >= (uint32_t)CLIFF_EDGE_MS;
    const bool liftScared =
        companionArmed && cliffAirActive && airMs >= (uint32_t)LIFT_SCARED_MS &&
        airMs < (uint32_t)LIFT_DIZZY_MS;
    const bool pickedUpAirborne =
        companionArmed && cliffAirActive && airMs >= (uint32_t)LIFT_DIZZY_MS;
    const bool cliffTriggered =
        cliffEdgeArmed || liftScared || pickedUpAirborne;

    // C. Body ultrasonic (median-filtered). Head laser removed.
#if USONIC_ENABLED
    {
      static uint16_t usonicHist[USONIC_MEDIAN_N];
      static bool usonicHistInited = false;
      static uint8_t usonicHistCount = 0;
      static uint32_t lastUsonicPingMs = 0;
      static uint16_t pendingSpikeMm = 0;
      static uint8_t spikeConfirm = 0;
      static uint16_t usonicEma = 2000;
      static uint8_t usonicFailStreak = 0;
      if (!usonicHistInited) {
        for (int i = 0; i < USONIC_MEDIAN_N; i++) usonicHist[i] = 2000;
        usonicHistInited = true;
      }
      // On-demand ultrasonic cadence: ping fast (60ms) only while wheels are
      // moving or an obstacle is nearby (<350mm); throttle to 350ms when sitting
      // still on a clear desk (>80% power saved), and pause during audio/neck!
      // Realtime ultrasonic sensing: ping at the fast cadence whenever the rail is
      // free, so red-zone detection reacts immediately (powerLock still gates).
      const uint32_t pingGap =
          powerLock ? 400u : (uint32_t)USONIC_PING_GAP_MS;
      const bool usonicReady = networkReady && !packSettling;
      // Ultrasonic must keep working even while the neck servo is merely
      // attached/idle (gNeckActiveNow). Only skip pings while the neck is
      // actively moving/shedding power (gNeckPowerShedNow) or audio owns rail.
      if (usonicReady && !audioBusy && !gNeckPowerShedNow &&
          (nowMs - lastUsonicPingMs) >= pingGap) {
        lastUsonicPingMs = nowMs;
        digitalWrite(PIN_USONIC_TRIG, LOW);
        delayMicroseconds(2);
        digitalWrite(PIN_USONIC_TRIG, HIGH);
        delayMicroseconds(10);
        digitalWrite(PIN_USONIC_TRIG, LOW);
        const unsigned long durationUs =
            pulseIn(PIN_USONIC_ECHO, HIGH, (unsigned long)USONIC_TIMEOUT_US);
        uint16_t sampleMm = 0;
        // Same formula as range_diag_main: mm = us * 343 / 2000
        if (durationUs >= 50 && durationUs < (unsigned long)USONIC_TIMEOUT_US) {
          const uint32_t mm = durationUs * 343UL / 2000UL;
          if (mm >= USONIC_MIN_MM && mm <= USONIC_MAX_MM) {
            sampleMm = (uint16_t)mm;
          }
        }
        if (sampleMm == 0) {
          // No echo: hold the last good value briefly (a covering hand has no
          // echo), then age out. The old code re-invented 30 mm forever, which
          // latched SCARED and made the body sensor look dead after one miss.
          if (usonicFailStreak < 255) usonicFailStreak++;
        } else {
          usonicFailStreak = 0;
        }
        // Only gate sudden FAR jumps (> USONIC_SPIKE_MM); closer readings
        // (approaching hand/wall) must pass immediately without rejection!
        if (sampleMm != 0 && lastGoodUsonicMm != 0 &&
            ((int)sampleMm - (int)lastGoodUsonicMm) > (int)USONIC_SPIKE_MM) {
          if (spikeConfirm > 0 &&
              abs((int)sampleMm - (int)pendingSpikeMm) < 120) {
            spikeConfirm++;
          } else {
            pendingSpikeMm = sampleMm;
            spikeConfirm = 1;
          }
          if (spikeConfirm < (uint8_t)USONIC_SPIKE_CONFIRM) sampleMm = 0;
          else spikeConfirm = 0;
        } else {
          spikeConfirm = 0;
        }
        if (sampleMm != 0) {
          if (usonicHistCount < USONIC_MEDIAN_N) {
            usonicHist[usonicHistCount++] = sampleMm;
          } else {
            for (int i = 0; i < USONIC_MEDIAN_N - 1; i++) {
              usonicHist[i] = usonicHist[i + 1];
            }
            usonicHist[USONIC_MEDIAN_N - 1] = sampleMm;
          }
          // Insertion-sort copy → median (range-diag style stability).
          uint16_t sorted[USONIC_MEDIAN_N];
          const uint8_t n = usonicHistCount;
          for (uint8_t i = 0; i < n; i++) sorted[i] = usonicHist[i];
          for (uint8_t i = 1; i < n; i++) {
            uint16_t key = sorted[i];
            int j = (int)i - 1;
            while (j >= 0 && sorted[j] > key) {
              sorted[j + 1] = sorted[j];
              j--;
            }
            sorted[j + 1] = key;
          }
          const uint16_t med = sorted[n / 2];
          if (lastUsonicGoodMs == 0 || med <= (uint16_t)USONIC_STOP_DIST_MM) {
            usonicEma = med;  // snap into the red zone — a covering hand must fire
          } else if (abs((int)med - (int)usonicEma) > (int)USONIC_SPIKE_MM) {
            usonicEma = (uint16_t)(((uint32_t)usonicEma + med) / 2u);
          } else {
            usonicEma = (uint16_t)(((uint32_t)usonicEma * 3u + med) / 4u);
          }
          lastGoodUsonicMm = usonicEma;
          lastUsonicGoodMs = nowMs;
          usonicMm = usonicEma;
              } else if (lastGoodUsonicMm != 0) {
        usonicMm = lastGoodUsonicMm;  // hold last good briefly
      } else {
        usonicMm = 2000;
      }
      } else if (!usonicReady) {
        usonicMm = 2000;
        lastGoodUsonicMm = 0;
        lastUsonicGoodMs = 0;
      } else if (lastGoodUsonicMm != 0) {
        usonicMm = lastGoodUsonicMm;
      }
      // Stale-guard: after a hand leaves, a timeout must not keep the last
      // CLOSE reading (and its wall latch) alive forever.
      if (lastUsonicGoodMs != 0 &&
          (nowMs - lastUsonicGoodMs) >= (uint32_t)SENSOR_STALE_MS) {
        lastGoodUsonicMm = 0;
        lastUsonicGoodMs = 0;
        usonicFailStreak = 0;
        usonicMm = 2000;
      }
    }
#else
    usonicMm = 2000;
#endif

    // Body ultrasonic heartbeat: proves the ping/echo path is alive even when
    // the robot is stationary. valid=0 with raw=0 means no echo edge at all.
    {
      static uint32_t lastRangeLogMs = 0;
      if (nowMs - lastRangeLogMs >= 2000u) {
        lastRangeLogMs = nowMs;
        Serial.printf("[Range] body=%umm raw=%umm valid=%d lock=%d\n",
                      (unsigned)usonicMm, (unsigned)lastGoodUsonicMm,
                      (usonicMm >= USONIC_MIN_MM && usonicMm <= USONIC_MAX_MM) ? 1 : 0,
                      powerLock ? 1 : 0);
      }
    }

    uint16_t forwardObstacleMm = 2000;
    const bool usonicValid =
        usonicMm >= USONIC_MIN_MM && usonicMm <= USONIC_MAX_MM;
    if (usonicValid) forwardObstacleMm = usonicMm;
    const uint16_t distMm = usonicMm;

    // Original red-zone: body usonic. Once latched, require CLEAR so bouncing
    // around the stop edge can't flip SCARED ↔ IDLE every few hundred ms.
    const bool usonicBelowStop =
        usonicValid && usonicMm < (uint16_t)USONIC_STOP_DIST_MM;
    const bool usonicPastClear =
        usonicValid && usonicMm >= (uint16_t)WALL_CLEAR_DIST_MM;
    static uint8_t usonicCloseStreak = 0;
    if (!companionArmed) {
      usonicCloseStreak = 0;
    } else if (usonicBelowStop) {
      if (usonicCloseStreak < 255) usonicCloseStreak++;
    } else {
      usonicCloseStreak = 0;
    }
    const bool usonicCloseRaw =
        companionArmed && usonicCloseStreak >= (uint8_t)USONIC_CLOSE_CONFIRM;
    const bool closeRaw = usonicCloseRaw;
    static bool wallThreatLatched = false;
    static uint32_t closeHoldSinceMs = 0;
    static uint32_t lastCloseRawMs = 0;
    static uint32_t wallClearSinceMs = 0;
    if (!companionArmed) {
      wallThreatLatched = false;
      closeHoldSinceMs = 0;
      lastCloseRawMs = 0;
      wallClearSinceMs = 0;
    } else if (closeRaw) {
      lastCloseRawMs = nowMs;
      wallThreatLatched = true;
      wallClearSinceMs = 0;
      if (closeHoldSinceMs == 0) closeHoldSinceMs = nowMs;
    } else if (wallThreatLatched) {
      if (lastCloseRawMs != 0 &&
          (nowMs - lastCloseRawMs) < (uint32_t)WALL_CLOSE_GAP_MS) {
        // Brief dropout — keep the hold timer running.
      } else if (usonicPastClear || !usonicBelowStop || !usonicValid) {
        if (wallClearSinceMs == 0) wallClearSinceMs = nowMs;
        else if ((nowMs - wallClearSinceMs) >= (uint32_t)WALL_CLEAR_HOLD_MS) {
          wallThreatLatched = false;
          closeHoldSinceMs = 0;
          lastCloseRawMs = 0;
          wallClearSinceMs = 0;
        }
      } else {
        wallClearSinceMs = 0;
      }
    } else {
      closeHoldSinceMs = 0;
      lastCloseRawMs = 0;
      wallClearSinceMs = 0;
    }
    const bool wallClose =
        wallThreatLatched && closeHoldSinceMs != 0 &&
        (nowMs - closeHoldSinceMs) >= (uint32_t)WALL_CLOSE_HOLD_MS;
    const bool rangeBlind = false;
    const bool obstacleAhead = closeRaw || rangeBlind;
    (void)forwardObstacleMm;

    // D. Brass head-frame touch — on-demand 30Hz poll on pack idle (0 during audio/wheels).
    static uint32_t cachedTouchRaw = 0;
    uint32_t touchAcc = 0;
    const bool pollTouchNow =
        networkReady && !audioBusy && !gWheelsActiveNow &&
        (penbotUsbRail() || (frameTick & 1u) == 0u);
    if (pollTouchNow) {
      for (int k = 0; k < TOUCH_SAMPLES_PER_POLL; k++) {
        touchAcc += (uint32_t)touchRead(PIN_TOUCH_PAD);
      }
      cachedTouchRaw = touchAcc / (uint32_t)TOUCH_SAMPLES_PER_POLL;
    }
    const uint32_t touchRaw =
        (cachedTouchRaw != 0 && networkReady && !audioBusy) ? cachedTouchRaw : touchRestEma;
    const uint32_t touchRise =
        (touchRaw > touchRestEma) ? (touchRaw - touchRestEma) : 0u;
    const uint32_t touchDrop =
        (touchRestEma > touchRaw) ? (touchRestEma - touchRaw) : 0u;
    const uint32_t touchSwing =
        (touchRise > touchDrop) ? touchRise : touchDrop;
    const uint32_t pctNum = (uint32_t)TOUCH_DELTA_PCT_NUM;
    const uint32_t minCounts = (uint32_t)TOUCH_DELTA_COUNTS;
    const uint32_t touchPctFloor =
        (touchRestEma * pctNum) / (uint32_t)TOUCH_DELTA_PCT_DEN;
    const uint32_t touchNeed =
        (touchPctFloor > minCounts) ? touchPctFloor : minCounts;
    if (touchLastRaw == 0) touchLastRaw = touchRaw;
    const uint32_t rawJitter =
        (touchRaw > touchLastRaw) ? (touchRaw - touchLastRaw)
                                  : (touchLastRaw - touchRaw);
    if (rawJitter <= (uint32_t)TOUCH_STEADY_JITTER) {
      if (touchSteadySince == 0) touchSteadySince = nowMs;
    } else {
      touchSteadySince = 0;
    }
    touchLastRaw = touchRaw;
    const bool parkedWire =
        touchSwing < (uint32_t)TOUCH_WIRE_SWING_MAX &&
        touchSteadySince != 0 &&
        (nowMs - touchSteadySince) >= (uint32_t)TOUCH_STEADY_MS;
    if (parkedWire) {
      touchRestEma = (touchRestEma * 3u + touchRaw) / 4u;
      if (touchRestEma < 1u) touchRestEma = 1u;
    }
    const uint32_t holdNeed = (touchNeed * 4u) / 5u;
    const bool tipCandidate =
        !parkedWire &&
        (touchSwing >= touchNeed ||
         (touchHighSince != 0 && touchSwing >= holdNeed));
    if ((frameTick % 120) == 0) {
      Serial.printf("[Touch] raw=%lu rest=%lu swing=%lu need=%lu %s\n",
                    (unsigned long)touchRaw, (unsigned long)touchRestEma,
                    (unsigned long)touchSwing, (unsigned long)touchNeed,
                    parkedWire ? "wire" : (tipCandidate ? "tap" : "idle"));
    }
    if (!companionArmed) {
      touchConfirmCount = 0;
      touchReleaseCount = 0;
      touchHighSince = 0;
      touchSpinUntil = 0;
      touchSpinUsed = false;
      touchPrev = false;
      touchRestEma = (touchRestEma * 3u + touchRaw) / 4u;
      if (touchRestEma < 1u) touchRestEma = 1u;
    } else if (tipCandidate) {
      touchReleaseCount = 0;
      if (touchConfirmCount < 255) touchConfirmCount++;
    } else {
      touchConfirmCount = 0;
      if (touchReleaseCount < 255) touchReleaseCount++;
      if (touchHighSince == 0 &&
          touchReleaseCount >= (uint8_t)TOUCH_RELEASE_SAMPLES &&
          touchSwing < (touchNeed / 3u)) {
        touchRestEma =
            (touchRestEma * (uint32_t)TOUCH_BASELINE_DIV + touchRaw) /
            ((uint32_t)TOUCH_BASELINE_DIV + 1u);
      }
    }
    const bool touchRawHit =
        companionArmed && touchConfirmCount >= (uint8_t)TOUCH_CONFIRM_SAMPLES;
    if (touchRawHit) {
      if (touchHighSince == 0) touchHighSince = nowMs;
    } else if (touchReleaseCount >= (uint8_t)TOUCH_RELEASE_SAMPLES) {
      touchHighSince = 0;
    }
    // Guard against a permanently shifted touch baseline (e.g. RF/humidity):
    // if touched stays continuously latched > 12s, re-baseline and release.
    if (touchHighSince != 0 && (nowMs - touchHighSince) >= 12000UL) {
      touchRestEma = touchRaw;
      if (touchRestEma < 1u) touchRestEma = 1u;
      touchHighSince = 0;
      touchConfirmCount = 0;
      touchReleaseCount = 0;
      touchSpinUntil = 0;
      touchSpinUsed = true;
    }
    const bool touched = companionArmed && touchRawHit && touchHighSince != 0 &&
                         (nowMs - touchHighSince) >= (uint32_t)TOUCH_DEBOUNCE_MS;
    const bool touchRising = touched && !touchPrev;
    if (!touched) {
      touchSpinUntil = 0;
      touchSpinUsed = false;
    } else if (!touchSpinUsed && !liftScared && !pickedUpAirborne &&
               !wallClose && cliffReverseUntil == 0 && touchHighSince != 0 &&
               (nowMs - touchHighSince) >= (uint32_t)TOUCH_HOLD_SPIN_MS) {
      touchSpinUntil = nowMs + (uint32_t)TOUCH_SPIN_MS;
      touchSpinUsed = true;
    }
    const bool touchSpinning =
        touchSpinUntil != 0 && (int32_t)(nowMs - touchSpinUntil) < 0;
    touchPrev = touched;

    if (touched) {
      activeCmd.showPairingQr = false;
      lastUserActivityMs = nowMs;
      sleepGateUntil = nowMs + (uint32_t)IDLE_SLEEP_AFTER_MS;
      idleAction = 0;
      idleActionUntil = 0;
      autoWheelL = 0;
      autoWheelR = 0;
      if (angryLatched && touchRising) {
        angryLatched = false;
        sulkReverseUntil = nowMs + (uint32_t)TOUCH_SULK_REVERSE_MS;
        lastTouchTapMs = 0;
      } else if (!angryLatched && touchRising) {
        touchHappyUntil = nowMs + (uint32_t)TOUCH_HAPPY_MS;
        touchPanUntil = nowMs + (uint32_t)TOUCH_PAN_MS;
        if (lastTouchTapMs != 0 &&
            (nowMs - lastTouchTapMs) <= (uint32_t)TOUCH_DOUBLE_TAP_MS) {
          lastTouchTapMs = 0;
          aiVoiceListenNow();
        } else {
          lastTouchTapMs = nowMs;
        }
      }
    }

    if (activeCmd.joyX != 0 || activeCmd.joyY != 0 ||
        activeCmd.wheelLeft != 0 || activeCmd.wheelRight != 0) {
      activeCmd.showPairingQr = false;
    }

    // E. Safety + companion autonomy.
    const bool cliffSafetyArmed =
        companionArmed && !activeCmd.showPairingQr;
    const bool userDriving =
        activeCmd.joyX != 0 || activeCmd.joyY != 0 ||
        activeCmd.wheelLeft != 0 || activeCmd.wheelRight != 0 ||
        (lastMotionCmdMs != 0 &&
         (nowMs - lastMotionCmdMs) <= (uint32_t)DRIVE_CMD_TIMEOUT_MS);

    // Diagonal table-edge escape (not a held lift):
    // front red-zone → keep reverse while still red
    // back red-zone  → keep forward while still red
    // Re-arms whenever edge returns after clearing desk (not one-shot).
    if (cliffSafetyArmed && cliffEdgeArmed && !liftScared && !pickedUpAirborne) {
      const uint32_t cliffCap =
          msForWheelRevs(WHEEL_AUTO_MAX_REVS, WHEEL_AUTO_REV_TRAVEL_PCT);
      const uint32_t pulseMs =
          ((uint32_t)CLIFF_REVERSE_MS < cliffCap) ? (uint32_t)CLIFF_REVERSE_MS
                                                  : cliffCap;
      const uint32_t holdMs = (uint32_t)CLIFF_ESCAPE_HOLD_MS;
      const int8_t wantDir =
          (cliffBack && !cliffFront)  ? 1
          : (cliffFront && !cliffBack) ? -1
                                       : 0;
      if (wantDir != 0) {
        const bool fresh = (cliffReverseUntil == 0) || (cliffEscapeDir != wantDir);
        // Still in red zone: keep extending the escape window every frame.
        cliffEscapeDir = wantDir;
        cliffReverseUntil = nowMs + (fresh ? pulseMs : holdMs);
        if (fresh) {
          Serial.printf("[Cliff] escape %s hold (RF=%d BL=%d raw11=%u)\n",
                        cliffEscapeDir > 0 ? "FORWARD" : "REVERSE",
                        cliffFront ? 1 : 0, cliffBack ? 1 : 0,
                        (unsigned)backRaw11);
        }
        lastUserActivityMs = nowMs;
        idleAction = 0;
        idleActionUntil = 0;
      }
    }
    if (cliffReverseUntil != 0 && (int32_t)(nowMs - cliffReverseUntil) >= 0) {
      cliffReverseUntil = 0;
      cliffEscapeDir = 0;
    }

    static uint32_t wallScareCooldownUntil = 0;
    static bool wallClosePrev = false;
    if (wallScareUntil != 0 && (int32_t)(nowMs - wallScareUntil) >= 0) {
      wallScareUntil = 0;
      // Pause between reverse nibbles so motion stays bit-by-bit.
      wallScareCooldownUntil = nowMs + (uint32_t)WALL_REV_PAUSE_MS;
    }
    // Confirmed ultrasonic red-zone → gentle reverse nibbles (bit-by-bit).
    // No spin / arc-turn while backing. Skip during pack settle (false spikes).
    const bool wallCloseRising = wallClose && !wallClosePrev;
    // Keep the red-zone/danger response active as long as the trigger (ultrasonic
    // obstacle in red zone) is still present: extend the reverse window every
    // frame while blocked instead of letting it expire after one nibble.
    const float scareRevs =
        (WALL_SCARE_REVS > WHEEL_AUTO_MAX_REVS) ? WHEEL_AUTO_MAX_REVS
                                                : WALL_SCARE_REVS;
    const uint32_t revCap =
        msForWheelRevs(scareRevs, WHEEL_AUTO_REV_TRAVEL_PCT);
    const uint32_t scareMs =
        (WALL_SCARE_MS > 0) ? min((uint32_t)WALL_SCARE_MS, revCap) : revCap;
    if (!packSettling && cliffSafetyArmed && !liftScared && !pickedUpAirborne &&
        wallClose && cliffReverseUntil == 0 && snPhase == 0) {
      if (wallScareUntil == 0 || nowMs >= wallScareUntil) {
        // (Re)start a reverse nibble once the cooldown allows.
        if (nowMs >= wallScareCooldownUntil) {
          wallScareUntil = nowMs + scareMs;
          lastUserActivityMs = nowMs;
          // Kill any forward / one-wheel fidget immediately — never coast into scare.
          idleAction = 0;
          idleActionUntil = 0;
          idleFidgetL = 0;
          idleFidgetR = 0;
          idleFidgetFlipNext = false; // don't let fidget pattern taint reverse
          autoWheelL = 0;
          autoWheelR = 0;
          if (wallCloseRising) {
            snPhase = 0;
            snNextScanMs = nowMs + scareMs + (uint32_t)WALL_REV_PAUSE_MS;
          }
        }
      } else {
        // Trigger still present: extend reverse window so backing stays active.
        wallScareUntil = nowMs + scareMs;
      }
    }
    wallClosePrev = wallClose;

    // Angry only after a real lift (≥400ms) ends — never while still in the air.
    if (!companionArmed) {
      wasPickedUp = false;
      angryLatched = false;
    } else if (liftScared || pickedUpAirborne) {
      wasPickedUp = true;
    } else if (wasPickedUp) {
      wasPickedUp = false;
      angryLatched = true;
      idleAction = 0;
      autoWheelL = 0;
      autoWheelR = 0;
    }

    const bool airborneHeld = liftScared || pickedUpAirborne;
    const bool cliffEscaping =
        cliffSafetyArmed && !airborneHeld && cliffReverseUntil != 0 &&
        (int32_t)(nowMs - cliffReverseUntil) < 0;
    const bool cliffAdvancing = cliffEscaping && cliffEscapeDir > 0;
    const bool reversing =
        cliffSafetyArmed && !airborneHeld &&
        ((cliffEscaping && cliffEscapeDir < 0) ||
         (wallScareUntil != 0 && (int32_t)(nowMs - wallScareUntil) < 0));
    const bool sulking =
        !airborneHeld && sulkReverseUntil != 0 &&
        (int32_t)(nowMs - sulkReverseUntil) < 0;
    static uint32_t scareFaceUntil = 0;
    if (!companionArmed) {
      scareFaceUntil = 0;
      scareSinceMs = 0;
    } else if (cliffAdvancing || reversing || wallClose) {
      if (scareSinceMs == 0) scareSinceMs = nowMs;
      scareFaceUntil = nowMs + (uint32_t)SCARED_FACE_HOLD_MS;
    } else if (scareFaceUntil != 0 &&
               (int32_t)(nowMs - scareFaceUntil) >= 0) {
      scareFaceUntil = 0;
      scareSinceMs = 0;
    }
    const bool scareFaceHeld =
        scareFaceUntil != 0 && (int32_t)(nowMs - scareFaceUntil) < 0;

    EyeEmotion displayEmotion = EMOTION_IDLE;
    DriveMode displayMode = MODE_MANUAL;
    WheelMode wheelMode = WHEEL_STOP;
    int8_t leftMix = 0;  // payload for MANUAL / FIDGET / DIZZY only
    int8_t rightMix = 0;
    // When false at end of frame, neck eases back to 90° (default face-forward).
    bool neckPoseClaimed = false;

    if (cliffSafetyArmed && pickedUpAirborne) {
      // ≥5s lift → dizzy spirals + struggle kicks.
      displayEmotion = EMOTION_DIZZY_PICKUP;
      displayMode = MODE_SUSPENDED_AIR;
      float sway = sinf((float)nowMs * 0.0045f) * (float)DIZZY_PAN_DEG;
      activeCmd.targetPan = neckPanFromOffset(sway);
      neckPoseClaimed = true;
      const float kick = sinf((float)nowMs * 0.018f);
      leftMix = (int8_t)constrain((int)(kick * (float)DIZZY_WHEEL_KICK), -100, 100);
      rightMix = (int8_t)(-leftMix);
      wheelMode = WHEEL_DIZZY_KICK;
      lastUserActivityMs = nowMs;
      idleAction = 0;
      autoWheelL = 0;
      autoWheelR = 0;
    } else if (cliffSafetyArmed && liftScared) {
      // ≥2s lift → scared face only (wheels stopped while held).
      displayEmotion = EMOTION_SCARED_CLIFF;
      displayMode = MODE_SUSPENDED_AIR;
      wheelMode = WHEEL_STOP;
      leftMix = 0;
      rightMix = 0;
      float shake = sinf((float)nowMs * 0.006f) * (float)CLIFF_PANIC_PAN_DEG;
      activeCmd.targetPan = neckPanFromOffset(shake);
      neckPoseClaimed = true;
      lastUserActivityMs = nowMs;
      idleAction = 0;
      autoWheelL = 0;
      autoWheelR = 0;
    } else if (cliffAdvancing || reversing) {
      // One-shot cliff/wall escape pulse only — a stuck HIGH must not lock RC.
      displayMode = MODE_EMERGENCY_CLIFF;
      wheelMode =
          cliffAdvancing ? WHEEL_EQUAL_FORWARD : WHEEL_EQUAL_REVERSE;
      leftMix = 0;
      rightMix = 0;
      lastUserActivityMs = nowMs;
      idleAction = 0;
      autoWheelL = 0;
      autoWheelR = 0;
      displayEmotion = EMOTION_SCARED_CLIFF;
      float shake =
          sinf((float)nowMs * 0.008f) * (float)(CLIFF_PANIC_PAN_DEG / 2);
      activeCmd.targetPan = neckPanFromOffset(shake);
      neckPoseClaimed = true;
    } else if (sulking) {
      displayEmotion = EMOTION_ANGRY;
      displayMode = MODE_AUTONOMOUS;
      wheelMode = WHEEL_EQUAL_REVERSE;
      leftMix = 0;
      rightMix = 0;
      activeCmd.targetPan = neckPanFromOffset(-(float)IDLE_WIGGLE_PAN_DEG / 2.0f);
      neckPoseClaimed = true;
    } else if (angryLatched) {
      // Stay angry and still until touched.
      displayEmotion = EMOTION_ANGRY;
      displayMode = MODE_AUTONOMOUS;
      wheelMode = WHEEL_STOP;
      leftMix = 0;
      rightMix = 0;
      idleAction = 0;
      autoWheelL = 0;
      autoWheelR = 0;
    } else {
      if (userDriving) {
        wheelMode = WHEEL_MANUAL;
        if (activeCmd.directDrive) {
          leftMix = activeCmd.wheelLeft;
          rightMix = activeCmd.wheelRight;
          // Pure rotate on one stick → drive the other equal-opposite so both
          // wheels share power (L reverse + R forward = turn left).
          if (leftMix == 0 && rightMix != 0) leftMix = (int8_t)(-rightMix);
          else if (rightMix == 0 && leftMix != 0)
            rightMix = (int8_t)(-leftMix);
        } else {
          int8_t safeJoyY = activeCmd.joyY;
          if (safeJoyY > 0 && wallClose) safeJoyY = 0;
          // joyX>0 turn right (L fwd / R rev); joyX<0 turn left (L rev / R fwd).
          leftMix = (int8_t)constrain(safeJoyY + activeCmd.joyX, -100, 100);
          rightMix = (int8_t)constrain(safeJoyY - activeCmd.joyX, -100, 100);
        }
        // Wall red-zone: block forward drive, but never gut a pure rotate
        // (one FWD + one REV) into a single locked wheel.
        if (activeCmd.directDrive && wallClose) {
          const bool pureSpin = leftMix != 0 && rightMix != 0 &&
                                ((leftMix > 0) != (rightMix > 0));
          if (!pureSpin) {
            if (leftMix > 0) leftMix = 0;
            if (rightMix > 0) rightMix = 0;
          }
        }
        autoWheelL = 0;
        autoWheelR = 0;
        idleAction = 0;
        snPhase = 0; // yield smart nav to the user
      }

      // 3s brass hold → happy rotate for 3s, then stop. Light touch does not spin.
      if (touchSpinning && !userDriving && !wallClose) {
        displayEmotion = EMOTION_HAPPY;
        wheelMode = WHEEL_TOUCH_SPIN;
        leftMix = (int8_t)(-TOUCH_SPIN_SPEED);
        rightMix = (int8_t)TOUCH_SPIN_SPEED;
      }

      // Web stick owns wheels only while the user is driving (or recent stick
      // timeout). SoftAP connected alone must NOT kill idle fidget/roam.
      const bool canAutonomize =
          cliffSafetyArmed && !userDriving && !touched && !touchSpinning &&
          (nowMs > userEmotionUntil) && (nowMs > touchHappyUntil) &&
          !angryLatched && !sulking;

      if (canAutonomize) {
        const uint32_t idleFor = nowMs - lastUserActivityMs;
        displayMode = MODE_AUTONOMOUS;

        auto scheduleNext = [&]() {
          nextIdleActionMs =
              nowMs + (uint32_t)IDLE_ACTION_MIN_MS +
              (uint32_t)(esp_random() %
                         (IDLE_ACTION_MAX_MS - IDLE_ACTION_MIN_MS + 1));
        };

        // ---- Smart obstacle map: body ultrasonic (fixed forward).
        // Lower angle = right, higher = left (configured MIN/MAX kept).
        const uint8_t panL = neckPanFromOffset(-(float)NAV_SECTOR_PAN_DELTA_DEG);
        const uint8_t panC = (uint8_t)NECK_PAN_CENTER;
        const uint8_t panR = neckPanFromOffset((float)NAV_SECTOR_PAN_DELTA_DEG);
        const uint8_t sectorPan[3] = {panL, panC, panR};
        const uint16_t bodyFront = usonicMm;
        // Only start L/C/R escape scan when something is in the red-zone stop
        // range. Do NOT scan on CLEAR or a timer — that
        // spammed "looking for a way" with open space ahead.
        const bool needScan =
            wallClose && (wallScareUntil == 0) && (nowMs >= snNextScanMs);

        if (snPhase == 0 && needScan && idleAction != 3) {
          snPhase = 1;
          snSector = 0;
          snDist[0] = snDist[1] = snDist[2] = 2000;
          snPhaseUntil = nowMs + (uint32_t)NAV_SCAN_SETTLE_MS;
          activeCmd.targetPan = sectorPan[0];
          neckPoseClaimed = true;
          idleAction = 0;
          autoWheelL = 0;
          autoWheelR = 0;
          wheelMode = WHEEL_STOP; // looking for a way — wheels frozen
          leftMix = 0;
          rightMix = 0;
          displayEmotion = EMOTION_SCARED_CLIFF;
        }

        if (snPhase == 1) {
          // Pan head through L → C → R; sample body ultrasonic at each settle.
          // Abort immediately if the red-zone threat cleared mid-scan.
          if (!wallClose) {
            snPhase = 0;
            snNextScanMs = nowMs + (uint32_t)NAV_RESCAN_MS;
            activeCmd.targetPan = panC;
            neckPoseClaimed = true;
            autoWheelL = 0;
            autoWheelR = 0;
            displayEmotion = EMOTION_IDLE;
          } else {
            displayEmotion = EMOTION_SCARED_CLIFF;
            autoWheelL = 0;
            autoWheelR = 0;
            activeCmd.targetPan = sectorPan[snSector];
            neckPoseClaimed = true;
            if (nowMs >= snPhaseUntil) {
              uint16_t sample = usonicMm;
              if (snSector == 1 && bodyFront < sample) sample = bodyFront;
              if (sample < snDist[snSector]) snDist[snSector] = sample;
              snSector++;
              if (snSector >= 3) {
                snPhase = 2;
              } else {
                activeCmd.targetPan = sectorPan[snSector];
                snPhaseUntil = nowMs + (uint32_t)NAV_SCAN_SETTLE_MS;
              }
            }
          }
        } else if (snPhase == 2) {
          // Decide escape only while still in red zone; else cancel.
          autoWheelL = 0;
          autoWheelR = 0;
          if (!wallClose) {
            snPhase = 0;
            snNextScanMs = nowMs + (uint32_t)NAV_RESCAN_MS;
            activeCmd.targetPan = panC;
            neckPoseClaimed = true;
            displayEmotion = EMOTION_IDLE;
            Serial.println("[Nav] abort — red zone clear");
          } else {
            displayEmotion = EMOTION_SCARED_CLIFF;
            if (bodyFront < snDist[1]) snDist[1] = bodyFront;
            uint8_t best = 0;
            if (snDist[1] > snDist[best]) best = 1;
            if (snDist[2] > snDist[best]) best = 2;
            const bool boxed =
                snDist[0] < (uint16_t)USONIC_STOP_DIST_MM &&
                snDist[2] < (uint16_t)USONIC_STOP_DIST_MM &&
                (bodyFront < (uint16_t)USONIC_STOP_DIST_MM ||
                 snDist[1] < (uint16_t)USONIC_STOP_DIST_MM);
            Serial.printf(
                "[Nav] scan L=%u C=%u R=%u body=%u best=%u boxed=%d\n",
                (unsigned)snDist[0], (unsigned)snDist[1], (unsigned)snDist[2],
                (unsigned)bodyFront, (unsigned)best, boxed ? 1 : 0);
            // Escape = another soft reverse nibble only (no clockwise pivot).
            (void)best;
            (void)boxed;
            snPhase = 4;
            {
              const float escRevs =
                  (WALL_SCARE_REVS > WHEEL_AUTO_MAX_REVS) ? WHEEL_AUTO_MAX_REVS
                                                          : WALL_SCARE_REVS;
              const uint32_t revCap =
                  msForWheelRevs(escRevs, WHEEL_AUTO_REV_TRAVEL_PCT);
              const uint32_t escMs =
                  (NAV_ESCAPE_REV_MS > 0)
                      ? min((uint32_t)NAV_ESCAPE_REV_MS, revCap)
                      : revCap;
              snPhaseUntil = nowMs + escMs;
            }
            displayEmotion = EMOTION_SCARED_CLIFF;
            activeCmd.targetPan = panC;
            neckPoseClaimed = true;
          }
        } else if (snPhase == 3) {
          // Legacy turn phase disabled — sit still, then re-evaluate.
          displayEmotion = EMOTION_IDLE;
          autoWheelL = 0;
          autoWheelR = 0;
          activeCmd.targetPan = panC;
          neckPoseClaimed = true;
          snPhase = 0;
          snNextScanMs = nowMs + (uint32_t)WALL_REV_PAUSE_MS;
        } else if (snPhase == 4) {
          // Soft equal reverse nibble, then pause (bit-by-bit backing).
          displayEmotion = EMOTION_SCARED_CLIFF;
          wheelMode = WHEEL_EQUAL_REVERSE;
          autoWheelL = 0;
          autoWheelR = 0;
          leftMix = 0;
          rightMix = 0;
          activeCmd.targetPan = panC;
          neckPoseClaimed = true;
          if (nowMs >= snPhaseUntil) {
            snPhase = 0;
            snNextScanMs = nowMs + (uint32_t)WALL_REV_PAUSE_MS;
            wheelMode = WHEEL_STOP;
          }
        } else if (idleAction == 3 && nowMs < idleActionUntil) {
          displayEmotion = EMOTION_SLEEP;
          autoWheelL = 0;
          autoWheelR = 0;
        } else if (idleAction == 3 && nowMs >= idleActionUntil) {
          idleAction = 0;
          lastUserActivityMs = nowMs;
          sleepGateUntil = nowMs + (uint32_t)IDLE_SLEEP_AFTER_MS;
          scheduleNext();
          displayEmotion = EMOTION_IDLE;
        } else if (idleFor >= (uint32_t)IDLE_SLEEP_AFTER_MS &&
                   nowMs >= sleepGateUntil && idleAction != 3) {
          idleAction = 3;
          idleActionUntil = nowMs + (uint32_t)IDLE_SLEEP_MS_MIN +
                            (esp_random() % (uint32_t)(IDLE_SLEEP_MS_EXTRA + 1));
          displayEmotion = EMOTION_SLEEP;
          activeCmd.targetPan = NECK_PAN_CENTER;
          autoWheelL = 0;
          autoWheelR = 0;
        } else if ((wallClose || scareFaceHeld) && snPhase == 0 &&
                   idleAction != 3) {
          // Red-zone / scare latch: never paint IDLE between nibbles.
          displayEmotion = EMOTION_SCARED_CLIFF;
          idleAction = 0;
          autoWheelL = 0;
          autoWheelR = 0;
          wheelMode = WHEEL_STOP;
          leftMix = 0;
          rightMix = 0;
        } else if (idleAction != 0 && nowMs < idleActionUntil) {
          if (idleAction == 1) {
            displayEmotion = EMOTION_IDLE;
            float wiggle = sinf((float)nowMs * 0.007f) *
                           (float)IDLE_WIGGLE_PAN_DEG * (float)idleWiggleDir;
            activeCmd.targetPan = neckPanFromOffset(wiggle);
            neckPoseClaimed = true;
            autoWheelL = 0;
            autoWheelR = 0;
          } else if (idleAction == 2) {
            // Thinking face only — no wheel pivots while clear / thinking.
            displayEmotion = EMOTION_THINKING;
            autoWheelL = 0;
            autoWheelR = 0;
          } else if (idleAction == 4) {
            // Purposeful roam: both wheels forward together (not alternating).
            displayEmotion = EMOTION_IDLE;
            autoWheelL = 0;
            autoWheelR = 0;
            if (!obstacleAhead && !wallClose) wheelMode = WHEEL_EQUAL_FORWARD;
            else wheelMode = WHEEL_STOP;
          } else if (idleAction == 5 || idleAction == 6 || idleAction == 8) {
            // Purposeful reverse: both wheels reverse together (not alternating).
            displayEmotion = EMOTION_IDLE;
            autoWheelL = 0;
            autoWheelR = 0;
            wheelMode = WHEEL_EQUAL_REVERSE;
            activeCmd.targetPan = NECK_PAN_CENTER;
            neckPoseClaimed = true;
          } else if (idleAction == 9 || idleAction == 11) {
            // Random fidget ONLY — alternating L/R / fwd/rev pattern.
            displayEmotion = EMOTION_IDLE;
            autoWheelL = 0;
            autoWheelR = 0;
            if (!obstacleAhead && !wallClose) {
              wheelMode = WHEEL_FIDGET;
              leftMix = idleFidgetL;
              rightMix = idleFidgetR;
            } else {
              wheelMode = WHEEL_STOP;
            }
          } else if (idleAction == 10) {
            // Sit still between bursts.
            displayEmotion = EMOTION_IDLE;
            autoWheelL = 0;
            autoWheelR = 0;
          } else if (idleAction == 12) {
            displayEmotion = EMOTION_HAPPY;
            autoWheelL = 0;
            autoWheelR = 0;
            float wiggle = sinf((float)nowMs * 0.008f) * (float)IDLE_WIGGLE_PAN_DEG;
            activeCmd.targetPan = neckPanFromOffset(wiggle);
            neckPoseClaimed = true;
          }
        } else if (idleAction != 0) {
          idleAction = 0;
          autoWheelL = 0;
          autoWheelR = 0;
          activeCmd.targetPan = NECK_PAN_CENTER;
          displayEmotion = EMOTION_IDLE;
          scheduleNext();
        } else if (nowMs >= nextIdleActionMs) {
          const uint32_t roll = esp_random() % 100;
          auto pickFidgetBurst = [&](int8_t speed) {
            // Both wheels always move together:
            //   both forward, then both reverse
            //   left forward + right reverse, then the opposite spin
            const int8_t s = (int8_t)speed;
            uint8_t pat;
            if (idleFidgetFlipNext && idleFidgetPat >= 0) {
              pat = (uint8_t)(idleFidgetPat ^ 1);
              idleFidgetFlipNext = false;
            } else {
              const uint8_t family = (uint8_t)(esp_random() % 2);
              pat = (uint8_t)(family * 2);
              idleFidgetFlipNext = true;
            }
            idleFidgetPat = (int8_t)pat;
            switch (pat) {
            case 0: // both forward
              idleFidgetL = s;
              idleFidgetR = s;
              break;
            case 1: // both reverse
              idleFidgetL = (int8_t)(-s);
              idleFidgetR = (int8_t)(-s);
              break;
            case 2: // left forward, right reverse
              idleFidgetL = s;
              idleFidgetR = (int8_t)(-s);
              break;
            default: // left reverse, right forward
              idleFidgetL = (int8_t)(-s);
              idleFidgetR = s;
              break;
            }
          };
          // Random idle personality: emotions + neck + patterned wheel bursts.
          if (roll < 8) {
            idleAction = 10;
            idleActionUntil = nowMs + 1600 + (esp_random() % 1800);
          } else if (roll < 14) {
            idleAction = 2;  // brief thinking
            idleActionUntil = nowMs + (uint32_t)IDLE_THINK_MS;
          } else if (roll < 26) {
            idleAction = 12;  // happy + neck
            idleActionUntil = nowMs + 1200 + (esp_random() % 900);
          } else if (roll < 38) {
            idleAction = 1;  // neck wiggle
            idleWiggleDir = (esp_random() & 1) ? 1 : -1;
            idleActionUntil = nowMs + (uint32_t)IDLE_WIGGLE_MS;
          } else if (roll < 72) {
            if (obstacleAhead || wallClose) {
              idleAction = 2;
              idleActionUntil = nowMs + (uint32_t)IDLE_THINK_MS;
            } else {
              idleAction = 11;  // patterned dual-wheel fidget
              pickFidgetBurst(IDLE_FIDGET_SPEED);
              idleActionUntil =
                  nowMs + msForAutoWheelAction(
                              (idleFidgetL != 0) ? idleFidgetL : idleFidgetR);
            }
          } else if (roll < 90) {
            if (obstacleAhead || wallClose) {
              idleAction = 1;
              idleWiggleDir = (esp_random() & 1) ? 1 : -1;
              idleActionUntil = nowMs + (uint32_t)IDLE_WIGGLE_MS;
            } else {
              idleAction = 9;
              pickFidgetBurst(IDLE_SHUFFLE_SPEED);
              idleActionUntil =
                  nowMs + msForAutoWheelAction(
                              (idleFidgetL != 0) ? idleFidgetL : idleFidgetR);
            }
          } else if (roll < 96) {
            if (obstacleAhead || wallClose) {
              idleAction = 10;
              idleActionUntil = nowMs + 600;
            } else {
              idleAction = 8;
              idleFidgetL = 0;
              idleFidgetR = 0;
              idleActionUntil =
                  nowMs + msForAutoWheelAction(IDLE_ROAM_SPEED);
            }
          } else if (wallClose) {
            idleAction = 2;
            idleActionUntil = nowMs + (uint32_t)IDLE_THINK_MS;
          } else {
            idleAction = 4;
            idleFidgetL = 0;
            idleFidgetR = 0;
            idleActionUntil =
                nowMs + msForAutoWheelAction(IDLE_ROAM_SPEED);
          }
          displayEmotion = (idleAction == 2) ? EMOTION_THINKING
                           : (idleAction == 12) ? EMOTION_HAPPY
                                                : EMOTION_IDLE;
          scheduleNext();
        } else {
          // Waiting for next scheduled action — stay still.
          displayEmotion = EMOTION_IDLE;
          autoWheelL = 0;
          autoWheelR = 0;
        }

        // Nav scan / escape own the wheel mode — never copy autoWheel fidget
        // mixes into scare or "looking for a way".
        if (snPhase == 1 || snPhase == 2 || snPhase == 3) {
          wheelMode = WHEEL_STOP; // looking for a way: freeze
          leftMix = 0;
          rightMix = 0;
          autoWheelL = 0;
          autoWheelR = 0;
        } else if (snPhase == 4) {
          wheelMode = WHEEL_EQUAL_REVERSE; // escape reverse only
          leftMix = 0;
          rightMix = 0;
        } else if (wallClose) {
          // Red zone but between reverse nibbles: freeze (never forward).
          wheelMode = WHEEL_STOP;
          leftMix = 0;
          rightMix = 0;
          autoWheelL = 0;
          autoWheelR = 0;
        }
      } else if (touchSpinning) {
        displayEmotion = EMOTION_HAPPY;
      } else if (nowMs < touchHappyUntil) {
        displayEmotion = EMOTION_HAPPY;
      } else if (nowMs < userEmotionUntil) {
        displayEmotion = activeCmd.emotion;
      } else {
        displayEmotion = EMOTION_IDLE;
      }
    }

    // Hold-spin happy only when not in danger. Light tap never overrides scare.
    if (!airborneHeld && !reversing && !cliffAdvancing && !angryLatched &&
        !sulking && !wallClose && touchSpinning) {
      displayEmotion = EMOTION_HAPPY;
    } else if (!airborneHeld && !reversing && !cliffAdvancing &&
               !angryLatched && !sulking && nowMs < touchHappyUntil &&
               !wallClose && !scareFaceHeld) {
      displayEmotion = EMOTION_HAPPY;
    }

    // Confirmed scare owns the face (never switches to EMOTION_THINKING).
    if (cliffSafetyArmed && !airborneHeld && !packSettling &&
        (wallClose || reversing || cliffAdvancing || snPhase == 4 ||
         scareFaceHeld)) {
      displayMode = MODE_EMERGENCY_CLIFF;
      displayEmotion = EMOTION_SCARED_CLIFF;
    }

    // Pack soft-boot settle: motors + STBY stay off (IP5306 5V needs quiet).
    // Neck-only idle (wiggle / think / happy) may run after NECK_DELAY.
    if (packSettling && !userDriving) {
      wheelMode = WHEEL_STOP;
      autoWheelL = 0;
      autoWheelR = 0;
      snPhase = 0;
      if (idleAction == 4 || idleAction == 5 || idleAction == 6 ||
          idleAction == 8 || idleAction == 9 || idleAction == 11) {
        idleAction = 0;  // no wheel nibbles until settle ends
      }
    }

    // ---- Exclusive wheel-mode priority (cannot mix fidget into scare/nav) ----
    // Escape pulses own the wheels. A stuck HIGH cliff must not freeze RC forever.
    if (powerLock) {
      wheelMode = WHEEL_STOP;
      leftMix = 0;
      rightMix = 0;
    } else if (!airborneHeld) {
      if (cliffAdvancing) {
        wheelMode = WHEEL_EQUAL_FORWARD;
      } else if (reversing || snPhase == 4 || sulking) {
        wheelMode = WHEEL_EQUAL_REVERSE;
      } else if (userDriving) {
        wheelMode = WHEEL_MANUAL;
        // Front cliff → no forward into the drop. Back cliff → no reverse
        // into the drop. Pure rotate (L/R opposite) stays intact so both
        // wheels keep spinning FWD+REV instead of one locking up.
        const bool pureSpin = leftMix != 0 && rightMix != 0 &&
                              ((leftMix > 0) != (rightMix > 0));
        if (cliffFront && !cliffBack && !pureSpin) {
          if (leftMix > 0) leftMix = 0;
          if (rightMix > 0) rightMix = 0;
        }
        if (cliffBack && !cliffFront && !pureSpin) {
          if (leftMix < 0) leftMix = 0;
          if (rightMix < 0) rightMix = 0;
        }
      } else if (obstacleAhead || wallClose || snPhase == 1 ||
                 snPhase == 2 || snPhase == 3) {
        wheelMode = WHEEL_STOP;
      }
      if ((reversing || wallClose || cliffAdvancing) &&
          wheelMode == WHEEL_TOUCH_SPIN) {
        wheelMode = reversing ? WHEEL_EQUAL_REVERSE
                    : cliffAdvancing ? WHEEL_EQUAL_FORWARD
                                     : WHEEL_STOP;
      }
    }
    if (airborneHeld && !pickedUpAirborne) {
      wheelMode = WHEEL_STOP; // lift-scared: no wheels
    }
    // Nuclear lock: ultrasonic obstacle kills forward unless back-cliff escape.
    if (!userDriving && !airborneHeld && obstacleAhead && !cliffAdvancing) {
      if (wheelMode == WHEEL_EQUAL_FORWARD || wheelMode == WHEEL_FIDGET ||
          wheelMode == WHEEL_TOUCH_SPIN || wheelMode == WHEEL_MANUAL) {
        wheelMode = WHEEL_STOP;
      }
      if (wheelMode != WHEEL_EQUAL_REVERSE && wheelMode != WHEEL_STOP) {
        wheelMode = WHEEL_STOP;
      }
    }

    // Light brass tap: one short pan, then center. Rotate only after a 3s hold.
    if (nowMs < touchPanUntil && !airborneHeld && !reversing &&
        !cliffAdvancing && !wallClose && !scareFaceHeld && !touchSpinning) {
      const float span = (float)TOUCH_PAN_MS;
      float u = 1.0f - (float)(touchPanUntil - nowMs) / span;
      if (u < 0) u = 0;
      if (u > 1) u = 1;
      float touchPan = sinf(u * 3.1415926f) * (float)IDLE_WIGGLE_PAN_DEG;
      activeCmd.targetPan = neckPanFromOffset(touchPan);
      neckPoseClaimed = true;
    }

    // Brief emotional neck react after happy/angry spoken replies (slow = soft load).
    if (!neckPoseClaimed && emoReactUntil != 0 && nowMs < emoReactUntil) {
      // Soft envelope so the swing eases in/out instead of snapping at t0.
      const float span = (float)EMO_REACT_MS;
      float u = 1.0f - (float)(emoReactUntil - nowMs) / span;
      if (u < 0) u = 0;
      if (u > 1) u = 1;
      const float envelope = sinf(u * 3.1415926f);
      float reactPan =
          sinf((float)nowMs * 0.004f) * (float)EMO_REACT_PAN_DEG * envelope;
      activeCmd.targetPan = neckPanFromOffset(reactPan);
      neckPoseClaimed = true;
    } else if (emoReactUntil != 0 && nowMs >= emoReactUntil) {
      emoReactUntil = 0;
    }

    // Default face-forward: ease neck back to 90° unless a behavior/user pan
    // needs a directed pose this frame.
    if (!neckPoseClaimed) {
      if (displayMode == MODE_MANUAL && lastUserPanMs != 0 &&
          (nowMs - lastUserPanMs) < 400 &&
          abs((int)lastUserPan - (int)NECK_PAN_CENTER) > 1) {
        activeCmd.targetPan = lastUserPan;
      } else {
        activeCmd.targetPan = NECK_PAN_CENTER;
      }
    }

    if (nowMs < userEmotionUntil &&
        displayEmotion != EMOTION_SCARED_CLIFF &&
        displayEmotion != EMOTION_DIZZY_PICKUP &&
        displayEmotion != EMOTION_ANGRY) {
      displayEmotion = activeCmd.emotion;
    }

    activeCmd.emotion = displayEmotion;
    activeCmd.mode = displayMode;
    // Pair the face with its cute cue. Core 0 plays it, so the 60FPS loop and
    // the speaker never fight, and speech always wins (ear-busy gate).
    {
      static EyeEmotion lastCueEmotion = EMOTION_IDLE;
      static uint32_t lastCueAtMs = 0;
      // A cue silences the drivetrain. Never let that hold back a cliff escape
      // or an airborne struggle — the scared cue waits until the robot is back
      // on the desk, then plays as the reaction.
      const bool cueWouldBlockEscape =
          displayEmotion == EMOTION_SCARED_CLIFF &&
          (reversing || cliffAdvancing || (airborneHeld && !pickedUpAirborne));
      // Sequence (1.4.1): trigger -> park wheels + neck -> draw the face ->
      // request the sound -> hold motion until the sound has ended. The
      // emotion's wheel/neck action then runs with the amp already idle.
      // The boot "happy" face stays silent (no amp inside the boot window).
      const bool bootQuiet =
          bootEmotionStartMs == 0 ||
          (uint32_t)(nowMs - bootEmotionStartMs) < 3000UL;
      // Voice/mic owns the amp: the emotion shows face-only, its chirp is
      // dropped (not replayed after the voice ends).
      if (bootQuiet || penbotAudioHold() || penbotEarBusy() ||
          penbotVoiceTurnLocked()) {
        lastCueEmotion = displayEmotion;
      } else if (networkReady && !packSettling && !gWifiConnecting &&
          !gWifiJoinQuietLoads && cuePlaybackAllowed() &&
          !penbotAudioHold() && !penbotEarBusy() &&
          !penbotVoiceTurnLocked() &&
          displayEmotion != lastCueEmotion &&
          (uint32_t)(nowMs - lastCueAtMs) >= (uint32_t)CUE_MIN_GAP_MS &&
          !cueWouldBlockEscape) {
        lastCueEmotion = displayEmotion;
        if (displayEmotion == EMOTION_HAPPY || displayEmotion == EMOTION_ANGRY ||
            displayEmotion == EMOTION_THINKING ||
            displayEmotion == EMOTION_SCARED_CLIFF ||
            displayEmotion == EMOTION_DIZZY_PICKUP) {
          const uint16_t cueMs = cueDurationMs((uint8_t)displayEmotion);
          // Motors + servo off BEFORE the face push and before the amp wakes.
          writeStopMotors();
          releaseNeck();
          powerLock = true;
          if (!penbotUsbRail() && !activeCmd.showPairingQr) {
            int16_t preLookX = (int16_t)((smoothPan - NECK_PAN_CENTER) * 0.55f);
            renderProceduralEyes(displayEmotion, frameTick, batteryPct, preLookX,
                                 batteryValid, batteryCharging);
            lastEyePushMs = nowMs;
          }
          penbotRequestEmotionCue((uint8_t)displayEmotion);
          cueMotionHoldUntil =
              nowMs + (uint32_t)cueMs + (uint32_t)CUE_MOTION_SETTLE_MS;
          if (idleAction >= 4 && idleAction <= 12 && idleActionUntil != 0 &&
              (int32_t)(idleActionUntil - nowMs) > 0) {
            idleActionUntil += (uint32_t)cueMs + (uint32_t)CUE_MOTION_SETTLE_MS;
          }
          lastCueAtMs = nowMs;
        }
      } else if (displayEmotion == EMOTION_IDLE || displayEmotion == EMOTION_SLEEP) {
        // Re-arm so the same emotion chirps again next time it triggers.
        lastCueEmotion = displayEmotion;
      }
    }
    if ((voiceListenUntil && nowMs < voiceListenUntil) || penbotVoiceSessionHold()) {
      if (wheelMode != WHEEL_MANUAL && wheelMode != WHEEL_EQUAL_REVERSE &&
          wheelMode != WHEEL_EQUAL_FORWARD && wheelMode != WHEEL_DIZZY_KICK) {
        wheelMode = WHEEL_STOP;
      }
    }
    // Exclusive wheel dispatch — one mode only, no mixing.
    // Hard rule on pack: amp/mic, neck servo, and N20s never draw together.
    // If a table-edge emergency needs the wheels while a cue is playing, abort
    // the cue first so amp + N20s never stack.
    if (powerLock && (cliffAdvancing || reversing)) {
      if (penbotCueHold()) gCueAbort = true;
      gCueReq = 0xFF;  // drop a queued cue so it cannot start over the escape
      if (!penbotAudioHold()) {
        // Table edge wins over STT/session; amp still exclusive with N20s.
        powerLock = false;
        cueMotionHoldUntil = 0;
      }
    }
    // Any wheel command sheds the neck first (setWheels also releases).
    const bool wantWheels =
        wheelMode != WHEEL_STOP &&
        (cliffAdvancing || reversing || wheelMode == WHEEL_MANUAL ||
         wheelMode == WHEEL_EQUAL_REVERSE || wheelMode == WHEEL_EQUAL_FORWARD ||
         wheelMode == WHEEL_DIZZY_KICK || wheelMode == WHEEL_FIDGET ||
         wheelMode == WHEEL_TOUCH_SPIN);
    if (wantWheels && gNeckActiveNow) releaseNeck();

    if (powerLock) {
      writeStopMotors();
      releaseNeck();
    } else {
      switch (wheelMode) {
      case WHEEL_EQUAL_REVERSE:
        // Ultrasonic red-zone / front-right cliff / nav escape / sulk.
        setWheels((int8_t)(-WALL_REV_SPEED), (int8_t)(-WALL_REV_SPEED), false,
                  true);
        break;
      case WHEEL_EQUAL_FORWARD:
        if (cliffAdvancing) {
          // Back-left cliff: matched forward onto the desk.
          setWheels((int8_t)CLIFF_ESCAPE_SPEED, (int8_t)CLIFF_ESCAPE_SPEED, false,
                    false);
          break;
        }
        if (obstacleAhead || wallClose) {
          setWheels(0, 0, true, false);
          break;
        }
        // Idle roam / path creep: both forward together.
        setWheels((int8_t)IDLE_ROAM_SPEED, (int8_t)IDLE_ROAM_SPEED, false,
                  false);
        break;
      case WHEEL_STOP:
        setWheels(0, 0, true, false);
        setWifiDriveLoad(false);
        setCpuDriveLoad(false);
        break;
      case WHEEL_MANUAL:
        setWheels(leftMix, rightMix, true, false);
        break;
      case WHEEL_FIDGET:
        // Idle nibbles + touch/lift reactions: auto floor
        // (WHEEL_AUTO_BREAKAWAY_PCT), not web duty.
        setWheels(leftMix, rightMix, false, false, false);
        break;
      case WHEEL_TOUCH_SPIN:
        setWheels(leftMix, rightMix, false, false, false);
        break;
      case WHEEL_DIZZY_KICK:
        setWheels(leftMix, rightMix, false, false, false);
        break;
      default:
        writeStopMotors();
        break;
      }
    }

    // F. Neck pan. Freeze on battery during wheel inrush and Wi-Fi association;
    // reduce motion and radio load to protect the shared 5V rail.
    float panTarget = constrain(activeCmd.targetPan, NECK_PAN_MIN, NECK_PAN_MAX);
    // Auto-center: the neck never stays parked off-center. Once it has reached
    // a commanded angle it holds NECK_AUTO_CENTER_MS, then eases back to
    // center until a new angle is commanded. A watchdog covers the case where
    // it was frozen (wheels/audio) and never arrived.
    {
      static float lastCmdPan = (float)NECK_PAN_CENTER;
      static uint32_t cmdPanSinceMs = 0;
      static uint32_t panArrivedMs = 0;
      static bool panAutoCentered = false;
      if (fabsf(panTarget - lastCmdPan) > 1.0f) {
        lastCmdPan = panTarget;
        cmdPanSinceMs = nowMs;
        panArrivedMs = 0;
        panAutoCentered = false;
      }
      const bool cmdOffCenter =
          fabsf(panTarget - (float)NECK_PAN_CENTER) > NECK_RELEASE_SETTLE_DEG;
      if (cmdOffCenter && !panAutoCentered) {
        if (fabsf(smoothPan - panTarget) <= NECK_RELEASE_SETTLE_DEG) {
          if (panArrivedMs == 0) panArrivedMs = nowMs ? nowMs : 1;
          if ((nowMs - panArrivedMs) >= (uint32_t)NECK_AUTO_CENTER_MS)
            panAutoCentered = true;
        } else if ((nowMs - cmdPanSinceMs) >=
                   (uint32_t)NECK_AUTO_CENTER_WATCHDOG_MS) {
          panAutoCentered = true;
        }
      }
      if (panAutoCentered) panTarget = (float)NECK_PAN_CENTER;
    }
    const bool wheelsMoving = fabsf(smoothWheelL) > 0.5f || fabsf(smoothWheelR) > 0.5f;
    const bool onUsb = penbotUsbRail();
    if (powerLock) {
      writeStopMotors();
      releaseNeck();
    }
    const bool safetyFace =
        activeCmd.emotion == EMOTION_SCARED_CLIFF ||
        activeCmd.emotion == EMOTION_DIZZY_PICKUP ||
        activeCmd.emotion == EMOTION_ANGRY;
    const bool playfulMove = activeCmd.mode == MODE_AUTONOMOUS || safetyFace;
    static uint32_t neckThawAtMs = 0;
    if (wheelsMoving) neckThawAtMs = nowMs + 200u; // 5V rail recover after VM inrush
    // While someone is speaking to the robot, the neck stays still (servo
    // whine would mask the wake name and abort the capture).
    const bool listenQuiet =
        voiceListenUntil != 0 && (int32_t)(nowMs - voiceListenUntil) < 0;
    const bool neckFrozen =
        listenQuiet ||
        (!onUsb &&
        ((NECK_FREEZE_WHILE_WHEELS_BAT &&
          (wheelsMoving || (int32_t)(nowMs - neckThawAtMs) < 0)) ||
         (NECK_FREEZE_DURING_WIFI_JOIN_BAT && gWifiConnecting) ||
         (NECK_FREEZE_DURING_AUDIO_BAT && powerLock) ||
         (NECK_FREEZE_WHILE_WIFI_HOLD_BAT && gHomeWifiConnected &&
          (wheelsMoving || powerLock))));
    // True on-demand neck servo power: ONLY attach while actively panning to a
    // new angle, detach 450ms after settling (0 mA hold current), and release
    // immediately whenever wheels or audio own the battery!
    const float panErr = fabsf(smoothPan - panTarget);
    if (!neckFrozen && !powerLock) {
      if (panErr > NECK_RELEASE_SETTLE_DEG) {
        attachNeck();
        if (neckAttached) {
          static uint32_t lastNeckStepMs = 0;
          if ((nowMs - lastNeckStepMs) >= (uint32_t)NECK_STEP_MS) {
            lastNeckStepMs = nowMs;
            const bool packNeck = !onUsb;
            const float ease =
                packNeck ? NECK_PAN_EASE_BAT : NECK_PAN_EASE;
            float nextPan = easeValue(smoothPan, panTarget, ease);
            float delta = nextPan - smoothPan;
            const float dir = (delta >= 0.0f) ? 1.0f : -1.0f;
            // Soften near configured stops so right (MIN) never gets slammed.
            const float room =
                (dir < 0.0f) ? (smoothPan - (float)NECK_PAN_MIN)
                             : ((float)NECK_PAN_MAX - smoothPan);
            float maxStep = (float)NECK_MAX_STEP_DEG;
            if (room < NECK_LIMIT_SOFT_ZONE_DEG && NECK_LIMIT_SOFT_ZONE_DEG > 0.1f) {
              maxStep *= room / NECK_LIMIT_SOFT_ZONE_DEG;
              if (maxStep < 0.35f) maxStep = 0.35f;
            }
            if (fabsf(delta) > maxStep) delta = dir * maxStep;
            nextPan = smoothPan + delta;
            if ((dir > 0.0f && nextPan > panTarget) ||
                (dir < 0.0f && nextPan < panTarget)) {
              nextPan = panTarget;
            }
            nextPan = constrain(nextPan, (float)NECK_PAN_MIN, (float)NECK_PAN_MAX);
            smoothPan = nextPan;
            servoNeckPan.write((int)lroundf(smoothPan));
          }
          neckSettledSince = 0;
        }
      } else {
        smoothPan = panTarget;
        if (neckSettledSince == 0) neckSettledSince = nowMs;
        if (neckAttached &&
            (nowMs - neckSettledSince) >= (uint32_t)NECK_RELEASE_IDLE_MS) {
          releaseNeck();
        } else if (neckAttached) {
          servoNeckPan.write((int)lroundf(smoothPan));
        }
      }
    } else if (neckAttached) {
      // Wheels, Wi-Fi join, or audio active on pack: shed 5V servo hold current now!
      releaseNeck();
      neckSettledSince = 0;
    }

    const bool neckMoving =
        neckAttached && fabsf(smoothPan - panTarget) > NECK_RELEASE_SETTLE_DEG;
    gNeckPowerShedNow =
        neckAttached &&
        (neckMoving ||
         fabsf(smoothPan - (float)NECK_PAN_CENTER) > NECK_RELEASE_SETTLE_DEG);

    // Pack BLK policy: absolute flat BAT (setBacklightDuty hard-pins). USB only
    // may cruise. Never climb after motion — that brightness flash reboots pack.
    {
      static bool wasHeavyMotion = false;
      static uint32_t postMotionEyeUntil = 0;
      const bool heavyMotion = wheelsMoving || gWheelsActiveNow || neckMoving;
      if (!onUsb && heavyMotion) {
        noteBlkRaiseHold(TFT_BLK_RAISE_HOLD_MS);
        postMotionEyeUntil = nowMs + (uint32_t)PACK_POST_MOTION_EYE_MS;
      }
      if (!onUsb && wasHeavyMotion && !heavyMotion) {
        noteCapRechargeWindow((uint32_t)PACK_POST_MOTION_CAP_MS);
        noteBlkRaiseHold(TFT_BLK_RAISE_HOLD_MS);
        postMotionEyeUntil = nowMs + (uint32_t)PACK_POST_MOTION_EYE_MS;
        releaseNeck();  // never stack SG90 attach right after VM unload
      }
      wasHeavyMotion = heavyMotion;
      gPostMotionEyeHold =
          !onUsb && postMotionEyeUntil != 0 &&
          (int32_t)(nowMs - postMotionEyeUntil) < 0;
      if (onUsb) {
        if (penbotCueHold()) setBacklightDuty(TFT_BLK_DUTY_CUE);
        else if (heavyMotion || powerLock)
          setBacklightDuty(TFT_BLK_DUTY_DRIVE_BAT);
        else
          setBacklightDuty(TFT_BLK_DUTY_USB, false);
      } else {
        setBacklightDuty(TFT_BLK_DUTY_BAT, false);
      }
    }
    setCpuDriveLoad(!onUsb && wheelsMoving);
    setWifiDriveLoad(!onUsb && (wheelsMoving || powerLock));
    gCrumb.upMs = nowMs;
    gCrumb.emotion = (uint8_t)activeCmd.emotion;
    gCrumb.flags = (uint8_t)((gWheelsActiveNow ? 0x01 : 0) | (neckAttached ? 0x02 : 0) |
                             (penbotAudioHold() ? 0x04 : 0) |
                             (penbotCueHold() ? 0x08 : 0) |
                             (penbotEarBusy() ? 0x10 : 0) | (onUsb ? 0x20 : 0));

#if PIN_IP5306_KEY >= 0
    {
      static bool keyInited = false;
      static uint32_t keyPulseUntil = 0;
      static uint32_t keyNextMs = 0;
      if (!keyInited) {
        pinMode(PIN_IP5306_KEY, INPUT);  // hi-Z; KEY is active-low
        keyInited = true;
        keyNextMs = nowMs + 2000;
      }
      if (keyPulseUntil != 0 && (int32_t)(nowMs - keyPulseUntil) >= 0) {
        pinMode(PIN_IP5306_KEY, INPUT);
        keyPulseUntil = 0;
        keyNextMs = nowMs + (uint32_t)IP5306_KEY_PERIOD_MS;
      } else if (keyPulseUntil == 0 && (int32_t)(nowMs - keyNextMs) >= 0) {
        pinMode(PIN_IP5306_KEY, OUTPUT);
        digitalWrite(PIN_IP5306_KEY, LOW);
        keyPulseUntil = nowMs + (uint32_t)IP5306_KEY_PULSE_MS;
      }
    }
#endif

    int16_t lookX = (int16_t)((smoothPan - NECK_PAN_CENTER) * 0.55f + activeCmd.joyX * 0.12f);

    // G. Pack fuel gauge (boost LED / optional ADC) — poll ~6 Hz.
    if (frameTick % 10 == 0) {
#if PIN_BATTERY_ADC >= 0
      bool chg = false;
      const bool holdPct =
          (BATTERY_DRIVE_HOLD != 0) && wheelsMoving;
      // Servo load sags the pack — don't flip charge bolt while driving.
      const bool freezeChargeEdge = wheelsMoving;
      static bool wasCharging = false;
      readBatterySense(batteryPct, batteryValid, chg, batteryMv, holdPct,
                       freezeChargeEdge, onUsb);
      batteryCharging = chg;
      if (batteryCharging && !wasCharging && !airborneHeld && !angryLatched) {
        // TP4056 (or CHRG pin) only — never ESP COM.
        touchHappyUntil = nowMs + (uint32_t)BATTERY_CHARGE_HAPPY_MS;
        activeCmd.emotion = EMOTION_HAPPY;
        lastUserActivityMs = nowMs;
        Serial.println("[Core 1] Charging detected → HAPPY");
      }
      wasCharging = batteryCharging;
      static uint8_t batLogDiv = 0;
      if ((++batLogDiv % 6) == 0) {
        Serial.printf(
            "[Core 1] Batt %s  pack=%umV  %u%%  hold=%d chg=%d usb=%d\n",
            batteryValid ? "OK" : "INVALID", (unsigned)batteryMv,
            (unsigned)batteryPct, holdPct ? 1 : 0, batteryCharging ? 1 : 0,
            onUsb ? 1 : 0);
      }
#else
      batteryCharging = detectBatteryChargePin();
      batteryValid = false;
      batteryPct = 0;
      batteryMv = 0;
#endif
    }
    // Re-assert brownout disable often (WiFi/IDF can restore it; dual servos need it off).
    if (wheelsMoving || (frameTick % 30 == 0)) disableBrownoutDetector();

    // H. Render procedural eyes (or pairing QR). Throttle TFT push on pack /
    // while driving — servo loop still runs every ~16ms for safety.
    uint32_t eyePeriodMs = (uint32_t)EYE_PERIOD_USB_MS;
    static uint32_t eyesDriveSinceMs = 0;
    if (!onUsb && wheelsMoving) {
      if (eyesDriveSinceMs == 0) eyesDriveSinceMs = nowMs;
    } else if (!gPostMotionEyeHold) {
      eyesDriveSinceMs = 0;
    }
    if (penbotCueHold()) {
      eyePeriodMs = (uint32_t)(onUsb ? EYE_PERIOD_CUE_MS : EYE_PERIOD_CUE_BAT_MS);
    } else if (powerLock) eyePeriodMs = 250;  // freeze TFT SPI while speaking
    else if (packSettling) eyePeriodMs = (uint32_t)BOOT_PACK_EYE_PERIOD_MS;
    else if (!onUsb && (wheelsMoving || gPostMotionEyeHold)) {
      // During/after drive: keep eye SPI throttled so stop≠SPI+rail spike.
      const bool longDrive =
          eyesDriveSinceMs != 0 &&
          (nowMs - eyesDriveSinceMs) >= (uint32_t)WHEEL_SUSTAIN_DERATE_MS;
      eyePeriodMs = longDrive ? (uint32_t)EYE_PERIOD_SUSTAIN_DRIVE_BAT_MS
                              : (uint32_t)EYE_PERIOD_DRIVE_BAT_MS;
    } else if (!onUsb) {
      eyePeriodMs = (uint32_t)EYE_PERIOD_BAT_MS;
    }
    const bool clockActive = ((int32_t)(nowMs - clockShowUntilMs) < 0);
    const bool spotifyActive = ((int32_t)(nowMs - spotifyShowUntilMs) < 0);
    const bool faceOverlay =
        activeCmd.showPairingQr || clockActive || spotifyActive;
    // On pack, freeze eye SPI completely during ANY audio/cue hold (1.3.37 rule:
    // never stack 115KB Octal PSRAM->SPI transfers on MAX98357A 3V3 draw).
    // Same rule while the radio is joining/associating: a 115KB PSRAM->SPI push
    // every 80ms on top of a Wi-Fi TX burst is what tips the pack rail over.
    const bool radioStaging = (gWifiConnecting || gWifiJoinQuietLoads);
    // Pack: never stack 115KB PSRAM→SPI eye push with live N20s (3V3 + VM).
    const bool wheelsHot =
        !onUsb && (wheelsMoving || gWheelsActiveNow);
    // Scared/dizzy/angry must show WHILE the escape runs, not after the wheels
    // stop. Coast the N20s for the push (STBY low) so SPI never stacks on a
    // live motor; setWheels re-asserts duty on the next frame.
    static int lastEyeEmotion = -1;
    static uint32_t lastSafetyPushMs = 0;
    const bool safetyPushDue =
        wheelsHot && safetyFace && !faceOverlay && !powerLock &&
        ((int)activeCmd.emotion != lastEyeEmotion ||
         (nowMs - lastSafetyPushMs) >= (uint32_t)EYE_SAFETY_PUSH_BAT_MS);
    const bool pushEyes =
        !radioStaging && (!wheelsHot || safetyPushDue) &&
        (faceOverlay || !powerLock || (onUsb && penbotCueHold())) &&
        (safetyPushDue || (lastEyePushMs == 0) ||
         ((nowMs - lastEyePushMs) >= eyePeriodMs) ||
         (!packSettling && faceOverlay));
    if (pushEyes) {
      lastEyePushMs = nowMs;
      if (safetyPushDue) {
        lastSafetyPushMs = nowMs;
        writeMotorPair(PIN_MOT_AIN1, PIN_MOT_AIN2, 0);
        writeMotorPair(PIN_MOT_BIN1, PIN_MOT_BIN2, 0);
        setMotorEnable(false);
        vTaskDelay(pdMS_TO_TICKS(EYE_SAFETY_COAST_MS));
      }
      lastEyeEmotion = (int)activeCmd.emotion;
      bool welcomeDrawn = false;
#if BOOT_PACK_LIGHT_WELCOME
      // Silent pack welcome: replaces the settle-period eye frames once SoftAP
      // is up. Same BLK, same push cadence as the eyes it replaces, no amp,
      // motors/neck still parked. Dropped at once if anything else needs the
      // screen or the rail.
      static bool packWelcomeDone = false;
      static uint32_t packWelcomeStartMs = 0;
      if (!onUsb && !packWelcomeDone && networkReady) {
        if (safetyFace || powerLock || wheelsHot || clockActive ||
            spotifyActive) {
          packWelcomeDone = true;
        } else {
          if (packWelcomeStartMs == 0) packWelcomeStartMs = nowMs ? nowMs : 1;
          welcomeDrawn = renderWelcomeAnimation(
              nowMs - packWelcomeStartMs, (uint32_t)BOOT_PACK_WELCOME_MS);
          if (!welcomeDrawn) packWelcomeDone = true;
        }
      }
#endif
      if (welcomeDrawn) {
        // frame already pushed by renderWelcomeAnimation
      } else if (activeCmd.showPairingQr) {
        char qrTarget[64];
        snprintf(qrTarget, sizeof(qrTarget), "WIFI:S:%s;T:WPA;P:%s;;",
                 PENBOT_AP_SSID, PENBOT_AP_PASS);
        renderPairingScreen(qrTarget, PENBOT_AP_SSID, PENBOT_AP_PASS,
                            "http://192.168.4.1", batteryPct, batteryValid,
                            batteryCharging);
      } else if (clockActive) {
        // Prefer clock over Spotify when both overlap (time ask wins).
        renderDigitalClock(batteryPct, batteryValid, batteryCharging);
      } else if (spotifyActive) {
        renderSpotifyNowPlaying(frameTick, batteryPct, batteryValid, batteryCharging);
      } else {
        renderProceduralEyes(activeCmd.emotion, frameTick, batteryPct, lookX,
                             batteryValid, batteryCharging);
      }
      // Never re-assert motors on the same tick as a full-frame SPI push.
    }

    // I. Telemetry
    if (xSemaphoreTake(telemetryMutex, pdMS_TO_TICKS(5)) == pdTRUE) {
      globalTelemetry.tofDistanceMm = distMm;
      globalTelemetry.usonicDistanceMm = usonicMm;
      globalTelemetry.cliffLeftTriggered = cliffBack;   // back-left TCRT
      globalTelemetry.cliffRightTriggered = cliffFront; // front-right TCRT
      globalTelemetry.cliffFrontRaw = cliffFrontRaw;
      globalTelemetry.cliffBackRaw = cliffBackRaw;
      // Send the live sensor reading (front ADC / back mapped band) so the
      // dashboard keeps a real-time range value for tuning. Trip state is
      // still carried by cliffFrontRaw/cliffBackRaw and the boolean flags.
      // Live sensor values for dashboard: front ADC_2_5db, back A0 ADC_11db.
      globalTelemetry.cliffFrontMm = frontAdc;
      globalTelemetry.cliffBackMm = backRaw11;
      globalTelemetry.pickedUpAirborne = airborneHeld;
      globalTelemetry.touchActive = touched;
      globalTelemetry.currentPan = (uint8_t)smoothPan;
      globalTelemetry.currentTilt = 90;
      globalTelemetry.currentEmotion = activeCmd.emotion;
      globalTelemetry.currentMode = activeCmd.mode;
      globalTelemetry.wheelLeftSpeed = (int8_t)constrain((int)lroundf(smoothWheelL), -100, 100);
      globalTelemetry.wheelRightSpeed = (int8_t)constrain((int)lroundf(smoothWheelR), -100, 100);
      globalTelemetry.showPairingQr = activeCmd.showPairingQr;
      globalTelemetry.showClock = ((int32_t)(nowMs - clockShowUntilMs) < 0);
      globalTelemetry.showSpotify = ((int32_t)(nowMs - spotifyShowUntilMs) < 0);
      portENTER_CRITICAL(&spotifyMux);
      strlcpy(globalTelemetry.spotifyTitle, gSpotifyTitle,
              sizeof(globalTelemetry.spotifyTitle));
      strlcpy(globalTelemetry.spotifyArtist, gSpotifyArtist,
              sizeof(globalTelemetry.spotifyArtist));
      portEXIT_CRITICAL(&spotifyMux);
      globalTelemetry.freePsramBytes = ESP.getFreePsram();
      globalTelemetry.batteryPercent = batteryPct;
      globalTelemetry.batteryMv = (uint16_t)batteryMv;
      globalTelemetry.batteryValid = batteryValid;
      globalTelemetry.batteryCharging = batteryCharging;
      strlcpy(globalTelemetry.botName, globalBotName, sizeof(globalTelemetry.botName));
      xSemaphoreGive(telemetryMutex);
    }

    // Keep ~60Hz: delay only the remaining slice (never add 16ms on top of work)
    const uint32_t elapsed = millis() - frameStartMs;
    if (elapsed < 16) vTaskDelay(pdMS_TO_TICKS(16 - elapsed));
    else vTaskDelay(pdMS_TO_TICKS(1));
  }
}

// ============================================================================
// CORE 0 TASK: WI-FI CAPTIVE PORTAL, ASYNC WEB SERVER & WEBSOCKET HUB
// ============================================================================
void onWsEvent(AsyncWebSocket * /*server*/, AsyncWebSocketClient * /*client*/,
               AwsEventType type, void * /*arg*/, uint8_t *data, size_t len) {
  if (type == WS_EVT_DATA) {
    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, data, len);
    if (!err) {
      if (doc["voiceName"].is<const char *>() || !doc["voicePitch"].isNull() ||
          !doc["voiceSpeed"].isNull() || !doc["voiceRate"].isNull() ||
          !doc["voiceVol"].isNull() || !doc["voicePreset"].isNull()) {
        float pitch = globalVoiceConfig.pitch;
        float speed = globalVoiceConfig.speed;
        uint8_t volume = globalVoiceConfig.volume;
        uint8_t preset = globalVoiceConfig.preset;
        if (!doc["voicePitch"].isNull()) pitch = doc["voicePitch"];
        if (!doc["voiceSpeed"].isNull()) speed = doc["voiceSpeed"];
        else if (!doc["voiceRate"].isNull()) speed = doc["voiceRate"];
        if (!doc["voiceVol"].isNull()) volume = doc["voiceVol"];
        if (!doc["voicePreset"].isNull()) preset = doc["voicePreset"];
        aiNoteVoice(doc["voiceName"] | globalVoiceConfig.voiceName, pitch, speed, volume, preset);
      }

      if (doc["aiReset"] | false) aiResetToDefault();

      if (doc["aiProvider"].is<const char *>() || doc["aiModel"].is<const char *>() ||
          doc["aiBaseUrl"].is<const char *>()) {
        aiNoteProvider(doc["aiProvider"] | "", doc["aiBaseUrl"] | "", doc["aiModel"] | "");
      }
      if (doc["apiKey"].is<const char *>()) aiNoteKey(doc["apiKey"]);
      // Gemini + Groq multi-key save + optional NexusLink:
      // {aiKeys:{gemini:[..5], groq:[..5]}, aiModels:{...}, nexuslink:{baseUrl,model,apiKey}}
      if (doc["aiKeys"].is<JsonObject>() || doc["nexuslink"].is<JsonObject>()) {
        bool any = false;
        if (doc["aiKeys"].is<JsonObject>()) {
          JsonObject keysObj = doc["aiKeys"];
          static const char *const kKeyProviders[] = {"gemini", "groq"};
          for (const char *p : kKeyProviders) {
            if (!keysObj[p].is<JsonArray>()) continue;
            const char *keys[AI_KEY_SLOTS] = {};
            size_t n = 0;
            JsonArray arr = keysObj[p].as<JsonArray>();
            for (JsonVariant v : arr) {
              const char *k = v.as<const char *>();
              if (k && strlen(k) >= 8 && n < AI_KEY_SLOTS) keys[n++] = k;
            }
            aiNoteProviderKeys(p, keys, n, doc["aiModels"][p] | "");
            any = true;
          }
        }
        if (doc["nexuslink"].is<JsonObject>()) {
          JsonObject nx = doc["nexuslink"];
          aiNoteNexusLink(nx["baseUrl"] | "", nx["model"] | "nexuslink", nx["apiKey"] | "");
          any = true;
        }
        if (any && (doc["aiKeysApply"] | true)) {
          aiApplyKeySave();
          if (aiProviderIsSaved("nexuslink") && !aiProviderIsSaved("gemini") &&
              !aiProviderIsSaved("groq")) {
            aiRequestLinkCheck();
          }
        }
      }
      if (doc["aiPrompt"].is<const char *>()) aiNotePrompt(doc["aiPrompt"]);
      if (!doc["listen"].isNull()) aiNoteListen((bool)(doc["listen"] | true));
      if (doc["say"].is<const char *>()) {
        uint8_t emo = 255;
        if (!doc["sayEmotion"].isNull()) emo = (uint8_t)(doc["sayEmotion"] | 255);
        aiVoiceSay(doc["say"], emo);
      }
      if (doc["listenNow"] | false) aiVoiceListenNow();
      // Direct system phrase (time/weather/move) — bypasses AI chat.
      if (doc["heard"].is<const char *>()) aiVoiceLocalHeard(doc["heard"]);
      if (doc["local"].is<const char *>()) {
        const char* loc = doc["local"];
        if (loc && loc[0]) {
          char phrase[120];
          snprintf(phrase, sizeof(phrase), "%s %s", globalBotName, loc);
          aiVoiceLocalHeard(phrase);
        }
      }

      if (doc["botName"].is<const char *>()) {
        // Wake name locked to Chuwi (model brand remains penbot).
        strlcpy(globalBotName, PENBOT_WAKE_NAME, sizeof(globalBotName));
        prefs.putString("botName", PENBOT_WAKE_NAME);
      }

      if (doc["timezone"].is<const char *>() || doc["region"].is<const char *>()) {
        aiNoteTimezone(doc["region"] | globalTimeConfig.region,
                       doc["timezone"] | globalTimeConfig.timezone);
      }
      if (doc["showClock"] | false) {
        penbotShowClock((uint32_t)CLOCK_SHOW_MS);
      }

      if (doc["voiceTest"] | false) {
        voiceTestReq = true;
        return;
      }

      const bool drivePacket = !doc["left"].isNull() || !doc["right"].isNull() ||
                               !doc["joyX"].isNull() || !doc["joyY"].isNull();
      const bool facePacket = !doc["pan"].isNull() || !doc["emotion"].isNull() ||
                              !doc["showPairingQr"].isNull();
      if (!drivePacket && !facePacket) {
        return;
      }

      RobotCommand cmd = {};
      int panIn = doc["pan"] | NECK_PAN_CENTER;
      panIn = constrain(panIn, NECK_PAN_MIN, NECK_PAN_MAX);
      cmd.joyX = (int8_t)constrain((int)(doc["joyX"] | 0), -100, 100);
      cmd.joyY = (int8_t)constrain((int)(doc["joyY"] | 0), -100, 100);
      cmd.targetPan = (uint8_t)panIn;
      cmd.targetTilt = (uint8_t)(doc["tilt"] | NECK_TILT_CENTER);
      cmd.emotion = (EyeEmotion)(doc["emotion"] | 0);
      cmd.mode = (DriveMode)(doc["mode"] | 0);
      cmd.triggerMacro = (bool)(doc["macro"] | false);
      cmd.showPairingQr = (bool)(doc["showPairingQr"] | false);
      // Tank speeds (−100..100). Desktop and mobile both send left/right.
      cmd.directDrive = !doc["left"].isNull() || !doc["right"].isNull();
      cmd.wheelLeft = (int8_t)constrain((int)(doc["left"] | 0), -100, 100);
      cmd.wheelRight = (int8_t)constrain((int)(doc["right"] | 0), -100, 100);
      if (!drivePacket) cmd.flags = CMD_FLAG_EMOTION_ONLY;
      xQueueSend(cmdQueue, &cmd, 0);
    }
  }
}

void TaskCore0Network(void *pvParameters) {
  (void)pvParameters;
  Serial.println("[Core 0] TaskCore0Network started."); Serial.flush();
  uint32_t nextSavedWifiRetryMs = 0;
  uint8_t savedWifiRetryAttempts = 0;
  uint8_t staUpHits = 0;
  bool staWasUp = false;
  const bool packBoot = !penbotUsbRail();

  // The welcome jingle is owned by Core 1's splash task so picture and sound
  // always start together (on USB too — Core 0 no longer chimes late).

  if (displayReadySemaphore) {
    if (xSemaphoreTake(displayReadySemaphore, pdMS_TO_TICKS(12000)) != pdTRUE) {
      Serial.println("[Core 0] Display-ready wait timed out; enabling Wi-Fi anyway.");
      Serial.flush();
    }
  } else {
    Serial.println("[Core 0] Display-ready signal unavailable; allowing boot animation to finish.");
    Serial.flush();
    vTaskDelay(pdMS_TO_TICKS(BOOT_WELCOME_MS));
  }

  if (packBoot) vTaskDelay(pdMS_TO_TICKS(BOOT_PACK_WIFI_DELAY_MS));  // fast: 150ms

  String ssid = prefs.getString("ssid", "");
  String pass = prefs.getString("pass", "");
  {
    const int8_t savedCh = prefs.getChar("wifiCh", 0);
    gSavedWifiChannel =
        (savedCh >= 1 && savedCh <= WIFI_COUNTRY_CHANNELS) ? savedCh : 0;
  }
  setSavedWifiSsid(ssid.c_str());
  const char *apSsid = PENBOT_AP_SSID;
  bool wantSta = ssid.length() > 0;

  strlcpy(globalBotName, PENBOT_WAKE_NAME, sizeof(globalBotName));
  if (prefs.getString("botName", "") != PENBOT_WAKE_NAME) {
    prefs.putString("botName", PENBOT_WAKE_NAME);
  }
  strlcpy(globalTelemetry.botName, globalBotName, sizeof(globalTelemetry.botName));
  Serial.printf("[AI] Wake name \"%s\" (model %s) — aliases: chewy/chewey/cheewee\n",
                globalBotName, PENBOT_MODEL_VERSION);
  {
    String region = prefs.getString("tzRegion", globalTimeConfig.region);
    String tz = prefs.getString("tzPOSIX", globalTimeConfig.timezone);
    strlcpy(globalTimeConfig.region, region.c_str(), sizeof(globalTimeConfig.region));
    strlcpy(globalTimeConfig.timezone, tz.c_str(), sizeof(globalTimeConfig.timezone));
    penbotApplyTimezone();
  }
  aiLoadPrefs();

  WiFi.onEvent(onWifiArduinoEvent);
  setHomeWifiConnected(false);
  setStaInternetState(false, false);
  globalTelemetry.wifiConnected = false;
  globalTelemetry.isApMode = true;
  globalTelemetry.wifiSsid[0] = '\0';
  strlcpy(globalTelemetry.wifiIp, "192.168.4.1", sizeof(globalTelemetry.wifiIp));

  Serial.println("[Core 0] Starting PenBot-Setup.");
  Serial.flush();
  // SoftAP first (AP+STA if a saved network exists). Keep PenBot-Setup alive.
  if (packBoot) vTaskDelay(pdMS_TO_TICKS(200));
  gWifiJoinQuietLoads = true;
  startPenBotSoftAP(apSsid, wantSta);
  if (!wantSta) {
    gWifiJoinQuietLoads = false;
  }

  // Boot auto-join (proven path): SoftAP already AP+STA → simple WiFi.begin.
  // Do NOT scan/retune/disconnect here — that broke house join after reboot.
  if (wantSta) {
    gWifiJoinQuietLoads = true;
    gWifiConnecting = true;
    setWifiJoinRadioPowerRequired(true);
    applyHomeWifiRadio(false);
    Serial.printf("[Core 0] Boot auto-join ssid=\"%s\" pass_len=%u mode=%d\n",
                  ssid.c_str(), (unsigned)pass.length(), (int)WiFi.getMode());
    Serial.flush();
    if ((WiFi.getMode() & WIFI_STA) == 0) {
      penbotWifiModeSafe(WIFI_AP_STA);
      configureWifiCountry();
      vTaskDelay(pdMS_TO_TICKS(80));
      assertSoftApConfig(apSsid, PENBOT_AP_CHANNEL, packBoot ? 2 : 4);
    }
    WiFi.setAutoReconnect(true);
    WiFi.setSleep(false);
    esp_wifi_set_ps(WIFI_PS_NONE);
    setLastWifiDisconnectReason(-1);
    if (packBoot) vTaskDelay(pdMS_TO_TICKS(500));
    const wl_status_t beginStatus = WiFi.begin(ssid.c_str(), pass.c_str());
    Serial.printf("[Core 0] Boot WiFi.begin status=%d\n", (int)beginStatus);
    Serial.flush();
    uint8_t attempts = 0;
    const uint8_t maxAttempts =
        (uint8_t)((WIFI_BOOT_JOIN_BUDGET_MS + 499) / 500);
    while (WiFi.status() != WL_CONNECTED && attempts < maxAttempts) {
      vTaskDelay(pdMS_TO_TICKS(500));
      attempts++;
    }
    if (WiFi.status() != WL_CONNECTED &&
        lastWifiDisconnectReason() == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT) {
      // Channel clash SoftAP+STA — STA-only at boot (no phone yet), then SoftAP back.
      Serial.println("[Core 0] Boot reason-15 — retry STA-only then restore SoftAP");
      Serial.flush();
      gStaOnlyJoinActive = true;
      WiFi.softAPdisconnect(true);
      gSoftApUp = false;
      penbotWifiModeSafe(WIFI_STA);
      configureWifiCountry();
      vTaskDelay(pdMS_TO_TICKS(120));
      applyHomeWifiRadio(false);
      setLastWifiDisconnectReason(-1);
      WiFi.begin(ssid.c_str(), pass.c_str());
      attempts = 0;
      while (WiFi.status() != WL_CONNECTED && attempts < 30) {
        vTaskDelay(pdMS_TO_TICKS(500));
        attempts++;
      }
      restoreSoftApAfterStaOnly(apSsid);
    }
    if (WiFi.status() == WL_CONNECTED) {
      // DHCP can lag a few hundred ms after association.
      for (uint8_t ipWait = 0; ipWait < 20; ipWait++) {
        if (homeStaIp() != IPAddress(0, 0, 0, 0)) break;
        vTaskDelay(pdMS_TO_TICKS(100));
      }
      char linked[33] = "";
      if (!copyHomeStaSsid(linked, sizeof(linked))) {
        strlcpy(linked, WiFi.SSID().c_str(), sizeof(linked));
      }
      IPAddress lan = homeStaIp();
      if (lan == IPAddress(0, 0, 0, 0)) lan = WiFi.localIP();
      if (linked[0] && strcmp(linked, PENBOT_AP_SSID) != 0 &&
          lan != IPAddress(0, 0, 0, 0) && lan != robotSoftApIp()) {
        setSavedWifiSsid(linked);
        staUpHits = WIFI_STA_UP_CONFIRM_HITS;
        staWasUp = true;
        setHomeWifiConnected(true);
        strlcpy(globalTelemetry.wifiSsid, linked, sizeof(globalTelemetry.wifiSsid));
        strlcpy(globalTelemetry.wifiIp, lan.toString().c_str(),
                sizeof(globalTelemetry.wifiIp));
        globalTelemetry.wifiConnected = true;
        globalTelemetry.isApMode = false;
        Serial.printf("[Core 0] STA OK  lan=%s  ssid=%s  (SoftAP still up)\n",
                      lan.toString().c_str(), linked);
        Serial.flush();
        rememberHomeChannel(homeStaChannel());
        enableStaInternetSharing();
        hidePairingQrOnHomeWifi();
        // Arm the light AI/mic check now so wake listening does not wait for
        // the Core 0 loop's first STA-up edge (already true on this boot).
        aiRequestLinkCheck();
      } else {
        Serial.printf("[Core 0] Boot STA associated but no lease status=%d ip=%s ssid=%s\n",
                      (int)WiFi.status(), WiFi.localIP().toString().c_str(),
                      WiFi.SSID().c_str());
        Serial.flush();
        ensurePenBotSoftAp(apSsid, true);
        scheduleSavedWifiRetry(millis(), savedWifiRetryAttempts,
                               nextSavedWifiRetryMs);
      }
    } else {
      Serial.printf("[Core 0] Boot STA failed status=%d reason=%d ip=%s pass_len=%u\n",
                    (int)WiFi.status(), lastWifiDisconnectReason(),
                    WiFi.localIP().toString().c_str(), (unsigned)pass.length());
      Serial.flush();
      ensurePenBotSoftAp(apSsid, true);
      scheduleSavedWifiRetry(millis(), savedWifiRetryAttempts,
                             nextSavedWifiRetryMs);
    }
    gWifiConnecting = false;
    gWifiJoinQuietLoads = false;
    setWifiJoinRadioPowerRequired(false);
    gStaJoinUntilMs = 0;
  }

  if (!packBoot) {
    micWarmup();
    talkEngineStart();
  } else {
    // Pack: let the radio/association current settle before the mic I2S and amp
    // engine add their own draw on the same 3V3 rail (used to start 400ms after
    // the join — the exact point the pack collapsed).
    vTaskDelay(pdMS_TO_TICKS(wantSta ? 2500 : 1500));
    micWarmup();
    // On pack, MAX98357A is strictly on-demand (ampStart on speak/cue, ampStop after)!
    talkEngineStart();
#if !BOOT_PACK_SKIP_GREETING
    if (!gWheelsActiveNow) {
      penbotSetEmotion(EMOTION_HAPPY);
      playHumanVoiceGreeting();
      penbotSetEmotion(EMOTION_IDLE);
    }
    Serial.println("[Core 0] Pack greeting started.");
#else
    Serial.println("[Core 0] Pack audio started after quiet Wi-Fi join.");
#endif
    Serial.flush();
    vTaskDelay(pdMS_TO_TICKS(250));
  }
  aiVoiceStart();

  // Pairing QR only on first setup (no saved house Wi-Fi). Later boots keep
  // live eyes while joining the saved network in the background.
  if (!wantSta) {
    RobotCommand cmd = {0, 0, NECK_PAN_CENTER, NECK_TILT_CENTER,
                        EMOTION_IDLE, MODE_MANUAL, false, true};
    xQueueSend(cmdQueue, &cmd, 0);
  }

  Serial.println("[Core 0] Registering HTTP routes..."); Serial.flush();

  // --- Bot Renaming & Information Endpoints ---
  server.on("/api/bot/info", HTTP_GET, [](AsyncWebServerRequest *request) {
    JsonDocument doc;
    doc["name"] = globalBotName;
    doc["firmwareName"] = PENBOT_FIRMWARE_NAME;
    doc["firmwareVersion"] = PENBOT_FIRMWARE_VERSION;
    doc["releaseName"] = PENBOT_FIRMWARE_RELEASE;
    doc["version"] = PENBOT_FIRMWARE_VERSION;
    doc["build"] = String(__DATE__) + " " + __TIME__;
    doc["hardware"] = "ESP32-S3 N16R8";
    doc["lastReset"] = resetReasonName();
    doc["lastResetState"] = gLastResetState;
    doc["uptimeSec"] = (uint32_t)(millis() / 1000u);
    {
      char voiceDiag[420];
      aiVoiceDiagText(voiceDiag, sizeof(voiceDiag));
      doc["voiceDiag"] = voiceDiag;
      doc["volume"] = globalVoiceConfig.volume;
      JsonObject mic = doc["mic"].to<JsonObject>();
      mic["ready"] = micReady;
      mic["slot"] = gMicSlot ? "right" : "left";
      mic["rawPpL"] = (int32_t)gMicPpL;
      mic["rawPpR"] = (int32_t)gMicPpR;
      mic["frames"] = (uint32_t)gMicFramesTotal;
      mic["rawWord"] = (int32_t)gMicRawWord;
      mic["rawWordR"] = (int32_t)gMicRawWordR;
      mic["sd"] = PIN_MIC_SD;
      mic["ws"] = PIN_MIC_WS;
      mic["sck"] = PIN_MIC_SCK;
      mic["signalSeen"] = (bool)gMicSignalSeen;
      mic["signalLive"] = penbotMicSignalLive();
      mic["recoveries"] = 0u;
    }
    String resp;
    serializeJson(doc, resp);
    request->send(200, "application/json", resp);
  });

  server.on("/api/ai/providers", HTTP_GET, [](AsyncWebServerRequest *request) {
    JsonDocument doc;
    JsonObject configured = doc["configured"].to<JsonObject>();
    JsonObject profiles = doc["profiles"].to<JsonObject>();
    const char *providers[] = {"gemini", "groq", "nexuslink"};
    for (const char *provider : providers) {
      const bool saved = aiProviderIsSaved(provider);
      configured[provider] = saved;
      JsonObject profile = profiles[provider].to<JsonObject>();
      char baseUrl[96], model[48];
      aiCopyProviderConfig(provider, baseUrl, sizeof(baseUrl), model, sizeof(model));
      profile["baseUrl"] = baseUrl;
      profile["model"] = model;
      if (strcmp(provider, "nexuslink") == 0) {
        char nxKey[160];
        aiCopyProviderKeySlot("nexuslink", 0, nxKey, sizeof(nxKey));
        profile["apiKey"] = nxKey;
        profile["hasKey"] = nxKey[0] != 0;
      } else {
        JsonArray keys = profile["keys"].to<JsonArray>();
        uint8_t keyCount = 0;
        for (uint8_t slot = 0; slot < AI_KEY_SLOTS; ++slot) {
          char slotKey[160];
          aiCopyProviderKeySlot(provider, slot, slotKey, sizeof(slotKey));
          // Returned only on the robot LAN / SoftAP so the dashboard can restore
          // the fields. Canonical store is NVS k_<provider>, k_<provider>1..4.
          keys.add(slotKey);
          if (slotKey[0]) ++keyCount;
        }
        profile["keyCount"] = keyCount;
        profile["hasKey"] = keyCount > 0;
      }
    }
    doc["keySlot"] = aiCurrentKeySlot();
    doc["keySlots"] = AI_KEY_SLOTS;
    char primary[16];
    aiCopyPrimaryProvider(primary, sizeof(primary));
    doc["primary"] = primary;

    AiUsageStatus usage;
    aiCopyUsageStatus(&usage);
    JsonObject stats = doc["usage"].to<JsonObject>();
    stats["tokenUsageAvailable"] = usage.tokenUsageKnown;
    if (usage.tokenUsageKnown) {
      stats["inputTokensSinceBoot"] = usage.inputTokens;
      stats["outputTokensSinceBoot"] = usage.outputTokens;
    }
    stats["requestsSinceBoot"] = usage.requests;
    stats["activeProvider"] = usage.activeProvider;
    stats["activeModel"] = usage.activeModel;
    if (usage.limitReset[0]) stats["resetDate"] = usage.limitReset;
    stats["limitAvailable"] = usage.limitKnown;
    if (usage.limitKnown) {
      stats["limit"] = usage.limit;
      stats["remaining"] = usage.remaining;
      stats["limitUnit"] = usage.limitUnit;
      stats["limitUsedPercent"] = usage.limitUsedPercent;
    }
    char personalInstruction[300];
    aiCopyPersonalInstruction(personalInstruction, sizeof(personalInstruction));
    doc["personalInstruction"] = personalInstruction;
    String resp;
    serializeJson(doc, resp);
    request->send(200, "application/json", resp);
  });

  // Wake name is fixed as Chuwi — rename endpoint kept for API compat but no-ops.
  server.on(
      "/api/bot/rename", HTTP_POST, [](AsyncWebServerRequest * /*request*/) {},
      NULL,
      [](AsyncWebServerRequest *request, uint8_t * /*data*/, size_t /*len*/,
         size_t /*index*/, size_t /*total*/) {
        strlcpy(globalBotName, PENBOT_WAKE_NAME, sizeof(globalBotName));
        prefs.putString("botName", PENBOT_WAKE_NAME);
        if (xSemaphoreTake(telemetryMutex, pdMS_TO_TICKS(10)) == pdTRUE) {
          strlcpy(globalTelemetry.botName, PENBOT_WAKE_NAME,
                  sizeof(globalTelemetry.botName));
          xSemaphoreGive(telemetryMutex);
        }
        request->send(200, "application/json",
                      "{\"success\":true,\"name\":\"Chuwi\",\"fixed\":true}");
      });

  // --- OTA Firmware Flash Update REST API ---
  server.on(
      "/api/firmware/update", HTTP_POST,
      [](AsyncWebServerRequest *request) {
        bool shouldReboot = !Update.hasError();
        AsyncWebServerResponse *response = request->beginResponse(
            200, "application/json",
            shouldReboot ? "{\"success\":true,\"message\":\"Firmware update complete. Rebooting robot brain...\"}"
                         : "{\"error\":\"Firmware update failed.\"}");
        response->addHeader("Connection", "close");
        request->send(response);
        if (shouldReboot) {
          vTaskDelay(pdMS_TO_TICKS(1000));
          ESP.restart();
        }
      },
      [](AsyncWebServerRequest * /*request*/, String /*filename*/, size_t index,
         uint8_t *data, size_t len, bool final) {
        if (!index) {
          RobotCommand cmd = {0, 0, NECK_PAN_CENTER, NECK_TILT_CENTER,
                              EMOTION_THINKING, MODE_MANUAL, false, false};
          xQueueSend(cmdQueue, &cmd, 0);

          if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) {
            Update.printError(Serial);
          }
        }
        if (!Update.hasError()) {
          if (Update.write(data, len) != len) {
            Update.printError(Serial);
          }
        }
        if (final) {
          if (!Update.end(true)) {
            Update.printError(Serial);
          }
        }
      });

  // --- REST API Endpoints for Device Pairing & Network Setup ---
  DefaultHeaders::Instance().addHeader("Access-Control-Allow-Origin", "*");
  DefaultHeaders::Instance().addHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
  DefaultHeaders::Instance().addHeader("Access-Control-Allow-Headers", "Content-Type");

  server.on("/api/wifi/scan", HTTP_OPTIONS, [](AsyncWebServerRequest *request) {
    request->send(200);
  });
  server.on("/api/wifi/connect", HTTP_OPTIONS, [](AsyncWebServerRequest *request) {
    request->send(200);
  });
  server.on("/api/bot/rename", HTTP_OPTIONS, [](AsyncWebServerRequest *request) {
    request->send(200);
  });

  server.on("/api/wifi/status", HTTP_GET, [](AsyncWebServerRequest *request) {
    JsonDocument doc;
    const bool routerConnected = homeWifiConnected();
    const StaInternetState internet = getStaInternetState();
    const bool internetConnected =
        routerConnected && internet.checked && internet.available;
    char staSsid[33] = "";
    if (routerConnected) copyHomeStaSsid(staSsid, sizeof(staSsid));
    const IPAddress staIp =
        routerConnected ? homeStaIp() : IPAddress(0, 0, 0, 0);
    doc["connected"] = routerConnected;
    doc["internetConnected"] = internetConnected;
    doc["routerConnected"] = routerConnected;
    doc["mode"] = routerConnected ? "STA" : "AP";
    doc["ssid"] = routerConnected ? staSsid : "";
    doc["savedSsid"] = prefs.getString("ssid", "");
    doc["savedPasswordPresent"] = prefs.getString("pass", "").length() > 0;
    doc["ip"] = routerConnected && staIp != IPAddress(0, 0, 0, 0)
                    ? staIp.toString()
                    : WiFi.softAPIP().toString();
    doc["rssi"] = routerConnected ? WiFi.RSSI() : 0;
    doc["status"] = (int)WiFi.status();
    doc["disconnectReason"] = lastWifiDisconnectReason();
    doc["internetChecked"] = internet.checked;
    doc["internet"] = internet.available;
    doc["apInternetShared"] = gApInternetShared;
    doc["rebooting"] = (gWifiRebootAtMs != 0);
    doc["willAutoJoin"] = prefs.getString("ssid", "").length() > 0;
    doc["softApClients"] = softApClientCount();
    doc["softApFrozen"] = softApHasPhoneClient() && !routerConnected;
    doc["mac"] = WiFi.macAddress();
    doc["botName"] = globalBotName;
    doc["apSsid"] = PENBOT_AP_SSID;
    String resp;
    serializeJson(doc, resp);
    request->send(200, "application/json", resp);
  });

  server.on("/api/wifi/scan", HTTP_GET, [](AsyncWebServerRequest *request) {
    auto sendScanning = [request](bool waitingForWifi) {
      request->send(
          202, "application/json",
          waitingForWifi
              ? "{\"scanning\":true,\"waitingForWifi\":true}"
              : "{\"scanning\":true,\"waitingForWifi\":false}");
    };

    if (!request->hasParam("poll")) {
      const WifiScanStatus status = getWifiScanStatus();
      if (status.phase != WifiScanPhase::Queued &&
          status.phase != WifiScanPhase::Running) {
        setWifiScanStatus(WifiScanPhase::Queued);
        Serial.printf("[PENBOT_WIFI] scan=requested waiting_join=%d\n",
                      (gWifiConnecting || savedWifiJoinInFlight()) ? 1 : 0);
      }
      sendScanning(gWifiConnecting || savedWifiJoinInFlight());
      return;
    }

    const WifiScanStatus scan = getWifiScanStatus();
    if (scan.phase == WifiScanPhase::Queued ||
        scan.phase == WifiScanPhase::Running) {
      sendScanning(scan.phase == WifiScanPhase::Queued &&
                   (gWifiConnecting || savedWifiJoinInFlight()));
      return;
    }
    if (scan.phase == WifiScanPhase::Failed) {
      char response[192];
      const char *why = scan.error == -4
                            ? "Scan blocked while house Wi-Fi is linked"
                            : "Wi-Fi scan failed — retry in a few seconds";
      snprintf(response, sizeof(response),
               "{\"error\":\"%s\",\"code\":%d}", why, scan.error);
      setWifiScanStatus(WifiScanPhase::Idle);
      request->send(503, "application/json", response);
      return;
    }
    if (scan.phase != WifiScanPhase::Complete) {
      request->send(409, "application/json",
                    "{\"error\":\"No Wi-Fi scan is active\"}");
      return;
    }

    const int n = WiFi.scanComplete();
    if (n < 0) {
      if (n == WIFI_SCAN_RUNNING) {
        setWifiScanStatus(WifiScanPhase::Running);
        sendScanning(false);
      } else {
        setWifiScanStatus(WifiScanPhase::Idle);
        request->send(503, "application/json",
                      "{\"error\":\"Wi-Fi scan results are unavailable\"}");
      }
      return;
    }

    JsonDocument doc;
    JsonArray arr = doc.to<JsonArray>();
    const String saved = prefs.getString("ssid", "");
    int savedRssi = 0;
    bool savedSecure = true;
    bool savedInScan = false;
    for (int i = 0; i < n; i++) {
      if (saved.length() && saved == WiFi.SSID(i)) {
        savedInScan = true;
        savedRssi = WiFi.RSSI(i);
        savedSecure = (WiFi.encryptionType(i) != WIFI_AUTH_OPEN);
        break;
      }
    }
    if (saved.length() && saved != PENBOT_AP_SSID) {
      JsonObject savedObj = arr.add<JsonObject>();
      savedObj["ssid"] = saved;
      savedObj["rssi"] = savedInScan ? savedRssi : 0;
      savedObj["secure"] = savedSecure;
      savedObj["saved"] = true;
    }
    for (int i = 0; i < n; i++) {
      if (saved.length() && saved == WiFi.SSID(i)) continue;
      JsonObject obj = arr.add<JsonObject>();
      obj["ssid"] = WiFi.SSID(i);
      obj["rssi"] = WiFi.RSSI(i);
      obj["secure"] = (WiFi.encryptionType(i) != WIFI_AUTH_OPEN);
      obj["saved"] = false;
    }
    WiFi.scanDelete();
    setWifiScanStatus(WifiScanPhase::Idle);
    String resp;
    serializeJson(doc, resp);
    request->send(200, "application/json", resp);
  });

  server.on(
      "/api/wifi/connect", HTTP_POST, [](AsyncWebServerRequest * /*request*/) {},
      NULL,
      [](AsyncWebServerRequest *request, uint8_t *data, size_t len,
         size_t /*index*/, size_t /*total*/) {
        JsonDocument doc;
        DeserializationError err = deserializeJson(doc, data, len);
        if (!err && doc["ssid"].is<const char *>()) {
          const char *newSsid = doc["ssid"];
          const bool passProvided = doc["pass"].is<const char *>();
          const char *providedPass = "";
          if (passProvided) providedPass = doc["pass"];
          char savedSsid[33] = "";
          copySavedWifiSsid(savedSsid, sizeof(savedSsid));
          const bool clientReuse =
              doc["reuseSavedPass"].is<bool>() && doc["reuseSavedPass"].as<bool>();
          const bool reuseSavedPass =
              (clientReuse || !providedPass[0]) &&
              savedSsid[0] && strcmp(savedSsid, newSsid) == 0;
          if (!passProvided && !reuseSavedPass) {
            request->send(400, "application/json",
                          "{\"error\":\"Password required for a new network\"}");
            return;
          }
          const char *newPass = reuseSavedPass ? "" : providedPass;
          const size_t newPassLength = strlen(newPass);
          if (!newSsid[0] || strlen(newSsid) > 32 || newPassLength > 64 ||
              (newPassLength > 0 && newPassLength < 8)) {
            request->send(400, "application/json",
                          "{\"error\":\"SSID or password length is invalid\"}");
            return;
          }
          if (!wifiConnectQueue) {
            request->send(503, "application/json",
                          "{\"error\":\"Wi-Fi connection service is unavailable\"}");
            return;
          }

          WifiConnectRequest connectRequest{};
          strlcpy(connectRequest.ssid, newSsid, sizeof(connectRequest.ssid));
          strlcpy(connectRequest.pass, newPass, sizeof(connectRequest.pass));
          connectRequest.reuseSavedPass = reuseSavedPass;
          if (xQueueOverwrite(wifiConnectQueue, &connectRequest) != pdPASS) {
            request->send(503, "application/json",
                          "{\"error\":\"Could not queue Wi-Fi credentials\"}");
            return;
          }
          request->send(
              202, "application/json",
              "{\"success\":true,\"connecting\":true,\"reboot\":true,"
              "\"message\":\"Credentials saved. Robot will reboot and auto-join Wi-Fi.\"}");
        } else {
          request->send(400, "application/json",
                        "{\"error\":\"Invalid payload\"}");
        }
      });

  server.on("/api/wifi/reset", HTTP_POST, [](AsyncWebServerRequest *request) {
    if (!wifiConnectQueue) {
      request->send(503, "application/json",
                    "{\"error\":\"Wi-Fi connection service is unavailable\"}");
      return;
    }
    WifiConnectRequest resetRequest{};
    resetRequest.forget = true;
    if (xQueueOverwrite(wifiConnectQueue, &resetRequest) != pdPASS) {
      request->send(503, "application/json",
                    "{\"error\":\"Could not queue Wi-Fi reset\"}");
      return;
    }
    request->send(202, "application/json",
                  "{\"success\":true,\"message\":\"Saved Wi-Fi will be forgotten; setup AP remains online.\"}");
    RobotCommand cmd = {0, 0, NECK_PAN_CENTER, NECK_TILT_CENTER,
                        EMOTION_IDLE, MODE_MANUAL, false, true};
    xQueueSend(cmdQueue, &cmd, 0);
  });

  // Captive Portal Redirection
  server.onNotFound([](AsyncWebServerRequest *request) {
    if (WiFi.getMode() == WIFI_AP || WiFi.getMode() == WIFI_AP_STA) {
      request->redirect("http://192.168.4.1/");
    } else {
      request->send(404, "text/plain", "Not Found");
    }
  });

  ws.onEvent(onWsEvent);
  server.addHandler(&ws);

  // Direct route aliases for mobile and desktop interfaces
  server.on("/mobile", HTTP_GET, [](AsyncWebServerRequest *request) {
    AsyncWebServerResponse *response =
        request->beginResponse(LittleFS, "/mobile/index.html", "text/html");
    response->addHeader("Cache-Control",
                        "no-store, no-cache, must-revalidate, max-age=0");
    request->send(response);
  });
  server.on("/desktop", HTTP_GET, [](AsyncWebServerRequest *request) {
    AsyncWebServerResponse *response =
        request->beginResponse(LittleFS, "/desktop/index.html", "text/html");
    response->addHeader("Cache-Control",
                        "no-store, no-cache, must-revalidate, max-age=0");
    request->send(response);
  });

  // Serve Embedded Dashboard from LittleFS (no-cache so phones pick up UI)
  server.serveStatic("/", LittleFS, "/")
      .setDefaultFile("index.html")
      .setCacheControl("no-store, no-cache, must-revalidate, max-age=0");

  server.begin();
  networkReady = true;
  Serial.println("[Core 0] HTTP WebServer started!"); Serial.flush();

  bool captiveDns = gSoftApUp && !currentHomeWifiConnected();
  uint32_t nextApRetryMs = 0;
  uint32_t nextInternetProbeMs = 0;
  uint32_t nextWifiDiagMs = 0;
  for (;;) {
    const uint32_t nowMs = millis();
    // SoftAP IP can blip under portal load while WIFI_AP mode stays on.
    // Do not clear gSoftApUp from a transient IP=0 — that used to force
    // WiFi.mode() and kill the house STA after a page refresh.
    const bool apModeOn = (WiFi.getMode() & WIFI_AP) != 0;
    if (apModeOn && WiFi.softAPIP() != IPAddress(0, 0, 0, 0)) {
      gSoftApUp = true;
    } else if (!apModeOn) {
      gSoftApUp = false;
    }
    if (!apModeOn && (int32_t)(nowMs - nextApRetryMs) >= 0) {
      nextApRetryMs = nowMs + 5000u;
      Serial.println("[Core 0] PenBot-Setup AP unavailable; retrying start.");
      startPenBotSoftAP(apSsid, wantSta || currentHomeWifiConnected());
      captiveDns = !currentHomeWifiConnected();
      if (!captiveDns) dnsServer.stop();
    }

    ws.cleanupClients();

    WifiConnectRequest connectRequest{};
    if (wifiConnectQueue &&
        xQueueReceive(wifiConnectQueue, &connectRequest, 0) == pdTRUE) {
      const WifiScanStatus pendingScan = getWifiScanStatus();
      if (pendingScan.phase != WifiScanPhase::Idle) {
        if (pendingScan.phase == WifiScanPhase::Running ||
            pendingScan.phase == WifiScanPhase::Complete) {
          WiFi.scanDelete();
        }
        setWifiScanStatus(WifiScanPhase::Idle);
      }
      if (connectRequest.forget) {
        setHomeWifiConnected(false);
        staUpHits = 0;
        globalTelemetry.wifiConnected = false;
        globalTelemetry.isApMode = true;
        globalTelemetry.wifiSsid[0] = '\0';
        strlcpy(globalTelemetry.wifiIp, WiFi.softAPIP().toString().c_str(),
                sizeof(globalTelemetry.wifiIp));
        setStaInternetState(false, false);
        gApInternetShared = false;
        WiFi.AP.enableNAPT(false);
        nextInternetProbeMs = 0;
        gStaJoinUntilMs = 0;
        gWifiConnecting = false;
        nextSavedWifiRetryMs = 0;
        savedWifiRetryAttempts = 0;
        gHandshakeFailStreak = 0;
        gStaOnlyJoinActive = false;
        gWifiRebootAtMs = 0;
        staWasUp = false;
        prefs.remove("ssid");
        prefs.remove("pass");
        prefs.remove("wifiCh");
        gSavedWifiChannel = 0;
        gPendingHomeChannel = 0;
        setSavedWifiSsid("");
        ssid = "";
        pass = "";
        wantSta = false;
        setWifiJoinRadioPowerRequired(false);
        gWifiJoinQuietLoads = false;
        WiFi.setAutoReconnect(false);
        WiFi.disconnect(false, false);
        ensurePenBotSoftAp(apSsid, false);
        Serial.println("[Core 0] Saved Wi-Fi forgotten; AP radio remains enabled.");
        Serial.flush();
      } else {
        const String nextSsid = connectRequest.ssid;
        String nextPass;
        if (connectRequest.reuseSavedPass) {
          if (nextSsid == ssid && pass.length() > 0) nextPass = pass;
          else nextPass = prefs.getString("pass", "");
        } else {
          nextPass = String(connectRequest.pass);
        }
        // Already linked to this SSID: preserve the live association.
        if (staWasUp && nextSsid == ssid && currentHomeWifiConnected()) {
          prefs.putString("ssid", ssid);
          if (!connectRequest.reuseSavedPass && nextPass.length() > 0) {
            prefs.putString("pass", nextPass);
            pass = nextPass;
          }
          setSavedWifiSsid(ssid.c_str());
          wantSta = true;
          WiFi.setAutoReconnect(true);
          nextSavedWifiRetryMs = 0;
          savedWifiRetryAttempts = 0;
          gWifiConnecting = false;
          gWifiJoinQuietLoads = false;
          Serial.printf("[Core 0] Wi-Fi \"%s\" already linked — preserving.\n",
                        ssid.c_str());
          Serial.flush();
        } else {
          if (nextSsid != ssid) {
            gSavedWifiChannel = 0;
            gPendingHomeChannel = 0;
          }
          setHomeWifiConnected(false);
          staUpHits = 0;
          globalTelemetry.wifiConnected = false;
          globalTelemetry.isApMode = true;
          globalTelemetry.wifiSsid[0] = '\0';
          strlcpy(globalTelemetry.wifiIp, WiFi.softAPIP().toString().c_str(),
                  sizeof(globalTelemetry.wifiIp));
          setStaInternetState(false, false);
          gApInternetShared = false;
          WiFi.AP.enableNAPT(false);
          nextInternetProbeMs = 0;
          gStaJoinUntilMs = 0;
          gWifiConnecting = false;
          gWifiJoinQuietLoads = false;
          nextSavedWifiRetryMs = 0;
          savedWifiRetryAttempts = 0;
          gHandshakeFailStreak = 0;
          gStaOnlyJoinActive = false;
          staWasUp = false;
          ssid = nextSsid;
          pass = nextPass;
          prefs.putString("ssid", ssid);
          if (connectRequest.reuseSavedPass) {
            // Keep existing NVS password; ensure we still have one.
            if (pass.length() == 0) pass = prefs.getString("pass", "");
          } else if (pass.length() > 0) {
            prefs.putString("pass", pass);
          }
          prefs.end();
          prefs.begin("penbot", false);
          pass = prefs.getString("pass", "");
          setSavedWifiSsid(ssid.c_str());
          wantSta = ssid.length() > 0;
          // Do not touch SoftAP radio here — phone is still associated.
          // Mode upgrades / softAP() restarts flap PenBot-Setup.
          Serial.printf("[Core 0] Wi-Fi credentials saved ssid=\"%s\" pass_len=%u clients=%d\n",
                        ssid.c_str(), (unsigned)pass.length(), softApClientCount());
          if (!wantSta) {
            Serial.println("[Core 0] Empty SSID — join skipped.");
            gWifiRebootAtMs = 0;
          } else if (pass.length() == 0) {
            Serial.println("[Core 0] No password in NVS — cannot join.");
            wantSta = false;
            gWifiRebootAtMs = 0;
          } else {
            // Do NOT join while the phone is still on SoftAP — that causes
            // SoftAP connect/disconnect loops. Reboot; boot quiet-join.
            WiFi.setAutoReconnect(false);
            gWifiConnecting = false;
            gStaJoinUntilMs = 0;
            nextSavedWifiRetryMs = 0;
            gWifiRebootAtMs = millis() + (uint32_t)WIFI_REBOOT_AFTER_SAVE_MS;
            Serial.printf("[Core 0] Rebooting in %ums to auto-join \"%s\"...\n",
                          (unsigned)WIFI_REBOOT_AFTER_SAVE_MS, ssid.c_str());
            Serial.flush();
          }
        }
      }
    }

    if (gWifiRebootAtMs != 0 && (int32_t)(nowMs - gWifiRebootAtMs) >= 0) {
      Serial.println("[PENBOT_WIFI] reboot_now for boot auto-join");
      Serial.flush();
      gWifiRebootAtMs = 0;
      vTaskDelay(pdMS_TO_TICKS(80));
      ESP.restart();
    }

    static uint32_t staDownSinceMs = 0;
    const bool physicalStaUp = currentHomeWifiConnected();
    if (physicalStaUp) {
      if (staUpHits < WIFI_STA_UP_CONFIRM_HITS) staUpHits++;
      staDownSinceMs = 0;
    } else if (staUpHits >= WIFI_STA_UP_CONFIRM_HITS) {
      // Grace only while the radio still reports association (beacon blip).
      // A real drop (not WL_CONNECTED) clears the linked latch immediately
      // so the Wi-Fi icon cannot stay lit while offline.
      if (WiFi.status() == WL_CONNECTED) {
        if (staDownSinceMs == 0) staDownSinceMs = nowMs;
        if ((uint32_t)(nowMs - staDownSinceMs) >= (uint32_t)WIFI_STA_LOSS_GRACE_MS) {
          staUpHits = 0;
          staDownSinceMs = 0;
        }
      } else {
        staUpHits = 0;
        staDownSinceMs = 0;
      }
    } else {
      staUpHits = 0;
      staDownSinceMs = 0;
    }
    const bool staUp = (staUpHits >= WIFI_STA_UP_CONFIRM_HITS);
    const bool staInterfaceEnabled =
        (WiFi.getMode() & static_cast<wifi_mode_t>(WIFI_STA)) != 0;
    setWifiJoinRadioPowerRequired(gWifiConnecting && staInterfaceEnabled && !staUp);
    setHomeWifiConnected(staUp);
    // Guard against a stuck quiet-loads flag stranding Core 1 sensors (ultrasonic).
    if (!gWifiConnecting && gWifiJoinQuietLoads) gWifiJoinQuietLoads = false;
    globalTelemetry.isApMode = !staUp;
    const bool staDisconnectEvent = takeWifiStaDisconnectedEvent();
    {
      static bool lastStaLogged = false;
      if (staUp != lastStaLogged) {
        lastStaLogged = staUp;
        if (staUp) {
          char linkedSsid[33] = "";
          copyHomeStaSsid(linkedSsid, sizeof(linkedSsid));
          Serial.printf("[Core 0] Home Wi-Fi linked ssid=\"%s\" ip=%s\n",
                        linkedSsid, homeStaIp().toString().c_str());
        } else {
          Serial.println("[Core 0] Home Wi-Fi down; hiding Wi-Fi icon.");
        }
        Serial.flush();
      }
    }

    if (staUp) {
      staWasUp = true;
      savedWifiRetryAttempts = 0;
      nextSavedWifiRetryMs = 0;
      gHandshakeFailStreak = 0;
      gWifiConnecting = false;
      gWifiJoinQuietLoads = false;
      gStaJoinUntilMs = 0;
      gStaJoinStartedMs = 0;
      WiFi.setAutoReconnect(true);
      restoreSoftApAfterStaOnly(apSsid);
      ensurePenBotSoftAp(apSsid, true);
      if (gPendingHomeChannel >= 1) {
        rememberHomeChannel(gPendingHomeChannel);
        gPendingHomeChannel = 0;
      }
    } else if (staWasUp) {
      // Only hold "was up" through a real confirmed home link. Do not latch
      // on bare WL_CONNECTED (SoftAP/DHCP glitches caused false linked icon).
      if (currentHomeWifiConnected()) {
        staUpHits = WIFI_STA_UP_CONFIRM_HITS;
        staDownSinceMs = 0;
        WiFi.setAutoReconnect(true);
      } else {
        staWasUp = false;
        gWifiConnecting = false;
        gStaJoinUntilMs = 0;
        setStaInternetState(false, false);
        applyHomeWifiRadio(gWheelsActiveNow);
        ensurePenBotSoftAp(apSsid, wantSta);
        if (wantSta) {
          WiFi.setAutoReconnect(true);  // let IDF recover; only begin() if it fails
          scheduleSavedWifiRetry(nowMs, savedWifiRetryAttempts,
                                 nextSavedWifiRetryMs);
        }
        Serial.printf("[PENBOT_WIFI] link_lost event=%d reason=%d status=%d\n",
                      staDisconnectEvent ? 1 : 0, lastWifiDisconnectReason(),
                      (int)WiFi.status());
      }
    } else if (!staUp && staDisconnectEvent &&
               lastWifiDisconnectReason() == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT &&
               gStaJoinStartedMs != 0 &&
               (uint32_t)(nowMs - gStaJoinStartedMs) > 800u &&
               WiFi.status() != WL_CONNECTED) {
      if (gHandshakeFailStreak < UINT8_MAX) gHandshakeFailStreak++;
      gWifiConnecting = false;
      gStaJoinUntilMs = 0;
      Serial.printf("[PENBOT_WIFI] handshake_timeout streak=%u softap=%d sta_only=%d\n",
                    (unsigned)gHandshakeFailStreak, gSoftApUp ? 1 : 0,
                    gStaOnlyJoinActive ? 1 : 0);
      restoreSoftApAfterStaOnly(apSsid);
      ensurePenBotSoftAp(apSsid, wantSta);
      WiFi.setAutoReconnect(wantSta);
      if (wantSta) {
        // Quick retry — next attempt uses STA-only after streak threshold.
        if (savedWifiRetryAttempts < UINT8_MAX) savedWifiRetryAttempts++;
        nextSavedWifiRetryMs =
            nowMs + (gHandshakeFailStreak >= (uint8_t)WIFI_HANDSHAKE_STA_ONLY_AFTER
                         ? 500u
                         : 900u);
        Serial.printf("[PENBOT_WIFI] retry_scheduled attempt=%u delay_ms=%lu reason=15\n",
                      (unsigned)savedWifiRetryAttempts,
                      (unsigned long)(nextSavedWifiRetryMs - nowMs));
      }
    } else if (gStaJoinUntilMs != 0 &&
               (int32_t)(nowMs - gStaJoinUntilMs) >= 0) {
      if (lastWifiDisconnectReason() == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT &&
          gHandshakeFailStreak < UINT8_MAX) {
        gHandshakeFailStreak++;
      }
      gWifiConnecting = false;
      gWifiJoinQuietLoads = false;
      gStaJoinUntilMs = 0;
      setWifiJoinRadioPowerRequired(false);
      applyHomeWifiRadio(gWheelsActiveNow);
      Serial.printf("[PENBOT_WIFI] join_window_expired status=%d ip=%s reason=%d streak=%u\n",
                    (int)WiFi.status(), WiFi.localIP().toString().c_str(),
                    lastWifiDisconnectReason(), (unsigned)gHandshakeFailStreak);
      restoreSoftApAfterStaOnly(apSsid);
      ensurePenBotSoftAp(apSsid, wantSta);
      if (wantSta) {
        WiFi.setAutoReconnect(true);
        if (WiFi.status() != WL_CONNECTED) {
          scheduleSavedWifiRetry(nowMs, savedWifiRetryAttempts,
                                 nextSavedWifiRetryMs);
        }
      }
    }

    const WifiScanStatus scanStatus = getWifiScanStatus();
    const bool scanBusy = scanStatus.phase == WifiScanPhase::Queued ||
                          scanStatus.phase == WifiScanPhase::Running ||
                          scanStatus.phase == WifiScanPhase::Complete;
    const bool softApPhone = softApHasPhoneClient();
    // Allow retries even while SoftAP is briefly down during STA-only recovery.
    // Skip while a save→reboot is pending (boot will auto-join).
    // Skip while a phone is on PenBot-Setup — mid-session join flaps SoftAP.
    if (!staUp && wantSta && gWifiRebootAtMs == 0 && !scanBusy && !softApPhone &&
        !gWifiConnecting && !savedWifiJoinInFlight() &&
        (nextSavedWifiRetryMs == 0 ||
         (int32_t)(nowMs - nextSavedWifiRetryMs) >= 0)) {
      if (currentHomeWifiConnected()) {
        nextSavedWifiRetryMs = 0;
        savedWifiRetryAttempts = 0;
      } else if (startSavedWifiJoin(ssid, pass, packBoot)) {
        nextSavedWifiRetryMs = 0;
      } else {
        ensurePenBotSoftAp(apSsid, true);
        scheduleSavedWifiRetry(nowMs, savedWifiRetryAttempts,
                               nextSavedWifiRetryMs);
      }
    } else if (!staUp && wantSta && softApPhone && gWifiRebootAtMs == 0 &&
               !gWifiConnecting) {
      // Hold retries until the phone leaves SoftAP or Connect schedules reboot.
      // Also stop IDF STA auto-reconnect — those attempts flap SoftAP too.
      WiFi.setAutoReconnect(false);
      nextSavedWifiRetryMs = nowMs + 5000u;
    }

    if (scanStatus.phase == WifiScanPhase::Queued &&
        !gWifiConnecting && !savedWifiJoinInFlight()) {
      // User scan is allowed on SoftAP (brief beacon hiccup OK). Only block
      // while house STA is already linked — that scan drops the LAN link.
      if (staUp || currentHomeWifiConnected()) {
        setWifiScanStatus(WifiScanPhase::Failed, -4);
        Serial.println("[PENBOT_WIFI] scan=blocked sta_linked=1");
      } else if ((WiFi.getMode() & WIFI_STA) == 0 &&
                 !WiFi.enableSTA(true) &&
                 (WiFi.getMode() & WIFI_STA) == 0) {
        setWifiScanStatus(WifiScanPhase::Failed, -3);
        Serial.println("[PENBOT_WIFI] scan=failed sta_enable=0");
      } else {
        WiFi.scanDelete();
        const int scanResult = WiFi.scanNetworks(true, true, false, 120);
        if (scanResult == WIFI_SCAN_RUNNING) {
          setWifiScanStatus(WifiScanPhase::Running);
          Serial.println("[PENBOT_WIFI] scan=started mode=active");
        } else if (scanResult >= 0) {
          setWifiScanStatus(WifiScanPhase::Complete);
          Serial.printf("[PENBOT_WIFI] scan=complete networks=%d\n", scanResult);
        } else {
          setWifiScanStatus(WifiScanPhase::Failed, scanResult);
          Serial.printf("[PENBOT_WIFI] scan=failed code=%d\n", scanResult);
        }
      }
    } else if (scanStatus.phase == WifiScanPhase::Running) {
      const int scanResult = WiFi.scanComplete();
      if (scanResult >= 0) {
        setWifiScanStatus(WifiScanPhase::Complete);
        Serial.printf("[PENBOT_WIFI] scan=complete networks=%d\n", scanResult);
      } else if (scanResult != WIFI_SCAN_RUNNING) {
        setWifiScanStatus(WifiScanPhase::Failed, scanResult);
        Serial.printf("[PENBOT_WIFI] scan=failed code=%d\n", scanResult);
      }
    }

    // Only clear home-Wi-Fi telemetry when STA is truly down — not during a
    // brief DHCP/SSID glitch while WiFi.status() is still WL_CONNECTED.
    if (!staUp && WiFi.status() != WL_CONNECTED) {
      setStaInternetState(false, false);
      gApInternetShared = false;
      nextInternetProbeMs = 0;
      if (globalTelemetry.wifiConnected) {
        globalTelemetry.wifiConnected = false;
        globalTelemetry.wifiSsid[0] = '\0';
        strlcpy(globalTelemetry.wifiIp, WiFi.softAPIP().toString().c_str(),
                sizeof(globalTelemetry.wifiIp));
      }
    }

    if (staUp && (captiveDns || !globalTelemetry.wifiConnected)) {
      enableStaInternetSharing();
      applyHomeWifiRadio(false);
      captiveDns = false;
      globalTelemetry.wifiConnected = true;
      char staSsid[33] = "";
      copyHomeStaSsid(staSsid, sizeof(staSsid));
      strlcpy(globalTelemetry.wifiSsid, staSsid, sizeof(globalTelemetry.wifiSsid));
      strlcpy(globalTelemetry.wifiIp, homeStaIp().toString().c_str(),
              sizeof(globalTelemetry.wifiIp));
      ensurePenBotSoftAp(apSsid, true);
      hidePairingQrOnHomeWifi();
      aiRequestLinkCheck();
    }
    if (!staUp && (int32_t)(nowMs - nextWifiDiagMs) >= 0) {
      nextWifiDiagMs = nowMs + 15000u;
      int8_t txQdbm = 0;
      const esp_err_t txPowerResult = esp_wifi_get_max_tx_power(&txQdbm);
      Serial.printf("[PENBOT_WIFI] diag ap=%d mode=%d status=%d sta_ip=%s ap_ip=%s channel=%d join_pending=%d join_tx=%d tx_qdbm=%d tx_result=%s\n",
                    gSoftApUp ? 1 : 0, (int)WiFi.getMode(), (int)WiFi.status(),
                    WiFi.STA.localIP().toString().c_str(),
                    WiFi.softAPIP().toString().c_str(), homeStaChannel(),
                    savedWifiJoinInFlight() ? 1 : 0,
                    wifiJoinRadioPowerRequired() ? 1 : 0, (int)txQdbm,
                    esp_err_to_name(txPowerResult));
    }
    const WifiScanStatus currentScan = getWifiScanStatus();
    if (staUp && currentScan.phase != WifiScanPhase::Queued &&
        currentScan.phase != WifiScanPhase::Running &&
        (nextInternetProbeMs == 0 ||
         (int32_t)(millis() - nextInternetProbeMs) >= 0)) {
      const bool internetAvailable = probeStaInternet();
      setStaInternetState(true, internetAvailable);
      nextInternetProbeMs = millis() + 20000u;
      Serial.printf("[Core 0] Internet probe %s\n",
                    internetAvailable ? "OK" : "FAILED");
    }
    if (!staUp && !captiveDns && gSoftApUp) {
      dnsServer.start(53, "*", WiFi.softAPIP());
      captiveDns = true;
    }
    if (captiveDns) dnsServer.processNextRequest();

    // Broadcast 10Hz Telemetry JSON to connected Web Dashboard clients
    if (ws.count() > 0 &&
        xSemaphoreTake(telemetryMutex, pdMS_TO_TICKS(10)) == pdTRUE) {
      JsonDocument doc;
      doc["usonic"] = globalTelemetry.usonicDistanceMm;
      doc["cliff"] = globalTelemetry.cliffLeftTriggered || globalTelemetry.cliffRightTriggered;
      doc["cliffL"] = globalTelemetry.cliffLeftTriggered;
      doc["cliffR"] = globalTelemetry.cliffRightTriggered;
      doc["cliffFront"] = globalTelemetry.cliffRightTriggered;
      doc["cliffBack"] = globalTelemetry.cliffLeftTriggered;
      doc["cliffFrontRaw"] = globalTelemetry.cliffFrontRaw;
      doc["cliffBackRaw"] = globalTelemetry.cliffBackRaw;
      doc["cliffFrontMm"] = globalTelemetry.cliffFrontMm;
      doc["cliffBackMm"] = globalTelemetry.cliffBackMm;
      doc["touch"] = globalTelemetry.touchActive;
      doc["pan"] = globalTelemetry.currentPan;
      doc["tilt"] = globalTelemetry.currentTilt;
      doc["emotion"] = globalTelemetry.currentEmotion;
      doc["psram"] = globalTelemetry.freePsramBytes;
      {
        char phase[16], heard[100], reply[140];
        bool aiReady = false, aiListen = true, aiConvo = false;
        aiCopyStatus(phase, sizeof(phase), heard, sizeof(heard), reply, sizeof(reply),
                     &aiReady, &aiListen, &aiConvo);
        doc["voicePhase"] = phase;
        doc["heard"] = heard;
        doc["reply"] = reply;
        doc["aiReady"] = aiReady;
        doc["aiListen"] = aiListen;
        doc["aiConvo"] = aiConvo;
      }
      doc["wifiConnected"] = staUp;
      doc["wifiRouterConnected"] = staUp;
      const StaInternetState internet = getStaInternetState();
      doc["wifiInternetConnected"] =
          staUp && internet.checked && internet.available;
      doc["wifiInternetChecked"] = internet.checked;
      doc["wifiInternet"] = internet.available;
      doc["wifiApInternetShared"] = gApInternetShared;
      doc["wifiIp"] = staUp && homeStaIp() != IPAddress(0, 0, 0, 0)
                          ? homeStaIp().toString()
                          : WiFi.softAPIP().toString();
      doc["wifiSsid"] = staUp ? globalTelemetry.wifiSsid : "";
      doc["wifiSavedSsid"] = ssid;
      doc["apSsid"] = PENBOT_AP_SSID;
      doc["isApMode"] = !staUp;
      doc["showPairingQr"] = globalTelemetry.showPairingQr;
      doc["showClock"] = globalTelemetry.showClock;
      doc["showSpotify"] = globalTelemetry.showSpotify;
      doc["spotifyTitle"] = globalTelemetry.spotifyTitle;
      doc["spotifyArtist"] = globalTelemetry.spotifyArtist;
      doc["botName"] = globalBotName;
      doc["region"] = globalTimeConfig.region;
      doc["timezone"] = globalTimeConfig.timezone;
      {
        char clockBuf[16];
        penbotFormatClock12(clockBuf, sizeof(clockBuf));
        doc["clockText"] = clockBuf;
        doc["timeReady"] = penbotTimeReady();
      }

      String payload;
      serializeJson(doc, payload);
      ws.textAll(payload);
      xSemaphoreGive(telemetryMutex);
    }

    // Push live voice status for web chat inside Core 0 when a client is connected.
    if (ws.count() > 0) {
      static char lastVoiceStage[12] = "";
      static bool lastVoiceLocked = false, lastVoiceConvo = false;
      static uint32_t voiceStageSinceMs = 0, lastVoiceSendMs = 0;
      VoiceLive vl;
      aiVoiceLive(&vl);
      const char* vStage = "listen";
      if (penbotAmpPlaying()) vStage = "speak";
      else if (!strcmp(vl.stage, "RECORDING")) vStage = "record";
      else if (!strcmp(vl.stage, "BUSY") || !strcmp(vl.stage, "TRANSCRIBING")) vStage = "transcribe";
      else if (!strcmp(vl.stage, "THINKING")) vStage = "think";
      else if (!strcmp(vl.stage, "SPEAKING")) vStage = "voice";
      const bool vLocked = penbotVoiceSessionHold() || penbotVoiceTurnLocked();
      const uint32_t nowV = millis();
      const bool vChanged = strcmp(vStage, lastVoiceStage) != 0 ||
                            vLocked != lastVoiceLocked || vl.convo != lastVoiceConvo;
      if (strcmp(vStage, lastVoiceStage) != 0) voiceStageSinceMs = nowV;
      if (vChanged || (uint32_t)(nowV - lastVoiceSendMs) >= 200u) {
        strlcpy(lastVoiceStage, vStage, sizeof(lastVoiceStage));
        lastVoiceLocked = vLocked;
        lastVoiceConvo = vl.convo;
        lastVoiceSendMs = nowV;
        char vbuf[256];
        snprintf(vbuf, sizeof(vbuf),
                 "{\"voice\":{\"stage\":\"%s\",\"ms\":%lu,\"locked\":%s,\"convo\":%s,"
                 "\"left\":%lu,\"total\":%lu,\"mic\":%.0f,\"floor\":%.0f,\"voiced\":%s,"
                 "\"micOk\":%s}}",
                 vStage, (unsigned long)(nowV - voiceStageSinceMs),
                 vLocked ? "true" : "false", vl.convo ? "true" : "false",
                 (unsigned long)vl.convoLeftMs, (unsigned long)vl.convoTotalMs,
                 (double)penbotMicEnv(), (double)penbotMicFloor(),
                 penbotMicVoiced() ? "true" : "false",
                 penbotMicSignalLive() ? "true" : "false");
        ws.textAll(vbuf);
      }
    }

    vTaskDelay(pdMS_TO_TICKS(50)); // 20Hz live sensors / cliff / usonic
  }
}

void setup() {
  holdMotorsOff();
  pinMode(PIN_SERVO_NECK_PAN, OUTPUT);
  digitalWrite(PIN_SERVO_NECK_PAN, LOW);
  pinMode(PIN_USONIC_TRIG, OUTPUT);
  digitalWrite(PIN_USONIC_TRIG, LOW);
  // Backlight off before LittleFS.begin()/prefs.begin() — the mount (or a
  // format after a bad image) can take tens of seconds, and the panel must not
  // burn 3V3 backlight current through it.
  pinMode(PIN_TFT_BLK, OUTPUT);
  digitalWrite(PIN_TFT_BLK, LOW);
  // MAX98357A VIN is on 3V3 with SD hard-wired high, so the amp is always
  // enabled. Park BCLK/LRC/DIN LOW before the I2S driver exists so floating
  // clock/data pins are not amplified into hiss/static during boot.
  pinMode(PIN_AMP_BCLK, OUTPUT);
  digitalWrite(PIN_AMP_BCLK, LOW);
  pinMode(PIN_AMP_LRC, OUTPUT);
  digitalWrite(PIN_AMP_LRC, LOW);
  pinMode(PIN_AMP_DIN, OUTPUT);
  digitalWrite(PIN_AMP_DIN, LOW);
  // BOD already cleared in initVariant(); re-assert before any heavy init.
  disableBrownoutDetector();
  // Speaker owner lock before any task can play (voice + emotion cues).
  if (!ampMutex) ampMutex = xSemaphoreCreateMutex();
  // Set cruise CPU once at boot (never dynamically toggle inside 60Hz loop).
  setCpuFrequencyMhz((uint32_t)(penbotUsbRail() ? CPU_MHZ_USB
                                                               : BOOT_PACK_CPU_MHZ));
  // Keep ST7789 charge pump in reset during cold-start bulk capacitor pre-charge soak.
  pinMode(PIN_TFT_RST, OUTPUT);
  digitalWrite(PIN_TFT_RST, LOW);
  if (!penbotUsbRail()) delay(500);

  Serial.begin(115200);
  delay(200);
  Serial.println(" [READY]");
  Serial.printf("[Setup] Last reset reason: %s\n", resetReasonName());
  penbotCrumbLoadAtBoot();
  Serial.printf("[Setup] State before reset: %s\n", gLastResetState);
  Serial.println("[Setup] Brownout detector disabled; instant dual-wheel keep-alive armed.");

  Serial.println("\n========================================================");
  Serial.println("   CYBER-CUBE MINI (PEN-AI-BOT) — MONOLITH FIRMWARE    ");
  Serial.println("========================================================");
  Serial.printf("Flash: %uMB | PSRAM: %uMB (Free: %uKB)\n",
                (unsigned int)(ESP.getFlashChipSize() / (1024 * 1024)),
                (unsigned int)(ESP.getPsramSize() / (1024 * 1024)),
                (unsigned int)(ESP.getFreePsram() / 1024));
  Serial.println("Core 0: Network / Web OS / AI Cloud Bridge / MAX98357A Amp");
  Serial.println("Core 1: 60FPS Eyes / Kinematics / Safety Sensors");
  Serial.printf("Mic I2S%d SD=%d WS=%d SCK=%d | Amp I2S%d BCLK=%d LRC=%d DIN=%d\n",
                I2S_MIC_PORT_NUM, PIN_MIC_SD, PIN_MIC_WS, PIN_MIC_SCK,
                I2S_AMP_PORT_NUM, PIN_AMP_BCLK, PIN_AMP_LRC, PIN_AMP_DIN);
  Serial.printf(
      "DRV8833 AIN1=%d AIN2=%d BIN1=%d BIN2=%d STBY=%d | Neck %d-%d deg\n",
      PIN_MOT_AIN1, PIN_MOT_AIN2, PIN_MOT_BIN1, PIN_MOT_BIN2, PIN_MOT_STBY,
      NECK_PAN_MIN, NECK_PAN_MAX);
  Serial.println(
      "Power: VM 470uF+0.1uF at DRV8833 | 10-22uF at IP5306 5V pad | "
      "1000uF at neck servo | mic+amp on 3V3");
  Serial.println("========================================================\n");
  Serial.flush();

  // Mount LittleFS and NVS cleanly before spawning Core 0 & Core 1 tasks.
  // Retry read-only mount once before ever formatting so a rail sag never formats flash.
  if (!LittleFS.begin(false)) {
    delay(250);
    if (!LittleFS.begin(false)) {
      LittleFS.begin(true);
    }
  }
  prefs.begin("penbot", false);
  if (!penbotUsbRail()) delay(250);

  // 1. Initialize ST7789 IPS Display cleanly in setup()
  // Leave screen black — Core 1 plays the centered boot welcome next.
  Serial.println("[Setup] Initializing ST7789 Display..."); Serial.flush();
  tft.init();
  if (!penbotUsbRail()) delay(250);
  Serial.println("[Setup] ST7789 Display initialized (awaiting boot welcome)!"); Serial.flush();

  cmdQueue = xQueueCreate(10, sizeof(RobotCommand));
  wifiConnectQueue = xQueueCreate(1, sizeof(WifiConnectRequest));
  telemetryMutex = xSemaphoreCreateMutex();
  displayReadySemaphore = xSemaphoreCreateBinary();
  if (!displayReadySemaphore) {
    Serial.println("[Setup] Display-ready semaphore unavailable; using timed network startup.");
    Serial.flush();
  }

  // Core 1 finishes the welcome animation before Core 0 starts AP/STA.
  xTaskCreatePinnedToCore(TaskCore1Hardware, "Core1_HW", 8192, NULL, 2, NULL,
                          1);
  if (!penbotUsbRail()) {
    vTaskDelay(pdMS_TO_TICKS(BOOT_PACK_CORE0_DELAY_MS));
  }
  xTaskCreatePinnedToCore(TaskCore0Network, "Core0_Net", 10240, NULL, 1, NULL,
                          0);

  Serial.println("\n-------------------------------------------------------");
  Serial.println(" READY! Type whatever you want PenBot to speak.");
  Serial.println(" Commands: 'human', 'time', 'chime', or any sentence.");
  Serial.println("-------------------------------------------------------");
  Serial.print("PenBot> ");
  Serial.flush();
}

void loop() {
  static String serialIn = "";
  while (Serial.available() > 0) {
    char c = (char)Serial.read();
    if (c == '\r' || c == '\n') {
      if (serialIn.length() > 0) {
        serialIn.trim();
        Serial.printf("\n[Speech Terminal] Received: \"%s\"\n", serialIn.c_str());

        if (serialIn.equalsIgnoreCase("human") || serialIn.equalsIgnoreCase("demo")) {
          Serial.println("[Speech] Playing studio human voice greeting...");
          playHumanVoiceGreeting();
        } else if (serialIn.equalsIgnoreCase("time") || serialIn.equalsIgnoreCase("what time is it") || serialIn.equalsIgnoreCase("whats the time")) {
          char spoken[96];
          penbotFormatClockSpoken(spoken, sizeof(spoken));
          Serial.printf("[Speech] Speaking time: \"%s\"\n", spoken);
          penbotShowClock((uint32_t)CLOCK_SHOW_MS);
          talkSay(spoken);
        } else if (serialIn.equalsIgnoreCase("chime") || serialIn.equalsIgnoreCase("melody") || serialIn.equalsIgnoreCase("beep")) {
          Serial.println("[Sound] Playing musical chime...");
          ampBootBeep();
        } else if (serialIn.startsWith("vol ") || serialIn.startsWith("vol=")) {
          int v = serialIn.substring(4).toInt();
          if (v >= 1 && v <= 100) {
            globalVoiceConfig.volume = v;
            Serial.printf("[Config] Volume set to: %d%%\n", v);
            talkSay("volume updated");
          }
        } else if (serialIn.startsWith("pitch ") || serialIn.startsWith("pitch=")) {
          float p = serialIn.substring(6).toFloat();
          if (p >= 0.5f && p <= 2.0f) {
            globalVoiceConfig.pitch = p;
            Serial.printf("[Config] Pitch set to: %.2f\n", p);
            talkSay("pitch updated");
          }
        } else {
          Serial.printf("[Speech] Speaking: \"%s\"\n", serialIn.c_str());
          talkSay(serialIn.c_str());
          Serial.println("[Speech] Speech complete.");
        }

        serialIn = "";
        Serial.print("\nPenBot> ");
        Serial.flush();
      }
    } else if (c == '\b' || c == 127) {
      if (serialIn.length() > 0) {
        serialIn.remove(serialIn.length() - 1);
        Serial.print("\b \b");
        Serial.flush();
      }
    } else {
      serialIn += c;
      Serial.print(c); // Echo character back to terminal
      Serial.flush();
    }
  }

#if SERIAL_TELEMETRY_MS > 0
  // Optional background telemetry (disabled by default to save power/CPU).
  static uint32_t lastPrint = 0;
  if (serialIn.length() == 0 && millis() - lastPrint >= (uint32_t)SERIAL_TELEMETRY_MS) {
    lastPrint = millis();
    if (xSemaphoreTake(telemetryMutex, pdMS_TO_TICKS(10)) == pdTRUE) {
      Serial.printf(
          "\n[PEN-BOT] Alive | WiFi: %s | IP: %s | Pan: %d | PSRAM Free: %u KB\nChuwi> ",
          (WiFi.status() == WL_CONNECTED ? WiFi.SSID().c_str() : "PenBot-Setup"),
          (WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString().c_str() : WiFi.softAPIP().toString().c_str()),
          globalTelemetry.currentPan,
          (unsigned int)(ESP.getFreePsram() / 1024));
      Serial.flush();
      xSemaphoreGive(telemetryMutex);
    }
  }
#endif
  vTaskDelay(pdMS_TO_TICKS(20));
}
