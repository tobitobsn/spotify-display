#pragma once
#include <stddef.h>
#include <stdint.h>

// Geglaettete Schrift: 4 Bit Deckkraft pro Pixel, Zeichen nach Code sortiert.
// Nach 0 und 15 stehen in weiteren 4 Bit die Wiederholungen (siehe make_fonts.py).
struct Glyph {
  uint32_t offset;
  uint16_t code;
  uint16_t advance;  // 1/16 Pixel
  uint8_t w, h;
  int8_t x, y;       // linke obere Ecke relativ zur Grundlinie
};

struct Font {
  const uint8_t *data;
  const Glyph *glyphs;
  size_t count;
};

struct Bitmap565 {
  uint16_t *pixels;
  int width, height;
};

// Entpackt gzip in den Heap (mit PSRAM dort); nullptr bei Fehlern.
uint8_t *unpackFonts(const uint8_t *gz, size_t len, size_t size);

// Liest ein UTF-8-Zeichen und rueckt p weiter; 0 am Ende.
uint32_t nextCodepoint(const char *&p);
// Mischt zwei Farben, a = 0..15 (Deckkraft von fg).
uint16_t mixColor(uint16_t fg, uint16_t bg, int a);
int textWidth(const Font &font, const char *text);
// y ist die Grundlinie. Zeichnet sauber abgeschnitten an allen Raendern.
void drawText(const Bitmap565 &target, const Font &font, const char *text, int x, int y,
              uint16_t color, uint16_t background);
