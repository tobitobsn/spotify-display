#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string>

// Auswertung der Spielplan-Seiten von vereine.oefb.at, ohne Arduino, damit am
// Rechner testbar. Die Spiele stehen dort als JSON-Objekte mitten im HTML.

struct Match {
  uint32_t time = 0;  // Anpfiff, Unix-Zeit; 0 = kein Spiel
  std::string opponent, competition;
  uint32_t crest = 0;  // Anfang der LogoId des Gegners, 0 = unbekannt
  bool home = false, live = false, finished = false;
  int own = -1, other = -1;  // Tore aus Sicht des Vereins, -1 = unbekannt
};

struct ClubMatches {
  Match last;  // letztes beendetes Spiel
  Match next;  // laufendes oder naechstes Spiel
};

struct Standing {
  int rank = 0;   // 0 = unbekannt
  int trend = 0;  // gewonnene (+) oder verlorene (-) Plaetze
  int points = 0, games = 0;
};

// Sucht in einer stueckweise gelieferten Seite JSON-Objekte mit bestimmtem Anfang
// und haelt immer nur eines davon im Speicher.
class ObjectScanner {
 public:
  explicit ObjectScanner(const char *start) : start(start) {}
  virtual ~ObjectScanner() = default;
  void feed(const uint8_t *data, size_t len);
  int count() const { return found; }

 protected:
  int found = 0;  // brauchbare Objekte
  virtual void onObject(const std::string &json) = 0;
  virtual void onOutside(char) {}

 private:
  const std::string start;
  std::string object;
  size_t matched = 0;  // so viele Zeichen des Anfangs sind erkannt
  int depth = 0;
  bool inString = false, escaped = false;
};

// Seite "Spiele". slug = Vereinskuerzel in der Adresse, z.B. "SkVorwaertsSteyr"
class MatchReader : public ObjectScanner {
 public:
  MatchReader(const char *slug, uint32_t now) : ObjectScanner("{\"datum\":"), slug(slug), now(now) {}
  ClubMatches result;

 private:
  std::string slug;
  uint32_t now;
  void onObject(const std::string &json) override;
};

// Seite "Tabellen": Platz mehrerer Vereine in der Gesamttabelle
class TableReader : public ObjectScanner {
 public:
  TableReader(const char *const *slugs, Standing *out, int n)
      : ObjectScanner("{\"rang\":"), slugs(slugs), out(out), n(n) {}

 private:
  const char *const *slugs;
  Standing *out;
  int n;
  std::string kind;     // Heim, Ausw., Gesamt, ...
  size_t matched = 0;
  bool inKind = false;
  void onObject(const std::string &json) override;
  void onOutside(char c) override;
};

// Laeuft das Spiel (auch wenn die Seite das Kennzeichen noch nicht gesetzt hat)?
bool isRunning(const Match &m, uint32_t now);
