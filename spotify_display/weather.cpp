#include "weather.h"
#include "config.h"
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <sys/time.h>

// Quelle der Grenzwerte: hydro.ooe.gv.at/daten/internet/stations/OG/<Nummer>/S/alm.json
const GaugeInfo GAUGES[GAUGE_COUNT] = {
    {"Enns", "Ortskai", "8910", 450, 520},
    {"Steyr", "Pergern", "8880", 250, 290},
};

static SemaphoreHandle_t mutex;
static WeatherData shared;  // unter mutex
static uint32_t sharedVersion = 1;

// Nur im Netzwerk-Task
static uint32_t nextFetch = 0;
static bool everFetched = false;

void weatherBegin() {
  mutex = xSemaphoreCreateMutex();
  setenv("TZ", "CET-1CEST,M3.5.0,M10.5.0/3", 1);
  tzset();
}

// Uhrzeit aus der Serverantwort. Kein NTP: im ESP32-Core 3.3.12 loest hostByName()
// noch offene SNTP-Namensabfragen ohne lwIP-Sperre aus, und das Board stuerzt ab.
static void setClock(const String &date) {
  timeval tv = {};
  tv.tv_sec = parseHttpDate(date.c_str());
  if (tv.tv_sec) settimeofday(&tv, nullptr);
}

bool weatherGet(WeatherData &out, uint32_t &version) {
  xSemaphoreTake(mutex, portMAX_DELAY);
  bool changed = version != sharedVersion;
  if (changed) {
    out = shared;
    version = sharedVersion;
  }
  xSemaphoreGive(mutex);
  return changed;
}

bool weatherDue() { return !everFetched || (int32_t)(millis() - nextFetch) >= 0; }

// Laedt eine kleine Datei, bei tailBytes > 0 nur deren Ende. Leer = Fehler.
static String download(NetworkClientSecure &client, HTTPClient &http, const String &url, int tailBytes) {
  if (!http.begin(client, url)) return String();
  http.setReuse(true);
  http.setTimeout(8000);
  if (tailBytes) http.addHeader("Range", "bytes=-" + String(tailBytes));
  static const char *headers[] = {"Date"};
  http.collectHeaders(headers, 1);
  int code = http.GET();
  setClock(http.header("Date"));
  int size = http.getSize();
  String body;
  bool ok = code == (tailBytes ? 206 : 200) && size > 0 && size <= 24 * 1024;
  if (ok) body = http.getString();
  else http.setReuse(false);  // Antwort nicht gelesen: Verbindung nicht weiterverwenden
  http.end();
  if ((int)body.length() != size) body = String();
  Serial.printf("Wetter: HTTP %d, %d Bytes, RAM frei %u (Block %u)\n", code, size,
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT), (unsigned)ESP.getMaxAllocHeap());
  return body;
}

void weatherFetch() {
  StationData station;
  GaugeData gauges[GAUGE_COUNT];
  bool stationOk = false, gaugeOk[GAUGE_COUNT] = {};

  String body;
  {
    NetworkClientSecure client;
    client.useBuiltinCACertBundle();
    HTTPClient http;
    body = download(client, http, "https://lawinen.at/smet/ooe/woche/" WEATHER_STATION ".smet.gz", 0);
  }  // Verbindung zu: das Entpacken braucht 35 KB RAM
  if (body.length()) {
    stationOk = parseStation((const uint8_t *)body.c_str(), body.length(), station);
    if (!stationOk) Serial.println("Wetter-Fehler: Stationsdaten nicht lesbar oder zu wenig RAM");
  }
  body = String();
  {
    NetworkClientSecure client;
    client.useBuiltinCACertBundle();
    HTTPClient http;
    for (int i = 0; i < GAUGE_COUNT; i++) {
      // 4 KB sind bei 5-Minuten-Werten rund 8 Stunden
      body = download(client, http,
                      String("https://hydro.ooe.gv.at/daten/internet/stations/OG/") + GAUGES[i].number +
                          "/S/week.json", 4096);
      gaugeOk[i] = body.length() && parseGauge(std::string(body.c_str(), body.length()), gauges[i]);
    }
  }

  // Bei Fehlern bleiben die alten Werte stehen; die Anzeige nennt ihre Uhrzeit.
  bool allOk = stationOk;
  xSemaphoreTake(mutex, portMAX_DELAY);
  if (stationOk) shared.station = station;
  for (int i = 0; i < GAUGE_COUNT; i++) {
    if (gaugeOk[i]) shared.gauges[i] = gauges[i];
    allOk &= gaugeOk[i];
  }
  shared.loaded = true;
  sharedVersion++;
  xSemaphoreGive(mutex);
  everFetched = true;
  nextFetch = millis() + (allOk ? WEATHER_REFRESH_MS : WEATHER_RETRY_MS);
}
