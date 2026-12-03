#!/usr/bin/env python3
"""HP2's touch-control atlas, cut from its pause menu (see make_controls.sh).

Usage: make_controls.py <menu.png 1024x768> <out.rgba> [preview.png]

The menu's gold-ringed icons give cast (the Flipendo icon), potion, map (the eye) and menu (the
parchment and quill); jump and skip have no icon in the menus, so they are drawn in the same style.
"""
import os
import sys

from PIL import Image

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "platform", "ios"))
from controls_art import circle_icon, glyph_icon, gold_ring, write_atlas  # noqa: E402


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
    write_atlas(cells, sys.argv[2], sys.argv[3] if len(sys.argv) > 3 else None)


if __name__ == "__main__":
    main()
