#pragma once
#include <stddef.h>
#include <stdint.h>
#include <vector>

// Auswertung der WebUntis-Antworten, ohne Arduino, damit am Rechner testbar.
// Datum als 20270107, Uhrzeit als 745 (so liefert es WebUntis).

struct Lesson {
  uint32_t date;
  uint16_t start, end;
  char subject[10], room[10];
  bool cancelled;
  bool changed;      // Vertretung, Verlegung oder Zusatzstunde
  bool roomChanged;
};

static const int UNTIS_BAD_CREDENTIALS = -8504;
static const int UNTIS_NO_DATE = -7004;  // ausserhalb des Schuljahrs

// Haengt die Stunden an. 0 = ok, sonst Fehlercode von WebUntis, 1 = nicht lesbar.
int parseTimetable(const char *json, size_t len, std::vector<Lesson> &out);
// Sortiert und entfernt entfallene Stunden, fuer die zur selben Zeit etwas anderes ist.
void tidyLessons(std::vector<Lesson> &lessons);
// Heute, solange noch Unterricht kommt, sonst der naechste Schultag; 0 = keiner.
uint32_t nextSchoolDay(const std::vector<std::vector<Lesson>> &kids, uint32_t today, int now);
