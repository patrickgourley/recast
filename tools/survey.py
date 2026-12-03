#!/usr/bin/env python3
"""Histogram of x86 mnemonics in a PE's code sections (linear sweep)."""
import collections, os, sys
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
from pevtable import PE
import capstone

pe = PE(sys.argv[1])
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
md.skipdata = True
hist = collections.Counter()
for name, va, size, raw, flags in pe.sections:
    if not flags & 0x20000000:
        continue
    code = pe.data[raw:raw + size]
    for insn in md.disasm_lite(code, pe.base + va):
        hist[insn[2]] += 1
for m, c in hist.most_common():
    print(f"{c:7d} {m}")
