#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Draw the project thumbnail (3:2) used for Devpost and the README."""
import sys

from PIL import Image, ImageDraw, ImageFont

W, H = 1500, 1000
BG, PANEL = (10, 14, 22), (20, 27, 38)
TEXT, DIM = (235, 240, 246), (128, 140, 156)
CYAN, GREEN, AMBER, RED = (64, 200, 230), (80, 210, 110), (240, 180, 60), (255, 92, 92)

F = "C:/Windows/Fonts/"
def font(name, size):
    return ImageFont.truetype(F + name, size)

img = Image.new("RGB", (W, H), BG)
d = ImageDraw.Draw(img)

# subtle grid
for x in range(0, W, 50):
    d.line([(x, 0), (x, H)], fill=(14, 20, 30))
for y in range(0, H, 50):
    d.line([(0, y), (W, y)], fill=(14, 20, 30))

d.text((90, 80), "latewatch", font=font("segoeuib.ttf", 150), fill=TEXT)
d.text((96, 260), "Catch it late. Know why.", font=font("segoeui.ttf", 58), fill=CYAN)
d.text((98, 345), "Deadline supervision + timing-fault black box for QNX 8.0",
       font=font("segoeui.ttf", 34), fill=DIM)

# timeline panel
px, py, pw, ph = 90, 440, 1320, 330
d.rounded_rectangle([px, py, px + pw, py + ph], radius=24, fill=PANEL)
lab = font("consola.ttf", 28)
rows = [("sense", 0.10, 0.03, GREEN), ("compute", 0.13, 0.18, GREEN), ("actuate", 0.31, 0.03, GREEN)]
x0, x1 = px + 210, px + pw - 60
deadline = x0 + int(0.62 * (x1 - x0))
for i, (name, start, length, col) in enumerate(rows):
    y = py + 40 + i * 68
    d.text((px + 40, y + 6), name, font=lab, fill=DIM)
    d.rounded_rectangle([x0 + int(start * (x1 - x0)), y, x0 + int((start + length) * (x1 - x0)), y + 44],
                        radius=8, fill=col)
# late compute bar crossing the deadline
y = py + 40 + 68
d.rounded_rectangle([x0 + int(0.40 * (x1 - x0)), y, x0 + int(0.86 * (x1 - x0)), y + 44], radius=8, fill=RED)
d.line([(deadline, py + 25), (deadline, py + ph - 95)], fill=AMBER, width=5)
d.text((deadline + 12, py + 16), "deadline", font=lab, fill=AMBER)

# verdict chip
chip = "BLACK BOX  INTERFERENCE: pid 1691672 prio 30 held the CPU"
cf = font("consolab.ttf", 30)
cw = d.textlength(chip, font=cf)
d.rounded_rectangle([px + 40, py + ph - 70, px + 40 + cw + 40, py + ph - 20], radius=12, fill=(60, 20, 24))
d.text((px + 60, py + ph - 64), chip, font=cf, fill=RED)

# pillars
pf = font("segoeuib.ttf", 30)
pillars = [("message passing", CYAN), ("kernel trace", AMBER), ("security policy", GREEN), ("escalation ladder", RED)]
x = 90
for txt, col in pillars:
    w = d.textlength(txt, font=pf) + 48
    d.rounded_rectangle([x, 820, x + w, 880], radius=30, outline=col, width=3)
    d.text((x + 24, 828), txt, font=pf, fill=col)
    x += w + 24
d.text((92, 915), "C on QNX SDP 8.0  |  33/33 checks with the security policy enforced  |  MIT",
       font=font("segoeui.ttf", 30), fill=DIM)

img.save(sys.argv[1] if len(sys.argv) > 1 else "thumbnail.png")
