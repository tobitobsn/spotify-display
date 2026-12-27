#include "timetable.h"
#include "config.h"
#include "weather.h"
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <Preferences.h>

static SemaphoreHandle_t mutex;
static std::shared_ptr<const Timetable> shared;  // unter mutex
static uint32_t sharedVersion = 1;

// Nach timetableBegin() unveraendert
static String host, school, user, pass;
static std::vector<int> kidIds;
static std::vector<String> kidNames;

// Nur im Netzwerk-Task
static uint32_t nextFetch = 0;
static bool everFetched = false;
static bool rejected = false;  // nicht weiter probieren, sonst sperrt WebUntis das Konto

void timetableBegin() {
  mutex = xSemaphoreCreateMutex();
  shared = std::make_shared<Timetable>();
  Preferences p;
  if (!p.begin("untis", true)) return;
  JsonDocument doc;
  deserializeJson(doc, p.getString("config", "{}"));
  p.end();
  host = doc["host"] | "";
  school = doc["school"] | "";
  user = doc["user"] | "";
  pass = doc["pass"] | "";
  for (JsonObjectConst kid : doc["kids"].as<JsonArrayConst>()) {
    kidIds.push_back(kid["id"] | 0);
    kidNames.push_back(kid["name"] | "");
  }
}

bool timetableConfigured() { return host.length() && !kidIds.empty(); }

bool timetableSaveConfig(const String &json) {
  JsonDocument doc;
  if (deserializeJson(doc, json)) return false;
  for (const char *k : {"host", "school", "user", "pass"})
    if (!doc[k].is<const char *>()) return false;
  if (!doc["kids"].is<JsonArray>()) return false;
  Preferences p;
  if (!p.begin("untis", false)) return false;
  bool ok = p.putString("config", json) > 0;
  p.end();
  return ok;
}

bool timetableGet(std::shared_ptr<const Timetable> &out, uint32_t &version) {
  xSemaphoreTake(mutex, portMAX_DELAY);
  bool changed = version != sharedVersion;
  if (changed) {
    out = shared;
    version = sharedVersion;
  }
  xSemaphoreGive(mutex);
  return changed;
}

bool timetableDue() {
  if (!timetableConfigured() || rejected) return false;
  return !everFetched || (int32_t)(millis() - nextFetch) >= 0;
}

// Ein JSON-RPC-Aufruf; leer = Fehler
static String call(NetworkClientSecure &client, HTTPClient &http, const String &session, JsonDocument &request) {
  request["id"] = "1";
  request["jsonrpc"] = "2.0";
  String body;
  serializeJson(request, body);
  if (!http.begin(client, "https://" + host + "/WebUntis/jsonrpc.do?school=" + school)) return String();
  static const char *headers[] = {"Date"};
  http.collectHeaders(headers, 1);
  http.setReuse(true);
  http.setTimeout(10000);
  http.addHeader("Content-Type", "application/json");
  if (session.length()) http.addHeader("Cookie", "JSESSIONID=" + session);
  int code = http.POST(body);
  clockSet(http.header("Date"));
  String response;
  if (code == 200 && http.getSize() <= 32 * 1024) response = http.getString();
  else http.setReuse(false);  // Antwort nicht gelesen: Verbindung nicht weiterverwenden
  http.end();
  Serial.printf("WebUntis %s: HTTP %d, %u Bytes, RAM frei %u (Block %u)\n", request["method"] | "", code,
                response.length(), (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
                (unsigned)ESP.getMaxAllocHeap());
  return response;
}

static uint32_t dateIn(int days) {
  time_t now = time(nullptr);
  struct tm t;
  localtime_r(&now, &t);
  t.tm_mday += days;
  t.tm_hour = 12;
  t.tm_isdst = -1;
  mktime(&t);
  return (t.tm_year + 1900) * 10000 + (t.tm_mon + 1) * 100 + t.tm_mday;
}

static bool loadRange(NetworkClientSecure &client, HTTPClient &http, const String &session, int from, int to,
                      Timetable &out) {
  for (size_t i = 0; i < kidIds.size(); i++) {
    JsonDocument request;
    request["method"] = "getTimetable";
    JsonObject o = request["params"]["options"].to<JsonObject>();
    o["element"]["id"] = kidIds[i];
    o["element"]["type"] = 5;  // Schueler
    o["startDate"] = dateIn(from);
    o["endDate"] = dateIn(to);
    for (const char *f : {"roomFields", "subjectFields", "teacherFields"}) o[f].add("name");
    String body = call(client, http, session, request);
    int error = body.length() ? parseTimetable(body.c_str(), body.length(), out.kids[i]) : 1;
    if (error && error != UNTIS_NO_DATE) {
      Serial.printf("WebUntis-Fehler: %d\n", error);
      return false;
    }
    tidyLessons(out.kids[i]);
  }
  return true;
}

static Timetable::State load(Timetable &out) {
  NetworkClientSecure client;
  client.useBuiltinCACertBundle();
  HTTPClient http;
  String session;
  {
    JsonDocument request, answer;
    request["method"] = "authenticate";
    request["params"]["user"] = user;
    request["params"]["password"] = pass;
    request["params"]["client"] = "display";
    if (deserializeJson(answer, call(client, http, "", request))) return Timetable::Failed;
    if ((answer["error"]["code"] | 0) == UNTIS_BAD_CREDENTIALS) return Timetable::LoginRejected;
    session = answer["result"]["sessionId"] | "";
    if (!session.length()) return Timetable::Failed;
  }
  // Meist reichen ein paar Tage (Wochenende); nur in den Ferien weiter schauen.
  bool ok = loadRange(client, http, session, 0, 3, out);
  time_t now = time(nullptr);
  struct tm t;
  localtime_r(&now, &t);
  if (ok && !nextSchoolDay(out.kids, dateIn(0), t.tm_hour * 100 + t.tm_min))
    ok = loadRange(client, http, session, 4, 17, out);

  JsonDocument logout;
  logout["method"] = "logout";
  logout["params"].to<JsonObject>();
  call(client, http, session, logout);
  out.fetchedAt = now;
  return ok ? Timetable::Ok : Timetable::Failed;
}

void timetableFetch() {
  auto next = std::make_shared<Timetable>();
  next->names = kidNames;
  next->kids.resize(kidIds.size());
  next->state = load(*next);
  rejected = next->state == Timetable::LoginRejected;

  xSemaphoreTake(mutex, portMAX_DELAY);
  // Bei voruebergehenden Fehlern bleibt der alte Plan stehen.
  if (next->state != Timetable::Failed || shared->state != Timetable::Ok) {
    shared = next;
    sharedVersion++;
  }
  xSemaphoreGive(mutex);
  everFetched = true;
  nextFetch = millis() + (next->state == Timetable::Ok ? UNTIS_REFRESH_MS : UNTIS_RETRY_MS);
}
