#!/usr/bin/env python3
"""HP1's app icon: the title from its main menu, on a blurred copy of the menu's sky.

Usage: make_icon.py <main menu 1024x768> <out.png>
"""
import sys

from PIL import Image, ImageFilter

menu = Image.open(sys.argv[1]).convert("RGB")
icon = menu.resize((1024, 1024), Image.LANCZOS).filter(ImageFilter.GaussianBlur(24))
title = menu.crop((30, 0, 1000, 600))
h = round(title.height * 1024 / title.width)
title = title.resize((1024, h), Image.LANCZOS)
fade = Image.new("L", (1024, h))
fade.putdata([int(255 * min(1.0, y / 90, (h - 1 - y) / 90)) for y in range(h) for _ in range(1024)])
icon.paste(title, (0, (1024 - h) // 2), fade)
icon.save(sys.argv[2])
