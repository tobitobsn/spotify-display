#include "calendar_parse.h"
#include <algorithm>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const size_t MAX_LINE = 1024;  // laengere Zeilen (Beschreibungen) abschneiden
static const size_t MAX_FOUND = 400;
static const int32_t DAY = 86400;

// ---------- Datum ----------

static int32_t floorDiv(int32_t a, int32_t b) { return a / b - (a % b < 0); }
static int weekdayOf(int32_t day) { return ((day + 3) % 7 + 7) % 7; }  // 0 = Montag

static int32_t daysFrom(int y, int m, int d) {
  y -= m <= 2;
  int32_t era = floorDiv(y, 400);
  int32_t yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

static void dateOf(int32_t day, int &y, int &m, int &d) {
  day += 719468;
  int32_t era = floorDiv(day, 146097);
  int32_t doe = day - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  int32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
  d = doy - (153 * mp + 2) / 5 + 1;
  m = mp < 10 ? mp + 3 : mp - 9;
  y = yoe + era * 400 + (m <= 2);
}

static int monthLength(int y, int m) {
  return m == 12 ? 31 : daysFrom(y, m + 1, 1) - daysFrom(y, m, 1);
}

// n-ter Wochentag des Monats (negativ: vom Ende); -1 = gibt es nicht
static int32_t nthWeekday(int y, int m, int weekday, int n) {
  int32_t first = daysFrom(y, m, 1), last = first + monthLength(y, m) - 1, day;
  if (n > 0) day = first + (weekday - weekdayOf(first) + 7) % 7 + (n - 1) * 7;
  else day = last - (weekdayOf(last) - weekday + 7) % 7 + (n + 1) * 7;
  return day < first || day > last ? -1 : day;
}

// "-1SU" -> Wochentag und Nummer (0 = jeder)
static bool parseWeekday(const std::string &s, int &weekday, int &nth) {
  static const char *names = "MOTUWETHFRSASU";
  if (s.size() < 2) return false;
  nth = s.size() > 2 ? atoi(s.c_str()) : 0;
  for (int i = 0; i < 7; i++)
    if (!strncmp(names + i * 2, s.c_str() + s.size() - 2, 2)) {
      weekday = i;
      return true;
    }
  return false;
}

static uint32_t hash(const std::string &s) {
  uint32_t h = 2166136261u;
  for (unsigned char c : s) h = (h ^ c) * 16777619u;
  return h;
}

// Wert aus "A=1;B=2"; leer = fehlt
static std::string field(const std::string &s, const char *name) {
  size_t n = strlen(name);
  for (size_t p = 0; p < s.size();) {
    size_t end = s.find(';', p);
    if (end == std::string::npos) end = s.size();
    if (end - p > n && s[p + n] == '=' && !s.compare(p, n, name)) return s.substr(p + n + 1, end - p - n - 1);
    p = end + 1;
  }
  return std::string();
}

static std::vector<std::string> split(const std::string &s) {
  std::vector<std::string> out;
  for (size_t p = 0; p < s.size();) {
    size_t end = s.find(',', p);
    if (end == std::string::npos) end = s.size();
    out.push_back(s.substr(p, end - p));
    p = end + 1;
  }
  return out;
}

static std::vector<int> numbers(const std::string &s) {
  std::vector<int> out;
  for (const std::string &part : split(s)) out.push_back(atoi(part.c_str()));
  return out;
}

// "P1DT2H30M" in Sekunden
static int32_t parseDuration(const char *s) {
  int32_t total = 0, n = 0;
  if (*s == '-') return 0;
  for (; *s; s++) {
    if (*s >= '0' && *s <= '9') {
      if (n < 100000) n = n * 10 + *s - '0';
      continue;
    }
    int32_t unit = *s == 'W' ? 7 * DAY : *s == 'D' ? DAY : *s == 'H' ? 3600 : *s == 'M' ? 60 : *s == 'S' ? 1 : 0;
    if (unit) total += std::min<int64_t>((int64_t)n * unit, 3660 * (int64_t)DAY);
    if (total > 3660 * DAY) total = 3660 * DAY;
    n = 0;
  }
  return total;
}

static int parseOffset(const char *s) {  // "+0130"
  int hours = 0, minutes = 0;
  if (sscanf(s + 1, "%2d%2d", &hours, &minutes) < 1) return 0;
  return (hours * 60 + minutes) * (*s == '-' ? -60 : 60);
}

static std::string unescape(const char *s) {
  std::string out;
  for (; *s; s++) {
    if (*s == '\\' && s[1]) {
      s++;
      out += *s == 'n' || *s == 'N' ? ' ' : *s;
    } else {
      out += *s == '\t' ? ' ' : *s;
    }
  }
  return out;
}

// ---------- Zeilen ----------

// Eine Zeile, die mit Leerzeichen beginnt, setzt die vorige fort.
void CalendarReader::feed(const uint8_t *data, size_t len) {
  for (size_t i = 0; i < len; i++) {
    char c = data[i];
    if (lineEnd) {
      lineEnd = false;
      if (c == ' ' || c == '\t') continue;
      onLine();
      line.clear();
    }
    if (c == '\n') lineEnd = true;
    else if (c != '\r' && c && line.size() < MAX_LINE) line += c;
  }
}

CalendarReader::Moment CalendarReader::parseMoment(const char *params, const char *value) const {
  Moment t;
  int y, m, d, h = 0, mi = 0, s = 0;
  if (sscanf(value, "%4d%2d%2d", &y, &m, &d) != 3 || y < 1900 || y > 2200 || m < 1 || m > 12 || d < 1 || d > 31) return t;
  t.valid = true;
  t.day = daysFrom(y, m, d);
  if (strlen(value) < 15 || value[8] != 'T') {
    t.allDay = true;
    return t;
  }
  sscanf(value + 9, "%2d%2d%2d", &h, &mi, &s);
  t.second = h * 3600 + mi * 60 + s;
  t.utc = value[15] == 'Z';
  std::string id = field(params, "TZID");
  if (id.size() > 1 && id[0] == '"') id = id.substr(1, id.size() - 2);
  for (size_t i = 0; i < zones.size() && id.size(); i++)
    if (zones[i].id == id && !zones[i].changes.empty()) t.zone = i;
  return t;
}

uint32_t CalendarReader::toUnix(const Moment &m) const {
  int64_t wall = (int64_t)m.day * DAY + m.second;
  if (m.utc) return wall < 0 ? 0 : wall;
  int y, mo, d;
  dateOf(m.day, y, mo, d);
  if (m.zone < 0 || m.allDay) {
    struct tm t = {};
    t.tm_year = y - 1900;
    t.tm_mon = mo - 1;
    t.tm_mday = d;
    t.tm_hour = m.second / 3600;
    t.tm_min = m.second / 60 % 60;
    t.tm_sec = m.second % 60;
    t.tm_isdst = -1;
    time_t u = mktime(&t);
    return u < 0 ? 0 : u;
  }
  // Der juengste Wechsel vor dem Zeitpunkt bestimmt den Abstand zu UTC
  const std::vector<Change> &changes = zones[m.zone].changes;
  int offset = changes[0].offset;
  int64_t best = INT64_MIN;
  for (const Change &c : changes)
    for (int year = y - 1; year <= y; year++) {
      int32_t day = c.weekday < 0 ? c.day : nthWeekday(year, c.month, c.weekday, c.nth);
      int64_t at = (int64_t)day * DAY + c.second;
      if (day < c.day || at > wall || at <= best) continue;
      best = at;
      offset = c.offset;
    }
  wall -= offset;
  return wall < 0 ? 0 : wall;
}

void CalendarReader::onLine() {
  // NAME;PARAMETER:WERT, Doppelpunkte in Anfuehrungszeichen zaehlen nicht
  size_t colon = 0;
  bool quoted = false;
  while (colon < line.size() && (quoted || line[colon] != ':')) quoted ^= line[colon++] == '"';
  if (colon >= line.size()) return;
  size_t semicolon = std::min(line.find(';'), colon);
  std::string name = line.substr(0, semicolon);
  std::string params = semicolon < colon ? line.substr(semicolon + 1, colon - semicolon - 1) : std::string();
  const char *value = line.c_str() + colon + 1;

  if (name == "BEGIN") {
    std::string what = value;
    if (what == "VEVENT" && !inEvent && !ignored) {
      inEvent = true;
      entry = Entry();
    } else if (what == "VTIMEZONE" && !inEvent && !ignored) {
      inZone = true;
      zones.push_back(Zone());
    } else if (inZone && (what == "STANDARD" || what == "DAYLIGHT")) {
      change = Change();
    } else if (what != "VCALENDAR") {
      ignored++;
    }
    return;
  }
  if (name == "END") {
    std::string what = value;
    if (what == "VCALENDAR") ended = true;
    else if (ignored) ignored--;
    else if (what == "VEVENT") {
      if (inEvent) onEntry();
      inEvent = false;
    } else if (what == "VTIMEZONE") inZone = false;
    else if (inZone) zones.back().changes.push_back(change);
    return;
  }
  if (ignored) return;

  if (inZone) {
    if (name == "TZID") zones.back().id = value;
    else if (name == "TZOFFSETTO") change.offset = parseOffset(value);
    else if (name == "DTSTART") {
      Moment m = parseMoment("", value);
      change.day = m.day;
      change.second = m.second;
    } else if (name == "RRULE") {
      int month = atoi(field(value, "BYMONTH").c_str()), weekday, nth;
      if (month >= 1 && month <= 12 && parseWeekday(field(value, "BYDAY"), weekday, nth) && nth) {
        change.month = month;
        change.weekday = weekday;
        change.nth = nth;
      }
    }
    return;
  }
  if (!inEvent) return;
  if (name == "DTSTART") entry.start = parseMoment(params.c_str(), value);
  else if (name == "DTEND") entry.end = parseMoment(params.c_str(), value);
  else if (name == "DURATION") entry.duration = parseDuration(value);
  else if (name == "RECURRENCE-ID") entry.recurrence = parseMoment(params.c_str(), value);
  else if (name == "RRULE") entry.rule = value;
  else if (name == "UID") entry.uid = value;
  else if (name == "SUMMARY") entry.title = unescape(value);
  else if (name == "STATUS") entry.cancelled = !strcmp(value, "CANCELLED");
  else if (name == "EXDATE") {
    for (const std::string &part : split(value)) {
      Moment m = parseMoment(params.c_str(), part.c_str());
      if (m.valid) entry.except.push_back(m);
    }
  }
}

// ---------- Termine ----------

void CalendarReader::add(uint32_t start, uint32_t end, uint32_t uid, uint32_t original, bool override) {
  if (start >= to || (end > start ? end <= from : start < from) || found.size() >= MAX_FOUND) return;
  Found f;
  f.event.start = start;
  f.event.end = end;
  f.event.allDay = entry.start.allDay;
  f.event.title = entry.title;
  f.uid = uid;
  f.original = original;
  f.override = override;
  found.push_back(f);
}

void CalendarReader::onEntry() {
  if (!entry.start.valid) return;
  uint32_t uid = hash(entry.uid), start = toUnix(entry.start);
  // Dauer in Ortszeit, damit ganztaegige Termine auch bei der Zeitumstellung stimmen
  int32_t duration = entry.duration;
  if (entry.end.valid) {
    if (entry.start.allDay) duration = (int32_t)std::min<int64_t>((int64_t)(entry.end.day - entry.start.day) * DAY, 3660 * (int64_t)DAY);
    else duration = (int32_t)std::min<int64_t>((int64_t)toUnix(entry.end) - start, 3660 * (int64_t)DAY);
  } else if (duration < 0) {
    duration = entry.start.allDay ? DAY : 0;
  }
  if (duration < 0) duration = 0;

  if (entry.recurrence.valid) {
    uint32_t original = toUnix(entry.recurrence);
    replaced.push_back({uid, original});
    if (entry.cancelled) return;
    entry.rule.clear();
  }
  if (entry.cancelled) return;
  for (const Moment &m : entry.except) {
    Moment t = m;
    if (m.allDay && !entry.start.allDay) {  // nur das Datum angegeben: ganzer Tag entfaellt
      t = entry.start;
      t.day = m.day;
    }
    uint32_t at = toUnix(t);
    if (at + (uint32_t)duration + DAY > from && at < to) replaced.push_back({uid, at});
  }
  expand(uid, duration);
}

void CalendarReader::expand(uint32_t uid, int32_t duration) {
  auto emit = [&](int32_t day) {
    Moment m = entry.start;
    m.day = day;
    uint32_t start = toUnix(m), end = start + duration;
    if (m.allDay) {
      m.day += duration / DAY;
      end = toUnix(m);
    }
    if (entry.recurrence.valid) add(start, end, uid, 0, true);
    else add(start, end, uid, start, false);
  };
  const std::string &rule = entry.rule;
  std::string freq = field(rule, "FREQ");
  if (freq != "DAILY" && freq != "WEEKLY" && freq != "MONTHLY" && freq != "YEARLY") {
    emit(entry.start.day);
    return;
  }

  const int32_t first = entry.start.day;
  const int interval = std::min(std::max(1, atoi(field(rule, "INTERVAL").c_str())), 1000);
  const int limit = atoi(field(rule, "COUNT").c_str());  // 0 = unbegrenzt
  std::string untilText = field(rule, "UNTIL");
  Moment until = parseMoment("", untilText.c_str());
  uint32_t untilUnix = until.valid ? toUnix(until) : 0;
  std::vector<int> months = numbers(field(rule, "BYMONTH")), monthDays = numbers(field(rule, "BYMONTHDAY"));
  std::vector<int> positions = numbers(field(rule, "BYSETPOS"));
  std::vector<std::pair<int, int>> weekdays;  // Wochentag, Nummer
  for (const std::string &part : split(field(rule, "BYDAY"))) {
    int weekday, nth;
    if (parseWeekday(part, weekday, nth)) weekdays.push_back({weekday, nth});
  }
  int weekStart = 0, unused;
  parseWeekday(field(rule, "WKST"), weekStart, unused);

  int y, m, d;
  dateOf(first, y, m, d);
  const int32_t week = first - (weekdayOf(first) - weekStart + 7) % 7;
  // Fenster in Tagen, mit Reserve fuer Dauer und Zeitzonen
  const int32_t low = (int32_t)(from / DAY) - duration / DAY - 2, high = to / DAY + 2;
  auto hasMonth = [&](int month) {
    return months.empty() || std::find(months.begin(), months.end(), month) != months.end();
  };
  auto hasWeekday = [&](int32_t day) {
    if (weekdays.empty()) return true;
    for (auto &w : weekdays)
      if (w.first == weekdayOf(day)) return true;
    return false;
  };
  auto monthCandidates = [&](int year, int month, std::vector<int32_t> &days) {
    int length = monthLength(year, month);
    int32_t start = daysFrom(year, month, 1);
    if (!monthDays.empty()) {
      for (int n : monthDays) {
        if (n < 0) n += length + 1;
        if (n >= 1 && n <= length && hasWeekday(start + n - 1)) days.push_back(start + n - 1);
      }
    } else if (!weekdays.empty()) {
      for (auto &w : weekdays) {
        if (w.second) {
          int32_t day = nthWeekday(year, month, w.first, w.second);
          if (day >= 0) days.push_back(day);
        } else {
          for (int n = 1; n <= 5; n++) {
            int32_t day = nthWeekday(year, month, w.first, n);
            if (day >= 0) days.push_back(day);
          }
        }
      }
    } else if (d <= length) {
      days.push_back(start + d - 1);
    }
  };

  // Ohne COUNT muss nicht ab dem ersten Termin gezaehlt werden
  int64_t period = 0;
  if (!limit && low > first) {
    int32_t gap = low - first;
    int32_t longest = freq == "DAILY" ? 1 : freq == "WEEKLY" ? 7 : freq == "MONTHLY" ? 31 : 366;
    period = std::max<int32_t>(0, gap / longest / interval - 1);
  }
  int count = 0;
  std::vector<int32_t> days;
  for (int steps = 0; steps < 20000; steps++, period++) {
    days.clear();
    int64_t step = period * interval;
    int32_t begin;  // fruehester moeglicher Tag dieser Runde
    if (freq == "DAILY") {
      begin = first + step;
      int cy, cm, cd;
      dateOf(begin, cy, cm, cd);
      bool dayOk = monthDays.empty();
      for (int n : monthDays) dayOk |= n == cd || n + monthLength(cy, cm) + 1 == cd;
      if (hasMonth(cm) && hasWeekday(begin) && dayOk) days.push_back(begin);
    } else if (freq == "WEEKLY") {
      begin = week + step * 7;
      for (int32_t day = begin; day < begin + 7; day++) {
        int cy, cm, cd;
        dateOf(day, cy, cm, cd);
        if (hasMonth(cm) && (weekdays.empty() ? weekdayOf(day) == weekdayOf(first) : hasWeekday(day))) days.push_back(day);
      }
    } else if (freq == "MONTHLY") {
      int64_t index = (int64_t)y * 12 + m - 1 + step;
      if (index / 12 > 2200) return;
      begin = daysFrom(index / 12, index % 12 + 1, 1);
      if (hasMonth(index % 12 + 1)) monthCandidates(index / 12, index % 12 + 1, days);
    } else {
      if (y + step > 2200) return;
      int year = y + step;
      begin = daysFrom(year, 1, 1);
      if (!months.empty()) {
        for (int month : months)
          if (month >= 1 && month <= 12) monthCandidates(year, month, days);
      } else if (monthDays.empty() && !weekdays.empty()) {
        for (int month = 1; month <= 12; month++) monthCandidates(year, month, days);
      } else {
        monthCandidates(year, m, days);
      }
    }
    if (begin > high) return;
    std::sort(days.begin(), days.end());
    days.erase(std::unique(days.begin(), days.end()), days.end());
    if (!positions.empty()) {
      std::vector<int32_t> chosen;
      for (int p : positions) {
        int index = p > 0 ? p - 1 : (int)days.size() + p;
        if (p && index >= 0 && index < (int)days.size()) chosen.push_back(days[index]);
      }
      std::sort(chosen.begin(), chosen.end());
      days = chosen;
    }
    for (int32_t day : days) {
      if (day < first) continue;
      if (limit && ++count > limit) return;
      if (until.valid) {
        if (until.allDay ? day > until.day : day > until.day + 1) return;
        if (!until.allDay && day >= until.day - 1) {
          Moment t = entry.start;
          t.day = day;
          if (toUnix(t) > untilUnix) return;
        }
      }
      if (day >= low && day <= high) emit(day);
    }
  }
}

std::vector<CalendarEvent> CalendarReader::finish() {
  if (lineEnd || line.size()) onLine();
  line.clear();
  lineEnd = false;
  std::vector<CalendarEvent> out;
  for (Found &f : found) {
    bool gone = false;  // verschobene oder abgesagte Termine einer Serie
    if (!f.override)
      for (const Key &k : replaced) gone |= k.uid == f.uid && k.original == f.original;
    if (!gone) out.push_back(f.event);
  }
  found.clear();
  std::stable_sort(out.begin(), out.end(), [](const CalendarEvent &a, const CalendarEvent &b) {
    return a.start != b.start ? a.start < b.start : a.allDay > b.allDay;
  });
  return out;
}
