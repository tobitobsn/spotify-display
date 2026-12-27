// Spotify-Display fuer ESP32-2432S032R (3,2") und CrowPanel 7.0 (siehe config.h)
// Wischen links = weiter, rechts = zurueck, hoch/runter = Ansicht wechseln, Tippen = Play/Pause
// Geteilter Bildschirm (7"): links Spotify, rechts wechselt jedes Wischen die Ansicht.
// Nur der Kalender belegt dort den ganzen Bildschirm.
#include <U8g2lib.h>  // muss vor Arduino_GFX stehen (UTF-8-Schriften)
#include <Arduino_GFX_Library.h>
#include <JPEGDEC.h>
#include <algorithm>
#include <math.h>
#include <memory>
#include <vector>
#include "calendar.h"
#include "config.h"
#include "football.h"
#if SPLIT_SCREEN && __has_include("crests7.h")
#include "crests7.h"  // aus tools/make_crests.py, nicht im Repository
#define HAS_CRESTS
#elif !SPLIT_SCREEN && __has_include("crests.h")
#include "crests.h"
#define HAS_CRESTS
#endif
#if SPLIT_SCREEN
#include "opensans7.h"
#else
#include "opensans.h"
#endif
#include "ota.h"
#include "spotify.h"
#include "text.h"
#include "timetable.h"
#include "touch.h"
#include "weather.h"

static const int VIEW_W = SPLIT_SCREEN ? SCREEN_W / 2 : SCREEN_W;  // Lyrics, Wetter usw.
static const int VIEW_X = SCREEN_W - VIEW_W;    // 0, wenn der Bildschirm nicht geteilt ist
static const int COVER_W = SPLIT_SCREEN ? VIEW_X : SCREEN_W;
static const int COVER_SIZE = px(200);
static const int COVER_H = px(208);             // oberer Bereich: Cover
static const int INFO_H = SCREEN_H - COVER_H;   // unterer Bereich: Titel und Fortschritt
// Gezeichnet wird in Streifen ueber eine kleine Leinwand, das spart RAM.
static const int BAND_H = px(56);
static const int MARGIN = px(12);
static const int TEXT_W = VIEW_W - 2 * MARGIN;
// Die Ersatzschrift kann links nicht sauber abschneiden. Deshalb ist die
// Leinwand links um PAD breiter; dieser Rand wird nie angezeigt.
static const int PAD = px(32);
static const int CANVAS_W = PAD + (COVER_W > VIEW_W ? COVER_W : VIEW_W);
static const int LYRIC_ROW_H = px(28);

static const uint16_t BG = RGB565(18, 18, 18);
static const uint16_t FG = RGB565(255, 255, 255);
static const uint16_t GREY = RGB565(170, 170, 170);
static const uint16_t DIM = RGB565(95, 95, 95);
static const uint16_t TRACK = RGB565(70, 70, 70);
static const uint16_t GREEN = RGB565(30, 215, 96);
static const uint16_t ORANGE = RGB565(255, 165, 40);
static const uint16_t RED = RGB565(255, 80, 70);
static const uint16_t ROW = RGB565(36, 36, 36);          // Tabellenzeile
static const uint16_t ROW_NOW = RGB565(18, 74, 40);      // laufende Stunde

#if SPLIT_SCREEN
static Arduino_ESP32RGBPanel *panel = new Arduino_ESP32RGBPanel(
    PIN_LCD_DE, PIN_LCD_VSYNC, PIN_LCD_HSYNC, PIN_LCD_PCLK, PINS_LCD_R, PINS_LCD_G, PINS_LCD_B,
    0, 40, 48, 40,  // HSYNC: Polaritaet, vorn, Puls, hinten
    0, 1, 31, 13,   // VSYNC
    1, LCD_CLOCK, false, 0, 0,
    SCREEN_W * 10);  // Zwischenpuffer im internen RAM, sonst verrutscht das Bild bei WLAN-Last
static Arduino_GFX *lcd = new Arduino_RGB_Display(SCREEN_W, SCREEN_H, panel, ROTATION);
#else
static Arduino_DataBus *bus =
    new Arduino_HWSPI(PIN_LCD_DC, PIN_LCD_CS, PIN_SCLK, PIN_MOSI, PIN_MISO);
static Arduino_GFX *lcd =
    new Arduino_ST7789(bus, GFX_NOT_DEFINED, ROTATION, LCD_INVERT, SCREEN_W, SCREEN_H);
#endif
static Arduino_Canvas *canvas = new Arduino_Canvas(CANVAS_W, BAND_H, lcd);
static int areaW = VIEW_W;  // Breite des Bereichs, der gerade gezeichnet wird

static PlayerState state;
static uint32_t stateVersion = 0;
static String line1, line2;
static uint32_t marqueeStart = 0;
static uint32_t frameMs = 0;  // ein Zeitpunkt fuer alle Streifen eines Bildes

static String notice;  // kurze Meldung statt des Interpreten
static uint32_t noticeAt = 0, noticeMs = 0, serverNoticeAt = 0;

static CoverData *shownCover = nullptr;  // fuer die Rueckkehr aus den Lyrics

enum class View { Cover, Lyrics, Weather, Timetable, Calendar, Football };
static const int VIEW_COUNT = 6;
static const View HOME = SPLIT_SCREEN ? View::Lyrics : View::Cover;
static View view = View::Cover;
static bool viewDirty = true;
static std::shared_ptr<const Lyrics> lyrics;
static uint32_t lyricsVersion = 0;
struct LyricRow {
  int line;  // Index in lyrics->lines
  String text;
};
static std::vector<LyricRow> lyricRows;  // umbrochen auf Bildschirmbreite
static std::vector<int> lyricFirstRow;   // erste Bildschirmzeile je Liedzeile
static float lyricScroll = 0;            // Bildschirmzeile in der Mitte

static WeatherData weather;
static uint32_t weatherVersion = 0;
static std::shared_ptr<const Timetable> timetable;
static uint32_t timetableVersion = 0;
static std::shared_ptr<const Football> football;
static uint32_t footballVersion = 0;
static std::shared_ptr<const Calendar> calendar;
static uint32_t calendarVersion = 0;

// ---------- Text ----------

static void printText(const Font &font, const String &s, int x, int y, uint16_t color, uint16_t background = BG) {
  Bitmap565 target = {canvas->getFramebuffer(), CANVAS_W, BAND_H};
  drawText(target, font, s.c_str(), x, y, color, background);
}

// Open Sans enthaelt kein Japanisch, Chinesisch und Koreanisch: solche Zeilen
// kommen aus einer Pixelschrift. nullptr = Open Sans reicht.
static const uint8_t *fallbackFont(const String &s) {
  const char *p = s.c_str();
  while (uint32_t c = nextCodepoint(p)) {
    if (c >= 0xAC00 && c < 0xD7B0) return u8g2_font_unifont_t_korean2;
    if (c >= 0x3000 && c < 0xA000) return u8g2_font_unifont_t_japanese3;
  }
  return nullptr;
}

static int fallbackWidth(const String &s) {
  int16_t x, y;
  uint16_t w, h;
  canvas->getTextBounds(s.c_str(), 0, 40, &x, &y, &w, &h);
  return w;
}

// Zeichenweise, damit am linken Rand nichts verloren geht.
static void printFallback(const String &s, int x, int y) {
  const char *p = s.c_str();
  while (*p && x < CANVAS_W) {
    char ch[5] = {0};
    int n = 0;
    do ch[n++] = *p++;
    while ((*p & 0xC0) == 0x80 && n < 4);
    // Der Cursor kann nicht negativ starten: Vorschub dann unsichtbar messen.
    canvas->setCursor(max(x, 0), x >= 0 ? y : -100);
    canvas->print(ch);
    x = min(x, 0) + canvas->getCursorX();
  }
}

static int lineWidth(const String &s, const Font &font) {
  if (const uint8_t *fallback = fallbackFont(s)) {
    canvas->setFont(fallback);
    return fallbackWidth(s);
  }
  return textWidth(font, s.c_str());
}

static void printLine(const String &s, int x, int y, const Font &font, uint16_t color) {
  if (const uint8_t *fallback = fallbackFont(s)) {
    canvas->setFont(fallback);
    canvas->setTextColor(color);
    printFallback(s, x, y);
  } else {
    printText(font, s, x, y, color);
  }
}

static void drawCentered(const String &s, int y, const Font &font, uint16_t color) {
  printLine(s, PAD + (areaW - lineWidth(s, font)) / 2, y, font, color);
}

// Passt der Text nicht, laeuft er nach einer Pause einmal durch, dann wieder Pause.
static void drawLine(const String &s, int y, const Font &font, uint16_t color) {
  int w = lineWidth(s, font);
  if (w <= areaW - 2 * MARGIN) {
    printLine(s, PAD + (areaW - w) / 2, y, font, color);
    return;
  }
  const int gap = px(40), pauseMs = 2000, msPerPx = 30 / px(1);
  uint32_t cycle = pauseMs + (uint32_t)(w + gap) * msPerPx;
  uint32_t t = (frameMs - marqueeStart) % cycle;
  int offset = t < (uint32_t)pauseMs ? 0 : (t - pauseMs) / msPerPx;
  printLine(s, PAD + MARGIN - offset, y, font, color);
  printLine(s, PAD + MARGIN - offset + w + gap, y, font, color);
}

static String formatTime(uint32_t ms) {
  uint32_t s = ms / 1000;
  char b[16];
  if (s >= 3600) snprintf(b, sizeof b, "%lu:%02lu:%02lu", s / 3600, s / 60 % 60, s % 60);
  else snprintf(b, sizeof b, "%lu:%02lu", s / 60, s % 60);
  return b;
}

static void showNotice(const String &text, uint32_t ms) {
  notice = text;
  noticeAt = millis();
  noticeMs = ms;
}

// ---------- Zeichnen ----------

static uint32_t currentProgress() {
  uint32_t p = state.progressMs;
  if (state.playing) p += frameMs - state.fetchedAt;
  return min(p, state.durationMs);
}

// Zeichnet ab Spalte left den Bereich [top, top + height) streifenweise. paint() bekommt die
// Bildschirmzeile, die oben im Streifen liegt, und zeichnet relativ dazu.
static void paintBands(int left, int width, int top, int height, void (*paint)(int top)) {
  areaW = width;
  frameMs = millis();
  uint16_t *fb = canvas->getFramebuffer();
  for (int y = top; y < top + height; y += BAND_H) {
    int h = min(BAND_H, top + height - y);
    canvas->fillScreen(BG);
    paint(y);
    for (int row = 0; row < h; row++)
      lcd->draw16bitRGBBitmap(left, y + row, fb + row * CANVAS_W + PAD, width, 1);
  }
}

static void paintInfo(int top) {
  const int y = COVER_H - top, width = areaW - 2 * MARGIN;
  drawLine(line1, y + px(30), FONT_TITLE, FG);
  if (notice.length() && frameMs - noticeAt < noticeMs) drawCentered(notice, y + px(60), FONT_ARTIST, GREEN);
  else drawLine(line2, y + px(60), FONT_ARTIST, GREY);
  if (state.status != Status::Active) return;

  uint32_t progress = currentProgress();
  int filled = state.durationMs ? (uint64_t)width * progress / state.durationMs : 0;
  canvas->fillRoundRect(PAD + MARGIN, y + px(74), width, px(5), px(2), TRACK);
  if (filled > 4) canvas->fillRoundRect(PAD + MARGIN, y + px(74), filled, px(5), px(2), state.playing ? GREEN : GREY);

  printText(FONT_TIME, formatTime(progress), PAD + MARGIN, y + px(100), GREY);
  String total = formatTime(state.durationMs);
  printText(FONT_TIME, total, PAD + areaW - MARGIN - textWidth(FONT_TIME, total.c_str()), y + px(100), GREY);
  if (!state.playing) drawCentered("Pausiert", y + px(100), FONT_TIME, GREY);
}

static void drawPlaceholder() {
  lcd->fillRect(0, 0, COVER_W, COVER_H, BG);
  const uint16_t c = TRACK;
  const int x = (COVER_W - px(240)) / 2;
  lcd->fillRect(x + px(100), px(64), px(6), px(76), c);
  lcd->fillRect(x + px(146), px(54), px(6), px(76), c);
  for (int i = 0; i < px(14); i++) lcd->drawLine(x + px(100), px(64) + i, x + px(152) - 1, px(54) + i, c);
  lcd->fillCircle(x + px(92), px(140), px(14), c);
  lcd->fillCircle(x + px(138), px(130), px(14), c);
}

// Verkleinert das dekodierte Bild flaechengemittelt auf COVER_SIZE.
// Gewichte sind ganzzahlig: ein Zielpixel ist srcSize Einheiten breit,
// ein Quellpixel COVER_SIZE Einheiten.
struct CoverScaler {
  int srcSize;
  int nextRow = 0;         // naechste Quellzeile
  int outRow = 0;          // naechste Zielzeile
  uint16_t *strip;         // eine Blockzeile des JPEG
  uint32_t sum[COVER_SIZE][3];
  uint32_t line[COVER_SIZE][3];
  uint16_t out[COVER_SIZE];

  void addRow(const uint16_t *src);
};
static const int STRIP_ROWS = 16;

void CoverScaler::addRow(const uint16_t *src) {
  const int m = srcSize, n = COVER_SIZE;
  memset(line, 0, sizeof line);
  for (int x = 0, o = 0, room = m; x < m; x++) {
    uint32_t p = src[x], r = p >> 11 << 1, g = p >> 5 & 63, b = (p & 31) << 1;
    for (int left = n; left > 0 && o < n;) {
      int w = min(left, room);
      line[o][0] += r * w;
      line[o][1] += g * w;
      line[o][2] += b * w;
      left -= w;
      if ((room -= w) == 0) {
        room = m;
        o++;
      }
    }
  }
  // Diese Quellzeile deckt [row*n, (row+1)*n) ab, eine Zielzeile m Einheiten.
  int pos = nextRow++ * n, end = pos + n;
  while (pos < end && outRow < n) {
    int rowEnd = (outRow + 1) * m;
    int w = min(end, rowEnd) - pos;
    for (int o = 0; o < n; o++)
      for (int c = 0; c < 3; c++) sum[o][c] += line[o][c] * w;
    pos += w;
    if (pos < rowEnd) break;
    const uint32_t total = (uint32_t)m * m;
    for (int o = 0; o < n; o++)
      out[o] = sum[o][0] / total >> 1 << 11 | sum[o][1] / total << 5 | sum[o][2] / total >> 1;
    lcd->draw16bitRGBBitmap((COVER_W - n) / 2, (COVER_H - n) / 2 + outRow++, out, n, 1);
    memset(sum, 0, sizeof sum);
  }
}

static int onJpegBlock(JPEGDRAW *d) {
  CoverScaler &s = *(CoverScaler *)d->pUser;
  int w = min(d->iWidthUsed, s.srcSize - d->x);
  int h = min(d->iHeight, STRIP_ROWS);
  for (int y = 0; y < h && w > 0; y++)
    memcpy(s.strip + y * s.srcSize + d->x, d->pPixels + y * d->iWidth, w * 2);
  if (d->x + d->iWidth >= s.srcSize)  // Blockzeile vollstaendig
    for (int y = 0; y < h; y++) s.addRow(s.strip + y * s.srcSize);
  return 1;
}

static int32_t coverRead(JPEGFILE *f, uint8_t *buf, int32_t len) {
  len = min(len, f->iSize - f->iPos);
  if (len <= 0) return 0;
  ((CoverData *)f->fHandle)->read(f->iPos, buf, len);
  f->iPos += len;
  return len;
}

static int32_t coverSeek(JPEGFILE *f, int32_t pos) {
  f->iPos = constrain(pos, 0, f->iSize);
  return f->iPos;
}

static bool drawCover(CoverData *cover) {
  // Der Dekoder braucht rund 18 KB, deshalb nur waehrend des Zeichnens anlegen.
  std::unique_ptr<JPEGDEC> decoder(new (std::nothrow) JPEGDEC());
  if (!decoder) {
    Serial.println("Cover-Fehler: zu wenig RAM fuer den Dekoder");
    return false;
  }
  JPEGDEC &jpeg = *decoder;
  if (!jpeg.open(cover, cover->len, nullptr, coverRead, coverSeek, onJpegBlock)) {
    Serial.printf("Cover-Fehler: kein lesbares JPEG (%d)\n", jpeg.getLastError());
    return false;
  }
  static const int options[] = {0, JPEG_SCALE_HALF, JPEG_SCALE_QUARTER, JPEG_SCALE_EIGHTH};
  int size = min(jpeg.getWidth(), jpeg.getHeight());
  int shift = 0;
  while (shift < 3 && (size >> (shift + 1)) >= COVER_SIZE) shift++;

  bool ok = false;
  CoverScaler *s = new (std::nothrow) CoverScaler();
  if (s) {
    s->srcSize = jpeg.getWidth() >> shift;
    s->strip = (uint16_t *)calloc(s->srcSize * STRIP_ROWS, 2);
    if (s->strip && size >= COVER_SIZE) {
      lcd->fillRect(0, 0, COVER_W, COVER_H, BG);
      jpeg.setPixelType(RGB565_LITTLE_ENDIAN);
      jpeg.setUserPointer(s);
      ok = jpeg.decode(0, 0, options[shift]);
    }
    free(s->strip);
    delete s;
  }
  Serial.printf("Cover %dx%d: %s (%d)\n", jpeg.getWidth(), jpeg.getHeight(), ok ? "ok" : "Fehler",
                jpeg.getLastError());
  jpeg.close();
  return ok;
}

static void showCover() {
  if (!shownCover || !drawCover(shownCover)) drawPlaceholder();
}

// ---------- Lyrics ----------

static bool lyricsHaveText() {
  return lyrics && (lyrics->kind == Lyrics::Synced || lyrics->kind == Lyrics::Plain) &&
         !lyricRows.empty();
}

// Bricht jede Liedzeile an Wortgrenzen auf die Bildschirmbreite um.
static void layoutLyrics() {
  lyricRows.clear();
  lyricFirstRow.clear();
  if (!lyrics) return;
  bool synced = lyrics->kind == Lyrics::Synced;
  for (size_t i = 0; i < lyrics->lines.size(); i++) {
    lyricFirstRow.push_back(lyricRows.size());
    String text = lyrics->lines[i];
    if (!text.length() && synced) text = "\u2026";  // Instrumentalpassage
    if (fallbackFont(text)) {  // Japanisch usw. hat keine Leerzeichen zum Umbrechen
#if SPLIT_SCREEN  // doppelt grosse Pixelschrift: an der Bildschirmbreite umbrechen
      String row;
      const char *p = text.c_str();
      while (*p) {
        const char *start = p;
        nextCodepoint(p);
        String candidate = row + String(start, p - start);
        if (row.length() && lineWidth(candidate, FONT_LYRIC) > TEXT_W) {
          lyricRows.push_back({(int)i, row});
          candidate = String(start, p - start);
        }
        row = candidate;
      }
      lyricRows.push_back({(int)i, row});
#else
      lyricRows.push_back({(int)i, text});
#endif
      continue;
    }
    String row;
    const char *p = text.c_str();
    while (*p) {
      const char *space = strchr(p, ' ');
      String word = space ? String(p, space - p) : String(p);
      p = space ? space + 1 : p + strlen(p);
      String candidate = row.length() ? row + " " + word : word;
      if (row.length() && textWidth(FONT_LYRIC, candidate.c_str()) > TEXT_W) {
        lyricRows.push_back({(int)i, row});
        row = word;
      } else {
        row = candidate;
      }
    }
    lyricRows.push_back({(int)i, row});
  }
}

static int currentLyricLine() {
  if (!lyrics || lyrics->kind != Lyrics::Synced) return -1;
  uint32_t p = currentProgress() + 300;  // Zeile minimal vor dem Gesang zeigen
  int line = -1;
  for (size_t i = 0; i < lyrics->timesMs.size() && lyrics->timesMs[i] <= p; i++) line = i;
  return line;
}

// Welche Bildschirmzeile in die Mitte gehoert.
static float lyricTarget() {
  if (!lyricsHaveText()) return 0;
  if (lyrics->kind == Lyrics::Plain)  // ohne Zeitangaben: gleichmaessig mitlaufen
    return state.durationMs ? (float)(lyricRows.size() - 1) * currentProgress() / state.durationMs : 0;
  int line = currentLyricLine();
  if (line < 0) return -1.5f;  // vor der ersten Zeile
  int first = lyricFirstRow[line];
  int last = line + 1 < (int)lyricFirstRow.size() ? lyricFirstRow[line + 1] - 1 : lyricRows.size() - 1;
  return (first + last) / 2.0f;
}

static void paintLyrics(int top) {
  if (state.status != Status::Active || !lyricsHaveText()) {
    String a = line1, b = line2;
    if (SPLIT_SCREEN) {  // Titel und Status stehen schon links
      a = "Lyrics";
      b = "";
    }
    if (state.status == Status::Active) {
      Lyrics::Kind kind = lyrics ? lyrics->kind : Lyrics::Loading;
      b = kind == Lyrics::Loading        ? "Lade Lyrics \u2026"
          : kind == Lyrics::Instrumental ? "Instrumental"
          : kind == Lyrics::Failed       ? "Lyrics nicht erreichbar"
                                         : "Keine Lyrics gefunden";
    }
    drawLine(a, px(150) - top, FONT_LYRIC, FG);
    drawLine(b, px(180) - top, FONT_ARTIST, GREY);
    return;
  }
  int current = currentLyricLine();
  bool synced = lyrics->kind == Lyrics::Synced;
  int from = max(0, (int)floorf(lyricScroll) - 7);
  int to = min((int)lyricRows.size() - 1, (int)ceilf(lyricScroll) + 7);
  for (int r = from; r <= to; r++) {
    int y = SCREEN_H / 2 + px(7) + (int)lroundf((r - lyricScroll) * LYRIC_ROW_H) - top;
    if (y < -px(8) || y > BAND_H + px(24)) continue;  // liegt nicht in diesem Streifen
    bool isCurrent = synced && lyricRows[r].line == current;
    drawCentered(lyricRows[r].text, y, isCurrent ? FONT_LYRIC : FONT_ARTIST,
                 isCurrent ? FG : synced ? DIM : GREY);
  }
  if (SPLIT_SCREEN) return;
  // Fortschritt als duenne Linie am unteren Rand
  int filled = state.durationMs ? (uint64_t)SCREEN_W * currentProgress() / state.durationMs : 0;
  canvas->fillRect(PAD, SCREEN_H - 3 - top, filled, 3, state.playing ? GREEN : GREY);
}

// ---------- Wetter ----------

static void printRight(const Font &font, const String &s, int y, uint16_t color) {
  printText(font, s, PAD + areaW - MARGIN - textWidth(font, s.c_str()), y, color);
}

// Zahl mit Komma und echtem Minus; "\u2013" bei fehlendem Messwert
static String number(float v, int decimals, const char *unit, bool plus = false) {
  if (isnan(v)) return "\u2013";
  String s(fabsf(v), decimals);
  bool zero = s.toFloat() == 0;
  s.replace(".", ",");
  return (zero ? "" : v < 0 ? "\u2013" : plus ? "+" : "") + s + unit;
}

static bool isStale(uint32_t t) {
  time_t now = time(nullptr);  // vor der Zeitsynchronisierung nahe 1970
  return now > 1700000000 && now - (time_t)t > WEATHER_STALE_S;
}

// "17:10", an anderen Tagen "26.12. 17:10"
static String clockTime(uint32_t t) {
  time_t then = t, now = time(nullptr);
  struct tm a, b;
  localtime_r(&then, &a);
  localtime_r(&now, &b);
  bool today = now < 1700000000 || (a.tm_yday == b.tm_yday && a.tm_year == b.tm_year);
  char s[20];
  strftime(s, sizeof s, today ? "%H:%M" : "%d.%m. %H:%M", &a);
  return s;
}

static void paintStation(const StationData &s, int top) {
  printText(FONT_LYRIC, WEATHER_NAME, PAD + MARGIN, px(26) - top, FG);
  printRight(FONT_TIME, WEATHER_HEIGHT, px(26) - top, GREY);
  if (!s.time) {
    drawCentered(weather.loaded ? "Station nicht erreichbar" : "Lade Wetter \u2026", px(110) - top, FONT_ARTIST, GREY);
    return;
  }
  printText(FONT_TIME, "Stand " + clockTime(s.time), PAD + MARGIN, px(45) - top, isStale(s.time) ? ORANGE : GREY);

  printText(FONT_BIG, number(s.temp, 1, "\u00b0"), PAD + MARGIN - px(2), px(95) - top, FG);
  printRight(FONT_TIME, "max " + number(s.tempMax, 1, "\u00b0"), px(77) - top, GREY);
  printRight(FONT_TIME, "min " + number(s.tempMin, 1, "\u00b0"), px(97) - top, GREY);

  static const char *directions[] = {"N", "NO", "O", "SO", "S", "SW", "W", "NW"};
  String windLabel = "Wind";
  if (!isnan(s.windDir) && s.wind >= 1) windLabel += String(" ") + directions[(int)lroundf(s.windDir / 45) % 8];
  struct {
    String label, value, extra;
  } rows[] = {
      {"Schnee", number(s.snow, 0, " cm"), isnan(s.snowDiff) ? String() : number(s.snowDiff, 0, "", true) + " / 24h"},
      {windLabel, number(s.wind, 0, " km/h"), isnan(s.gust) ? String() : "B\u00f6 " + number(s.gust, 0, "")},
      {"Feuchte", number(s.humidity, 0, " %"), ""},
  };
  for (int i = 0; i < 3; i++) {
    int y = px(129 + i * 25) - top;
    printText(FONT_TIME, rows[i].label, PAD + MARGIN, y, GREY);
    printText(FONT_LYRIC, rows[i].value, PAD + px(78), y, FG);
    printRight(FONT_TIME, rows[i].extra, y, GREY);
  }
}

static void paintGauge(const GaugeInfo &info, const GaugeData &g, int y) {
  printText(FONT_LYRIC, info.river, PAD + MARGIN, y, FG);
  if (!g.time) {
    printRight(FONT_TIME, weather.loaded ? "nicht erreichbar" : "Lade \u2026", y, GREY);
    return;
  }
  bool alarm = g.level >= info.alarmLevel, warn = g.level >= info.warnLevel;
  uint16_t color = alarm ? RED : warn ? ORANGE : FG;
  printText(FONT_LYRIC, number(g.level, 0, " cm"), PAD + px(78), y, color);
  if (!isnan(g.diff)) printRight(FONT_TIME, number(g.diff, 0, "", true) + " / 3h", y, GREY);
  printText(FONT_TIME, String(info.place) + " " + clockTime(g.time), PAD + MARGIN, y + px(19),
            isStale(g.time) ? ORANGE : GREY);
  printRight(FONT_TIME, alarm ? String("Alarm 1") : warn ? String("Voralarm") : "Alarm " + String(info.alarmLevel),
             y + px(19), warn ? color : DIM);
}

static void paintWeather(int top) {
  paintStation(weather.station, top);
  canvas->drawFastHLine(PAD + MARGIN, px(195) - top, TEXT_W, TRACK);
  for (int i = 0; i < GAUGE_COUNT; i++) paintGauge(GAUGES[i], weather.gauges[i], px(222 + i * 51) - top);
  drawCentered("LWD O\u00d6, Hydro O\u00d6", px(314) - top, FONT_TIME, DIM);
}

// ---------- Stundenplan ----------

static String dayTitle(uint32_t date, uint32_t today) {
  static const char *days[] = {"So", "Mo", "Di", "Mi", "Do", "Fr", "Sa"};
  static const char *months[] = {"J\u00e4nner", "Februar", "M\u00e4rz", "April", "Mai", "Juni", "Juli",
                                 "August", "September", "Oktober", "November", "Dezember"};
  struct tm t = {};
  t.tm_year = date / 10000 - 1900;
  t.tm_mon = date / 100 % 100 - 1;
  t.tm_mday = date % 100;
  t.tm_hour = 12;
  t.tm_isdst = -1;
  mktime(&t);
  return String(date == today ? "Heute" : days[t.tm_wday]) + ", " + String(t.tm_mday) + ". " + months[t.tm_mon];
}

static void paintLesson(const Lesson &l, bool past, int x, int width, int y, uint16_t row) {
  uint16_t color = l.cancelled ? RED : past ? DIM : l.changed ? ORANGE : FG;
  uint16_t roomColor = past || l.cancelled ? DIM : l.roomChanged ? ORANGE : GREY;
  int w = textWidth(FONT_LYRIC, l.subject);
  printText(FONT_LYRIC, l.subject, x, y, color, row);
  if (l.cancelled) canvas->fillRect(x - px(2), y - px(8), w + px(4), px(2), RED);
  if (width > px(150)) {  // nur ein Kind: Platz fuer Raumspalte und Klartext
    printText(FONT_TIME, l.room, x + max(w + px(6), px(56)), y - px(1), roomColor, row);
    const char *label = l.cancelled ? "entf\u00e4llt" : l.changed ? "ge\u00e4ndert" : "";
    printText(FONT_TIME, label, PAD + VIEW_W - px(14) - textWidth(FONT_TIME, label), y - px(1), color, row);
  } else if (!l.cancelled && w + px(6) + textWidth(FONT_TIME, l.room) <= width) {
    printText(FONT_TIME, l.room, x + w + px(6), y - px(1), roomColor, row);
  }
}

static void paintTimetable(int top) {
  const Timetable &t = *timetable;
  time_t clock = time(nullptr);
  struct tm local;
  localtime_r(&clock, &local);
  uint32_t today = (local.tm_year + 1900) * 10000 + (local.tm_mon + 1) * 100 + local.tm_mday;
  int now = local.tm_hour * 100 + local.tm_min;
  uint32_t day = t.state == Timetable::Ok ? nextSchoolDay(t.kids, today, now) : 0;
  if (!day) {
    drawCentered("Stundenplan", px(150) - top, FONT_LYRIC, FG);
    drawCentered(t.state == Timetable::Loading         ? "Wird geladen \u2026"
                 : t.state == Timetable::LoginRejected ? "Login abgelehnt"
                 : t.state == Timetable::Failed        ? "Nicht erreichbar"
                                                       : "Kein Unterricht in Sicht",
                 px(180) - top, FONT_ARTIST, GREY);
    return;
  }
  const bool single = t.kids.size() == 1;
  const int left = PAD + px(66), top0 = px(74);  // Fachspalte, erste Tabellenzeile
  const int columnW = (VIEW_W - px(66) - px(6)) / t.kids.size();
  String date = dayTitle(day, today);
  printText(FONT_LYRIC, single ? t.names[0] : date, PAD + MARGIN, px(26) - top, FG);
  if (single) printText(FONT_TIME, date, PAD + MARGIN, px(46) - top, day == today ? GREEN : GREY);
  if (isStale(t.fetchedAt)) printRight(FONT_TIME, "Stand " + clockTime(t.fetchedAt), px(46) - top, ORANGE);
  printText(FONT_TIME, "Zeit", PAD + MARGIN + px(2), px(67) - top, DIM);
  if (single) {
    printText(FONT_TIME, "Fach", left, px(67) - top, DIM);
    printText(FONT_TIME, "Raum", left + px(56), px(67) - top, DIM);
  }

  // Eine Zeile je Beginnzeit, die bei einem der Kinder vorkommt
  std::vector<uint16_t> starts;
  for (auto &lessons : t.kids)
    for (const Lesson &l : lessons)
      if (l.date == day && std::find(starts.begin(), starts.end(), l.start) == starts.end()) starts.push_back(l.start);
  std::sort(starts.begin(), starts.end());
  int rowH = min(px(30), (SCREEN_H - px(4) - top0) / max(1, (int)starts.size()));

  for (size_t r = 0; r < starts.size(); r++) {
    int rowTop = top0 + r * rowH - top, y = rowTop + (rowH - px(3)) / 2 + px(7);
    bool running = false, past = day == today;
    uint16_t accent = 0;
    for (auto &lessons : t.kids)
      for (const Lesson &l : lessons) {
        if (l.date != day || l.start != starts[r]) continue;
        if (l.end > now) past = false;
        if (day == today && l.start <= now && l.end > now) running = true;
        if (single && l.cancelled) accent = RED;
        else if (single && (l.changed || l.roomChanged)) accent = ORANGE;
      }
    if (running && !accent) accent = GREEN;
    uint16_t row = running ? ROW_NOW : ROW;
    canvas->fillRoundRect(PAD + px(6), rowTop, VIEW_W - px(12), rowH - px(3), px(4), row);
    if (accent && !past) canvas->fillRect(PAD + px(6), rowTop + px(4), px(3), rowH - px(11), accent);
    char s[8];
    snprintf(s, sizeof s, "%d:%02d", starts[r] / 100, starts[r] % 100);
    printText(FONT_TIME, s, PAD + px(55) - textWidth(FONT_TIME, s), y - px(1), running ? FG : past ? DIM : GREY, row);

    for (size_t k = 0; k < t.kids.size(); k++)
      for (const Lesson &l : t.kids[k])
        if (l.date == day && l.start == starts[r]) {
          paintLesson(l, day == today && l.end <= now, left + k * columnW, columnW - px(4), y, row);
          break;  // bei Doppelbelegung nur die erste
        }
  }
  if (!single)
    for (size_t k = 0; k < t.kids.size(); k++) printText(FONT_TIME, t.names[k], left + k * columnW, px(67) - top, GREEN);
}

// ---------- Fussball ----------

// Kuerzt mit Auslassungspunkten auf die Breite.
static String fitText(const Font &font, String s, int width) {
  if (textWidth(font, s.c_str()) <= width) return s;
  while (s.length() && textWidth(font, (s + "\u2026").c_str()) > width) {
    int n = s.length() - 1;
    while (n > 0 && (s[n] & 0xC0) == 0x80) n--;  // ganze UTF-8-Zeichen entfernen
    s = s.substring(0, n);
  }
  s.trim();
  return s + "\u2026";
}

static String matchDay(uint32_t t, uint32_t now) {
  static const char *days[] = {"So", "Mo", "Di", "Mi", "Do", "Fr", "Sa"};
  time_t then = t, today = now, tomorrow = now + 86400;
  struct tm a, b, c;
  localtime_r(&then, &a);
  localtime_r(&today, &b);
  localtime_r(&tomorrow, &c);
  char s[24];
  if (a.tm_yday == b.tm_yday && a.tm_year == b.tm_year) snprintf(s, sizeof s, "Heute");
  else if (a.tm_yday == c.tm_yday && a.tm_year == c.tm_year) snprintf(s, sizeof s, "Morgen");
  else snprintf(s, sizeof s, "%s %d.%d.", days[a.tm_wday], a.tm_mday, a.tm_mon + 1);
  return s;
}

static String score(const Match &m) {
  return m.own < 0 || m.other < 0 ? String("\u2013:\u2013") : String(m.own) + ":" + String(m.other);
}

// "gegen <Wappen> Gegner", gekuerzt auf width
static void paintVersus(const Match &m, int x, int y, int width, uint16_t color, uint16_t row) {
  const char *word = m.home ? "gegen " : "bei ";
  printText(FONT_TIME, word, x, y, color, row);
  int used = textWidth(FONT_TIME, word);
#ifdef HAS_CRESTS
  for (const SmallCrest &c : SMALL_CRESTS) {
    if (!m.crest || c.id != m.crest) continue;
    uint16_t *fb = canvas->getFramebuffer();
    for (int i = 0; i < SMALL_CREST_SIZE * SMALL_CREST_SIZE; i++) {
      int py = y - px(14) + i / SMALL_CREST_SIZE, a = i & 1 ? c.alpha[i / 2] & 15 : c.alpha[i / 2] >> 4;
      if (a && py >= 0 && py < BAND_H)
        fb[py * CANVAS_W + x + used + i % SMALL_CREST_SIZE] = mixColor(c.pixels[i], row, a);
    }
    used += SMALL_CREST_SIZE + px(5);
    break;
  }
#endif
  printText(FONT_TIME, fitText(FONT_TIME, m.opponent.c_str(), width - used), x + used, y, color, row);
}

// "6. " mit Pfeil und Anzahl der Plaetze, rechtsbuendig
static void paintStanding(const Standing &s, int right, int y, uint16_t row) {
  if (!s.rank) return;
  uint16_t color = s.trend > 0 ? GREEN : s.trend < 0 ? RED : GREY;
  String places = s.trend ? String(abs(s.trend)) : String("");
  int x = right - textWidth(FONT_TIME, places.c_str());
  printText(FONT_TIME, places, x, y, color, row);
  x -= px(14);
  if (s.trend > 0) canvas->fillTriangle(x, y - px(1), x + px(10), y - px(1), x + px(5), y - px(10), color);
  else if (s.trend < 0) canvas->fillTriangle(x, y - px(10), x + px(10), y - px(10), x + px(5), y - px(1), color);
  else canvas->fillRect(x + px(3), y - px(6), px(10), px(2), color);
  String rank = String(s.rank) + ".";
  printText(FONT_LYRIC, rank, x - px(5) - textWidth(FONT_LYRIC, rank.c_str()), y, FG, row);
}

// Gibt die Breite zurueck, um die der Name nach rechts rueckt.
static int paintCrest(int index, bool running, int x, int y) {
#ifdef HAS_CRESTS
  const uint16_t *pixels = CRESTS[index][running];
  uint16_t *fb = canvas->getFramebuffer();
  for (int row = max(0, -y); row < CREST_SIZE && y + row < BAND_H; row++)
    memcpy(fb + (y + row) * CANVAS_W + x, pixels + row * CREST_SIZE, CREST_SIZE * 2);
  return CREST_SIZE + px(6);
#else
  return 0;
#endif
}

static void paintClub(int index, const Football::Club &club, int y) {
  const int x = PAD + MARGIN, right = PAD + VIEW_W - MARGIN;
  const uint32_t now = time(nullptr);
  const Match &next = club.matches.next, &last = club.matches.last;
  const bool running = isRunning(next, now);
  canvas->fillRoundRect(PAD + px(6), y, VIEW_W - px(12), px(101), px(5), running ? ROW_NOW : ROW);
  const uint16_t row = running ? ROW_NOW : ROW;
  int shift = paintCrest(index, running, x, y + px(3));
  printText(FONT_LYRIC, CLUB_NAMES[index], x + shift, y + px(24), FG, row);
  if (!club.fetchedAt) {
    printText(FONT_TIME, club.tried ? "Nicht erreichbar" : "Lade \u2026", x, y + px(50), GREY, row);
    return;
  }
  auto rightText = [&](const Font &font, const String &s, int ty, uint16_t color) {
    printText(font, s, right - textWidth(font, s.c_str()), ty, color, row);
  };

  if (running) {
    rightText(FONT_TITLE, score(next), y + px(26), FG);
    printText(FONT_TIME, "LIVE", x, y + px(47), GREEN, row);
    paintStanding(club.standing, x + px(100), y + px(47), row);
    rightText(FONT_TIME, "Stand " + clockTime(club.fetchedAt), y + px(47), GREY);
  } else if (next.time) {
    paintStanding(club.standing, right, y + px(24), row);
    struct tm t;
    time_t start = next.time;
    localtime_r(&start, &t);
    char s[8];
    strftime(s, sizeof s, "%H:%M", &t);
    String day = matchDay(next.time, now), when = day + " " + s;
    printText(FONT_TIME, when, x, y + px(47), day == "Heute" ? GREEN : FG, row);
    int room = right - x - textWidth(FONT_TIME, when.c_str()) - px(8);
    rightText(FONT_TIME, fitText(FONT_TIME, next.competition.c_str(), room), y + px(47), GREY);
  } else {
    paintStanding(club.standing, right, y + px(24), row);
    printText(FONT_TIME, "Kein Termin bekannt", x, y + px(47), GREY, row);
  }
  if (next.time) paintVersus(next, x, y + px(67), right - x, FG, row);

  if (last.time) {  // letztes Ergebnis aus Sicht des Vereins
    uint16_t color = last.own > last.other ? GREEN : last.own < last.other ? RED : GREY;
    String result = score(last);
    int w = textWidth(FONT_TIME, result.c_str()) + px(6);
    canvas->drawFastHLine(x, y + px(74), right - x, TRACK);
    printText(FONT_TIME, result, x, y + px(92), color, row);
    String day = matchDay(last.time, now);
    int dayW = textWidth(FONT_TIME, day.c_str());
    rightText(FONT_TIME, day, y + px(92), GREY);
    paintVersus(last, x + w, y + px(92), right - x - w - dayW - px(8), GREY, row);
  }
}

static void paintFootball(int top) {
  for (int i = 0; i < CLUB_COUNT; i++) paintClub(i, football->clubs[i], px(5 + i * 105) - top);
}

// ---------- Kalender ----------

static uint32_t dateOf(uint32_t t) {
  time_t then = t;
  struct tm a;
  localtime_r(&then, &a);
  return (a.tm_year + 1900) * 10000 + (a.tm_mon + 1) * 100 + a.tm_mday;
}

// Bricht auf hoechstens zwei Zeilen um, der Rest wird gekuerzt.
static void splitTitle(const Font &font, const String &title, int width, String &first, String &second) {
  first = title;
  second = "";
  if (textWidth(font, title.c_str()) <= width) return;
  int cut = -1;
  for (int i = 0; i < (int)title.length(); i++) {
    if (title[i] != ' ') continue;
    if (textWidth(font, title.substring(0, i).c_str()) > width) break;
    cut = i;
  }
  if (cut <= 0) {
    first = fitText(font, title, width);
    return;
  }
  first = title.substring(0, cut);
  second = fitText(font, title.substring(cut + 1), width);
}

// Mitternacht heute, morgen (1) oder uebermorgen (2)
static uint32_t midnight(int days) {
  time_t now = time(nullptr);
  struct tm t;
  localtime_r(&now, &t);
  t.tm_mday += days;
  t.tm_hour = t.tm_min = t.tm_sec = 0;
  t.tm_isdst = -1;
  return mktime(&t);
}

struct CalendarRow {
  const CalendarEvent *event;
  String when, first, second;
  int height;
};

// Eine Spalte: offset 0 = heute, 1 = morgen
static void paintDay(int offset, int top) {
  static const uint16_t colors[] = {GREEN, RGB565(80, 160, 255), ORANGE, RGB565(200, 120, 255), RED};
  const Calendar &c = *calendar;
  const uint32_t now = time(nullptr), from = midnight(offset), to = midnight(offset + 1), today = dateOf(now);
  String date = dayTitle(dateOf(from), 0);
  printText(FONT_TITLE, offset ? "Morgen" : "Heute", PAD + MARGIN, px(28) - top, offset ? FG : GREEN);
  printRight(FONT_TIME, date, px(28) - top, GREY);
  if (!offset && c.fetchedAt && isStale(c.fetchedAt))
    printText(FONT_TIME, "Stand " + clockTime(c.fetchedAt), PAD + MARGIN, SCREEN_H - px(5) - top, ORANGE);

  const int start = px(42), bottom = SCREEN_H - px(20);  // darunter: "+3 weitere"
  std::vector<CalendarRow> rows;
  bool large = true;
  for (int attempt = 0; attempt < 2; attempt++) {  // passt es gross nicht, dann klein
    large = attempt == 0;
    rows.clear();
    int total = 0;
    for (const CalendarEvent &e : c.events) {
      if (e.start >= to || (e.end > e.start ? e.end <= from : e.start < from)) continue;
      if (e.end > e.start ? e.end <= now : e.start + 900 < now) continue;  // vorbei
      CalendarRow r;
      r.event = &e;
      time_t at = e.start >= from ? e.start : e.end;  // seit gestern: Ende zeigen
      if (!e.allDay && (e.start >= from || e.end < to)) {
        struct tm t;
        localtime_r(&at, &t);
        char s[16];
        snprintf(s, sizeof s, "%s%d:%02d", e.start >= from ? "" : "\u2013", t.tm_hour, t.tm_min);
        r.when = s;
      }
      int width = areaW - (r.when.length() ? px(66) : px(18)) - px(14);
      splitTitle(large ? FONT_ARTIST : FONT_TIME, e.title.length() ? String(e.title.c_str()) : String("(ohne Titel)"),
                 width, r.first, r.second);
      r.height = large ? (r.second.length() ? px(56) : px(34)) : (r.second.length() ? px(42) : px(26));
      total += r.height;
      rows.push_back(r);
    }
    if (start + total <= bottom) break;
  }

  const Font &font = large ? FONT_ARTIST : FONT_TIME;
  const int base = large ? px(22) : px(16), line = large ? px(22) : px(16);
  int y = start;
  size_t shown = 0;
  for (; shown < rows.size() && y + rows[shown].height <= bottom; shown++) {
    const CalendarRow &r = rows[shown];
    bool running = !r.event->allDay && r.event->start <= now;
    uint16_t row = running ? ROW_NOW : ROW;
    canvas->fillRoundRect(PAD + px(6), y - top, areaW - px(12), r.height - px(3), px(4), row);
    canvas->fillRect(PAD + px(6), y + px(4) - top, px(3), r.height - px(11), colors[r.event->calendar % 5]);
    printText(FONT_TIME, r.when, PAD + px(60) - textWidth(FONT_TIME, r.when.c_str()), y + base - top, running ? FG : GREY, row);
    int left = PAD + (r.when.length() ? px(66) : px(18));
    printText(font, r.first, left, y + base - top, FG, row);
    if (r.second.length()) printText(font, r.second, left, y + base + line - top, FG, row);
    y += r.height;
  }
  if (shown < rows.size())
    printRight(FONT_TIME, "+" + String((int)(rows.size() - shown)) + " weitere", SCREEN_H - px(5) - top, GREY);
  if (rows.empty())
    drawCentered(c.state == Calendar::Loading  ? "Wird geladen \u2026"
                 : c.state == Calendar::Failed ? "Nicht erreichbar"
                 : today == dateOf(from)       ? "Keine Termine mehr"
                                               : "Keine Termine",
                 px(160) - top, FONT_ARTIST, GREY);
}

static void paintToday(int top) { paintDay(0, top); }
static void paintTomorrow(int top) { paintDay(1, top); }

// ---------- Ansichten ----------

// Das kleine Display zeigt den Stundenplan, das geteilte den Kalender (dort steht das
// Cover immer links). Beides nur, wenn es eingerichtet ist.
static bool viewAvailable(View v) {
  if (v == View::Cover) return !SPLIT_SCREEN;
  if (v == View::Timetable) return !SPLIT_SCREEN && timetableConfigured();
  if (v == View::Calendar) return SPLIT_SCREEN && calendarConfigured();
  if (v == View::Football) return SHOW_FOOTBALL;
  return true;
}

static View stepView(int step) {
  int next = (int)view;
  do next = (next + step + VIEW_COUNT) % VIEW_COUNT;
  while (!viewAvailable((View)next));
  return (View)next;
}

static void setView(View next) {
  if (next == view) return;
  if (view == View::Lyrics) spotifySend(Command::HideLyrics);
  if (view == View::Weather) spotifySend(Command::HideWeather);
  if (view == View::Timetable) spotifySend(Command::HideTimetable);
  if (view == View::Football) spotifySend(Command::HideFootball);
  if (view == View::Calendar) spotifySend(Command::HideCalendar);
  const bool wasFull = view == View::Calendar;
  view = next;
  viewDirty = true;
  if (wasFull) {  // die Spotify-Haelfte wieder aufbauen
    showCover();
    paintBands(0, COVER_W, COVER_H, INFO_H, paintInfo);
  }
  if (view == View::Lyrics) {
    spotifySend(Command::ShowLyrics);
    frameMs = millis();
    lyricScroll = lyricTarget();
  } else if (view == View::Weather) {
    spotifySend(Command::ShowWeather);
  } else if (view == View::Timetable) {
    spotifySend(Command::ShowTimetable);
  } else if (view == View::Football) {
    spotifySend(Command::ShowFootball);
  } else if (view == View::Calendar) {
    spotifySend(Command::ShowCalendar);
  } else {
    showCover();
    paintBands(0, COVER_W, COVER_H, INFO_H, paintInfo);
  }
}

// ---------- Eingabe ----------

static void handleTouch() {
  int x = 0;
  Gesture gesture = touchPoll(x);
  if (SPLIT_SCREEN && (x >= VIEW_X || view == View::Calendar)) {  // Ansichten durchblaettern
    if (gesture == Gesture::SwipeLeft) gesture = Gesture::SwipeUp;
    if (gesture == Gesture::SwipeRight) gesture = Gesture::SwipeDown;
  }
  switch (gesture) {
    case Gesture::Tap: spotifySend(Command::TogglePlay); break;
    case Gesture::SwipeLeft:
      showNotice("Weiter", 1200);
      spotifySend(Command::Next);
      break;
    case Gesture::SwipeRight:
      showNotice("Zur\u00fcck", 1200);
      spotifySend(Command::Previous);
      break;
    case Gesture::SwipeUp: setView(stepView(1)); break;
    case Gesture::SwipeDown: setView(stepView(-1)); break;
    case Gesture::None: break;
  }
}

// Zeilenprotokoll fuer setup.py: "PING", "CFG {json}", "UNTIS {json}", "CAL {json}", "OTA passwort"
static void handleSerial() {
  static String line;
  while (Serial.available()) {
    char c = Serial.read();
    if (c != '\n') {
      if (line.length() < 4096) line += c;
      continue;
    }
    line.trim();
    if (line == "LYRICS") {
      setView(view == View::Lyrics ? HOME : View::Lyrics);  // zum Testen ohne Touch
    } else if (line == "WEATHER") {
      setView(view == View::Weather ? HOME : View::Weather);
    } else if (line == "TIMETABLE" && viewAvailable(View::Timetable)) {
      setView(view == View::Timetable ? HOME : View::Timetable);
    } else if (line == "CALENDAR" && viewAvailable(View::Calendar)) {
      setView(view == View::Calendar ? HOME : View::Calendar);
    } else if (line == "FOOTBALL" && viewAvailable(View::Football)) {
      setView(view == View::Football ? HOME : View::Football);
    } else if (line == "PING") {
      Serial.println(SPLIT_SCREEN ? "PONG spotify-display 7 Zoll" : "PONG spotify-display 3.2 Zoll");
    } else if (line.startsWith("CFG ") || line.startsWith("CAL ") || line.startsWith("UNTIS ") || line.startsWith("OTA ")) {
      bool ok = line.startsWith("OTA ")   ? otaSavePassword(line.substring(4))
                : line.startsWith("CFG ") ? spotifySaveConfig(line.substring(4))
                : line.startsWith("CAL ") ? calendarSaveConfig(line.substring(4))
                                          : timetableSaveConfig(line.substring(6));
      Serial.println(ok ? "CFG OK" : "CFG FEHLER");
      if (ok) {
        delay(300);
        ESP.restart();
      }
    }
    line = "";
  }
}

// ---------- Update ueber WLAN ----------

static int otaPercent = 0;

static void paintOta(int top) {
  drawCentered("Update", px(140) - top, FONT_TITLE, FG);
  canvas->fillRoundRect(PAD + MARGIN, px(165) - top, TEXT_W, px(5), px(2), TRACK);
  int filled = TEXT_W * otaPercent / 100;
  if (filled > 4) canvas->fillRoundRect(PAD + MARGIN, px(165) - top, filled, px(5), px(2), GREEN);
  drawCentered(String(otaPercent) + " %", px(195) - top, FONT_ARTIST, GREY);
}

static void showOta(int percent) {
  if (percent < 0) {  // abgebrochen: zurueck zur vorigen Ansicht
    if (view == View::Cover || (SPLIT_SCREEN && view != View::Calendar)) showCover();
    viewDirty = true;
    showNotice("Update fehlgeschlagen", 4000);
    return;
  }
  otaPercent = percent;
  if (percent == 0) paintBands(VIEW_X, VIEW_W, 0, SCREEN_H, paintOta);
  else if (percent % 2 == 0) paintBands(VIEW_X, VIEW_W, 2 * BAND_H, 2 * BAND_H, paintOta);
}

// ---------- Ablauf ----------

static void applyState() {
  String a, b;
  switch (state.status) {
    case Status::NeedSetup: a = "Einrichtung"; b = "setup.py starten"; break;
    case Status::WifiConnecting: a = "WLAN"; b = "verbinde ..."; break;
    case Status::Connecting: a = "Spotify"; b = "verbinde ..."; break;
    case Status::AuthFailed: a = "Login abgelaufen"; b = "setup.py starten"; break;
    case Status::Error: a = "Keine Verbindung"; b = state.error; break;
    case Status::Idle: a = "Spotify"; b = "Gerade l\u00e4uft nichts"; break;
    case Status::Active: a = state.title; b = state.artist; break;
  }
  if (a != line1 || b != line2) {
    line1 = a;
    line2 = b;
    marqueeStart = millis();
  }
  if (state.noticeAt != serverNoticeAt) {
    serverNoticeAt = state.noticeAt;
    showNotice(state.notice, 2500);
  }
}

static void render() {
  static uint32_t lastFrame = 0, lastInfo = 0;
  uint32_t now = millis();
  if ((view == View::Cover || (SPLIT_SCREEN && view != View::Calendar)) && now - lastInfo >= 50) {
    lastInfo = now;
    paintBands(0, COVER_W, COVER_H, INFO_H, paintInfo);
  }
  if (view == View::Cover) return;
  if (view == View::Calendar) {
    if (viewDirty || now - lastFrame >= 10000) {
      lastFrame = now;
      viewDirty = false;
      paintBands(0, SCREEN_W / 2, 0, SCREEN_H, paintToday);
      paintBands(SCREEN_W / 2, SCREEN_W / 2, 0, SCREEN_H, paintTomorrow);
    }
    return;
  }
  if (view != View::Lyrics) {
    if (viewDirty || now - lastFrame >= 10000) {
      lastFrame = now;
      viewDirty = false;
      paintBands(VIEW_X, VIEW_W, 0, SCREEN_H, view == View::Weather     ? paintWeather
                                              : view == View::Timetable ? paintTimetable
                                                                        : paintFootball);
    }
    return;
  }
  frameMs = now;
  float target = lyricTarget();
  float distance = target - lyricScroll;
  bool moving = fabsf(distance) > 0.02f;
  if (fabsf(distance) > 8) lyricScroll = target;  // Sprung im Song: nicht durchscrollen
  else if (moving) lyricScroll += distance * 0.3f;
  if (moving || viewDirty || now - lastFrame >= 1000) {
    lastFrame = now;
    viewDirty = false;
    paintBands(VIEW_X, VIEW_W, 0, SCREEN_H, paintLyrics);
  }
}

void setup() {
  Serial.setRxBufferSize(4096);
  Serial.begin(115200);

#if SPLIT_SCREEN
  if (!loadFonts()) Serial.println("Schrift konnte nicht entpackt werden");
#else
  for (int pin : {PIN_LED_R, PIN_LED_G, PIN_LED_B, PIN_SD_CS}) {
    pinMode(pin, OUTPUT);
    digitalWrite(pin, HIGH);
  }
#endif
  touchBegin();  // CS inaktiv, bevor das Display den Bus benutzt
  ledcAttach(PIN_LCD_BL, 5000, 8);
  ledcWrite(PIN_LCD_BL, 0);

  if (!lcd->begin(40000000)) Serial.println("Display startet nicht");
#if !SPLIT_SCREEN
  if (LCD_BGR) {  // die Bibliothek setzt immer RGB, deshalb MADCTL neu schreiben
    bus->beginWrite();
    bus->writeC8D8(ST7789_MADCTL, (ROTATION == 2 ? ST7789_MADCTL_MX | ST7789_MADCTL_MY : 0) | 0x08);
    bus->endWrite();
  }
#endif
  if (!canvas->begin(GFX_SKIP_OUTPUT_BEGIN)) Serial.println("Zu wenig RAM fuer die Leinwand");
  canvas->setUTF8Print(true);
  canvas->setTextWrap(false);
  canvas->setTextSize(SPLIT_SCREEN ? 2 : 1);  // Ersatzschrift

  spotifyBegin();
  drawPlaceholder();
  paintBands(0, COVER_W, COVER_H, INFO_H, paintInfo);
  setView(HOME);
  ledcWrite(PIN_LCD_BL, BRIGHTNESS);  // erst einschalten, wenn ein Bild da ist
}

void loop() {
  handleSerial();
  handleTouch();
  otaPoll(showOta);

  if (spotifyGetState(state, stateVersion)) {
    applyState();
    viewDirty = true;
  }
  if (spotifyGetLyrics(lyrics, lyricsVersion)) {
    layoutLyrics();
    frameMs = millis();
    lyricScroll = lyricTarget();
    viewDirty = true;
  }
  if (weatherGet(weather, weatherVersion) && view == View::Weather) viewDirty = true;
  if (timetableGet(timetable, timetableVersion) && view == View::Timetable) viewDirty = true;
  if (footballGet(football, footballVersion) && view == View::Football) viewDirty = true;
  if (calendarGet(calendar, calendarVersion) && view == View::Calendar) viewDirty = true;
  if (spotifyCoverReleaseRequested()) {
    delete shownCover;
    shownCover = nullptr;
    spotifyCoverReleased();
  }
  CoverData *cover;
  if (spotifyTakeCover(cover)) {
    delete shownCover;
    shownCover = cover;
    if (view == View::Cover || (SPLIT_SCREEN && view != View::Calendar)) showCover();
  }

  render();
  delay(5);
}
