#!/usr/bin/env python3
"""Dump exported vtables (??_7Class@@6B@) from a 32-bit PE DLL, resolving slots to export names.

Usage: pevtable.py <dll> <Class> [<Class> ...]
"""
import struct
import sys


class PE:
    def __init__(self, path):
        self.data = open(path, "rb").read()
        pe = struct.unpack_from("<I", self.data, 0x3C)[0]
        nsec = struct.unpack_from("<H", self.data, pe + 6)[0]
        optsize = struct.unpack_from("<H", self.data, pe + 20)[0]
        opt = pe + 24
        self.base = struct.unpack_from("<I", self.data, opt + 28)[0]
        export_rva = struct.unpack_from("<I", self.data, opt + 96)[0]
        self.sections = []
        for i in range(nsec):
            s = opt + optsize + i * 40
            name = self.data[s:s + 8].rstrip(b"\0").decode()
            vsize, va, rawsize, rawptr = struct.unpack_from("<IIII", self.data, s + 8)
            flags = struct.unpack_from("<I", self.data, s + 36)[0]
            self.sections.append((name, va, max(vsize, rawsize), rawptr, flags))
        self.exports = {}
        self.by_rva = {}
        if export_rva:
            e = self.off(export_rva)
            nfunc, nnames, funcs, names, ords = struct.unpack_from("<IIIII", self.data, e + 20)
            for i in range(nnames):
                nrva = struct.unpack_from("<I", self.data, self.off(names) + 4 * i)[0]
                o = self.off(nrva)
                name = self.data[o:self.data.index(b"\0", o)].decode()
                ordi = struct.unpack_from("<H", self.data, self.off(ords) + 2 * i)[0]
                rva = struct.unpack_from("<I", self.data, self.off(funcs) + 4 * ordi)[0]
                self.exports[name] = rva
                self.by_rva.setdefault(rva, []).append(name)

    def section(self, rva):
        for s in self.sections:
            if s[1] <= rva < s[1] + s[2]:
                return s
        return None

    def off(self, rva):
        s = self.section(rva)
        return rva - s[1] + s[3]

    def u32(self, rva):
        return struct.unpack_from("<I", self.data, self.off(rva))[0]

    def is_code(self, va):
        s = self.section(va - self.base)
        return s is not None and s[4] & 0x20000000


def main():
    pe = PE(sys.argv[1])
    for cls in sys.argv[2:]:
        key = f"??_7{cls}@@6B@"
        rva = pe.exports.get(key)
        if rva is None:
            cands = [n for n in pe.exports if n.startswith(f"??_7{cls}@@")]
            if not cands:
                print(f"{cls}: no vtable export")
                continue
            rva = pe.exports[cands[0]]
        print(f"{cls} vtable @ {rva:#x}")
        i = 0
        while True:
            target = pe.u32(rva + 4 * i)
            if not pe.is_code(target):
                break
            if i and (rva + 4 * i) in pe.by_rva:
                break
            names = pe.by_rva.get(target - pe.base, ["?"])
            print(f"  [{i:2d}] {target - pe.base:#08x} {names[0]}")
            i += 1


if __name__ == "__main__":
    main()


def imports(pe):
    """Map imported symbol name -> IAT virtual address."""
    pe_off = struct.unpack_from("<I", pe.data, 0x3C)[0]
    opt = pe_off + 24
    imp_rva = struct.unpack_from("<I", pe.data, opt + 104)[0]
    result = {}
    d = imp_rva
    while True:
        ilt, _, _, name_rva, iat = struct.unpack_from("<IIIII", pe.data, pe.off(d))
        if not name_rva:
            break
        src = ilt or iat
        i = 0
        while True:
            entry = pe.u32(src + 4 * i)
            if not entry:
                break
            if not entry & 0x80000000:
                o = pe.off(entry + 2)
                result[pe.data[o:pe.data.index(b"\0", o)].decode()] = pe.base + iat + 4 * i
            i += 1
        d += 20
    return result
