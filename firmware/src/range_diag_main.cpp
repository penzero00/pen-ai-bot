#include <Arduino.h>
#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>

#include "config.h"

// ============================================================================
// RANGE DIAG — Ultrasonic live distances + scare/avoid thresholds
// Touch gold plate (GPIO4): short tap = cycle STOP (scared) mm
//                          long hold = cycle CLEAR (caution) mm
// Serial prints live values every 250ms for logging.
// ============================================================================

SPIClass *customSpi = nullptr;
Adafruit_ST7789 *tft = nullptr;

static uint16_t gUsonicMm = 2000;
static bool gUsonicOk = false;

static uint16_t gStopMm = WALL_STOP_DIST_MM;   // → SCARED / reverse
static uint16_t gClearMm = WALL_CLEAR_DIST_MM; // → caution / prefer turn

static const uint16_t kStopPresets[] = {80, 100, 120, 150, 180, 200, 250};
static const uint16_t kClearPresets[] = {150, 180, 220, 280, 350, 450, 600};
static int gStopIdx = 2;
static int gClearIdx = 2;

static uint32_t gLastUiMs = 0;
static uint32_t gLastLogMs = 0;
static uint32_t gTouchHighSince = 0;
static bool gTouchPrev = false;
static bool gLongApplied = false;

static uint16_t readUsonicMm(void) {
  digitalWrite(PIN_USONIC_TRIG, LOW);
  delayMicroseconds(2);
  digitalWrite(PIN_USONIC_TRIG, HIGH);
  delayMicroseconds(10);
  digitalWrite(PIN_USONIC_TRIG, LOW);
  const unsigned long us = pulseIn(PIN_USONIC_ECHO, HIGH, 20000);
  if (us == 0) return 0;
  const uint32_t mm = us * 343ul / 2000ul;
  if (mm < 20 || mm > 2500) return 0;
  return (uint16_t)mm;
}

static const char *zoneName(uint16_t mm, bool ok) {
  if (!ok) return "----";
  if (mm < gStopMm) return "SCARE";
  if (mm < gClearMm) return "CAUTION";
  return "SAFE";
}

static uint16_t zoneColor(uint16_t mm, bool ok) {
  if (!ok) return 0x8410;
  if (mm < gStopMm) return ST77XX_RED;
  if (mm < gClearMm) return ST77XX_ORANGE;
  return ST77XX_GREEN;
}

static void syncPresetIdx(void) {
  gStopIdx = 0;
  for (int i = 0; i < (int)(sizeof(kStopPresets) / sizeof(kStopPresets[0]));
       i++) {
    if (kStopPresets[i] == gStopMm) gStopIdx = i;
  }
  gClearIdx = 0;
  for (int i = 0; i < (int)(sizeof(kClearPresets) / sizeof(kClearPresets[0]));
       i++) {
    if (kClearPresets[i] == gClearMm) gClearIdx = i;
  }
}

static void drawUi(void) {
  if (!tft) return;
  tft->fillScreen(ST77XX_BLACK);
  tft->drawRect(2, 2, 236, 236, ST77XX_CYAN);

  tft->setTextColor(ST77XX_CYAN);
  tft->setTextSize(2);
  tft->setCursor(8, 8);
  tft->print("RANGE TUNE");

  tft->setTextSize(1);
  tft->setTextColor(ST77XX_YELLOW);
  tft->setCursor(8, 32);
  tft->print("STOP=scared  CLEAR=caution");

  tft->setTextColor(0x8410);
  tft->setCursor(8, 52);
  tft->print("head laser removed");

  // Ultrasonic block
  tft->setTextColor(ST77XX_WHITE);
  tft->setCursor(8, 100);
  tft->print("USONIC body (TRIG1/ECHO42)");
  tft->setTextSize(2);
  tft->setTextColor(zoneColor(gUsonicMm, gUsonicOk));
  tft->setCursor(8, 116);
  if (gUsonicOk) tft->printf("%4u mm", (unsigned)gUsonicMm);
  else tft->print("---- mm");
  tft->setTextSize(1);
  tft->setCursor(140, 124);
  tft->print(zoneName(gUsonicMm, gUsonicOk));

  // Thresholds
  tft->drawFastHLine(8, 148, 224, 0x4208);
  tft->setTextColor(ST77XX_RED);
  tft->setCursor(8, 156);
  tft->printf("STOP  %u mm  (scared+reverse)", (unsigned)gStopMm);
  tft->setTextColor(ST77XX_ORANGE);
  tft->setCursor(8, 172);
  tft->printf("CLEAR %u mm  (turn/slow)", (unsigned)gClearMm);

  const uint16_t fused = gUsonicOk ? gUsonicMm : 2000;
  const bool fusedOk = gUsonicOk;
  tft->setTextColor(ST77XX_WHITE);
  tft->setCursor(8, 192);
  tft->printf("FUSED fwd %s%u mm -> %s", fusedOk ? "" : "?",
              (unsigned)(fusedOk ? fused : 0), zoneName(fused, fusedOk));

  tft->setTextColor(0x8410);
  tft->setCursor(8, 212);
  tft->print("Tap=STOP  Hold=CLEAR  GPIO4");
  tft->setCursor(8, 224);
  tft->printf("cfg.h now STOP=%d CLEAR=%d", WALL_STOP_DIST_MM,
              WALL_CLEAR_DIST_MM);
}

void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println();
  Serial.println("========================================");
  Serial.println(" RANGE DIAG — ultrasonic tune");
  Serial.printf(" Boot thresholds STOP=%d CLEAR=%d\n", WALL_STOP_DIST_MM,
                WALL_CLEAR_DIST_MM);
  Serial.println(" Tap GPIO4: cycle STOP   Hold: cycle CLEAR");
  Serial.println("========================================");

  syncPresetIdx();
  // Snap displayed presets to nearest matching boot config.
  for (int i = 0; i < (int)(sizeof(kStopPresets) / sizeof(kStopPresets[0]));
       i++) {
    if (kStopPresets[i] >= WALL_STOP_DIST_MM) {
      gStopIdx = i;
      gStopMm = kStopPresets[i];
      break;
    }
  }
  for (int i = 0; i < (int)(sizeof(kClearPresets) / sizeof(kClearPresets[0]));
       i++) {
    if (kClearPresets[i] >= WALL_CLEAR_DIST_MM) {
      gClearIdx = i;
      gClearMm = kClearPresets[i];
      break;
    }
  }
  if (gClearMm <= gStopMm) {
    gClearMm = gStopMm + 80;
  }

  pinMode(PIN_TFT_BLK, OUTPUT);
  digitalWrite(PIN_TFT_BLK, HIGH);
  pinMode(PIN_TFT_RST, OUTPUT);
  digitalWrite(PIN_TFT_RST, HIGH);
  delay(10);
  digitalWrite(PIN_TFT_RST, LOW);
  delay(20);
  digitalWrite(PIN_TFT_RST, HIGH);
  delay(120);

  customSpi = new SPIClass(FSPI);
  customSpi->begin(PIN_TFT_SCK, -1, PIN_TFT_MOSI, -1);
  tft = new Adafruit_ST7789(customSpi, -1, PIN_TFT_DC, PIN_TFT_RST);
  tft->init(240, 240, SPI_MODE3);
  tft->setSPISpeed(20000000);
  tft->setRotation(TFT_ROTATION);
  tft->fillScreen(ST77XX_BLACK);

  pinMode(PIN_SERVO_WHEEL_L, OUTPUT);
  pinMode(PIN_SERVO_WHEEL_R, OUTPUT);
  pinMode(PIN_SERVO_NECK_PAN, OUTPUT);
  digitalWrite(PIN_SERVO_WHEEL_L, LOW);
  digitalWrite(PIN_SERVO_WHEEL_R, LOW);
  digitalWrite(PIN_SERVO_NECK_PAN, LOW);

  pinMode(PIN_USONIC_TRIG, OUTPUT);
  pinMode(PIN_USONIC_ECHO, INPUT);
  digitalWrite(PIN_USONIC_TRIG, LOW);

  touchSetConfig(2000, TOUCH_VOLT_LIM_L_0V5, TOUCH_VOLT_LIM_H_2V2);

  Serial.println("[RANGE] head laser removed — ultrasonic only");

  drawUi();
}

void loop() {
  const uint32_t now = millis();

  // --- Sensors ---
  const uint16_t u = readUsonicMm();
  if (u > 0) {
    gUsonicMm = u;
    gUsonicOk = true;
  }

  // --- Touch: tap = STOP preset, hold = CLEAR preset ---
  const uint32_t raw = (uint32_t)touchRead(PIN_TOUCH_PAD);
  static uint32_t rest = 0;
  if (rest == 0) rest = raw;
  const uint32_t rise = (raw > rest) ? (raw - rest) : 0;
  const bool hit = rise > 2500;
  if (hit) {
    if (gTouchHighSince == 0) gTouchHighSince = now;
    if (!gLongApplied && (now - gTouchHighSince) > 700) {
      gClearIdx = (gClearIdx + 1) %
                  (int)(sizeof(kClearPresets) / sizeof(kClearPresets[0]));
      gClearMm = kClearPresets[gClearIdx];
      if (gClearMm <= gStopMm) gClearMm = gStopMm + 50;
      gLongApplied = true;
      Serial.printf("[RANGE] CLEAR -> %u mm\n", (unsigned)gClearMm);
      drawUi();
    }
  } else {
    if (gTouchPrev && gTouchHighSince != 0 && !gLongApplied &&
        (now - gTouchHighSince) < 700) {
      gStopIdx =
          (gStopIdx + 1) % (int)(sizeof(kStopPresets) / sizeof(kStopPresets[0]));
      gStopMm = kStopPresets[gStopIdx];
      if (gClearMm <= gStopMm) {
        // bump clear above stop
        for (int i = 0; i < (int)(sizeof(kClearPresets) / sizeof(kClearPresets[0]));
             i++) {
          if (kClearPresets[i] > gStopMm) {
            gClearIdx = i;
            gClearMm = kClearPresets[i];
            break;
          }
        }
      }
      Serial.printf("[RANGE] STOP -> %u mm (CLEAR %u)\n", (unsigned)gStopMm,
                    (unsigned)gClearMm);
      drawUi();
    }
    if (!hit) {
      rest = (rest * 15 + raw) / 16;
      gTouchHighSince = 0;
      gLongApplied = false;
    }
  }
  gTouchPrev = hit;

  if (now - gLastLogMs >= 250) {
    gLastLogMs = now;
    Serial.printf(
        "[RANGE] usonic=%s%umm  STOP=%u CLEAR=%u  U=%s\n",
        gUsonicOk ? "" : "?", (unsigned)gUsonicMm, (unsigned)gStopMm,
        (unsigned)gClearMm, zoneName(gUsonicMm, gUsonicOk));
  }

  if (now - gLastUiMs >= 200) {
    gLastUiMs = now;
    drawUi();
  }
  delay(20);
}
