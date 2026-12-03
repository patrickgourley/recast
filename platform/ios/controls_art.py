#!/usr/bin/env python3
"""Touch-control art for the iPhone/iPad builds: an atlas the runtime draws over the game
(recomp/runtime/touch.inc).

The atlas is raw RGBA (little-endian u32 width, u32 height, then pixels), cells of 128x128 in this
order: 0 cast, 1 potion, 2 map, 3 menu, 4 jump, 5 skip, 6 stick ring, 7 stick knob, and optionally
8 use (a hand, for a game whose skip key is also its "use" key in play).

Games can cut icons from their own menu art (games/hp2/make_controls.py does); this module also
draws a full set in the same style, a gold ring around a dark disc with a gold glyph:

    controls_art.py glyphs <out.rgba> [preview.png]
    controls_art.py glyphs+use <out.rgba> [preview.png]     (adds the use icon)
"""
import math
import struct
import sys

from PIL import Image, ImageDraw, ImageFilter

CELL = 128
GOLD_LIGHT, GOLD_DARK = (240, 212, 128), (138, 96, 30)


def circle_icon(src, cx, cy, r):
    """An icon cut out of a game screenshot with a soft circular mask."""
    box = (cx - r, cy - r, cx + r, cy + r)
    icon = src.crop(box).convert("RGBA").resize((CELL, CELL), Image.LANCZOS)
    mask = Image.new("L", (CELL * 4, CELL * 4), 0)
    ImageDraw.Draw(mask).ellipse((8, 8, CELL * 4 - 8, CELL * 4 - 8), fill=255)
    mask = mask.resize((CELL, CELL), Image.LANCZOS).filter(ImageFilter.GaussianBlur(0.8))
    icon.putalpha(mask)
    return icon


def _gold(t):
    return tuple(int(GOLD_LIGHT[k] + (GOLD_DARK[k] - GOLD_LIGHT[k]) * t) for k in range(3)) + (255,)


def gold_ring(knob):
    """The stick's ring, or its knob."""
    size = CELL * 4
    img = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    if knob:
        for i in range(60):
            inset = 70 + i * 2
            d.ellipse((inset, inset, size - inset, size - inset), fill=_gold(1 - i / 59))
    else:
        d.ellipse((12, 12, size - 12, size - 12), fill=(20, 18, 52, 110))
        for i in range(28):
            d.ellipse((12 + i, 12 + i, size - 12 - i, size - 12 - i), outline=_gold(abs(i - 14) / 14), width=2)
    return img.resize((CELL, CELL), Image.LANCZOS)


def _rotated_bar(x0, y0, x1, y1, width):
    dx, dy = x1 - x0, y1 - y0
    n = math.hypot(dx, dy)
    ox, oy = -dy / n * width / 2, dx / n * width / 2
    return [(x0 + ox, y0 + oy), (x1 + ox, y1 + oy), (x1 - ox, y1 - oy), (x0 - ox, y0 - oy)]


def _star(cx, cy, outer, inner, points=4):
    pts = []
    for i in range(points * 2):
        a = math.pi * i / points - math.pi / 2
        r = outer if i % 2 == 0 else inner
        pts.append((cx + r * math.cos(a), cy + r * math.sin(a)))
    return pts


def _glyph_shapes(kind, c):
    if kind == "jump":
        return [[(c - 120, c + dy + 50), (c, c + dy - 70), (c + 120, c + dy + 50), (c + 120, c + dy + 105), (c, c + dy - 15),
                 (c - 120, c + dy + 105)] for dy in (-62, 62)]
    if kind == "skip":
        return [[(c - 150, c - 110), (c - 20, c), (c - 150, c + 110)],
                [(c - 30, c - 110), (c + 100, c), (c - 30, c + 110)],
                [(c + 105, c - 110), (c + 145, c - 110), (c + 145, c + 110), (c + 105, c + 110)]]
    if kind == "wand":
        return [_rotated_bar(c - 140, c + 140, c + 40, c - 40, 46), _star(c + 85, c - 85, 95, 30)]
    if kind == "menu":  # an open book
        return [[(c - 160, c - 95), (c - 12, c - 70), (c - 12, c + 120), (c - 160, c + 95)],
                [(c + 160, c - 95), (c + 12, c - 70), (c + 12, c + 120), (c + 160, c + 95)]]
    if kind == "potion":
        return [[(c - 40, c - 150), (c + 40, c - 150), (c + 40, c - 60), (c + 120, c + 40), (c + 120, c + 140),
                 (c - 120, c + 140), (c - 120, c + 40), (c - 40, c - 60)]]
    if kind == "map":
        return [[(c - 160, c - 100), (c - 55, c - 130), (c + 55, c - 100), (c + 160, c - 130), (c + 160, c + 100),
                 (c + 55, c + 130), (c - 55, c + 100), (c - 160, c + 130)]]
    if kind == "use":  # an open hand
        fingers = [_rotated_bar(c + x, c - 20, c + x + lean, c - top, 44) for x, lean, top in
                   ((-78, -14, 128), (-26, -4, 160), (26, 4, 152), (78, 14, 118))]
        palm = [(c - 100, c - 40), (c + 100, c - 40), (c + 96, c + 70), (c + 60, c + 140), (c - 60, c + 140), (c - 96, c + 70)]
        return fingers + [palm, _rotated_bar(c - 80, c + 70, c - 160, c - 10, 46)]
    raise ValueError(kind)


def glyph_icon(kind):
    """A gold ring around a dark disc with a gold glyph: jump, skip, wand, menu, potion, map or use."""
    size = CELL * 4
    img = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    d.ellipse((10, 10, size - 10, size - 10), fill=(22, 20, 58, 235))
    for i in range(40):
        d.ellipse((10 + i, 10 + i, size - 10 - i, size - 10 - i), outline=_gold(abs(i - 20) / 20), width=2)
    shapes = _glyph_shapes(kind, size / 2)
    xs = [x for poly in shapes for x, _ in poly]
    ys = [y for poly in shapes for _, y in poly]
    dx, dy = size / 2 - (min(xs) + max(xs)) / 2, size / 2 - (min(ys) + max(ys)) / 2
    glyph = Image.new("L", (size, size), 0)
    gd = ImageDraw.Draw(glyph)
    for poly in shapes:
        gd.polygon([(x + dx, y + dy) for x, y in poly], fill=255)
    outline = glyph.filter(ImageFilter.MaxFilter(13))
    img.paste(Image.new("RGBA", (size, size), (40, 26, 6, 255)), (0, 0), outline)
    gold = Image.new("RGBA", (size, size))
    gp = gold.load()
    for y in range(size):
        col = _gold(y / size)
        for x in range(size):
            gp[x, y] = col
    img.paste(gold, (0, 0), glyph)
    return img.resize((CELL, CELL), Image.LANCZOS)


def write_atlas(cells, out, preview=None):
    atlas = Image.new("RGBA", (CELL * 4, CELL * ((len(cells) + 3) // 4)), (0, 0, 0, 0))
    for i, c in enumerate(cells):
        atlas.paste(c, ((i % 4) * CELL, (i // 4) * CELL))
    with open(out, "wb") as f:
        f.write(struct.pack("<II", atlas.width, atlas.height))
        f.write(atlas.tobytes())
    if preview:
        shown = Image.new("RGBA", atlas.size, (60, 90, 60, 255))
        shown.alpha_composite(atlas)
        shown.save(preview)


def glyph_cells(use=False):
    cells = [glyph_icon("wand"), glyph_icon("potion"), glyph_icon("map"), glyph_icon("menu"),
             glyph_icon("jump"), glyph_icon("skip"), gold_ring(False), gold_ring(True)]
    return cells + [glyph_icon("use")] if use else cells


if __name__ == "__main__":
    if len(sys.argv) < 3 or sys.argv[1] not in ("glyphs", "glyphs+use"):
        sys.exit(__doc__)
    write_atlas(glyph_cells(sys.argv[1] == "glyphs+use"), sys.argv[2], sys.argv[3] if len(sys.argv) > 3 else None)
