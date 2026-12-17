// XPT2046 resistive touch wrapper (own SPI bus on the CYD).
//
// The XPT2046_Touchscreen library only reads the panel after its IRQ line
// fires, which never happens reliably on this board (GPIO36 is not always
// wired/pulled up). This driver polls the controller directly over VSPI using
// the same conversion sequence as the library, so touch works without the IRQ.
#include "touch.h"
#include "config.h"
#include <SPI.h>
#include <math.h>

static SPIClass touchSpi(VSPI);
static const SPISettings TS_SPI(2000000, MSBFIRST, SPI_MODE0);
static bool inited = false;
static bool prevDown = false;
static bool logEnabled = false;
static uint32_t lastLogMs = 0;

void touchSetLog(bool on) { logEnabled = on; lastLogMs = 0; }

static int16_t bestTwoAvg(int16_t a, int16_t b, int16_t c) {
  int16_t da = (int16_t)abs(a - b), db = (int16_t)abs(b - c), dc = (int16_t)abs(c - a);
  if (da <= db && da <= dc) return (a + b) >> 1;
  if (db <= da && db <= dc) return (b + c) >> 1;
  return (a + c) >> 1;
}

void touchBegin() {
  pinMode(TOUCH_CS, OUTPUT);
  digitalWrite(TOUCH_CS, HIGH);
  touchSpi.begin(TOUCH_SCLK, TOUCH_MISO, TOUCH_MOSI, TOUCH_CS);
  inited = true;
}

bool touchPoll(int16_t &x, int16_t &y, int16_t &z) {
  if (!inited) return false;
  int16_t data[6] = {0, 0, 0, 0, 0, 0};
  int16_t zz;

  touchSpi.beginTransaction(TS_SPI);
  digitalWrite(TOUCH_CS, LOW);
  touchSpi.transfer(0xB1);                        // Z1
  int16_t z1 = touchSpi.transfer16(0xC1) >> 3;    // Z2
  zz = z1 + 4095;
  int16_t z2 = touchSpi.transfer16(0x91) >> 3;    // X
  zz -= z2;
  if (zz >= 400) {
    touchSpi.transfer16(0x91);                    // dummy X
    data[0] = touchSpi.transfer16(0xD1) >> 3;     // Y
    data[1] = touchSpi.transfer16(0x91) >> 3;     // X
    data[2] = touchSpi.transfer16(0xD1) >> 3;     // Y
    data[3] = touchSpi.transfer16(0x91) >> 3;     // X
  }
  data[4] = touchSpi.transfer16(0xD0) >> 3;       // Y
  data[5] = touchSpi.transfer16(0x00) >> 3;
  digitalWrite(TOUCH_CS, HIGH);
  touchSpi.endTransaction();

  if (logEnabled && millis() - lastLogMs > 150) {
    lastLogMs = millis();
    Serial.printf("tlog z=%d d=%d,%d,%d,%d,%d,%d\n", zz, data[0], data[1], data[2], data[3], data[4], data[5]);
  }
  if (zz < 400) {
    prevDown = false;
    return false;
  }
  int16_t rx = bestTwoAvg(data[0], data[2], data[4]);
  int16_t ry = bestTwoAvg(data[1], data[3], data[5]);

  int xx = map(rx, TOUCH_RAW_X_MIN, TOUCH_RAW_X_MAX, 0, LCD_W - 1);
  int yy = map(ry, TOUCH_RAW_Y_MIN, TOUCH_RAW_Y_MAX, 0, LCD_H - 1);
  x = (int16_t)constrain(xx, 0, LCD_W - 1);
  y = (int16_t)constrain(yy, 0, LCD_H - 1);
  z = zz;
  if (!prevDown) {
    prevDown = true;
    Serial.printf("touchraw rx=%d ry=%d z=%d -> x=%d y=%d\n", rx, ry, zz, x, y);
  }
  return true;
}
