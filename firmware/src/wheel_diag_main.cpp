#include <Arduino.h>
#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>

#include "config.h"
#include "driver/gpio.h"
#include "esp32-hal-periman.h"
#include "esp_rom_gpio.h"
#include "soc/gpio_sig_map.h"
#include "soc/rtc_cntl_reg.h"
#include "hal/brownout_ll.h"

// ============================================================================
// WHEEL DIAG — DRV8833 IN/IN
// As-soldered: AIN1=12, AIN2=13, BIN1=10, BIN2=9, STBY=48
// MOT_INVERT_LEFT: L FWD = GPIO 13 HIGH / 12 LOW, L REV = GPIO 12 HIGH / 13 LOW.
//
//   python -m platformio run -e wheel-test --target upload
// ============================================================================

static constexpr uint32_t kMoveMs = 2200;
static constexpr uint32_t kPauseMs = 800;

static SPIClass* spi = nullptr;
static Adafruit_ST7789* tft = nullptr;
static int gPad12 = -1;
static int gPad13 = -1;

static void disableBrownout() {
  brownout_ll_intr_clear();
  brownout_ll_intr_enable(false);
  brownout_ll_reset_config(false, 0, BROWNOUT_RESET_LEVEL_SYSTEM);
  brownout_ll_ana_reset_enable(false);
  brownout_ll_bod_enable(false);
  WRITE_PERI_REG(RTC_CNTL_BROWN_OUT_REG, 0);
}

static void forceDigital(uint8_t pin, int level) {
  perimanClearPinBus(pin);
  gpio_hold_dis((gpio_num_t)pin);
  gpio_reset_pin((gpio_num_t)pin);
  esp_rom_gpio_pad_select_gpio(pin);
  esp_rom_gpio_connect_out_signal(pin, SIG_GPIO_OUT_IDX, false, false);
  pinMode(pin, OUTPUT);  // must register with Arduino or digitalWrite is a no-op
  digitalWrite(pin, level ? HIGH : LOW);
  gpio_set_level((gpio_num_t)pin, level ? 1 : 0);
}

static int readPad(uint8_t pin) { return (int)gpio_get_level((gpio_num_t)pin); }

static void motorsIdle() {
  forceDigital(PIN_MOT_AIN1, 0);
  forceDigital(PIN_MOT_AIN2, 0);
  forceDigital(PIN_MOT_BIN1, 0);
  forceDigital(PIN_MOT_BIN2, 0);
  forceDigital(PIN_MOT_STBY, 0);
}

// IN/IN. MOT_INVERT_LEFT: FWD uses AIN2 (GPIO 13), REV uses AIN1 (GPIO 12).
static void driveInIn(int leftDir, int rightDir) {
#if MOT_INVERT_LEFT
  leftDir = -leftDir;
#endif
#if MOT_INVERT_RIGHT
  rightDir = -rightDir;
#endif
  motorsIdle();
  forceDigital(PIN_MOT_STBY, 1);
  delay(20);
  if (leftDir > 0) {
    forceDigital(PIN_MOT_AIN1, 1);
    forceDigital(PIN_MOT_AIN2, 0);
  } else if (leftDir < 0) {
    forceDigital(PIN_MOT_AIN1, 0);
    forceDigital(PIN_MOT_AIN2, 1);
  }
  delay(80);
  if (rightDir > 0) {
    forceDigital(PIN_MOT_BIN1, 1);
    forceDigital(PIN_MOT_BIN2, 0);
  } else if (rightDir < 0) {
    forceDigital(PIN_MOT_BIN1, 0);
    forceDigital(PIN_MOT_BIN2, 1);
  }
}

static void showPhase(const char* title, const char* detail, uint16_t color) {
  Serial.printf("[WHEEL] %s — %s  pad12=%d pad13=%d\n", title, detail, gPad12,
                gPad13);
  if (!tft) return;
  tft->fillScreen(0x0000);
  tft->setTextWrap(false);
  tft->setTextColor(color);
  tft->setTextSize(3);
  tft->setCursor(8, 24);
  tft->print(title);
  tft->setTextSize(2);
  tft->setTextColor(0xFFFF);
  tft->setCursor(8, 80);
  tft->print(detail);
  tft->setTextSize(1);
  tft->setTextColor(0xC618);
  tft->setCursor(8, 130);
  tft->printf("pad GPIO12=%d  GPIO13=%d", gPad12, gPad13);
  tft->setCursor(8, 152);
  tft->print("L FWD=13H 12L (inverted)");
  tft->setCursor(8, 170);
  tft->print("L REV=12H 13L   R 10/9");
  tft->setCursor(8, 196);
  tft->print("Never both-HIGH (brake)");
  tft->setCursor(8, 214);
  tft->print("VM = battery +");
}

static void holdMs(uint32_t ms) {
  const uint32_t until = millis() + ms;
  while ((int32_t)(millis() - until) < 0) {
    disableBrownout();
    gPad12 = readPad(PIN_MOT_AIN1);
    gPad13 = readPad(PIN_MOT_AIN2);
    delay(20);
  }
}

static void runMove(const char* title, const char* detail, int leftDir,
                    int rightDir, uint16_t color) {
  motorsIdle();
  gPad12 = -1;
  gPad13 = -1;
  showPhase(title, detail, color);
  driveInIn(leftDir, rightDir);
  holdMs(kMoveMs);
  motorsIdle();
  showPhase("STOP", detail, 0x8410);
  holdMs(kPauseMs);
}

void setup() {
  disableBrownout();
  motorsIdle();
  Serial.begin(115200);
  delay(200);
  Serial.println("=== WHEEL DIAG (DRV8833 IN/IN) ===");

  // Known-good right forward before TFT (GPIO 10 HIGH, 9 LOW).
  driveInIn(0, +1);
  delay(1200);
  motorsIdle();
  delay(200);
  driveInIn(+1, 0);  // left forward (inverted: GPIO 13 HIGH)
  delay(1200);
  motorsIdle();
  delay(200);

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
  motorsIdle();
  showPhase("READY", "IN/IN drive", 0x07FF);
  motorsIdle();
  holdMs(1000);
}

void loop() {
  disableBrownout();
  runMove("L FWD", "13H 12L", +1, 0, 0x07E0);
  runMove("L REV", "12H 13L", -1, 0, 0xF800);
  runMove("R FWD", "10H 9L", 0, +1, 0x07E0);
  runMove("R REV", "9H 10L", 0, -1, 0xF800);
  runMove("FORWARD", "both FWD", +1, +1, 0x07E0);
  runMove("REVERSE", "both REV", -1, -1, 0xF800);
  runMove("LEFT", "spin", -1, +1, 0x07FF);
  runMove("RIGHT", "spin", +1, -1, 0xFD20);
  showPhase("PAUSE", "repeat", 0x8410);
  motorsIdle();
  holdMs(1500);
}
