#pragma once
#include <Arduino.h>
#include "weather_parse.h"

static const int GAUGE_COUNT = 2;

struct GaugeInfo {
  const char *river, *place, *number;  // number = Messstellennummer bei hydro.ooe.gv.at
  int warnLevel, alarmLevel;           // Voralarm und Alarmstufe 1 in cm
};
extern const GaugeInfo GAUGES[GAUGE_COUNT];

struct WeatherData {
  StationData station;
  GaugeData gauges[GAUGE_COUNT];
  bool loaded = false;  // mindestens ein Abruf ist abgeschlossen
};

void weatherBegin();
// Stellt die Uhr nach der HTTP-Kopfzeile Date
void clockSet(const String &date);
// Nur im Netzwerk-Task: ist ein Abruf faellig, und der Abruf selbst.
bool weatherDue();
void weatherFetch();
// Kopiert die Daten, falls sie sich seit `version` geaendert haben.
bool weatherGet(WeatherData &out, uint32_t &version);
