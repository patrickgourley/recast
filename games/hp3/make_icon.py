#!/usr/bin/env python3
"""HP3's app icon: Harry, Ron and Hermione from its main menu, on a blurred copy of the menu.

Usage: make_icon.py <main menu 1024x768> <out.png>
"""
import sys

from PIL import Image, ImageFilter

menu = Image.open(sys.argv[1]).convert("RGB")
icon = menu.crop((540, 150, 1024, 634)).resize((1024, 1024), Image.LANCZOS).filter(ImageFilter.GaussianBlur(28))
trio = menu.crop((596, 212, 1000, 572))
trio = trio.resize((1000, round(trio.height * 1000 / trio.width)), Image.LANCZOS)
fade = Image.new("L", trio.size)
w, h = trio.size
fade.putdata([int(255 * min(1.0, x / 60, (w - 1 - x) / 60, y / 60, (h - 1 - y) / 60)) for y in range(h) for x in range(w)])
icon.paste(trio, ((1024 - w) // 2, (1024 - h) // 2 + 40), fade)
icon.save(sys.argv[2])
