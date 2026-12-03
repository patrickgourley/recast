#!/usr/bin/env python3
"""Static recompiler: 32-bit x86 PE executable -> portable C.

Each guest function becomes `void f_XXXXXXXX(CPU *c)`. Guest memory is a flat
4 GB arena (MEM8/16/32 macros), guest calls push a real return address so stack
layout matches the original, and indirect calls go through the runtime
dispatcher. Flags are function-local C variables, computed only where a later
instruction reads them (flags are treated as dead across calls and returns).
"""
import argparse
import collections
import os
import struct
import sys

from capstone import CS_ARCH_X86, CS_MODE_32, Cs
from capstone import x86 as X

CF, PF, ZF, SF, OF = 1, 2, 4, 8, 16
ALLF = CF | PF | ZF | SF | OF
FLAG_NAMES = ((CF, 'cf'), (PF, 'pf'), (ZF, 'zf'), (SF, 'sf'), (OF, 'of'))

JCC = {
    'jo': ('of', OF), 'jno': ('!of', OF),
    'jb': ('cf', CF), 'jae': ('!cf', CF),
    'je': ('zf', ZF), 'jne': ('!zf', ZF),
    'jbe': ('(cf|zf)', CF | ZF), 'ja': ('!(cf|zf)', CF | ZF),
    'js': ('sf', SF), 'jns': ('!sf', SF),
    'jp': ('pf', PF), 'jnp': ('!pf', PF),
    'jl': ('(sf!=of)', SF | OF), 'jge': ('(sf==of)', SF | OF),
    'jle': ('(zf|(sf!=of))', ZF | SF | OF), 'jg': ('(!zf&&(sf==of))', ZF | SF | OF),
}
COND = {k[1:]: v for k, v in JCC.items()}
COND.update({'c': COND['b'], 'nc': COND['ae'], 'z': COND['e'], 'nz': COND['ne'],
             'nae': COND['b'], 'nb': COND['ae'], 'na': COND['be'], 'nbe': COND['a'],
             'pe': COND['p'], 'po': COND['np'], 'nge': COND['l'], 'nl': COND['ge'],
             'ng': COND['le'], 'nle': COND['g']})

LOOPS = {'loop', 'loope', 'loopne', 'jecxz'}
STOPS = {'int3', 'hlt', 'ud2', 'int', 'into', 'int1', 'in', 'out', 'insb', 'insd',
         'outsb', 'outsd', 'iretd', 'retf', 'cli', 'sti', 'lds', 'les', 'arpl',
         'bound', 'salc', 'aam', 'aad', 'daa', 'das', 'aaa', 'aas', 'wait_bad'}

R32 = ('eax', 'ecx', 'edx', 'ebx', 'esp', 'ebp', 'esi', 'edi')
R16 = {'ax': 'eax', 'cx': 'ecx', 'dx': 'edx', 'bx': 'ebx', 'sp': 'esp', 'bp': 'ebp', 'si': 'esi', 'di': 'edi'}
R8L = {'al': 'eax', 'cl': 'ecx', 'dl': 'edx', 'bl': 'ebx'}
R8H = {'ah': 'eax', 'ch': 'ecx', 'dh': 'edx', 'bh': 'ebx'}

TY = {8: 'uint8_t', 16: 'uint16_t', 32: 'uint32_t'}
STY = {8: 'int8_t', 16: 'int16_t', 32: 'int32_t'}
MASK = {8: 0xff, 16: 0xffff, 32: 0xffffffff}


def u16(d, o):
    return struct.unpack_from('<H', d, o)[0]


def u32(d, o):
    return struct.unpack_from('<I', d, o)[0]


def reg_family(name):
    """Map a register name to its 32-bit parent, so writes to al/ax count as writes to eax."""
    if name in ('al', 'ah', 'ax'): return 'eax'
    if name in ('bl', 'bh', 'bx'): return 'ebx'
    if name in ('cl', 'ch', 'cx'): return 'ecx'
    if name in ('dl', 'dh', 'dx'): return 'edx'
    if name in ('si', 'sil'): return 'esi'
    if name in ('di', 'dil'): return 'edi'
    if name in ('bp', 'bpl'): return 'ebp'
    return name


class PE:
    def __init__(self, path):
        d = self.d = open(path, 'rb').read()
        pe = u32(d, 0x3c)
        opt = pe + 24
        self.base = u32(d, opt + 28)
        self.entry = self.base + u32(d, opt + 16)
        self.size_of_image = u32(d, opt + 56)
        nsec, osz = u16(d, pe + 6), u16(d, pe + 20)
        self.sections = []
        for i in range(nsec):
            o = opt + osz + 40 * i
            vs, va, rs, ro = struct.unpack_from('<IIII', d, o + 8)
            self.sections.append(dict(name=d[o:o + 8].rstrip(b'\0').decode(), va=self.base + va,
                                      vsize=max(vs, rs), raw=ro, rsize=rs, ch=u32(d, o + 36)))
        self.code = [(s['va'], s['va'] + s['vsize']) for s in self.sections if s['ch'] & 0x20000000]
        self.code_lo = min(a for a, _ in self.code)
        self.code_hi = max(b for _, b in self.code)

    def section(self, a):
        for s in self.sections:
            if s['va'] <= a < s['va'] + s['vsize']:
                return s
        return None

    def read(self, a, n):
        s = self.section(a)
        if not s:
            return b''
        off = a - s['va']
        avail = max(0, min(n, s['rsize'] - off))
        return self.d[s['raw'] + off:s['raw'] + off + avail] + b'\0' * (n - avail)

    def dword(self, a):
        b = self.read(a, 4)
        return u32(b, 0) if len(b) == 4 else None

    def is_code(self, a):
        return any(lo <= a < hi for lo, hi in self.code)


class Func:
    __slots__ = ('entry', 'insns', 'calls', 'refs', 'tables')

    def __init__(self, entry):
        self.entry = entry
        self.insns = {}
        self.calls = set()
        self.refs = set()
        self.tables = {}


class Recompiler:
    def __init__(self, pe):
        self.pe = pe
        self.md = Cs(CS_ARCH_X86, CS_MODE_32)
        self.md.detail = True
        self.entries = set()
        self.funcs = {}
        self.unimpl = collections.Counter()
        self.unresolved_tables = []

    def decode(self, a):
        if not self.pe.is_code(a):
            return None
        return next(self.md.disasm(self.pe.read(a, 16), a, 1), None)

    def jump_table(self, ins, prev):
        op = ins.operands[0]
        if op.type != X.X86_OP_MEM:
            return None
        m = op.mem
        if m.base != 0 or m.index == 0 or m.scale != 4 or m.segment not in (0, X.X86_REG_DS, X.X86_REG_CS):
            return None
        tbl = m.disp & 0xffffffff
        if not self.pe.section(tbl):
            return None
        idx = ins.reg_name(m.index)
        bound = None
        for p in reversed(prev):
            if (p.mnemonic in ('cmp', 'and') and len(p.operands) == 2 and p.operands[0].type == X.X86_OP_REG
                    and p.reg_name(p.operands[0].reg) == idx and p.operands[1].type == X.X86_OP_IMM):
                bound = (p.operands[1].imm & 0xffffffff) + 1
                break
            if any(reg_family(p.reg_name(r)) == reg_family(idx) for r in p.regs_access()[1]):
                break
        targets = []
        if bound and bound <= 4096:
            # Within a proven bound, unreachable slots (e.g. index 0 after a
            # nonzero alignment mask) may hold junk; skip them rather than stop.
            for i in range(bound):
                t = self.pe.dword(tbl + 4 * i)
                if t is not None and self.pe.is_code(t):
                    targets.append(t)
        else:
            for i in range(1024):
                t = self.pe.dword(tbl + 4 * i)
                if t is None or not self.pe.is_code(t):
                    break
                targets.append(t)
        if not targets:
            self.unresolved_tables.append((ins.address, tbl))
        return targets or None

    def explore(self, entry, roots=()):
        f = Func(entry)
        work = [entry, *roots]
        while work:
            a = work.pop()
            prev = []
            while a not in f.insns:
                ins = self.decode(a)
                if ins is None:
                    f.insns[a] = (0, 'stop', ())
                    break
                m = ins.mnemonic
                kind, tg = 'seq', ()
                for op in ins.operands:
                    if op.type == X.X86_OP_IMM and m not in JCC and m not in ('jmp', 'call') and m not in LOOPS:
                        v = op.imm & 0xffffffff
                        if self.pe.is_code(v):
                            f.refs.add(v)
                    elif op.type == X.X86_OP_MEM and op.mem.base == 0 and op.mem.index == 0 and m == 'lea':
                        v = op.mem.disp & 0xffffffff
                        if self.pe.is_code(v):
                            f.refs.add(v)
                if m in JCC or m in LOOPS:
                    t = ins.operands[0].imm & 0xffffffff
                    kind, tg = 'jcc', (t,)
                    if self.pe.is_code(t):
                        work.append(t)
                elif m == 'jmp':
                    op = ins.operands[0]
                    if op.type == X.X86_OP_IMM:
                        t = op.imm & 0xffffffff
                        if (t in self.entries and t != entry) or not self.pe.is_code(t):
                            kind, tg = 'tail', (t,)
                        else:
                            kind, tg = 'jmp', (t,)
                            work.append(t)
                    else:
                        tbl = self.jump_table(ins, prev)
                        if tbl:
                            kind, tg = 'switch', tuple(tbl)
                            work.extend(tbl)
                        else:
                            kind = 'ijmp'
                elif m == 'call':
                    kind = 'call'
                    op = ins.operands[0]
                    if op.type == X.X86_OP_IMM:
                        f.calls.add(op.imm & 0xffffffff)
                elif m in ('ret',):
                    kind = 'ret'
                elif m in STOPS or m.startswith('(bad)'):
                    kind = 'stop'
                f.insns[a] = (ins.size, kind, tg)
                if kind in ('jmp', 'tail', 'switch', 'ijmp', 'ret', 'stop'):
                    break
                prev = (prev + [ins])[-8:]
                a += ins.size
        return f

    def data_pointers(self):
        out = set()
        for s in self.pe.sections:
            if s['ch'] & 0x20000000 or s['name'] == '.rsrc':
                continue
            for off in range(0, s['rsize'] - 3, 4):
                v = u32(self.pe.d, s['raw'] + off)
                if self.pe.is_code(v):
                    out.add(v)
        return out

    def analyze(self, extra_seeds=()):
        seeds = {self.pe.entry} | self.data_pointers() | set(extra_seeds)
        self.entries = {s for s in seeds if self.decode(s) is not None}
        queue = list(self.entries)
        while queue:
            e = queue.pop()
            if e in self.funcs:
                continue
            f = self.explore(e)
            self.funcs[e] = f
            for t in f.calls | f.refs:
                if t not in self.entries and self.decode(t) is not None:
                    self.entries.add(t)
                    queue.append(t)
        self.resume = self.seh3_resume_targets()
        for e in list(self.funcs):
            self.funcs[e] = self.explore(e, sorted(self.resume.get(e, ())))

    def seh3_resume_targets(self):
        """Find MSVC __try/__except frames and return {owner function: __except body addresses}.

        _except_handler3 enters an __except body with an indirect call after pointing
        ebp at the owner's frame; the body then discards the stack itself. Those
        addresses must be resumable inside the owner, not run as separate functions."""
        regs = []
        for e, f in self.funcs.items():
            order = sorted(a for a, v in f.insns.items() if v[0])
            for i in range(len(order) - 3):
                a, b, m1, m2 = (self.decode(x) for x in order[i:i + 4])
                if (a.mnemonic == 'push' and b.mnemonic == 'push' and a.operands[0].type == X.X86_OP_IMM
                        and b.operands[0].type == X.X86_OP_IMM
                        and any('fs:[0]' in m.op_str for m in (m1, m2))):
                    table = a.operands[0].imm & 0xffffffff
                    if self.pe.section(table) and not self.pe.is_code(table):
                        regs.append((e, table))
        starts = sorted({t for _, t in regs})
        out = {}
        for e, table in regs:
            limit = next((t for t in starts if t > table), table + 12 * 16)
            k = 0
            while table + 12 * (k + 1) <= limit and k < 16:
                enclosing, filt, handler = struct.unpack('<iII', self.pe.read(table + 12 * k, 12))
                if enclosing >= k or not self.pe.is_code(handler) or (filt and not self.pe.is_code(filt)):
                    break
                if filt:
                    out.setdefault(e, set()).add(handler)
                k += 1
        return out


class Gen:
    """Translates one function's instructions to C."""

    def __init__(self, rc, f):
        self.rc = rc
        self.f = f
        self.out = []
        self.ins_cache = {}
        # setjmp-based __except owners cannot tail call; everything else does.
        self.owner = bool(rc.resume.get(f.entry))

    def ins(self, a):
        if a not in self.ins_cache:
            self.ins_cache[a] = self.rc.decode(a)
        return self.ins_cache[a]

    # --- operands ---
    def reg(self, name):
        if name in R32:
            return f'c->{name}'
        if name in R16:
            return f'R16(c->{R16[name]})'
        if name in R8L:
            return f'R8L(c->{R8L[name]})'
        if name in R8H:
            return f'R8H(c->{R8H[name]})'
        raise NotImplementedError(f'reg {name}')

    def ea(self, ins, op):
        m = op.mem
        parts = []
        if m.base:
            parts.append(self.reg(ins.reg_name(m.base)))
        if m.index:
            r = self.reg(ins.reg_name(m.index))
            parts.append(r if m.scale == 1 else f'{r}*{m.scale}')
        if m.disp or not parts:
            parts.append(f'0x{m.disp & 0xffffffff:x}u')
        e = '+'.join(parts)
        if m.segment == X.X86_REG_FS:
            e = 'c->fs_base+' + e
        elif m.segment == X.X86_REG_GS:
            raise NotImplementedError('gs segment')
        return f'(uint32_t)({e})'

    def lv(self, ins, op):
        if op.type == X.X86_OP_REG:
            return self.reg(ins.reg_name(op.reg))
        if op.type == X.X86_OP_MEM:
            return f'MEM{op.size * 8}({self.ea(ins, op)})'
        raise NotImplementedError('lvalue of imm')

    def rv(self, ins, op, bits=None):
        if op.type == X.X86_OP_IMM:
            return f'0x{op.imm & MASK[bits or op.size * 8]:x}u'
        return self.lv(ins, op)

    # --- flags ---
    def szp(self, n, live, r='r'):
        s = []
        if live & ZF:
            s.append(f'zf = ({r} == 0);')
        if live & SF:
            s.append(f'sf = ({r} >> {n - 1}) & 1;')
        if live & PF:
            s.append(f'pf = PARITY({r});')
        return ' '.join(s)

    def emit(self, s):
        self.out.append(s)

    def target(self, t):
        if t in self.f.insns and self.f.insns[t][0]:
            return f'goto L_{t:08x};'
        return self.jump_out(t)

    def jump_out(self, t=None, expr=None):
        """Leaves the function by jumping to guest address t, or to the run-time value expr.
        Jumps are real tail calls so chains of them (threaded code) keep the host stack flat."""
        if t is not None and t in self.rc.funcs:
            setup, call = '', f'f_{t:08x}(c)'
        else:
            setup, call = f'c->jump_target = {expr or f"0x{t:08x}u"}; ', 'dispatch_jump(c)'
        if self.owner:
            return f'{{ FN_LEAVE(); {setup}{call}; return; }}'
        return f'{{ FN_LEAVE(); {setup}TAILCALL {call}; }}'

    def call(self, t):
        if t in self.rc.funcs:
            return f'f_{t:08x}(c);'
        return f'dispatch(c, 0x{t:08x}u);'

    # --- per instruction ---
    def gen(self, a, live):
        ins = self.ins(a)
        size, kind, tg = self.f.insns[a]
        m = ins.mnemonic
        if m.startswith('rep ') or m.startswith('repne ') or m.startswith('repe ') or m.startswith('lock '):
            prefix, m = m.split(' ', 1)
        else:
            prefix = ''
        if prefix == 'lock':
            prefix = ''
        nxt = a + size
        ops = ins.operands
        e = self.emit

        if kind == 'stop':
            e(f'trap(c, 0x{a:08x}u, "{ins.mnemonic} {ins.op_str}"); return;')
            return
        if kind == 'jcc':
            t = tg[0]
            if m in JCC:
                e(f'if ({JCC[m][0]}) {{ {self.target(t)} }}')
            elif m == 'loop':
                e(f'if (--c->ecx) {{ {self.target(t)} }}')
            elif m == 'loope':
                e(f'if (--c->ecx && zf) {{ {self.target(t)} }}')
            elif m == 'loopne':
                e(f'if (--c->ecx && !zf) {{ {self.target(t)} }}')
            elif m == 'jecxz':
                e(f'if (!c->ecx) {{ {self.target(t)} }}')
            return
        if kind in ('jmp', 'tail'):
            e(self.target(tg[0]))
            return
        if kind == 'switch':
            cases = ' '.join(f'case 0x{t:08x}u: goto L_{t:08x};' for t in sorted(set(tg))
                             if t in self.f.insns and self.f.insns[t][0])
            e(f'{{ uint32_t t = {self.rv(ins, ops[0])}; switch (t) {{ {cases} default: {self.jump_out(expr="t")} }} }}')
            return
        if kind == 'ijmp':
            e(f'{{ uint32_t t = {self.rv(ins, ops[0])}; {self.jump_out(expr="t")} }}')
            return
        if kind == 'call':
            op = ops[0]
            if op.type == X.X86_OP_IMM:
                e(f'PUSH32(0x{nxt:08x}u); {self.call(op.imm & 0xffffffff)}')
            else:
                e(f'{{ uint32_t t = {self.rv(ins, op)}; PUSH32(0x{nxt:08x}u); dispatch(c, t); }}')
            return
        if kind == 'ret':
            n = 4 + (ops[0].imm if ops else 0)
            e(f'c->esp += {n}; FN_LEAVE(); return;')
            return

        if ins.bytes[0] == 0x9b and len(ins.bytes) == 1:
            return
        if any(0xd8 <= b <= 0xdf for b in ins.bytes[:4]) and self.is_x87(ins):
            self.x87(ins, live)
            return

        h = getattr(self, 'i_' + m, None)
        if h is None:
            h = self.string_op(m)
        if h is None:
            self.rc.unimpl[m] += 1
            e(f'trap(c, 0x{a:08x}u, "unimpl {ins.mnemonic} {ins.op_str}"); return;')
            return
        h(ins, ops, live, prefix)

    # integer ALU
    def alu(self, ins, ops, live, op):
        d, s = ops
        n = d.size * 8
        T = TY[n]
        dst = self.lv(ins, d)
        src = self.rv(ins, s, n)
        L = [f'{T} a = {dst}, b = ({T}){src};']
        if op in ('adc', 'sbb'):
            L.append(f'uint64_t w = (uint64_t)a {"+" if op == "adc" else "-"} b {"+" if op == "adc" else "-"} cf;')
            L.append(f'{T} r = ({T})w;')
        else:
            sym = {'add': '+', 'sub': '-', 'cmp': '-', 'and': '&', 'or': '|', 'xor': '^', 'test': '&'}[op]
            L.append(f'{T} r = ({T})(a {sym} b);')
        if op not in ('cmp', 'test'):
            L.append(f'{dst} = r;')
        if live & CF:
            L.append({'add': 'cf = r < a;', 'sub': 'cf = a < b;', 'cmp': 'cf = a < b;',
                      'adc': f'cf = (w >> {n}) & 1;', 'sbb': f'cf = (w >> {n}) & 1;'}.get(op, 'cf = 0;'))
        if live & OF:
            if op in ('add', 'adc'):
                L.append(f'of = ((~(a ^ b) & (a ^ r)) >> {n - 1}) & 1;')
            elif op in ('sub', 'cmp', 'sbb'):
                L.append(f'of = (((a ^ b) & (a ^ r)) >> {n - 1}) & 1;')
            else:
                L.append('of = 0;')
        L.append(self.szp(n, live))
        self.emit('{ ' + ' '.join(x for x in L if x) + ' }')

    def i_add(self, i, o, l, p): self.alu(i, o, l, 'add')
    def i_sub(self, i, o, l, p): self.alu(i, o, l, 'sub')
    def i_cmp(self, i, o, l, p): self.alu(i, o, l, 'cmp')
    def i_and(self, i, o, l, p): self.alu(i, o, l, 'and')
    def i_or(self, i, o, l, p): self.alu(i, o, l, 'or')
    def i_xor(self, i, o, l, p): self.alu(i, o, l, 'xor')
    def i_test(self, i, o, l, p): self.alu(i, o, l, 'test')
    def i_adc(self, i, o, l, p): self.alu(i, o, l, 'adc')
    def i_sbb(self, i, o, l, p): self.alu(i, o, l, 'sbb')

    def i_inc(self, ins, ops, live, p, delta='+'):
        n = ops[0].size * 8
        T = TY[n]
        dst = self.lv(ins, ops[0])
        L = [f'{T} r = ({T})({dst} {delta} 1); {dst} = r;']
        if live & OF:
            L.append(f'of = (r == 0x{(1 << (n - 1)) if delta == "+" else (1 << (n - 1)) - 1:x}u);')
        L.append(self.szp(n, live))
        self.emit('{ ' + ' '.join(L) + ' }')

    def i_dec(self, ins, ops, live, p):
        self.i_inc(ins, ops, live, p, '-')

    def i_neg(self, ins, ops, live, p):
        n = ops[0].size * 8
        T = TY[n]
        dst = self.lv(ins, ops[0])
        L = [f'{T} a = {dst}; {T} r = ({T})(0 - a); {dst} = r;']
        if live & CF:
            L.append('cf = a != 0;')
        if live & OF:
            L.append(f'of = a == 0x{1 << (n - 1):x}u;')
        L.append(self.szp(n, live))
        self.emit('{ ' + ' '.join(L) + ' }')

    def i_not(self, ins, ops, live, p):
        dst = self.lv(ins, ops[0])
        self.emit(f'{dst} = ~{dst};')

    def shift(self, ins, ops, live, op):
        d = ops[0]
        n = d.size * 8
        T, S = TY[n], STY[n]
        dst = self.lv(ins, d)
        if len(ops) == 1:
            cnt, const = '1', 1
        elif ops[1].type == X.X86_OP_IMM:
            const = ops[1].imm & 31
            cnt = str(const)
        else:
            cnt, const = f'({self.rv(ins, ops[1])} & 31)', None
        if const == 0:
            return
        L = [f'unsigned k = {cnt};', f'{T} a = {dst}, r;']
        if op in ('shl', 'sal'):
            L.append(f'r = ({T})((uint32_t)a << k);')
            fl = [f'cf = (k <= {n}) ? (((uint32_t)a >> ({n} - k)) & 1) : 0;', f'of = ((r >> {n - 1}) & 1) ^ cf;']
        elif op == 'shr':
            L.append(f'r = ({T})((uint32_t)a >> k);')
            fl = ['cf = ((uint32_t)a >> (k - 1)) & 1;', f'of = (a >> {n - 1}) & 1;']
        elif op == 'sar':
            L.append(f'r = ({T})((int32_t)({S})a >> k);')
            fl = [f'cf = ((int32_t)({S})a >> (k - 1)) & 1;', 'of = 0;']
        elif op == 'rol':
            L.append(f'unsigned q = k % {n}; r = q ? ({T})((a << q) | (a >> ({n} - q))) : a;')
            fl = ['cf = r & 1;', f'of = ((r >> {n - 1}) & 1) ^ (r & 1);']
        elif op == 'ror':
            L.append(f'unsigned q = k % {n}; r = q ? ({T})((a >> q) | (a << ({n} - q))) : a;')
            fl = [f'cf = (r >> {n - 1}) & 1;', f'of = ((r >> {n - 1}) ^ (r >> {n - 2})) & 1;']
        elif op in ('rcl', 'rcr'):
            L.append(f'uint32_t cc = cf; r = a; for (unsigned j = 0; j < k; j++) {{')
            if op == 'rcl':
                L.append(f'uint32_t hi = (r >> {n - 1}) & 1; r = ({T})((r << 1) | cc); cc = hi; }}')
            else:
                L.append(f'uint32_t lo = r & 1; r = ({T})((r >> 1) | (cc << {n - 1})); cc = lo; }}')
            fl = ['cf = cc;', f'of = ((r >> {n - 1}) & 1) ^ cf;']
        L.append(f'{dst} = r;')
        want = [f for f in fl if (f.startswith('cf') and live & CF) or (f.startswith('of') and live & OF)]
        if op in ('shl', 'sal', 'shr', 'sar'):
            want.append(self.szp(n, live))
        body = ' '.join(L + want)
        if const is None:
            self.emit(f'{{ unsigned k0 = {cnt}; if (k0) {{ {body} }} }}')
        else:
            self.emit('{ ' + body + ' }')

    def i_shl(self, i, o, l, p): self.shift(i, o, l, 'shl')
    def i_sal(self, i, o, l, p): self.shift(i, o, l, 'shl')
    def i_shr(self, i, o, l, p): self.shift(i, o, l, 'shr')
    def i_sar(self, i, o, l, p): self.shift(i, o, l, 'sar')
    def i_rol(self, i, o, l, p): self.shift(i, o, l, 'rol')
    def i_ror(self, i, o, l, p): self.shift(i, o, l, 'ror')
    def i_rcl(self, i, o, l, p): self.shift(i, o, l, 'rcl')
    def i_rcr(self, i, o, l, p): self.shift(i, o, l, 'rcr')

    def i_shld(self, ins, ops, live, p, right=False):
        d, s, cnt = ops
        dst, src = self.lv(ins, d), self.rv(ins, s)
        k = f'({self.rv(ins, cnt)} & 31)'
        if right:
            expr = '(uint32_t)(((((uint64_t)b << 32) | a) >> k))'
            cfx = '(a >> (k - 1)) & 1'
        else:
            expr = '(uint32_t)(((((uint64_t)a << 32) | b) << k) >> 32)'
            cfx = '(a >> (32 - k)) & 1'
        fl = (f'cf = {cfx};' if live & CF else '') + ' ' + self.szp(32, live) + (' of = 0;' if live & OF else '')
        self.emit(f'{{ unsigned k = {k}; if (k) {{ uint32_t a = {dst}, b = {src}; uint32_t r = {expr}; {dst} = r; {fl} }} }}')

    def i_shrd(self, i, o, l, p):
        self.i_shld(i, o, l, p, right=True)

    def i_mov(self, ins, ops, live, p):
        d, s = ops
        if d.type == X.X86_OP_REG and ins.reg_name(d.reg) in ('ds', 'es', 'ss', 'fs', 'gs'):
            return
        if s.type == X.X86_OP_REG and ins.reg_name(s.reg) in ('ds', 'es', 'ss', 'cs', 'fs', 'gs'):
            self.emit(f'{self.lv(ins, d)} = 0x23;')
            return
        self.emit(f'{self.lv(ins, d)} = {self.rv(ins, s, d.size * 8)};')

    def i_movzx(self, ins, ops, live, p):
        self.emit(f'{self.lv(ins, ops[0])} = {self.rv(ins, ops[1])};')

    def i_movsx(self, ins, ops, live, p):
        d, s = ops
        self.emit(f'{self.lv(ins, d)} = ({TY[d.size * 8]})({STY[s.size * 8]}){self.rv(ins, s)};')

    def i_lea(self, ins, ops, live, p):
        d, s = ops
        expr = self.ea(ins, s)
        if d.size == 2:
            expr = f'(uint16_t){expr}'
        self.emit(f'{self.lv(ins, d)} = {expr};')

    def i_xchg(self, ins, ops, live, p):
        a, b = self.lv(ins, ops[0]), self.lv(ins, ops[1])
        if a == b:
            return
        self.emit(f'{{ {TY[ops[0].size * 8]} t = {a}; {a} = {b}; {b} = t; }}')

    def i_nop(self, *a):
        pass

    def i_push(self, ins, ops, live, p):
        o = ops[0]
        if o.type == X.X86_OP_REG and ins.reg_name(o.reg) in ('ds', 'es', 'ss', 'cs', 'fs', 'gs'):
            self.emit('PUSH32(0x23u);')
        elif o.size == 2 and o.type != X.X86_OP_IMM:
            self.emit(f'{{ uint16_t v = {self.rv(ins, o)}; c->esp -= 2; MEM16(c->esp) = v; }}')
        else:
            self.emit(f'PUSH32({self.rv(ins, o, 32)});')

    def i_pop(self, ins, ops, live, p):
        o = ops[0]
        if o.type == X.X86_OP_REG and ins.reg_name(o.reg) in ('ds', 'es', 'ss', 'fs', 'gs'):
            self.emit('c->esp += 4;')
        elif o.type == X.X86_OP_REG and ins.reg_name(o.reg) == 'esp':
            self.emit('c->esp = MEM32(c->esp);')
        elif o.size == 2:
            self.emit(f'{{ uint16_t v = MEM16(c->esp); c->esp += 2; {self.lv(ins, o)} = v; }}')
        else:
            self.emit(f'{{ uint32_t v = MEM32(c->esp); c->esp += 4; {self.lv(ins, o)} = v; }}')

    def i_pushal(self, ins, ops, live, p):
        self.emit('{ uint32_t s = c->esp; PUSH32(c->eax); PUSH32(c->ecx); PUSH32(c->edx); PUSH32(c->ebx); '
                  'PUSH32(s); PUSH32(c->ebp); PUSH32(c->esi); PUSH32(c->edi); }')

    def i_popal(self, ins, ops, live, p):
        self.emit('{ c->edi = POP32(); c->esi = POP32(); c->ebp = POP32(); c->esp += 4; '
                  'c->ebx = POP32(); c->edx = POP32(); c->ecx = POP32(); c->eax = POP32(); }')

    def i_pushfd(self, ins, ops, live, p):
        self.emit('PUSH32(0x202u | cf | (pf << 2) | (zf << 6) | (sf << 7) | (c->df << 10) | (of << 11));')

    def i_popfd(self, ins, ops, live, p):
        self.emit('{ uint32_t v = POP32(); cf = v & 1; pf = (v >> 2) & 1; zf = (v >> 6) & 1; '
                  'sf = (v >> 7) & 1; c->df = (v >> 10) & 1; of = (v >> 11) & 1; }')

    def i_leave(self, ins, ops, live, p):
        self.emit('c->esp = c->ebp; c->ebp = POP32();')

    def i_cdq(self, *a):
        self.emit('c->edx = (int32_t)c->eax < 0 ? 0xffffffffu : 0;')

    def i_cwde(self, *a):
        self.emit('c->eax = (uint32_t)(int32_t)(int16_t)c->eax;')

    def i_cbw(self, *a):
        self.emit('R16(c->eax) = (uint16_t)(int16_t)(int8_t)c->eax;')

    def i_cwd(self, *a):
        self.emit('R16(c->edx) = (int16_t)c->eax < 0 ? 0xffff : 0;')

    def i_bswap(self, ins, ops, live, p):
        r = self.lv(ins, ops[0])
        self.emit(f'{r} = __builtin_bswap32({r});')

    def i_rdtsc(self, *a):
        self.emit('{ uint64_t t = host_rdtsc(); c->eax = (uint32_t)t; c->edx = (uint32_t)(t >> 32); }')

    def i_enter(self, ins, ops, live, p):
        if ops[1].imm != 0:
            raise NotImplementedError('enter with nesting level')
        self.emit(f'PUSH32(c->ebp); c->ebp = c->esp; c->esp -= {ops[0].imm & 0xffff};')

    def i_clc(self, *a): self.emit('cf = 0;')
    def i_stc(self, *a): self.emit('cf = 1;')
    def i_cmc(self, *a): self.emit('cf ^= 1;')
    def i_cld(self, *a): self.emit('c->df = 0;')
    def i_std(self, *a): self.emit('c->df = 1;')

    def i_sahf(self, *a):
        self.emit('{ uint8_t h = R8H(c->eax); cf = h & 1; pf = (h >> 2) & 1; zf = (h >> 6) & 1; sf = (h >> 7) & 1; }')

    def i_lahf(self, *a):
        self.emit('R8H(c->eax) = (uint8_t)(0x02 | cf | (pf << 2) | (zf << 6) | (sf << 7));')

    def i_xlatb(self, *a):
        self.emit('R8L(c->eax) = MEM8(c->ebx + R8L(c->eax));')

    def i_mul(self, ins, ops, live, p, signed=False):
        if len(ops) >= 2:
            d = ops[0]
            n = d.size * 8
            T, S = TY[n], STY[n]
            if len(ops) == 2:
                a, b = self.lv(ins, d), self.rv(ins, ops[1], n)
            else:
                a, b = self.rv(ins, ops[1], n), self.rv(ins, ops[2], n)
            L = f'int64_t w = (int64_t)({S}){a} * (int64_t)({S}){b}; {T} r = ({T})w; {self.lv(ins, d)} = r; '
            if live & (CF | OF):
                L += f'cf = of = (w != (int64_t)({S})r); '
            L += self.szp(n, live)
            self.emit('{ ' + L + ' }')
            return
        s = ops[0]
        n = s.size * 8
        src = self.rv(ins, s)
        if n == 32:
            if signed:
                L = f'int64_t w = (int64_t)(int32_t)c->eax * (int64_t)(int32_t){src}; c->eax = (uint32_t)w; c->edx = (uint32_t)((uint64_t)w >> 32); cf = of = (w != (int64_t)(int32_t)c->eax);'
            else:
                L = f'uint64_t w = (uint64_t)c->eax * {src}; c->eax = (uint32_t)w; c->edx = (uint32_t)(w >> 32); cf = of = (c->edx != 0);'
        elif n == 16:
            if signed:
                L = f'int32_t w = (int32_t)(int16_t)c->eax * (int16_t){src}; R16(c->eax) = (uint16_t)w; R16(c->edx) = (uint16_t)((uint32_t)w >> 16); cf = of = (w != (int16_t)w);'
            else:
                L = f'uint32_t w = (uint32_t)(uint16_t)c->eax * {src}; R16(c->eax) = (uint16_t)w; R16(c->edx) = (uint16_t)(w >> 16); cf = of = (w >> 16) != 0;'
        else:
            if signed:
                L = f'int16_t w = (int16_t)((int8_t)c->eax * (int8_t){src}); R16(c->eax) = (uint16_t)w; cf = of = (w != (int8_t)w);'
            else:
                L = f'uint16_t w = (uint16_t)((uint8_t)c->eax * {src}); R16(c->eax) = w; cf = of = (w >> 8) != 0;'
        self.emit('{ ' + L + ' }')

    def i_imul(self, ins, ops, live, p):
        self.i_mul(ins, ops, live, p, signed=True)

    def i_div(self, ins, ops, live, p, signed=False):
        s = ops[0]
        n = s.size * 8
        src = self.rv(ins, s)
        a = ins.address
        if n == 32:
            if signed:
                L = (f'int32_t d = (int32_t){src}; int64_t num = (int64_t)(((uint64_t)c->edx << 32) | c->eax); '
                     f'if (!d || (num == INT64_MIN && d == -1)) {{ trap(c, 0x{a:08x}u, "idiv"); return; }} '
                     f'int64_t q = num / d; if (q != (int32_t)q) {{ trap(c, 0x{a:08x}u, "idiv overflow"); return; }} '
                     f'c->eax = (uint32_t)q; c->edx = (uint32_t)(num % d);')
            else:
                L = (f'uint32_t d = {src}; uint64_t num = ((uint64_t)c->edx << 32) | c->eax; '
                     f'if (!d) {{ trap(c, 0x{a:08x}u, "div0"); return; }} uint64_t q = num / d; '
                     f'if (q >> 32) {{ trap(c, 0x{a:08x}u, "div overflow"); return; }} '
                     f'c->eax = (uint32_t)q; c->edx = (uint32_t)(num % d);')
        elif n == 16:
            if signed:
                L = (f'int16_t d = (int16_t){src}; int32_t num = (int32_t)(((uint32_t)(uint16_t)c->edx << 16) | (uint16_t)c->eax); '
                     f'if (!d) {{ trap(c, 0x{a:08x}u, "idiv0"); return; }} R16(c->eax) = (uint16_t)(num / d); R16(c->edx) = (uint16_t)(num % d);')
            else:
                L = (f'uint16_t d = {src}; uint32_t num = ((uint32_t)(uint16_t)c->edx << 16) | (uint16_t)c->eax; '
                     f'if (!d) {{ trap(c, 0x{a:08x}u, "div0"); return; }} R16(c->eax) = (uint16_t)(num / d); R16(c->edx) = (uint16_t)(num % d);')
        else:
            if signed:
                L = (f'int8_t d = (int8_t){src}; int16_t num = (int16_t)c->eax; '
                     f'if (!d) {{ trap(c, 0x{a:08x}u, "idiv0"); return; }} R8L(c->eax) = (uint8_t)(num / d); R8H(c->eax) = (uint8_t)(num % d);')
            else:
                L = (f'uint8_t d = {src}; uint16_t num = (uint16_t)c->eax; '
                     f'if (!d) {{ trap(c, 0x{a:08x}u, "div0"); return; }} R8L(c->eax) = (uint8_t)(num / d); R8H(c->eax) = (uint8_t)(num % d);')
        self.emit('{ ' + L + ' }')

    def i_idiv(self, ins, ops, live, p):
        self.i_div(ins, ops, live, p, signed=True)

    def setcc(self, ins, ops, live, cc):
        self.emit(f'{self.lv(ins, ops[0])} = {COND[cc][0]} ? 1 : 0;')

    def cmovcc(self, ins, ops, live, cc):
        self.emit(f'if ({COND[cc][0]}) {self.lv(ins, ops[0])} = {self.rv(ins, ops[1])};')

    def bt(self, ins, ops, live, op):
        d, s = ops
        n = d.size * 8
        if d.type == X.X86_OP_MEM and s.type == X.X86_OP_REG:
            base = self.ea(ins, d)
            idx = self.rv(ins, s)
            loc = f'MEM32((uint32_t)({base} + (((int32_t){idx}) >> 5) * 4))'
            k = f'({idx} & 31)'
        else:
            loc = self.lv(ins, d)
            k = f'({self.rv(ins, s)} & {n - 1})'
        L = f'unsigned k = {k}; cf = ({loc} >> k) & 1;'
        if op == 'bts':
            L += f' {loc} |= (1u << k);'
        elif op == 'btr':
            L += f' {loc} &= ~(1u << k);'
        elif op == 'btc':
            L += f' {loc} ^= (1u << k);'
        self.emit('{ ' + L + ' }')

    def i_bt(self, i, o, l, p): self.bt(i, o, l, 'bt')
    def i_bts(self, i, o, l, p): self.bt(i, o, l, 'bts')
    def i_btr(self, i, o, l, p): self.bt(i, o, l, 'btr')
    def i_btc(self, i, o, l, p): self.bt(i, o, l, 'btc')

    def i_bsf(self, ins, ops, live, p, rev=False):
        d, s = ops
        fn = f'(31 - __builtin_clz(v))' if rev else '__builtin_ctz(v)'
        self.emit(f'{{ uint32_t v = {self.rv(ins, s)}; zf = (v == 0); if (v) {self.lv(ins, d)} = {fn}; }}')

    def i_bsr(self, i, o, l, p):
        self.i_bsf(i, o, l, p, rev=True)

    def i_xadd(self, ins, ops, live, p):
        n = ops[0].size * 8
        T = TY[n]
        d, s = self.lv(ins, ops[0]), self.lv(ins, ops[1])
        self.emit(f'{{ {T} a = {d}, b = {s}; {T} r = ({T})(a + b); {s} = a; {d} = r; cf = r < a; '
                  f'of = ((~(a ^ b) & (a ^ r)) >> {n - 1}) & 1; {self.szp(n, ALLF)} }}')

    def i_cmpxchg(self, ins, ops, live, p):
        n = ops[0].size * 8
        T = TY[n]
        d, s = self.lv(ins, ops[0]), self.lv(ins, ops[1])
        acc = {32: 'c->eax', 16: 'R16(c->eax)', 8: 'R8L(c->eax)'}[n]
        self.emit(f'{{ {T} a = {acc}, b = {d}; {T} r = ({T})(a - b); cf = a < b; '
                  f'of = (((a ^ b) & (a ^ r)) >> {n - 1}) & 1; {self.szp(n, ALLF)} '
                  f'if (zf) {d} = {s}; else {acc} = b; }}')

    def string_op(self, m):
        for base in ('movs', 'stos', 'lods', 'scas', 'cmps'):
            if m.startswith(base) and len(m) == len(base) + 1 and m[-1] in 'bwd':
                n = {'b': 8, 'w': 16, 'd': 32}[m[-1]]
                return lambda ins, ops, live, prefix: self.strop(ins, base, n, prefix, live)
        if m.startswith('set') and m[3:] in COND:
            return lambda ins, ops, live, prefix: self.setcc(ins, ops, live, m[3:])
        if m.startswith('cmov') and m[4:] in COND:
            return lambda ins, ops, live, prefix: self.cmovcc(ins, ops, live, m[4:])
        return None

    def strop(self, ins, op, n, prefix, live):
        T = TY[n]
        B = n // 8
        acc = {32: 'c->eax', 16: 'R16(c->eax)', 8: 'R8L(c->eax)'}[n]
        step = f'int32_t st = c->df ? -{B} : {B};'
        if op == 'movs':
            if prefix:
                self.emit(f'rep_movs(c, {B});')
            else:
                self.emit(f'{{ {step} MEM{n}(c->edi) = MEM{n}(c->esi); c->esi += st; c->edi += st; }}')
        elif op == 'stos':
            if prefix:
                self.emit(f'rep_stos(c, {B});')
            else:
                self.emit(f'{{ {step} MEM{n}(c->edi) = {acc}; c->edi += st; }}')
        elif op == 'lods':
            self.emit(f'{{ {step} {acc} = MEM{n}(c->esi); c->esi += st; }}')
        else:
            if op == 'scas':
                body = f'{T} a = {acc}, b = MEM{n}(c->edi); c->edi += st;'
            else:
                body = f'{T} a = MEM{n}(c->esi), b = MEM{n}(c->edi); c->esi += st; c->edi += st;'
            fl = (f'{T} r = ({T})(a - b); cf = a < b; of = (((a ^ b) & (a ^ r)) >> {n - 1}) & 1; '
                  f'{self.szp(n, ALLF)}')
            if prefix:
                stop = 'if (!zf) break;' if prefix in ('rep', 'repe') else 'if (zf) break;'
                self.emit(f'{{ {step} while (c->ecx) {{ c->ecx--; {body} {fl} {stop} }} }}')
            else:
                self.emit(f'{{ {step} {body} {fl} }}')

    # --- x87 ---
    def x87_bytes(self, ins):
        b = list(ins.bytes)
        i = 0
        while i < len(b) and b[i] in (0x9b, 0x26, 0x2e, 0x36, 0x3e, 0x64, 0x65, 0x66, 0x67):
            i += 1
        return b[i:]

    def is_x87(self, ins):
        b = self.x87_bytes(ins)
        return len(b) >= 2 and 0xd8 <= b[0] <= 0xdf

    def x87(self, ins, live):
        b = self.x87_bytes(ins)
        op, modrm = b[0], b[1]
        mod, r, rm = modrm >> 6, (modrm >> 3) & 7, modrm & 7
        e = self.emit
        a = ins.address
        if mod != 3:
            mop = next(o for o in ins.operands if o.type == X.X86_OP_MEM)
            ea = self.ea(ins, mop)
            arith = ('+', '*', 'cmp', 'cmpp', '-', 'r-', '/', 'r/')
            loads = {0xd8: f'(double)LDF32({ea})', 0xdc: f'LDF64({ea})',
                     0xda: f'(double)(int32_t)MEM32({ea})', 0xde: f'(double)(int16_t)MEM16({ea})'}
            if op in loads:
                v, k = loads[op], arith[r]
                if k in ('cmp', 'cmpp'):
                    e(f'c->fpu_sw = (c->fpu_sw & ~0x4500) | FCMP(ST(0), {v});' + (' FPOP();' if k == 'cmpp' else ''))
                elif k.startswith('r'):
                    e(f'ST(0) = {v} {k[1]} ST(0);')
                else:
                    e(f'ST(0) = ST(0) {k} {v};')
                return
            table = {
                (0xd9, 0): f'FPUSH((double)LDF32({ea}));',
                (0xd9, 2): f'STF32({ea}, (float)ST(0));',
                (0xd9, 3): f'STF32({ea}, (float)ST(0)); FPOP();',
                (0xd9, 5): f'c->fpu_cw = MEM16({ea});',
                (0xd9, 7): f'MEM16({ea}) = c->fpu_cw;',
                (0xd9, 4): f'fpu_ldenv(c, {ea});',
                (0xd9, 6): f'fpu_stenv(c, {ea});',
                (0xdb, 0): f'FPUSH((double)(int32_t)MEM32({ea}));',
                (0xdb, 2): f'MEM32({ea}) = (uint32_t)fist32(c, ST(0));',
                (0xdb, 3): f'MEM32({ea}) = (uint32_t)fist32(c, ST(0)); FPOP();',
                (0xdb, 5): f'FPUSH(LDF80({ea}));',
                (0xdb, 7): f'STF80({ea}, ST(0)); FPOP();',
                (0xdd, 0): f'FPUSH(LDF64({ea}));',
                (0xdd, 2): f'STF64({ea}, ST(0));',
                (0xdd, 3): f'STF64({ea}, ST(0)); FPOP();',
                (0xdd, 4): f'fpu_frstor(c, {ea});',
                (0xdd, 6): f'fpu_fnsave(c, {ea});',
                (0xdd, 7): f'MEM16({ea}) = FPU_SW(c);',
                (0xdf, 0): f'FPUSH((double)(int16_t)MEM16({ea}));',
                (0xdf, 2): f'MEM16({ea}) = (uint16_t)fist16(c, ST(0));',
                (0xdf, 3): f'MEM16({ea}) = (uint16_t)fist16(c, ST(0)); FPOP();',
                (0xdf, 5): f'FPUSH((double)(int64_t)MEM64({ea}));',
                (0xdf, 7): f'MEM64({ea}) = (uint64_t)fist64(c, ST(0)); FPOP();',
            }
            s = table.get((op, r))
            if s is None:
                self.rc.unimpl[f'x87 {op:02x}/{r}'] += 1
                e(f'trap(c, 0x{a:08x}u, "x87 {ins.mnemonic} {ins.op_str}"); return;')
            else:
                e(s)
            return
        i = rm
        if op in (0xd8, 0xdc, 0xde):
            pop = op == 0xde
            if op == 0xd8:
                dst, x, y = 'ST(0)', 'ST(0)', f'ST({i})'
            else:
                dst, x, y = f'ST({i})', f'ST({i})', 'ST(0)'
            if r in (2, 3) and op != 0xde:
                e(f'c->fpu_sw = (c->fpu_sw & ~0x4500) | FCMP(ST(0), ST({i}));' + (' FPOP();' if r == 3 else ''))
                return
            if op == 0xde and r == 3 and i == 1:
                e('c->fpu_sw = (c->fpu_sw & ~0x4500) | FCMP(ST(0), ST(1)); FPOP(); FPOP();')
                return
            if op == 0xd8:
                ops = {0: f'{x} + {y}', 1: f'{x} * {y}', 4: f'{x} - {y}', 5: f'{y} - {x}', 6: f'{x} / {y}', 7: f'{y} / {x}'}
            else:
                ops = {0: f'{x} + {y}', 1: f'{x} * {y}', 4: f'{y} - {x}', 5: f'{x} - {y}', 6: f'{y} / {x}', 7: f'{x} / {y}'}
            if r not in ops:
                self.rc.unimpl[f'x87 {op:02x} reg/{r}'] += 1
                e(f'trap(c, 0x{a:08x}u, "x87 {ins.mnemonic}"); return;')
                return
            e(f'{dst} = {ops[r]};' + (' FPOP();' if pop else ''))
            return
        if op == 0xd9:
            if r == 0:
                e(f'FPUSH(ST({i}));')
                return
            if r == 1:
                e(f'{{ double t = ST(0); ST(0) = ST({i}); ST({i}) = t; }}')
                return
            simple = {
                0xd0: '', 0xe0: 'ST(0) = -ST(0);', 0xe1: 'ST(0) = fabs(ST(0));',
                0xe4: 'c->fpu_sw = (c->fpu_sw & ~0x4500) | FCMP(ST(0), 0.0);',
                0xe5: 'c->fpu_sw = (c->fpu_sw & ~0x4700) | fxam(ST(0));',
                0xe8: 'FPUSH(1.0);', 0xe9: 'FPUSH(M_LN10 / M_LN2);', 0xea: 'FPUSH(M_LOG2E);',
                0xeb: 'FPUSH(M_PI);', 0xec: 'FPUSH(M_LN2 / M_LN10);', 0xed: 'FPUSH(M_LN2);', 0xee: 'FPUSH(0.0);',
                0xf0: 'ST(0) = exp2(ST(0)) - 1.0;',
                0xf1: 'ST(1) = ST(1) * log2(ST(0)); FPOP();',
                0xf2: 'ST(0) = tan(ST(0)); FPUSH(1.0);',
                0xf3: 'ST(1) = atan2(ST(1), ST(0)); FPOP();',
                0xf5: 'ST(0) = remainder(ST(0), ST(1));',
                0xf6: 'c->top = (c->top - 1) & 7;', 0xf7: 'c->top = (c->top + 1) & 7;',
                0xf8: 'ST(0) = fmod(ST(0), ST(1)); c->fpu_sw &= ~0x400;',
                0xf9: 'ST(1) = ST(1) * log2(ST(0) + 1.0); FPOP();',
                0xfa: 'ST(0) = sqrt(ST(0));',
                0xfb: '{ double v = ST(0); ST(0) = sin(v); FPUSH(cos(v)); }',
                0xfc: 'ST(0) = fpu_round(c, ST(0));',
                0xfd: 'ST(0) = ldexp(ST(0), (int)trunc(ST(1)));',
                0xfe: 'ST(0) = sin(ST(0));', 0xff: 'ST(0) = cos(ST(0));',
            }
            if modrm in simple:
                e(simple[modrm])
                return
        if op == 0xdd:
            if r == 0:
                return
            if r == 2:
                e(f'ST({i}) = ST(0);')
                return
            if r == 3:
                e(f'ST({i}) = ST(0); FPOP();')
                return
            if r in (4, 5):
                e(f'c->fpu_sw = (c->fpu_sw & ~0x4500) | FCMP(ST(0), ST({i}));' + (' FPOP();' if r == 5 else ''))
                return
        if op == 0xda and modrm == 0xe9:
            e('c->fpu_sw = (c->fpu_sw & ~0x4500) | FCMP(ST(0), ST(1)); FPOP(); FPOP();')
            return
        if op == 0xdb:
            if modrm == 0xe2:
                e('c->fpu_sw &= 0x7f00;')
                return
            if modrm == 0xe3:
                e('fpu_init(c);')
                return
            if r in (5, 6):
                e(f'{{ double x = ST(0), y = ST({i}); zf = x == y || isunordered(x, y); pf = isunordered(x, y); cf = x < y || isunordered(x, y); }}')
                return
        if op == 0xdf:
            if modrm == 0xe0:
                e('R16(c->eax) = FPU_SW(c);')
                return
            if r in (5, 6):
                e(f'{{ double x = ST(0), y = ST({i}); zf = x == y || isunordered(x, y); pf = isunordered(x, y); cf = x < y || isunordered(x, y); FPOP(); }}')
                return
        self.rc.unimpl[f'x87 {op:02x} {modrm:02x}'] += 1
        e(f'trap(c, 0x{a:08x}u, "x87 {ins.mnemonic} {ins.op_str}"); return;')

    # --- flag liveness ---
    def flag_effects(self, a):
        ins = self.ins(a)
        size, kind, tg = self.f.insns[a]
        if kind == 'stop' or ins is None:
            return 0, 0
        m = ins.mnemonic.split(' ')[-1]
        if kind == 'jcc':
            if m in JCC:
                return JCC[m][1], 0
            if m in ('loope', 'loopne'):
                return ZF, 0
            return 0, 0
        if kind == 'call':
            return 0, ALLF
        if kind in ('ret', 'tail', 'ijmp', 'switch', 'jmp'):
            return 0, 0
        if self.is_x87(ins):
            b = self.x87_bytes(ins)
            if b[0] in (0xdb, 0xdf) and (b[1] >> 6) == 3 and ((b[1] >> 3) & 7) in (5, 6):
                return 0, ZF | PF | CF
            return 0, 0
        if m in ('add', 'sub', 'cmp', 'and', 'or', 'xor', 'test', 'neg', 'xadd', 'cmpxchg'):
            return 0, ALLF
        if m in ('adc', 'sbb'):
            return CF, ALLF
        if m in ('inc', 'dec'):
            return 0, ALLF & ~CF
        if m in ('shl', 'sal', 'shr', 'sar', 'shld', 'shrd'):
            ops = ins.operands
            if len(ops) >= 2 and ops[-1].type != X.X86_OP_IMM:
                return ALLF, ALLF
            if len(ops) >= 2 and ops[-1].imm & 31 == 0:
                return 0, 0
            return 0, ALLF
        if m in ('rol', 'ror'):
            ops = ins.operands
            if len(ops) >= 2 and ops[-1].type != X.X86_OP_IMM:
                return CF | OF, CF | OF
            return 0, CF | OF
        if m in ('rcl', 'rcr'):
            return CF | OF, CF | OF
        if m in ('mul', 'imul'):
            return 0, ALLF
        if m in ('div', 'idiv'):
            return 0, 0
        if m in ('bt', 'bts', 'btr', 'btc', 'clc', 'stc'):
            return 0, CF
        if m == 'cmc':
            return CF, CF
        if m in ('bsf', 'bsr'):
            return 0, ZF
        if m == 'sahf':
            return 0, CF | PF | ZF | SF
        if m in ('lahf', 'pushfd'):
            return ALLF, 0
        if m == 'popfd':
            return 0, ALLF
        if m.startswith('scas') or m.startswith('cmps'):
            return ALLF, ALLF
        if m.startswith('set') and m[3:] in COND:
            return COND[m[3:]][1], 0
        if m.startswith('cmov') and m[4:] in COND:
            return COND[m[4:]][1], 0
        return 0, 0

    def liveness(self, order):
        info = {}
        succ = {}
        for a in order:
            size, kind, tg = self.f.insns[a]
            info[a] = self.flag_effects(a)
            s = []
            if kind in ('seq', 'call', 'jcc') and size:
                s.append(a + size)
            if kind in ('jcc', 'jmp', 'switch'):
                s.extend(t for t in tg if t in self.f.insns)
            succ[a] = [x for x in s if x in self.f.insns and self.f.insns[x][0]]
        preds = collections.defaultdict(list)
        for a, ss in succ.items():
            for x in ss:
                preds[x].append(a)
        live_in = dict.fromkeys(order, 0)
        live_out = dict.fromkeys(order, 0)
        work = collections.deque(reversed(order))
        queued = set(order)
        while work:
            a = work.popleft()
            queued.discard(a)
            out = 0
            for x in succ[a]:
                out |= live_in[x]
            live_out[a] = out
            uses, defs = info[a]
            new = uses | (out & ~defs)
            if new != live_in[a]:
                live_in[a] = new
                for p in preds[a]:
                    if p not in queued:
                        queued.add(p)
                        work.append(p)
        return live_out

    def generate(self, annotate):
        order = sorted(a for a, v in self.f.insns.items() if v[0])
        for a in order:
            self.ins(a)
        live = self.liveness(order)
        targets = {self.f.entry}
        for a in order:
            size, kind, tg = self.f.insns[a]
            if kind in ('jcc', 'jmp', 'switch'):
                targets.update(t for t in tg if t in self.f.insns and self.f.insns[t][0])
        body = []
        if order and order[0] != self.f.entry:
            body.append(f'goto L_{self.f.entry:08x};')
        for idx, a in enumerate(order):
            body.append(f'L_{a:08x}:;')
            size, kind, tg = self.f.insns[a]
            ins = self.ins(a)
            if annotate:
                body.append(f'/* {a:08x}: {ins.mnemonic} {ins.op_str} */')
            self.out = []
            try:
                self.gen(a, live[a])
            except NotImplementedError as ex:
                self.rc.unimpl[str(ex)] += 1
                self.out = [f'trap(c, 0x{a:08x}u, "unimpl {ins.mnemonic} {ins.op_str}"); return;']
            body.extend(self.out)
            if kind in ('seq', 'call', 'jcc'):
                fall = a + size
                nxt = order[idx + 1] if idx + 1 < len(order) else None
                if fall != nxt:
                    if fall in self.f.insns and self.f.insns[fall][0]:
                        body.append(f'goto L_{fall:08x};')
                        targets.add(fall)
                    else:
                        body.append(f'trap(c, 0x{fall:08x}u, "fell off decoded code"); return;')
        lines = [f'void f_{self.f.entry:08x}(CPU *c) {{',
                 f'    FN_PROLOGUE(0x{self.f.entry:08x}u);',
                 '    uint32_t cf = 0, pf = 0, zf = 0, sf = 0, of = 0;',
                 '    (void)cf; (void)pf; (void)zf; (void)sf; (void)of;']
        resume = sorted(t for t in self.rc.resume.get(self.f.entry, ()) if t in self.f.insns and self.f.insns[t][0])
        if resume:
            targets.update(resume)
            cases = ' '.join(f'case 0x{t:08x}u: goto L_{t:08x};' for t in resume)
            lines.append(f'    RESUME_PROLOGUE(0x{self.f.entry:08x}u) {{ switch (resume_target(&rf_)) {{ {cases} }} '
                         f'trap(c, 0x{self.f.entry:08x}u, "bad resume target"); return; }}')
        for ln in body:
            if ln.startswith('L_') and ln.endswith(':;') and int(ln[2:10], 16) not in targets:
                continue
            lines.append('    ' + ln)
        lines.append('}')
        return '\n'.join(lines) + '\n'


def write_output(rc, outdir, per_file, annotate, overrides=frozenset()):
    os.makedirs(outdir, exist_ok=True)
    entries = sorted(rc.funcs)
    with open(os.path.join(outdir, 'funcs.h'), 'w') as fh:
        fh.write('#pragma once\n#include "cpu.h"\n')
        for e in entries:
            fh.write(f'void f_{e:08x}(CPU *c);\n')
    nfiles = 0
    for i in range(0, len(entries), per_file):
        with open(os.path.join(outdir, f'code_{nfiles:03d}.c'), 'w') as fh:
            fh.write('#include "funcs.h"\n\n')
            for e in entries[i:i + per_file]:
                if e in overrides:
                    continue
                fh.write(Gen(rc, rc.funcs[e]).generate(annotate))
                fh.write('\n')
        nfiles += 1
    with open(os.path.join(outdir, 'map.txt'), 'w') as fh:
        for e in entries:
            for a, (size, kind, tg) in sorted(rc.funcs[e].insns.items()):
                if size:
                    fh.write(f'{a:08x} {e:08x}\n')
    with open(os.path.join(outdir, 'table.c'), 'w') as fh:
        fh.write('#include "funcs.h"\n#include "runtime.h"\n\n')
        fh.write(f'const uint32_t guest_entry = 0x{rc.pe.entry:08x}u;\n')
        fh.write(f'const uint32_t guest_code_lo = 0x{rc.pe.code_lo:08x}u, guest_code_hi = 0x{rc.pe.code_hi:08x}u;\n')
        fh.write('const GuestFunc guest_funcs[] = {\n')
        for e in entries:
            fh.write(f'    {{0x{e:08x}u, f_{e:08x}}},\n')
        fh.write('};\n')
        fh.write(f'const unsigned guest_func_count = {len(entries)};\n')
        pairs = sorted((t, e) for e, ts in rc.resume.items() for t in ts)
        fh.write('const GuestResume guest_resume[] = {\n')
        for t, e in pairs:
            fh.write(f'    {{0x{t:08x}u, 0x{e:08x}u}},\n')
        fh.write('    {0, 0}};\n')
        fh.write(f'const unsigned guest_resume_count = {len(pairs)};\n')
    return nfiles


def read_addrs(path):
    if not path or not os.path.exists(path):
        return []
    return [int(x.split('#')[0].split()[0], 16) for x in open(path) if x.split('#')[0].strip()]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('exe')
    ap.add_argument('-o', '--out', default='gen')
    ap.add_argument('--seeds', help='file of extra function entry addresses (hex, one per line)')
    ap.add_argument('--overrides', help='file of function entries implemented by the runtime instead (hex, one per line)')
    ap.add_argument('--per-file', type=int, default=400)
    ap.add_argument('--annotate', action='store_true')
    args = ap.parse_args()

    pe = PE(args.exe)
    rc = Recompiler(pe)
    seeds = read_addrs(args.seeds)
    overrides = set(read_addrs(args.overrides))
    rc.analyze(seeds + sorted(overrides))
    n_insns = sum(len(f.insns) for f in rc.funcs.values())
    print(f'functions: {len(rc.funcs)}  instructions (incl. duplicates): {n_insns}', file=sys.stderr)
    nfiles = write_output(rc, args.out, args.per_file, args.annotate, overrides)
    print(f'wrote {nfiles} source files to {args.out}', file=sys.stderr)
    if rc.unresolved_tables:
        found = sorted(set(rc.unresolved_tables))
        print(f'unresolved jump tables ({len(found)}):', ' '.join(f'{a:x}->[{t:x}]' for a, t in found), file=sys.stderr)
    if rc.unimpl:
        print('unimplemented:', rc.unimpl.most_common(), file=sys.stderr)


if __name__ == '__main__':
    main()
