#!/usr/bin/env python3
"""Print the tagged default/instance properties of exports in a UE1 package.

Usage: ue1props.py <package> [--class NAME] [--name NAME] [--prop P1,P2]
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ue1pkg import Package, Reader

SIZES = {0: 1, 1: 2, 2: 4, 3: 12, 4: 16}


def read_props(pkg, export):
    r = Reader(pkg.data, export["offset"])
    if export["flags"] & 0x02000000:  # RF_HasStack: script state frame precedes the properties
        node = r.index()
        r.index()  # state node
        r.pos += 8 + 4  # probe mask, latent action
        if node != 0:
            r.index()  # code offset
    props = []
    while True:
        name = pkg.names[r.index()]
        if name == "None":
            break
        info = r.u8()
        ptype = info & 0x0F
        struct_name = pkg.names[r.index()] if ptype == 10 else None
        size_code = (info >> 4) & 7
        size = SIZES.get(size_code)
        if size is None:
            size = {5: r.u8, 6: r.u16, 7: r.u32}[size_code]()
        array_index = 0
        if info & 0x80 and ptype != 3:
            b = r.u8()
            if b & 0xC0 == 0xC0:
                array_index = ((b & 0x3F) << 24) | (r.u8() << 16) | (r.u8() << 8) | r.u8()
            elif b & 0x80:
                array_index = ((b & 0x7F) << 8) | r.u8()
            else:
                array_index = b
        raw = pkg.data[r.pos:r.pos + size]
        r.pos += size
        if ptype == 3:
            value = bool(info & 0x80)
        elif ptype == 1:
            value = raw[0]
        elif ptype == 2:
            value = struct.unpack("<i", raw)[0]
        elif ptype == 4:
            value = struct.unpack("<f", raw)[0]
        elif ptype == 5:
            value = pkg.ref_name(Reader(raw).index()) if raw else None
        elif ptype == 6:
            value = pkg.names[Reader(raw).index()]
        elif ptype == 13:
            rr = Reader(raw)
            n = rr.index()
            value = raw[rr.pos:rr.pos + abs(n)].decode("latin-1").rstrip("\0")
        elif ptype == 10 and struct_name == "Vector" and size == 12:
            value = struct.unpack("<3f", raw)
        elif ptype == 10 and struct_name == "Rotator" and size == 12:
            value = struct.unpack("<3i", raw)
        else:
            value = f"<type {ptype} {struct_name or ''} {size} bytes>"
        props.append((name, array_index, value))
    return props


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("package")
    ap.add_argument("--class", dest="cls")
    ap.add_argument("--name")
    ap.add_argument("--prop")
    args = ap.parse_args()
    pkg = Package(args.package)
    wanted = set(args.prop.split(",")) if args.prop else None
    for e in pkg.exports:
        cls = pkg.ref_name(e["class_ref"])
        if args.cls and cls != args.cls:
            continue
        if args.name and e["name"] != args.name:
            continue
        if e["size"] <= 0 or cls in ("Class", "Package", "TextBuffer"):
            continue
        try:
            props = read_props(pkg, e)
        except Exception as ex:
            print(f"{e['name']} ({cls}): parse error {ex}")
            continue
        shown = [(n, i, v) for n, i, v in props if not wanted or n in wanted]
        print(f"{e['name']} ({cls}): " + ", ".join(f"{n}{'['+str(i)+']' if i else ''}={v!r}" for n, i, v in shown))


if __name__ == "__main__":
    main()
