# Spotify-Display

Zeigt den laufenden Spotify-Titel mit Cover und Fortschritt, die Lyrics dazu sowie Wetter
und Pegelstände. Gesteuert wird per Touch. Läuft auf einem ESP32-Board mit 3,2"-Touchdisplay (240×320, ST7789, resistiver Touch XPT2046; Typ ESP32-2432S032R).

## Bedienung

| Geste | Aktion |
|---|---|
| nach links wischen | nächster Titel |
| nach rechts wischen | vorheriger Titel |
| hoch wischen | nächste Ansicht: Cover → Lyrics → Wetter → Stundenplan → Fußball → Cover |
| runter wischen | vorherige Ansicht |
| tippen | Pause / Wiedergabe |

Der Touchscreen ist resistiv, er reagiert auf Druck (Fingernagel oder Stift gehen am besten).

Die Lyrics kommen von [LRCLIB](https://lrclib.net), einer freien Lyrics-Datenbank. Bei
offener Lyrics-Ansicht schickt das Display dorthin Titel, Interpret, Album und Länge des
laufenden Songs. Nicht jeder Song ist dort vorhanden.

### Wetter und Pegel

Die dritte Ansicht zeigt die Wetterstation Viehtaleralm (Temperatur, Schneehöhe, Wind,
Feuchte) und die Pegel der Enns (Steyr Ortskai) und der Steyr (Pergern). Geladen wird
nur bei offener Ansicht, alle 10 Minuten. Ist eine Messung älter als 2 Stunden, wird
ihre Uhrzeit orange. Ab Voralarm wird der Pegel orange, ab Alarmstufe 1 rot.

Quellen: Lawinenwarndienst OÖ über `lawinen.at`, Hydrographischer Dienst OÖ über
`hydro.ooe.gv.at` (ungeprüfte Rohdaten). Die Station steht in `spotify_display/config.h`,
Pegel und Alarmgrenzen in `spotify_display/weather.cpp`.

### Stundenplan (WebUntis)

Zeigt den heutigen Schultag, nach der letzten Stunde den nächsten (bis 17 Tage voraus).
Die laufende Stunde ist grün markiert, Entfall rot, Änderungen und Raumwechsel orange.
Geladen wird nur bei offener Ansicht, alle 15 Minuten. Ohne Einrichtung fehlt die Ansicht.

In `.env` eintragen und `python3 setup.py untis` starten:

    WEBUNTIS_URL=https://<schule>.webuntis.com/WebUntis/?school=<schule>
    WEBUNTIS_USER=...
    WEBUNTIS_PASSWORD=...
    WEBUNTIS_CHILD=...

`WEBUNTIS_CHILD` ist optional: der Vorname, falls ein Elternkonto mehrere Kinder hat.

Es geht nur ein Konto mit eigenem WebUntis-Passwort, keine Anmeldung über Microsoft,
Google oder die Schule (SSO).

### Fußball

Zeigt für SV Ried, Austria Wien und Vorwärts Steyr den Tabellenplatz mit Trend (gewonnene
oder verlorene Plätze), das nächste Spiel und das letzte Ergebnis, während eines Spiels den Livestand. Ergebnisse stehen immer aus Sicht des Vereins (eigene
Tore zuerst). Geladen wird nur bei offener Ansicht, alle 30 Minuten und bei einem laufenden
Spiel jede Minute. Quelle: `vereine.oefb.at`; die Vereine stehen in `spotify_display/football.cpp`.

Die Vereinswappen sind geschützt und deshalb nicht im Repository. `python3 tools/make_crests.py`
(benötigt Pillow) lädt sie vor dem Bauen für den Eigengebrauch, samt allen
Gegnern der Saison. Ohne sie erscheinen nur die Namen. Nach einer Auslosung oder zur neuen
Saison das Skript und das Update erneut starten.

## Firmware aufspielen

Benötigt [arduino-cli](https://arduino.github.io/arduino-cli/). Getestet mit dem ESP32-Core 3.3.12 unter macOS.

    arduino-cli core update-index --additional-urls https://espressif.github.io/arduino-esp32/package_esp32_index.json
    arduino-cli core install esp32:esp32 --additional-urls https://espressif.github.io/arduino-esp32/package_esp32_index.json
    arduino-cli lib install "GFX Library for Arduino" JPEGDEC U8g2 ArduinoJson

Board per USB anschließen, mit `arduino-cli board list` den Port suchen und einsetzen:

    arduino-cli compile -u -p <PORT> spotify_display

### Updates über WLAN

Einmal per USB einrichten, danach reicht das WLAN:

    python3 setup.py ota       # per USB: erzeugt ein Passwort (.env) und speichert es auf dem Board
    python3 setup.py update    # baut die Firmware und spielt sie über WLAN auf

Wird das Display nicht gefunden: `python3 setup.py update <IP>`. Ohne `setup.py ota` bleiben
Updates über WLAN ausgeschaltet. Die Firmware darf höchstens 1,97 MB groß sein.

Pins, Helligkeit, Ausrichtung und Touch-Empfindlichkeit stehen in `spotify_display/config.h`.

## Einrichten

Die Firmware muss bereits auf dem Board sein.

1. Auf <https://developer.spotify.com/dashboard> eine App anlegen (Spotify Premium nötig):
   Redirect URI `http://127.0.0.1:8888/callback`, API „Web API“.
2. Im Projektordner eine Datei `.env` anlegen und die Client ID eintragen: `SPOTIFY_CLIENT_ID=...`
   (optional auch `WIFI_SSID=...` und `WIFI_PASSWORD=...`)
3. Board per USB anschließen und `python3 setup.py` starten. Das Skript fragt nach dem WLAN,
   öffnet den Spotify-Login und überträgt alles auf das Board.
   Wird das Board nicht gefunden: `python3 setup.py <PORT>`.

Das Board kann nur 2,4-GHz-WLAN. WLAN-Passwort, Spotify-Token und
WebUntis-Zugang liegen unverschlüsselt im Flash des Boards.

### Anderen Spotify-Nutzer verbinden

1. Im Spotify-Dashboard in der App unter „User Management“ Name und
   Spotify-E-Mail des Nutzers eintragen.
2. Board per USB anschließen und `python3 setup.py` erneut starten.
3. Im Browser auf der Spotify-Seite das Konto wechseln („Nicht du?“) und zustimmen.

Das neue Konto ersetzt das bisherige. Zum Steuern braucht es Spotify Premium.

## Schrift

Open Sans (SIL Open Font License, siehe `tools/fonts/OFL.txt`). Größen und Schnitte
stehen in `tools/make_fonts.py`; nach Änderungen das Skript ausführen (benötigt Pillow).

## Lizenz

Der Code steht unter der [MIT-Lizenz](LICENSE). Ausgenommen ist die Schrift Open Sans
(`tools/fonts/OpenSans.ttf` und die daraus erzeugte `spotify_display/opensans.h`): Für sie
gilt die [SIL Open Font License](tools/fonts/OFL.txt).
