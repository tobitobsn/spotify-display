#!/usr/bin/env python3
"""Richtet das Spotify-Display ein: Spotify-Login im Browser, dann Übertragung per USB.

Liest die Client ID aus .env (SPOTIFY_CLIENT_ID=...). WLAN-Name und Passwort
werden abgefragt, sofern nicht als WIFI_SSID / WIFI_PASSWORD in .env hinterlegt.
Zugangsdaten landen nur auf dem Board, nicht in einer Datei.

Mit "python3 setup.py untis" wird nur der Stundenplan (WebUntis) eingerichtet,
mit "python3 setup.py kalender" der Google-Kalender (nur 7"-Display),
mit "python3 setup.py ota" werden Updates über WLAN eingerichtet (per USB) und
mit "python3 setup.py update" wird die Firmware gebaut und über WLAN aufgespielt
("python3 setup.py update 7" für das 7"-Display).

Für mehrere Displays gibt es je eine Datei .env.<name>, zum Beispiel .env.anna. Der Name steht
dann vorne: "python3 setup.py anna update". DISPLAY=7 oder DISPLAY=3.2 in der Datei legt das
Gerät fest.
"""
import base64
import getpass
import glob
import hashlib
import json
import os
import re
import secrets
import select
import subprocess
import sys
import termios
import time
import urllib.parse
import webbrowser
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path

REDIRECT = "http://127.0.0.1:8888/callback"
COMMANDS = ("untis", "kalender", "ota", "update", "7")
FQBN_7 = "esp32:esp32:esp32s3:PartitionScheme=min_spiffs,PSRAM=opi,UploadSpeed=460800"
SCOPES = "user-read-playback-state user-modify-playback-state"


def pick_env_file():
    """Nimmt den Namen aus dem Aufruf (.env.<name>), sonst .env."""
    root = Path(__file__).resolve().parent
    names = sorted(p.name[5:] for p in root.glob(".env.*") if p.name not in (".env.alt", ".env.example"))
    for argument in sys.argv[1:]:
        if argument in names:
            sys.argv.remove(argument)
            return root / f".env.{argument}"
    if names and not (root / ".env").exists():
        sys.exit(f"Für wen? Bitte den Namen dazuschreiben: {', '.join(names)}")
    return root / ".env"


def read_env():
    env = {}
    if ENV_FILE.exists():
        for line in ENV_FILE.read_text().splitlines():
            if "=" in line and not line.lstrip().startswith("#"):
                key, value = line.split("=", 1)
                env[key.strip().upper()] = value.strip().strip("\"'")
    return env


class Board:
    def __init__(self, port):
        self.fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        attr = termios.tcgetattr(self.fd)
        attr[0] = attr[1] = attr[3] = 0
        # ohne HUPCL, damit das Board beim Schließen nicht zurückgesetzt wird
        attr[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        attr[4] = attr[5] = termios.B115200
        termios.tcsetattr(self.fd, termios.TCSANOW, attr)

    def command(self, text, expected, timeout):
        data = text.encode() + b"\n"
        deadline = time.time() + timeout
        while data and time.time() < deadline:
            if select.select([], [self.fd], [], 0.2)[1]:
                data = data[os.write(self.fd, data[:256]):]
        received = b""
        while time.time() < deadline:
            if select.select([self.fd], [], [], 0.2)[0]:
                received += os.read(self.fd, 4096)
                if any(e.encode() in received for e in expected):
                    break
        return received.decode(errors="replace")


def find_board():
    wanted = read_env().get("DISPLAY")
    ports = [a for a in sys.argv[1:] if a not in COMMANDS] or sorted(glob.glob("/dev/cu.*usbserial*") + glob.glob("/dev/cu.usbmodem*"))
    for port in ports:
        try:
            board = Board(port)
            for _ in range(5):  # das Öffnen des Ports kann das Board neu starten
                answer = board.command("PING", ["PONG spotify-display\r\n", "Zoll"], 1.5)
                if "PONG spotify-display" in answer:
                    size = re.search(r"PONG spotify-display ([\d.]+) Zoll", answer)
                    if wanted and size and size[1] != wanted:
                        print(f'{port}: {size[1]}"-Display, gesucht ist das mit {wanted}"')
                        break
                    print(f"Board gefunden: {port}")
                    return board
            os.close(board.fd)
        except OSError as e:
            print(f"{port}: {e}")
    sys.exit("Kein Spotify-Display gefunden. Ist das Board per USB angeschlossen?")


def login(client_id):
    verifier = secrets.token_urlsafe(64)
    challenge = base64.urlsafe_b64encode(hashlib.sha256(verifier.encode()).digest()).decode().rstrip("=")
    state = secrets.token_urlsafe(16)
    result = {}

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            url = urllib.parse.urlparse(self.path)
            query = dict(urllib.parse.parse_qsl(url.query))
            valid = url.path == "/callback" and query.get("state") == state
            if valid:
                result.update(query)
            self.send_response(200 if valid else 404)
            self.send_header("Content-Type", "text/plain; charset=utf-8")
            self.end_headers()
            if valid:
                self.wfile.write("Fertig, zurück zum Terminal.".encode())

        def log_message(self, *_):
            pass

    server = HTTPServer(("127.0.0.1", 8888), Handler)
    url = "https://accounts.spotify.com/authorize?" + urllib.parse.urlencode({
        "client_id": client_id, "response_type": "code", "redirect_uri": REDIRECT,
        "scope": SCOPES, "code_challenge_method": "S256", "code_challenge": challenge,
        "state": state,
        "show_dialog": "true"})  # immer nachfragen, damit man das Konto wechseln kann
    print(f"Spotify-Login öffnet sich im Browser. Falls nicht:\n{url}\n")
    webbrowser.open(url)
    while not result:
        server.handle_request()
    server.server_close()
    if "code" not in result:
        sys.exit(f"Spotify-Login abgebrochen: {result.get('error')}")

    # curl statt urllib: python.org-Installationen fehlen oft die Zertifikate.
    body = urllib.parse.urlencode({
        "grant_type": "authorization_code", "code": result["code"], "redirect_uri": REDIRECT,
        "client_id": client_id, "code_verifier": verifier})
    out = subprocess.run(["curl", "-sS", "--max-time", "20", "--data", "@-",
                          "https://accounts.spotify.com/api/token"],
                         input=body, capture_output=True, text=True)
    try:
        answer = json.loads(out.stdout)
    except ValueError:
        sys.exit(f"Keine gültige Antwort von Spotify: {out.stderr.strip()}")
    if "refresh_token" not in answer:
        sys.exit(f"Spotify-Fehler: {answer.get('error')} {answer.get('error_description', '')}")
    return answer["refresh_token"]


def untis_config(env):
    """Meldet sich bei WebUntis an und sucht die Kinder (Elternkonto) bzw. den Schüler."""
    get = lambda key, short: env.get("WEBUNTIS_" + key) or env.get(short, "")
    address, user, password = get("URL", "URL"), get("USER", "USERNAME"), get("PASSWORD", "PASSWORD")
    if not (address and user and password):
        return None
    url = urllib.parse.urlparse(address if "//" in address else "https://" + address)
    host = url.hostname or ""
    if not host.endswith(".webuntis.com"):
        sys.exit("WEBUNTIS_URL muss eine Adresse bei webuntis.com sein.")
    school = urllib.parse.quote(urllib.parse.parse_qs(url.query).get("school", [host.split(".")[0]])[0])
    session = ""

    def request(path, header="", data=None):
        # Optionen über stdin, damit das Passwort nicht in der Prozessliste steht
        options = [f'url = "https://{host}/WebUntis{path}"', 'header = "Content-Type: application/json"']
        if session:
            options.append(f'header = "Cookie: JSESSIONID={session}"')
        if header:
            options.append(f'header = "{header}"')
        if data:
            options.append("data = " + json.dumps(json.dumps(data)))
        out = subprocess.run(["curl", "-sS", "--max-time", "20", "-K", "-"],
                             input="\n".join(options), capture_output=True, text=True)
        return out.stdout

    def rpc(method, params):
        try:
            return json.loads(request("/jsonrpc.do?school=" + school,
                                      data={"id": "1", "jsonrpc": "2.0", "method": method, "params": params}))
        except ValueError:
            sys.exit("Keine gültige Antwort von WebUntis.")

    answer = rpc("authenticate", {"user": user, "password": password, "client": "display"})
    if "result" not in answer:
        sys.exit(f"WebUntis-Login abgelehnt: {answer.get('error', {}).get('message')}")
    session = answer["result"]["sessionId"]
    try:
        if answer["result"].get("personType") == 5:
            kids = [{"id": answer["result"]["personId"], "name": ""}]
        else:
            data = json.loads(request("/api/rest/view/v1/app/data",
                                      "Authorization: Bearer " + request("/api/token/new")))
            kids = [{"id": s["id"], "name": s["displayName"]} for s in data["user"]["students"]]
    except (ValueError, KeyError):
        sys.exit("WebUntis liefert zu diesem Konto keine Schüler.")
    finally:
        rpc("logout", {})
    if not kids:
        sys.exit("Mit diesem WebUntis-Konto ist kein Schüler verknüpft.")
    # Der gemeinsame Familienname kostet nur Platz
    words = [k["name"].replace(",", " ").split() for k in kids]
    common = set(words[0]).intersection(*words[1:]) if len(kids) > 1 else set()
    for kid, parts in zip(kids, words):
        # WebUntis liefert "Nachname Vorname"
        kid["full"] = " ".join([w for w in parts if w not in common] + [w for w in parts if w in common])
        kid["name"] = " ".join(w for w in parts if w not in common) or " ".join(parts)
    if len(kids) > 1:
        names = ", ".join(k["name"] for k in kids)
        wanted = env.get("WEBUNTIS_CHILD") or input(f"Für wen? {names} (leer = die ersten zwei): ").strip()
        if wanted:
            kids = [k for k in kids if k["name"].lower() == wanted.lower()]
            if not kids:
                sys.exit(f"„{wanted}“ nicht gefunden. Zur Auswahl: {names}")
    kids = kids[:2]  # mehr Spalten passen nicht auf das Display
    for kid in kids:
        full = kid.pop("full")
        if len(kids) == 1:
            kid["name"] = full
    return {"host": host, "school": school, "user": user, "pass": password, "kids": kids}


def send_untis(board, config):
    answer = board.command("UNTIS " + json.dumps(config, ensure_ascii=False), ["CFG OK", "CFG FEHLER"], 8)
    if "CFG OK" not in answer:
        sys.exit("Das Board hat die WebUntis-Daten nicht angenommen. Ist die aktuelle Firmware drauf?")
    print(f"Stundenplan eingerichtet für {len(config['kids'])} Schüler. Das Display startet neu.")


def setup_calendar(env):
    urls = env.get("CALENDAR_URL", "").replace(",", " ").split()
    if not urls:
        sys.exit(f"In {ENV_FILE.name} fehlt CALENDAR_URL=<Privatadresse im iCal-Format aus den Google-Kalender-Einstellungen>.")
    if len(urls) > 5:
        sys.exit("Höchstens fünf Kalender sind möglich.")
    for number, url in enumerate(urls, 1):
        if not re.fullmatch(r"https://calendar\.google\.com/calendar/ical/[\w.%@+~/-]+\.ics", url):
            sys.exit(f"Kalender {number}: Das ist keine iCal-Adresse von Google (…/basic.ics).")
        # Adresse über stdin, sie ist so geheim wie ein Passwort
        out = subprocess.run(["curl", "-sS", "--max-time", "60", "-K", "-"], input=f'url = "{url}"',
                             capture_output=True, text=True, errors="replace")
        if "BEGIN:VCALENDAR" not in out.stdout[:200]:
            sys.exit(f"Kalender {number}: Google liefert unter dieser Adresse keinen Kalender.")
        print(f"Kalender {number}: {out.stdout.count('BEGIN:VEVENT')} Einträge, {len(out.stdout) // 1024} KB")
    if "CFG OK" not in find_board().command("CAL " + json.dumps({"urls": urls}), ["CFG OK", "CFG FEHLER"], 8):
        sys.exit("Das Board hat die Adresse nicht angenommen. Ist die aktuelle Firmware drauf?")
    print("Kalender eingerichtet. Das Display startet neu.")


def setup_ota(env):
    password = env.get("OTA_PASSWORD")
    if not password:
        password = secrets.token_urlsafe(24)
        old = ENV_FILE.read_text() if ENV_FILE.exists() else ""
        ENV_FILE.write_text(old + ("\n" if old and not old.endswith("\n") else "") + f"OTA_PASSWORD={password}\n")
    if "CFG OK" not in find_board().command("OTA " + password, ["CFG OK", "CFG FEHLER"], 8):
        sys.exit("Das Board hat das Passwort nicht angenommen. Ist die aktuelle Firmware drauf?")
    print(f"Updates über WLAN sind eingerichtet, das Passwort steht in {ENV_FILE.name}. Das Display startet neu.")


def update(env):
    password = env.get("OTA_PASSWORD")
    if not password:
        sys.exit(f"In {ENV_FILE.name} fehlt OTA_PASSWORD. Zuerst per USB: python3 setup.py ota")
    address = next((a for a in sys.argv[1:] if a not in COMMANDS), None)
    large = "7" in sys.argv[1:] or env.get("DISPLAY") == "7"
    address = address or ("spotify-display-7.local" if large else "spotify-display.local")
    root = Path(__file__).resolve().parent
    tools = sorted(Path.home().glob("Library/Arduino15/packages/esp32/hardware/esp32/*/tools/espota.py")) or \
        sorted(Path.home().glob(".arduino15/packages/esp32/hardware/esp32/*/tools/espota.py"))
    if not tools:
        sys.exit("espota.py nicht gefunden. Ist der ESP32-Core für arduino-cli installiert?")
    build = root / "build" / ("ota7" if large else "ota")
    options = []
    if env.get("FUSSBALL", "").lower() == "nein":
        options = ["--build-property", "compiler.cpp.extra_flags=-DSHOW_FOOTBALL=0"]
    subprocess.run(["arduino-cli", "compile", *(["-b", FQBN_7] if large else []), *options,
                    "--build-path", str(build), str(root / "spotify_display")], check=True)
    result = subprocess.run([sys.executable, str(tools[-1]), "-r", "-i", address, "-a", password,
                             "-f", str(build / "spotify_display.ino.bin")])
    if result.returncode:
        sys.exit("Update fehlgeschlagen. Ist das Display an und im selben WLAN? "
                 "Sonst mit IP-Adresse: python3 setup.py update <IP>")
    print("Update aufgespielt. Das Display startet neu.")


def main():
    env = read_env()
    if "ota" in sys.argv[1:]:
        return setup_ota(env)
    if "update" in sys.argv[1:]:
        return update(env)
    if "kalender" in sys.argv[1:]:
        return setup_calendar(env)
    if "untis" in sys.argv[1:]:
        config = untis_config(env)
        if not config:
            sys.exit(f"In {ENV_FILE.name} fehlen WEBUNTIS_URL, WEBUNTIS_USER und WEBUNTIS_PASSWORD.")
        send_untis(find_board(), config)
        return
    client_id = env.get("SPOTIFY_CLIENT_ID") or env.get("CLIENT_ID") or input("Spotify Client ID: ").strip()
    if not re.fullmatch(r"[0-9a-f]{32}", client_id):
        sys.exit("Die Client ID muss aus 32 Zeichen (0-9, a-f) bestehen. Bitte die .env-Datei prüfen.")
    board = find_board()
    ssid = env.get("WIFI_SSID") or input("WLAN-Name (2,4 GHz): ").strip()
    password = env.get("WIFI_PASSWORD")
    if password is None:
        password = getpass.getpass("WLAN-Passwort (Eingabe unsichtbar): ")
    config = {"ssid": ssid, "pass": password, "client_id": client_id, "refresh_token": login(client_id)}
    answer = board.command("CFG " + json.dumps(config), ["CFG OK", "CFG FEHLER"], 8)
    if "CFG OK" not in answer:
        sys.exit("Das Board hat die Daten nicht angenommen. Bitte noch einmal versuchen.")
    print("Gespeichert. Das Display startet neu und verbindet sich.")


ENV_FILE = Path(__file__).with_name(".env")

if __name__ == "__main__":
    ENV_FILE = pick_env_file()
    try:
        main()
    except KeyboardInterrupt:
        sys.exit("\nAbgebrochen.")
