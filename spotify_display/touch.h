#pragma once
#include <Arduino.h>

enum class Gesture { None, Tap, SwipeLeft, SwipeRight, SwipeUp, SwipeDown };

// Schaltet nur den Chip-Select; den SPI-Bus startet das Display.
void touchBegin();
// Regelmaessig aufrufen; meldet eine Geste einmal beim Loslassen.
Gesture touchPoll();
