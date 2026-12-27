// Spotify-Display fuer ESP32-2432S032R (3,2" mit Touch)
// Wischen links = weiter, rechts = zurueck, hoch/runter = Ansicht wechseln, Tippen = Play/Pause
#include <U8g2lib.h>  // muss vor Arduino_GFX stehen (UTF-8-Schriften)
#include <Arduino_GFX_Library.h>
#include <JPEGDEC.h>
#include <math.h>
#include <memory>
#include <vector>
#include "config.h"
#include "opensans.h"
#include "spotify.h"
#include "text.h"
#include "touch.h"
#include "weather.h"

static const int COVER_SIZE = 200;
static const int COVER_H = 208;                 // oberer Bereich: Cover
static const int INFO_H = SCREEN_H - COVER_H;   // unterer Bereich: Titel und Fortschritt
// Gezeichnet wird in Streifen ueber eine kleine Leinwand, das spart RAM.
static const int BAND_H = 56;
static const int MARGIN = 12;
static const int TEXT_W = SCREEN_W - 2 * MARGIN;
// Die Ersatzschrift kann links nicht sauber abschneiden. Deshalb ist die
// Leinwand links um PAD breiter; dieser Rand wird nie angezeigt.
static const int PAD = 32;
static const int LYRIC_ROW_H = 28;

static const uint16_t BG = RGB565(18, 18, 18);
static const uint16_t FG = RGB565(255, 255, 255);
static const uint16_t GREY = RGB565(170, 170, 170);
static const uint16_t DIM = RGB565(95, 95, 95);
static const uint16_t TRACK = RGB565(70, 70, 70);
static const uint16_t GREEN = RGB565(30, 215, 96);
static const uint16_t ORANGE = RGB565(255, 165, 40);
static const uint16_t RED = RGB565(255, 80, 70);

static Arduino_DataBus *bus =
    new Arduino_HWSPI(PIN_LCD_DC, PIN_LCD_CS, PIN_SCLK, PIN_MOSI, PIN_MISO);
static Arduino_GFX *lcd =
    new Arduino_ST7789(bus, GFX_NOT_DEFINED, ROTATION, LCD_INVERT, SCREEN_W, SCREEN_H);
static Arduino_Canvas *canvas = new Arduino_Canvas(PAD + SCREEN_W, BAND_H, lcd);

static PlayerState state;
static uint32_t stateVersion = 0;
static String line1, line2;
static uint32_t marqueeStart = 0;
static uint32_t frameMs = 0;  // ein Zeitpunkt fuer alle Streifen eines Bildes

static String notice;  // kurze Meldung statt des Interpreten
static uint32_t noticeAt = 0, noticeMs = 0, serverNoticeAt = 0;

static CoverData *shownCover = nullptr;  // fuer die Rueckkehr aus den Lyrics

enum class View { Cover, Lyrics, Weather };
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

// ---------- Text ----------

static void printText(const Font &font, const String &s, int x, int y, uint16_t color) {
  Bitmap565 target = {canvas->getFramebuffer(), PAD + SCREEN_W, BAND_H};
  drawText(target, font, s.c_str(), x, y, color, BG);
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
  while (*p && x < PAD + SCREEN_W) {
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
  printLine(s, PAD + (SCREEN_W - lineWidth(s, font)) / 2, y, font, color);
}

// Passt der Text nicht, laeuft er nach einer Pause einmal durch, dann wieder Pause.
static void drawLine(const String &s, int y, const Font &font, uint16_t color) {
  int w = lineWidth(s, font);
  if (w <= TEXT_W) {
    printLine(s, PAD + (SCREEN_W - w) / 2, y, font, color);
    return;
  }
  const int gap = 40, pauseMs = 2000, msPerPx = 30;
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

// Zeichnet den Bereich [top, top + height) streifenweise. paint() bekommt die
// Bildschirmzeile, die oben im Streifen liegt, und zeichnet relativ dazu.
static void paintBands(int top, int height, void (*paint)(int top)) {
  frameMs = millis();
  uint16_t *fb = canvas->getFramebuffer();
  for (int y = top; y < top + height; y += BAND_H) {
    int h = min(BAND_H, top + height - y);
    canvas->fillScreen(BG);
    paint(y);
    for (int row = 0; row < h; row++)
      lcd->draw16bitRGBBitmap(0, y + row, fb + row * (PAD + SCREEN_W) + PAD, SCREEN_W, 1);
  }
}

static void paintInfo(int top) {
  const int y = COVER_H - top;
  drawLine(line1, y + 30, FONT_TITLE, FG);
  if (notice.length() && frameMs - noticeAt < noticeMs) drawCentered(notice, y + 60, FONT_ARTIST, GREEN);
  else drawLine(line2, y + 60, FONT_ARTIST, GREY);
  if (state.status != Status::Active) return;

  uint32_t progress = currentProgress();
  int filled = state.durationMs ? (uint64_t)TEXT_W * progress / state.durationMs : 0;
  canvas->fillRoundRect(PAD + MARGIN, y + 74, TEXT_W, 5, 2, TRACK);
  if (filled > 4) canvas->fillRoundRect(PAD + MARGIN, y + 74, filled, 5, 2, state.playing ? GREEN : GREY);

  printText(FONT_TIME, formatTime(progress), PAD + MARGIN, y + 100, GREY);
  String total = formatTime(state.durationMs);
  printText(FONT_TIME, total, PAD + SCREEN_W - MARGIN - textWidth(FONT_TIME, total.c_str()), y + 100, GREY);
  if (!state.playing) drawCentered("Pausiert", y + 100, FONT_TIME, GREY);
}

static void drawPlaceholder() {
  lcd->fillRect(0, 0, SCREEN_W, COVER_H, BG);
  const uint16_t c = TRACK;
  lcd->fillRect(100, 64, 6, 76, c);
  lcd->fillRect(146, 54, 6, 76, c);
  for (int i = 0; i < 14; i++) lcd->drawLine(100, 64 + i, 151, 54 + i, c);
  lcd->fillCircle(92, 140, 14, c);
  lcd->fillCircle(138, 130, 14, c);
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
    lcd->draw16bitRGBBitmap((SCREEN_W - n) / 2, (COVER_H - n) / 2 + outRow++, out, n, 1);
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
      lcd->fillRect(0, 0, SCREEN_W, COVER_H, BG);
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
      lyricRows.push_back({(int)i, text});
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
    if (state.status == Status::Active) {
      Lyrics::Kind kind = lyrics ? lyrics->kind : Lyrics::Loading;
      b = kind == Lyrics::Loading        ? "Lade Lyrics \u2026"
          : kind == Lyrics::Instrumental ? "Instrumental"
          : kind == Lyrics::Failed       ? "Lyrics nicht erreichbar"
                                         : "Keine Lyrics gefunden";
    }
    drawLine(a, 150 - top, FONT_LYRIC, FG);
    drawLine(b, 180 - top, FONT_ARTIST, GREY);
    return;
  }
  int current = currentLyricLine();
  bool synced = lyrics->kind == Lyrics::Synced;
  int from = max(0, (int)floorf(lyricScroll) - 7);
  int to = min((int)lyricRows.size() - 1, (int)ceilf(lyricScroll) + 7);
  for (int r = from; r <= to; r++) {
    int y = SCREEN_H / 2 + 7 + (int)lroundf((r - lyricScroll) * LYRIC_ROW_H) - top;
    if (y < -8 || y > BAND_H + 24) continue;  // liegt nicht in diesem Streifen
    bool isCurrent = synced && lyricRows[r].line == current;
    drawCentered(lyricRows[r].text, y, isCurrent ? FONT_LYRIC : FONT_ARTIST,
                 isCurrent ? FG : synced ? DIM : GREY);
  }
  // Fortschritt als duenne Linie am unteren Rand
  int filled = state.durationMs ? (uint64_t)SCREEN_W * currentProgress() / state.durationMs : 0;
  canvas->fillRect(PAD, SCREEN_H - 3 - top, filled, 3, state.playing ? GREEN : GREY);
}

// ---------- Wetter ----------

static void printRight(const Font &font, const String &s, int y, uint16_t color) {
  printText(font, s, PAD + SCREEN_W - MARGIN - textWidth(font, s.c_str()), y, color);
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
  printText(FONT_LYRIC, WEATHER_NAME, PAD + MARGIN, 26 - top, FG);
  printRight(FONT_TIME, WEATHER_HEIGHT, 26 - top, GREY);
  if (!s.time) {
    drawCentered(weather.loaded ? "Station nicht erreichbar" : "Lade Wetter \u2026", 110 - top, FONT_ARTIST, GREY);
    return;
  }
  printText(FONT_TIME, "Stand " + clockTime(s.time), PAD + MARGIN, 45 - top, isStale(s.time) ? ORANGE : GREY);

  printText(FONT_BIG, number(s.temp, 1, "\u00b0"), PAD + MARGIN - 2, 95 - top, FG);
  printRight(FONT_TIME, "max " + number(s.tempMax, 1, "\u00b0"), 77 - top, GREY);
  printRight(FONT_TIME, "min " + number(s.tempMin, 1, "\u00b0"), 97 - top, GREY);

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
    int y = 129 + i * 25 - top;
    printText(FONT_TIME, rows[i].label, PAD + MARGIN, y, GREY);
    printText(FONT_LYRIC, rows[i].value, PAD + 78, y, FG);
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
  printText(FONT_LYRIC, number(g.level, 0, " cm"), PAD + 78, y, color);
  if (!isnan(g.diff)) printRight(FONT_TIME, number(g.diff, 0, "", true) + " / 3h", y, GREY);
  printText(FONT_TIME, String(info.place) + " " + clockTime(g.time), PAD + MARGIN, y + 19,
            isStale(g.time) ? ORANGE : GREY);
  printRight(FONT_TIME, alarm ? String("Alarm 1") : warn ? String("Voralarm") : "Alarm " + String(info.alarmLevel),
             y + 19, warn ? color : DIM);
}

static void paintWeather(int top) {
  paintStation(weather.station, top);
  canvas->drawFastHLine(PAD + MARGIN, 195 - top, TEXT_W, TRACK);
  for (int i = 0; i < GAUGE_COUNT; i++) paintGauge(GAUGES[i], weather.gauges[i], 222 + i * 51 - top);
  drawCentered("LWD O\u00d6, Hydro O\u00d6", 314 - top, FONT_TIME, DIM);
}

// ---------- Ansichten ----------

static void setView(View next) {
  if (next == view) return;
  if (view == View::Lyrics) spotifySend(Command::HideLyrics);
  if (view == View::Weather) spotifySend(Command::HideWeather);
  view = next;
  viewDirty = true;
  if (view == View::Lyrics) {
    spotifySend(Command::ShowLyrics);
    frameMs = millis();
    lyricScroll = lyricTarget();
  } else if (view == View::Weather) {
    spotifySend(Command::ShowWeather);
  } else {
    showCover();
    paintBands(COVER_H, INFO_H, paintInfo);
  }
}

// ---------- Eingabe ----------

static void handleTouch() {
  switch (touchPoll()) {
    case Gesture::Tap: spotifySend(Command::TogglePlay); break;
    case Gesture::SwipeLeft:
      showNotice("Weiter", 1200);
      spotifySend(Command::Next);
      break;
    case Gesture::SwipeRight:
      showNotice("Zur\u00fcck", 1200);
      spotifySend(Command::Previous);
      break;
    case Gesture::SwipeUp: setView((View)(((int)view + 1) % 3)); break;
    case Gesture::SwipeDown: setView((View)(((int)view + 2) % 3)); break;
    case Gesture::None: break;
  }
}

// Zeilenprotokoll fuer setup.py: "PING" und "CFG {json}"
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
      setView(view == View::Lyrics ? View::Cover : View::Lyrics);  // zum Testen ohne Touch
    } else if (line == "WEATHER") {
      setView(view == View::Weather ? View::Cover : View::Weather);
    } else if (line == "PING") {
      Serial.println("PONG spotify-display");
    } else if (line.startsWith("CFG ")) {
      bool ok = spotifySaveConfig(line.substring(4));
      Serial.println(ok ? "CFG OK" : "CFG FEHLER");
      if (ok) {
        delay(300);
        ESP.restart();
      }
    }
    line = "";
  }
}

// ---------- Ablauf ----------

static void applyState() {
  String a, b;
  switch (state.status) {
    case Status::NeedSetup: a = "Einrichtung"; b = "setup.py starten"; break;
    case Status::WifiConnecting: a = "WLAN"; b = "verbinde ..."; break;
    case Status::Connecting: a = "Spotify"; b = "verbinde ..."; break;
    case Status::AuthFailed: a = "Login abgelaufen"; b = "setup.py starten"; break;
    case Status::Error: a = "Keine Verbindung"; b = "neuer Versuch ..."; break;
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
  static uint32_t lastFrame = 0;
  uint32_t now = millis();
  if (view == View::Cover) {
    if (now - lastFrame >= 50) {
      lastFrame = now;
      paintBands(COVER_H, INFO_H, paintInfo);
    }
    return;
  }
  if (view == View::Weather) {
    if (viewDirty || now - lastFrame >= 10000) {
      lastFrame = now;
      viewDirty = false;
      paintBands(0, SCREEN_H, paintWeather);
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
    paintBands(0, SCREEN_H, paintLyrics);
  }
}

void setup() {
  Serial.setRxBufferSize(4096);
  Serial.begin(115200);

  for (int pin : {PIN_LED_R, PIN_LED_G, PIN_LED_B, PIN_SD_CS}) {
    pinMode(pin, OUTPUT);
    digitalWrite(pin, HIGH);
  }
  touchBegin();  // CS inaktiv, bevor das Display den Bus benutzt
  ledcAttach(PIN_LCD_BL, 5000, 8);
  ledcWrite(PIN_LCD_BL, 0);

  lcd->begin(40000000);
  if (LCD_BGR) {  // die Bibliothek setzt immer RGB, deshalb MADCTL neu schreiben
    bus->beginWrite();
    bus->writeC8D8(ST7789_MADCTL, (ROTATION == 2 ? ST7789_MADCTL_MX | ST7789_MADCTL_MY : 0) | 0x08);
    bus->endWrite();
  }
  if (!canvas->begin(GFX_SKIP_OUTPUT_BEGIN)) Serial.println("Zu wenig RAM fuer die Leinwand");
  canvas->setUTF8Print(true);
  canvas->setTextWrap(false);

  spotifyBegin();
  drawPlaceholder();
  paintBands(COVER_H, INFO_H, paintInfo);
  ledcWrite(PIN_LCD_BL, BRIGHTNESS);  // erst einschalten, wenn ein Bild da ist
}

void loop() {
  handleSerial();
  handleTouch();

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
  if (spotifyCoverReleaseRequested()) {
    delete shownCover;
    shownCover = nullptr;
    spotifyCoverReleased();
  }
  CoverData *cover;
  if (spotifyTakeCover(cover)) {
    delete shownCover;
    shownCover = cover;
    if (view == View::Cover) showCover();
  }

  render();
  delay(5);
}
