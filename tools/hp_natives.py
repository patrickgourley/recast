#!/usr/bin/env python3
"""List native function declarations from the UnrealScript source embedded in UE1 packages."""
import re
import sys

CLASS_RE = re.compile(rb"^\s*class\s+(\w+)\s+(?:extends|expands)\s+(\w+)", re.M | re.I)
NATIVE_RE = re.compile(
    rb"^[ \t]*((?:[\w]+[ \t]+)*?)native(?:\((\d+)\))?[ \t]+((?:[\w]+[ \t]+)*?)(function|event|operator\(\d+\)|preoperator|postoperator|iterator)"
    rb"[ \t]+(?:(\w+)[ \t]+)?([^\s(]+)[ \t]*\(([^)]*)\)", re.M | re.I)

for path in sys.argv[1:]:
    data = open(path, "rb").read()
    classes = [(m.start(), m.group(1).decode()) for m in CLASS_RE.finditer(data)]
    for m in NATIVE_RE.finditer(data):
        owner = "?"
        for pos, name in classes:
            if pos <= m.start():
                owner = name
            else:
                break
        index = m.group(2).decode() if m.group(2) else "0"
        ret = (m.group(5) or b"").decode()
        name = m.group(6).decode(errors="replace")
        args = " ".join(m.group(7).decode(errors="replace").split())
        print(f"{path.split('/')[-1]}\t{owner}\t{index}\t{name}\t{ret}\t{args}")
