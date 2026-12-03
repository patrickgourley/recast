#!/usr/bin/env python3
"""Print the recompiled function(s) containing ADDR: func.py EXE ADDR [--context N]"""
import sys
from capstone import Cs, CS_ARCH_X86, CS_MODE_32
sys.path.insert(0, __file__.rsplit('/', 2)[0])
from recomp import PE

pe = PE(sys.argv[1])
addr = int(sys.argv[2], 16)
ctx = int(sys.argv[4]) if len(sys.argv) > 4 else 0
funcs = {}
for line in open(__file__.rsplit('/', 4)[0] + '/build/aoe2/gen/map.txt'):
    a, e = line.split()
    funcs.setdefault(int(e, 16), []).append(int(a, 16))
md = Cs(CS_ARCH_X86, CS_MODE_32)
owners = [e for e, ins in funcs.items() if addr in ins or any(i < addr < i + 16 for i in ins if i <= addr)]
owner = min(owners, key=lambda e: (e > addr, abs(addr - e))) if owners else None
if owner is None:
    print('no function contains', hex(addr))
    sys.exit(1)
print(f'function {owner:08x} ({len(funcs[owner])} instructions); other owners: {[hex(o) for o in owners if o != owner][:8]}')
for a in sorted(funcs[owner]):
    if ctx and abs(a - addr) > ctx:
        continue
    ins = next(md.disasm(pe.read(a, 16), a, 1))
    mark = '>>' if a <= addr < a + ins.size else '  '
    print(f'{mark} {a:08x}: {ins.mnemonic} {ins.op_str}')
