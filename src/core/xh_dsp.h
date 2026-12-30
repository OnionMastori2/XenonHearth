/* XenonHearth: number formats of the SCSP's effect DSP, and the effect program recompiled to C by
 * tools/xhdsp.py (gen/dsp_fx.c). */
#ifndef XH_DSP_H
#define XH_DSP_H
#include "saturn.h"
#include "xh_mem.h"

/* The program xh_dsp_fx() was made from (128 steps of 4 words), or NULL. */
extern const uint16_t *const xh_dsp_fx_words;
/* One sample, with the 16 inputs in mix. */
void xh_dsp_fx(scsp_t *p, const int32_t *mix);

static inline int32_t sx(int32_t v, int bits) { return (int32_t)((uint32_t)v << (32 - bits)) >> (32 - bits); }
static inline int32_t sat24(int32_t a) { return a > 0x7FFFFF ? 0x7FFFFF : a < -0x800000 ? -0x800000 : a; }

/* 16-bit floats of the ring buffer: sign, 4-bit shift, 11-bit mantissa. Shifts by a variable are
 * microcoded on the Xenon (they stall both threads of the core); multiplying is not. */
static inline uint16_t dsp_pack(int32_t v)
{
    static const uint32_t up[13] = {1, 2, 4, 8, 16, 32, 64, 128, 256, 512, 1024, 2048, 2048};
    v = sx(v, 24);
    const uint32_t s = (uint32_t)(v >> 31), u = (uint32_t)v ^ s;
    int e = u ? __builtin_clz(u) - 9 : 12;              /* redundant sign bits, at most 12 */
    if (e > 12) e = 12;
    return (uint16_t)((s & 0x8000) | (uint32_t)e << 11 | (((uint32_t)v * up[e]) >> 11 & 0x7FF));
}

static inline int32_t dsp_unpack(uint16_t f)
{
    static const int32_t down[16] = {2048, 1024, 512, 256, 128, 64, 32, 16, 8, 4, 2, 1, 1, 1, 1, 1};
    /* Word 0 unpacks to +0.5 on paper (float zero is 0x6000). Games clear the ring with 0 before
     * moving it there, and Yabause plays that as silence; doing the same avoids a loud DC thump. */
    if (f == 0) return 0;
    const uint32_t sign = f >> 15, e = (f >> 11) & 0xF;
    uint32_t v = (uint32_t)(f & 0x7FF) << 11 | sign << 23;
    if (e <= 11) v |= (sign ^ 1) << 22;                 /* the implicit leading bit */
    return (int32_t)(((int64_t)sx((int32_t)v, 24) * down[e]) >> 11);
}
#endif
