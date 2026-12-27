#pragma once

#include <sdkconfig.h>

// Das Board ergibt sich aus dem Chip, fuer den gebaut wird.
#if CONFIG_IDF_TARGET_ESP32S3
// Elecrow CrowPanel 7.0 HMI: ESP32-S3-WROOM-1-N4R8, 800x480 RGB, kapazitiver Touch GT911
#ifndef BOARD_HAS_PSRAM
#error "Bitte mit PSRAM=opi bauen"
#endif
#define SPLIT_SCREEN 1      // links Spotify, rechts die uebrigen Ansichten
#define PIN_LCD_BL    2
#define PIN_LCD_DE    41
#define PIN_LCD_VSYNC 40
#define PIN_LCD_HSYNC 39
#define PIN_LCD_PCLK  0
#define PINS_LCD_R    14, 21, 47, 48, 45
#define PINS_LCD_G    9, 46, 3, 8, 16, 1
#define PINS_LCD_B    15, 7, 6, 5, 4
#define LCD_CLOCK     15000000  // Hz, rund 31 Bilder pro Sekunde
#define PIN_TOUCH_SDA 19
#define PIN_TOUCH_SCL 20

#define SCREEN_W 800
#define SCREEN_H 480
#define ROTATION 0          // 0 oder 2 = auf den Kopf gedreht
#define BRIGHTNESS 255      // 0..255

// Touch
#define TOUCH_FLIP_X false
#define TOUCH_FLIP_Y false
#define SWIPE_MIN_PX 60
#define TAP_MAX_PX 30
#define HOSTNAME "spotify-display-7"
#else
// ESP32-2432S032R: ESP32, 3,2" 240x320 ST7789, resistiver Touch XPT2046
// Display und Touch teilen sich den SPI-Bus.
#define PIN_SCLK     14
#define PIN_MOSI     13
#define PIN_MISO     12
#define PIN_LCD_CS   15
#define PIN_LCD_DC   2
#define PIN_LCD_BL   27
#define PIN_TOUCH_CS 33
#define PIN_SD_CS    5
#define PIN_LED_R    4   // RGB-LED, leuchtet bei LOW
#define PIN_LED_G    16
#define PIN_LED_B    17

#define SPLIT_SCREEN 0
#define SCREEN_W 240
#define SCREEN_H 320

#define ROTATION 0          // 0 = hochkant, 2 = auf den Kopf gedreht
#define LCD_INVERT true     // umschalten, falls das Bild wie ein Negativ aussieht
#define LCD_BGR false       // umschalten, falls Rot und Blau vertauscht sind
#define BRIGHTNESS 255      // 0..255

// Touch
#define TOUCH_FLIP_X true      // true, falls Wischen links/rechts vertauscht ist
#define TOUCH_FLIP_Y false     // true, falls Wischen hoch/runter vertauscht ist
#define TOUCH_MIN_PRESSURE 400 // kleiner = empfindlicher
#define SWIPE_MIN_PX 40
#define TAP_MAX_PX 25
#define HOSTNAME "spotify-display"
#endif

// Alle Masse im Entwurf gelten fuer 240x320; das grosse Display zeigt sie 1,5-fach.
static constexpr int px(int v) { return SPLIT_SCREEN ? v * 3 / 2 : v; }

// Abfrageintervalle (ms)
#define POLL_PLAYING_MS 3000
#define POLL_IDLE_MS    8000

// Wetteransicht: Station laut https://lawinen.at/smet/ooe/woche/<Kuerzel>.smet.gz
#define WEATHER_STATION "VIEH1"
#define WEATHER_NAME    "Viehtaleralm"
#define WEATHER_HEIGHT  "1015 m"
#define WEATHER_REFRESH_MS (10 * 60 * 1000)
#define WEATHER_RETRY_MS   (60 * 1000)
#define WEATHER_STALE_S    (2 * 3600)  // aeltere Messwerte: Uhrzeit orange

// Stundenplan (Zugangsdaten kommen ueber setup.py)
#define UNTIS_REFRESH_MS (15 * 60 * 1000)
#define UNTIS_RETRY_MS   (2 * 60 * 1000)

// Google-Kalender (nur geteilter Bildschirm, Adresse kommt ueber setup.py)
#define CALENDAR_DAYS       3   // gezeigt werden heute und morgen
#define CALENDAR_REFRESH_MS (15 * 60 * 1000)
#define CALENDAR_RETRY_MS   (2 * 60 * 1000)

// Fussball (Vereine stehen in football.cpp)
#ifndef SHOW_FOOTBALL
#define SHOW_FOOTBALL 1  // setup.py setzt 0 bei FUSSBALL=nein
#endif
#define FOOTBALL_REFRESH_MS (30 * 60 * 1000)
#define FOOTBALL_LIVE_MS    (60 * 1000)     // waehrend eines Spiels
#define FOOTBALL_TABLE_MS   (2 * 60 * 60 * 1000)
#define FOOTBALL_RETRY_MS   (2 * 60 * 1000)
