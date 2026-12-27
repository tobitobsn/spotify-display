#pragma once
#include <Arduino.h>
#include <esp_heap_caps.h>
#include <memory>
#include <vector>
#include "config.h"

enum class Status { NeedSetup, WifiConnecting, Connecting, AuthFailed, Error, Idle, Active };
enum class Command : uint8_t { Next, Previous, TogglePlay, ShowLyrics, HideLyrics, ShowWeather, HideWeather,
                               ShowTimetable, HideTimetable, ShowFootball, HideFootball,
                               ShowCalendar, HideCalendar };

// JPEG-Ablage in kleinen Stuecken, mit PSRAM dort. Sonst: MALLOC_CAP_32BIT nutzt zuerst das IRAM (ca. 45 KB),
// das malloc() nie vergibt. Dort sind nur 32-Bit-Zugriffe erlaubt, sonst stuerzt der
// ESP32 ab; deshalb nur ueber append() und read() zugreifen.
class CoverData {
 public:
  static const size_t CHUNK = 4096;
#if SPLIT_SCREEN  // Cover mit 640 statt 300 Pixeln
  static const size_t MAX_CHUNKS = 96;
  static const uint32_t CAPS = MALLOC_CAP_SPIRAM;
#else
  static const size_t MAX_CHUNKS = 24;
  static const uint32_t CAPS = MALLOC_CAP_32BIT;
#endif
  size_t len = 0;

  CoverData() = default;
  CoverData(const CoverData &) = delete;
  CoverData &operator=(const CoverData &) = delete;
  ~CoverData() {
    for (uint32_t *c : chunks) heap_caps_free(c);
  }

  // Haengt hoechstens CHUNK Bytes an. Ausser beim letzten Aufruf muss n == CHUNK / k
  // (ganzzahlig, durch 4 teilbar) sein, damit kein Stueck ueberlaeuft.
  bool append(const uint32_t *data, size_t n) {
    size_t index = len / CHUNK;
    if (index >= MAX_CHUNKS) return false;
    if (!chunks[index]) {
      chunks[index] = (uint32_t *)heap_caps_malloc(CHUNK, CAPS);
      if (!chunks[index]) return false;
    }
    volatile uint32_t *dst = chunks[index] + len % CHUNK / 4;
    for (size_t i = 0; i < (n + 3) / 4; i++) dst[i] = data[i];
    len += n;
    return true;
  }

  void read(size_t pos, uint8_t *out, size_t n) const {
    for (; n > 0; n--, pos++) {
      const volatile uint32_t *word = chunks[pos / CHUNK] + pos % CHUNK / 4;
      *out++ = *word >> (pos % 4 * 8);
    }
  }

 private:
  uint32_t *chunks[MAX_CHUNKS] = {};
};

// Liedtext von lrclib.net. Synced: zu jeder Zeile gibt es eine Startzeit.
struct Lyrics {
  enum Kind : uint8_t { Loading, Synced, Plain, Instrumental, NotFound, Failed };
  Kind kind = Loading;
  std::vector<String> lines;
  std::vector<uint32_t> timesMs;  // nur bei Synced, so lang wie lines
};

struct PlayerState {
  Status status = Status::WifiConnecting;
  String error;             // bei Status::Error: Codes zur Fehlersuche
  String title;
  String artist;
  bool playing = false;
  uint32_t progressMs = 0;
  uint32_t durationMs = 0;
  uint32_t fetchedAt = 0;   // millis() zum Zeitpunkt von progressMs
  String notice;            // kurze Meldung, z.B. "Kein aktives Geraet"
  uint32_t noticeAt = 0;
};

// Startet den Netzwerk-Task (WLAN, Token, Abfragen, Befehle).
void spotifyBegin();
void spotifySend(Command c);
// Wartet ein Befehl? Lange Downloads brechen dann ab.
bool spotifyCommandWaiting();

// Kopiert den Zustand, falls er sich seit `version` geaendert hat.
bool spotifyGetState(PlayerState &out, uint32_t &version);

// Uebernimmt ein neues Cover. true = es gibt eine Aenderung;
// cover == nullptr bedeutet "kein Cover". Aufrufer gibt cover mit delete frei.
bool spotifyTakeCover(CoverData *&cover);

// Neue Lyrics, falls sich seit `version` etwas geaendert hat. Geladen wird nur,
// solange die Lyrics-Ansicht offen ist (Command::ShowLyrics).
bool spotifyGetLyrics(std::shared_ptr<const Lyrics> &out, uint32_t &version);

// Vor jedem Cover-Download bittet der Netzwerk-Task die Anzeige, ihr
// aufbewahrtes Cover freizugeben (sonst reicht der Speicher nicht).
bool spotifyCoverReleaseRequested();
void spotifyCoverReleased();

// Speichert Zugangsdaten (JSON: ssid, pass, client_id, refresh_token).
bool spotifySaveConfig(const String &json);
