#include <Arduino.h>
#include <string.h>
#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#include <ESP32Servo.h>

#include "config.h"
#include "driver/gpio.h"
#include "soc/io_mux_reg.h"
#include "soc/usb_serial_jtag_reg.h"
#include "soc/rtc_cntl_reg.h"
#include "hal/brownout_ll.h"
#include "esp_rom_gpio.h"
#include "soc/gpio_sig_map.h"

// ============================================================================
// SENSOR DIAG — brass touch (GPIO 2) + both TCRT cliffs analog (14 / 8)
//
// Live thresholds from config.h. Neck stays at center (no sweep).
//
//   python -m platformio run -e touch-test --target upload
// Restore main:
//   python -m platformio run --target upload
// ============================================================================

static SPIClass* spi = nullptr;
static Adafruit_ST7789* tft = nullptr;
static Servo neck;

static uint32_t touchRest = 0;
static uint8_t touchConfirm = 0;
static uint8_t touchRelease = 0;
static bool touchHit = false;
static bool touchParkedWire = false;
static uint32_t touchRaw = 0;
static uint32_t touchSwing = 0;
static uint32_t touchNeed = 0;
static uint32_t touchWireMax = 0;  // peak idle swing (no hand)
static uint32_t touchSteadySince = 0;
static uint32_t touchLastRaw = 0;
static uint32_t touchHighSince = 0;

static uint8_t cliffFrontRaw = 0;
static uint8_t cliffBackRaw = 0;
static uint8_t raw41 = 0;
static uint8_t raw47 = 0;
static uint8_t raw48 = 0;
static uint8_t raw38 = 0;
static uint32_t frontAdc = 0;
static uint32_t frontAdcMin = 4095;
static uint32_t frontAdcMax = 0;
static uint32_t frontAdcMinHold = 4095;
static uint32_t frontAdcMaxHold = 0;
static uint16_t frontDeskN = 0;
static uint16_t frontCliffN = 0;
static uint16_t frontHist[40];
static uint8_t frontHistLen = 0;
static uint8_t frontHistI = 0;
static bool frontHasAdc = false;
static uint32_t backAdc = 0;
static uint32_t backAdcMin = 4095;
static uint32_t backAdcMax = 0;
static uint32_t backAdcMinHold = 4095;
static uint32_t backAdcMaxHold = 0;
static uint16_t backDeskN = 0;
static uint16_t backCliffN = 0;
static uint16_t backHist[40];
static uint8_t backHistLen = 0;
static uint8_t backHistI = 0;
static bool backHasAdc = false;
static uint32_t backMv = 0;
static uint32_t lastCliffDrawMs = 0;
static uint32_t holdResetMs = 0;
static uint16_t usonicMm = 0;
static uint32_t lastUsonicMs = 0;
static uint8_t usonicFail = 0;
static uint8_t lastFront = 0xFF;
static uint8_t lastBack = 0xFF;
static uint8_t last48 = 0xFF;
static uint8_t last38 = 0xFF;
static uint16_t edgesFront = 0;
static uint16_t edgesBack = 0;
static uint16_t edges48 = 0;
static uint16_t edges38 = 0;
static uint32_t loopTick = 0;

static int neckAngle = NECK_PAN_CENTER;
static uint32_t lastDrawMs = 0;

static const adc_attenuation_t kCliffAdcAtten = ADC_2_5db;

static void disableBrownout() {
  brownout_ll_intr_clear();
  brownout_ll_intr_enable(false);
  brownout_ll_reset_config(false, 0, BROWNOUT_RESET_LEVEL_SYSTEM);
  brownout_ll_ana_reset_enable(false);
  brownout_ll_bod_enable(false);
  WRITE_PERI_REG(RTC_CNTL_BROWN_OUT_REG, 0);
}

// gpio_reset_pin() ENABLES a pull-up and can leave JTAG/SPI pads driving the
// TCRT D0 line (detect LED stuck off, reading stuck HIGH).
static void bindHiZInput(gpio_num_t pin) {
  gpio_hold_dis(pin);
  gpio_config_t conf;
  memset(&conf, 0, sizeof(conf));
  conf.pin_bit_mask = (1ULL << (unsigned)pin);
  conf.mode = GPIO_MODE_INPUT;
  conf.pull_up_en = GPIO_PULLUP_DISABLE;
  conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
  conf.intr_type = GPIO_INTR_DISABLE;
  gpio_config(&conf);
  gpio_set_direction(pin, GPIO_MODE_INPUT);
  gpio_set_pull_mode(pin, GPIO_FLOATING);
  gpio_pullup_dis(pin);
  gpio_pulldown_dis(pin);
  esp_rom_gpio_connect_out_signal((uint32_t)pin, SIG_GPIO_OUT_IDX, false, false);
  uint32_t mux = 0;
  int func = 1;
  if (pin == GPIO_NUM_41) {
    mux = IO_MUX_GPIO41_REG;
    func = FUNC_MTDI_GPIO41;
  } else if (pin == GPIO_NUM_47) {
    mux = IO_MUX_GPIO47_REG;
    func = FUNC_SPICLK_P_GPIO47;
  }
  if (mux) {
    PIN_FUNC_SELECT(mux, func);
    PIN_INPUT_ENABLE(mux);
    PIN_PULLUP_DIS(mux);
    PIN_PULLDWN_DIS(mux);
    PIN_SLP_PULLUP_DISABLE(mux);
    PIN_SLP_PULLDOWN_DISABLE(mux);
  }
}

static void bindInput(gpio_num_t pin, bool pullup) {
  bindHiZInput(pin);
  if (pullup) gpio_set_pull_mode(pin, GPIO_PULLUP_ONLY);
}

static uint8_t readGpio(gpio_num_t pin) {
  return (uint8_t)gpio_get_level(pin);
}

static void bindBackCliffGpio() {
  // GPIO 8 analog like GPIO 14 — do not force FUNC_GPIO (that drops ADC).
  pinMode(PIN_CLIFF_BACK_L, INPUT);
  analogSetPinAttenuation(PIN_CLIFF_BACK_L, ADC_11db);
  bindHiZInput(GPIO_NUM_41);
  bindHiZInput(GPIO_NUM_47);
}

static uint16_t pingUsonicMm() {
  digitalWrite(PIN_USONIC_TRIG, LOW);
  delayMicroseconds(2);
  digitalWrite(PIN_USONIC_TRIG, HIGH);
  delayMicroseconds(10);
  digitalWrite(PIN_USONIC_TRIG, LOW);
  const unsigned long us =
      pulseIn(PIN_USONIC_ECHO, HIGH, (unsigned long)USONIC_TIMEOUT_US);
  if (us >= 80 && us < (unsigned long)USONIC_TIMEOUT_US) {
    const uint32_t mm = us * 343UL / 2000UL;
    if (mm >= (uint32_t)USONIC_MIN_MM && mm <= (uint32_t)USONIC_MAX_MM) {
      usonicFail = 0;
      return (uint16_t)mm;
    }
  }
  if (usonicFail < 255) usonicFail++;
  if (usonicFail >= (uint8_t)USONIC_FAIL_AS_CLOSE) return 30;
  return 0;
}

static void noteEdge(uint8_t now, uint8_t* last, uint16_t* edges) {
  if (*last != 0xFF && now != *last && *edges < 999) (*edges)++;
  *last = now;
}

static void motorsOff() {
  // Do not drive GPIO 48 (STBY) as an output — it sits next to GPIO 47 on
  // J3, and a one-pin-off solder would short the back TCRT D0 to GND.
  pinMode(PIN_MOT_AIN1, OUTPUT);
  pinMode(PIN_MOT_AIN2, OUTPUT);
  pinMode(PIN_MOT_BIN1, OUTPUT);
  pinMode(PIN_MOT_BIN2, OUTPUT);
  digitalWrite(PIN_MOT_AIN1, LOW);
  digitalWrite(PIN_MOT_AIN2, LOW);
  digitalWrite(PIN_MOT_BIN1, LOW);
  digitalWrite(PIN_MOT_BIN2, LOW);
  bindInput((gpio_num_t)PIN_MOT_STBY, false);
}

static uint32_t readTouchAvg() {
  uint32_t s = 0;
  for (int i = 0; i < TOUCH_SAMPLES_PER_POLL; i++) {
    s += (uint32_t)touchRead(PIN_TOUCH_PAD);
  }
  return s / (uint32_t)TOUCH_SAMPLES_PER_POLL;
}

static bool cliffPinHasAdc(uint8_t pin) { return pin >= 1 && pin <= 20; }

static const int kCliffBurst = 48;

static void sortU16(uint16_t* a, int n) {
  for (int i = 1; i < n; i++) {
    uint16_t x = a[i];
    int j = i - 1;
    while (j >= 0 && a[j] > x) {
      a[j + 1] = a[j];
      j--;
    }
    a[j + 1] = x;
  }
}

struct CliffBurst {
  uint32_t median;
  uint16_t mn;
  uint16_t mx;
  uint16_t nDesk;
  uint16_t nCliff;
};

static uint16_t mvToFrontCounts(uint32_t mv) {
  uint32_t c = (mv * 4095u + ((uint32_t)CLIFF_BACK_25DB_MV / 2u)) /
               (uint32_t)CLIFF_BACK_25DB_MV;
  if (c > 4095u) c = 4095u;
  return (uint16_t)c;
}

static uint16_t medianMilliVolts(uint8_t pin, int n) {
  analogSetPinAttenuation(pin, ADC_11db);
  uint16_t v[16];
  if (n > 16) n = 16;
  if (n < 1) n = 1;
  for (int i = 0; i < n; i++) v[i] = (uint16_t)analogReadMilliVolts(pin);
  sortU16(v, n);
  return v[n / 2];
}

static adc_attenuation_t cliffAtten(uint8_t pin) {
  return (pin == (uint8_t)PIN_CLIFF_BACK_L) ? ADC_11db : kCliffAdcAtten;
}

static uint16_t cliffDeskMax(uint8_t pin) {
  (void)pin;
  return (uint16_t)CLIFF_ADC_DESK_MAX;
}

static CliffBurst sampleCliffAdc(uint8_t pin) {
  CliffBurst out;
  memset(&out, 0, sizeof(out));
  out.mn = 4095;
  if (!cliffPinHasAdc(pin)) return out;
  analogSetPinAttenuation(pin, cliffAtten(pin));
  const uint16_t deskMax = cliffDeskMax(pin);
  uint16_t v[kCliffBurst];
  for (int i = 0; i < kCliffBurst; i++) {
    uint16_t s = (uint16_t)analogRead(pin);
    v[i] = s;
    if (s < out.mn) out.mn = s;
    if (s > out.mx) out.mx = s;
    if (s <= deskMax) out.nDesk++;
    else out.nCliff++;
  }
  sortU16(v, kCliffBurst);
  out.median = v[kCliffBurst / 2];
  return out;
}

static uint16_t cliffHistSample(const CliffBurst& b) {
  return (uint16_t)b.median;
}

static bool backIsCliff() {
  return cliffBackRaw || backMv > (uint32_t)CLIFF_BACK_MV_TRIP ||
         backAdc > (uint32_t)CLIFF_ADC_DESK_MAX;
}

static const char* backZone() { return backIsCliff() ? "CLIFF" : "DESK"; }

static const char* cliffZone() {
  return (frontAdc > (uint32_t)CLIFF_ADC_DESK_MAX) ? "CLIFF" : "DESK";
}

static uint16_t adcBandColor(uint16_t h, uint16_t deskMax) {
  return (h > deskMax) ? 0xFD20 : 0x07E0;
}

static void drawBar(int16_t x, int16_t y, int16_t w, int16_t h, uint32_t val,
                    uint32_t maxV, uint16_t color) {
  tft->drawRect(x, y, w, h, 0x8410);
  if (maxV == 0) maxV = 1;
  int16_t fill = (int16_t)((val * (uint32_t)(w - 2)) / maxV);
  if (fill > w - 2) fill = w - 2;
  tft->fillRect(x + 1, y + 1, w - 2, h - 2, 0x0000);
  if (fill > 0) tft->fillRect(x + 1, y + 1, fill, h - 2, color);
}

static void drawCliffAdcPanel(int16_t y, const char* name, uint8_t pin,
                              uint8_t d0, uint32_t now, uint32_t mn,
                              uint32_t mx, uint32_t mnHold, uint32_t mxHold,
                              uint16_t deskN, uint16_t cliffN, bool hasAdc,
                              const uint16_t* hist, uint8_t histI,
                              uint8_t histLen) {
  const uint16_t deskMax = cliffDeskMax(pin);
  const bool cliff = now > (uint32_t)deskMax;
  const uint16_t zCol = cliff ? 0xFD20 : 0x07E0;
  tft->fillRect(8, y, 224, 58, 0x0000);
  tft->setTextSize(1);
  tft->setTextWrap(false);
  tft->setTextColor(zCol);
  tft->setCursor(8, y);
  tft->printf("%s GPIO%d  %s", name, pin, cliff ? "CLIFF" : "DESK");
  tft->setTextColor(0xC618);
  tft->setCursor(8, y + 12);
  if (hasAdc) {
    tft->printf("D0 now=%lu  desk/cliff %u/%u", (unsigned long)now,
                (unsigned)deskN, (unsigned)cliffN);
    tft->setCursor(8, y + 22);
    tft->printf("min=%lu max=%lu  hold %lu-%lu", (unsigned long)mn,
                (unsigned long)mx, (unsigned long)mnHold,
                (unsigned long)mxHold);
  } else {
    tft->printf("D0=%s  adc=n/a", d0 ? "HIGH" : "LOW");
  }
  drawBar(8, y + 34, 224, 7, hasAdc ? now : (d0 ? 1u : 0u),
          hasAdc ? 4095u : 1u, zCol);
  tft->drawRect(8, y + 43, 224, 16, 0x8410);
  if (histLen > 0) {
    const uint8_t n = histLen;
    for (uint8_t i = 0; i < n; i++) {
      uint8_t idx = (uint8_t)((histI + 40 - n + i) % 40);
      uint16_t h = hist[idx];
      int16_t bh = hasAdc ? (int16_t)((h * 14u) / 4095u) : (h ? 12 : 2);
      if (bh < 1) bh = 1;
      int16_t x = 9 + (int16_t)((i * 222) / n);
      tft->drawFastVLine(x, y + 44 + (14 - bh), bh, adcBandColor(h, deskMax));
    }
  }
}

static void drawBackPanel() {
  const int16_t y = 156;
  const bool cliff = backIsCliff();
  const uint16_t zCol = cliff ? 0xFD20 : 0x07E0;
  tft->fillRect(8, y, 224, 58, 0x0000);
  tft->setTextSize(1);
  tft->setTextWrap(false);
  tft->setTextColor(zCol);
  tft->setCursor(8, y);
  tft->printf("BACK GPIO%d  %s", PIN_CLIFF_BACK_L, cliff ? "CLIFF" : "DESK");
  tft->setTextColor(0xC618);
  tft->setCursor(8, y + 12);
  tft->printf("D0=%s  %lumV  now=%lu", cliffBackRaw ? "HIGH" : "LOW",
              (unsigned long)backMv, (unsigned long)backAdc);
  tft->setCursor(8, y + 22);
  const bool stuck = !cliff && (backAdcMaxHold < backAdcMinHold + 40);
  tft->setTextColor(stuck ? 0xFD20 : 0xC618);
  if (stuck) {
    tft->print("lift: turn POT or move wire to A0");
  } else {
    tft->printf("min=%lu max=%lu  hold %lu-%lu", (unsigned long)backAdcMin,
                (unsigned long)backAdcMax, (unsigned long)backAdcMinHold,
                (unsigned long)backAdcMaxHold);
  }
  drawBar(8, y + 34, 224, 7, backAdc, 4095u, zCol);
  tft->drawRect(8, y + 43, 224, 16, 0x8410);
  if (backHistLen > 0) {
    const uint8_t n = backHistLen;
    for (uint8_t i = 0; i < n; i++) {
      uint8_t idx = (uint8_t)((backHistI + 40 - n + i) % 40);
      uint16_t h = backHist[idx];
      int16_t bh = (int16_t)((h * 14u) / 4095u);
      if (bh < 1) bh = 1;
      int16_t x = 9 + (int16_t)((i * 222) / n);
      tft->drawFastVLine(x, y + 44 + (14 - bh), bh,
                         adcBandColor(h, (uint16_t)CLIFF_ADC_DESK_MAX));
    }
  }
}

static void drawUi() {
  tft->fillScreen(0x0000);
  tft->setTextWrap(false);
  tft->setTextColor(0x07FF);
  tft->setTextSize(2);
  tft->setCursor(8, 6);
  tft->print("SENSOR TEST");

  // --- Touch ---
  tft->setTextSize(1);
  const char* touchLabel = touchParkedWire ? "WIRE"
                           : touchHit      ? "HIT"
                                           : "idle";
  tft->setTextColor(touchParkedWire ? 0xFD20
                   : touchHit       ? 0x07E0
                                    : 0xFFFF);
  tft->setCursor(8, 28);
  tft->printf("TOUCH GPIO%d  %s", PIN_TOUCH_PAD, touchLabel);
  tft->setTextColor(0xC618);
  tft->setCursor(8, 40);
  tft->printf("raw=%lu rest=%lu swing=%lu", (unsigned long)touchRaw,
              (unsigned long)touchRest, (unsigned long)touchSwing);
  tft->setCursor(8, 52);
  tft->printf("need=%lu  (min %d + %d/%d rest)", (unsigned long)touchNeed,
              TOUCH_DELTA_COUNTS, TOUCH_DELTA_PCT_NUM, TOUCH_DELTA_PCT_DEN);
  const uint32_t barMax = (touchNeed > 0) ? (touchNeed * 3u) : 1u;
  drawBar(8, 64, 224, 10, touchSwing, barMax, touchHit ? 0x07E0 : 0xFD20);
  tft->setCursor(8, 78);
  tft->setTextColor(touchWireMax >= touchNeed ? 0xF800 : 0x8410);
  tft->printf("neck-wire swing max=%lu %s", (unsigned long)touchWireMax,
              (touchWireMax >= touchNeed) ? "FALSE HIT" : "ok");

  drawCliffAdcPanel(96, "FRONT", PIN_CLIFF_FRONT_R, cliffFrontRaw, frontAdc,
                    frontAdcMin, frontAdcMax, frontAdcMinHold, frontAdcMaxHold,
                    frontDeskN, frontCliffN, frontHasAdc, frontHist, frontHistI,
                    frontHistLen);
  drawBackPanel();

  const bool bump = (usonicMm > 0 && usonicMm < (uint16_t)USONIC_STOP_DIST_MM);
  tft->setTextSize(1);
  tft->setTextColor(bump ? 0xF800 : 0x07FF);
  tft->setCursor(8, 224);
  if (usonicMm == 0) {
    tft->printf("BUMP ---  e48=%u", (unsigned)edges48);
  } else {
    tft->printf("BUMP %umm %s  e48=%u", (unsigned)usonicMm,
                bump ? "STOP" : "ok", (unsigned)edges48);
  }
}

void setup() {
  disableBrownout();
  motorsOff();
  Serial.begin(115200);
  delay(250);
  Serial.println("=== SENSOR DIAG  touch + cliffs ===");

  pinMode(PIN_TFT_BLK, OUTPUT);
  digitalWrite(PIN_TFT_BLK, HIGH);
  pinMode(PIN_TFT_RST, OUTPUT);
  digitalWrite(PIN_TFT_RST, HIGH);
  delay(20);
  digitalWrite(PIN_TFT_RST, LOW);
  delay(20);
  digitalWrite(PIN_TFT_RST, HIGH);
  delay(80);

  spi = new SPIClass(HSPI);
  spi->begin(PIN_TFT_SCK, -1, PIN_TFT_MOSI, -1);
  tft = new Adafruit_ST7789(spi, -1, PIN_TFT_DC, PIN_TFT_RST);
  tft->init(240, 240, SPI_MODE3);
  tft->setSPISpeed(16000000);
  tft->setRotation(TFT_ROTATION);
  tft->fillScreen(0x0000);

  analogReadResolution(12);
  analogSetAttenuation(kCliffAdcAtten);
  pinMode(PIN_USONIC_TRIG, OUTPUT);
  pinMode(PIN_USONIC_ECHO, INPUT);
  digitalWrite(PIN_USONIC_TRIG, LOW);
  CLEAR_PERI_REG_MASK(USB_SERIAL_JTAG_CONF0_REG,
                      USB_SERIAL_JTAG_USB_JTAG_BRIDGE_EN);
  SET_PERI_REG_MASK(USB_SERIAL_JTAG_CONF0_REG, USB_SERIAL_JTAG_USB_PAD_ENABLE);
  bindInput((gpio_num_t)PIN_CLIFF_FRONT_R, false);
  analogSetPinAttenuation(PIN_CLIFF_FRONT_R, kCliffAdcAtten);
  bindBackCliffGpio();
  bindInput((gpio_num_t)PIN_MOT_STBY, false);
  bindInput((gpio_num_t)38, false);
  {
    uint32_t sumF = 0;
    uint32_t sumB = 0;
    for (int i = 0; i < CLIFF_CAL_SAMPLES; i++) {
      sumF += sampleCliffAdc(PIN_CLIFF_FRONT_R).median;
      sumB += medianMilliVolts(PIN_CLIFF_BACK_L, 8);
      delay(4);
    }
    Serial.printf(
        "[Cliff] boot FRONT GPIO%d adc=%lu  BACK GPIO%d %lumV now=%u D0=%u\n",
        PIN_CLIFF_FRONT_R,
        (unsigned long)(sumF / (uint32_t)CLIFF_CAL_SAMPLES), PIN_CLIFF_BACK_L,
        (unsigned long)(sumB / (uint32_t)CLIFF_CAL_SAMPLES),
        (unsigned)mvToFrontCounts(sumB / (uint32_t)CLIFF_CAL_SAMPLES),
        (unsigned)digitalRead(PIN_CLIFF_BACK_L));
  }

  touchSetConfig((uint32_t)TOUCH_CHG_TIMES, TOUCH_VOLT_LIM_L_0V5,
                 TOUCH_VOLT_LIM_H_2V2);
  delay(TOUCH_SETTLE_MS);
  uint32_t sum = 0;
  for (int i = 0; i < TOUCH_BASELINE_SAMPLES; i++) {
    sum += readTouchAvg();
    delay(8);
  }
  touchRest = sum / (uint32_t)TOUCH_BASELINE_SAMPLES;
  Serial.printf("[Touch] GPIO%d rest=%lu need min=%d pct=%d/%d\n", PIN_TOUCH_PAD,
                (unsigned long)touchRest, TOUCH_DELTA_COUNTS,
                TOUCH_DELTA_PCT_NUM, TOUCH_DELTA_PCT_DEN);

  ESP32PWM::allocateTimer(0);
  neck.setPeriodHertz(50);
  neck.attach(PIN_SERVO_NECK_PAN, NECK_SERVO_MIN_US, NECK_SERVO_MAX_US);
  neck.write(NECK_PAN_CENTER);
  neckAngle = NECK_PAN_CENTER;
}

void loop() {
  loopTick++;
  disableBrownout();
  digitalWrite(PIN_MOT_AIN1, LOW);
  digitalWrite(PIN_MOT_AIN2, LOW);
  digitalWrite(PIN_MOT_BIN1, LOW);
  digitalWrite(PIN_MOT_BIN2, LOW);

  touchRaw = readTouchAvg();
  if (touchRest == 0) touchRest = touchRaw;
  if (touchLastRaw == 0) touchLastRaw = touchRaw;
  const uint32_t rise =
      (touchRaw > touchRest) ? (touchRaw - touchRest) : 0u;
  const uint32_t drop =
      (touchRest > touchRaw) ? (touchRest - touchRaw) : 0u;
  touchSwing = (rise > drop) ? rise : drop;
  const uint32_t pctFloor =
      (touchRest * (uint32_t)TOUCH_DELTA_PCT_NUM) /
      (uint32_t)TOUCH_DELTA_PCT_DEN;
  touchNeed = (pctFloor > (uint32_t)TOUCH_DELTA_COUNTS)
                  ? pctFloor
                  : (uint32_t)TOUCH_DELTA_COUNTS;
  const uint32_t nowMs = millis();
  const uint32_t rawJitter =
      (touchRaw > touchLastRaw) ? (touchRaw - touchLastRaw)
                                : (touchLastRaw - touchRaw);
  if (rawJitter <= (uint32_t)TOUCH_STEADY_JITTER) {
    if (touchSteadySince == 0) touchSteadySince = nowMs;
  } else {
    touchSteadySince = 0;
  }
  touchLastRaw = touchRaw;
  touchParkedWire =
      touchSwing < (uint32_t)TOUCH_WIRE_SWING_MAX &&
      touchSteadySince != 0 &&
      (nowMs - touchSteadySince) >= (uint32_t)TOUCH_STEADY_MS;
  if (touchParkedWire) {
    touchRest = (touchRest * 3u + touchRaw) / 4u;
    if (touchRest < 1u) touchRest = 1u;
  }
  const uint32_t holdNeed = touchNeed / 2u;
  const bool tipCandidate =
      !touchParkedWire &&
      (touchSwing >= touchNeed || (touchHit && touchSwing >= holdNeed));
  if (tipCandidate) {
    touchRelease = 0;
    if (touchConfirm < 255) touchConfirm++;
  } else {
    touchConfirm = 0;
    if (touchRelease < 255) touchRelease++;
    if (!touchHit && touchRelease >= (uint8_t)TOUCH_RELEASE_SAMPLES &&
        touchSwing < (touchNeed / 3u)) {
      touchRest = (touchRest * (uint32_t)TOUCH_BASELINE_DIV + touchRaw) /
                  ((uint32_t)TOUCH_BASELINE_DIV + 1u);
    }
  }
  if (touchConfirm >= (uint8_t)TOUCH_CONFIRM_SAMPLES) {
    if (touchHighSince == 0) touchHighSince = nowMs;
    touchHit = (nowMs - touchHighSince) >= (uint32_t)TOUCH_DEBOUNCE_MS;
  } else if (touchRelease >= (uint8_t)TOUCH_RELEASE_SAMPLES) {
    touchHighSince = 0;
    touchHit = false;
  }

  cliffFrontRaw = readGpio((gpio_num_t)PIN_CLIFF_FRONT_R);
  cliffBackRaw = readGpio((gpio_num_t)PIN_CLIFF_BACK_L);
  raw41 = readGpio(GPIO_NUM_41);
  raw47 = readGpio(GPIO_NUM_47);
  raw48 = readGpio((gpio_num_t)PIN_MOT_STBY);
  raw38 = readGpio((gpio_num_t)38);
  noteEdge(cliffFrontRaw, &lastFront, &edgesFront);
  noteEdge(cliffBackRaw, &lastBack, &edgesBack);
  noteEdge(raw48, &last48, &edges48);
  noteEdge(raw38, &last38, &edges38);
  frontHasAdc = cliffPinHasAdc(PIN_CLIFF_FRONT_R);
  if (frontHasAdc) {
    const CliffBurst b = sampleCliffAdc(PIN_CLIFF_FRONT_R);
    frontAdc = b.median;
    frontAdcMin = b.mn;
    frontAdcMax = b.mx;
    frontDeskN = b.nDesk;
    frontCliffN = b.nCliff;
    if (b.mn < frontAdcMinHold) frontAdcMinHold = b.mn;
    if (b.mx > frontAdcMaxHold) frontAdcMaxHold = b.mx;
    frontHist[frontHistI] = cliffHistSample(b);
    frontHistI = (uint8_t)((frontHistI + 1) % 40);
    if (frontHistLen < 40) frontHistLen++;
  }
  backHasAdc = cliffPinHasAdc(PIN_CLIFF_BACK_L);
  if (backHasAdc) {
    analogSetPinAttenuation(PIN_CLIFF_BACK_L, ADC_11db);
    uint16_t mvBurst[12];
    uint16_t deskN = 0;
    for (int i = 0; i < 12; i++) {
      mvBurst[i] = (uint16_t)analogReadMilliVolts(PIN_CLIFF_BACK_L);
    }
    sortU16(mvBurst, 12);
    backMv = mvBurst[6];
    uint16_t shown = mvToFrontCounts(backMv);
    if (cliffBackRaw) shown = 4095;
    backAdc = shown;
    backAdcMin = mvToFrontCounts(mvBurst[0]);
    backAdcMax = cliffBackRaw ? 4095 : mvToFrontCounts(mvBurst[11]);
    for (int i = 0; i < 12; i++) {
      if (mvToFrontCounts(mvBurst[i]) <= (uint16_t)CLIFF_ADC_DESK_MAX) deskN++;
    }
    backDeskN = deskN;
    backCliffN = (uint16_t)(12 - deskN);
    if (backAdc < backAdcMinHold) backAdcMinHold = backAdc;
    if (backAdc > backAdcMaxHold) backAdcMaxHold = backAdc;
    backHist[backHistI] = (uint16_t)backAdc;
    backHistI = (uint8_t)((backHistI + 1) % 40);
    if (backHistLen < 40) backHistLen++;
  }

  neckAngle = NECK_PAN_CENTER;
  if (!touchHit && !touchParkedWire && touchSwing > touchWireMax)
    touchWireMax = touchSwing;

  const uint32_t now = millis();
  if (now - lastUsonicMs >= (uint32_t)USONIC_PING_GAP_MS) {
    lastUsonicMs = now;
    const uint16_t mm = pingUsonicMm();
    if (mm != 0) usonicMm = mm;
  }
  if (now - holdResetMs >= 4000) {
    holdResetMs = now;
    frontAdcMinHold = frontAdcMin;
    frontAdcMaxHold = frontAdcMax;
    backAdcMinHold = backAdcMin;
    backAdcMaxHold = backAdcMax;
  }
  if (now - lastDrawMs >= 250) {
    lastDrawMs = now;
    drawUi();
    Serial.printf(
        "[Sens] touch raw=%lu swing=%lu %s | F GPIO%d now=%lu %s | usonic=%umm | "
        "B GPIO%d D0=%s now=%lu %s %lumV  41=%u 47=%u\n",
        (unsigned long)touchRaw, (unsigned long)touchSwing,
        touchParkedWire ? "WIRE" : (touchHit ? "HIT" : "idle"),
        PIN_CLIFF_FRONT_R, (unsigned long)frontAdc, cliffZone(),
        (unsigned)usonicMm, PIN_CLIFF_BACK_L,
        cliffBackRaw ? "HIGH" : "LOW", (unsigned long)backAdc, backZone(),
        (unsigned long)backMv, (unsigned)raw41, (unsigned)raw47);
  } else if (now - lastCliffDrawMs >= 40) {
    lastCliffDrawMs = now;
    drawCliffAdcPanel(96, "FRONT", PIN_CLIFF_FRONT_R, cliffFrontRaw, frontAdc,
                      frontAdcMin, frontAdcMax, frontAdcMinHold,
                      frontAdcMaxHold, frontDeskN, frontCliffN, frontHasAdc,
                      frontHist, frontHistI, frontHistLen);
    drawBackPanel();
  }
  delay(2);
}
