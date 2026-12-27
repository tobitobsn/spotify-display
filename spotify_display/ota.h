#pragma once
#include <Arduino.h>

// Firmware-Updates ueber WLAN. Ohne gespeichertes Passwort bleibt OTA aus.
bool otaSavePassword(const String &password);
// Regelmaessig aus loop() aufrufen. progress(0..100) laeuft waehrend eines Updates,
// progress(-1) meldet einen Fehler.
void otaPoll(void (*progress)(int percent));
bool otaRunning();
