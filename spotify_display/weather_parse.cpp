#include "weather_parse.h"
#include <deque>
#include <memory>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

static const uint32_t HOUR = 3600;

uint32_t parseIsoTime(const char *s) {
  int y, mo, d, h, mi, sec;
  if (sscanf(s, "%4d-%2d-%2dT%2d:%2d:%2d", &y, &mo, &d, &h, &mi, &sec) != 6) return 0;
  // Tage seit 1970 (gregorianisch, Jahr beginnt im Maerz)
  int yy = mo <= 2 ? y - 1 : y;
  int32_t days = 365 * yy + yy / 4 - yy / 100 + yy / 400 + (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 719469;
  int32_t offset = 0;
  const char *p = s + 19;
  while (*p == '.' || (*p >= '0' && *p <= '9')) p++;
  int oh, om;
  if ((*p == '+' || *p == '-') && sscanf(p + 1, "%2d:%2d", &oh, &om) == 2)
    offset = (oh * 60 + om) * (*p == '-' ? -60 : 60);
  return (uint32_t)days * 86400 + h * HOUR + mi * 60 + sec - offset;
}

uint32_t parseHttpDate(const char *s) {
  static const char *months = "JanFebMarAprMayJunJulAugSepOctNovDec";
  int d, y;
  char month[4], clock[9], iso[32];
  if (sscanf(s, "%*3s, %2d %3s %4d %8s", &d, month, &y, clock) != 4) return 0;
  const char *m = strstr(months, month);
  if (!m || strlen(month) != 3) return 0;
  snprintf(iso, sizeof iso, "%04d-%02d-%02dT%sZ", y, (int)(m - months) / 3 + 1, d, clock);
  return parseIsoTime(iso);
}

// ---------- gzip ----------

namespace {

struct Huffman {
  uint16_t count[16], symbol[288];

  void build(const uint8_t *lengths, int n) {
    memset(count, 0, sizeof count);
    for (int i = 0; i < n; i++) count[lengths[i]]++;
    count[0] = 0;
    uint16_t offsets[16] = {0};
    for (int i = 1; i < 15; i++) offsets[i + 1] = offsets[i] + count[i];
    for (int i = 0; i < n; i++)
      if (lengths[i]) symbol[offsets[lengths[i]]++] = i;
  }
};

class Inflater {
 public:
  Inflater(const uint8_t *data, size_t len, const std::function<void(const uint8_t *, size_t)> &sink)
      : in(data), end(data + len), sink(sink) {}

  bool run() {
    for (auto &c : window) {
      c.reset(new (std::nothrow) uint8_t[CHUNK]);
      if (!c) return false;
    }
    bool last;
    do {
      last = bits(1);
      int type = bits(2);
      if (type == 0) stored();
      else if (type == 1) fixed();
      else if (type == 2) dynamic();
      else ok = false;
    } while (ok && !last);
    if (ok && total % CHUNK) sink(window[(total / CHUNK) % CHUNKS].get(), total % CHUNK);
    return ok;
  }

  const uint8_t *position() const { return in; }
  uint32_t size() const { return total; }

 private:
  static const size_t CHUNK = 4096, CHUNKS = 8;
  const uint8_t *in, *end;
  const std::function<void(const uint8_t *, size_t)> &sink;
  std::unique_ptr<uint8_t[]> window[CHUNKS];
  uint32_t total = 0, buffer = 0;
  int available = 0;
  bool ok = true;
  Huffman literals, distances;

  uint32_t bits(int n) {
    while (available < n) {
      if (in >= end) {
        ok = false;
        return 0;
      }
      buffer |= (uint32_t)*in++ << available;
      available += 8;
    }
    uint32_t value = buffer & ((1u << n) - 1);
    buffer >>= n;
    available -= n;
    return value;
  }

  void put(uint8_t b) {
    uint8_t *chunk = window[(total / CHUNK) % CHUNKS].get();
    chunk[total % CHUNK] = b;
    if (++total % CHUNK == 0) sink(chunk, CHUNK);
  }

  int decode(const Huffman &h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len < 16 && ok; len++) {
      code |= bits(1);
      int count = h.count[len];
      if (code - count < first) return h.symbol[index + code - first];
      index += count;
      first = (first + count) << 1;
      code <<= 1;
    }
    ok = false;
    return 0;
  }

  void stored() {
    buffer = available = 0;
    if (end - in < 4) {
      ok = false;
      return;
    }
    size_t n = in[0] | in[1] << 8;
    in += 4;
    if ((size_t)(end - in) < n) ok = false;
    else while (n--) put(*in++);
  }

  void fixed() {
    uint8_t lengths[288];
    for (int i = 0; i < 288; i++) lengths[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
    literals.build(lengths, 288);
    memset(lengths, 5, 30);
    distances.build(lengths, 30);
    codes();
  }

  void dynamic() {
    static const uint8_t order[] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    int nlen = bits(5) + 257, ndist = bits(5) + 1, ncode = bits(4) + 4;
    uint8_t lengths[320] = {0};
    if (nlen > 286 || ndist > 30) ok = false;
    for (int i = 0; i < ncode; i++) lengths[order[i]] = bits(3);
    if (!ok) return;
    literals.build(lengths, 19);
    memset(lengths, 0, sizeof lengths);
    for (int i = 0; i < nlen + ndist && ok;) {
      int symbol = decode(literals);
      if (symbol < 16) {
        lengths[i++] = symbol;
        continue;
      }
      int value = 0, repeat;
      if (symbol == 16) {
        if (i == 0) ok = false;
        else value = lengths[i - 1];
        repeat = 3 + bits(2);
      } else {
        repeat = symbol == 17 ? 3 + bits(3) : 11 + bits(7);
      }
      if (i + repeat > nlen + ndist) ok = false;
      while (ok && repeat--) lengths[i++] = value;
    }
    if (!ok) return;
    literals.build(lengths, nlen);
    distances.build(lengths + nlen, ndist);
    codes();
  }

  void codes() {
    static const uint16_t lengthBase[] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                          31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const uint8_t lengthExtra[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                          2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const uint16_t distBase[] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,
                                        33,  49,  65,  97,  129, 193,  257,  385,  513,  769,
                                        1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    while (ok) {
      int symbol = decode(literals);
      if (!ok || symbol == 256) return;
      if (symbol < 256) {
        put(symbol);
        continue;
      }
      symbol -= 257;
      if (symbol >= 29) {
        ok = false;
        return;
      }
      int length = lengthBase[symbol] + bits(lengthExtra[symbol]);
      int d = decode(distances);
      if (!ok || d >= 30) {
        ok = false;
        return;
      }
      uint32_t distance = distBase[d] + bits(d < 4 ? 0 : d / 2 - 1);
      if (!ok || distance > total) {
        ok = false;
        return;
      }
      while (length--) {
        uint32_t from = total - distance;
        put(window[(from / CHUNK) % CHUNKS][from % CHUNK]);
      }
    }
  }
};

}  // namespace

bool gunzip(const uint8_t *data, size_t len, const std::function<void(const uint8_t *, size_t)> &sink) {
  if (len < 18 || data[0] != 0x1F || data[1] != 0x8B || data[2] != 8) return false;
  int flags = data[3];
  size_t pos = 10;
  if (flags & 4) pos += 2 + (data[10] | data[11] << 8);
  for (int flag : {8, 16})  // Dateiname, Kommentar
    if (flags & flag) {
      while (pos < len && data[pos]) pos++;
      pos++;
    }
  if (flags & 2) pos += 2;
  if (pos >= len) return false;

  std::unique_ptr<Inflater> inflater(new (std::nothrow) Inflater(data + pos, len - pos, sink));
  if (!inflater || !inflater->run()) return false;
  // Am Ende stehen Pruefsumme und Laenge
  const uint8_t *p = inflater->position();
  if (data + len - p < 8) return false;
  return inflater->size() == (p[4] | p[5] << 8 | p[6] << 16 | (uint32_t)p[7] << 24);
}

// ---------- Wetterstation ----------

namespace {

struct Sample {
  uint32_t time;
  float temp, snow;
};

class SmetReader {
 public:
  StationData data;

  void feed(const uint8_t *bytes, size_t n) {
    for (; n > 0; n--, bytes++) {
      if (*bytes == '\n') {
        parseLine();
        line.clear();
      } else if (line.size() < 200) {
        line += (char)*bytes;
      }
    }
  }

  bool finish() {
    if (line.size()) parseLine();
    if (!data.time) return false;
    for (const Sample &s : day) {
      data.tempMin = fminf(data.tempMin, s.temp);  // fminf ignoriert NAN
      data.tempMax = fmaxf(data.tempMax, s.temp);
    }
    const Sample &first = day.front();
    if (data.time - first.time >= 23 * HOUR) data.snowDiff = data.snow - first.snow;
    return true;
  }

 private:
  std::string line;
  std::vector<std::string> fields;
  std::deque<Sample> day;  // Messungen der letzten 24 h
  bool inData = false;

  static std::vector<std::string> split(const char *p) {
    std::vector<std::string> out;
    while (*p) {
      size_t skip = strspn(p, " \t\r"), n = strcspn(p + skip, " \t\r");
      if (n) out.emplace_back(p + skip, n);
      p += skip + n;
    }
    return out;
  }

  void parseLine() {
    if (!inData) {
      if (line.compare(0, 6, "[DATA]") == 0) inData = true;
      else if (line.compare(0, 6, "fields") == 0 && line.find('=') != std::string::npos)
        fields = split(line.c_str() + line.find('=') + 1);
      return;
    }
    std::vector<std::string> values = split(line.c_str());
    if (values.size() != fields.size()) return;
    StationData d;
    uint32_t time = 0;
    bool any = false;
    for (size_t i = 0; i < fields.size(); i++) {
      const std::string &f = fields[i];
      if (f == "timestamp") {
        time = parseIsoTime(values[i].c_str());
        continue;
      }
      float v = atof(values[i].c_str());
      if (v <= -999) continue;
      if (f == "TA") d.temp = v - 273.15f;
      else if (f == "RH") d.humidity = v * 100;
      else if (f == "DW") d.windDir = v;
      else if (f == "VW") d.wind = v * 3.6f;
      else if (f == "VW_MAX") d.gust = v * 3.6f;
      else if (f == "HS") d.snow = v * 100;
      else continue;
      any = true;
    }
    if (!time || !any) return;  // bei Ausfall stehen dort nur Luecken
    d.time = time;
    data = d;
    day.push_back({time, d.temp, d.snow});
    while (day.front().time + 24 * HOUR < time) day.pop_front();
  }
};

}  // namespace

bool parseStation(const uint8_t *gz, size_t len, StationData &out) {
  SmetReader reader;
  if (!gunzip(gz, len, [&](const uint8_t *p, size_t n) { reader.feed(p, n); })) return false;
  if (!reader.finish()) return false;
  out = reader.data;
  return true;
}

// ---------- Pegel ----------

bool parseGauge(const std::string &tail, GaugeData &out) {
  std::vector<std::pair<uint32_t, float>> rows;
  for (const char *p = tail.c_str(); (p = strstr(p, "[\"20")); p += 2) {
    uint32_t time = parseIsoTime(p + 2);
    const char *value = strstr(p, "\",");
    if (!time || !value) continue;
    char *numberEnd;
    float level = strtof(value + 2, &numberEnd);
    if (numberEnd == value + 2) continue;  // null
    rows.emplace_back(time, level);
  }
  if (rows.empty()) return false;
  GaugeData d;
  d.time = rows.back().first;
  d.level = rows.back().second;
  for (auto &r : rows)  // letzter Wert, der mindestens 3 h alt ist
    if (r.first + 3 * HOUR <= d.time && r.first + 4 * HOUR >= d.time) d.diff = d.level - r.second;
  out = d;
  return true;
}
