#include "calendar.h"
#include "config.h"
#include "spotify.h"
#include "weather.h"
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <Preferences.h>
#include <algorithm>

static const size_t MAX_CALENDARS = 5;
static const size_t MAX_DOWNLOAD = 3 * 1024 * 1024;
static const char *const PREFIX = "https://calendar.google.com/";

static SemaphoreHandle_t mutex;
static std::shared_ptr<const Calendar> shared;  // unter mutex
static uint32_t sharedVersion = 1;

struct Source {
  String url;  // geheim, nie ausgeben
  uint32_t nextFetch = 0, fetchedAt = 0;
  bool tried = false;
  std::vector<CalendarEvent> events;
};
static std::vector<Source> sources;  // nach calendarBegin() nur im Netzwerk-Task

static bool readUrls(const String &json, std::vector<String> &urls) {
  JsonDocument doc;
  if (deserializeJson(doc, json)) return false;
  for (JsonVariantConst v : doc["urls"].as<JsonArrayConst>()) {
    String url = v | "";
    if (!url.startsWith(PREFIX)) return false;
    urls.push_back(url);
  }
  return !urls.empty() && urls.size() <= MAX_CALENDARS;
}

void calendarBegin() {
  mutex = xSemaphoreCreateMutex();
  shared = std::make_shared<Calendar>();
  Preferences p;
  if (!p.begin("calendar", true)) return;
  std::vector<String> urls;
  if (readUrls(p.getString("config", "{}"), urls))
    for (const String &url : urls) {
      sources.emplace_back();
      sources.back().url = url;
    }
  p.end();
}

bool calendarConfigured() { return !sources.empty(); }

bool calendarSaveConfig(const String &json) {
  std::vector<String> urls;
  if (!readUrls(json, urls)) return false;
  Preferences p;
  if (!p.begin("calendar", false)) return false;
  bool ok = p.putString("config", json) > 0;
  p.end();
  return ok;
}

bool calendarGet(std::shared_ptr<const Calendar> &out, uint32_t &version) {
  xSemaphoreTake(mutex, portMAX_DELAY);
  bool changed = version != sharedVersion;
  if (changed) {
    out = shared;
    version = sharedVersion;
  }
  xSemaphoreGive(mutex);
  return changed;
}

static bool due(const Source &s) { return !s.tried || (int32_t)(millis() - s.nextFetch) >= 0; }

bool calendarDue() { return std::any_of(sources.begin(), sources.end(), due); }

static void publish() {
  auto next = std::make_shared<Calendar>();
  next->state = Calendar::Failed;
  for (const Source &s : sources) {
    if (!s.tried) next->state = Calendar::Loading;
    if (!s.fetchedAt) continue;
    next->fetchedAt = next->fetchedAt ? min(next->fetchedAt, s.fetchedAt) : s.fetchedAt;
    next->events.insert(next->events.end(), s.events.begin(), s.events.end());
  }
  if (next->fetchedAt) next->state = Calendar::Ok;
  std::stable_sort(next->events.begin(), next->events.end(),
                   [](const CalendarEvent &a, const CalendarEvent &b) { return a.start < b.start; });
  xSemaphoreTake(mutex, portMAX_DELAY);
  shared = next;
  sharedVersion++;
  xSemaphoreGive(mutex);
}

enum class Result { Ok, Failed, Aborted };

static Result load(Source &source, uint8_t index) {
  NetworkClientSecure client;
  client.useBuiltinCACertBundle();
  HTTPClient http;
  if (!http.begin(client, source.url)) return Result::Failed;
  static const char *headers[] = {"Date"};
  http.collectHeaders(headers, 1);
  http.useHTTP10(true);  // die Antwort soll nicht in Stuecken kommen
  http.setTimeout(10000);
  // Gepackt ist die Datei ein Viertel so gross. Bei HTTP/1.0 laesst HTTPClient
  // Accept-Encoding aus, deshalb haengt die Kopfzeile am User-Agent.
  http.setUserAgent("ESP32 (gzip)\r\nAccept-Encoding: gzip");
  uint32_t started = millis();
  int code = http.GET();
  clockSet(http.header("Date"));
  time_t now = time(nullptr);
  Result result = Result::Failed;
  size_t size = 0;
  if (code == 200 && now > 1700000000) {
    CalendarReader reader(now, now + CALENDAR_DAYS * 86400);
    NetworkClient &in = http.getStream();
    std::unique_ptr<uint8_t, decltype(&free)> data(nullptr, free);
    size_t room = 0;
    uint32_t lastData = millis();
    while (millis() - lastData < 8000 && size < MAX_DOWNLOAD) {
      if (spotifyCommandWaiting()) {
        result = Result::Aborted;
        break;
      }
      if (size == room) {
        room += 128 * 1024;
        uint8_t *bigger = (uint8_t *)realloc(data.get(), room);
        if (!bigger) break;
        data.release();
        data.reset(bigger);
      }
      int n = in.available() > 0 ? in.read(data.get() + size, min<size_t>(room - size, 4096)) : 0;
      if (n > 0) {
        size += n;
        lastData = millis();
      } else if (!in.connected()) {
        break;
      } else {
        delay(2);
      }
    }
    if (result != Result::Aborted && size > 2) {
      auto feed = [&](const uint8_t *p, size_t n) { reader.feed(p, n); };
      if (data.get()[0] == 0x1F && data.get()[1] == 0x8B) gunzip(data.get(), size, feed);
      else feed(data.get(), size);
    }
    std::vector<CalendarEvent> events = reader.finish();
    if (reader.complete()) {
      for (CalendarEvent &e : events) e.calendar = index;
      source.events = std::move(events);
      source.fetchedAt = now;
      result = Result::Ok;
    }
  }
  http.end();
  Serial.printf("Kalender %u: HTTP %d, %u Bytes, %u Termine, %lu ms%s\n", index + 1, code, (unsigned)size,
                (unsigned)source.events.size(), (unsigned long)(millis() - started),
                result == Result::Ok ? "" : result == Result::Aborted ? ", unterbrochen" : ", Fehler");
  return result;
}

void calendarFetch() {
  for (size_t i = 0; i < sources.size(); i++) {
    Source &s = sources[i];
    if (!due(s)) continue;
    Result result = load(s, i);
    if (result == Result::Aborted) return;
    s.tried = true;
    s.nextFetch = millis() + (result == Result::Ok ? CALENDAR_REFRESH_MS : CALENDAR_RETRY_MS);
    publish();
    return;
  }
}
