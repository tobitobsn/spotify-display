#include "timetable_parse.h"
#include <ArduinoJson.h>
#include <algorithm>
#include <string.h>

// Kuerzt auf die Feldgroesse, ohne ein UTF-8-Zeichen zu zerschneiden.
static void copyText(char (&dst)[10], const char *src) {
  size_t n = strlen(src);
  if (n > sizeof dst - 1) {
    n = sizeof dst - 1;
    while (n > 0 && (src[n] & 0xC0) == 0x80) n--;
  }
  memcpy(dst, src, n);
  dst[n] = 0;
}

int parseTimetable(const char *json, size_t len, std::vector<Lesson> &out) {
  JsonDocument filter;
  filter["error"]["code"] = true;
  JsonObject f = filter["result"].add<JsonObject>();
  for (const char *key : {"date", "startTime", "endTime", "code"}) f[key] = true;
  f["su"][0]["name"] = true;
  f["ro"][0]["name"] = true;
  f["ro"][0]["orgid"] = true;
  f["te"][0]["orgid"] = true;
  JsonDocument doc;
  if (deserializeJson(doc, json, len, DeserializationOption::Filter(filter))) return 1;
  if (int code = doc["error"]["code"] | 0) return code;
  if (!doc["result"].is<JsonArray>()) return 1;

  for (JsonObjectConst l : doc["result"].as<JsonArrayConst>()) {
    Lesson lesson = {};
    lesson.date = l["date"] | 0;
    lesson.start = l["startTime"] | 0;
    lesson.end = l["endTime"] | 0;
    copyText(lesson.subject, l["su"][0]["name"] | "?");
    copyText(lesson.room, l["ro"][0]["name"] | "");
    const char *code = l["code"] | "";
    lesson.cancelled = !strcmp(code, "cancelled");
    lesson.changed = !strcmp(code, "irregular");
    for (JsonObjectConst t : l["te"].as<JsonArrayConst>()) lesson.changed |= (t["orgid"] | 0) != 0;
    lesson.roomChanged = (l["ro"][0]["orgid"] | 0) != 0;
    if (lesson.date) out.push_back(lesson);
  }
  return 0;
}

void tidyLessons(std::vector<Lesson> &lessons) {
  std::stable_sort(lessons.begin(), lessons.end(), [](const Lesson &a, const Lesson &b) {
    if (a.date != b.date) return a.date < b.date;
    if (a.start != b.start) return a.start < b.start;
    return a.cancelled < b.cancelled;
  });
  std::vector<Lesson> kept;
  for (const Lesson &l : lessons) {
    bool replaced = l.cancelled && std::any_of(lessons.begin(), lessons.end(), [&](const Lesson &o) {
      return !o.cancelled && o.date == l.date && o.start < l.end && o.end > l.start;
    });
    if (!replaced) kept.push_back(l);
  }
  lessons.swap(kept);
}

uint32_t nextSchoolDay(const std::vector<std::vector<Lesson>> &kids, uint32_t today, int now) {
  uint32_t best = 0;
  for (auto &lessons : kids)
    for (const Lesson &l : lessons) {
      if (l.cancelled || l.date < today || (l.date == today && l.end <= now)) continue;
      if (!best || l.date < best) best = l.date;
    }
  return best;
}
