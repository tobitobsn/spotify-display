#include "ota.h"
#include "config.h"
#include <ArduinoOTA.h>
#include <Preferences.h>
#include <WiFi.h>
#include <atomic>

static std::atomic<bool> running{false};
static void (*report)(int percent);

bool otaRunning() { return running; }

bool otaSavePassword(const String &password) {
  if (password.length() < 12) return false;
  Preferences p;
  if (!p.begin("ota", false)) return false;
  bool ok = p.putString("password", password) > 0;
  p.end();
  return ok;
}

void otaPoll(void (*progress)(int percent)) {
  static bool checked = false, started = false;
  static String password;
  if (!checked) {
    checked = true;
    Preferences p;
    if (p.begin("ota", true)) {
      password = p.getString("password", "");
      p.end();
    }
  }
  if (!password.length()) return;
  if (!started) {
    if (WiFi.status() != WL_CONNECTED) return;
    started = true;
    report = progress;
    ArduinoOTA.setHostname(HOSTNAME);
    ArduinoOTA.setPassword(password.c_str());
    ArduinoOTA.onStart([] {
      running = true;  // der Netzwerk-Task pausiert, das spart RAM und Bandbreite
      report(0);
    });
    ArduinoOTA.onProgress([](unsigned done, unsigned total) {
      static int last = -1;
      int percent = total ? (uint64_t)done * 100 / total : 0;
      if (percent != last) report(last = percent);
    });
    ArduinoOTA.onError([](ota_error_t error) {
      Serial.printf("OTA-Fehler: %d\n", error);
      if (running) report(-1);
      running = false;
    });
    ArduinoOTA.begin();
    Serial.printf("OTA bereit: %s\n", WiFi.localIP().toString().c_str());
  }
  ArduinoOTA.handle();
}
