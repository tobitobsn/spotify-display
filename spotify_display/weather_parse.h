#pragma once
#include <functional>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string>

// Auswertung der Wetter- und Pegeldaten, ohne Arduino, damit am Rechner testbar.
// Zeiten sind Unix-Sekunden (UTC), 0 = unbekannt. Fehlende Messwerte sind NAN.

struct StationData {
  uint32_t time = 0;  // Zeitpunkt der letzten Messung
  float temp = NAN, tempMin = NAN, tempMax = NAN;  // Grad C, Min/Max ueber 24 h
  float snow = NAN, snowDiff = NAN;                // cm, Aenderung ueber 24 h
  float wind = NAN, gust = NAN, windDir = NAN;     // km/h, Grad
  float humidity = NAN;                            // %
};

struct GaugeData {
  uint32_t time = 0;
  float level = NAN;  // cm
  float diff = NAN;   // cm, Aenderung ueber 3 h
};

// "2026-12-27T20:15:00.000+01:00" oder "2026-12-27T19:00:00Z"
uint32_t parseIsoTime(const char *s);
// HTTP-Kopfzeile Date: "Sun, 27 Dec 2026 19:26:31 GMT"
uint32_t parseHttpDate(const char *s);

// Entpackt gzip stueckweise nach sink. Das 32-KB-Fenster liegt in 4-KB-Stuecken,
// weil der ESP32 selten einen so grossen Block am Stueck frei hat.
bool gunzip(const uint8_t *data, size_t len, const std::function<void(const uint8_t *, size_t)> &sink);

// Wochendatei einer Wetterstation (SMET, gzip)
bool parseStation(const uint8_t *gz, size_t len, StationData &out);
// Ende der Wochendatei eines Pegels (JSON, darf mitten in einer Zeile anfangen)
bool parseGauge(const std::string &tail, GaugeData &out);
