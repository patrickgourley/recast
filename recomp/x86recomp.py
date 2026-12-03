#!/usr/bin/env python3
"""Static recompiler: 32-bit x86 PE DLL -> portable C.

Each discovered x86 function becomes a C function `void F_<addr>(CPU* c)` operating on an emulated
register file and a flat 32-bit guest address space (see runtime/x86rt.h). Direct calls become C
calls; indirect calls and imports go through the runtime's dispatch table. The generated code keeps
the guest stack in guest memory, so calling conventions, varargs and stack-allocated objects behave
exactly as on x86.

Usage: x86recomp.py <dll> <outdir> [--base 0xADDR] [--prefix NAME]
"""
import argparse
import collections
import os
import struct
import sys

import capstone
from capstone import x86 as X

# ----------------------------------------------------------------------------------------------
# PE image


class Image:
    def __init__(self, path, new_base=None):
        data = open(path, "rb").read()
        pe = struct.unpack_from("<I", data, 0x3C)[0]
        nsec = struct.unpack_from("<H", data, pe + 6)[0]
        optsize = struct.unpack_from("<H", data, pe + 20)[0]
        opt = pe + 24
        self.entry_rva = struct.unpack_from("<I", data, opt + 16)[0]
        self.base = struct.unpack_from("<I", data, opt + 28)[0]
        self.size = struct.unpack_from("<I", data, opt + 56)[0]
        self.preferred_base = self.base
        dirs = opt + 96
        self.dirs = [struct.unpack_from("<II", data, dirs + 8 * i) for i in range(16)]
        self.sections = []
        mem = bytearray(self.size)
        hdr = struct.unpack_from("<I", data, opt + 60)[0]
        mem[:hdr] = data[:hdr]
        for i in range(nsec):
            s = opt + optsize + i * 40
            name = data[s:s + 8].rstrip(b"\0").decode()
            vsize, va, rawsize, rawptr = struct.unpack_from("<IIII", data, s + 8)
            flags = struct.unpack_from("<I", data, s + 36)[0]
            n = min(rawsize, vsize) if vsize else rawsize
            mem[va:va + n] = data[rawptr:rawptr + n]
            self.sections.append((name, va, max(vsize, rawsize), flags))
        self.mem = mem
        self.relocs = self._relocs()
        if new_base is not None and new_base != self.base:
            delta = (new_base - self.base) & 0xFFFFFFFF
            for rva in self.relocs:
                v = struct.unpack_from("<I", mem, rva)[0]
                struct.pack_into("<I", mem, rva, (v + delta) & 0xFFFFFFFF)
            self.base = new_base
        self.exports = self._exports()
        self.imports = self._imports()

    def _relocs(self):
        rva, size = self.dirs[5]
        out = set()
        p = rva
        while p < rva + size:
            page, block = struct.unpack_from("<II", self.mem, p)
            if block == 0:
                break
            for i in range((block - 8) // 2):
                e = struct.unpack_from("<H", self.mem, p + 8 + 2 * i)[0]
                if e >> 12 == 3:
                    out.add(page + (e & 0xFFF))
            p += block
        return out

    def cstr(self, rva):
        end = self.mem.index(b"\0", rva)
        return self.mem[rva:end].decode("latin-1")

    def _exports(self):
        rva, size = self.dirs[0]
        out = {}
        if not rva:
            return out
        nfunc, nnames, funcs, names, ords = struct.unpack_from("<IIIII", self.mem, rva + 20)
        ordbase = struct.unpack_from("<I", self.mem, rva + 16)[0]
        named = {}
        for i in range(nnames):
            name = self.cstr(struct.unpack_from("<I", self.mem, names + 4 * i)[0])
            o = struct.unpack_from("<H", self.mem, ords + 2 * i)[0]
            named[o] = name
        for o in range(nfunc):
            frva = struct.unpack_from("<I", self.mem, funcs + 4 * o)[0]
            if frva:
                out[named.get(o, "#%d" % (o + ordbase))] = frva
        return out

    def _imports(self):
        """IAT slot rva -> (dll, name)."""
        rva, size = self.dirs[1]
        out = {}
        p = rva
        while True:
            ilt, _, _, name_rva, iat = struct.unpack_from("<IIIII", self.mem, p)
            if not name_rva:
                break
            dll = self.cstr(name_rva)
            src = ilt or iat
            i = 0
            while True:
                e = struct.unpack_from("<I", self.mem, src + 4 * i)[0]
                if not e:
                    break
                name = "#%d" % (e & 0xFFFF) if e & 0x80000000 else self.cstr(e + 2)
                out[iat + 4 * i] = (dll, name)
                i += 1
            p += 20
        return out

    def is_code(self, va):
        rva = va - self.base
        for name, sva, size, flags in self.sections:
            if sva <= rva < sva + size:
                return bool(flags & 0x20000000)
        return False

    def is_writable_data(self, va):
        """Writable, non-executable section: may hold self-modifying code (Fire.dll's inner loops)."""
        rva = va - self.base
        for name, sva, size, flags in self.sections:
            if sva <= rva < sva + size:
                return bool(flags & 0x80000000) and not flags & 0x20000000
        return False

    def u32(self, va):
        return struct.unpack_from("<I", self.mem, va - self.base)[0]


# ----------------------------------------------------------------------------------------------
# Decoding and function discovery

REG32 = {"eax": 0, "ecx": 1, "edx": 2, "ebx": 3, "esp": 4, "ebp": 5, "esi": 6, "edi": 7}
REG16 = {"ax": 0, "cx": 1, "dx": 2, "bx": 3, "sp": 4, "bp": 5, "si": 6, "di": 7}
REG8L = {"al": 0, "cl": 1, "dl": 2, "bl": 3}
REG8H = {"ah": 0, "ch": 1, "dh": 2, "bh": 3}

JCC = {
    "jo": "of", "jno": "!of", "jb": "cf", "jae": "!cf", "je": "zf", "jne": "!zf",
    "jbe": "(cf|zf)", "ja": "!(cf|zf)", "js": "sf", "jns": "!sf", "jp": "pf", "jnp": "!pf",
    "jl": "(sf!=of)", "jge": "(sf==of)", "jle": "(zf|(sf!=of))", "jg": "(!zf&&sf==of)",
}
JCC_USES = {
    "jo": "o", "jno": "o", "jb": "c", "jae": "c", "je": "z", "jne": "z", "jbe": "cz", "ja": "cz", "js": "s", "jns": "s",
    "jp": "p", "jnp": "p", "jl": "so", "jge": "so", "jle": "zso", "jg": "zso",
}
ALL_FLAGS = frozenset("czsop")
FLAG_NAMES = {"c": "cf", "z": "zf", "s": "sf", "o": "of", "p": "pf"}
ALU_OPS = ("add", "sub", "cmp", "and", "or", "xor", "test", "adc", "sbb")
STRING_OPS = ("rep movsd", "rep movsb", "rep movsw", "rep stosd", "rep stosb", "rep stosw", "movsd", "movsb", "movsw", "stosd", "stosb", "stosw",
              "repne scasb", "repne scasw", "repe cmpsb", "repe cmpsw", "repe cmpsd", "lodsb", "lodsw", "lodsd", "scasb", "cmpsb")
SETCC = {"set" + k[1:]: v for k, v in JCC.items()}


class LockFree:
    """A LOCK-prefixed instruction, recompiled as its plain form: guest threads run one at a time
    under the runtime's lock, so every instruction is already atomic."""

    def __init__(self, ins):
        self._ins = ins
        self.mnemonic = ins.mnemonic[len("lock "):]

    def __getattr__(self, name):
        return getattr(self._ins, name)


class Recompiler:
    def __init__(self, image, prefix):
        self.img = image
        self.prefix = prefix
        self.md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        self.md.detail = True
        self.cache = {}
        self.entries = set()
        self.functions = {}
        self.jump_tables = {}
        self.unhandled = collections.Counter()
        self.reloc_va = {self.img.base + r for r in self.img.relocs}

    def insn(self, va):
        if va in self.cache:
            return self.cache[va]
        off = va - self.img.base
        code = bytes(self.img.mem[off:off + 16])
        ins = next(self.md.disasm(code, va, 1), None)
        if ins is not None and ins.mnemonic.startswith("lock "):
            ins = LockFree(ins)
        self.cache[va] = ins
        return ins

    def seed_entries(self):
        for name, rva in self.img.exports.items():
            if self.img.is_code(self.img.base + rva):
                self.entries.add(self.img.base + rva)
        self.entries.add(self.img.base + self.img.entry_rva)
        for rva in self.img.relocs:
            v = struct.unpack_from("<I", self.img.mem, rva)[0]
            if self.img.is_code(v):
                self.entries.add(v)

    def jump_table(self, ins):
        """Targets of `jmp [reg*4 + table]`, read until the table stops being relocated code pointers."""
        op = ins.operands[0]
        if op.type != X.X86_OP_MEM or op.mem.base != 0 or op.mem.scale != 4 or op.mem.index == 0:
            return None
        table = op.mem.disp & 0xFFFFFFFF
        targets = []
        p = table
        while p in self.reloc_va and self.img.is_code(self.img.u32(p)):
            targets.append(self.img.u32(p))
            p += 4
        return targets or None

    def discover(self, entry):
        """Recursive descent over one function; returns its instruction addresses."""
        seen = set()
        work = [entry]
        calls = set()
        while work:
            va = work.pop()
            while va not in seen:
                if not (self.img.is_code(va) or (self.img.is_writable_data(entry) and self.img.is_writable_data(va))):
                    break
                ins = self.insn(va)
                if ins is None:
                    break
                seen.add(va)
                m = ins.mnemonic
                nxt = va + ins.size
                if m == "call":
                    op = ins.operands[0]
                    if op.type == X.X86_OP_IMM:
                        calls.add(op.imm & 0xFFFFFFFF)
                    va = nxt
                    continue
                if m in ("ret", "retf", "int3", "hlt", "ud2"):
                    break
                if m == "jmp":
                    op = ins.operands[0]
                    if op.type == X.X86_OP_IMM:
                        t = op.imm & 0xFFFFFFFF
                        if t not in self.entries or t == entry:
                            work.append(t)
                    else:
                        tbl = self.jump_table(ins)
                        if tbl:
                            self.jump_tables[va] = tbl
                            work.extend(tbl)
                    break
                if m in JCC or m in ("jecxz", "loop"):
                    t = ins.operands[0].imm & 0xFFFFFFFF
                    if t not in self.entries or t == entry:
                        work.append(t)
                    va = nxt
                    continue
                va = nxt
        return seen, calls

    def run(self):
        self.seed_entries()
        pending = list(self.entries)
        while pending:
            e = pending.pop()
            if e in self.functions:
                continue
            body, calls = self.discover(e)
            self.functions[e] = body
            for t in calls:
                if (self.img.is_code(t) or self.img.is_writable_data(t)) and t not in self.entries:
                    self.entries.add(t)
                    pending.append(t)

    # ------------------------------------------------------------------------------------------
    # Operand helpers

    def reg(self, name):
        if name in REG32:
            return "c->r[%d].e" % REG32[name], 4
        if name in REG16:
            return "c->r[%d].x" % REG16[name], 2
        if name in REG8L:
            return "c->r[%d].b.l" % REG8L[name], 1
        if name in REG8H:
            return "c->r[%d].b.h" % REG8H[name], 1
        raise KeyError(name)

    def patchable(self, ins):
        return self.img.is_writable_data(ins.address)

    def code_ref(self, va):
        """Where a patchable operand at va is read from at run time."""
        return "0x%Xu" % va

    def disp_expr(self, ins, disp):
        if not self.patchable(ins) or ins.disp_size == 0:
            return "0x%Xu" % (disp & 0xFFFFFFFF)
        a = self.code_ref(ins.address + ins.disp_offset)
        return {1: "(uint32_t)(int8_t)R8(%s)", 2: "(uint32_t)(int16_t)R16(%s)", 4: "R32(%s)"}[ins.disp_size] % a

    def imm_expr(self, ins, op, n=None):
        n = n or 8 * (op.size or 4)
        mask = (1 << n) - 1
        if not self.patchable(ins) or ins.imm_size == 0:
            return "0x%Xu" % (op.imm & mask)
        a = self.code_ref(ins.address + ins.imm_offset)
        raw = {1: "(uint32_t)(int8_t)R8(%s)", 2: "(uint32_t)(int16_t)R16(%s)", 4: "R32(%s)"}[ins.imm_size] % a
        return "((%s)&0x%Xu)" % (raw, mask)

    def addr(self, ins, op):
        parts = []
        m = op.mem
        if m.base:
            parts.append(self.reg(ins.reg_name(m.base))[0])
        if m.index:
            r = self.reg(ins.reg_name(m.index))[0]
            parts.append(r if m.scale == 1 else "%s*%d" % (r, m.scale))
        if m.disp or not parts or (self.patchable(ins) and ins.disp_size):
            parts.append(self.disp_expr(ins, m.disp))
        expr = "(uint32_t)(" + "+".join(parts) + ")"
        if m.segment and ins.reg_name(m.segment) == "fs":
            expr = "(uint32_t)(c->fsbase+%s)" % expr
        return expr

    def read(self, ins, op, a=None):
        if op.type == X.X86_OP_REG:
            return self.reg(ins.reg_name(op.reg))[0]
        if op.type == X.X86_OP_IMM:
            return self.imm_expr(ins, op)
        if op.size not in (1, 2, 4, 8):
            raise KeyError("operand size %d" % op.size)
        return "R%d(%s)" % (8 * op.size, a or self.addr(ins, op))

    def write(self, ins, op, value, a=None):
        if op.type == X.X86_OP_REG:
            return "%s=(%s);" % (self.reg(ins.reg_name(op.reg))[0], value)
        if op.size not in (1, 2, 4, 8):
            raise KeyError("operand size %d" % op.size)
        return "W%d(%s,%s);" % (8 * op.size, a or self.addr(ins, op), value)

    # ------------------------------------------------------------------------------------------
    # Instruction translation

    def tail(self, target):
        if target in self.functions:
            return "%s_%08X(c);return;" % (self.prefix, target)
        return "dispatch(c,0x%Xu);return;" % target

    def translate_with_flags(self, ins, entry, body, labels):
        """Translates one instruction, computing only the flags that are live afterwards. Flags are
        function locals; helpers that work on the CPU struct's flags are synced around."""
        m = ins.mnemonic
        live = self.live_out.get(ins.address, ALL_FLAGS)
        uses, kills = self.effects.get(ins.address, (ALL_FLAGS, frozenset()))
        if m in ALU_OPS or m in ("inc", "dec", "neg"):
            return self.alu_inline(ins, live)
        code = self.translate(ins, entry, body, labels)
        helper = (m in ("shl", "sal", "shr", "sar", "rol", "ror", "rcl", "rcr", "shld", "shrd", "imul", "mul", "div", "idiv",
                        "popfd", "pushfd", "lahf", "scasb", "cmpsb", "repne scasb", "repne scasw", "repe cmpsb", "repe cmpsw", "repe cmpsd")
                  or (self.x87_opcode(ins) and kills))
        if not helper:
            return code
        pre = "".join("c->%s=%s;" % (FLAG_NAMES[f], FLAG_NAMES[f]) for f in sorted(uses | (live & ALL_FLAGS)))
        post = "".join("%s=c->%s;" % (FLAG_NAMES[f], FLAG_NAMES[f]) for f in sorted(live))
        return "{%s%s%s}" % (pre, code, post)

    def alu_inline(self, ins, live):
        m = ins.mnemonic
        ops = ins.operands
        n = ops[0].size * 8
        mask = (1 << n) - 1
        sb = 1 << (n - 1)
        dst = ops[0]
        a = self.addr(ins, dst) if dst.type == X.X86_OP_MEM else None
        out = []
        if a:
            out.append("uint32_t ea=%s;" % a)
        av = self.read(ins, dst, "ea" if a else None)
        out.append("uint32_t a=%s;" % av)
        if m in ALU_OPS:
            bv = self.imm_expr(ins, ops[1], n) if ops[1].type == X.X86_OP_IMM else self.read(ins, ops[1])
            out.append("uint32_t b=%s;" % bv)
        M_ = "0x%Xu" % mask
        SB = "0x%Xu" % sb
        if m in ("add", "adc"):
            carry = "+cf" if m == "adc" else ""
            out.append("uint64_t w=(uint64_t)a+b%s;uint32_t r=(uint32_t)w&%s;" % (carry, M_))
            if "c" in live: out.append("cf=w>%s;" % M_)
            if "o" in live: out.append("of=((a^r)&(b^r)&%s)!=0;" % SB)
        elif m in ("sub", "cmp", "sbb"):
            borrow = "-cf" if m == "sbb" else ""
            out.append("uint32_t r=(a-b%s)&%s;" % (borrow, M_))
            if "c" in live: out.append("cf=%s;" % ("(uint64_t)a<(uint64_t)b+cf" if m == "sbb" else "a<b"))
            if "o" in live: out.append("of=((a^b)&(a^r)&%s)!=0;" % SB)
        elif m in ("and", "test", "or", "xor"):
            o = {"and": "&", "test": "&", "or": "|", "xor": "^"}[m]
            out.append("uint32_t r=(a%sb)&%s;" % (o, M_))
            if "c" in live: out.append("cf=0;")
            if "o" in live: out.append("of=0;")
        elif m == "inc":
            out.append("uint32_t r=(a+1)&%s;" % M_)
            if "o" in live: out.append("of=r==%s;" % SB)
        elif m == "dec":
            out.append("uint32_t r=(a-1)&%s;" % M_)
            if "o" in live: out.append("of=a==%s;" % SB)
        elif m == "neg":
            out.append("uint32_t r=(0-a)&%s;" % M_)
            if "c" in live: out.append("cf=a!=0;")
            if "o" in live: out.append("of=a==%s;" % SB)
        if "z" in live: out.append("zf=r==0;")
        if "s" in live: out.append("sf=(r&%s)!=0;" % SB)
        if "p" in live: out.append("pf=parity8(r);")
        if m not in ("cmp", "test"):
            out.append(self.write(ins, dst, "r", "ea" if a else None))
        return "{" + "".join(out) + "}"

    def translate(self, ins, entry, body, labels):
        m = ins.mnemonic
        ops = ins.operands
        nxt = ins.address + ins.size
        b0 = ins.bytes[0]

        # x87 by opcode bytes (skip prefixes)
        raw = bytes(ins.bytes)
        k = 0
        while k < len(raw) and raw[k] in (0x26, 0x2E, 0x36, 0x3E, 0x64, 0x65, 0x66, 0x67, 0xF2, 0xF3, 0x9B) and k < len(raw) - 1:
            k += 1
        if 0xD8 <= raw[k] <= 0xDF:
            return self.x87(ins, raw[k], raw[k + 1])

        if m in ("nop", "wait", "fwait", "pause"):
            return ""
        if m in ("cld", "std"):
            return "c->df=%d;" % (m == "std")
        if m == "mov":
            if ops[0].type == X.X86_OP_MEM and ops[1].type != X.X86_OP_MEM:
                return self.write(ins, ops[0], self.read(ins, ops[1]))
            return self.write(ins, ops[0], self.read(ins, ops[1]))
        if m == "movzx":
            return self.write(ins, ops[0], self.read(ins, ops[1]))
        if m == "movsx":
            src = self.read(ins, ops[1])
            cast = "(int8_t)" if ops[1].size == 1 else "(int16_t)"
            return self.write(ins, ops[0], "(uint32_t)(int32_t)%s(%s)" % (cast, src))
        if m == "lea":
            return self.write(ins, ops[0], self.addr(ins, ops[1]).replace("c->fsbase+", ""))
        if m == "push":
            return "PUSH32(c,%s);" % self.read(ins, ops[0])
        if m == "pop":
            if ops[0].type == X.X86_OP_MEM:
                return "{uint32_t v=POP32(c);%s}" % self.write(ins, ops[0], "v")
            return "{uint32_t v=POP32(c);%s}" % self.write(ins, ops[0], "v")
        if m == "pushal":
            return "{uint32_t sp=c->r[4].e;for(int i=0;i<8;i++)PUSH32(c,i==4?sp:c->r[i].e);}"
        if m == "popal":
            return "for(int i=7;i>=0;i--){uint32_t v=POP32(c);if(i!=4)c->r[i].e=v;}"
        if m == "pushfd":
            return "PUSH32(c,getflags(c));"
        if m == "popfd":
            return "setflags(c,POP32(c));"
        if m == "xchg":
            if ops[0].type == X.X86_OP_MEM or ops[1].type == X.X86_OP_MEM:
                mem, reg = (ops[0], ops[1]) if ops[0].type == X.X86_OP_MEM else (ops[1], ops[0])
                a = self.addr(ins, mem)
                return "{uint32_t a=%s;uint32_t t=%s;%s%s}" % (a, self.read(ins, mem, "a"), self.write(ins, mem, self.read(ins, reg), "a"), self.write(ins, reg, "t"))
            return "{uint32_t t=%s;%s%s}" % (self.read(ins, ops[0]), self.write(ins, ops[0], self.read(ins, ops[1])), self.write(ins, ops[1], "t"))
        if m == "bswap":
            r = self.read(ins, ops[0])
            return self.write(ins, ops[0], "__builtin_bswap32(%s)" % r)
        if m == "cdq":
            return "c->r[2].e=(uint32_t)((int32_t)c->r[0].e>>31);"
        if m == "cwde":
            return "c->r[0].e=(uint32_t)(int32_t)(int16_t)c->r[0].x;"
        if m == "cbw":
            return "c->r[0].x=(uint16_t)(int16_t)(int8_t)c->r[0].b.l;"
        if m == "cwd":
            return "c->r[2].x=(uint16_t)((int16_t)c->r[0].x>>15);"
        if m == "leave":
            return "c->r[4].e=c->r[5].e;c->r[5].e=POP32(c);"
        if m in ("clc", "stc", "cmc"):
            return {"clc": "cf=0;", "stc": "cf=1;", "cmc": "cf=!cf;"}[m]
        if m == "sahf":
            return "{uint8_t h=c->r[0].b.h;cf=h&1;pf=(h>>2)&1;zf=(h>>6)&1;sf=(h>>7)&1;}"
        if m == "lahf":
            return "c->r[0].b.h=(uint8_t)(getflags(c)&0xFF);"
        if m in ("bt", "bts", "btr", "btc"):
            n = ops[0].size * 8
            dst = ops[0]
            a = self.addr(ins, dst) if dst.type == X.X86_OP_MEM else None
            pre = "uint32_t a=%s;" % a if a else ""
            av = self.read(ins, dst, "a" if a else None)
            bit = "((%s)&%d)" % (self.read(ins, ops[1]), n - 1)
            code = "{%suint32_t v=%s;uint32_t b=%s;cf=(v>>b)&1;" % (pre, av, bit)
            if m != "bt":
                expr = {"bts": "v|(1u<<b)", "btr": "v&~(1u<<b)", "btc": "v^(1u<<b)"}[m]
                code += self.write(ins, dst, expr, "a" if a else None)
            return code + "}"
        if m == "cpuid":
            return "x86_cpuid(c);"
        if m == "rdtsc":
            return "x86_rdtsc(c);"

        if m in ("add", "sub", "cmp", "and", "or", "xor", "test", "adc", "sbb"):
            n = ops[0].size * 8
            dst = ops[0]
            a = self.addr(ins, dst) if dst.type == X.X86_OP_MEM else None
            pre = "uint32_t a=%s;" % a if a else ""
            av = self.read(ins, dst, "a" if a else None)
            bv = self.read(ins, ops[1])
            if ops[1].type == X.X86_OP_IMM:
                bv = self.imm_expr(ins, ops[1], n)
            op = {"add": "ADD", "sub": "SUB", "cmp": "SUB", "and": "AND", "or": "OR", "xor": "XOR", "test": "AND", "adc": "ADC", "sbb": "SBB"}[m]
            body_ = "uint32_t r=%s%d(c,%s,%s);" % (op, n, av, bv)
            if m not in ("cmp", "test"):
                body_ += self.write(ins, dst, "r", "a" if a else None)
            return "{%s%s}" % (pre, body_)
        if m in ("inc", "dec", "neg", "not"):
            n = ops[0].size * 8
            dst = ops[0]
            a = self.addr(ins, dst) if dst.type == X.X86_OP_MEM else None
            pre = "uint32_t a=%s;" % a if a else ""
            av = self.read(ins, dst, "a" if a else None)
            if m == "not":
                expr = "(~(%s))&0x%X" % (av, (1 << n) - 1)
            else:
                expr = "%s%d(c,%s)" % (m.upper(), n, av)
            return "{%suint32_t r=%s;%s}" % (pre, expr, self.write(ins, dst, "r", "a" if a else None))
        if m in ("shl", "sal", "shr", "sar", "rol", "ror", "rcl", "rcr"):
            n = ops[0].size * 8
            dst = ops[0]
            a = self.addr(ins, dst) if dst.type == X.X86_OP_MEM else None
            pre = "uint32_t a=%s;" % a if a else ""
            av = self.read(ins, dst, "a" if a else None)
            cnt = self.read(ins, ops[1]) if len(ops) > 1 else "1"
            name = "SHL" if m == "sal" else m.upper()
            return "{%suint32_t r=%s%d(c,%s,(%s)&31);%s}" % (pre, name, n, av, cnt, self.write(ins, dst, "r", "a" if a else None))
        if m in ("shld", "shrd"):
            dst = ops[0]
            a = self.addr(ins, dst) if dst.type == X.X86_OP_MEM else None
            pre = "uint32_t a=%s;" % a if a else ""
            av = self.read(ins, dst, "a" if a else None)
            return "{%suint32_t r=%s32(c,%s,%s,(%s)&31);%s}" % (pre, m.upper(), av, self.read(ins, ops[1]), self.read(ins, ops[2]), self.write(ins, dst, "r", "a" if a else None))
        if m == "imul":
            if len(ops) == 1:
                n = ops[0].size * 8
                return "IMUL1_%d(c,%s);" % (n, self.read(ins, ops[0]))
            n = ops[0].size * 8
            src = self.read(ins, ops[1]) if len(ops) == 2 else self.read(ins, ops[1])
            factor = self.read(ins, ops[0]) if len(ops) == 2 else self.read(ins, ops[2])
            if len(ops) == 3 and ops[2].type == X.X86_OP_IMM:
                factor = "0x%Xu" % (ops[2].imm & 0xFFFFFFFF)
            return self.write(ins, ops[0], "IMUL%d(c,%s,%s)" % (n, src, factor))
        if m in ("mul", "div", "idiv"):
            n = ops[0].size * 8
            return "%s1_%d(c,%s);" % (m.upper(), n, self.read(ins, ops[0]))
        if m in SETCC:
            return self.write(ins, ops[0], "(uint8_t)(%s?1:0)" % SETCC[m])
        if m.startswith("cmov"):
            cc = "j" + m[4:]
            return "if(%s){%s}" % (JCC[cc], self.write(ins, ops[0], self.read(ins, ops[1])))
        if m in ("rep movsd", "rep movsb", "rep movsw", "rep stosd", "rep stosb", "rep stosw", "movsd", "movsb", "movsw", "stosd", "stosb", "stosw",
                 "repne scasb", "repne scasw", "repe cmpsb", "repe cmpsw", "repe cmpsd", "lodsb", "lodsw", "lodsd", "scasb", "cmpsb"):
            return "STR_%s(c);" % m.replace(" ", "_").upper()

        if m == "call":
            op = ops[0]
            if op.type == X.X86_OP_IMM:
                t = op.imm & 0xFFFFFFFF
                fn = "%s_%08X(c);" % (self.prefix, t) if t in self.functions else "dispatch(c,0x%Xu);" % t
                return "PUSH32(c,0x%Xu);%s" % (nxt, fn)
            return "{uint32_t t=%s;PUSH32(c,0x%Xu);dispatch(c,t);}" % (self.read(ins, op), nxt)
        if m == "ret":
            n = ops[0].imm if ops else 0
            return "c->r[4].e+=%d;return;" % (4 + n)
        if m == "jmp":
            op = ops[0]
            if op.type == X.X86_OP_IMM:
                t = op.imm & 0xFFFFFFFF
                if t in body:
                    return "goto L_%08X;" % t
                return self.tail(t)
            tbl = self.jump_tables.get(ins.address)
            target = self.read(ins, op)
            if tbl:
                cases = "".join("case 0x%Xu:goto L_%08X;" % (t, t) for t in sorted(set(tbl)) if t in body)
                return "{uint32_t t=%s;switch(t){%sdefault:dispatch(c,t);return;}}" % (target, cases)
            return "dispatch(c,%s);return;" % target
        if m in JCC:
            t = ops[0].imm & 0xFFFFFFFF
            dest = "goto L_%08X;" % t if t in body else "{%s}" % self.tail(t)
            return "if(%s)%s" % (JCC[m], dest)
        if m == "jecxz":
            t = ops[0].imm & 0xFFFFFFFF
            dest = "goto L_%08X;" % t if t in body else "{%s}" % self.tail(t)
            return "if(c->r[1].e==0)%s" % dest
        if m == "loop":
            t = ops[0].imm & 0xFFFFFFFF
            dest = "goto L_%08X;" % t if t in body else "{%s}" % self.tail(t)
            return "if(--c->r[1].e!=0)%s" % dest
        if m in ("int3", "hlt", "ud2"):
            return "x86_trap(c,0x%Xu);return;" % ins.address
        self.unhandled[m] += 1
        return "x86_unhandled(c,0x%Xu,\"%s %s\");return;" % (ins.address, m, ins.op_str.replace('"', "'"))

    def x87(self, ins, op, modrm):
        mod = modrm >> 6
        reg = (modrm >> 3) & 7
        rm = modrm & 7
        mem = next((o for o in ins.operands if o.type == X.X86_OP_MEM), None)
        a = self.addr(ins, mem) if mem is not None and mod != 3 else None
        arith = ["add", "mul", "com", "comp", "sub", "subr", "div", "divr"]
        if mod != 3:
            if op in (0xD8, 0xDC, 0xDA, 0xDE):
                load = {0xD8: "RF32(%s)", 0xDC: "RF64(%s)", 0xDA: "(double)(int32_t)R32(%s)", 0xDE: "(double)(int16_t)R16(%s)"}[op] % a
                return "FARITH_%s(c,%s);" % (arith[reg].upper(), load)
            if op == 0xD9:
                return {0: "FPUSH(c,RF32(%s));" % a, 2: "WF32(%s,FST0(c));" % a, 3: "WF32(%s,FST0(c));FPOP(c);" % a,
                        5: "c->fpcw=R16(%s);" % a, 7: "W16(%s,c->fpcw);" % a,
                        4: "/*fldenv*/", 6: "/*fnstenv*/"}.get(reg) or self.bad(ins)
            if op == 0xDB:
                return {0: "FPUSH(c,(double)(int32_t)R32(%s));" % a, 2: "W32(%s,(uint32_t)FIST32(c));" % a,
                        3: "W32(%s,(uint32_t)FIST32(c));FPOP(c);" % a, 5: "FPUSH(c,RF80(%s));" % a,
                        7: "WF80(%s,FST0(c));FPOP(c);" % a}.get(reg) or self.bad(ins)
            if op == 0xDD:
                return {0: "FPUSH(c,RF64(%s));" % a, 2: "WF64(%s,FST0(c));" % a, 3: "WF64(%s,FST0(c));FPOP(c);" % a,
                        7: "W16(%s,FSW(c));" % a, 4: "/*frstor*/", 6: "/*fnsave*/"}.get(reg) or self.bad(ins)
            if op == 0xDF:
                return {0: "FPUSH(c,(double)(int16_t)R16(%s));" % a, 2: "W16(%s,(uint16_t)FIST16(c));" % a,
                        3: "W16(%s,(uint16_t)FIST16(c));FPOP(c);" % a, 5: "FPUSH(c,(double)(int64_t)R64(%s));" % a,
                        7: "W64(%s,(uint64_t)FIST64(c));FPOP(c);" % a}.get(reg) or self.bad(ins)
            return self.bad(ins)
        i = rm
        if op == 0xD8:
            return "FARITH_%s(c,FST(c,%d));" % (arith[reg].upper(), i)
        if op == 0xDC:
            return {0: "FSETI(c,%d,FST(c,%d)+FST0(c));", 1: "FSETI(c,%d,FST(c,%d)*FST0(c));",
                    2: "FCOM(c,FST(c,%d));", 3: "FCOM(c,FST(c,%d));FPOP(c);",
                    4: "FSETI(c,%d,FST0(c)-FST(c,%d));", 5: "FSETI(c,%d,FST(c,%d)-FST0(c));",
                    6: "FSETI(c,%d,FST0(c)/FST(c,%d));", 7: "FSETI(c,%d,FST(c,%d)/FST0(c));"}[reg].replace("%d", str(i))
        if op == 0xDE:
            if reg == 3 and rm == 1:
                return "FCOM(c,FST(c,1));FPOP(c);FPOP(c);"
            return {0: "FSETI(c,%d,FST(c,%d)+FST0(c));FPOP(c);", 1: "FSETI(c,%d,FST(c,%d)*FST0(c));FPOP(c);",
                    4: "FSETI(c,%d,FST0(c)-FST(c,%d));FPOP(c);", 5: "FSETI(c,%d,FST(c,%d)-FST0(c));FPOP(c);",
                    6: "FSETI(c,%d,FST0(c)/FST(c,%d));FPOP(c);", 7: "FSETI(c,%d,FST(c,%d)/FST0(c));FPOP(c);"}.get(reg, "").replace("%d", str(i)) or self.bad(ins)
        if op == 0xD9:
            if reg == 0:
                return "FPUSH(c,FST(c,%d));" % i
            if reg == 1:
                return "FXCH(c,%d);" % i
            x = {0xD0: "", 0xE0: "FSET0(c,-FST0(c));", 0xE1: "FSET0(c,fabs(FST0(c)));", 0xE4: "FCOM(c,0.0);",
                 0xE5: "FXAM(c);", 0xE8: "FPUSH(c,1.0);", 0xE9: "FPUSH(c,3.321928094887362);",
                 0xEA: "FPUSH(c,1.4426950408889634);", 0xEB: "FPUSH(c,3.141592653589793);",
                 0xEC: "FPUSH(c,0.3010299956639812);", 0xED: "FPUSH(c,0.6931471805599453);", 0xEE: "FPUSH(c,0.0);",
                 0xF0: "FSET0(c,exp2(FST0(c))-1.0);", 0xF1: "{double v=FST(c,1)*log2(FST0(c));FPOP(c);FSET0(c,v);}",
                 0xF2: "FSET0(c,tan(FST0(c)));FPUSH(c,1.0);c->c2=0;", 0xF3: "{double v=atan2(FST(c,1),FST0(c));FPOP(c);FSET0(c,v);}",
                 0xF5: "FSET0(c,remainder(FST0(c),FST(c,1)));c->c2=0;", 0xF8: "FSET0(c,fmod(FST0(c),FST(c,1)));c->c2=0;",
                 0xFA: "FSET0(c,sqrt(FST0(c)));", 0xFB: "{double v=FST0(c);FSET0(c,sin(v));FPUSH(c,cos(v));c->c2=0;}",
                 0xFC: "FSET0(c,FROUND(c,FST0(c)));", 0xFD: "FSET0(c,ldexp(FST0(c),(int)trunc(FST(c,1))));",
                 0xFE: "FSET0(c,sin(FST0(c)));c->c2=0;", 0xFF: "FSET0(c,cos(FST0(c)));c->c2=0;"}.get(modrm)
            return x if x is not None else self.bad(ins)
        if op in (0xDA, 0xDB) and 0xC0 <= modrm <= 0xDF:
            cond = ["cf", "zf", "(cf|zf)", "pf"][(modrm - 0xC0) >> 3]
            if op == 0xDB:
                cond = "!" + cond
            return "if(%s)FSET0(c,FST(c,%d));" % (cond, i)
        if op == 0xDA and modrm == 0xE9:
            return "FCOM(c,FST(c,1));FPOP(c);FPOP(c);"
        if op == 0xDB:
            if modrm in (0xE2, 0xE3):
                return "" if modrm == 0xE2 else "FINIT(c);"
            if 0xE8 <= modrm <= 0xF7:
                return "FCOMI(c,FST(c,%d));" % i
            return self.bad(ins)
        if op == 0xDD:
            if reg == 0:
                return ""
            if reg == 2:
                return "FSETI(c,%d,FST0(c));" % i
            if reg == 3:
                return "FSETI(c,%d,FST0(c));FPOP(c);" % i
            if reg == 4:
                return "FCOM(c,FST(c,%d));" % i
            if reg == 5:
                return "FCOM(c,FST(c,%d));FPOP(c);" % i
            return self.bad(ins)
        if op == 0xDF:
            if modrm == 0xE0:
                return "c->r[0].x=FSW(c);"
            if 0xE8 <= modrm <= 0xF7:
                return "FCOMI(c,FST(c,%d));FPOP(c);" % i
            return self.bad(ins)
        return self.bad(ins)

    def bad(self, ins):
        self.unhandled[ins.mnemonic] += 1
        return "x86_unhandled(c,0x%Xu,\"%s %s\");return;" % (ins.address, ins.mnemonic, ins.op_str)

    def x87_opcode(self, ins):
        raw = bytes(ins.bytes)
        k = 0
        while k < len(raw) - 1 and raw[k] in (0x26, 0x2E, 0x36, 0x3E, 0x64, 0x65, 0x66, 0x67, 0xF2, 0xF3, 0x9B):
            k += 1
        if 0xD8 <= raw[k] <= 0xDF and k + 1 < len(raw):
            return raw[k], raw[k + 1]
        return None

    def flag_effects(self, ins):
        """(uses, kills) for the CPU flags c z s o p. Unknown instructions use every flag."""
        m = ins.mnemonic
        ops = ins.operands
        x = self.x87_opcode(ins)
        if x:
            op, modrm = x
            if modrm >= 0xC0 and ((op == 0xDB and 0xE8 <= modrm <= 0xF7) or (op == 0xDF and 0xE8 <= modrm <= 0xF7)):
                return frozenset(), ALL_FLAGS
            if modrm >= 0xC0 and op in (0xDA, 0xDB) and modrm <= 0xDF:
                return frozenset("czp"), frozenset()
            return frozenset(), frozenset()
        if m in ("add", "sub", "cmp", "and", "or", "xor", "test", "neg"):
            return frozenset(), ALL_FLAGS
        if m in ("adc", "sbb"):
            return frozenset("c"), ALL_FLAGS
        if m in ("inc", "dec"):
            return frozenset(), frozenset("zsop")
        if m in ("shl", "sal", "shr", "sar", "rol", "ror", "rcl", "rcr", "shld", "shrd"):
            cnt = ops[-1] if len(ops) > 1 else None
            known = cnt is None or (cnt.type == X.X86_OP_IMM and (cnt.imm & 31) != 0)
            base_uses = frozenset("c") if m in ("rcl", "rcr") else frozenset()
            if m in ("rol", "ror", "rcl", "rcr"):
                return (base_uses if known else ALL_FLAGS), (frozenset("c") if known else frozenset())
            return (base_uses if known else ALL_FLAGS), (ALL_FLAGS if known else frozenset())
        if m in ("imul", "mul", "div", "idiv", "popfd"):
            return frozenset(), ALL_FLAGS
        if m == "sahf":
            return frozenset(), frozenset("czsp")
        if m in ("pushfd", "lahf"):
            return ALL_FLAGS, frozenset()
        if m in ("clc", "stc"):
            return frozenset(), frozenset("c")
        if m == "cmc":
            return frozenset("c"), frozenset("c")
        if m in ("bt", "bts", "btr", "btc"):
            return frozenset(), frozenset("c")
        if m in ("scasb", "cmpsb"):
            return frozenset(), ALL_FLAGS
        if m in ("repne scasb", "repne scasw", "repe cmpsb", "repe cmpsw", "repe cmpsd"):
            return ALL_FLAGS, frozenset()
        if m in JCC:
            return frozenset(JCC_USES[m]), frozenset()
        if m in SETCC:
            return frozenset(JCC_USES["j" + m[3:]]), frozenset()
        if m.startswith("cmov"):
            return frozenset(JCC_USES.get("j" + m[4:], "czsop")), frozenset()
        if m == "call":
            return frozenset(), ALL_FLAGS
        if m in ("ret", "retf", "int3", "hlt", "ud2", "jmp", "jecxz", "loop", "nop", "pushal", "popal", "mov", "movzx", "movsx", "lea", "push", "pop",
                 "xchg", "bswap", "cdq", "cwde", "cbw", "cwd", "leave", "not", "cpuid", "rdtsc", "wait", "fwait", "cld", "std", "pause") or m in STRING_OPS:
            return frozenset(), frozenset()
        return ALL_FLAGS, frozenset()

    def flag_liveness(self, entry, body, order):
        """Flags live after each instruction (backward dataflow over the function's CFG)."""
        succ = {}
        exits = ("ret", "retf", "int3", "hlt", "ud2")
        for idx, va in enumerate(order):
            ins = self.insn(va)
            m = ins.mnemonic
            nxt = va + ins.size
            s_ = []
            if m in exits:
                pass
            elif m == "jmp":
                op = ins.operands[0]
                if op.type == X.X86_OP_IMM:
                    t = op.imm & 0xFFFFFFFF
                    if t in body:
                        s_.append(t)
                elif va in self.jump_tables:
                    s_.extend(t for t in self.jump_tables[va] if t in body)
            else:
                if (m in JCC or m in ("jecxz", "loop")) and ins.operands and ins.operands[0].type == X.X86_OP_IMM:
                    t = ins.operands[0].imm & 0xFFFFFFFF
                    if t in body:
                        s_.append(t)
                if nxt in body:
                    s_.append(nxt)
            succ[va] = s_
        effects = {va: self.flag_effects(self.insn(va)) for va in order}
        live_in = {va: frozenset() for va in order}
        live_out = {va: frozenset() for va in order}
        changed = True
        while changed:
            changed = False
            for va in reversed(order):
                out = frozenset().union(*(live_in[t] for t in succ[va])) if succ[va] else frozenset()
                uses, kills = effects[va]
                inn = uses | (out - kills)
                if out != live_out[va] or inn != live_in[va]:
                    live_out[va] = out
                    live_in[va] = inn
                    changed = True
        return live_out, effects

    def registers_eh_frame(self, order):
        for va in order:
            ins = self.insn(va)
            if ins.mnemonic != "mov" or len(ins.operands) != 2:
                continue
            dst = ins.operands[0]
            if (dst.type == X.X86_OP_MEM and dst.mem.segment and ins.reg_name(dst.mem.segment) == "fs"
                    and dst.mem.base == 0 and dst.mem.index == 0 and dst.mem.disp == 0
                    and ins.operands[1].type == X.X86_OP_REG):
                return True
        return False

    def emit_function(self, entry, body):
        if entry in getattr(self, "stubs", {}):
            return "extern \"C\" void %s_%08X(CPU* c){c->r[0].e=0x%Xu;c->r[4].e+=4;}" % (self.prefix, entry, self.stubs[entry])
        order = sorted(body)
        if not order:
            return "extern \"C\" void %s_%08X(CPU* c){x86_trap(c,0x%Xu);}" % (self.prefix, entry, entry)
        targets = set()
        for va in order:
            ins = self.insn(va)
            m = ins.mnemonic
            if (m == "jmp" or m in JCC or m in ("jecxz", "loop")) and ins.operands and ins.operands[0].type == X.X86_OP_IMM:
                targets.add(ins.operands[0].imm & 0xFFFFFFFF)
            if va in self.jump_tables:
                targets.update(self.jump_tables[va])
        ends_set = ("ret", "jmp", "int3", "hlt", "ud2", "retf")
        for idx, va in enumerate(order):
            ins = self.insn(va)
            nxt = va + ins.size
            following = order[idx + 1] if idx + 1 < len(order) else None
            if ins.mnemonic not in ends_set and nxt in body and following != nxt:
                targets.add(nxt)
        lines = ["extern \"C\" void %s_%08X(CPU* __restrict c){uint8_t* const __restrict m=M;uint32_t cf=0,zf=0,sf=0,of=0,pf=0;" % (self.prefix, entry)]
        self.live_out, self.effects = self.flag_liveness(entry, body, order)
        eh = False
        if self.registers_eh_frame(order):
            # The function links an MSVC exception registration into fs:[0]; the runtime resumes
            # here (at the catch block's continuation address) after handling a C++ throw.
            # Zero-cost on the normal path: the runtime throws GuestUnwind at this frame's landing.
            lines.append("EHFrame eh(c);try{")
            eh = True
        if order[0] != entry:
            lines.append("goto L_%08X;" % entry)
        for idx, va in enumerate(order):
            ins = self.insn(va)
            if va in targets or va == entry:
                lines.append("L_%08X:" % va)
            try:
                lines.append(self.translate_with_flags(ins, entry, body, targets))
            except (KeyError, IndexError, AttributeError):
                lines.append(self.bad(ins))
            nxt = va + ins.size
            if ins.mnemonic in ends_set:
                continue
            following = order[idx + 1] if idx + 1 < len(order) else None
            if following == nxt:
                continue
            lines.append("goto L_%08X;" % nxt if nxt in body else self.tail(nxt))
        if eh:
            lines.append("}catch(GuestUnwind& u){if(u.target!=&eh.landing)throw;eh.resume();dispatch(c,u.cont);return;}")
        lines.append("}")
        return "\n".join(lines)


class CopyImage:
    """Code a DLL copies out of its own image at run time (Galaxy.dll builds its mixers from code
    templates this way): the parts laid out back to back as the copy has them, at a stand-in base.
    The copy may be entered at the start of any part."""

    def __init__(self, img, parts, base):
        self.base = base
        self.mem = bytearray()
        self.entries = []
        for va, length in parts:
            off = va - img.preferred_base
            self.entries.append(base + len(self.mem))
            self.mem += img.mem[off:off + length]
        self.size = len(self.mem)
        self.relocs, self.exports, self.imports, self.sections = {}, {}, {}, []

    def is_code(self, va):
        return self.base <= va < self.base + self.size

    def is_writable_data(self, va):
        return False

    def u32(self, va):
        return struct.unpack_from("<I", self.mem, va - self.base)[0]


class CopyRecompiler(Recompiler):
    """Recompiles a CopyImage. Every immediate and displacement is read at run time from the live
    copy (the DLL patches them after copying), whose address the runtime keeps in `base_var`."""

    def __init__(self, image, prefix, base_var):
        super().__init__(image, prefix)
        self.base_var = base_var

    def seed_entries(self):
        self.entries.update(self.img.entries)

    def patchable(self, ins):
        return True

    def code_ref(self, va):
        return "(%s+0x%Xu)" % (self.base_var, va - self.img.base)

    def fixed_mask(self):
        """1 for the bytes every copy has (opcodes, ModRM, SIB), 0 for operands and gaps; the runtime
        recognises a copy by these."""
        mask = bytearray(self.img.size)
        for body in self.functions.values():
            for va in body:
                ins = self.insn(va)
                off = va - self.img.base
                for k in range(ins.size):
                    mask[off + k] = 1
                for start, size in ((ins.disp_offset, ins.disp_size), (ins.imm_offset, ins.imm_size)):
                    if size:
                        for k in range(start, start + size):
                            mask[off + k] = 0
        return mask


def c_bytes(data):
    return ",".join(str(b) for b in data)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dll")
    ap.add_argument("outdir")
    ap.add_argument("--base", type=lambda s: int(s, 0))
    ap.add_argument("--prefix")
    ap.add_argument("--files", type=int, default=24)
    ap.add_argument("--copied-code", action="append", default=[], metavar="VA:LEN[+VA:LEN...]",
                    help="code the DLL copies out of itself and runs (parts in copy order; entered at any part's start)")
    ap.add_argument("--stub", action="append", default=[], metavar="VA=EAX",
                    help="replace the cdecl function at VA (after rebasing) with one returning EAX, e.g. a CPU probe "
                         "that relies on catching an illegal-instruction exception")
    args = ap.parse_args()

    name = os.path.splitext(os.path.basename(args.dll))[0]
    prefix = args.prefix or name
    img = Image(args.dll, args.base)
    rc = Recompiler(img, prefix)
    rc.stubs = {int(va, 0): int(v, 0) for va, v in (spec.split("=") for spec in args.stub)}
    rc.run()
    print(f"{name}: {len(rc.functions)} functions, {sum(len(b) for b in rc.functions.values())} instructions, {len(rc.jump_tables)} jump tables")

    # Copied code gets stand-in addresses no real code uses (0xE0000000-0xEDFFFFFF), per module.
    copy_base = 0xE0000000 + (sum(prefix.encode()) % 0xD0) * 0x100000
    copies = []
    for g, spec in enumerate(args.copied_code):
        parts = [tuple(int(x, 0) for x in part.split(":")) for part in spec.split("+")]
        cimg = CopyImage(img, parts, copy_base + g * 0x10000)
        crc = CopyRecompiler(cimg, prefix, "%s_copybase%d" % (prefix, g))
        crc.run()
        copies.append((cimg, crc))
        rc.unhandled.update(crc.unhandled)
        print(f"{name}: copied code {g}: {cimg.size} bytes, {len(crc.functions)} functions")

    os.makedirs(args.outdir, exist_ok=True)
    owner = {e: rc for e in rc.functions}
    for cimg, crc in copies:
        owner.update({e: crc for e in crc.functions})
    entries = sorted(owner)
    chunks = [entries[i::args.files] for i in range(args.files)]
    with open(os.path.join(args.outdir, f"{name}_decl.h"), "w") as h:
        h.write('#pragma once\n#include "x86rt.h"\n#include "x86gen.h"\n')
        for g in range(len(copies)):
            h.write("extern \"C\" uint32_t %s_copybase%d;\n" % (prefix, g))
        for e in entries:
            h.write("extern \"C\" void %s_%08X(CPU* c);\n" % (prefix, e))
    for n, chunk in enumerate(chunks):
        with open(os.path.join(args.outdir, f"{name}_{n:02d}.cpp"), "w") as f:
            f.write('#include "%s_decl.h"\n' % name)
            for e in chunk:
                f.write(owner[e].emit_function(e, owner[e].functions[e]) + "\n")
    with open(os.path.join(args.outdir, f"{name}_table.cpp"), "w") as f:
        f.write('#include "%s_decl.h"\n' % name)
        f.write("extern \"C\" const GuestFunction %s_functions[] = {\n" % prefix)
        for e in entries:
            f.write("{0x%Xu,%s_%08X},\n" % (e, prefix, e))
        f.write("};\nextern \"C\" const unsigned %s_function_count = %d;\n" % (prefix, len(entries)))
        for g, (cimg, crc) in enumerate(copies):
            f.write("extern \"C\" uint32_t %s_copybase%d = 0;\n" % (prefix, g))
            f.write("static const uint8_t %s_copy%d_bytes[] = {%s};\n" % (prefix, g, c_bytes(cimg.mem)))
            f.write("static const uint8_t %s_copy%d_mask[] = {%s};\n" % (prefix, g, c_bytes(crc.fixed_mask())))
        f.write("extern \"C\" const CopiedCode %s_copies[] = {\n" % prefix)
        records = 0
        for g, (cimg, crc) in enumerate(copies):
            for entry in cimg.entries:
                f.write("{0x%Xu,%du,0x%Xu,%s_copy%d_bytes,%s_copy%d_mask,&%s_copybase%d},\n"
                        % (cimg.base, cimg.size, entry - cimg.base, prefix, g, prefix, g, prefix, g))
                records += 1
        if not copies:
            f.write("{0,0,0,nullptr,nullptr,nullptr},\n")
        f.write("};\nextern \"C\" const unsigned %s_copy_count = %d;\n" % (prefix, records))
    # image description for the loader: base, size, section data comes from the DLL at runtime
    with open(os.path.join(args.outdir, f"{name}_image.txt"), "w") as f:
        f.write(f"base 0x{img.base:08X}\nsize 0x{img.size:X}\nentry 0x{img.base + img.entry_rva:08X}\n")
    if rc.unhandled:
        print("unhandled:", ", ".join(f"{k}:{v}" for k, v in rc.unhandled.most_common()))


if __name__ == "__main__":
    main()
