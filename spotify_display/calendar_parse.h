#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

// Auswertung von Kalendern im iCal-Format (RFC 5545), ohne Arduino, damit am
// Rechner testbar. Serientermine werden fuer das Zeitfenster ausgerechnet.

struct CalendarEvent {
  uint32_t start = 0, end = 0;  // Unix-Zeit; ganztaegig: Mitternacht Ortszeit, end = Tag danach
  bool allDay = false;
  uint8_t calendar = 0;
  std::string title;
};

class CalendarReader {
 public:
  // Nur Termine, die [from, to) beruehren
  CalendarReader(uint32_t from, uint32_t to) : from(from), to(to) {}
  void feed(const uint8_t *data, size_t len);
  // Am Ende einmal aufrufen; sortiert nach Beginn.
  std::vector<CalendarEvent> finish();
  // Die Datei war vollstaendig (END:VCALENDAR gelesen).
  bool complete() const { return ended; }

  struct Moment {
    int32_t day = 0;      // Tage seit 1970, wie im Kalender geschrieben
    int32_t second = 0;   // Sekunde des Tages
    bool allDay = false, utc = false, valid = false;
    int zone = -1;        // Index in zones, -1 = Ortszeit des Displays
  };

 private:
  struct Change {  // Beginn der Sommer- oder Normalzeit
    int32_t day = 0, second = 0;
    int offset = 0, month = 0, weekday = -1, nth = 0;
  };
  struct Zone {
    std::string id;
    std::vector<Change> changes;
  };
  struct Entry {
    Moment start, end, recurrence;
    std::vector<Moment> except;
    std::string uid, rule, title;
    int32_t duration = -1;
    bool cancelled = false;
  };
  struct Found {
    CalendarEvent event;
    uint32_t uid, original;
    bool override;
  };
  struct Key {
    uint32_t uid, original;
  };

  void onLine();
  void onEntry();
  void expand(uint32_t uid, int32_t duration);
  void add(uint32_t start, uint32_t end, uint32_t uid, uint32_t original, bool override);
  Moment parseMoment(const char *params, const char *value) const;
  uint32_t toUnix(const Moment &m) const;

  uint32_t from, to;
  std::string line;
  bool lineEnd = false, ended = false;
  int ignored = 0;  // Tiefe in Abschnitten wie VALARM
  bool inEvent = false, inZone = false;
  Entry entry;
  Change change;
  std::vector<Zone> zones;
  std::vector<Found> found;
  std::vector<Key> replaced;
};
