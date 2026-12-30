/* FireHearth recomp: SCSP control side and the sound 68000.
 *
 * The 68000 (Musashi) runs the game's own driver (SDDRVS.BIN) from sound RAM. The SCSP:
 * register file, timers A/B/C, the 68K and main-CPU interrupt controllers, 32 PCM/FM slots
 * with envelopes, direct-out mixing, the effect DSP and the CD-DA input. */
#include "saturn.h"
#include "m68k.h"
#include "xh_mem.h"
#include "xh_worker.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>

static saturn_t *g_sat;         /* Musashi uses global callbacks; there is one machine */

#define SR(off) (s->scsp.regs[((off) & 0xFFF) >> 1])

enum { R_TIMA = 0x418, R_TIMB = 0x41A, R_TIMC = 0x41C, R_SCIEB = 0x41E, R_SCIPD = 0x420, R_SCIRE = 0x422,
       R_SCILV0 = 0x424, R_SCILV1 = 0x426, R_SCILV2 = 0x428, R_MCIEB = 0x42A, R_MCIPD = 0x42C, R_MCIRE = 0x42E };

static void key_on_off(saturn_t *s);
static void flush_samples(saturn_t *s);
static int s_pend;              /* samples due but not rendered yet: see "samples" below */
static int s_guard_ok;

/* Set while the sound worker runs: an interrupt for the SH-2 is then noted, not raised. */
static int s_in_worker, s_irq_now;
static uint32_t s_irq[16], s_irq_wr, s_irq_rd;          /* queue entries that raised an interrupt */
static int dsp_changed = 1;     /* the effect program was written to: decode it again */

static void update_68k_irq(saturn_t *s)
{
    scsp_t *p = &s->scsp;
    uint16_t pend = p->scipd & p->scieb;
    int level = 0;
    if (pend) for (int b = 10; b >= 0; b--) {
        if (!(pend >> b & 1)) continue;
        int bb = b > 7 ? 7 : b;                         /* bits 8-10 share the bit-7 level */
        int l = ((p->scilv[0] >> bb) & 1) | ((p->scilv[1] >> bb) & 1) << 1 | ((p->scilv[2] >> bb) & 1) << 2;
        if (l > level) level = l;
    }
    if (p->m68k_on) m68k_set_irq((unsigned)level);
}

static void update_main_irq(saturn_t *s)
{
    scsp_t *p = &s->scsp;
    if (!(p->mcipd & p->mcieb)) return;
    if (s_in_worker) s_irq_now = 1; else scu_raise(s, SCU_SOUND);
}

static void raise_sound(saturn_t *s, int bit)
{
    s->scsp.scipd |= (uint16_t)(1u << bit);
    s->scsp.mcipd |= (uint16_t)(1u << bit);
    update_68k_irq(s);
    if (s->scsp.mcieb >> bit & 1) update_main_irq(s);
}

void scsp_reset(saturn_t *s)
{
    scsp_t *p = &s->scsp;
    scsp_sync(s);
    s_irq_rd = s_irq_wr;
    memset(p, 0, sizeof *p);
    scsp_state_loaded(s);
    g_sat = s;
    m68k_init();
    m68k_set_cpu_type(M68K_CPU_TYPE_68000);
}

void scsp_set_68k(saturn_t *s, int on)
{
    scsp_t *p = &s->scsp;
    scsp_sync(s);
    if (on && !p->m68k_on) {
        p->m68k_on = 1;
        m68k_pulse_reset();
    } else if (!on) {
        p->m68k_on = 0;
    }
}

uint16_t scsp_reg_read(saturn_t *s, uint32_t off)
{
    scsp_t *p = &s->scsp;
    off &= 0xFFE;
    switch (off) {
    case R_SCIEB: return p->scieb;
    case R_SCIPD: return p->scipd;
    case R_SCILV0: return p->scilv[0];
    case R_SCILV1: return p->scilv[1];
    case R_SCILV2: return p->scilv[2];
    case R_MCIEB: return p->mcieb;
    case R_MCIPD: return p->mcipd;
    case R_TIMA: return (uint16_t)((SR(R_TIMA) & 0x700) | (p->timer_count[0] & 0xFF));
    case R_TIMB: return (uint16_t)((SR(R_TIMB) & 0x700) | (p->timer_count[1] & 0xFF));
    case R_TIMC: return (uint16_t)((SR(R_TIMC) & 0x700) | (p->timer_count[2] & 0xFF));
    case 0x408: {                                       /* slot monitor: MSLC, CA, SGC/EG */
        if (s_pend) flush_samples(s);
        int n = SR(0x408) >> 11;
        uint16_t v = SR(0x408) & 0xF800;
        if (p->slot[n].playing)
            v |= (uint16_t)(((p->slot[n].pos >> 28) & 0xF) << 7 | p->slot[n].eg_state << 5 | p->slot[n].att >> 5);
        else v |= 0x7F;                                 /* release, silent */
        return v;
    }
    default: return SR(off);
    }
}

void scsp_reg_write(saturn_t *s, uint32_t off, uint16_t v, uint16_t mask)
{
    scsp_t *p = &s->scsp;
    off &= 0xFFE;
    uint16_t old = SR(off);
    uint16_t nv = (uint16_t)((old & ~mask) | (v & mask));
    if (s_pend && nv != old && (off < 0x404 || off >= 0x600)) {
        /* pending samples need the old value, unless it belongs to a silent slot (and is not
         * the effect return in the low half of register 0x16, which any slot number can carry) */
        const uint32_t n = off >> 5;
        if (off >= 0x400 || p->slot[n].playing || ((off & 0x1E) == 0x16 && n < 18) || (nv & 0x1000 && !(off & 0x1F))) flush_samples(s);
    }
    if (off < 0x404) s_guard_ok = 0;
    SR(off) = nv;
    if (off >= 0x800) { if (nv != old) dsp_changed = 1; return; }
    if (off < 0x400 && (off & 0x1F) == 0 && (nv & 0x1000)) {    /* KYONEX */
        SR(off) = nv & (uint16_t)~0x1000;
        key_on_off(s);
        return;
    }
    switch (off) {
    case R_TIMA: p->timer_count[0] = nv & 0xFF; break;
    case R_TIMB: p->timer_count[1] = nv & 0xFF; break;
    case R_TIMC: p->timer_count[2] = nv & 0xFF; break;
    case R_SCIEB: p->scieb = nv & 0x7FF; update_68k_irq(s); break;
    case R_SCIPD:
        if (v & mask & 0x20) { p->scipd |= 0x20; update_68k_irq(s); }       /* CPU-requested interrupt */
        break;
    case R_SCIRE: p->scipd &= (uint16_t)~(v & mask); update_68k_irq(s); break;
    case R_SCILV0: p->scilv[0] = nv; update_68k_irq(s); break;
    case R_SCILV1: p->scilv[1] = nv; update_68k_irq(s); break;
    case R_SCILV2: p->scilv[2] = nv; update_68k_irq(s); break;
    case R_MCIEB: p->mcieb = nv & 0x7FF; update_main_irq(s); break;
    case R_MCIPD:
        if (v & mask & 0x20) { p->mcipd |= 0x20; update_main_irq(s); }
        break;
    case R_MCIRE: p->mcipd &= (uint16_t)~(v & mask); break;
    default: break;
    }
}

/* ----------------------------------------------------------- slots
 *
 * Per slot (registers at slot*0x20):
 *   +00 KYONEX KYONB SBCTL SSCTL LPCTL PCM8B SA[19:16]   +02 SA[15:0]   +04 LSA   +06 LEA
 *   +08 D2R D1R EGHOLD AR    +0A LPSLNK KRS DL RR    +0C STWINH SDIR TL    +0E MDL MDXSL MDYSL
 *   +10 OCT FNS              +12 LFORE LFOF PLFOWS PLFOS ALFOWS ALFOS
 *   +14 ISEL IMXL            +16 DISDL DIPAN EFSDL EFPAN
 * Levels are attenuations: 64 units = 6 dB, so linear gain = 2^(-units / 64). The envelope
 * is 10 bits (0x3FF = silent); TL adds 4 units per step (0.375 dB). */

enum { EG_ATTACK, EG_DECAY1, EG_DECAY2, EG_RELEASE };

#define SLOT(n, r) SR((n) * 0x20 + (r))

static int32_t gain_q16[1024];  /* 2^(-u/64) in 16.16 for u = 0..1023 */
static int tables_ready;

static void make_tables(void)
{
    if (tables_ready) return;
    for (int u = 0; u < 1024; u++) {
        double g = 1.0;
        for (int k = 0; k < u / 64; k++) g *= 0.5;
        /* 2^(-(u%64)/64) without libm: exp2 by a short series around 0 */
        double x = -(double)(u % 64) / 64.0 * 0.69314718055994530942, t = 1.0, e = 1.0;
        for (int i = 1; i < 12; i++) { t *= x / i; e += t; }
        gain_q16[u] = (int32_t)(g * e * 65536.0 + 0.5);
    }
    tables_ready = 1;
}

static int oct_of(uint16_t pitch) { int o = (pitch >> 11) & 0xF; return o & 8 ? o - 16 : o; }

/* Effective envelope rate 0..63 from a 5-bit rate and key rate scaling. */
static int eg_rate(int r, uint16_t pitch, int krs)
{
    if (r == 0) return 0;
    int rate = r * 2;
    if (krs != 0xF) rate += krs + 2 * (oct_of(pitch) ) + ((pitch >> 9) & 1);
    if (rate < 0) rate = 0;
    return rate > 63 ? 63 : rate;
}

/* Envelope steps per sample for an effective rate, 16.16 fixed point: rate 4k+j advances
 * (4+j)/4 * 2^(k-11) units per sample (so rate 63 is 7/4 * 16 units per sample). */
static uint32_t eg_inc(int rate)
{
    if (rate == 0) return 0;
    uint64_t base = (uint64_t)(4 + (rate & 3)) << 14;        /* (4+j)/4 in 16.16 */
    int sh = (rate >> 2) - 11;
    return (uint32_t)(sh >= 0 ? base << sh : base >> -sh);
}

static void key_on_off(saturn_t *s)
{
    scsp_t *p = &s->scsp;
    for (int n = 0; n < 32; n++) {
        uint16_t r0 = SLOT(n, 0);
        int kb = (r0 >> 11) & 1;
        if (kb && (!p->slot[n].playing || p->slot[n].eg_state == EG_RELEASE)) {
            p->slot[n].playing = 1;
            p->slot[n].pos = 0;
            p->slot[n].dir = 1;
            p->slot[n].eg_frac = 0;
            if (SLOT(n, 0x08) & 0x20) { p->slot[n].att = 0; p->slot[n].eg_state = EG_DECAY1; }   /* EGHOLD */
            else { p->slot[n].att = 0x3FF; p->slot[n].eg_state = EG_ATTACK; }
        } else if (!kb && p->slot[n].playing) {
            p->slot[n].eg_state = EG_RELEASE;
        }
    }
}

/* ----------------------------------------------------------- effect DSP
 *
 * 128 steps per sample, each a 64-bit word at 0x800 + 8*step:
 *   w0: TRA[14:8] TWT[7] TWA[6:0]
 *   w1: XSEL[15] YSEL[14:13] IRA[11:6] IWT[5] IWA[4:0]
 *   w2: TABLE[15] MWT[14] MRD[13] EWT[12] EWA[11:8] ADRL[7] FRCL[6] SHFT[5:4] YRL[3] NEGB[2]
 *       ZERO[1] BSEL[0]
 *   w3: NOFL[15] COEF[14:9] MASA[6:2] ADREB[1] NXADR[0]
 * COEF (0x700) are 13-bit signed in the upper bits, MADRS (0x780) word addresses. The ring
 * buffer in sound RAM starts at RBP << 13 bytes and holds 8K << RBL words; values are kept
 * there in a 16-bit float format (sign, 4-bit shift, 11-bit mantissa) unless NOFL. */

#include "xh_dsp.h"

/* One decoded step. The program changes a few times per scene and runs 44100 times a second. */
typedef struct {
    uint8_t tra, twt, twa, xsel, ysel, ira, iwt, iwa, table, mwt, mrd, ewt, ewa, adrl, frcl, shft;
    uint8_t yrl, negb, zero, bsel, nofl, coef, masa, adreb, nxadr;
} dsp_step_t;
static dsp_step_t dsp_prog[128];
static int dsp_len, dsp_known;           /* known: the program xh_dsp_fx() was made from */

static void dsp_decode(const scsp_t *p)
{
    dsp_len = 0;
    dsp_changed = 0;
    dsp_known = xh_dsp_fx_words && !memcmp(&p->regs[0x800 >> 1], xh_dsp_fx_words, 128 * 8);
    for (int step = 0; step < 128; step++) {
        const uint16_t *w = &p->regs[(0x800 >> 1) + step * 4];
        if (!(w[0] | w[1] | w[2] | w[3])) continue;
        dsp_step_t *d = &dsp_prog[dsp_len++];
        d->tra = (w[0] >> 8) & 0x7F; d->twt = (w[0] >> 7) & 1; d->twa = w[0] & 0x7F;
        d->xsel = (w[1] >> 15) & 1; d->ysel = (w[1] >> 13) & 3; d->ira = (w[1] >> 6) & 0x3F; d->iwt = (w[1] >> 5) & 1; d->iwa = w[1] & 0x1F;
        d->table = (w[2] >> 15) & 1; d->mwt = (w[2] >> 14) & 1; d->mrd = (w[2] >> 13) & 1; d->ewt = (w[2] >> 12) & 1;
        d->ewa = (w[2] >> 8) & 0xF; d->adrl = (w[2] >> 7) & 1; d->frcl = (w[2] >> 6) & 1; d->shft = (w[2] >> 4) & 3;
        d->yrl = (w[2] >> 3) & 1; d->negb = (w[2] >> 2) & 1; d->zero = (w[2] >> 1) & 1; d->bsel = w[2] & 1;
        d->nofl = (w[3] >> 15) & 1; d->coef = (w[3] >> 9) & 0x3F; d->masa = (w[3] >> 2) & 0x1F; d->adreb = (w[3] >> 1) & 1; d->nxadr = w[3] & 1;
    }
}

static void dsp_run(saturn_t *s)
{
    scsp_t *p = &s->scsp;
    int32_t acc = 0, shifted, x, y, b, inputs, memval = 0, frc = 0, yreg = 0, adrs = 0;
    const uint32_t rbreg = SR(0x402), dec = p->dsp.dec;
    const uint32_t rbp = (rbreg & 0x7F) << 12, rbl = 0x2000u << ((rbreg >> 7) & 3);    /* words */
    memset(p->dsp.efreg, 0, sizeof p->dsp.efreg);
    for (const dsp_step_t *d = dsp_prog, *e = d + dsp_len; d < e; d++) {
        /* the previous step's accumulator, shifted and limited */
        switch (d->shft) {
        case 0: shifted = sat24(acc); break;
        case 1: shifted = sat24(acc * 2); break;
        case 2: shifted = sx(acc * 2, 24); break;
        default: shifted = sx(acc, 24); break;
        }
        const int ira = d->ira;
        if (ira <= 0x1F) inputs = sx(p->dsp.mems[ira], 24);
        else if (ira <= 0x2F) inputs = sx(p->dsp.mixs[ira - 0x20], 20) * 16;
        else if (ira <= 0x31) inputs = sx(p->dsp.exts[ira - 0x30], 16) * 256;
        else inputs = 0;
        if (d->iwt) p->dsp.mems[d->iwa] = memval;

        const int32_t tval = p->dsp.temp[(d->tra + dec) & 0x7F];
        b = d->zero ? 0 : d->bsel ? acc : tval;
        if (d->negb) b = -b;
        x = d->xsel ? inputs : tval;
        switch (d->ysel) {
        case 0: y = sx(frc, 13); break;
        case 1: y = (int16_t)p->regs[(0x700 >> 1) + d->coef] >> 3; break;
        case 2: y = sx(yreg >> 11, 13); break;
        default: y = (yreg >> 4) & 0xFFF; break;
        }
        if (d->yrl) yreg = inputs;
        if (d->twt) p->dsp.temp[(d->twa + dec) & 0x7F] = shifted;
        if (d->frcl) frc = d->shft == 3 ? (shifted & 0xFFF) : ((shifted >> 11) & 0x1FFF);

        if (d->mrd | d->mwt) {
            uint32_t addr = p->regs[(0x780 >> 1) + d->masa];
            if (!d->table) addr += dec;
            if (d->adreb) addr += (uint32_t)(adrs & 0xFFF);
            addr += d->nxadr;
            addr &= d->table ? 0xFFFF : rbl - 1;
            uint8_t *m = &p->ram[((addr + rbp) * 2) & 0x7FFFE];
            if (d->mrd) {
                const uint16_t v = xh_ld16(m);
                memval = d->nofl ? sx(v, 16) * 256 : dsp_unpack(v);
            }
            if (d->mwt) xh_st16(m, d->nofl ? (uint16_t)(shifted >> 8) : dsp_pack(shifted));
        }
        if (d->adrl) adrs = d->shft == 3 ? (shifted >> 12) & 0xFFF : (inputs >> 16);
        if (d->ewt) p->dsp.efreg[d->ewa] = (int16_t)(p->dsp.efreg[d->ewa] + (shifted >> 8));

        acc = sx((int32_t)(((int64_t)x * y) >> 12) + b, 26);
    }
    p->dsp.dec--;
    memset(p->dsp.mixs, 0, sizeof p->dsp.mixs);
}

/* Pan: DIPAN/EFPAN bits 3..0 attenuate one side in 3 dB steps (15 = off), bit 4 picks the side. */
static void pan_gains(int level, int pan, int32_t *gl, int32_t *gr)
{
    if (level == 0) { *gl = *gr = 0; return; }
    int units = (7 - level) * 64;                       /* send level: 6 dB per step */
    int side = (pan & 0xF) == 0xF ? 1024 : (pan & 0xF) * 32;
    int ul = units + ((pan & 0x10) ? 0 : side), ur = units + ((pan & 0x10) ? side : 0);
    *gl = ul >= 1024 ? 0 : gain_q16[ul];
    *gr = ur >= 1024 ? 0 : gain_q16[ur];
}

/* ------------------------------------------------------------ samples
 *
 * XenonHearth: samples are not made one at a time while the 68000 runs, but in batches, when
 * something is about to look at or change what they are made of: a slot or effect register, a
 * played sample, the effect ring buffer. In between the registers stand still, so each slot is
 * one tight loop. The result is the same, bit for bit, as sample by sample. */
#define BATCH 64

static uint32_t s_pend_wr;              /* CD-DA ring write position for the pending samples */
static uint32_t s_guard_lo, s_guard_hi; /* sound RAM the pending samples read */
static uint32_t s_ring_lo, s_ring_hi;   /* and write: the effect ring */
static int16_t s_hist[32][BATCH + 2];   /* slot outputs, the two samples before the batch first */
static int32_t s_l[BATCH], s_r[BATCH], s_mix[BATCH][16];
static uint8_t s_order[32];              /* playing slots, each after those whose output it reads */
static int s_norder;
static uint32_t s_live;                  /* slots whose last two outputs may not be 0 */
static uint32_t s_noise[BATCH];

/* Good until a slot register changes: a slot never reads past the larger of its loop end and where it is
 * now, plus what FM can add. */
static void set_guard(saturn_t *s)
{
    scsp_t *p = &s->scsp;
    s_guard_ok = 1;
    const uint32_t rb = SR(0x402), rbp = (rb & 0x7F) << 13, len = 0x4000u << ((rb >> 7) & 3);
    uint32_t lo = rbp & 0x7FFFF, hi = lo + len;
    if (hi > 0x80000) { lo = 0; hi = 0x80000; }
    s_ring_lo = lo; s_ring_hi = hi;
    for (int n = 0; n < 32; n++) {
        if (!p->slot[n].playing) continue;
        const uint16_t r0 = SLOT(n, 0);
        const uint32_t sa = (uint32_t)(r0 & 0xF) << 16 | SLOT(n, 0x02);
        const int mdl = SLOT(n, 0x0E) >> 12;
        uint32_t last = SLOT(n, 0x06);
        if (SLOT(n, 0x04) > last) last = SLOT(n, 0x04);
        if ((p->slot[n].pos >> 16) > last) last = p->slot[n].pos >> 16;
        if (mdl >= 5) last += (1u << (mdl - 1)) + 1;
        const uint32_t e = (sa & 0x7FFFF) + 2 * (last + 1);
        if (e > 0x80000) lo = 0, hi = 0x80000;
        if ((sa & 0x7FFFF) < lo) lo = sa & 0x7FFFF;
        if (e > hi) hi = e;
    }
    s_guard_lo = lo; s_guard_hi = hi;
}

/* Slot n for `count` samples. Everything that changes per sample lives in locals. */
static void render_slot(saturn_t *s, int n, int count)
{
    scsp_t *p = &s->scsp;
    const uint32_t r0 = SLOT(n, 0), pitch = SLOT(n, 0x10), r7 = SLOT(n, 0x0E), r4 = SLOT(n, 0x08), r5 = SLOT(n, 0x0A);
    const uint32_t sa = (r0 & 0xF) << 16 | SLOT(n, 0x02);
    const int32_t lsa = SLOT(n, 0x04), lea = SLOT(n, 0x06);
    const int lpctl = (r0 >> 5) & 3, ssctl = (r0 >> 7) & 3, pcm8 = (r0 >> 4) & 1, mdl = r7 >> 12, krs = (r5 >> 10) & 0xF;
    const uint32_t flip = (r0 & 0x200 ? 0x7FFFu : 0) ^ (r0 & 0x400 ? 0x8000u : 0);
    const int tl = (SLOT(n, 0x0C) & 0xFF) << 2, dl = (int)((r5 >> 5) & 0x1F) << 5, link = (r5 & 0x4000) != 0;
    const uint8_t *ram = p->ram;
    int16_t *out = s_hist[n] + 2;
    int state = p->slot[n].eg_state, att = p->slot[n].att, dir = p->slot[n].dir, i = 0;
    uint32_t pos = p->slot[n].pos, frac = p->slot[n].eg_frac, inc;
    int r, units;
    int32_t gain;

    /* sound stack: which slot's output, how long ago (see flush_samples) */
    const int16_t *fa = NULL, *fb = NULL;
    if (mdl >= 5) {
        const int a = n + ((r7 >> 6) & 0x3F), b = n + (r7 & 0x3F);
        fa = &s_hist[a & 31][a >> 5];
        fb = &s_hist[b & 31][b >> 5];
    }
    const int oct = oct_of((uint16_t)pitch);
    uint32_t step = (1024 + (pitch & 0x3FF)) << 6;
    step = oct >= 0 ? step << oct : step >> -oct;

#define RATE() \
    r = (int)(state == EG_ATTACK ? r4 & 0x1F : state == EG_DECAY1 ? (r4 >> 6) & 0x1F : state == EG_DECAY2 ? (r4 >> 11) & 0x1F : r5 & 0x1F); \
    inc = eg_inc(eg_rate(r, (uint16_t)pitch, krs))
#define GAIN() units = att + tl; gain = units >= 1024 ? 0 : gain_q16[units]
    RATE();
    GAIN();
    for (; i < count; i++) {
        int32_t v;
        if (ssctl == 0) {
            int32_t idx = (int32_t)(pos >> 16), nx, a, b;
            if (fa) {
                idx += ((int32_t)fa[i] + fb[i]) >> (17 - mdl);
                if (idx < 0) idx = 0;
            }
            nx = idx + 1 > lea ? (lpctl ? lsa : idx) : idx + 1;
            if (pcm8) {
                a = ram[(sa + (uint32_t)idx) & 0x7FFFF] << 8;
                b = ram[(sa + (uint32_t)nx) & 0x7FFFF] << 8;
            } else {
                a = xh_ld16(&ram[(sa + 2u * (uint32_t)idx) & 0x7FFFE]);
                b = xh_ld16(&ram[(sa + 2u * (uint32_t)nx) & 0x7FFFE]);
            }
            a = (int16_t)(a ^ (int32_t)flip);
            b = (int16_t)(b ^ (int32_t)flip);
            v = a + (int32_t)(((int64_t)(b - a) * (int32_t)(pos & 0xFFFF)) >> 16);
        } else v = ssctl == 1 ? (int16_t)(s_noise[i] >> 8) : 0;

        /* envelope */
        frac += inc;
        if (state == EG_ATTACK) {
            int steps = (int)(frac >> 16);
            if (r == 0x1F) att = 0;
            while (steps-- > 0 && att > 0) att -= (att >> 4) + 1;       /* exponential approach */
            if (att <= 0) { att = 0; if (!link) { state = EG_DECAY1; frac &= 0xFFFF; RATE(); } }
            GAIN();
        } else {
            const int steps = (int)(frac >> 16);
            if (steps) {
                att += steps;
                if (att > 0x3FF) att = 0x3FF;
                GAIN();
            }
            if (state == EG_DECAY1) { if (att >= dl) { state = EG_DECAY2; frac &= 0xFFFF; RATE(); } }
            else if (state == EG_RELEASE && att >= 0x3FF) p->slot[n].playing = 0;
        }
        frac &= 0xFFFF;
        out[i] = (int16_t)((v * gain) >> 16);

        /* address */
        if (dir > 0) {
            pos += step;
            if ((int32_t)(pos >> 16) > lea) {
                if (lpctl == 0) { p->slot[n].playing = 0; pos = (uint32_t)lea << 16; }
                else if (lpctl == 1) {
                    const uint32_t len = (uint32_t)(lea - lsa + 1) << 16;
                    pos = ((uint32_t)lsa << 16) + (len ? (pos - ((uint32_t)(lea + 1) << 16)) % len : 0);
                } else { dir = -1; pos = (uint32_t)lea << 16; }         /* reverse, alternate */
            }
            if (link && state == EG_ATTACK && (int32_t)(pos >> 16) >= lsa) { state = EG_DECAY1; RATE(); }
        } else {
            int32_t q = (int32_t)pos - (int32_t)step;
            if ((q >> 16) < lsa) {
                if (lpctl == 3) { dir = 1; q = (int32_t)((uint32_t)lsa << 16); }
                else q = (int32_t)((uint32_t)lea << 16);
            }
            pos = (uint32_t)q;
        }
        if (!p->slot[n].playing) { i++; break; }
    }
#undef RATE
#undef GAIN
    p->slot[n].eg_state = state; p->slot[n].att = att; p->slot[n].dir = dir;
    p->slot[n].pos = pos; p->slot[n].eg_frac = frac;
    p->slot[n].out = i == count ? out[count - 1] : 0;

    /* direct out and effect send */
    const uint32_t r11 = SLOT(n, 0x16), r10 = SLOT(n, 0x14), imxl = r10 & 7;
    int32_t gl, gr;
    pan_gains((int)(r11 >> 13) & 7, (int)(r11 >> 8) & 0x1F, &gl, &gr);
    if (gl) for (int k = 0; k < i; k++) s_l[k] += (out[k] * gl) >> 16;
    if (gr) for (int k = 0; k < i; k++) s_r[k] += (out[k] * gr) >> 16;
    if (imxl) {                                         /* (out << 4) >> (7 - imxl) */
        int32_t *m = &s_mix[0][(r10 >> 3) & 0xF];
        const int32_t k7 = 1 << (4 + imxl);
        for (int k = 0; k < i; k++) m[k * 16] += (out[k] * k7) >> 7;
    }
    for (; i < count; i++) out[i] = 0;
}

static void render(saturn_t *s, int count)
{
    scsp_t *p = &s->scsp;
    cdb_t *c = &s->cdb;
    int noise = 0;
    memset(s_l, 0, sizeof(int32_t) * (size_t)count);
    memset(s_r, 0, sizeof(int32_t) * (size_t)count);
    memset(s_mix, 0, sizeof s_mix[0] * (size_t)count);
    for (int n = 0; n < 32; n++) if (p->slot[n].playing && (SLOT(n, 0) & 0x180) == 0x80) noise = 1;
    if (noise) for (int i = 0; i < count; i++) s_noise[i] = p->noise = p->noise * 1103515245u + 12345u;
    else for (int i = 0; i < count; i++) p->noise = p->noise * 1103515245u + 12345u;

    /* the sound stack holds the last 64 slot outputs: two samples of all 32 slots. They stay in
     * s_hist from batch to batch; scsp_state_saving() and _loaded() convert for save states. */
    for (int n = 0; n < 32; n++)
        if (!p->slot[n].playing && (s_live >> n & 1)) { memset(s_hist[n] + 2, 0, sizeof(int16_t) * (size_t)count); p->slot[n].out = 0; }
    for (int k = 0; k < s_norder; k++) { render_slot(s, s_order[k], count); s_live |= 1u << s_order[k]; }
    for (int n = 0; n < 32; n++) {
        const uint32_t bit = 1u << n;
        int16_t *h = s_hist[n];
        if (!(s_live & bit)) continue;
        h[0] = h[count];
        h[1] = h[count + 1];
        /* a slot that has been silent for two samples: zeros everywhere, until it plays again */
        if (!p->slot[n].playing && !(h[0] | h[1])) { s_live &= ~bit; memset(h, 0, sizeof s_hist[n]); p->slot[n].out = 0; }
    }
    p->stack_pos += 32u * (uint32_t)count;

    /* effects, their return (slots 0-15 EFSDL/EFPAN) and CD-DA, the external input: into the
     * DSP as EXTS0/1, and out through slots 16 (left) and 17 (right) */
    int8_t fx[18];
    int32_t fl[18], fr[18];
    int nfx = 0;
    for (int n = 0; n < 18; n++) {
        const int e = SLOT(n, 0x16), lvl = (e >> 5) & 7;
        if (!lvl) continue;
        pan_gains(lvl, e & 0x1F, &fl[nfx], &fr[nfx]);
        fx[nfx++] = (int8_t)n;
    }
    const int mvol = SR(0x400) & 0xF;
    const int32_t mg = mvol ? gain_q16[(15 - mvol) * 32] : 0;
    int16_t *o = p->out + p->out_count * 2;
    if (dsp_changed) dsp_decode(p);
    for (int i = 0; i < count; i++) {
        int64_t l = s_l[i], r = s_r[i];
        p->dsp.exts[0] = p->dsp.exts[1] = 0;
        if (c->cdda_rd != s_pend_wr) {
            p->dsp.exts[0] = c->cdda_ring[(c->cdda_rd & 8191) * 2];
            p->dsp.exts[1] = c->cdda_ring[(c->cdda_rd & 8191) * 2 + 1];
            c->cdda_rd++;
        }
        if (dsp_known) xh_dsp_fx(p, s_mix[i]);
        else {
            for (int k = 0; k < 16; k++) p->dsp.mixs[k] = s_mix[i][k];
            dsp_run(s);
        }
        for (int k = 0; k < nfx; k++) {
            const int32_t v = fx[k] < 16 ? p->dsp.efreg[fx[k]] : p->dsp.exts[fx[k] - 16];
            l += (v * fl[k]) >> 16;
            r += (v * fr[k]) >> 16;
        }
        l = (l * mg) >> 16;
        r = (r * mg) >> 16;
        if (p->out_count < 8192) {
            o[0] = (int16_t)(l > 32767 ? 32767 : l < -32768 ? -32768 : l);
            o[1] = (int16_t)(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
            o += 2;
            p->out_count++;
        }
    }
}

static __attribute__((noinline)) void flush_samples(saturn_t *s)
{
    scsp_t *p = &s->scsp;
    int n = s_pend;
    uint32_t left = 0, need[32];
    s_pend = 0;
    if (!n) return;
    /* FM: a slot reads outputs of other slots, up to two samples old. In a batch those slots have
     * to be done first (its own earlier outputs are always there). */
    for (int k = 0; k < 32; k++) {
        if (!p->slot[k].playing) continue;
        const int r7 = SLOT(k, 0x0E);
        left |= 1u << k;
        need[k] = (r7 >> 12) < 5 ? 0 : (1u << ((k + (r7 >> 6)) & 31) | 1u << ((k + r7) & 31)) & ~(1u << k);
    }
    s_norder = 0;
    for (uint32_t before = 0; left && left != before;) {
        before = left;
        for (int k = 0; k < 32; k++)
            if ((left >> k & 1) && !(need[k] & left)) { s_order[s_norder++] = (uint8_t)k; left &= ~(1u << k); }
    }
    if (!left) { render(s, n); return; }
    /* slots that modulate each other in a ring: sample by sample, in slot order */
    while (n--) {
        s_norder = 0;
        for (int k = 0; k < 32; k++) if (p->slot[k].playing) s_order[s_norder++] = (uint8_t)k;
        render(s, 1);
    }
}

/* The registers were replaced behind scsp_reg_write()'s back. */
void scsp_state_loaded(saturn_t *s)
{
    scsp_t *p = &s->scsp;
    dsp_changed = 1;
    s_guard_ok = 0;
    s_live = ~0u;
    memset(s_hist, 0, sizeof s_hist);
    for (uint32_t k = 0; k < 64; k++) s_hist[k & 31][k >> 5] = p->stack[(p->stack_pos + k) & 63];
}

void scsp_state_saving(saturn_t *s)
{
    scsp_t *p = &s->scsp;
    scsp_sync(s);
    for (uint32_t k = 0; k < 64; k++) p->stack[(p->stack_pos + k) & 63] = s_hist[k & 31][k >> 5];
}

int scsp_take_samples(saturn_t *s, int16_t *dst, int max)
{
    scsp_t *p = &s->scsp;
    scsp_sync(s);
    int n = (int)p->out_count < max ? (int)p->out_count : max;
    memcpy(dst, p->out, (size_t)n * 4);
    memmove(p->out, p->out + n * 2, (size_t)(p->out_count - (uint32_t)n) * 4);
    p->out_count -= (uint32_t)n;
    return n;
}

/* ------------------------------------------------------------ the worker
 *
 * XenonHearth: the sound side only meets the SH-2s in sound RAM, the SCSP registers, the CD-DA
 * ring and one interrupt, so it runs on a thread of its own. The machine queues each scanline;
 * scsp_sync() lets the worker catch up before the SH-2s (or DMA) touch sound memory, about once
 * a frame. An interrupt the sound side raises in line n reaches the SCU in line
 * n + scsp_irq_delay, whatever the threads were doing: a run is repeatable. */
typedef struct { uint32_t cdda_wr; uint8_t samples, end; } sline_t;
#define SQ 1024
static sline_t s_sq[SQ];
static xh_queue_t s_q;
uint32_t scsp_irq_delay = 264;                          /* one frame */
void (*scsp_frame_hook)(const int16_t *stereo, int frames);

/* One scanline. The SCSP runs at 44.1 kHz from its own crystal and the 68000 at 256 clocks per
 * sample (11.2896 MHz); samples per line follow the SH-2 clock (26.8465 or 28.6364 MHz). */
static void run_line(saturn_t *s, const sline_t *e)
{
    scsp_t *p = &s->scsp;
    for (int n = 0; n < e->samples; n++) {
        for (int t = 0; t < 3; t++) {
            int presc = (SR(R_TIMA + t * 2) >> 8) & 7;
            if (++p->timer_sub[t] >= (1 << presc)) {
                p->timer_sub[t] = 0;
                if (++p->timer_count[t] > 0xFF) {
                    p->timer_count[t] = 0;
                    raise_sound(s, 6 + t);
                }
            }
        }
        if (p->scieb & 0x400) { p->scipd |= 0x400; update_68k_irq(s); }
        if (p->m68k_on) {
            p->m68k_cycles += 256;
            int done = m68k_execute((int)p->m68k_cycles);
            p->m68k_cycles -= done;
        }
        if (s_pend && s_pend_wr != e->cdda_wr) flush_samples(s);
        if (!s_pend) { s_pend_wr = e->cdda_wr; if (!s_guard_ok) set_guard(s); }
        if (++s_pend == BATCH) flush_samples(s);
    }
    if (e->end) {
        if (s_pend) flush_samples(s);
        if (scsp_frame_hook) { scsp_frame_hook(p->out, (int)p->out_count); p->out_count = 0; }
    }
}

static void sound_work(void)
{
    while (s_q.done != xq_posted(&s_q)) {
        s_in_worker = 1;
        run_line(g_sat, &s_sq[s_q.done % SQ]);
        s_in_worker = 0;
        if (s_irq_now) {
            s_irq_now = 0;
            s_irq[s_irq_wr % 16] = s_q.done;
            __atomic_store_n(&s_irq_wr, s_irq_wr + 1, __ATOMIC_RELEASE);
        }
        xq_finish(&s_q);
    }
}

void scsp_sync(saturn_t *s)
{
    if (s_q.done != s_q.posted) xq_wait(&s_q, s_q.posted);
    else (void)xq_done(&s_q);
    if (s_pend) flush_samples(s);
}

static void post(saturn_t *s, int samples, int end)
{
    sline_t *e = &s_sq[s_q.posted % SQ];
    e->cdda_wr = s->cdb.cdda_wr;
    e->samples = (uint8_t)samples;
    e->end = (uint8_t)end;
    xq_post(&s_q);
    xh_worker_kick(XH_WORK_SOUND, sound_work);
    const uint32_t due = s_q.posted - scsp_irq_delay;   /* entries before this one must be done */
    xq_wait(&s_q, due);
    while (s_irq_rd != __atomic_load_n(&s_irq_wr, __ATOMIC_ACQUIRE) && (int32_t)(s_irq[s_irq_rd % 16] - due) < 0) {
        s_irq_rd++;
        scu_raise(s, SCU_SOUND);
    }
}

void scsp_run_line(saturn_t *s)
{
    scsp_t *p = &s->scsp;
    make_tables();
    uint64_t master = s->smpc.clock352 ? 28636360u : 26846591u;
    p->sample_frac += (uint32_t)(44100u * (uint32_t)s->cycles_per_line);
    int samples = 0;
    while (p->sample_frac >= master) { p->sample_frac -= (uint32_t)master; samples++; }
    post(s, samples, 0);
}

void scsp_end_frame(saturn_t *s) { post(s, 0, 1); }

/* ----------------------------------------------------------- 68K bus */

static unsigned rd(unsigned a, int size)
{
    saturn_t *s = g_sat;
    a &= 0xFFFFFF;
    if (a < 0x100000) {
        a &= 0x7FFFF;
        const uint8_t *m = s->scsp.ram;
        if (s_pend && a - s_ring_lo < s_ring_hi - s_ring_lo) flush_samples(s);
        if (size == 1) return m[a];
        if (size == 2) return xh_ld16(&m[a & 0x7FFFE]);
        return (unsigned)m[a] << 24 | m[(a + 1) & 0x7FFFF] << 16 | m[(a + 2) & 0x7FFFF] << 8 | m[(a + 3) & 0x7FFFF];
    }
    if (a < 0x100EE4) {
        uint32_t off = a & 0xFFF;
        if (size == 1) { uint16_t w = scsp_reg_read(s, off & ~1u); return (off & 1) ? (w & 0xFF) : (w >> 8); }
        if (size == 2) return scsp_reg_read(s, off);
        return (unsigned)scsp_reg_read(s, off) << 16 | scsp_reg_read(s, off + 2);
    }
    return 0;
}

static void wr(unsigned a, unsigned v, int size)
{
    saturn_t *s = g_sat;
    a &= 0xFFFFFF;
    if (a < 0x100000) {
        a &= 0x7FFFF;
        uint8_t *m = s->scsp.ram;
        if (s_pend && a + 3 - s_guard_lo < s_guard_hi - s_guard_lo + 3) flush_samples(s);
        if (size == 1) m[a] = (uint8_t)v;
        else if (size == 2) { m[a] = (uint8_t)(v >> 8); m[(a + 1) & 0x7FFFF] = (uint8_t)v; }
        else { m[a] = (uint8_t)(v >> 24); m[(a + 1) & 0x7FFFF] = (uint8_t)(v >> 16); m[(a + 2) & 0x7FFFF] = (uint8_t)(v >> 8); m[(a + 3) & 0x7FFFF] = (uint8_t)v; }
        return;
    }
    if (a < 0x100EE4) {
        uint32_t off = a & 0xFFF;
        if (size == 1) scsp_reg_write(s, off & ~1u, (off & 1) ? (uint16_t)(v & 0xFF) : (uint16_t)(v << 8), (off & 1) ? 0x00FF : 0xFF00);
        else if (size == 2) scsp_reg_write(s, off, (uint16_t)v, 0xFFFF);
        else { scsp_reg_write(s, off, (uint16_t)(v >> 16), 0xFFFF); scsp_reg_write(s, off + 2, (uint16_t)v, 0xFFFF); }
    }
}

unsigned int m68k_read_memory_8(unsigned int a) { return rd(a, 1); }
unsigned int m68k_read_memory_16(unsigned int a) { return rd(a, 2); }
unsigned int m68k_read_memory_32(unsigned int a) { return rd(a, 4); }
void m68k_write_memory_8(unsigned int a, unsigned int v) { wr(a, v, 1); }
void m68k_write_memory_16(unsigned int a, unsigned int v) { wr(a, v, 2); }
void m68k_write_memory_32(unsigned int a, unsigned int v) { wr(a, v, 4); }
unsigned int m68k_read_disassembler_8(unsigned int a) { return rd(a, 1); }
unsigned int m68k_read_disassembler_16(unsigned int a) { return rd(a, 2); }
unsigned int m68k_read_disassembler_32(unsigned int a) { return rd(a, 4); }
