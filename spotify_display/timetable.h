#pragma once
#include <Arduino.h>
#include <memory>
#include "timetable_parse.h"

struct Timetable {
  enum State : uint8_t { Loading, Ok, Failed, LoginRejected };
  State state = Loading;
  uint32_t fetchedAt = 0;  // Unix-Zeit
  std::vector<String> names;
  std::vector<std::vector<Lesson>> kids;  // so lang wie names
};

void timetableBegin();
bool timetableConfigured();
// JSON: host, school, user, pass, kids [{id, name}]
bool timetableSaveConfig(const String &json);
// Nur im Netzwerk-Task
bool timetableDue();
void timetableFetch();
bool timetableGet(std::shared_ptr<const Timetable> &out, uint32_t &version);
