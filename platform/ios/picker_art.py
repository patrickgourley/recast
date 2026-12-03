#!/usr/bin/env python3
"""Art for the combined app (several games in one app): the game picker's cards and background, and
the app icon, in the touch controls' gold-on-midnight style (controls_art.py).

    picker_art.py card <game icon.png> <series> <title> <out.bmp>
    picker_art.py background <out.bmp>
    picker_art.py icon <out.png> <game icon.png>...

Cards and the background are BMPs, which the runtime loads with SDL alone (recomp/runtime/picker.inc).
"""
import math
import random
import sys

from PIL import Image, ImageDraw, ImageFilter, ImageFont

from controls_art import _gold

FONT = "/System/Library/Fonts/Supplemental/Georgia Bold.ttf"
FONT_ITALIC = "/System/Library/Fonts/Supplemental/Georgia Italic.ttf"
MIDNIGHT = (22, 20, 58)


def midnight(w, h):
    """A dark radial gradient with faint gold dust."""
    img = Image.new("RGB", (w, h))
    px = img.load()
    cx, cy, r = w / 2, h * 0.45, math.hypot(w, h) / 2
    for y in range(h):
        for x in range(w):
            t = min(1.0, math.hypot(x - cx, y - cy) / r)
            px[x, y] = tuple(int(a + (b - a) * t) for a, b in zip((38, 33, 86), (6, 5, 16)))
    dust = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    d = ImageDraw.Draw(dust)
    rng = random.Random(4)
    for _ in range(w * h // 9000):
        x, y, s = rng.uniform(0, w), rng.uniform(0, h), rng.uniform(0.6, 2.2)
        d.ellipse((x - s, y - s, x + s, y + s), fill=(240, 212, 128, rng.randint(25, 110)))
    img.paste(dust.filter(ImageFilter.GaussianBlur(0.6)), (0, 0), dust.filter(ImageFilter.GaussianBlur(0.6)))
    return img


def gold_frame(img, box, width):
    """A bevelled gold frame just inside box."""
    d = ImageDraw.Draw(img)
    x0, y0, x1, y1 = box
    for i in range(width):
        d.rectangle((x0 + i, y0 + i, x1 - i, y1 - i), outline=_gold(abs(i - width / 2) / (width / 2))[:3])
    d.rectangle((x0 + width, y0 + width, x1 - width, y1 - width), outline=(40, 26, 6))


def text_centred(d, cx, y, text, font, fill):
    w = d.textlength(text, font=font)
    d.text((cx - w / 2, y), text, font=font, fill=fill)


def card(icon_path, series, title, out):
    w, h, frame = 600, 780, 26
    img = Image.new("RGB", (w, h), MIDNIGHT)
    art = Image.open(icon_path).convert("RGB")
    aw, ah = w - 2 * frame, 572
    scale = max(aw / art.width, ah / art.height)
    art = art.resize((round(art.width * scale), round(art.height * scale)), Image.LANCZOS)
    left, top = (art.width - aw) // 2, (art.height - ah) // 2
    img.paste(art.crop((left, top, left + aw, top + ah)), (frame, frame))
    gold_frame(img, (0, 0, w - 1, h - 1), frame)
    d = ImageDraw.Draw(img)
    d.line((frame, frame + ah, w - frame, frame + ah), fill=_gold(0.3)[:3], width=4)
    plaque_top = frame + ah
    text_centred(d, w / 2, plaque_top + 30, series.upper(), ImageFont.truetype(FONT, 26), (200, 176, 110))
    size = 46
    font = ImageFont.truetype(FONT, size)
    while d.textlength(title, font=font) > w - 2 * frame - 40 and size > 20:
        size -= 2
        font = ImageFont.truetype(FONT, size)
    text_centred(d, w / 2, plaque_top + 74, title, font, _gold(0.15)[:3])
    img.save(out)


def background(out):
    w, h = 1920, 1080
    img = midnight(w, h)
    d = ImageDraw.Draw(img)
    text_centred(d, w / 2, 70, "Choose a game", ImageFont.truetype(FONT_ITALIC, 64), _gold(0.2)[:3])
    img.save(out)


def icon(out, icons):
    size = 1024
    img = midnight(size, size).convert("RGBA")
    n = len(icons)
    tile = 430 if n >= 3 else 600
    angles = [0] if n == 1 else [14 - 28 * i / (n - 1) for i in range(n)]
    order = sorted(range(n), key=lambda i: -abs(i - (n - 1) / 2))  # the middle tile goes on top
    for i in order:
        t = Image.new("RGB", (tile, tile), MIDNIGHT)
        art = Image.open(icons[i]).convert("RGB").resize((tile - 36, tile - 36), Image.LANCZOS)
        t.paste(art, (18, 18))
        gold_frame(t, (0, 0, tile - 1, tile - 1), 18)
        t = t.convert("RGBA").rotate(angles[i], resample=Image.BICUBIC, expand=True)
        cx = size / 2 + (i - (n - 1) / 2) * 300
        cy = size / 2 + 20 + abs(i - (n - 1) / 2) * 30
        shadow = Image.new("RGBA", t.size, (0, 0, 0, 0))
        shadow.paste((0, 0, 0, 150), (0, 0), t)
        shadow = shadow.filter(ImageFilter.GaussianBlur(16))
        img.alpha_composite(shadow, (int(cx - t.width / 2) + 10, int(cy - t.height / 2) + 16))
        img.alpha_composite(t, (int(cx - t.width / 2), int(cy - t.height / 2)))
    img.convert("RGB").save(out)


if __name__ == "__main__":
    args = sys.argv[1:]
    if len(args) == 5 and args[0] == "card":
        card(args[1], args[2], args[3], args[4])
    elif len(args) == 2 and args[0] == "background":
        background(args[1])
    elif len(args) >= 3 and args[0] == "icon":
        icon(args[1], args[2:])
    else:
        sys.exit(__doc__)
