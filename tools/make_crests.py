#!/usr/bin/env python3
"""Lädt die Vereinswappen vom ÖFB und erzeugt spotify_display/crests.h (benötigt Pillow).

Die Wappen sind geschützt, deshalb steht crests.h in .gitignore. Ohne die Datei zeigt
das Display die Vereine ohne Wappen. Reihenfolge und Kürzel wie in football.cpp.
"""
import datetime
import io
import json
import re
import subprocess
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from PIL import Image

ROOT = Path(__file__).resolve().parent.parent / "spotify_display"
SIZE = 30
SMALL = 18  # Gegner
BACKGROUNDS = [(36, 36, 36), (18, 74, 40)]  # wie ROW und ROW_NOW


def fetch(url):
    # curl statt urllib: python.org-Installationen fehlen oft die Zertifikate.
    return subprocess.run(["curl", "-sSf", "--compressed", "--max-time", "20", url],
                          check=True, capture_output=True).stdout


def matches(slug):
    today = datetime.date.today()
    year = today.year - (today.month < 7)
    page = fetch(f"https://vereine.oefb.at/{slug}/Mannschaften/Saison-{year}-{(year + 1) % 100:02}/KM/Spiele").decode()
    found, position = [], 0
    while (position := page.find('{"datum":', position)) >= 0:
        match, position = json.JSONDecoder().raw_decode(page, position)
        found.append(match)
    return found


def load(path):
    return Image.open(io.BytesIO(fetch("https://vereine.oefb.at" + path))).convert("RGBA")


def rgb565(image):
    raw = image.convert("RGB").tobytes()
    return [raw[i] >> 3 << 11 | raw[i + 1] >> 2 << 5 | raw[i + 2] >> 3 for i in range(0, len(raw), 3)]


def cut_out(image, size):
    """Macht einen weißen Rand (JPEG) durchsichtig und schneidet auf das Wappen zu."""
    if image.getchannel("A").getextrema()[0] == 255:
        pixels, (w, h) = image.load(), image.size
        todo = [(x, y) for x in range(w) for y in (0, h - 1)] + [(x, y) for y in range(h) for x in (0, w - 1)]
        while todo:
            x, y = todo.pop()
            if 0 <= x < w and 0 <= y < h and pixels[x, y][3] and min(pixels[x, y][:3]) > 225:
                pixels[x, y] = (255, 255, 255, 0)
                todo += [(x + 1, y), (x - 1, y), (x, y + 1), (x, y - 1)]
    image = image.crop(image.getchannel("A").getbbox())
    image.thumbnail((size, size), Image.LANCZOS)
    canvas = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    canvas.paste(image, ((size - image.width) // 2, (size - image.height) // 2))
    return canvas


def main():
    source = (ROOT / "football.cpp").read_text()
    slugs = re.findall(r'"(\w+)"', re.search(r"SLUGS\[CLUB_COUNT\] = \{(.*?)\}", source)[1])
    out = ["// Erzeugt von tools/make_crests.py, nicht weitergeben (geschuetzte Wappen).", "#pragma once",
           "#include <stdint.h>", f"static const int CREST_SIZE = {SIZE};",
           f"static const uint16_t CRESTS[{len(slugs)}][2][{SIZE * SIZE}] = {{"]
    opponents = {}  # Kennung des Wappens -> Adresse
    for slug in slugs:
        own = None
        for match in matches(slug):
            for side in ("heim", "gast"):
                logo, key = match.get(side + "Logo"), match.get(side + "LogoId") or ""
                if f"/{slug}/" in (match.get(side + "Url") or ""):
                    own = logo
                elif logo and re.fullmatch("[0-9a-f]{8,}", key):
                    opponents[key[:8]] = logo
        if not own:
            raise SystemExit(f"Kein Wappen gefunden: {slug}")
        image = cut_out(load(own), SIZE)
        out.append("{")
        for background in BACKGROUNDS:
            flat = Image.new("RGBA", image.size, background + (255,))
            flat.alpha_composite(image)
            out.append("{" + ",".join(map(str, rgb565(flat))) + "},")
        out.append("},")
    out += ["};", f"static const int SMALL_CREST_SIZE = {SMALL};",
            "// id = Anfang der LogoId beim OEFB, alpha = 4 Bit Deckkraft pro Pixel",
            f"struct SmallCrest {{ uint32_t id; uint16_t pixels[{SMALL * SMALL}]; uint8_t alpha[{SMALL * SMALL // 2}]; }};",
            "static const SmallCrest SMALL_CRESTS[] = {"]

    def small(item):
        try:
            return item[0], cut_out(load(item[1]), SMALL)
        except (subprocess.CalledProcessError, OSError) as error:
            print(f"Übersprungen: {item[1]} ({error})")
            return None

    with ThreadPoolExecutor(4) as pool:
        images = [i for i in pool.map(small, sorted(opponents.items())) if i]
    for key, image in images:
        alpha = [(a * 15 + 127) // 255 for a in image.getchannel("A").tobytes()]
        packed = [a << 4 | b for a, b in zip(alpha[::2], alpha[1::2])]
        out.append(f"{{0x{key},{{{','.join(map(str, rgb565(image)))}}},{{{','.join(map(str, packed))}}}}},")
    out.append("};\n")
    print(f"{len(slugs)} Vereine, {len(images)} von {len(opponents)} Gegnern")
    (ROOT / "crests.h").write_text("\n".join(out))


main()
