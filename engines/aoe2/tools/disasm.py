#!/usr/bin/env python3
"""Disassemble guest code: dis.py EXE ADDR [COUNT] | dis.py EXE --xref-string TEXT"""
import sys
sys.path.insert(0, __file__.rsplit('/', 2)[0])
from recomp import PE
from capstone import Cs, CS_ARCH_X86, CS_MODE_32

pe = PE(sys.argv[1])
md = Cs(CS_ARCH_X86, CS_MODE_32)
if sys.argv[2] == '--xref-string':
    needle = sys.argv[3].encode() + b'\0'
    for s in pe.sections:
        blob = pe.d[s['raw']:s['raw'] + s['rsize']]
        i = blob.find(needle)
        while i >= 0:
            addr = s['va'] + i
            print(f'string at {addr:08x}')
            for cs in pe.sections:
                if not cs['ch'] & 0x20000000:
                    continue
                code = pe.d[cs['raw']:cs['raw'] + cs['rsize']]
                pat = addr.to_bytes(4, 'little')
                j = code.find(pat)
                while j >= 0:
                    print(f'  referenced near {cs["va"] + j:08x}')
                    j = code.find(pat, j + 1)
            i = blob.find(needle, i + 1)
else:
    a = int(sys.argv[2], 16)
    n = int(sys.argv[3]) if len(sys.argv) > 3 else 40
    for ins in md.disasm(pe.read(a, n * 8), a):
        print(f'{ins.address:08x}: {ins.mnemonic} {ins.op_str}')
        n -= 1
        if n <= 0:
            break
