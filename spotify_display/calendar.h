#pragma once
#include <Arduino.h>
#include <memory>
#include "calendar_parse.h"

struct Calendar {
  enum State : uint8_t { Loading, Ok, Failed };
  State state = Loading;
  uint32_t fetchedAt = 0;  // Unix-Zeit
  std::vector<CalendarEvent> events;  // nach Beginn sortiert
};

void calendarBegin();
bool calendarConfigured();
// JSON: {"urls": ["https://calendar.google.com/calendar/ical/.../basic.ics"]}
bool calendarSaveConfig(const String &json);
bool calendarDue();
// Laedt einen Kalender je Aufruf.
void calendarFetch();
bool calendarGet(std::shared_ptr<const Calendar> &out, uint32_t &version);
