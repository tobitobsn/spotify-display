#pragma once
#include <Arduino.h>
#include <memory>
#include "football_parse.h"

static const int CLUB_COUNT = 3;

struct Football {
  struct Club {
    ClubMatches matches;
    Standing standing;
    uint32_t fetchedAt = 0;  // Unix-Zeit, 0 = noch nie geladen
    bool tried = false;
  } clubs[CLUB_COUNT];
};
extern const char *const CLUB_NAMES[CLUB_COUNT];

void footballBegin();
// Nur im Netzwerk-Task
bool footballDue();
void footballFetch();
bool footballGet(std::shared_ptr<const Football> &out, uint32_t &version);
