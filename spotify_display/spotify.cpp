#include "spotify.h"
#include "config.h"
#include "calendar.h"
#include "football.h"
#include "ota.h"
#include "timetable.h"
#include "weather.h"
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <Preferences.h>
#include <WiFi.h>
#include <algorithm>
#include <atomic>
#include <memory>

static const size_t HEAP_RESERVE = 16 * 1024;  // bleibt beim Cover-Download frei
static const char *API = "https://api.spotify.com/v1/me/player";

static SemaphoreHandle_t mutex;
static QueueHandle_t commands;

// Geteilt mit dem UI, nur unter mutex
static PlayerState shared;
static uint32_t sharedVersion = 1;
static CoverData *coverData = nullptr;
static bool coverChanged = false;

// Nur im Netzwerk-Task
static String ssid, pass, clientId, refreshToken, accessToken;
static uint32_t tokenAt = 0, tokenLifeMs = 0;
static uint32_t backoffUntil = 0;
static String coverUrl;

// Aktueller Titel, fuer die Lyrics-Suche
static String curKey, curTitle, curArtist, curAlbum;
static uint32_t curDurationMs = 0;
static bool lyricsWanted = false;
static bool weatherWanted = false, timetableWanted = false, footballWanted = false, calendarWanted = false;
static String lyricsKey;
static Lyrics::Kind lyricsKind = Lyrics::Loading;
static std::shared_ptr<const Lyrics> sharedLyrics;  // unter mutex
static uint32_t sharedLyricsVersion = 1;
static std::atomic<bool> coverRelease{false};
static NetworkClientSecure apiClient;
static HTTPClient api;

struct Lock {
  Lock() { xSemaphoreTake(mutex, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(mutex); }
};

static void setStatus(Status s) {
  Lock l;
  if (shared.status == s) return;
  shared.status = s;
  sharedVersion++;
}

// Zeigt den Fehler samt Codes an, z.B. "Token -1, TLS -9984, 47 KB".
static void setError(const char *step, int code, NetworkClientSecure *client) {
  String text = String(step) + " " + code;
  char detail[4];
  int tls = client && code < 0 ? client->lastError(detail, sizeof detail) : 0;
  if (tls) text += String(", TLS ") + tls;
  text += String(", ") + ESP.getFreeHeap() / 1024 + " KB";
  Serial.println("Verbindungsfehler: " + text);
  Lock l;
  shared.status = Status::Error;
  shared.error = text;
  sharedVersion++;
}

static void setNotice(const char *text) {
  Lock l;
  shared.notice = text;
  shared.noticeAt = millis();
  sharedVersion++;
}

static void publishCover(CoverData *data) {
  Lock l;
  delete coverData;
  coverData = data;
  coverChanged = true;
}

bool spotifyGetState(PlayerState &out, uint32_t &version) {
  Lock l;
  if (version == sharedVersion) return false;
  out = shared;
  version = sharedVersion;
  return true;
}

bool spotifyTakeCover(CoverData *&cover) {
  Lock l;
  if (!coverChanged) return false;
  cover = coverData;
  coverData = nullptr;
  coverChanged = false;
  return true;
}

void spotifySend(Command c) {
  if (commands) xQueueSend(commands, &c, 0);
}

bool spotifyCommandWaiting() { return uxQueueMessagesWaiting(commands) > 0; }

bool spotifyGetLyrics(std::shared_ptr<const Lyrics> &out, uint32_t &version) {
  Lock l;
  if (version == sharedLyricsVersion) return false;
  out = sharedLyrics;
  version = sharedLyricsVersion;
  return true;
}

static void publishLyrics(std::shared_ptr<const Lyrics> lyrics) {
  Lock l;
  sharedLyrics = lyrics;
  sharedLyricsVersion++;
}

bool spotifyCoverReleaseRequested() { return coverRelease; }
void spotifyCoverReleased() { coverRelease = false; }

bool spotifySaveConfig(const String &json) {
  JsonDocument doc;
  if (deserializeJson(doc, json)) return false;
  const char *keys[] = {"ssid", "client_id", "refresh_token"};
  for (const char *k : keys)
    if (!doc[k].is<const char *>() || !*doc[k].as<const char *>()) return false;
  Preferences p;
  if (!p.begin("spotify", false)) return false;
  bool ok = p.putString("ssid", doc["ssid"].as<String>()) > 0;
  p.putString("pass", doc["pass"] | "");
  ok &= p.putString("client_id", doc["client_id"].as<String>()) > 0;
  ok &= p.putString("refresh", doc["refresh_token"].as<String>()) > 0;
  p.end();
  return ok;
}

static void loadConfig() {
  Preferences p;
  if (!p.begin("spotify", true)) return;
  ssid = p.getString("ssid", "");
  pass = p.getString("pass", "");
  clientId = p.getString("client_id", "");
  refreshToken = p.getString("refresh", "");
  p.end();
}

static String urlEncode(const String &s) {
  String out;
  for (char c : s) {
    if (isalnum((unsigned char)c) || strchr("-_.~", c)) out += c;
    else {
      char b[4];
      snprintf(b, sizeof b, "%%%02X", (uint8_t)c);
      out += b;
    }
  }
  return out;
}

static bool refreshAccessToken() {
  uint32_t started = millis();
  api.end();
  apiClient.stop();  // RAM fuer die zweite TLS-Verbindung freimachen

  NetworkClientSecure client;
  client.useBuiltinCACertBundle();
  HTTPClient http;
  if (!http.begin(client, "https://accounts.spotify.com/api/token")) return false;
  http.setTimeout(10000);
  http.addHeader("Content-Type", "application/x-www-form-urlencoded");
  int code = http.POST("grant_type=refresh_token&refresh_token=" + urlEncode(refreshToken) +
                       "&client_id=" + urlEncode(clientId));
  String body = code > 0 ? http.getString() : String();
  http.end();

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, body);
  if (code != 200 || err) {
    Serial.printf("Token-Fehler: HTTP %d %s\n", code, doc["error"] | "");
    // 400/401 = Login ungueltig oder widerrufen; alles andere ist voruebergehend.
    if (code == 400 || code == 401) setStatus(Status::AuthFailed);
    else setError("Token", code, &client);
    return false;
  }
  accessToken = doc["access_token"].as<String>();
  tokenAt = millis();
  tokenLifeMs = (doc["expires_in"] | 3600) * 1000UL;
  Serial.printf("Token ok (%lu ms)\n", (unsigned long)(millis() - started));

  // Bei PKCE kann Spotify den Refresh-Token austauschen; der alte gilt dann nicht mehr.
  String next = doc["refresh_token"] | "";
  if (next.length() && next != refreshToken) {
    refreshToken = next;
    Preferences p;
    if (p.begin("spotify", false)) {
      p.putString("refresh", refreshToken);
      p.end();
    }
  }
  return true;
}

static bool ensureToken() {
  if (accessToken.length() && millis() - tokenAt + 60000 < tokenLifeMs) return true;
  return refreshAccessToken();
}

// Eine API-Anfrage ueber die offen gehaltene Verbindung.
static int request(const char *method, const String &url, String *body) {
  static const char *headers[] = {"Retry-After"};
  int code = 0;
  for (int attempt = 0; attempt < 2; attempt++) {
    if (!ensureToken()) return 0;
    api.setReuse(true);
    api.setTimeout(8000);
    if (!api.begin(apiClient, url)) return 0;
    api.collectHeaders(headers, 1);
    api.addHeader("Authorization", "Bearer " + accessToken);
    if (*method != 'G') api.addHeader("Content-Length", "0");
    code = api.sendRequest(method);
    // Antworten immer lesen, sonst ist Keep-Alive kaputt. Ausnahme 204: dort fehlt
    // die Laengenangabe und getString() wuerde bis zum Verbindungsende warten.
    if (code > 0 && code != 204 && api.getSize() != 0) {
      String response = api.getString();
      if (body) *body = response;
    }
    String retryAfter = api.header("Retry-After");
    api.end();

    if (code == 401) {
      accessToken = "";
      continue;
    }
    if (code == 429) backoffUntil = millis() + max(5L, retryAfter.toInt()) * 1000;
    // Alte Keep-Alive-Verbindung vom Server geschlossen: einmal neu verbinden.
    // Nach einem Timeout nicht, sonst wuerde evtl. doppelt gesprungen.
    if (code < 0 && code != HTTPC_ERROR_READ_TIMEOUT) {
      apiClient.stop();
      continue;
    }
    break;
  }
  if (code < 0) apiClient.stop();
  return code;
}

// Liest genau len Bytes. Bricht erst ab, wenn 8 s lang nichts mehr ankommt.
static bool readFully(NetworkClient &in, uint8_t *buf, size_t len) {
  uint32_t lastData = millis();
  while (len > 0) {
    int n = in.available() > 0 ? in.read(buf, len) : 0;
    if (n > 0) {
      buf += n;
      len -= n;
      lastData = millis();
    } else if (!in.connected() || millis() - lastData > 8000) {
      return false;
    } else {
      delay(5);
    }
  }
  return true;
}

static size_t freeRam() { return heap_caps_get_free_size(MALLOC_CAP_8BIT); }

// Liest das Bild stueckweise; nullptr bei Speichermangel oder Abbruch.
static CoverData *downloadCover(NetworkClient &in, size_t len) {
  static uint32_t block[256];  // 1 KB, teilt CoverData::CHUNK ganzzahlig
  std::unique_ptr<CoverData> c(new (std::nothrow) CoverData());
  if (!c) return nullptr;
  while (c->len < len) {
    size_t n = min(len - c->len, sizeof block);
    const char *error = nullptr;
    if (!readFully(in, (uint8_t *)block, n)) error = "Abbruch";
    else if (freeRam() < HEAP_RESERVE || !c->append(block, n)) error = "zu wenig RAM";
    if (error) {
      Serial.printf("Cover-Fehler: %s nach %u von %u Bytes, RAM frei %u\n", error,
                    (unsigned)c->len, (unsigned)len, (unsigned)freeRam());
      return nullptr;
    }
  }
  return c.release();
}

static void loadCover(const String &url) {
  if (url == coverUrl) return;
  if (!url.length()) {
    coverUrl = "";
    publishCover(nullptr);
    return;
  }
  // Die Anzeige gibt ihr altes Cover frei, das kostet sonst bis zu 20 KB.
  coverRelease = true;
  for (int i = 0; i < 100 && coverRelease; i++) vTaskDelay(pdMS_TO_TICKS(10));
  api.end();
  apiClient.stop();  // RAM fuer die zweite TLS-Verbindung freimachen

  NetworkClientSecure client;
  client.useBuiltinCACertBundle();
  HTTPClient http;
  if (!http.begin(client, url)) return;
  http.setTimeout(8000);
  int code = http.GET();
  int len = http.getSize();
  Serial.printf("Cover: HTTP %d, %d Bytes, RAM frei %u (Block %u)\n", code, len,
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT), (unsigned)ESP.getMaxAllocHeap());
  CoverData *cover = code == 200 && len > 0 ? downloadCover(http.getStream(), len) : nullptr;
  // Nach drei Fehlversuchen den Platzhalter zeigen, statt endlos neu zu laden.
  static int failures = 0;
  if (!cover) failures++;
  if (cover || failures >= 3) {
    failures = 0;
    coverUrl = url;
    publishCover(cover);
  }
  http.end();
}

// Bevorzugt das kleinste Bild, das sicher groesser als die Anzeige ist.
static String pickCover(JsonArrayConst images) {
  String best;
  int bestDiff = INT_MAX;
  for (JsonObjectConst img : images) {
    int diff = abs((img["width"] | 640) - (SPLIT_SCREEN ? 640 : 300));
    if (diff < bestDiff) {
      bestDiff = diff;
      best = img["url"] | "";
    }
  }
  return best;
}

static void poll() {
  String body;
  int code = request("GET", String(API) + "?additional_types=episode", &body);
  static int lastCode = 0;
  if (code != lastCode) {
    lastCode = code;
    Serial.printf("Abfrage: HTTP %d, %u Bytes, RAM frei %u (Block %u)\n", code, body.length(),
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT), (unsigned)ESP.getMaxAllocHeap());
  }
  if (code == 204) {
    curKey = "";
    setStatus(Status::Idle);
    loadCover("");
    return;
  }
  if (code != 200) {
    if (code == 0) return;  // Status wurde schon beim Token gesetzt
    Serial.printf("Abfrage-Fehler: HTTP %d\n", code);
    if (code != 429) setError("Spotify", code, &apiClient);
    return;
  }

  JsonDocument filter;
  filter["is_playing"] = true;
  filter["progress_ms"] = true;
  JsonObject fi = filter["item"].to<JsonObject>();
  fi["id"] = true;
  fi["name"] = true;
  fi["duration_ms"] = true;
  fi["artists"][0]["name"] = true;
  fi["album"]["images"] = true;
  fi["album"]["name"] = true;
  fi["images"] = true;
  fi["show"]["name"] = true;
  fi["show"]["images"] = true;

  JsonDocument doc;
  if (deserializeJson(doc, body, DeserializationOption::Filter(filter))) {
    setError("Antwort", body.length(), nullptr);
    return;
  }
  body = String();

  JsonObjectConst item = doc["item"];
  if (item.isNull()) {  // z.B. Werbung
    Serial.println("Antwort ohne Titel");
    curKey = "";
    setStatus(Status::Idle);
    loadCover("");
    return;
  }

  String artist;
  for (JsonObjectConst a : item["artists"].as<JsonArrayConst>()) {
    if (artist.length()) artist += ", ";
    artist += a["name"] | "";
  }
  if (!artist.length()) artist = item["show"]["name"] | "";

  curTitle = item["name"] | "";
  curArtist = item["artists"][0]["name"] | "";  // Podcasts: leer, keine Lyrics
  curAlbum = item["album"]["name"] | "";
  curDurationMs = item["duration_ms"] | 0;
  curKey = item["id"] | "";
  if (!curKey.length()) curKey = curTitle + "|" + artist;  // lokale Dateien haben keine ID

  {
    Lock l;
    shared.status = Status::Active;
    shared.title = item["name"] | "";
    shared.artist = artist;
    shared.playing = doc["is_playing"] | false;
    shared.progressMs = doc["progress_ms"] | 0;
    shared.durationMs = item["duration_ms"] | 0;
    shared.fetchedAt = millis();
    sharedVersion++;
  }

  JsonArrayConst images = item["album"]["images"];
  if (!images.size()) images = item["images"];
  if (!images.size()) images = item["show"]["images"];
  loadCover(pickCover(images));
}

// "[01:02.34][02:10.00] Text" -> eine Zeile je Zeitstempel, nach Zeit sortiert
static void parseSynced(const char *s, Lyrics &out) {
  std::vector<std::pair<uint32_t, String>> lines;
  while (*s) {
    const char *end = strchr(s, '\n');
    if (!end) end = s + strlen(s);
    std::vector<uint32_t> stamps;
    const char *p = s;
    while (*p == '[') {
      const char *q = p + 1;
      uint32_t minutes = 0, seconds = 0, fraction = 0, digits = 0;
      while (isdigit((unsigned char)*q)) minutes = minutes * 10 + (*q++ - '0');
      if (*q++ != ':') break;
      while (isdigit((unsigned char)*q)) seconds = seconds * 10 + (*q++ - '0');
      if (*q == '.' || *q == ':')
        for (q++; isdigit((unsigned char)*q); q++)
          if (digits < 3) fraction = fraction * 10 + (*q - '0'), digits++;
      if (*q != ']') break;
      while (digits++ < 3) fraction *= 10;
      stamps.push_back((minutes * 60 + seconds) * 1000 + fraction);
      p = q + 1;
    }
    if (!stamps.empty()) {
      String text(p, end - p);
      text.trim();
      for (uint32_t t : stamps) lines.emplace_back(t, text);
    }
    s = *end ? end + 1 : end;
  }
  std::stable_sort(lines.begin(), lines.end(),
                   [](const auto &a, const auto &b) { return a.first < b.first; });
  for (auto &l : lines) {
    out.timesMs.push_back(l.first);
    out.lines.push_back(l.second);
  }
}

static void splitLines(const char *s, Lyrics &out) {
  while (*s) {
    const char *end = strchr(s, '\n');
    if (!end) end = s + strlen(s);
    String text(s, end - s);
    text.trim();
    out.lines.push_back(text);
    s = *end ? end + 1 : end;
  }
  while (!out.lines.empty() && !out.lines.back().length()) out.lines.pop_back();
}

// "Song - Remastered 2011" oder "Song (feat. X)" -> "Song"
static String baseTitle(const String &title) {
  int cut = title.length();
  for (const char *marker : {" - ", " (", " ["}) {
    int i = title.indexOf(marker);
    if (i > 0 && i < cut) cut = i;
  }
  return title.substring(0, cut);
}

// lrclib.net: erst mit Album, dann ohne (Alben heissen dort oft anders),
// zuletzt ohne Zusaetze wie "Remastered" im Titel.
static void fetchLyrics(Lyrics &out) {
  out.kind = Lyrics::Failed;
  if (!curArtist.length() || !curTitle.length()) {
    out.kind = Lyrics::NotFound;
    return;
  }
  api.end();
  apiClient.stop();  // RAM fuer die zweite TLS-Verbindung freimachen

  NetworkClientSecure client;
  client.useBuiltinCACertBundle();
  HTTPClient http;
  http.setReuse(true);
  http.setTimeout(8000);
  http.setUserAgent("spotify-display/1.0");
  String start = "https://lrclib.net/api/get?artist_name=" + urlEncode(curArtist) + "&track_name=";
  String duration = "&duration=" + String((curDurationMs + 500) / 1000);
  String shortTitle = baseTitle(curTitle);
  String urls[3];
  int count = 0;
  if (curAlbum.length())
    urls[count++] = start + urlEncode(curTitle) + duration + "&album_name=" + urlEncode(curAlbum);
  urls[count++] = start + urlEncode(curTitle) + duration;
  if (shortTitle != curTitle) urls[count++] = start + urlEncode(shortTitle) + duration;

  String body;
  int code = 0;
  for (int attempt = 0; attempt < count; attempt++) {
    if (!http.begin(client, urls[attempt])) break;
    code = http.GET();
    String response = code > 0 ? http.getString() : String();
    http.end();
    if (code != 404) {
      if (code == 200) body = response;
      break;
    }
  }
  Serial.printf("Lyrics: HTTP %d, %u Bytes, %d Versuche\n", code, body.length(), count);
  if (code == 404) out.kind = Lyrics::NotFound;
  if (code != 200) return;

  JsonDocument filter;
  filter["instrumental"] = true;
  filter["syncedLyrics"] = true;
  filter["plainLyrics"] = true;
  JsonDocument doc;
  if (deserializeJson(doc, body, DeserializationOption::Filter(filter))) return;
  body = String();

  if (doc["instrumental"] | false) {
    out.kind = Lyrics::Instrumental;
    return;
  }
  parseSynced(doc["syncedLyrics"] | "", out);
  if (!out.lines.empty()) {
    out.kind = Lyrics::Synced;
    return;
  }
  splitLines(doc["plainLyrics"] | "", out);
  out.kind = out.lines.empty() ? Lyrics::NotFound : Lyrics::Plain;
}

static void updateLyrics() {
  if (!lyricsWanted || curKey == lyricsKey) return;
  lyricsKey = curKey;
  auto lyrics = std::make_shared<Lyrics>();
  if (curKey.length()) {
    publishLyrics(std::make_shared<Lyrics>());  // "wird geladen"
    fetchLyrics(*lyrics);
  } else {
    lyrics->kind = Lyrics::NotFound;
  }
  lyricsKind = lyrics->kind;
  publishLyrics(lyrics);
}

// Wetter, Stundenplan, Fussball und Kalender: nur laden, solange die Ansicht offen ist
static void updateExtras() {
  bool loadWeather = weatherWanted && weatherDue();
  bool loadTimetable = timetableWanted && timetableDue();
  bool loadFootball = footballWanted && footballDue();
  bool loadCalendar = calendarWanted && calendarDue();
  if (!loadWeather && !loadTimetable && !loadFootball && !loadCalendar) return;
  api.end();
  apiClient.stop();  // RAM fuer die zweite TLS-Verbindung freimachen
  if (loadWeather) weatherFetch();
  if (loadTimetable) timetableFetch();
  if (loadFootball) footballFetch();
  if (loadCalendar) calendarFetch();
}

static void run(Command c) {
  bool playing;
  {
    Lock l;
    playing = shared.playing && shared.status == Status::Active;
  }
  int code = 0;
  switch (c) {
    case Command::Next: code = request("POST", String(API) + "/next", nullptr); break;
    case Command::Previous: code = request("POST", String(API) + "/previous", nullptr); break;
    case Command::TogglePlay:
      code = request("PUT", String(API) + (playing ? "/pause" : "/play"), nullptr);
      break;
    default: return;
  }
  if (code >= 200 && code < 300) {
    if (c == Command::TogglePlay) {  // sofort anzeigen, nicht auf die Abfrage warten
      Lock l;
      uint32_t now = millis();
      if (playing) shared.progressMs += now - shared.fetchedAt;
      shared.fetchedAt = now;
      shared.playing = !playing;
      sharedVersion++;
    }
    return;
  }
  Serial.printf("Befehl-Fehler: HTTP %d\n", code);
  if (code == 404) setNotice("Kein aktives Gerät");
  else if (code == 403) setNotice("Nicht möglich");
  else if (code == 429) setNotice("Zu viele Anfragen");
  else setNotice("Fehler");
}

static void networkTask(void *) {
  apiClient.useBuiltinCACertBundle();
  WiFi.mode(WIFI_STA);
  WiFi.setHostname("spotify-display");
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  WiFi.begin(ssid.c_str(), pass.c_str());

  uint32_t nextPoll = 0;
  uint32_t lastBegin = millis();
  int quickPolls = 0;  // nach einem Sprung kurz haeufiger abfragen
  bool online = false;
  int failures = 0;  // Abfragen in Folge ohne Antwort
  uint32_t failingSince = 0;

  for (;;) {
    if (otaRunning()) {
      api.end();
      apiClient.stop();
      vTaskDelay(pdMS_TO_TICKS(500));
      continue;
    }
    if (WiFi.status() != WL_CONNECTED) {
      online = false;
      setStatus(Status::WifiConnecting);
      if (millis() - lastBegin > 20000) {
        WiFi.disconnect();
        WiFi.begin(ssid.c_str(), pass.c_str());
        lastBegin = millis();
      }
      xQueueReset(commands);  // keine alten Tastendruecke nachholen
      vTaskDelay(pdMS_TO_TICKS(200));
      continue;
    }
    if (!online) {
      online = true;
      lastBegin = millis();
      Serial.println("WLAN verbunden");
      apiClient.stop();
      setStatus(Status::Connecting);
      nextPoll = millis();
    }

    int32_t wait = (int32_t)(nextPoll - millis());
    Command c;
    if (xQueueReceive(commands, &c, pdMS_TO_TICKS(constrain(wait, 0, 500))) == pdTRUE) {
      if (c == Command::ShowLyrics || c == Command::HideLyrics) {
        lyricsWanted = c == Command::ShowLyrics;
        if (!lyricsWanted) {
          // Freigeben: die vielen kleinen Zeilen zerstueckeln den Speicher so, dass
          // fuer TLS-Verbindungen (17 KB am Stueck) kaum noch Platz ist.
          lyricsKey = "";
          lyricsKind = Lyrics::Loading;
          publishLyrics(nullptr);
        }
        if (lyricsWanted && lyricsKind == Lyrics::Failed) lyricsKey = "";  // neuer Versuch
        updateLyrics();
        continue;
      }
      if (c >= Command::ShowWeather) {
        if (c == Command::ShowWeather || c == Command::HideWeather) weatherWanted = c == Command::ShowWeather;
        else if (c == Command::ShowTimetable || c == Command::HideTimetable) timetableWanted = c == Command::ShowTimetable;
        else if (c == Command::ShowFootball || c == Command::HideFootball) footballWanted = c == Command::ShowFootball;
        else calendarWanted = c == Command::ShowCalendar;
        // Beim Durchwischen nicht laden, wenn schon das naechste Kommando wartet
        if (!spotifyCommandWaiting()) updateExtras();
        continue;
      }
      if ((int32_t)(backoffUntil - millis()) > 0) {
        setNotice("Zu viele Anfragen");
        continue;
      }
      run(c);
      nextPoll = millis() + (c == Command::TogglePlay ? 1000 : 400);
      quickPolls = 2;
      continue;
    }
    if ((int32_t)(nextPoll - millis()) > 0) continue;
    if ((int32_t)(backoffUntil - millis()) > 0) {
      nextPoll = backoffUntil;
      continue;
    }

    poll();
    updateLyrics();
    updateExtras();

    PlayerState s;
    {
      Lock l;
      s = shared;
    }
    if (s.status != Status::Error) {
      failures = 0;
    } else {
      if (failures++ == 0) failingSince = millis();
      if (millis() - failingSince > 10 * 60 * 1000) ESP.restart();
      if (failures % 5 == 0) {  // Speicher freigeben und WLAN neu aufbauen
        coverRelease = true;
        WiFi.disconnect();
        WiFi.begin(ssid.c_str(), pass.c_str());
        lastBegin = millis();
        vTaskDelay(pdMS_TO_TICKS(500));
        continue;
      }
    }
    uint32_t interval = POLL_IDLE_MS;
    if (s.status == Status::AuthFailed) {
      interval = 60000;
    } else if (s.status == Status::Active && s.playing) {
      interval = POLL_PLAYING_MS;
      uint32_t left = s.durationMs > s.progressMs ? s.durationMs - s.progressMs : 0;
      interval = min(interval, left + 500);  // Titelwechsel zuegig zeigen
    }
    if (quickPolls > 0) {
      quickPolls--;
      interval = min<uint32_t>(interval, 1000);
    }
    // dort wird Seite fuer Seite geladen
    if ((footballWanted && footballDue()) || (calendarWanted && calendarDue())) interval = 300;
    nextPoll = millis() + interval;
  }
}

void spotifyBegin() {
  mutex = xSemaphoreCreateMutex();
  weatherBegin();
  timetableBegin();
  footballBegin();
  calendarBegin();
  commands = xQueueCreate(8, sizeof(Command));
  loadConfig();
  if (!ssid.length() || !clientId.length() || !refreshToken.length()) {
    setStatus(Status::NeedSetup);
    return;
  }
  xTaskCreate(networkTask, "spotify", 12288, nullptr, 1, nullptr);
}
