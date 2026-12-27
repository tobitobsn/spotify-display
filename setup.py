#!/usr/bin/env python3
"""Richtet das Spotify-Display ein: Spotify-Login im Browser, dann Übertragung per USB.

Liest die Client ID aus .env (SPOTIFY_CLIENT_ID=...). WLAN-Name und Passwort
werden abgefragt, sofern nicht als WIFI_SSID / WIFI_PASSWORD in .env hinterlegt.
Zugangsdaten landen nur auf dem Board, nicht in einer Datei.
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
SCOPES = "user-read-playback-state user-modify-playback-state"


def read_env():
    env = {}
    path = Path(__file__).with_name(".env")
    if path.exists():
        for line in path.read_text().splitlines():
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
    ports = sys.argv[1:] or sorted(glob.glob("/dev/cu.*usbserial*") + glob.glob("/dev/cu.usbmodem*"))
    for port in ports:
        try:
            board = Board(port)
            for _ in range(5):  # das Öffnen des Ports kann das Board neu starten
                if "PONG spotify-display" in board.command("PING", ["PONG"], 1.5):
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


def main():
    env = read_env()
    client_id = env.get("SPOTIFY_CLIENT_ID") or env.get("CLIENT_ID") or input("Spotify Client ID: ").strip()
    if not re.fullmatch(r"[0-9a-f]{32}", client_id):
        sys.exit("Die Client ID muss aus 32 Zeichen (0-9, a-f) bestehen. Bitte .env prüfen.")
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


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        sys.exit("\nAbgebrochen.")
