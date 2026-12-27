#include "text.h"
#include "weather_parse.h"  // gunzip
#include <stdlib.h>
#include <string.h>

uint8_t *unpackFonts(const uint8_t *gz, size_t len, size_t size) {
  uint8_t *data = (uint8_t *)malloc(size);
  if (!data) return nullptr;
  size_t used = 0;
  bool ok = gunzip(gz, len, [&](const uint8_t *p, size_t n) {
    if (used + n <= size) memcpy(data + used, p, n);
    used += n;
  });
  if (ok && used == size) return data;
  free(data);
  return nullptr;
}

uint32_t nextCodepoint(const char *&p) {
  uint8_t first = *p;
  if (!first) return 0;
  p++;
  uint32_t c = first;
  if (first >= 0xF0) c &= 0x07;
  else if (first >= 0xE0) c &= 0x0F;
  else if (first >= 0xC0) c &= 0x1F;
  if (first >= 0xC0)
    while ((*p & 0xC0) == 0x80) c = c << 6 | (*p++ & 0x3F);
  return c;
}

static const Glyph *findGlyph(const Font &font, uint32_t code) {
  size_t lo = 0, hi = font.count;
  while (lo < hi) {
    size_t mid = (lo + hi) / 2;
    if (font.glyphs[mid].code < code) lo = mid + 1;
    else hi = mid;
  }
  return lo < font.count && font.glyphs[lo].code == code ? &font.glyphs[lo] : nullptr;
}

int textWidth(const Font &font, const char *text) {
  int width = 0;
  while (uint32_t c = nextCodepoint(text))
    if (const Glyph *g = findGlyph(font, c)) width += g->advance;
  return (width + 15) / 16;
}

uint16_t mixColor(uint16_t fg, uint16_t bg, int a) {
  int r = ((fg >> 11) * a + (bg >> 11) * (15 - a) + 7) / 15;
  int g = ((fg >> 5 & 63) * a + (bg >> 5 & 63) * (15 - a) + 7) / 15;
  int b = ((fg & 31) * a + (bg & 31) * (15 - a) + 7) / 15;
  return r << 11 | g << 5 | b;
}

void drawText(const Bitmap565 &target, const Font &font, const char *text, int x, int y,
              uint16_t color, uint16_t background) {
  uint16_t shades[16];
  for (int a = 0; a < 16; a++) shades[a] = mixColor(color, background, a);

  int pen = x * 16;
  while (uint32_t c = nextCodepoint(text)) {
    const Glyph *g = findGlyph(font, c);
    if (!g) continue;
    int left = ((pen + 8) >> 4) + g->x, top = y + g->y;
    pen += g->advance;
    if (left >= target.width) break;
    if (left + g->w <= 0 || top >= target.height || top + g->h <= 0) continue;
    const uint8_t *data = font.data + g->offset;
    int i = 0, a = 0, repeat = 0;
    auto next = [&] {
      int v = i & 1 ? data[i / 2] & 15 : data[i / 2] >> 4;
      i++;
      return v;
    };
    for (int row = 0; row < g->h; row++) {
      int py = top + row;
      for (int col = 0; col < g->w; col++) {
        if (repeat) {
          repeat--;
        } else {
          a = next();
          if (a == 0 || a == 15) repeat = next();
        }
        int px = left + col;
        if (a && px >= 0 && px < target.width && py >= 0 && py < target.height)
          target.pixels[py * target.width + px] = shades[a];
      }
    }
  }
}
