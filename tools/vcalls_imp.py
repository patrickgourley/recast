#!/usr/bin/env python3
"""Find virtual calls through an imported global object pointer (mov r,[IAT]; mov ecx,[r]; ... call [vt+off]).

Usage: vcalls_imp.py <dll> <file.asm> <imported-symbol>
"""
import collections
import re
import sys
import os

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pevtable import PE, imports

pe = PE(sys.argv[1])
iat = imports(pe)[sys.argv[3]]
lines = [re.sub(r"^\s*([0-9a-f]+):\s+(?:[0-9a-f]{2} )+\s*", r"\1  ", l) for l in open(sys.argv[2]).read().split("\n")]
found = collections.defaultdict(list)
for i, l in enumerate(lines):
    if f"[{iat:#x}]" not in l:
        continue
    pushes = []
    for j in range(i - 6, min(i + 30, len(lines))):
        if j < 0:
            continue
        m = re.search(r"\bcall\s+dword ptr \[e[a-z]{2}(?: \+ 0x([0-9a-f]+))?\]", lines[j])
        if m and j > i:
            found[int(m.group(1) or "0", 16) // 4].append(len([p for p in pushes]))
            break
        if re.search(r"\bcall\b", lines[j]) and j > i:
            break
        if re.search(r"\bpush\b", lines[j]):
            pushes.append(lines[j])
for slot in sorted(found):
    print(f"slot {slot}: push-counts {collections.Counter(found[slot]).most_common(4)}")
