#!/usr/bin/env python3
"""Find virtual calls made through a global object pointer in an llvm-objdump intel listing.

Prints, per vtable offset, sample call sites with the pushes preceding the call.
Usage: vcalls.py <file.asm> <global-hex-address> [samples]
"""
import collections
import re
import sys

path, glob = sys.argv[1], sys.argv[2].lower().lstrip("0x")
samples = int(sys.argv[3]) if len(sys.argv) > 3 else 3
lines = [re.sub(r"^\s*([0-9a-f]+):\s+(?:[0-9a-f]{2} )+\s*", r"\1  ", l) for l in open(path).read().split("\n")]
found = collections.defaultdict(list)
for i, l in enumerate(lines):
    if f"[0x{glob}]" not in l or not re.search(r"\bmov\s+e[a-z]{2}, dword ptr \[0x", l):
        continue
    for j in range(i + 1, min(i + 25, len(lines))):
        m = re.search(r"\bcall\s+dword ptr \[e[a-z]{2}(?: \+ 0x([0-9a-f]+))?\]", lines[j])
        if m:
            off = int(m.group(1) or "0", 16)
            ctx = [x for x in lines[max(0, i - 8):j + 2]]
            found[off].append("\n".join(ctx))
            break
        if re.search(r"\b(call|ret|jmp)\b", lines[j]):
            break
for off in sorted(found):
    print(f"===== slot {off // 4} (+{off:#x}): {len(found[off])} sites")
    for s in found[off][:samples]:
        print(s)
        print("  --")
