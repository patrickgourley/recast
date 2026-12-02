#!/usr/bin/env python3
"""Print disassembly at an address in an llvm-objdump intel listing, following a leading jmp thunk.

Usage: asmat.py <file.asm> <hex-address> [lines]
"""
import re
import sys

path, addr = sys.argv[1], int(sys.argv[2], 16)
count = int(sys.argv[3]) if len(sys.argv) > 3 else 40
lines = open(path).read().split("\n")
index = {}
for i, l in enumerate(lines):
    m = re.match(r"\s*([0-9a-f]+):", l)
    if m:
        index[int(m.group(1), 16)] = i
for _ in range(3):
    i = index[addr]
    m = re.search(r"\tjmp\s+0x([0-9a-f]+)", lines[i])
    if not m:
        break
    addr = int(m.group(1), 16)
i = index[addr]
print("\n".join(re.sub(r"^\s*([0-9a-f]+):\s+(?:[0-9a-f]{2} )+\s*", r"\1  ", l) for l in lines[i:i + count]))
