#pragma once
#include <Arduino.h>

enum class Gesture { None, Tap, SwipeLeft, SwipeRight, SwipeUp, SwipeDown };

// 3,2": schaltet nur den Chip-Select, den SPI-Bus startet das Display.
void touchBegin();
// Regelmaessig aufrufen; meldet eine Geste einmal beim Loslassen.
// startX: Bildschirmspalte, an der sie begonnen hat (nur auf dem 7"-Display genau).
Gesture touchPoll(int &startX);
