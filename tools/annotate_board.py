#!/usr/bin/env python3
"""Draw labels on the SN110 board photo for the docs.

Reads  docs/hardware/img/board-top.jpg            (clean photo, no metadata)
Writes docs/hardware/img/board-top-annotated.jpg

Positions are fractions of the image width/height, so they survive resizing.
To correct a label, edit the tables below and re-run:

    pip install pillow
    python3 tools/annotate_board.py

To replace the photo itself, strip its metadata first (phone photos usually
carry GPS coordinates), e.g.:

    python3 tools/annotate_board.py --import-photo IMG_1234.jpeg

Copyright (c) 2026 SN110 Open Firmware Contributors
SPDX-License-Identifier: MIT
"""

import argparse
import os

from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
IMG_DIR = os.path.join(HERE, '..', 'docs', 'hardware', 'img')
CLEAN = os.path.join(IMG_DIR, 'board-top.jpg')
ANNOTATED = os.path.join(IMG_DIR, 'board-top-annotated.jpg')
WIDTH = 2000          # published width in pixels

# Reference size of the photo the coordinates were measured on
REF_W, REF_H = 3060, 2628

JTAG = (40, 200, 255)       # cyan
POWER = (255, 215, 0)       # yellow
DANGER = (255, 80, 80)      # red
CHIP = (255, 255, 255)      # white

# (text, x, y, [(target x, target y), ...], colour[, align[, size]])
# Coordinates in pixels of the 3060 x 2628 reference photo. align is 'left'
# (x = left edge, the default), 'right' (x = right edge) or 'center'. size
# is the font size (default 40). Text may contain newlines. A leader leaves
# from the top or bottom edge if its target is above or below the label,
# otherwise from the side facing it.
U9_PINS = [2731, 2787, 2837, 2887, 2937]     # pin x positions, legs end at y ~975
LABELS = [
    # JTAG pads, top to bottom (pins increase downward from 157)
    ("JTAG 1  TDO (pin 170)", 430, 1190, [(203, 1354)], JTAG),
    ("JTAG 2  TDI (pin 171)", 430, 1270, [(203, 1407)], JTAG),
    ("JTAG 3  TMS (pin 172)", 430, 1350, [(203, 1457)], JTAG),
    ("JTAG 4  TCK (pin 173)", 430, 1430, [(203, 1504)], JTAG),
    ("JTAG 5  TRST* (pin 174)", 430, 1510, [(203, 1553)], JTAG),
    # LM2576 (U9): numbered tags under each pin, plus a legend (no leaders)
    *[(str(n), x, 995, [], DANGER if n <= 2 else POWER, 'center', 30)
      for n, x in enumerate(U9_PINS, 1)],
    ("U9 LM2576HVS-3.3", 2850, 475, [], POWER, 'center'),
    ("U9 pins", 2560, 1050, [], POWER, 'right', 34),
    ("1  VIN (~48 V)", 2560, 1125, [], DANGER, 'right'),
    ("2  switch out, NOT 3.3 V", 2560, 1200, [], DANGER, 'right'),
    ("3  GND (and tab)", 2560, 1275, [], POWER, 'right'),
    ("4  FEEDBACK = 3.3 V", 2560, 1350, [], POWER, 'right'),
    ("5  ON/OFF", 2560, 1425, [], POWER, 'right'),
    # Through-hole points of the two electrolytics on the back of the board
    ("Input cap (back)\n100 µF / 100 V", 2995, 1235, [(2722, 1151), (2863, 1151)], DANGER, 'right'),
    ("Output cap (back)\n2200 µF / 25 V", 2740, 2215, [(2797, 2184), (2788, 2334)], POWER, 'right'),
    # Main parts
    ("U1 NS7520 CPU (pin 157 top-left)", 520, 1890, [], CHIP),
    ("U5 4 MB flash (sticker = firmware version)", 700, 1040, [], CHIP),
    ("U7, U15 SDRAM (2 x 8 MB)", 640, 560, [], CHIP),
    ("U10 Ethernet PHY", 1430, 1000, [(1960, 990)], CHIP),
    ("U3, U4 DMX (RS-485)", 1480, 2160, [], CHIP),
    ("L14 inductor", 2290, 760, [(2512, 827)], POWER),
]

# Circles drawn around pads / solder points: (x, y, radius, colour)
MARKERS = [(203, y, 22, JTAG) for y in (1354, 1407, 1457, 1504, 1553)] + [
    (2722, 1151, 30, DANGER), (2863, 1151, 30, DANGER),
    (2797, 2184, 30, POWER), (2788, 2334, 30, POWER),
]


def font(size):
    for path in ('/System/Library/Fonts/Supplemental/Arial Bold.ttf',
                 '/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf',
                 '/Library/Fonts/Arial Bold.ttf'):
        if os.path.exists(path):
            return ImageFont.truetype(path, size)
    return ImageFont.load_default()


def import_photo(src):
    """Copy a photo into the docs without any metadata, resized to WIDTH."""
    im = Image.open(src).convert('RGB')
    im = im.resize((WIDTH, round(im.height * WIDTH / im.width)), Image.LANCZOS)
    clean = Image.frombytes('RGB', im.size, im.tobytes())   # pixels only: no EXIF/GPS
    os.makedirs(IMG_DIR, exist_ok=True)
    clean.save(CLEAN, quality=88, optimize=True)
    print(f"Wrote {CLEAN} ({clean.width}x{clean.height}, no metadata)")


def annotate():
    im = Image.open(CLEAN).convert('RGB')
    sx, sy = im.width / REF_W, im.height / REF_H
    draw = ImageDraw.Draw(im, 'RGBA')
    pad = round(8 * sx)

    for x, y, r, colour in MARKERS:
        x, y, r = x * sx, y * sy, r * sx
        draw.ellipse((x - r, y - r, x + r, y + r), outline=colour, width=max(2, round(5 * sx)))

    for text, lx, ly, targets, colour, *rest in LABELS:
        align = rest[0] if rest else 'left'
        f = font(round((rest[1] if len(rest) > 1 else 40) * sx))
        lx, ly = lx * sx, ly * sy
        box = draw.multiline_textbbox((0, 0), text, font=f, align=align)
        w, h = box[2] - box[0], box[3] - box[1]
        left = {'right': lx - w, 'center': lx - w / 2}.get(align, lx)
        origin = (left - box[0], ly - box[1])
        box = (left - pad, ly - pad, left + w + pad, ly + h + pad)
        for tx, ty in targets:
            tx, ty = tx * sx, ty * sy
            if box[0] <= tx <= box[2] and ty < box[1]:
                start = (tx, box[1])                     # straight up
            elif box[0] <= tx <= box[2] and ty > box[3]:
                start = (tx, box[3])                     # straight down
            else:
                start = (box[0] if tx < box[0] else box[2], (box[1] + box[3]) / 2)
            draw.line((*start, tx, ty), fill=colour, width=max(2, round(4 * sx)))
        draw.rectangle(box, fill=(0, 0, 0, 190), outline=colour, width=max(1, round(3 * sx)))
        draw.multiline_text(origin, text, font=f, fill=colour, align=align,
                            spacing=round(6 * sx))

    im.save(ANNOTATED, quality=88, optimize=True)
    print(f"Wrote {ANNOTATED}")


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('--import-photo', metavar='PHOTO',
                        help='Replace board-top.jpg with this photo (metadata stripped)')
    args = parser.parse_args()
    if args.import_photo:
        import_photo(args.import_photo)
    annotate()
