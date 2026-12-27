#!/usr/bin/env python3
"""Lädt die Vereinswappen vom ÖFB und erzeugt spotify_display/crests.h (benötigt Pillow),
dazu crests7.h in 1,5-facher Größe für das 7"-Display.

Die Wappen sind geschützt, deshalb stehen die Dateien in .gitignore. Ohne sie zeigt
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
SIZES = {"crests.h": (30, 18), "crests7.h": (45, 27)}  # eigenes Wappen, Gegner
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
    own_images = []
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
        own_images.append(load(own))

    def download(item):
        try:
            return item[0], load(item[1])
        except (subprocess.CalledProcessError, OSError) as error:
            print(f"Übersprungen: {item[1]} ({error})")
            return None

    with ThreadPoolExecutor(4) as pool:
        images = [i for i in pool.map(download, sorted(opponents.items())) if i]
    for name, (size, small) in SIZES.items():
        write(ROOT / name, own_images, images, size, small)
    print(f"{len(slugs)} Vereine, {len(images)} von {len(opponents)} Gegnern")


def write(path, own_images, opponents, size, small):
    out = ["// Erzeugt von tools/make_crests.py, nicht weitergeben (geschuetzte Wappen).", "#pragma once",
           "#include <stdint.h>", f"static const int CREST_SIZE = {size};",
           f"static const uint16_t CRESTS[{len(own_images)}][2][{size * size}] = {{"]
    for own in own_images:
        image = cut_out(own.copy(), size)
        out.append("{")
        for background in BACKGROUNDS:
            flat = Image.new("RGBA", image.size, background + (255,))
            flat.alpha_composite(image)
            out.append("{" + ",".join(map(str, rgb565(flat))) + "},")
        out.append("},")
    out += ["};", f"static const int SMALL_CREST_SIZE = {small};",
            "// id = Anfang der LogoId beim OEFB, alpha = 4 Bit Deckkraft pro Pixel",
            f"struct SmallCrest {{ uint32_t id; uint16_t pixels[{small * small}]; uint8_t alpha[{(small * small + 1) // 2}]; }};",
            "static const SmallCrest SMALL_CRESTS[] = {"]
    for key, original in opponents:
        image = cut_out(original.copy(), small)
        alpha = [(a * 15 + 127) // 255 for a in image.getchannel("A").tobytes()] + [0] * (small % 2)
        packed = [a << 4 | b for a, b in zip(alpha[::2], alpha[1::2])]
        out.append(f"{{0x{key},{{{','.join(map(str, rgb565(image)))}}},{{{','.join(map(str, packed))}}}}},")
    out.append("};\n")
    path.write_text("\n".join(out))


main()
