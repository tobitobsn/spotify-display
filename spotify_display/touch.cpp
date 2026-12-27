#include "touch.h"
#include "config.h"

#if SPLIT_SCREEN
#include <Wire.h>

// GT911: meldet fertige Bildschirmkoordinaten.
static const int RANGE_X = SCREEN_W, RANGE_Y = SCREEN_H;
static uint8_t address = 0;

static bool present(uint8_t device) {
  Wire.beginTransmission(device);
  return Wire.endTransmission() == 0;
}

static void writeExpander(uint8_t reg, uint8_t value) {
  Wire.beginTransmission(0x18);
  Wire.write(reg);
  Wire.write(value);
  Wire.endTransmission();
}

static bool readTouch(uint16_t reg, uint8_t *data, size_t n) {
  Wire.beginTransmission(address);
  Wire.write(reg >> 8);
  Wire.write(reg & 0xFF);
  if (Wire.endTransmission() != 0 || Wire.requestFrom(address, (uint8_t)n) != n) return false;
  for (size_t i = 0; i < n; i++) data[i] = Wire.read();
  return true;
}

void touchBegin() {
  pinMode(38, OUTPUT);  // wie im Beispiel des Herstellers
  digitalWrite(38, LOW);
  Wire.begin(PIN_TOUCH_SDA, PIN_TOUCH_SCL, 400000);
  Wire.setTimeOut(20);
  if (present(0x18)) {  // ab V3.0 haengt der Touch-Reset an einem PCA9557
    writeExpander(2, 0);     // keine Umkehrung
    writeExpander(1, 0);     // Reset (IO0) und INT (IO1) auf LOW
    writeExpander(3, 0);     // alles Ausgaenge
    delay(20);
    writeExpander(1, 1);     // Reset loslassen; INT = LOW waehlt Adresse 0x5D
    delay(100);
    writeExpander(3, 2);     // INT wieder Eingang
  }
  for (int i = 0; i < 10 && !address; i++) {
    for (uint8_t device : {0x5D, 0x14})
      if (!address && present(device)) address = device;
    if (!address) delay(20);
  }
  Serial.printf("Touch: %s 0x%02X\n", address ? "GT911 an" : "nicht gefunden", address);
}

static bool readRaw(int &x, int &y) {
  static bool down = false;
  static int lastX = 0, lastY = 0;
  uint8_t status, point[4];
  if (!address) return false;
  if (!readTouch(0x814E, &status, 1)) return down = false;
  if (status & 0x80) {  // neue Messung, sonst gilt die letzte weiter
    down = (status & 0x0F) && readTouch(0x8150, point, sizeof point);
    if (down) {
      lastX = point[0] | point[1] << 8;
      lastY = point[2] | point[3] << 8;
    }
    Wire.beginTransmission(address);  // gelesen
    Wire.write(0x81);
    Wire.write(0x4E);
    Wire.write(0);
    Wire.endTransmission();
  }
  x = lastX;
  y = lastY;
  return down;
}

#else
#include <SPI.h>

static const SPISettings TOUCH_SPI(2000000, MSBFIRST, SPI_MODE0);
static const int RANGE_X = 3800, RANGE_Y = 3800;  // nutzbarer Messbereich ueber die volle Breite/Hoehe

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
#endif

Gesture touchPoll(int &column) {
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

  int dx = (lastX - startX) * SCREEN_W / RANGE_X;
  int dy = (lastY - startY) * SCREEN_H / RANGE_Y;
  if (TOUCH_FLIP_X != (ROTATION == 2)) dx = -dx;
  if (TOUCH_FLIP_Y != (ROTATION == 2)) dy = -dy;
  column = startX * SCREEN_W / RANGE_X;
  if (TOUCH_FLIP_X != (ROTATION == 2)) column = SCREEN_W - 1 - column;
  Serial.printf("Touch dx=%d dy=%d n=%d\n", dx, dy, n);

  if (abs(dx) >= SWIPE_MIN_PX && abs(dx) > abs(dy))
    return dx < 0 ? Gesture::SwipeLeft : Gesture::SwipeRight;
  if (abs(dy) >= SWIPE_MIN_PX && abs(dy) > abs(dx))
    return dy < 0 ? Gesture::SwipeUp : Gesture::SwipeDown;
  if (abs(dx) <= TAP_MAX_PX && abs(dy) <= TAP_MAX_PX) return Gesture::Tap;
  return Gesture::None;
}
