#!/usr/bin/env python3
"""Extract the largest icon from a Windows PE's resources and write it as PNG (via macOS sips).

Usage: exe_icon.py <file.exe> <out.png>
"""
import os
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
from pevtable import PE


def resources(pe):
    opt = struct.unpack_from("<I", pe.data, 0x3C)[0] + 24
    rva = struct.unpack_from("<I", pe.data, opt + 96 + 8 * 2)[0]
    base = pe.off(rva)
    out = {}

    def walk(off, path):
        named, ids = struct.unpack_from("<HH", pe.data, off + 12)
        for i in range(named + ids):
            name, target = struct.unpack_from("<II", pe.data, off + 16 + 8 * i)
            key = path + [name & 0x7FFFFFFF if not name & 0x80000000 else -1]
            if target & 0x80000000:
                walk(base + (target & 0x7FFFFFFF), key)
            else:
                data_rva, size = struct.unpack_from("<II", pe.data, base + target)
                out[tuple(key)] = pe.data[pe.off(data_rva):pe.off(data_rva) + size]

    walk(base, [])
    return out


def main():
    pe = PE(sys.argv[1])
    res = resources(pe)
    icons = {k[1]: v for k, v in res.items() if k[0] == 3}
    groups = [v for k, v in res.items() if k[0] == 14]
    if not groups:
        sys.exit("no icon group")
    group = groups[0]
    count = struct.unpack_from("<H", group, 4)[0]
    best = None
    for i in range(count):
        w, h, colors, _, planes, bpp, size, ident = struct.unpack_from("<BBBBHHIH", group, 6 + 14 * i)
        score = ((w or 256) * (h or 256), bpp)
        if ident in icons and (best is None or score > best[0]):
            best = (score, w, h, colors, planes, bpp, ident)
    _, w, h, colors, planes, bpp, ident = best
    image = icons[ident]
    ico = struct.pack("<HHH", 0, 1, 1) + struct.pack("<BBBBHHII", w, h, colors, 0, planes, bpp, len(image), 22) + image
    with tempfile.TemporaryDirectory() as tmp:
        path = os.path.join(tmp, "icon.ico")
        open(path, "wb").write(ico)
        subprocess.run(["sips", "-s", "format", "png", path, "--out", sys.argv[2]], check=True, capture_output=True)
    print(f"icon {w or 256}x{h or 256} {bpp}bpp")


if __name__ == "__main__":
    main()
