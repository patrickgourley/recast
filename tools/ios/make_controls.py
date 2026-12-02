#!/usr/bin/env python3
"""Builds the touch-control atlas from the game's own pause-menu art.

Usage: make_controls.py <menu.png 1024x768> <out.rgba> [preview.png]

The pause menu (rendered by the native build from the user's game files, see make_controls.sh)
holds gold-ringed icons; each control is cut out with a soft circular mask. The output is raw
RGBA (little-endian u32 width, u32 height, then pixels), cells of 128x128 in this order:
  0 cast (the Flipendo spell icon)  1 potion  2 map (the eye)  3 menu (the parchment and quill)
  4 jump (gold double chevron)      5 skip (gold skip-forward)  6 stick ring  7 stick knob
Jump and skip have no icon in the game's menus, so they are drawn in the same style: a gold ring
around a dark disc with a gold glyph.
"""
import struct
import sys

from PIL import Image, ImageDraw, ImageFilter

CELL = 128


def circle_icon(src, cx, cy, r):
    box = (cx - r, cy - r, cx + r, cy + r)
    icon = src.crop(box).convert("RGBA").resize((CELL, CELL), Image.LANCZOS)
    mask = Image.new("L", (CELL * 4, CELL * 4), 0)
    ImageDraw.Draw(mask).ellipse((8, 8, CELL * 4 - 8, CELL * 4 - 8), fill=255)
    mask = mask.resize((CELL, CELL), Image.LANCZOS).filter(ImageFilter.GaussianBlur(0.8))
    icon.putalpha(mask)
    return icon


# The menu rings' gold.
GOLD_LIGHT, GOLD_DARK = (240, 212, 128), (138, 96, 30)


def gold_ring(knob):
    light, dark = GOLD_LIGHT, GOLD_DARK
    size = CELL * 4
    img = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    if knob:
        for i in range(60):
            t = i / 59
            col = tuple(int(dark[k] + (light[k] - dark[k]) * t) for k in range(3)) + (255,)
            inset = 70 + i * 2
            d.ellipse((inset, inset, size - inset, size - inset), fill=col)
    else:
        d.ellipse((12, 12, size - 12, size - 12), fill=(20, 18, 52, 110))
        for i in range(28):
            t = abs(i - 14) / 14
            col = tuple(int(light[k] + (dark[k] - light[k]) * t) for k in range(3)) + (255,)
            d.ellipse((12 + i, 12 + i, size - 12 - i, size - 12 - i), outline=col, width=2)
    return img.resize((CELL, CELL), Image.LANCZOS)


def glyph_icon(kind):
    size = CELL * 4
    img = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    d.ellipse((10, 10, size - 10, size - 10), fill=(22, 20, 58, 235))
    for i in range(40):
        t = abs(i - 20) / 20
        col = tuple(int(GOLD_LIGHT[k] + (GOLD_DARK[k] - GOLD_LIGHT[k]) * t) for k in range(3)) + (255,)
        d.ellipse((10 + i, 10 + i, size - 10 - i, size - 10 - i), outline=col, width=2)
    c = size / 2
    if kind == "jump":
        shapes = []
        for dy in (-62, 62):
            y = c + dy
            shapes.append([(c - 120, y + 50), (c, y - 70), (c + 120, y + 50), (c + 120, y + 105), (c, y - 15), (c - 120, y + 105)])
    else:
        shapes = [[(c - 150, c - 110), (c - 20, c), (c - 150, c + 110)],
                  [(c - 30, c - 110), (c + 100, c), (c - 30, c + 110)],
                  [(c + 105, c - 110), (c + 145, c - 110), (c + 145, c + 110), (c + 105, c + 110)]]
    glyph = Image.new("L", (size, size), 0)
    gd = ImageDraw.Draw(glyph)
    for poly in shapes:
        gd.polygon(poly, fill=255)
    outline = glyph.filter(ImageFilter.MaxFilter(13))
    shade = Image.new("RGBA", (size, size), (40, 26, 6, 255))
    img.paste(shade, (0, 0), outline)
    gold = Image.new("RGBA", (size, size))
    gp = gold.load()
    for y in range(size):
        t = y / size
        col = tuple(int(GOLD_LIGHT[k] + (GOLD_DARK[k] - GOLD_LIGHT[k]) * t) for k in range(3)) + (255,)
        for x in range(size):
            gp[x, y] = col
    img.paste(gold, (0, 0), glyph)
    return img.resize((CELL, CELL), Image.LANCZOS)


def main():
    src = Image.open(sys.argv[1]).convert("RGBA")
    if src.size != (1024, 768):
        sys.exit("expected a 1024x768 pause-menu capture")
    cells = [
        circle_icon(src, 282, 453, 54),
        circle_icon(src, 96, 80, 45),
        circle_icon(src, 870, 578, 44),
        circle_icon(src, 152, 578, 44),
        glyph_icon("jump"),
        glyph_icon("skip"),
        gold_ring(False),
        gold_ring(True),
    ]
    atlas = Image.new("RGBA", (CELL * 4, CELL * 2), (0, 0, 0, 0))
    for i, c in enumerate(cells):
        atlas.paste(c, ((i % 4) * CELL, (i // 4) * CELL))
    with open(sys.argv[2], "wb") as f:
        f.write(struct.pack("<II", atlas.width, atlas.height))
        f.write(atlas.tobytes())
    if len(sys.argv) > 3:
        preview = Image.new("RGBA", atlas.size, (60, 90, 60, 255))
        preview.alpha_composite(atlas)
        preview.save(sys.argv[3])


if __name__ == "__main__":
    main()
