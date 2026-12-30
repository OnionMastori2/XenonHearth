#!/usr/bin/env python3
"""XenonHearth: static SH-2 -> C recompiler for the Xbox 360's PowerPC.

Uses FireHearth's own code discovery (recomp/tools/sh2recomp.py: seeds, block splitting) but
writes different C. FireHearth emits one always-inlined interpreter body per instruction, which
is exact but enormous. Here each block keeps the SH-2 registers it uses in C locals, reads and
writes high work RAM directly (big-endian on both machines), and only leaves the fast path for
hardware registers. Cycle counts and stopping points are the interpreter's, so FireHearth's
block-by-block verifier can check the result.

The output is derived from YOUR disc: it goes to gen/ and must never be committed or shared.
"""
import argparse, os, struct, sys, zlib

INVALID, BRANCH, END_AFTER = 1, 2, 3


def s8(v): return v - 256 if v & 0x80 else v


def spin_du(op):
    """(registers read, registers written) for the few instructions polling loops are made of,
    or None for anything else. 16 stands for T, 17 for GBR."""
    n, m, lo, top = (op >> 8) & 15, (op >> 4) & 15, op & 15, op >> 12
    if op == 0x0009: return (), ()
    if top in (0x9, 0xD, 0xE): return (), (n,)
    if top == 0x5 or (top == 0x6 and lo in (0, 1, 2, 3, 7, 8, 9, 0xB, 0xC, 0xD, 0xE, 0xF)): return (m,), (n,)
    if top == 0x8 and n in (4, 5): return (m,), (0,)
    if top == 0x8 and n == 8: return (0,), (16,)
    if top == 0xC and n in (4, 5, 6): return (17,), (0,)
    if top == 0xC and n == 8: return (0,), (16,)
    if top == 0xC and n in (9, 0xB): return (0,), (0,)
    if (top == 0x2 and lo == 8) or (top == 0x3 and lo in (0, 2, 3, 6, 7)): return (n, m), (16,)
    if top == 0x2 and lo in (9, 0xB): return (n, m), (n,)
    return None


def is_spin(start, ops):
    """True for a polling loop: the block branches back to itself, writes no memory, and nothing
    it reads on entry is something it changes. Every pass then does exactly the same until an
    interrupt, the other CPU or the hardware changes what it polls, so native.c may skip ahead."""
    reads, writes = set(), set()
    for a, op in ops[:-1]:
        du = spin_du(op)
        if du is None: return False
        reads |= set(du[0]) - writes
        writes |= set(du[1])
    a, op = ops[-1]
    if op >> 8 not in (0x89, 0x8B): return False            # bt / bf without a delay slot
    if 16 not in writes: return False
    return a + 4 + s8(op & 255) * 2 == start and not (reads & writes)


class Block:
    """Emits one basic block."""

    def __init__(self, start, ops, index_of):
        self.start, self.ops, self.index_of = start, ops, index_of
        self.regs, self.wregs = set(), set()
        self.sys, self.wsys = set(), set()     # T Q M pr mach macl gbr
        self.out, self.k = [], 0               # k: cycles not yet added to c->cycles
        self.cyc = 0
        self.exits = False

    # register use -----------------------------------------------------
    def r(self, n): self.regs.add(n); return 'r%d' % n
    def w(self, n): self.regs.add(n); self.wregs.add(n); return 'r%d' % n
    def g(self, n): self.sys.add(n); return n
    def gs(self, n): self.sys.add(n); self.wsys.add(n); return n

    def e(self, s): self.out.append('    ' + s + '\n')
    def cost(self, n): self.k += n; self.cyc += n

    def ld(self, sz, dst, addr): self.io = True; self.e('LD%d(%s, %s, %d);' % (sz, dst, addr, self.k))
    def st(self, sz, addr, val): self.io = True; self.e('ST%d(%s, %s, %d);' % (sz, addr, val, self.k))

    def fallback(self, op, pc, delay):
        """Rare instruction: hand it to the interpreter's own code."""
        self.usesall = True
        self.e('FLUSH(); c->cycles += %d; exec(c, 0x%04x, 0x%08xu, %d); RELOAD();' % (self.k - 1, op, pc, delay))
        self.k = 0
        self.cyc += 20

    def insn(self, op, pc, delay=0):
        """One non-branch instruction."""
        n, m, d8, d4, lo, top = (op >> 8) & 15, (op >> 4) & 15, op & 255, op & 15, op & 15, op >> 12
        R, W, g, gs, e = self.r, self.w, self.g, self.gs, self.e
        self.io = False
        self.cost(1)
        T = lambda x: e('%s = (%s);' % (gs('T'), x))
        if top == 0x0:
            if lo == 2 and m in (1, 2):
                if m == 1: e('%s = %s;' % (W(n), g('gbr')))
                else: e('%s = c->vbr;' % W(n))
            elif lo in (4, 5, 6): self.st({4: 8, 5: 16, 6: 32}[lo], '%s + %s' % (R(0), R(n)), R(m))
            elif lo == 7: e('%s = %s * %s;' % (gs('macl'), R(n), R(m))); self.cost(1)
            elif op == 0x0008: T('0')
            elif op == 0x0018: T('1')
            elif op == 0x0028: e('%s = %s = 0;' % (gs('mach'), gs('macl')))
            elif op == 0x0009: pass
            elif op == 0x0019: e('%s = %s = %s = 0;' % (gs('T'), gs('Q'), gs('M')))
            elif lo == 9 and m == 2: e('%s = %s;' % (W(n), g('T')))
            elif lo == 0xA: e('%s = %s;' % (W(n), g(('mach', 'macl', 'pr')[m])))
            elif lo == 0xC: self.ld(8, 't', '%s + %s' % (R(0), R(m))); e('%s = (uint32_t)(int8_t)t;' % W(n))
            elif lo == 0xD: self.ld(16, 't', '%s + %s' % (R(0), R(m))); e('%s = (uint32_t)(int16_t)t;' % W(n))
            elif lo == 0xE: self.ld(32, 't', '%s + %s' % (R(0), R(m))); e('%s = t;' % W(n))
            else: self.fallback(op, pc, delay)
        elif top == 0x1: self.st(32, '%s + %d' % (R(n), d4 * 4), R(m))
        elif top == 0x2:
            if lo <= 2: self.st((8, 16, 32)[lo], R(n), R(m))
            elif lo in (4, 5, 6):
                sz = 1 << (lo - 4)
                self.st(sz * 8, '%s - %d' % (R(n), sz), R(m)); e('%s -= %d;' % (W(n), sz))
            elif lo == 7: e('%s = %s >> 31; %s = %s >> 31; %s = Q != M;' % (gs('Q'), R(n), gs('M'), R(m), gs('T')))
            elif lo == 8: T('(%s & %s) == 0' % (R(n), R(m)))
            elif lo in (9, 0xA, 0xB): e('%s %s= %s;' % (W(n), {9: '&', 10: '^', 11: '|'}[lo], R(m)))
            elif lo == 0xC:
                e('t = %s ^ %s;' % (R(n), R(m)))
                T('!(t & 0xFF000000u) || !(t & 0xFF0000u) || !(t & 0xFF00u) || !(t & 0xFFu)')
            elif lo == 0xD: e('%s = (%s >> 16) | (%s << 16);' % (W(n), R(n), R(m)))
            elif lo == 0xE: e('%s = (uint32_t)(uint16_t)%s * (uint16_t)%s;' % (gs('macl'), R(n), R(m)))
            elif lo == 0xF: e('%s = (uint32_t)((int32_t)(int16_t)%s * (int16_t)%s);' % (gs('macl'), R(n), R(m)))
            else: self.fallback(op, pc, delay)
        elif top == 0x3:
            a, b = R(n), R(m)
            if lo == 0: T('%s == %s' % (a, b))
            elif lo == 2: T('%s >= %s' % (a, b))
            elif lo == 3: T('(int32_t)%s >= (int32_t)%s' % (a, b))
            elif lo == 4:
                gs('T'); gs('Q'); g('M'); W(n)
                e('DIV1(%s, %s);' % (a, b))
            elif lo == 5: e('{ const uint64_t p = (uint64_t)%s * %s; %s = (uint32_t)(p >> 32); %s = (uint32_t)p; }' % (a, b, gs('mach'), gs('macl'))); self.cost(1)
            elif lo == 6: T('%s > %s' % (a, b))
            elif lo == 7: T('(int32_t)%s > (int32_t)%s' % (a, b))
            elif lo == 8: e('%s -= %s;' % (W(n), b))
            elif lo == 0xA: e('{ const uint32_t t1 = %s - %s, t0 = %s; %s = t1 - %s; T = t0 < t1 || t1 < %s; }' % (a, b, a, W(n), gs('T'), a))
            elif lo == 0xB: e('{ const uint32_t x = %s, y = %s, z = x - y; %s = z; %s = ((x ^ y) & (x ^ z)) >> 31; }' % (a, b, W(n), gs('T')))
            elif lo == 0xC: e('%s += %s;' % (W(n), b))
            elif lo == 0xD: e('{ const int64_t p = (int64_t)(int32_t)%s * (int32_t)%s; %s = (uint32_t)((uint64_t)p >> 32); %s = (uint32_t)p; }' % (a, b, gs('mach'), gs('macl'))); self.cost(1)
            elif lo == 0xE: e('{ const uint32_t t1 = %s + %s, t0 = %s; %s = t1 + %s; T = t0 > t1 || t1 > %s; }' % (a, b, a, W(n), gs('T'), a))
            elif lo == 0xF: e('{ const uint32_t x = %s, y = %s, z = x + y; %s = z; %s = (~(x ^ y) & (x ^ z)) >> 31; }' % (a, b, W(n), gs('T')))
            else: self.fallback(op, pc, delay)
        elif top == 0x4:
            pushes = {0x02: 'mach', 0x12: 'macl', 0x13: 'gbr', 0x22: 'pr'}
            pops = {0x06: 'mach', 0x16: 'macl', 0x17: 'gbr', 0x26: 'pr'}
            if d8 in (0x00, 0x20): e('%s = %s >> 31; %s <<= 1;' % (gs('T'), R(n), W(n)))
            elif d8 == 0x01: e('%s = %s & 1; %s >>= 1;' % (gs('T'), R(n), W(n)))
            elif d8 == 0x21: e('%s = %s & 1; %s = (uint32_t)((int32_t)%s >> 1);' % (gs('T'), R(n), W(n), R(n)))
            elif d8 == 0x04: e('%s = %s >> 31; %s = (%s << 1) | T;' % (gs('T'), R(n), W(n), R(n)))
            elif d8 == 0x05: e('%s = %s & 1; %s = (%s >> 1) | (T << 31);' % (gs('T'), R(n), W(n), R(n)))
            elif d8 == 0x24: e('{ const uint32_t b = %s; T = %s >> 31; %s = (%s << 1) | b; }' % (gs('T'), R(n), W(n), R(n)))
            elif d8 == 0x25: e('{ const uint32_t b = %s << 31; T = %s & 1; %s = (%s >> 1) | b; }' % (gs('T'), R(n), W(n), R(n)))
            elif d8 in pushes:
                e('%s -= 4;' % W(n)); self.st(32, R(n), g(pushes[d8]))
                if d8 == 0x13: self.cost(1)
            elif d8 in pops:
                self.ld(32, 't', R(n)); e('%s = t; %s += 4;' % (gs(pops[d8]), W(n)))
                if d8 == 0x17: self.cost(2)
            elif d8 in (0x08, 0x18, 0x28): e('%s <<= %d;' % (W(n), {0x08: 2, 0x18: 8, 0x28: 16}[d8]))
            elif d8 in (0x09, 0x19, 0x29): e('%s >>= %d;' % (W(n), {0x09: 2, 0x19: 8, 0x29: 16}[d8]))
            elif d8 in (0x0A, 0x1A, 0x1E, 0x2A): e('%s = %s;' % (gs({0x0A: 'mach', 0x1A: 'macl', 0x1E: 'gbr', 0x2A: 'pr'}[d8]), R(n)))
            elif d8 == 0x10: e('%s -= 1; %s = %s == 0;' % (W(n), gs('T'), R(n)))
            elif d8 == 0x11: T('(int32_t)%s >= 0' % R(n))
            elif d8 == 0x15: T('(int32_t)%s > 0' % R(n))
            else: self.fallback(op, pc, delay)
        elif top == 0x5: self.ld(32, 't', '%s + %d' % (R(m), d4 * 4)); e('%s = t;' % W(n))
        elif top == 0x6:
            if lo <= 2:
                self.ld((8, 16, 32)[lo], 't', R(m)); e('%s = %st;' % (W(n), ('(uint32_t)(int8_t)', '(uint32_t)(int16_t)', '')[lo]))
            elif lo == 3: e('%s = %s;' % (W(n), R(m)))
            elif lo in (4, 5, 6):
                self.ld((8, 16, 32)[lo - 4], 't', R(m))
                if n != m: e('%s += %d;' % (W(m), 1 << (lo - 4)))
                e('%s = %st;' % (W(n), ('(uint32_t)(int8_t)', '(uint32_t)(int16_t)', '')[lo - 4]))
            elif lo == 7: e('%s = ~%s;' % (W(n), R(m)))
            elif lo == 8: e('%s = (%s & 0xFFFF0000u) | ((%s & 0xFF) << 8) | ((%s >> 8) & 0xFF);' % (W(n), R(m), R(m), R(m)))
            elif lo == 9: e('%s = (%s >> 16) | (%s << 16);' % (W(n), R(m), R(m)))
            elif lo == 0xA: e('{ const uint32_t x = 0 - %s; %s = x - %s; T = 0 < x || x < %s; }' % (R(m), W(n), gs('T'), R(n)))
            elif lo == 0xB: e('%s = 0 - %s;' % (W(n), R(m)))
            else: e('%s = (uint32_t)(%s)%s;' % (W(n), {12: 'uint8_t', 13: 'uint16_t', 14: 'int8_t', 15: 'int16_t'}[lo], R(m)))
        elif top == 0x7: e('%s += %du;' % (W(n), s8(d8) & 0xFFFFFFFF))
        elif top == 0x8:
            if n == 0: self.st(8, '%s + %d' % (R(m), d4), R(0))
            elif n == 1: self.st(16, '%s + %d' % (R(m), d4 * 2), R(0))
            elif n == 4: self.ld(8, 't', '%s + %d' % (R(m), d4)); e('%s = (uint32_t)(int8_t)t;' % W(0))
            elif n == 5: self.ld(16, 't', '%s + %d' % (R(m), d4 * 2)); e('%s = (uint32_t)(int16_t)t;' % W(0))
            elif n == 8: T('%s == %du' % (R(0), s8(d8) & 0xFFFFFFFF))
            else: self.fallback(op, pc, delay)
        elif top == 0x9: e('%s = (uint32_t)(int16_t)PC16(0x%08xu);' % (W(n), pc + 4 + d8 * 2))
        elif top == 0xC:
            sz = (8, 16, 32, 0)[n & 3]
            if n in (0, 1, 2): self.st(sz, '%s + %d' % (g('gbr'), d8 * (sz // 8)), R(0))
            elif n in (4, 5, 6):
                self.ld(sz, 't', '%s + %d' % (g('gbr'), d8 * (sz // 8)))
                e('%s = %st;' % (W(0), ('(uint32_t)(int8_t)', '(uint32_t)(int16_t)', '')[n - 4]))
            elif n == 7: e('%s = 0x%08xu;' % (W(0), ((pc + 4) & ~3) + d8 * 4))
            elif n == 8: T('(%s & 0x%x) == 0' % (R(0), d8))
            elif n in (9, 0xA, 0xB): e('%s %s= 0x%x;' % (W(0), {9: '&', 10: '^', 11: '|'}[n], d8))
            elif n == 0xC: self.ld(8, 't', '%s + %s' % (g('gbr'), R(0))); T('(t & 0x%x) == 0' % d8); self.cost(2)
            else: self.fallback(op, pc, delay)
        elif top == 0xD: e('%s = PC32(0x%08xu);' % (W(n), ((pc + 4) & ~3) + d8 * 4))
        elif top == 0xE: e('%s = %du;' % (W(n), s8(d8) & 0xFFFFFFFF))
        else: self.fallback(op, pc, delay)

    def link(self, a):
        """Descriptor of the block at a, when there is one in this image."""
        i = self.index_of.get(a)
        return 'LINK(%d)' % i if i is not None else '0'

    def branch(self, op, pc, slot):
        n, top, d8 = (op >> 8) & 15, op >> 12, op & 255
        e = self.e
        self.cost(1)
        dst = None                      # static target
        if top == 0x8:
            t = pc + 4 + s8(d8) * 2
            self.g('T')
            cond = 'T' if n in (9, 0xD) else '!T'
            if n in (9, 0xB):
                e('if (%s) END(0x%08xu, %d, %d, %s);' % (cond, t, len(self.ops), self.k + 2, self.link(t)))
                e('END(0x%08xu, %d, %d, %s);' % (pc + 2, len(self.ops), self.k, self.link(pc + 2)))
                self.cyc += 2
                return
            e('if (!(%s)) END(0x%08xu, %d, %d, %s);' % (cond, pc + 2, len(self.ops), self.k, self.link(pc + 2)))
            dst = t
        elif top in (0xA, 0xB):
            d = op & 0xFFF
            if d & 0x800: d -= 0x1000
            dst = pc + 4 + d * 2
            if top == 0xB: e('%s = 0x%08xu;' % (self.gs('pr'), pc + 4))
        elif op == 0x000B: e('dst = %s;' % self.g('pr'))
        elif top == 0x4:
            e('dst = %s;' % self.r(n))
            if d8 == 0x0B: e('%s = 0x%08xu;' % (self.gs('pr'), pc + 4))
        elif top == 0x0 and (op & 0xF) == 3:
            e('dst = 0x%08xu + %s;' % (pc + 4, self.r(n)))
            if op & 0xF0 == 0: e('%s = 0x%08xu;' % (self.gs('pr'), pc + 4))
        else:                           # rte, sleep, trapa: the interpreter's code does the whole thing
            self.usesall = True
            e('FLUSH(); c->cycles += %d; exec(c, 0x%04x, 0x%08xu, 0); sh2_native_ran = %d; return 0;' % (self.k - 1, op, pc, len(self.ops)))
            self.cyc += 20
            self.raw_end = True
            return
        self.insn(slot, pc + 2, 1)
        self.cost(1)
        if dst is not None: e('END(0x%08xu, %d, %d, %s);' % (dst, len(self.ops), self.k, self.link(dst)))
        else: e('END(dst, %d, %d, 0);' % (len(self.ops), self.k))

    def emit(self, name, classify, op_at):
        self.usesall = self.raw_end = False
        ended = False
        for i, (a, op) in enumerate(self.ops):
            last = i == len(self.ops) - 1
            kind, has_slot = classify(op)[:2]
            if kind == BRANCH_KIND[0]:
                self.branch(op, a, op_at(a + 2) if has_slot else 0)
                ended = True
                break
            sr_write = (op & 0xF0FF) in (0x400E, 0x4007)
            self.insn(op, a)
            if not last and (self.io or sr_write or self.k == 0):
                self.exits = True
                cond = 'io' if self.io else '1' if sr_write else 'sh2_irq_dirty'
                self.e('if (UNLIKELY(%s)) END(0x%08xu, %d, %d, 0);' % (cond, a + 2, i + 1, self.k))
        if not ended:
            a = self.ops[-1][0] + 2
            self.e('END(0x%08xu, %d, %d, %s);' % (a, len(self.ops), self.k, self.link(a)))
        if self.usesall:                # exec() may touch anything the block keeps in locals
            self.wregs |= self.regs
            self.wsys |= self.sys
        o = ['XH_BLOCK %s(sh2_t *c)\n{\n' % name]
        flags = [f for f in 'TQM' if f in self.sys]
        regs, sysr = sorted(self.regs), [x for x in ('pr', 'mach', 'macl', 'gbr') if x in self.sys]
        load = ['r%d = c->r[%d];' % (r, r) for r in regs] + ['%s = c->%s;' % (x, x) for x in sysr]
        if flags: load.append('t = c->sr;')
        load += [{'T': 'T = t & 1;', 'Q': 'Q = (t >> 8) & 1;', 'M': 'M = (t >> 9) & 1;'}[f] for f in flags]
        store = ['c->r[%d] = r%d;' % (r, r) for r in sorted(self.wregs)] + ['c->%s = %s;' % (x, x) for x in sysr if x in self.wsys]
        wf = [f for f in flags if f in self.wsys]
        if wf:
            mask = sum({'T': 1, 'Q': 0x100, 'M': 0x200}[f] for f in wf)
            store.append('c->sr = (c->sr & ~0x%xu) | %s;' % (mask, ' | '.join({'T': 'T', 'Q': 'Q << 8', 'M': 'M << 9'}[f] for f in wf)))
        names = ['r%d' % r for r in regs] + sysr + flags
        o.append('    uint32_t t = 0, dst = 0, io = 0, xp, xn; int32_t xc; const fh_native_block_t *nx;\n')
        if names: o.append('    uint32_t %s;\n' % ', '.join(names))
        o.append('    %s\n' % ' '.join(load))
        body = ''.join(self.out)
        if self.usesall:
            body = body.replace('FLUSH();', ' '.join(store)).replace('RELOAD();', ' '.join(load))
        o.append(body)
        if not self.raw_end or self.exits or 'END(' in body:
            o.append('out:\n    %s\n    c->pc = xp; sh2_native_ran = (int)xn; c->cycles += xc; (void)t; (void)dst; (void)io;\n    return nx;\n' % ' '.join(store))
        o.append('}\n\n')
        spin = is_spin(self.start, self.ops)
        return ''.join(o), self.cyc, spin


BRANCH_KIND, END_KIND = [None], [None]
S_classify = None


def straighten(blocks, limit=32):
    """FireHearth ends a block wherever another one starts. Run on through those to the next
    branch instead (the shared tail is emitted twice): fewer trips through the dispatcher."""
    by = {b[0]: b for b in blocks}
    out = []
    for start, ln, ops in blocks:
        ops = list(ops)
        while len(ops) < limit:
            a, op = ops[-1]
            if S_classify(op)[0] in (BRANCH_KIND[0], END_KIND[0]) or a + 2 not in by: break
            ops += by[a + 2][2][:limit - len(ops)]
        a, op = ops[-1]
        k = S_classify(op)
        out.append((start, a + (4 if k[0] == BRANCH_KIND[0] and k[1] else 2) - start, ops))
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--firehearth', required=True, help='the FireHearth checkout')
    ap.add_argument('--disc', required=True, help='your .cue')
    ap.add_argument('--out', required=True)
    ap.add_argument('--files', type=int, default=48)
    a = ap.parse_args()
    fh = a.firehearth
    sys.path.insert(0, os.path.join(fh, 'recomp', 'tools'))
    import sh2recomp as S
    global S_classify
    BRANCH_KIND[0], END_KIND[0], S_classify = S.BRANCH, S.END_AFTER, S.classify

    read = S.open_disc(a.disc)
    name, base, image = S.boot_program(read)
    crc = zlib.crc32(image) & 0xFFFFFFFF
    if crc not in (0x7fb0c226, 0x9b341884):
        sys.exit('This disc\'s boot program (crc32 %08x) is not the USA release FireHearth knows.' % crc)
    seeds, ovl_seeds = set(), {}
    for line in open(os.path.join(fh, 'config', 'symbols.txt')):
        t = line.split()
        if len(t) >= 2 and t[1] == 'f' and t[0].startswith('0x'): seeds.add(int(t[0], 16))
    for line in open(os.path.join(fh, 'recomp', 'data', 'native_seeds_usa.txt')):
        t = line.split('#')[0].split()
        if len(t) == 1: seeds.add(int(t[0], 16))
        elif len(t) == 2: ovl_seeds.setdefault(t[0].upper(), set()).add(int(t[1], 16))
    images = [('', name, base, image, straighten(S.analyse(image, base, seeds)))]
    files = {e[0].upper(): e for e in S.root_files(read)}
    for k in range(16):
        fn = 'OL%02d.BIN' % k
        img, ob = S.read_file(read, files[fn]), 0x060D0000
        sd = {ob + 4} | ovl_seeds.get(fn, set())
        o = 4
        while o + 6 <= len(img):
            w = struct.unpack('>3H', img[o:o + 6])
            if w[0] >> 12 != 0xD or w[1] != (0x402B | (w[0] & 0x0F00)) or w[2] != 9: break
            sd.add(ob + o); o += 6
        for o in range(4, len(img) - 3, 4):
            v = struct.unpack('>I', img[o:o + 4])[0]
            if ob + 4 <= v < ob + len(img) - 1 and not v & 1 and S.classify(struct.unpack('>H', img[v - ob:v - ob + 2])[0])[0] != S.INVALID:
                sd.add(v)
        images.append(('o%02d_' % k, fn, ob, img, straighten(S.analyse(img, ob, sd))))

    os.makedirs(a.out, exist_ok=True)
    total = sum(len(i[4]) for i in images)
    per = (total + a.files - 1) // a.files
    out, count, fi, tab = [], 0, 0, []

    def flush():
        nonlocal out, fi
        S.write_if_changed(os.path.join(a.out, 'native_%02d.c' % fi),
                           '/* Generated by tools/xhrecomp.py from your disc. Do not edit, do not share. */\n#include "xh_block.h"\n\n' + ''.join(out))
        out, fi = [], fi + 1

    protos, arrays, ovl, ninsn = [], [], [], 0
    for tag, fname, ib, img, blocks in images:
        idx = {b[0]: i for i, b in enumerate(blocks)}
        arr = 'fh_native_%sblocks' % tag
        op_at = lambda x: struct.unpack('>H', img[x - ib:x - ib + 2])[0]
        rows = []
        out.append('#undef LINK\n#define LINK(i) (&%s[i])\nextern fh_native_block_t %s[];\n' % (arr, arr))
        for start, ln, ops in blocks:
            fn = 'fhn_%s%08x' % (tag, start)
            text, cyc, spin = Block(start, ops, idx).emit(fn, S.classify, op_at)
            out.append(text); count += 1; ninsn += len(ops)
            protos.append('XH_BLOCK %s(sh2_t *c);\n' % fn)
            rows.append('    {0x%08xu, %d, %d, %d, %d, 0, %s},\n' % (start, ln, len(ops), cyc, spin, fn))
            if count % per == 0:
                flush()
                out.append('#undef LINK\n#define LINK(i) (&%s[i])\nextern fh_native_block_t %s[];\n' % (arr, arr))
        arrays.append('\nfh_native_block_t %s[] = {\n%s};\n' % (arr, ''.join(rows)))
        c32 = zlib.crc32(img) & 0xFFFFFFFF
        if not tag:
            arrays.append('const int fh_native_block_count = %d;\nconst uint32_t fh_native_image_addr = 0x%08xu, fh_native_image_size = %du, fh_native_image_crc = 0x%08xu;\n'
                          % (len(blocks), ib, len(img), c32))
        else:
            ovl.append('    {"%s", 0x%08xu, %du, 0x%08xu, %s, %d},\n' % (fname, ib, len(img), c32, arr, len(blocks)))
    flush()
    S.write_if_changed(os.path.join(a.out, 'native_table.c'),
                       '/* Generated by tools/xhrecomp.py from your disc. Do not edit, do not share. */\n#include "xh_block.h"\n\n'
                       + ''.join(protos) + ''.join(arrays)
                       + '\nconst fh_native_overlay_t fh_native_overlays[] = {\n%s};\nconst int fh_native_overlay_count = %d;\n' % (''.join(ovl), len(ovl)))
    for f in range(fi, 100):
        p = os.path.join(a.out, 'native_%02d.c' % f)
        if os.path.exists(p): open(p, 'w').write('/* unused */\n')
    print('xhrecomp: %d blocks, %d instructions, %d files' % (total, ninsn, fi))


if __name__ == '__main__':
    main()
