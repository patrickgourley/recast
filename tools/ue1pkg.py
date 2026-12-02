#!/usr/bin/env python3
"""Inspect Unreal Engine 1 packages (.u/.utx/.uax/.unr).

Usage:
  ue1pkg.py summary <package>
  ue1pkg.py exports <package> [--class NAME] [--name NAME]
  ue1pkg.py hexdump <package> <export-name> [--bytes N]
"""
import argparse
import struct
import sys


class Reader:
    def __init__(self, data, pos=0):
        self.data = data
        self.pos = pos

    def u8(self):
        v = self.data[self.pos]
        self.pos += 1
        return v

    def u16(self):
        v = struct.unpack_from("<H", self.data, self.pos)[0]
        self.pos += 2
        return v

    def u32(self):
        v = struct.unpack_from("<I", self.data, self.pos)[0]
        self.pos += 4
        return v

    def i32(self):
        v = struct.unpack_from("<i", self.data, self.pos)[0]
        self.pos += 4
        return v

    def index(self):
        b0 = self.u8()
        neg = b0 & 0x80
        value = b0 & 0x3F
        if b0 & 0x40:
            shift = 6
            while True:
                b = self.u8()
                value |= (b & 0x7F) << shift
                shift += 7
                if not b & 0x80:
                    break
        return -value if neg else value

    def name_string(self, version):
        if version >= 64:
            length = self.index()
            raw = self.data[self.pos:self.pos + length]
            self.pos += length
            return raw.rstrip(b"\0").decode("latin-1")
        end = self.data.index(b"\0", self.pos)
        raw = self.data[self.pos:end]
        self.pos = end + 1
        return raw.decode("latin-1")


class Package:
    def __init__(self, path):
        self.data = open(path, "rb").read()
        r = Reader(self.data)
        if r.u32() != 0x9E2A83C1:
            raise SystemExit(f"{path}: not an Unreal package")
        self.version = r.u16()
        self.licensee = r.u16()
        self.flags = r.u32()
        name_count, name_offset = r.u32(), r.u32()
        export_count, export_offset = r.u32(), r.u32()
        import_count, import_offset = r.u32(), r.u32()

        r.pos = name_offset
        self.names = []
        for _ in range(name_count):
            self.names.append(r.name_string(self.version))
            r.u32()

        r.pos = import_offset
        self.imports = []
        for _ in range(import_count):
            class_package = self.names[r.index()]
            class_name = self.names[r.index()]
            outer = r.i32()
            name = self.names[r.index()]
            self.imports.append((class_package, class_name, outer, name))

        r.pos = export_offset
        self.exports = []
        for _ in range(export_count):
            class_ref = r.index()
            super_ref = r.index()
            outer = r.i32()
            name = self.names[r.index()]
            flags = r.u32()
            size = r.index()
            offset = r.index() if size > 0 else 0
            self.exports.append(dict(class_ref=class_ref, super_ref=super_ref, outer=outer,
                                     name=name, flags=flags, size=size, offset=offset))

    def ref_name(self, ref):
        if ref == 0:
            return "Class"
        if ref < 0:
            return self.imports[-ref - 1][3]
        return self.exports[ref - 1]["name"]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("command", choices=["summary", "exports", "hexdump"])
    ap.add_argument("package")
    ap.add_argument("export", nargs="?")
    ap.add_argument("--class", dest="cls")
    ap.add_argument("--name")
    ap.add_argument("--bytes", type=int, default=256)
    args = ap.parse_args()

    pkg = Package(args.package)
    if args.command == "summary":
        print(f"version={pkg.version} licensee={pkg.licensee} names={len(pkg.names)} "
              f"imports={len(pkg.imports)} exports={len(pkg.exports)}")
        counts = {}
        for e in pkg.exports:
            c = pkg.ref_name(e["class_ref"])
            counts[c] = counts.get(c, 0) + 1
        for c, n in sorted(counts.items(), key=lambda kv: -kv[1])[:30]:
            print(f"  {n:6d} {c}")
    elif args.command == "exports":
        for e in pkg.exports:
            c = pkg.ref_name(e["class_ref"])
            if args.cls and c != args.cls:
                continue
            if args.name and e["name"] != args.name:
                continue
            print(f"{e['name']:40s} {c:20s} size={e['size']:8d} offset={e['offset']}")
    else:
        matches = [e for e in pkg.exports if e["name"] == args.export]
        if not matches:
            sys.exit(f"no export named {args.export}")
        e = matches[0]
        chunk = pkg.data[e["offset"]:e["offset"] + min(e["size"], args.bytes)]
        print(f"{e['name']} class={pkg.ref_name(e['class_ref'])} offset={e['offset']} size={e['size']}")
        for i in range(0, len(chunk), 16):
            row = chunk[i:i + 16]
            print(f"{e['offset'] + i:08x}  {row.hex(' '):48s}  "
                  + "".join(chr(b) if 32 <= b < 127 else "." for b in row))


if __name__ == "__main__":
    main()
