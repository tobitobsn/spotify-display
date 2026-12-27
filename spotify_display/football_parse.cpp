#include "football_parse.h"
#include <ArduinoJson.h>
#include <stdlib.h>
#include <string.h>

static const size_t MAX_OBJECT = 8 * 1024;
static const uint32_t MAX_DURATION = 3 * 3600;  // mit Pause, Verlaengerung und Elfmeterschiessen

bool isRunning(const Match &m, uint32_t now) {
  return m.time && !m.finished && (m.live || (m.time <= now && now < m.time + MAX_DURATION));
}

void ObjectScanner::feed(const uint8_t *data, size_t len) {
  for (; len > 0; len--, data++) {
    char c = *data;
    if (depth == 0) {
      onOutside(c);
      matched = c == start[matched] ? matched + 1 : c == start[0];
      if (matched < start.size()) continue;
      object = start;
      matched = 0;
      depth = 1;
      inString = escaped = false;
      continue;
    }
    object += c;
    if (escaped) escaped = false;
    else if (inString && c == '\\') escaped = true;
    else if (c == '"') inString = !inString;
    else if (!inString && c == '{') depth++;
    else if (!inString && c == '}' && --depth == 0) onObject(object);
    if (object.size() > MAX_OBJECT) depth = 0;
  }
}

// Verfolgt "tabellenArt":"...", das vor den Eintraegen jeder Tabelle steht.
void TableReader::onOutside(char c) {
  static const char KEY[] = "\"tabellenArt\":\"";
  if (inKind) {
    if (c == '"') inKind = false;
    else if (kind.size() < 20) kind += c;
    return;
  }
  matched = c == KEY[matched] ? matched + 1 : c == KEY[0];
  if (matched == sizeof KEY - 1) {
    matched = 0;
    inKind = true;
    kind.clear();
  }
}

void TableReader::onObject(const std::string &json) {
  if (kind != "Gesamt") return;
  JsonDocument doc;
  if (deserializeJson(doc, json)) return;
  found++;
  const char *url = doc["homepageUrl"] | "";
  for (int i = 0; i < n; i++) {
    int games = doc["spiele"] | 0;
    if (!strstr(url, (std::string("/") + slugs[i] + "/").c_str())) continue;
    // Nach der Ligateilung gibt es mehrere Tabellen: die mit den meisten Spielen zaehlt.
    if (out[i].rank && games <= out[i].games) continue;
    out[i].rank = doc["rang"] | 0;
    out[i].trend = doc["tendenz"] | 0;
    out[i].points = doc["punkte"] | 0;
    out[i].games = games;
  }
}

static int goals(JsonVariantConst v) {
  const char *s = v | "";
  return *s >= '0' && *s <= '9' ? atoi(s) : -1;
}

void MatchReader::onObject(const std::string &object) {
  JsonDocument filter;
  for (const char *key : {"datum", "abgeschlossen", "abgesagt", "live", "heimName", "gastName", "heimTore",
                          "gastTore", "heimUrl", "bewerbBezeichnung", "heimLogoId", "gastLogoId"})
    filter[key] = true;
  JsonDocument doc;
  bool bad = (bool)deserializeJson(doc, object, DeserializationOption::Filter(filter));
  if (bad || !doc["heimName"].is<const char *>()) return;
  found++;

  Match m;
  m.time = doc["datum"].as<double>() / 1000;
  m.finished = doc["abgeschlossen"] | false;
  m.live = doc["live"] | false;
  m.home = strstr(doc["heimUrl"] | "", ("/" + slug + "/").c_str()) != nullptr;
  m.opponent = doc[m.home ? "gastName" : "heimName"] | "";
  m.crest = strtoul(std::string(doc[m.home ? "gastLogoId" : "heimLogoId"] | "").substr(0, 8).c_str(), nullptr, 16);
  m.own = goals(doc[m.home ? "heimTore" : "gastTore"]);
  m.other = goals(doc[m.home ? "gastTore" : "heimTore"]);
  // "ADMIRAL Bundesliga - Grunddurchgang" -> "Bundesliga"
  m.competition = doc["bewerbBezeichnung"] | "";
  size_t dash = m.competition.find(" - ");
  if (dash != std::string::npos) m.competition.resize(dash);
  for (const char *sponsor : {"ADMIRAL ", "UNIQA "})
    if (m.competition.compare(0, strlen(sponsor), sponsor) == 0) m.competition.erase(0, strlen(sponsor));
  if (m.competition == "Freundschaftsspiel") m.competition = "Testspiel";

  if (doc["abgesagt"] | false) return;
  if (m.finished) {
    if (m.time > result.last.time) result.last = m;
  } else if (m.live || m.time + MAX_DURATION > now) {
    if (!result.next.time || m.time < result.next.time) result.next = m;
  }
}
