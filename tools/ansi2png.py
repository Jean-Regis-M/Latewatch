#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Render captured terminal output (with ANSI colours) to a PNG.

Used to turn `lw_top -n 1 > frame.ansi` captures from a QNX target into
images for documentation. The text is reproduced exactly as captured.

Usage: ansi2png.py in.ansi out.png [title] [font.ttf] [bold.ttf]
"""
import re
import sys

from PIL import Image, ImageDraw, ImageFont

BG = (13, 17, 23)
FG = (201, 209, 217)
COLOURS = {"31": (255, 107, 107), "32": (86, 211, 100), "33": (227, 179, 65),
           "36": (88, 196, 220)}
DIM = (110, 118, 129)
SGR = re.compile(r"\x1b\[([0-9;]*)m")


def spans(line):
    """Yield (text, colour, bold) runs for one line."""
    colour, bold, pos = FG, False, 0
    for m in SGR.finditer(line):
        if m.start() > pos:
            yield line[pos:m.start()], colour, bold
        codes = m.group(1).split(";") if m.group(1) else ["0"]
        for c in codes:
            if c in ("", "0"):
                colour, bold = FG, False
            elif c == "1":
                bold = True
            elif c == "2":
                colour = DIM
            elif c in COLOURS:
                colour = COLOURS[c]
        pos = m.end()
    if pos < len(line):
        yield line[pos:], colour, bold


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    src, dst = sys.argv[1], sys.argv[2]
    title = sys.argv[3] if len(sys.argv) > 3 else ""
    regular = sys.argv[4] if len(sys.argv) > 4 else "C:/Windows/Fonts/consola.ttf"
    boldf = sys.argv[5] if len(sys.argv) > 5 else "C:/Windows/Fonts/consolab.ttf"
    size = 18
    font, fbold = ImageFont.truetype(regular, size), ImageFont.truetype(boldf, size)
    text = open(src, encoding="utf-8", errors="replace").read()
    text = text.replace("\x1b[H\x1b[2J", "")
    lines = text.rstrip("\n").split("\n")
    cw = font.getbbox("M")[2]
    lh = int(size * 1.45)
    width = max(len(SGR.sub("", ln)) for ln in lines) * cw + 48
    top = 52 if title else 24
    img = Image.new("RGB", (max(width, 900), top + lh * len(lines) + 24), BG)
    d = ImageDraw.Draw(img)
    if title:
        d.rectangle([0, 0, img.width, 36], fill=(22, 27, 34))
        for i, c in enumerate([(255, 95, 86), (255, 189, 46), (39, 201, 63)]):
            d.ellipse([16 + i * 22, 12, 28 + i * 22, 24], fill=c)
        d.text((92, 9), title, font=font, fill=DIM)
    y = top
    for ln in lines:
        x = 24
        for chunk, colour, bold in spans(ln):
            d.text((x, y), chunk, font=fbold if bold else font, fill=colour)
            x += cw * len(chunk)
        y += lh
    img.save(dst)
    return 0


if __name__ == "__main__":
    sys.exit(main())
