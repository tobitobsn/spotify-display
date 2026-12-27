#!/usr/bin/env python3
"""Erzeugt spotify_display/opensans.h und opensans7.h aus tools/fonts/OpenSans.ttf (benötigt Pillow).

Jedes Zeichen wird mit 4 Bit Graustufen abgelegt (16 Stufen Kantenglättung). Auf 0 und 15
folgt jeweils die Anzahl der Wiederholungen (0 bis 15), das spart ein Drittel Platz.

opensans7.h ist für das 7"-Display: 1,5-fache Größe, zusätzlich mit gzip gepackt. Das Board
entpackt die Daten beim Start ins PSRAM.
"""
import gzip
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent
OUT = ROOT.parent / "spotify_display"
LATIN = [*range(0x20, 0x7F)]
# Latein mit Akzenten, Griechisch, Kyrillisch, Vietnamesisch, typografische Zeichen
FULL = LATIN + [*range(0xA0, 0x250), *range(0x370, 0x400), *range(0x400, 0x530),
                *range(0x1E00, 0x1F00), *range(0x2010, 0x2028), 0x2030, 0x2032, 0x2033,
                0x2039, 0x203A, 0x2044, 0x20AC, 0x2116, 0x2122]
SMALL = LATIN + [*range(0xA0, 0x100), 0x2013, 0x2026]
BIG = [*map(ord, " 0123456789,-\u00b0\u2013")]
FONTS = [("FONT_TITLE", 26, 700, FULL), ("FONT_ARTIST", 20, 400, FULL), ("FONT_LYRIC", 20, 700, FULL),
         ("FONT_TIME", 15, 400, SMALL), ("FONT_BIG", 44, 700, BIG)]


def render(font, char):
    left, top, right, bottom = font.getbbox(char, anchor="ls")
    w, h = right - left, bottom - top
    if w <= 0 or h <= 0:
        return 0, 0, 0, 0, b""
    image = Image.new("L", (w, h))
    ImageDraw.Draw(image).text((-left, -top), char, 255, font=font, anchor="ls")
    values = [(p * 15 + 127) // 255 for p in image.tobytes()]
    packed, i = [], 0
    while i < len(values):
        run = 1
        if values[i] in (0, 15):
            while run < 16 and i + run < len(values) and values[i + run] == values[i]:
                run += 1
            packed += [values[i], run - 1]
        else:
            packed.append(values[i])
        i += run
    if len(packed) % 2:
        packed.append(0)
    return w, h, left, top, bytes(a << 4 | b for a, b in zip(packed[::2], packed[1::2]))


def rows(data):
    return [",".join(map(str, data[i:i + 32])) + "," for i in range(0, len(data), 32)]


def generate(path, scale, packed):
    out = ["// Erzeugt von tools/make_fonts.py, nicht von Hand aendern.",
           "// Open Sans, Copyright The Open Sans Project Authors, SIL Open Font License 1.1",
           "#pragma once", '#include "text.h"', ""]
    everything = bytearray()
    for name, size, weight, codes in FONTS:
        size = int(size * scale)
        font = ImageFont.truetype(str(ROOT / "fonts" / "OpenSans.ttf"), size, layout_engine=ImageFont.Layout.BASIC)
        axes = {a["name"]: a for a in font.get_variation_axes()}
        font.set_variation_by_axes([weight if b"eight" in n else 100 for n in axes])
        missing = font.getmask("\uFFFF").size, bytes(font.getmask("\uFFFF"))
        data, glyphs = bytearray(), []
        for code in sorted(set(codes)):
            mask = font.getmask(chr(code))
            if code != 0x20 and (mask.size, bytes(mask)) == missing:
                continue  # nicht in der Schrift enthalten
            w, h, x, y, pixels = render(font, chr(code))
            advance = round(font.getlength(chr(code)) * 16)
            glyphs.append(f"{{{len(data)},{code},{advance},{w},{h},{x},{y}}}")
            data += pixels
        if not packed:
            out += [f"static const uint8_t {name}_DATA[] = {{", *rows(data), "};"]
        out.append(f"static const Glyph {name}_GLYPHS[] = {{")
        out += [",".join(glyphs[i:i + 8]) + "," for i in range(0, len(glyphs), 8)]
        out.append("};")
        if packed:
            out.append(f"static const uint32_t {name}_START = {len(everything)};")
            out.append(f"static Font {name} = {{nullptr, {name}_GLYPHS, {len(glyphs)}}};")
        else:
            out.append(f"static const Font {name} = {{{name}_DATA, {name}_GLYPHS, {len(glyphs)}}};")
        out.append("")
        everything += data
        print(f"{name}: {len(glyphs)} Zeichen, {len(data)} Bytes")
    if packed:
        small = gzip.compress(bytes(everything), 9, mtime=0)
        out += ["static const uint8_t FONTS_GZ[] = {", *rows(small), "};",
                "// Vor dem ersten Text aufrufen.", "static bool loadFonts() {",
                f"  uint8_t *data = unpackFonts(FONTS_GZ, sizeof FONTS_GZ, {len(everything)});",
                "  if (!data) return false;"]
        out += [f"  {name}.data = data + {name}_START;" for name, *_ in FONTS]
        out += ["  return true;", "}", ""]
        print(f"gepackt: {len(small)} Bytes")
    path.write_text("\n".join(out))


generate(OUT / "opensans.h", 1, packed=False)
generate(OUT / "opensans7.h", 1.5, packed=True)
