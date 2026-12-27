#include "touch.h"
#include "config.h"
#include <SPI.h>

static const SPISettings TOUCH_SPI(2000000, MSBFIRST, SPI_MODE0);
static const int RAW_RANGE = 3800;  // nutzbarer Messbereich ueber die volle Breite/Hoehe

// 12-Bit-Messwert; das naechste Kommando wird waehrend des Lesens mitgeschickt.
static int measure(uint8_t next) { return SPI.transfer16(next) >> 3 & 0xFFF; }

static int median(int a, int b, int c) { return max(min(a, b), min(max(a, b), c)); }

static bool readRaw(int &x, int &y) {
  int xs[3], ys[3];
  SPI.beginTransaction(TOUCH_SPI);
  digitalWrite(PIN_TOUCH_CS, LOW);
  SPI.transfer(0xB1);              // Z1
  int z1 = measure(0xC1);          // Z2
  int z2 = measure(0xD1);          // X
  measure(0xD1);                   // erster X-Wert ist ungenau
  for (int i = 0; i < 3; i++) {
    xs[i] = measure(0x91);
    ys[i] = measure(0xD1);
  }
  measure(0xB1);                   // Druck am Ende noch einmal pruefen
  int z1End = measure(0xC1);
  int z2End = measure(0x80);       // danach stromsparend
  SPI.transfer16(0);
  digitalWrite(PIN_TOUCH_CS, HIGH);
  SPI.endTransaction();

  x = median(xs[0], xs[1], xs[2]);
  y = median(ys[0], ys[1], ys[2]);
  return z1 + 4095 - z2 > TOUCH_MIN_PRESSURE && z1End + 4095 - z2End > TOUCH_MIN_PRESSURE;
}

void touchBegin() {
  pinMode(PIN_TOUCH_CS, OUTPUT);
  digitalWrite(PIN_TOUCH_CS, HIGH);
}

Gesture touchPoll() {
  static int startX, startY, lastX, lastY, samples = 0;
  static uint32_t lastSample = 0, lastSeen = 0;

  if (millis() - lastSample < 5) return Gesture::None;
  lastSample = millis();

  int x, y;
  if (readRaw(x, y)) {
    lastSeen = millis();
    if (samples == 0) {
      startX = x;
      startY = y;
    }
    lastX = x;
    lastY = y;
    samples++;
    return Gesture::None;
  }
  // Kurze Aussetzer beim Wischen ueberbruecken
  if (samples == 0 || millis() - lastSeen < 60) return Gesture::None;
  int n = samples;
  samples = 0;
  if (n < 2) return Gesture::None;

  int dx = (lastX - startX) * SCREEN_W / RAW_RANGE;
  int dy = (lastY - startY) * SCREEN_H / RAW_RANGE;
  if (TOUCH_FLIP_X != (ROTATION == 2)) dx = -dx;
  if (TOUCH_FLIP_Y != (ROTATION == 2)) dy = -dy;
  Serial.printf("Touch dx=%d dy=%d n=%d\n", dx, dy, n);

  if (abs(dx) >= SWIPE_MIN_PX && abs(dx) > abs(dy))
    return dx < 0 ? Gesture::SwipeLeft : Gesture::SwipeRight;
  if (abs(dy) >= SWIPE_MIN_PX && abs(dy) > abs(dx))
    return dy < 0 ? Gesture::SwipeUp : Gesture::SwipeDown;
  if (abs(dx) <= TAP_MAX_PX && abs(dy) <= TAP_MAX_PX) return Gesture::Tap;
  return Gesture::None;
}
