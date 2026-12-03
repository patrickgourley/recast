#!/usr/bin/env python3
"""Print strings from a PE string table: langstr.py DLL ID [ID...]"""
import struct, sys

d = open(sys.argv[1], 'rb').read()
pe = struct.unpack_from('<I', d, 0x3c)[0]
opt = pe + 24
nsec, osz = struct.unpack_from('<H', d, pe + 6)[0], struct.unpack_from('<H', d, pe + 20)[0]
secs = [struct.unpack_from('<IIII', d, opt + osz + 40 * i + 8) for i in range(nsec)]
def r2o(rva):
    for vs, va, rs, ro in secs:
        if va <= rva < va + max(vs, rs):
            return rva - va + ro
rsrc = struct.unpack_from('<I', d, opt + 112)[0]
root = r2o(rsrc)
def entries(off):
    n = sum(struct.unpack_from('<HH', d, off + 12))
    return [struct.unpack_from('<II', d, off + 16 + 8 * i) for i in range(n)]
def child(off, want):
    for name, sub in entries(off):
        if want is None or name == want:
            return sub
for sid in map(lambda x: int(x, 0), sys.argv[2:]):
    t = child(root, 6)
    n = child(root + (t & 0x7fffffff), sid // 16 + 1)
    if n is None:
        print(hex(sid), '(missing)')
        continue
    lang = child(root + (n & 0x7fffffff), None)
    rva, size = struct.unpack_from('<II', d, root + lang)
    p = r2o(rva)
    for _ in range(sid % 16):
        p += 2 + 2 * struct.unpack_from('<H', d, p)[0]
    ln = struct.unpack_from('<H', d, p)[0]
    print(hex(sid), repr(d[p + 2:p + 2 + 2 * ln].decode('utf-16le')))
