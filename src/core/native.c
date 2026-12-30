/* FireHearth recomp: dispatch to statically recompiled SH-2 code. See native.h. */
#include "native.h"
#include "disc.h"
#include "xh_block.h"

#include <stdlib.h>

static saturn_t *g_sat;
static fh_native_block_t **g_table;   /* one slot per halfword of the program */
static uint32_t g_base, g_size;
static int g_mode;
static uint32_t g_gen = 1, g_ovl_id;
static native_stats_t g_stats;

/* overlays: the file's bytes from the user's disc and a block table per file */
typedef struct {
    const fh_native_overlay_t *o;
    fh_native_block_t **table;
    uint8_t *image;
} ovl_rt_t;
static ovl_rt_t *g_ovl;
static int g_novl, g_ovl_last;
static uint32_t g_ovl_lo, g_ovl_hi;

/* ------------------------------------------------------------ journal */

typedef struct { uint8_t *p; uint8_t old; } jent_t;

static jent_t *g_j;
static size_t g_jn, g_jcap;
static int g_io;
static sh2_bus_t g_bus;                     /* the machine's real bus */
#define JOURNAL_MAX 65536

static void jlog(uint8_t *p, int n)
{
    for (int i = 0; i < n; i++) {
        if (g_jn == g_jcap) {
            g_jcap = g_jcap ? g_jcap * 2 : 1024;
            g_j = realloc(g_j, g_jcap * sizeof *g_j);
            if (!g_j) abort();
        }
        g_j[g_jn].p = p + i;
        g_j[g_jn].old = p[i];
        g_jn++;
    }
}

static void jread(uint32_t a)
{
    if (!sat_mem_ptr(g_sat, a, 0)) g_io = 1;
}

static void jwrite(uint32_t a, int n)
{
    uint8_t *p = sat_mem_ptr(g_sat, a, 1);
    if (p) jlog(p, n); else g_io = 1;
}

static uint8_t j_rd8(void *x, uint32_t a) { jread(a); return g_bus.rd8(x, a); }
static uint16_t j_rd16(void *x, uint32_t a) { jread(a); return g_bus.rd16(x, a); }
static uint32_t j_rd32(void *x, uint32_t a) { jread(a); return g_bus.rd32(x, a); }
static void j_wr8(void *x, uint32_t a, uint8_t v) { jwrite(a, 1); g_bus.wr8(x, a, v); }
static void j_wr16(void *x, uint32_t a, uint16_t v) { jwrite(a, 2); g_bus.wr16(x, a, v); }
static void j_wr32(void *x, uint32_t a, uint32_t v) { jwrite(a, 4); g_bus.wr32(x, a, v); }

static void journal_bus(sh2_t *c)
{
    c->bus.rd8 = j_rd8; c->bus.rd16 = j_rd16; c->bus.rd32 = j_rd32;
    c->bus.wr8 = j_wr8; c->bus.wr16 = j_wr16; c->bus.wr32 = j_wr32;
}

/* CPU state that must agree after a block: everything except host plumbing. */
static void normalise(sh2_t *c)
{
    memset(&c->bus, 0, sizeof c->bus);
    c->native_hook = NULL;
    c->last_pc = 0;
    c->trace = 0;
    c->name = NULL;
}

static void report_divergence(const fh_native_block_t *b, const sh2_t *nat, const sh2_t *ref, size_t addr_diffs)
{
    if (g_stats.divergent > 20) return;
    fprintf(stderr, "native: block %08x diverges from the interpreter\n", b->addr);
    for (int i = 0; i < 16; i++)
        if (nat->r[i] != ref->r[i]) fprintf(stderr, "  r%d native=%08x interp=%08x\n", i, nat->r[i], ref->r[i]);
    if (nat->sr != ref->sr) fprintf(stderr, "  sr native=%08x interp=%08x\n", nat->sr, ref->sr);
    if (nat->pc != ref->pc) fprintf(stderr, "  pc native=%08x interp=%08x\n", nat->pc, ref->pc);
    if (nat->pr != ref->pr) fprintf(stderr, "  pr native=%08x interp=%08x\n", nat->pr, ref->pr);
    if (nat->cycles != ref->cycles) fprintf(stderr, "  cycles native=%lld interp=%lld\n", (long long)nat->cycles, (long long)ref->cycles);
    if (addr_diffs) fprintf(stderr, "  %zu memory bytes differ\n", addr_diffs);
}

static __attribute__((noinline)) void run_verified(sh2_t *c, const fh_native_block_t *b)
{
    sh2_t snap = *c;
    g_bus = c->bus;
    journal_bus(c);
    g_jn = 0;
    g_io = 0;

    b->fn(c);
    const int ran = sh2_native_ran;     /* the block may stop where the interpreter would */
    c->bus = g_bus;
    if (g_io || g_jn > JOURNAL_MAX) { g_stats.unverified_io++; return; }

    /* native result */
    sh2_t nat = *c;
    size_t njn = g_jn;
    uint8_t *nfinal = malloc(njn ? njn : 1);
    if (!nfinal) abort();
    for (size_t i = 0; i < njn; i++) nfinal[i] = *g_j[i].p;

    /* roll back and replay through the interpreter */
    for (size_t i = njn; i-- > 0;) *g_j[i].p = g_j[i].old;
    *c = snap;
    journal_bus(c);
    for (int k = 0; k < ran; k++) {
        uint32_t pc = c->pc;
        exec(c, fetch(c, pc), pc, 0);
    }
    c->bus = g_bus;

    /* compare memory: every byte either run wrote */
    size_t diffs = 0;
    for (size_t i = 0; i < g_jn; i++) {
        uint8_t *p = g_j[i].p;
        uint8_t want = 0;
        int found = 0;
        for (size_t k = njn; k-- > 0;) if (g_j[k].p == p) { want = nfinal[k]; found = 1; break; }
        if (!found) {                       /* only the interpreter wrote it: native left the old value */
            for (size_t k = njn; k < g_jn; k++) if (g_j[k].p == p) { want = g_j[k].old; break; }
        }
        if (*p != want) diffs++;
    }
    free(nfinal);

    sh2_t a = nat, r = *c;
    normalise(&a);
    normalise(&r);
    if (g_io || diffs || memcmp(&a, &r, sizeof a)) {
        g_stats.divergent++;
        report_divergence(b, &nat, c, diffs);
        /* the interpreter's result stands */
    } else {
        g_stats.verified++;
    }
}

/* ------------------------------------------------------------ dispatch
 *
 * A block may only run while its bytes in RAM are the ones it was made from. Comparing them on
 * every run costs more than most blocks do, so each block is checked once per generation. A new
 * generation starts every frame and whenever another overlay is loaded. */

void native_new_generation(void) { if (++g_gen == 0) g_gen = 1; }

static fh_native_block_t *overlay_block(uint32_t pc)
{
    for (int k = 0; k < g_novl; k++) {
        const int i = (g_ovl_last + k) % g_novl;
        const ovl_rt_t *r = &g_ovl[i];
        const uint32_t off = pc - r->o->addr;
        if (off >= r->o->size) continue;
        if (memcmp(&g_sat->wram_hi[r->o->addr & 0xFFFFF], r->image, 4)) continue;
        g_ovl_last = i;
        return r->table[off >> 1];
    }
    return NULL;
}

/* The block that starts at pc, or NULL for the interpreter. */
static inline fh_native_block_t *find_block(uint32_t pc)
{
    const uint32_t off = pc - g_base;
    if (pc & 1) return NULL;
    if (off < g_size) return g_table[off >> 1];
    if (pc - g_ovl_lo < g_ovl_hi - g_ovl_lo) {
        const uint32_t id = xh_ld32(&xh_wram_hi[g_ovl_lo & 0xFFFFC]);
        if (id != g_ovl_id) { g_ovl_id = id; native_new_generation(); }
        return overlay_block(pc);
    }
    return NULL;
}

static __attribute__((noinline)) int check_block(fh_native_block_t *b)
{
    const uint32_t off = b->addr - g_base;
    const uint8_t *ref = off < g_size ? g_sat->boot_image + off : g_ovl[g_ovl_last].image + (b->addr - g_ovl[g_ovl_last].o->addr);
    if (memcmp(&xh_wram_hi[b->addr & 0xFFFFF], ref, b->len)) { g_stats.stale++; return 0; }
    b->gen = g_gen;
    return 1;
}

static void count_block(sh2_t *c, const fh_native_block_t *b)
{
#ifndef XH_NO_STATS
    g_stats.blocks++;
    g_stats.insns += (uint64_t)sh2_native_ran;
    if (b->addr - g_base >= g_size) g_stats.overlay_insns += (uint64_t)sh2_native_ran;
    if (c == &g_sat->ssh2) g_stats.slave_insns += (uint64_t)sh2_native_ran;
#else
    (void)c; (void)b;
#endif
}

void native_run(sh2_t *c, int64_t until)
{
    const fh_native_block_t *next = NULL;
    sh2_slice_until = until;
    while (c->cycles < until) {
        if (c->sleeping) {
            if (!sh2_check_interrupts(c)) { c->cycles = until; return; }
            next = NULL;
            continue;
        }
        if (UNLIKELY((c->irl | c->dma_irq | (c->ftcsr & c->tier & 0x8Eu) | (c->tier & 0x0Cu)) != 0)) {
            if (sh2_check_interrupts(c)) { next = NULL; continue; }
        }
        fh_native_block_t *b = next ? (fh_native_block_t *)next : find_block(c->pc);
        next = NULL;
        /* near the end of the slice the interpreter steps to the exact instruction it stops at */
        if (b && c->cycles + (int64_t)b->cyc < until && (b->gen == g_gen || check_block(b))) {
            c->last_pc = c->pc;
            sh2_irq_dirty = 0;
#ifndef XH_XBOX360               /* (inlined, the check gave this function a 20 KB stack frame) */
            if (g_mode == NATIVE_VERIFY) { sh2_native_ran = b->ninsn; run_verified(c, b); }
            else
#endif
            {
                const int64_t t0 = c->cycles;
                sh2_time_read = 0;
                next = b->fn(c);
                /* A polling loop that came round once will do so until the slice ends: nothing
                 * else runs before that. Skip the passes that fit, cycles included. */
                if (next == b && b->spin && !sh2_time_read) {
                    const int64_t per = c->cycles - t0, room = until - 1 - b->cyc - c->cycles;
                    if (room >= 0 && per > 0) c->cycles += (int64_t)((uint32_t)room / (uint32_t)per + 1) * per;   /* a slice is short */
                }
            }
            count_block(c, b);
            continue;
        }
        sh2_exec_one(c);
    }
}

/* sh2.c only asks whether a hook is set: with one, sh2_run() goes to native_run(). */
static int native_hook(sh2_t *c) { (void)c; return 0; }

static void overlays_free(void);

/* Read the overlay files from the user's disc; those that differ from what the code was made
 * from are left out (the interpreter runs them). */
static int overlays_load(saturn_t *s)
{
    overlays_free();
    g_ovl = calloc((size_t)fh_native_overlay_count + 1, sizeof *g_ovl);
    if (!g_ovl) return -1;
    g_ovl_lo = 0xFFFFFFFFu;
    g_ovl_hi = 0;
    for (int i = 0; i < fh_native_overlay_count; i++) {
        const fh_native_overlay_t *o = &fh_native_overlays[i];
        uint32_t lba, size;
        if ((o->addr & 0x0FF00000u) != 0x06000000u || disc_find(s->disc, o->file, &lba, &size) || size != o->size) continue;
        uint8_t *img = disc_load(s->disc, lba, size);
        if (!img) continue;
        if (disc_crc32(img, size) != o->crc) { free(img); continue; }   /* another disc: interpreter */
        ovl_rt_t *r = &g_ovl[g_novl];
        r->table = calloc(size / 2 + 1, sizeof *r->table);
        if (!r->table) { free(img); continue; }
        for (int k = 0; k < o->count; k++) {
            const uint32_t off = o->blocks[k].addr - o->addr;
            if (off < size) r->table[off >> 1] = &o->blocks[k];
        }
        r->o = o;
        r->image = img;
        g_novl++;
        if (o->addr < g_ovl_lo) g_ovl_lo = o->addr;
        if (o->addr + size > g_ovl_hi) g_ovl_hi = o->addr + size;
    }
    if (!g_novl) g_ovl_lo = g_ovl_hi = 0;
    g_sat = s;
    return 0;
}

const char *native_overlay_file(saturn_t *s, uint32_t pc)
{
    if (!g_ovl && overlays_load(s)) return NULL;
    if (pc - g_ovl_lo >= g_ovl_hi - g_ovl_lo) return NULL;
    for (int i = 0; i < g_novl; i++) {
        const ovl_rt_t *r = &g_ovl[i];
        if (pc - r->o->addr < r->o->size && !memcmp(&s->wram_hi[r->o->addr & 0xFFFFF], r->image, 4)) return r->o->file;
    }
    return NULL;
}

static void set_err(char *err, int errlen, const char *msg)
{
    if (err && errlen > 0) snprintf(err, (size_t)errlen, "%s", msg);
}

int native_attach(saturn_t *s, int mode, char *err, int errlen)
{
    if (mode == NATIVE_OFF) { native_detach(s); return 0; }
    if (fh_native_block_count == 0) {
        set_err(err, errlen, "no native code in this build (configure with -DFH_DISC=<your .cue> to generate it)");
        return -1;
    }
    uint32_t boot_crc = s->boot_image ? disc_crc32(s->boot_image, s->boot_size) : 0;
    int crc_ok = (boot_crc == fh_native_image_crc) ||
                 (fh_native_image_crc == DISC_BOOT_CRC32_USA && boot_crc == DISC_BOOT_CRC32_PTBR);
    if (!s->boot_image || s->boot_addr != fh_native_image_addr || s->boot_size != fh_native_image_size || !crc_ok) {
        set_err(err, errlen, "the native code was generated from a different boot program than this disc's");
        return -1;
    }
    free(g_table);
    g_table = calloc(s->boot_size / 2 + 1, sizeof *g_table);
    if (!g_table) { set_err(err, errlen, "out of memory"); return -1; }
    for (int i = 0; i < fh_native_block_count; i++) {
        uint32_t off = fh_native_blocks[i].addr - s->boot_addr;
        if (off < s->boot_size) g_table[off >> 1] = &fh_native_blocks[i];
    }
    if (overlays_load(s)) { set_err(err, errlen, "out of memory"); return -1; }
    g_sat = s;
    g_base = s->boot_addr;
    g_size = s->boot_size;
    g_mode = mode;
    native_new_generation();
    memset(&g_stats, 0, sizeof g_stats);
    /* both CPUs run the same program image: the slave's jobs are game code too */
    s->msh2.native_hook = native_hook;
    s->ssh2.native_hook = native_hook;
    return 0;
}

static void overlays_free(void)
{
    for (int i = 0; i < g_novl; i++) { free(g_ovl[i].table); free(g_ovl[i].image); }
    free(g_ovl);
    g_ovl = NULL;
    g_novl = g_ovl_last = 0;
    g_ovl_lo = g_ovl_hi = 0;
}

void native_detach(saturn_t *s)
{
    overlays_free();
    s->msh2.native_hook = NULL;
    s->ssh2.native_hook = NULL;
    free(g_table);
    g_table = NULL;
}

const native_stats_t *native_stats(void) { return &g_stats; }
