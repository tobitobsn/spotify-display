#pragma once
#include <stddef.h>
#include <stdint.h>

// Geglaettete Schrift: 4 Bit Deckkraft pro Pixel, Zeichen nach Code sortiert.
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

// Liest ein UTF-8-Zeichen und rueckt p weiter; 0 am Ende.
uint32_t nextCodepoint(const char *&p);
int textWidth(const Font &font, const char *text);
// y ist die Grundlinie. Zeichnet sauber abgeschnitten an allen Raendern.
void drawText(const Bitmap565 &target, const Font &font, const char *text, int x, int y,
              uint16_t color, uint16_t background);
