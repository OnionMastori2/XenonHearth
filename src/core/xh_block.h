/* XenonHearth: what the recompiled blocks (gen/native_NN.c) are written in. See
 * tools/xhrecomp.py. Included by the dispatcher too, so both agree on the block type. */
#ifndef XH_BLOCK_H
#define XH_BLOCK_H

#include "native.h"
#include "sh2_ops.h"
#include "xh_mem.h"

#define XH_BLOCK const fh_native_block_t *
#ifndef UNLIKELY
#define UNLIKELY(x) __builtin_expect(!!(x), 0)
#endif

/* Leave the block: next PC, instructions run, cycles still to add, next block if known. */
#define END(pc_, n_, cyc_, next_) { xp = (pc_); xn = (n_); xc = (cyc_); nx = (next_); goto out; }

/* Memory. High work RAM is reached directly. Everything else goes through a call with the cycle
 * counter brought up to date (hardware registers can read it), after which `io` says whether
 * the interpreter would stop here: interrupt state changed, or a DMA used up the slice. */
#ifdef XH_VERIFY                /* the verifier journals writes through the bus callbacks */
#define XH_HI(a) 0
#define PC16(a) rd16(c, a)
#define PC32(a) rd32(c, a)
#define XH_SLOW(k, stmt) { c->cycles += (k); stmt; c->cycles -= (k); io = sh2_irq_dirty || c->cycles + (k) >= sh2_slice_until; }
#define xs_rd8 rd8
#define xs_rd16 rd16
#define xs_rd32 rd32
#define xs_wr8 wr8
#define xs_wr16 wr16
#define xs_wr32 wr32
#else
/* regions 0 and 1 (cached, cache-through) with A25 and A26 set: 0x06000000..0x07FFFFFF */
#define XH_HI(a) (((a) & 0xC6000000u) == 0x06000000u)
#define PC16(a) xh_ld16(&xh_wram_hi[(a) & 0xFFFFE])
#define PC32(a) xh_ld32(&xh_wram_hi[(a) & 0xFFFFC])
#define XH_SLOW(k, stmt) { c->cycles += (k); stmt; c->cycles -= (k); if (UNLIKELY(sh2_irq_dirty)) io = 1; else io = c->cycles + (k) >= sh2_slice_until; }
uint32_t xs_rd8(sh2_t *c, uint32_t a);
uint32_t xs_rd16(sh2_t *c, uint32_t a);
uint32_t xs_rd32(sh2_t *c, uint32_t a);
void xs_wr8(sh2_t *c, uint32_t a, uint32_t v);
void xs_wr16(sh2_t *c, uint32_t a, uint32_t v);
void xs_wr32(sh2_t *c, uint32_t a, uint32_t v);
#endif

#define LD8(d, addr, k)  { const uint32_t a_ = (addr); if (XH_HI(a_)) d = xh_wram_hi[a_ & 0xFFFFF]; else XH_SLOW(k, d = xs_rd8(c, a_)) }
#define LD16(d, addr, k) { const uint32_t a_ = (addr); if (XH_HI(a_)) d = xh_ld16(&xh_wram_hi[a_ & 0xFFFFE]); else XH_SLOW(k, d = xs_rd16(c, a_)) }
#define LD32(d, addr, k) { const uint32_t a_ = (addr); if (XH_HI(a_)) d = xh_ld32(&xh_wram_hi[a_ & 0xFFFFC]); else XH_SLOW(k, d = xs_rd32(c, a_)) }
#define ST8(addr, v, k)  { const uint32_t a_ = (addr); if (XH_HI(a_)) xh_wram_hi[a_ & 0xFFFFF] = (uint8_t)(v); else XH_SLOW(k, xs_wr8(c, a_, (uint8_t)(v))) }
#define ST16(addr, v, k) { const uint32_t a_ = (addr); if (XH_HI(a_)) xh_st16(&xh_wram_hi[a_ & 0xFFFFE], (uint16_t)(v)); else XH_SLOW(k, xs_wr16(c, a_, (uint16_t)(v))) }
#define ST32(addr, v, k) { const uint32_t a_ = (addr); if (XH_HI(a_)) xh_st32(&xh_wram_hi[a_ & 0xFFFFC], (v)); else XH_SLOW(k, xs_wr32(c, a_, (v))) }

/* DIV1 Rm,Rn on local T, Q, M (same steps as div1() in sh2_ops.h) */
#define DIV1(rn, rm) { \
    const uint32_t q0_ = Q, rm_ = (rm); uint32_t q_ = (rn) >> 31, t0_, t1_; \
    (rn) = ((rn) << 1) | T; t0_ = (rn); \
    if (q0_ == M) { (rn) -= rm_; t1_ = (rn) > t0_; } else { (rn) += rm_; t1_ = (rn) < t0_; } \
    Q = q_ ^ M ^ t1_; T = Q == M; }

#endif
