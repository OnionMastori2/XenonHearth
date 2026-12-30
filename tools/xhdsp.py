#!/usr/bin/env python3
"""XenonHearth: the SCSP effect program, recompiled to C.

The sound chip's effect DSP runs a program of up to 128 steps for every sample, 44100 times a
second. The game uses one program throughout, in SOUND/SE_TOWN.SND on your disc. This writes it out
as straight C (gen/dsp_fx.c), with the meaning of each step taken from FireHearth's interpreter
(dsp_run() in src/core/scsp.c, which still runs any other program).

    python tools/xhdsp.py media/disc/track01.iso gen
"""
import os, struct, sys

NAME = b'SE_TOWN.SND;1'


def find_program(iso):
    """The 1024 bytes of the program: SE_TOWN.SND holds one .EXB effect bank."""
    with open(iso, 'rb') as f:
        def read(lba, n): f.seek(lba * 2048); return f.read(n)

        def entries(lba, size):
            d, p = read(lba, size), 0
            while p < size:
                if not d[p]: p = (p // 2048 + 1) * 2048; continue
                yield d[p + 33:p + 33 + d[p + 32]], struct.unpack('>I', d[p + 6:p + 10])[0], struct.unpack('>I', d[p + 14:p + 18])[0]
                p += d[p]

        root = read(16, 2048)[156:190]
        for name, lba, size in entries(struct.unpack('>I', root[6:10])[0], struct.unpack('>I', root[14:18])[0]):
            if name != NAME: continue
            b = read(lba, size)
            i = b.find(b'.EXB')
            while i >= 0:
                # after the name: zero fill, then COEF (64 words), MADRS (32 words), the program
                for at in range(i, min(i + 0x400, len(b) - 0x400 + 1)):
                    w = b[at:at + 0x400]
                    if w[:8] == bytes.fromhex('0000a80000020a00'): return w
                i = b.find(b'.EXB', i + 1)
    return None


def emit(prog):
    w = struct.unpack('>512H', prog)
    o, mems, written = [], set(), {}
    e = lambda s: o.append('    ' + s + '\n')
    steps = [s for s in range(128) if any(w[s * 4:s * 4 + 4])]
    for s in steps:
        a, b, c, d = w[s * 4:s * 4 + 4]
        tra, twt, twa = (a >> 8) & 0x7F, (a >> 7) & 1, a & 0x7F
        xsel, ysel, ira, iwt, iwa = b >> 15, (b >> 13) & 3, (b >> 6) & 0x3F, (b >> 5) & 1, b & 0x1F
        table, mwt, mrd, ewt, ewa, adrl, frcl, shft = c >> 15, (c >> 14) & 1, (c >> 13) & 1, (c >> 12) & 1, (c >> 8) & 15, (c >> 7) & 1, (c >> 6) & 1, (c >> 4) & 3
        yrl, negb, zero, bsel = (c >> 3) & 1, (c >> 2) & 1, (c >> 1) & 1, c & 1
        nofl, coef, masa, adreb, nxadr = d >> 15, (d >> 9) & 0x3F, (d >> 2) & 0x1F, (d >> 1) & 1, d & 1
        e('/* %d */' % s)
        sh = 'sh%d' % s
        e('const int32_t %s = %s;' % (sh, ('sat24(acc)', 'sat24(acc * 2)', 'sx(acc * 2, 24)', 'sx(acc, 24)')[shft]))
        if ira <= 0x1F: mems.add(ira); inp = 'm%d' % ira
        elif ira <= 0x2F: inp = 'sx(mix[%d], 20) * 16' % (ira - 0x20)
        elif ira <= 0x31: inp = 'sx(p->dsp.exts[%d], 16) * 256' % (ira - 0x30)
        else: inp = '0'
        if xsel or yrl or (adrl and shft != 3): e('const int32_t in%d = %s;' % (s, inp))
        inp = 'in%d' % s
        if iwt: mems.add(iwa); e('m%d = memval;' % iwa)
        tv = written.get(tra, 'p->dsp.temp[(%d + dec) & 0x7F]' % tra)
        x = inp if xsel else tv
        bb = '0' if zero else 'acc' if bsel else tv
        if negb: bb = '-(%s)' % bb
        y = ('sx(frc, 13)', '(int16_t)coef[%d] >> 3' % coef, 'sx(yreg >> 11, 13)', '(yreg >> 4) & 0xFFF')[ysel]
        e('const int32_t next%d = sx((int32_t)(((int64_t)(%s) * (%s)) >> 12) + (%s), 26);' % (s, x, y, bb))
        if yrl: e('yreg = %s;' % inp)
        if twt:
            e('p->dsp.temp[(%d + dec) & 0x7F] = %s;' % (twa, sh))
            written[twa] = sh
        if frcl: e('frc = %s;' % ('%s & 0xFFF' % sh if shft == 3 else '(%s >> 11) & 0x1FFF' % sh))
        if mrd or mwt:
            ad = 'madrs[%d]%s%s%s' % (masa, '' if table else ' + dec', ' + (uint32_t)(adrs & 0xFFF)' if adreb else '', ' + 1u' if nxadr else '')
            e('{')
            e('    uint8_t *m = &ram[((((%s) & %s) + rbp) * 2) & 0x7FFFE];' % (ad, '0xFFFFu' if table else '(rbl - 1)'))
            if mrd: e('    memval = %s;' % ('sx(xh_ld16(m), 16) * 256' if nofl else 'dsp_unpack(xh_ld16(m))'))
            if mwt: e('    xh_st16(m, %s);' % ('(uint16_t)(%s >> 8)' % sh if nofl else 'dsp_pack(%s)' % sh))
            e('}')
        if adrl: e('adrs = %s;' % ('(%s >> 12) & 0xFFF' % sh if shft == 3 else '%s >> 16' % inp))
        if ewt: e('ef%d = (int16_t)(ef%d + (%s >> 8));' % (ewa, ewa, sh))
        e('acc = next%d;' % s)
    efs = sorted({(w[s * 4 + 2] >> 8) & 15 for s in steps if w[s * 4 + 2] & 0x1000})
    words = ''.join('    ' + ', '.join('0x%04x' % v for v in w[i:i + 12]) + ',\n' for i in range(0, 512, 12))
    head = ''.join('    int32_t m%d = sx(p->dsp.mems[%d], 24);\n' % (m, m) for m in sorted(mems))
    head += ''.join('    int16_t ef%d = 0;\n' % k for k in efs)
    tail = ''.join('    p->dsp.mems[%d] = m%d;\n' % (m, m) for m in sorted(mems))
    tail += ''.join('    p->dsp.efreg[%d] = %s;\n' % (k, 'ef%d' % k if k in efs else '0') for k in range(16))
    return ('/* Generated by tools/xhdsp.py from your disc. Do not edit, do not share. */\n#include "xh_dsp.h"\n\n'
            'static const uint16_t words[512] = {\n' + words + '};\nconst uint16_t *const xh_dsp_fx_words = words;\n\n'
            'void xh_dsp_fx(scsp_t *p, const int32_t *mix)\n{\n'
            '    const uint32_t rb = p->regs[0x402 >> 1], dec = p->dsp.dec, rbp = (rb & 0x7F) << 12, rbl = 0x2000u << ((rb >> 7) & 3);\n'
            '    const uint16_t *coef = &p->regs[0x700 >> 1], *madrs = &p->regs[0x780 >> 1];\n    uint8_t *ram = p->ram;\n'
            '    int32_t acc = 0, memval = 0, frc = 0, yreg = 0, adrs = 0;\n' + head + '\n' + ''.join(o) + '\n' + tail +
            '    p->dsp.dec = dec - 1;\n    (void)acc; (void)memval; (void)frc; (void)yreg; (void)adrs;\n}\n')


def main():
    iso, out = sys.argv[1:3]
    prog = find_program(iso)
    if prog: text = emit(prog)
    else:
        print('xhdsp: effect program not found, sound will use the slower interpreter')
        text = '#include "xh_dsp.h"\nconst uint16_t *const xh_dsp_fx_words = NULL;\nvoid xh_dsp_fx(scsp_t *p, const int32_t *mix) { (void)p; (void)mix; }\n'
    with open(os.path.join(out, 'dsp_fx.c'), 'w', newline='\n') as f: f.write(text)
    print('xhdsp: gen/dsp_fx.c')


if __name__ == '__main__': main()
