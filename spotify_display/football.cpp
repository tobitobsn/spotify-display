#include "football.h"
#include "config.h"
#include "spotify.h"
#include "weather.h"
#include <HTTPClient.h>
#include <NetworkClientSecure.h>

// Kuerzel aus https://vereine.oefb.at/<Kuerzel>/
static const char *const SLUGS[CLUB_COUNT] = {"SVOberbankRied", "FK_Austria_Wien", "SkVorwaertsSteyr"};
const char *const CLUB_NAMES[CLUB_COUNT] = {"SV Ried", "Austria Wien", "Vorw\u00e4rts"};

static SemaphoreHandle_t mutex;
static std::shared_ptr<const Football> shared;  // unter mutex
static uint32_t sharedVersion = 1;

// Nur im Netzwerk-Task
static Football current;
static uint32_t nextFetch[CLUB_COUNT];
static uint32_t nextTable = 0;
static bool tableTried = false;
static Standing standings[CLUB_COUNT];
static int tableStep = 0;  // 0 = Bundesliga, 1 = Regionalliga
static bool aborted = false;  // Download wegen einer Bedienung abgebrochen

static void publish() {
  auto copy = std::make_shared<Football>(current);
  xSemaphoreTake(mutex, portMAX_DELAY);
  shared = copy;
  sharedVersion++;
  xSemaphoreGive(mutex);
}

void footballBegin() {
  mutex = xSemaphoreCreateMutex();
  shared = std::make_shared<Football>();
}

bool footballGet(std::shared_ptr<const Football> &out, uint32_t &version) {
  xSemaphoreTake(mutex, portMAX_DELAY);
  bool changed = version != sharedVersion;
  if (changed) {
    out = shared;
    version = sharedVersion;
  }
  xSemaphoreGive(mutex);
  return changed;
}

static bool tableDue() { return !tableTried || (int32_t)(millis() - nextTable) >= 0; }
static bool clubDue(int i) { return !current.clubs[i].tried || (int32_t)(millis() - nextFetch[i]) >= 0; }

bool footballDue() {
  for (int i = 0; i < CLUB_COUNT; i++)
    if (clubDue(i)) return true;
  return tableDue();
}

// Ohne Uhrzeit sind Saison und naechstes Spiel unbekannt; die Kopfzeile einer Antwort genuegt.
static bool ensureClock(NetworkClientSecure &client, HTTPClient &http) {
  if (time(nullptr) > 1700000000) return true;
  static const char *headers[] = {"Date"};
  if (!http.begin(client, "https://vereine.oefb.at/")) return false;
  http.collectHeaders(headers, 1);
  http.sendRequest("HEAD");
  clockSet(http.header("Date"));
  http.end();
  client.stop();
  return time(nullptr) > 1700000000;
}

// Laedt eine Vereinsseite ("Spiele" oder "Tabellen") in den Parser.
static bool loadPage(NetworkClientSecure &client, HTTPClient &http, int club, const char *page,
                     ObjectScanner &reader) {
  time_t now = time(nullptr);
  struct tm t;
  localtime_r(&now, &t);
  int year = t.tm_year + 1900 - (t.tm_mon < 6);  // neue Saison ab Juli
  char season[16];
  snprintf(season, sizeof season, "%d-%02d", year, (year + 1) % 100);
  String url = String("https://vereine.oefb.at/") + SLUGS[club] + "/Mannschaften/Saison-" + season + "/KM/" + page;
  if (!http.begin(client, url)) return false;
  static const char *headers[] = {"Date"};
  http.collectHeaders(headers, 1);
  http.useHTTP10(true);  // sonst kommt die Seite in Stuecken, daran scheitert writeToStream()
  http.setTimeout(10000);
  uint32_t started = millis();
  int code = http.GET();
  clockSet(http.header("Date"));
  int size = 0;
  if (code == 200) {
    // Direkt an den Parser: die Seite hat 130 KB, so viel Speicher gibt es nicht.
    NetworkClient &in = http.getStream();
    std::unique_ptr<uint8_t[]> buffer(new uint8_t[1024]);
    uint32_t lastData = millis();
    while (millis() - lastData < 8000) {
      if (spotifyCommandWaiting()) {
        aborted = true;
        break;
      }
      int n = in.available() > 0 ? in.read(buffer.get(), 1024) : 0;
      if (n > 0) {
        reader.feed(buffer.get(), n);
        size += n;
        lastData = millis();
      } else if (!in.connected()) {
        break;
      } else {
        delay(2);
      }
    }
  }
  http.end();
  client.stop();
  Serial.printf("Fussball: HTTP %d, %d Bytes, %d Eintraege, %lu ms, RAM frei %u (Block %u)\n", code, size,
                reader.count(), (unsigned long)(millis() - started),
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT), (unsigned)ESP.getMaxAllocHeap());
  return code == 200 && !aborted && reader.count() > 0;
}

// Laedt nur eine Seite je Aufruf (rund 4 s), damit die Bedienung nicht stockt.
void footballFetch() {
  NetworkClientSecure client;
  client.useBuiltinCACertBundle();
  HTTPClient http;
  aborted = false;
  bool clock = ensureClock(client, http);

  for (int i = 0; i < CLUB_COUNT; i++) {
    if (!clubDue(i)) continue;
    Football::Club &club = current.clubs[i];
    MatchReader reader(SLUGS[i], time(nullptr));
    bool ok = clock && loadPage(client, http, i, "Spiele", reader);
    if (aborted) return;
    uint32_t now = time(nullptr);
    club.tried = true;
    uint32_t wait = FOOTBALL_RETRY_MS;
    if (ok) {
      if (club.fetchedAt && club.matches.last.time != reader.result.last.time) nextTable = millis();
      club.matches = reader.result;
      club.fetchedAt = now;
      const Match &next = club.matches.next;
      wait = FOOTBALL_REFRESH_MS;
      if (isRunning(next, now)) wait = FOOTBALL_LIVE_MS;
      else if (next.time > now) wait = min<uint32_t>(wait, min<uint32_t>(next.time - now, 86400) * 1000 + 30000);
    }
    nextFetch[i] = millis() + wait;
    publish();
    return;
  }

  // Ried und Austria stehen in derselben Tabelle. In der Regionalliga nur Vorwaerts
  // suchen: dort spielen auch die Amateure von Ried.
  int first = tableStep == 0 ? 0 : 2, n = tableStep == 0 ? 2 : 1;
  for (int i = first; i < first + n; i++) standings[i] = Standing();
  TableReader reader(SLUGS + first, standings + first, n);
  bool ok = clock && loadPage(client, http, first, "Tabellen", reader);
  if (aborted) return;
  for (int i = first; i < first + n; i++)
    if (standings[i].rank) current.clubs[i].standing = standings[i];
  if (ok && tableStep == 0) {
    tableStep = 1;  // gleich beim naechsten Aufruf weiter
  } else {
    tableStep = 0;
    tableTried = true;
    nextTable = millis() + (ok ? FOOTBALL_TABLE_MS : FOOTBALL_RETRY_MS);
  }
  publish();
}
