/* XenonHearth: VDP2 picture renderer, rewritten from FireHearth's software reference
 * (recomp/src/machine/vdp2.c) for the 360's in-order cores. The rules are the reference's, and
 * the output must stay bit-identical to it (tools/pc). What changed is the work per pixel:
 * registers are decoded once per line, cells are drawn eight dots at a time, colour RAM is
 * converted once per picture and pixels travel as one packed word. */
#include "vdp2_draw.h"
#include "xh_mem.h"

#include <string.h>

#define REG(r, off) ((r)[(off) >> 1])

enum { L_NBG0, L_NBG1, L_NBG2, L_NBG3, L_RBG0, L_SPR, L_COUNT };

/* Packed pixel: 0x00RRGGBB, priority in bits 24-26 (0 = transparent), then flags. */
#define PX_PRIO(p) (((p) >> 24) & 7)
#define PX_CC      0x08000000u          /* takes part in colour calculation */
#define PX_SHADOW  0x10000000u          /* sprite shadow */
#define PX_MSB     0x80000000u          /* palette entry MSB */
#define PX_RGB     0x00FFFFFFu

static inline uint16_t v16(const vdp2_view_t *w, uint32_t a) { return xh_ld16(&w->vram[a & 0x7FFFE]); }
static inline uint32_t v32(const vdp2_view_t *w, uint32_t a) { return (uint32_t)v16(w, a) << 16 | v16(w, a + 2); }

static inline uint32_t rgb555(uint32_t c) { return (c & 0x1F) << 19 | (c & 0x3E0) << 6 | (c & 0x7C00) >> 7; }

static void make_palette(const vdp2_view_t *w, vdp2_scratch_t *sc, int mode)
{
    if (mode == 2) {
        for (uint32_t i = 0; i < 1024; i++) {
            const uint32_t c = xh_ld32(&w->cram[i * 4]);
            sc->pal[i] = sc->pal[i + 1024] = (c & 0x80000000u) | (c & 0xFF) << 16 | (c & 0xFF00) | ((c >> 16) & 0xFF);
        }
    } else {
        for (uint32_t i = 0; i < 2048; i++) {
            const uint32_t c = xh_ld16(&w->cram[(mode == 1 ? i : i & 0x3FF) * 2]);
            sc->pal[i] = rgb555(c) | (c & 0x8000) << 16;
        }
    }
    sc->pal_mode = mode;
}

/* --------------------------------------------------------------- windows */

/* Marks the dots of a line a layer's windows hide. Returns 0 when nothing can be hidden. */
static int window_line(const vdp2_view_t *w, const uint16_t *r, int layer, int y, uint8_t *mask)
{
    static const uint8_t wctl_off[L_COUNT] = {0xD0, 0xD0, 0xD2, 0xD2, 0xD4, 0xD6};
    static const uint8_t shift[L_COUNT] = {0, 8, 0, 8, 0, 0};
    const int c = (REG(r, wctl_off[layer]) >> shift[layer]) & 0xFF;
    const int n = ((c >> 1) & 1) + ((c >> 3) & 1);
    int first = 1;
    if (!n) return 0;
    for (int i = 0; i < 2; i++) {
        if (!(c & (i ? 8 : 2))) continue;
        const int outside = (c & (i ? 4 : 1)) != 0;
        int sx = REG(r, 0xC0 + i * 8) & 0x3FF, ex = REG(r, 0xC4 + i * 8) & 0x3FF;
        const int sy = REG(r, 0xC2 + i * 8) & 0x1FF, ey = REG(r, 0xC6 + i * 8) & 0x1FF;
        const uint32_t lwta = (uint32_t)REG(r, 0xD8 + i * 4) << 16 | REG(r, 0xDA + i * 4);
        if (lwta & 0x80000000u) {
            const uint32_t a = (lwta & 0x7FFFF) * 2 + (uint32_t)y * 4;
            sx = v16(w, a) & 0x3FF;
            ex = v16(w, a + 2) & 0x3FF;
        }
        if (w->disp_width <= 352) { sx >>= 1; ex >>= 1; }
        if (y < sy || y > ey) { sx = 1; ex = 0; }
        for (int x = 0; x < w->width; x++) {
            const int in = (x >= sx && x <= ex) ^ outside;
            if (first) mask[x] = (uint8_t)in;
            else if (c & 0x80) mask[x] &= (uint8_t)in;
            else mask[x] |= (uint8_t)in;
        }
        first = 0;
    }
    return 1;
}

/* ------------------------------------------------------------ scroll planes */

typedef struct {
    int bitmap, colors, charsize, pn1word, cnsm, splt, spcn, sp_prio, sp_cc;
    int plsz, prio, opaque, bmsz, bmpal, bm_sprio, bm_scc, sfprmd, sfccmd;
    uint32_t caos, bmbase, map[4];
} plane_t;

static void plane_map(plane_t *c, int mapofs, uint16_t ab, uint16_t cd)
{
    const uint32_t page = c->pn1word ? (c->charsize ? 0x800 : 0x2000) : (c->charsize ? 0x1000 : 0x4000);
    const int mp[4] = { ab & 0x3F, (ab >> 8) & 0x3F, cd & 0x3F, (cd >> 8) & 0x3F };
    for (int i = 0; i < 4; i++) {
        uint32_t num = (uint32_t)(mapofs << 6 | mp[i]);
        if (c->plsz == 1) num &= ~1u;
        else if (c->plsz == 3) num &= ~3u;
        c->map[i] = (num * page) & 0x7FFFF;
    }
}

/* Returns 0 if the plane is off. */
static int nbg_config(const uint16_t *r, int n, plane_t *c)
{
    const uint16_t bgon = REG(r, 0x20);
    if (!((bgon >> n) & 1)) return 0;
    c->prio = ((n < 2 ? REG(r, 0xF8) : REG(r, 0xFA)) >> ((n & 1) * 8)) & 7;
    if (!c->prio) return 0;
    c->opaque = (bgon >> (8 + n)) & 1;
    const uint16_t a = REG(r, 0x28), b = REG(r, 0x2A);
    c->bitmap = c->bmsz = 0;
    switch (n) {
    case 0: c->colors = (a >> 4) & 7; c->bitmap = (a >> 1) & 1; c->bmsz = (a >> 2) & 3; c->charsize = a & 1; break;
    case 1: c->colors = (a >> 12) & 3; c->bitmap = (a >> 9) & 1; c->bmsz = (a >> 10) & 3; c->charsize = (a >> 8) & 1; break;
    case 2: c->colors = (b >> 1) & 1; c->charsize = b & 1; break;
    default: c->colors = (b >> 5) & 1; c->charsize = (b >> 4) & 1; break;
    }
    if (c->colors > 4) c->colors = 4;
    const uint16_t pn = REG(r, 0x30 + 2 * n);
    c->pn1word = (pn >> 15) & 1;
    c->cnsm = (pn >> 14) & 1;
    c->sp_prio = (pn >> 9) & 1;
    c->sp_cc = (pn >> 8) & 1;
    c->splt = (pn >> 5) & 7;
    c->spcn = pn & 0x1F;
    c->plsz = (REG(r, 0x3A) >> (2 * n)) & 3;
    const int mapofs = (REG(r, 0x3C) >> (4 * n)) & 7;
    c->caos = (uint32_t)((REG(r, 0xE4) >> (4 * n)) & 7) << 8;
    const int bm = (n < 2 ? REG(r, 0x2C) : REG(r, 0x2E)) >> ((n & 1) * 8);
    c->bmpal = bm & 7;
    c->bm_sprio = (bm >> 5) & 1;
    c->bm_scc = (bm >> 4) & 1;
    c->bmbase = (uint32_t)mapofs * 0x20000u;
    c->sfprmd = (REG(r, 0xEA) >> (2 * n)) & 3;
    c->sfccmd = (REG(r, 0xEE) >> (2 * n)) & 3;
    plane_map(c, mapofs, REG(r, 0x40 + 4 * n), REG(r, 0x42 + 4 * n));
    return 1;
}

/* Priority and colour calculation bits for a character (or a bitmap). */
static inline uint32_t px_flags(const plane_t *c, int sprio, int scc)
{
    const int prio = c->sfprmd == 1 ? (c->prio & ~1) | sprio : c->prio;
    return (uint32_t)prio << 24 | ((c->sfccmd == 1 ? scc : c->sfccmd != 3) ? PX_CC : 0);
}

/* One dot value to a pixel, 0 when transparent. */
static inline uint32_t dot_px(const plane_t *c, const uint32_t *pal, uint32_t dot, uint32_t base, uint32_t flags)
{
    uint32_t p;
    switch (c->colors) {
    case 0: case 1:
        if (!dot && !c->opaque) return 0;
        p = pal[(base | dot) & 0x7FF];
        break;
    case 2:
        if (!(dot & 0x7FF) && !c->opaque) return 0;
        p = pal[((dot & 0x7FF) + c->caos) & 0x7FF];
        break;
    case 3:
        if (!(dot & 0x8000) && !c->opaque) return 0;
        p = rgb555(dot) | PX_MSB;
        break;
    default:
        if (!(dot & 0x80000000u) && !c->opaque) return 0;
        p = (dot & 0xFF) << 16 | (dot & 0xFF00) | ((dot >> 16) & 0xFF) | PX_MSB;
        break;
    }
    if (c->sfccmd == 3 && (p & PX_MSB)) flags |= PX_CC;
    return (p & PX_RGB) | flags;
}

/* A character of a cell plane at plane coordinates (px, py): where its row of dots is. */
typedef struct { uint32_t row, base, flags; int hf; } cell_t;

static inline void find_cell(const vdp2_view_t *w, const plane_t *c, uint32_t px, uint32_t py, cell_t *o)
{
    static const uint8_t cell_shift[5] = {5, 6, 7, 7, 8};       /* bytes per 8x8 cell */
    const uint32_t pw = 9 + (uint32_t)(c->plsz & 1), ph = 9 + (uint32_t)(c->plsz >> 1 & 1);
    const uint32_t cs = c->charsize ? 4 : 3;
    px &= (2u << pw) - 1;
    py &= (2u << ph) - 1;
    const uint32_t plane = (py >> ph) * 2 + (px >> pw);
    const uint32_t page = (((py >> 9) & (uint32_t)(c->plsz >> 1 & 1)) << (c->plsz & 1)) + ((px >> 9) & (uint32_t)(c->plsz & 1));
    px &= 511; py &= 511;
    const uint32_t rowsh = 9 - cs, pns = c->pn1word ? 1 : 2;
    const uint32_t pa = c->map[plane] + (page << (2 * rowsh + pns)) + ((((py >> cs) << rowsh) + (px >> cs)) << pns);
    uint32_t chr, pal;
    int hf, vf, sprio, scc;
    if (!c->pn1word) {
        const uint32_t d1 = v16(w, pa);
        chr = v16(w, pa + 2) & 0x7FFF;
        hf = (d1 >> 14) & 1; vf = (int)(d1 >> 15);
        pal = d1 & 0x7F;
        sprio = (d1 >> 13) & 1; scc = (d1 >> 12) & 1;
    } else {
        const uint32_t d = v16(w, pa), sp = (uint32_t)c->spcn;
        pal = c->colors == 0 ? (d >> 12) | (uint32_t)c->splt << 4 : ((d >> 12) & 7) << 4;
        if (!c->cnsm) {
            hf = (d >> 10) & 1; vf = (d >> 11) & 1;
            chr = !c->charsize ? (d & 0x3FF) | sp << 10 : (d & 0x3FF) << 2 | (sp & 3) | (sp & 0x1C) << 10;
        } else {
            hf = vf = 0;
            chr = !c->charsize ? (d & 0xFFF) | (sp & 0x1C) << 10 : (d & 0xFFF) << 2 | (sp & 3) | (sp & 0x10) << 10;
        }
        sprio = c->sp_prio; scc = c->sp_cc;
    }
    const uint32_t csz = 1u << cs, sh = cell_shift[c->colors];
    uint32_t dx = px & (csz - 1), dy = py & (csz - 1);
    if (hf) dx = csz - 1 - dx;
    if (vf) dy = csz - 1 - dy;
    uint32_t ca = chr * 0x20;
    if (cs == 4) ca += ((dy >> 3) * 2 + (dx >> 3)) << sh;
    o->row = ca + ((dy & 7) << (sh - 3));
    /* palette start; the colour RAM offset is added, which cannot carry into the dot bits */
    o->base = c->colors == 0 ? (pal << 4) + c->caos : ((pal & 0x70) << 4) + c->caos;
    o->flags = px_flags(c, sprio, scc);
    o->hf = hf;
}

static inline uint32_t row_dot(const vdp2_view_t *w, const plane_t *c, uint32_t row, uint32_t i)
{
    switch (c->colors) {
    case 0: { const uint8_t b = w->vram[(row + i / 2) & 0x7FFFF]; return (i & 1) ? b & 0xFu : b >> 4; }
    case 1: return w->vram[(row + i) & 0x7FFFF];
    case 4: return v32(w, row + i * 4);
    default: return v16(w, row + i * 2);
    }
}

/* Unzoomed cell plane: whole cells, left to right. */
static void cells_line(const vdp2_view_t *w, const plane_t *c, const uint32_t *pal, uint32_t px, uint32_t py, uint32_t *out)
{
    int x = -(int)(px & 7);
    const uint32_t opaque = c->opaque ? ~0u : 0;
    px &= ~7u;
    for (; x < w->width; x += 8, px += 8) {
        cell_t e;
        find_cell(w, c, px, py, &e);
        uint32_t *d = out + x;          /* px[] has slack on both sides */
        const uint32_t flip = e.hf ? 7 : 0;
        if (c->colors == 0) {
            uint32_t bits = xh_ld32(&w->vram[e.row & 0x7FFFC]);
            if (!bits && !c->opaque) { memset(d, 0, 32); continue; }
            if (c->sfccmd != 3) {
                const uint32_t *pp = &pal[e.base & 0x7F0];
                for (uint32_t i = 0; i < 8; i++, bits <<= 4) {
                    const uint32_t dot = bits >> 28;
                    /* all ones unless the dot is transparent: a branch here would be guessed wrong too often */
                    d[i ^ flip] = ((pp[dot] & PX_RGB) | e.flags) & ((0u - ((dot + 15) >> 4)) | opaque);
                }
                continue;
            }
        } else if (c->colors == 1) {
            const uint8_t *s = &w->vram[e.row & 0x7FFF8];
            if (!(xh_ld32(s) | xh_ld32(s + 4)) && !c->opaque) { memset(d, 0, 32); continue; }
            if (c->sfccmd != 3) {
                const uint32_t *pp = &pal[e.base & 0x700];
                for (uint32_t i = 0; i < 8; i++) {
                    const uint32_t dot = s[i];
                    d[i ^ flip] = ((pp[dot] & PX_RGB) | e.flags) & ((0u - ((dot + 255) >> 8)) | opaque);
                }
                continue;
            }
        }
        for (uint32_t i = 0; i < 8; i++) d[i ^ flip] = dot_px(c, pal, row_dot(w, c, e.row, i), e.base, e.flags);
    }
}

static inline uint32_t cell_px(const vdp2_view_t *w, const plane_t *c, const uint32_t *pal, uint32_t px, uint32_t py)
{
    cell_t e;
    find_cell(w, c, px, py, &e);
    return dot_px(c, pal, row_dot(w, c, e.row, (px & 7) ^ (e.hf ? 7u : 0u)), e.base, e.flags);
}

static inline uint32_t bitmap_px(const vdp2_view_t *w, const plane_t *c, const uint32_t *pal, uint32_t px, uint32_t py, uint32_t flags)
{
    const uint32_t wsh = c->bmsz & 2 ? 10 : 9, hm = c->bmsz & 1 ? 511 : 255;
    const uint32_t i = ((py & hm) << wsh) + (px & ((1u << wsh) - 1));
    /* 16 colours: palette number * 256, 256 colours: the same (as in the reference) */
    return dot_px(c, pal, row_dot(w, c, c->bmbase, i), ((uint32_t)c->bmpal << 8) + c->caos, flags);
}

/* Returns 0 if the plane has nothing on this line. */
static int nbg_line(const vdp2_view_t *w, vdp2_scratch_t *sc, const uint16_t *r, int n, int y)
{
    plane_t c;
    uint32_t *out = sc->px[n] + 8;
    int64_t sx, sy, dx = 0x10000, dy = 0x10000;
    if (!nbg_config(r, n, &c)) return 0;
    if (n < 2) {
        const uint32_t b = n ? 0x80 : 0x70;
        int row_given = 0;
        sx = (int64_t)(REG(r, b) & 0x7FF) << 16 | (REG(r, b + 2) & 0xFF00);
        sy = (int64_t)(REG(r, b + 4) & 0x7FF) << 16 | (REG(r, b + 6) & 0xFF00);
        dx = (int64_t)(REG(r, b + 8) & 7) << 16 | (REG(r, b + 10) & 0xFF00);
        dy = (int64_t)(REG(r, b + 12) & 7) << 16 | (REG(r, b + 14) & 0xFF00);
        if (!dx) dx = 0x10000;
        if (!dy) dy = 0x10000;
        const int sl = REG(r, 0x9A) >> (n * 8);
        if (sl & 0x0E) {                                /* line scroll table */
            const uint32_t entry = (uint32_t)((sl >> 1 & 1) + (sl >> 2 & 1) + (sl >> 3 & 1));
            uint32_t a = (((uint32_t)REG(r, 0xA0 + n * 4) << 16 | REG(r, 0xA2 + n * 4)) & 0x7FFFE) * 2;
            a += ((uint32_t)y >> ((sl >> 4) & 3)) * entry * 4;
            if (sl & 2) { sx = (int64_t)((v32(w, a) >> 8) & 0x7FFFF) << 8; a += 4; }
            if (sl & 4) { sy = (int64_t)((v32(w, a) >> 8) & 0x7FFFF) << 8; a += 4; row_given = 1; }
            if (sl & 8) { dx = (int64_t)((v32(w, a) >> 8) & 0x7FF) << 8; if (!dx) dx = 0x10000; }
        }
        if (!row_given) sy += (int64_t)y * dy;
    } else {
        const uint32_t b = n == 2 ? 0x90 : 0x94;
        sx = (int64_t)(REG(r, b) & 0x7FF) << 16;
        sy = ((int64_t)(REG(r, b + 2) & 0x7FF) + y) << 16;
    }
    const uint32_t py = (uint32_t)(sy >> 16);
    if (c.bitmap) {
        const uint32_t f = px_flags(&c, c.bm_sprio, c.bm_scc);
        uint32_t fx = (uint32_t)(sx & 0xFFFF), px = (uint32_t)(sx >> 16);
        const uint32_t di = (uint32_t)(dx >> 16), df = (uint32_t)(dx & 0xFFFF);
        for (int x = 0; x < w->width; x++) {
            out[x] = bitmap_px(w, &c, sc->pal, px, py, f);
            fx += df; px += di + (fx >> 16); fx &= 0xFFFF;
        }
    } else if (dx == 0x10000) cells_line(w, &c, sc->pal, (uint32_t)(sx >> 16), py, out);
    else for (int x = 0; x < w->width; x++) out[x] = cell_px(w, &c, sc->pal, (uint32_t)((sx + (int64_t)x * dx) >> 16), py);
    if (window_line(w, r, n, y, sc->mask))
        for (int x = 0; x < w->width; x++) if (sc->mask[x]) out[x] = 0;
    return 1;
}

/* ------------------------------------------------------------ rotation plane */

static int rbg0_line(const vdp2_view_t *w, vdp2_scratch_t *sc, const uint16_t *r, int y)
{
    uint32_t *out = sc->px[L_RBG0] + 8;
    plane_t c;
    if (!(REG(r, 0x20) & 0x10)) return 0;
    memset(&c, 0, sizeof c);
    c.prio = REG(r, 0xFC) & 7;
    if (!c.prio) return 0;
    const uint32_t rpta = (((uint32_t)REG(r, 0xBC) << 16 | REG(r, 0xBE)) & 0x7FFFE) * 2;
#define FX(a) ((int64_t)(int32_t)(v32(w, rpta + (a)) << 6) >> 6)
#define I14(a) ((int16_t)(v16(w, rpta + (a)) << 2) >> 2)
    const int64_t Xst = FX(0x00), Yst = FX(0x04), Zst = FX(0x08), dXst = FX(0x0C), dYst = FX(0x10), dX = FX(0x14), dY = FX(0x18);
    const int64_t A = FX(0x1C), B = FX(0x20), C = FX(0x24), D = FX(0x28), E = FX(0x2C), F = FX(0x30);
    const int64_t Px = I14(0x34), Py = I14(0x36), Pz = I14(0x38), Cx = I14(0x3C), Cy = I14(0x3E), Cz = I14(0x40);
    const int64_t Mx = FX(0x44), My = FX(0x48);
    int64_t kx = FX(0x4C), ky = FX(0x50);
#undef FX
#undef I14
    const uint16_t ch = REG(r, 0x2A), pn = REG(r, 0x38);
    c.colors = (ch >> 12) & 7; c.bitmap = (ch >> 9) & 1; c.bmsz = (ch >> 10) & 1; c.charsize = (ch >> 8) & 1;
    if (c.colors > 4) c.colors = 4;
    c.pn1word = (pn >> 15) & 1; c.cnsm = (pn >> 14) & 1; c.sp_prio = (pn >> 9) & 1; c.sp_cc = (pn >> 8) & 1;
    c.splt = (pn >> 5) & 7; c.spcn = pn & 0x1F;
    c.plsz = (REG(r, 0x3A) >> 8) & 3;
    c.caos = (uint32_t)(REG(r, 0xE6) & 7) << 8;
    c.opaque = (REG(r, 0x20) >> 12) & 1;
    c.bmbase = (uint32_t)(REG(r, 0x3E) & 7) * 0x20000u;
    c.sfprmd = (REG(r, 0xEA) >> 8) & 3;
    c.sfccmd = (REG(r, 0xEE) >> 8) & 3;
    plane_map(&c, REG(r, 0x3E) & 7, REG(r, 0x50), REG(r, 0x52));
    const int64_t X0 = Xst + dXst * y - (Px << 10), Y0 = Yst + dYst * y - (Py << 10), Z0 = Zst - (Pz << 10);
    const int64_t xsp = (A * X0 + B * Y0 + C * Z0) >> 16, ysp = (D * X0 + E * Y0 + F * Z0) >> 16;
    const int64_t dxp = (A * dX + B * dY) >> 16, dyp = (D * dX + E * dY) >> 16;
    const int64_t PX = (Px - Cx) * 1024, PY = (Py - Cy) * 1024, PZ = (Pz - Cz) * 1024;
    const int64_t xp = ((A * PX + B * PY + C * PZ) >> 16) + Cx * 1024 + Mx;
    const int64_t yp = ((D * PX + E * PY + F * PZ) >> 16) + Cy * 1024 + My;
    if (!kx) kx = 1 << 16;
    if (!ky) ky = 1 << 16;
    const uint32_t bf = px_flags(&c, 0, 0);
    int64_t kX = kx * xsp, kY = ky * ysp;
    const int64_t sX = kx * dxp, sY = ky * dyp;
    for (int x = 0; x < w->width; x++, kX += sX, kY += sY) {
        const uint32_t px = (uint32_t)(((kX >> 16) + xp) >> 10), py = (uint32_t)(((kY >> 16) + yp) >> 10);
        out[x] = c.bitmap ? bitmap_px(w, &c, sc->pal, px, py, bf) : cell_px(w, &c, sc->pal, px, py);
    }
    if (window_line(w, r, L_RBG0, y, sc->mask))
        for (int x = 0; x < w->width; x++) if (sc->mask[x]) out[x] = 0;
    return 1;
}

/* ------------------------------------------------------------ sprites */

/* Sprite pixel layouts by SPCTL type: priority and ratio fields, colour bits, shadow bit. */
static const struct { uint8_t ps, pm, cs, cm; uint16_t dc; uint8_t sd; } kSprite[16] = {
    {14, 3, 11, 7, 0x7FF, 0}, {13, 7, 11, 3, 0x7FF, 0}, {14, 1, 11, 7, 0x7FF, 1}, {13, 3, 11, 3, 0x7FF, 1},
    {13, 3, 10, 7, 0x3FF, 1}, {12, 7, 11, 1, 0x7FF, 1}, {12, 7, 10, 3, 0x3FF, 1}, {12, 7, 9, 7, 0x1FF, 1},
    {7, 1, 0, 0, 0x7F, 0}, {7, 1, 6, 1, 0x3F, 0}, {6, 3, 0, 0, 0x3F, 0}, {0, 0, 6, 3, 0x3F, 0},
    {7, 1, 0, 0, 0xFF, 0}, {7, 1, 6, 1, 0xFF, 0}, {6, 3, 0, 0, 0xFF, 0}, {0, 0, 6, 3, 0xFF, 0},
};

static int sprite_line(const vdp2_view_t *w, vdp2_scratch_t *sc, const uint16_t *r, int y)
{
    uint32_t *out = sc->px[L_SPR] + 8, any = 0;
    uint8_t *ratio = sc->ratio + 8;
    const int spctl = REG(r, 0xE0), type = spctl & 0xF, rgb_ok = (spctl >> 5) & 1 && !w->eight;
    const uint32_t caos = (uint32_t)((REG(r, 0xE6) >> 4) & 7) << 8;
    const int ccen = (REG(r, 0xEC) >> 6) & 1, cccs = (spctl >> 12) & 3, ccn = (spctl >> 8) & 7;
    const uint8_t *row = w->fb + (size_t)y * 1024;
    uint32_t pf[8];                     /* priority and colour calculation by priority field */
    uint8_t rat[8];
    if (y >= 256) return 0;
    for (int i = 0; i < 8; i++) {
        const int p = (REG(r, 0xF0 + (i >> 1) * 2) >> ((i & 1) * 8)) & 7;
        const int ok = cccs == 0 ? p <= ccn : cccs == 1 ? p == ccn : cccs == 2 ? p >= ccn : 0;
        pf[i] = p ? (uint32_t)p << 24 | (ccen && ok ? PX_CC : 0) : 0;
        rat[i] = (uint8_t)((REG(r, 0x100 + (i >> 1) * 2) >> ((i & 1) * 8)) & 0x1F);
    }
    const uint32_t msb_cc = ccen && cccs == 3 ? PX_CC : 0;
    const uint32_t ps = kSprite[type].ps, pm = kSprite[type].pm, cs = kSprite[type].cs, cm = kSprite[type].cm;
    const uint32_t dcm = kSprite[type].dc, sdm = kSprite[type].sd ? 0x8000 : 0;
    for (int x = 0; x < w->width; x++) {
        uint32_t pix;
        if (w->eight) pix = row[x];
        else {
            if (!(x & 1) && !xh_ld32(row + x * 2)) { out[x] = out[x + 1] = 0; x++; continue; }
            pix = xh_ld16(row + x * 2);
        }
        out[x] = 0;
        if (!pix) continue;
        uint32_t p, pr = 0, cc = 0;
        if (rgb_ok && (pix & 0x8000)) p = rgb555(pix) | PX_MSB;
        else {
            const uint32_t dc = pix & dcm;
            uint32_t sh = 0;
            pr = (pix >> ps) & pm;
            cc = (pix >> cs) & cm;
            if ((pix & sdm) && (dc == 0x7FE || dc == 0x3FE || dc == 0x1FE)) sh = PX_SHADOW;
            else if (!dc) continue;
            p = (sc->pal[(dc + caos) & 0x7FF] & (PX_RGB | PX_MSB)) | sh;
        }
        const uint32_t f = pf[pr];
        if (!f) continue;
        if (p & PX_MSB) p |= msb_cc;
        out[x] = (p & ~PX_MSB) | f;
        ratio[x] = rat[cc];
        any = 1;
    }
    if (any && window_line(w, r, L_SPR, y, sc->mask))
        for (int x = 0; x < w->width; x++) if (sc->mask[x]) out[x] = 0;
    return any != 0;
}

/* ------------------------------------------------------------ compose */

typedef struct { int on, r, g, b; } coffs_t;

static inline uint32_t clamp8(int v) { return v < 0 ? 0 : v > 255 ? 255 : (uint32_t)v; }

static inline uint32_t offset_px(const coffs_t *o, uint32_t p)
{
    if (!o->on) return p & PX_RGB;
    return clamp8((int)((p >> 16) & 0xFF) + o->r) << 16 | clamp8((int)((p >> 8) & 0xFF) + o->g) << 8 | clamp8((int)(p & 0xFF) + o->b);
}

static inline uint32_t blend(uint32_t a, uint32_t b, uint32_t ratio, int add)
{
    if (add) {
        /* per-byte saturating add */
        const uint32_t s = (a & 0xFF00FF) + (b & 0xFF00FF), g = (a & 0xFF00) + (b & 0xFF00);
        const uint32_t so = s & 0x1000100, go = g & 0x10000;
        return ((s | (so - (so >> 8))) & 0xFF00FF) | ((g | (go - (go >> 8))) & 0xFF00);
    }
    const uint32_t rb = ((a & 0xFF00FF) * (32 - ratio) + (b & 0xFF00FF) * ratio) >> 5;
    const uint32_t g = ((a & 0xFF00) * (32 - ratio) + (b & 0xFF00) * ratio) >> 5;
    return (rb & 0xFF00FF) | (g & 0xFF00);
}

void vdp2_draw_lines(const vdp2_view_t *w, vdp2_scratch_t *sc, int y0, int y1, uint32_t *dst0, int pitch)
{
    static const uint8_t order[L_COUNT] = {L_SPR, L_RBG0, L_NBG0, L_NBG1, L_NBG2, L_NBG3};
    static const uint8_t bit[L_COUNT + 1] = {0, 1, 2, 3, 4, 6, 5};      /* CLOFEN / CCCTL bits; last: back */
    const int width = w->width;
    sc->pal_mode = -1;
    for (int y = y0; y < y1; y++) {
        const uint16_t *r = w->regs[y];
        uint32_t *dst = dst0 + (size_t)y * (size_t)pitch;
        if (!(REG(r, 0x00) & 0x8000)) { memset(dst, 0, (size_t)width * 4); continue; }
        const int pm = (REG(r, 0x0E) >> 12) & 3;
        if (pm != sc->pal_mode) make_palette(w, sc, pm);

        const uint32_t bkta = (((uint32_t)REG(r, 0xAC) << 16 | REG(r, 0xAE)) & 0x7FFFF) * 2;
        const uint32_t back = rgb555(v16(w, (REG(r, 0xAC) & 0x8000) ? bkta + (uint32_t)y * 2 : bkta));

        coffs_t off[L_COUNT + 1];
        const int en = REG(r, 0x110), sel = REG(r, 0x112);
        for (int l = 0; l <= L_COUNT; l++) {
            const uint32_t b = (sel >> bit[l]) & 1 ? 0x11A : 0x114;
            off[l].on = (en >> bit[l]) & 1;
            off[l].r = (int16_t)(REG(r, b) << 7) >> 7;
            off[l].g = (int16_t)(REG(r, b + 2) << 7) >> 7;
            off[l].b = (int16_t)(REG(r, b + 4) << 7) >> 7;
        }
        const uint32_t ccctl = REG(r, 0xEC);
        const int add = (ccctl >> 8) & 1;
        const uint32_t ratio[L_COUNT] = { REG(r, 0x108) & 0x1Fu, (REG(r, 0x108) >> 8) & 0x1Fu, REG(r, 0x10A) & 0x1Fu,
                                          (REG(r, 0x10A) >> 8) & 0x1Fu, REG(r, 0x10C) & 0x1Fu, 0 };

        /* the layers with something on this line, in tie-break order */
        const uint32_t *lp[L_COUNT];
        uint8_t lid[L_COUNT];
        int nl = 0, spr = 0;
        for (int k = 0; k < L_COUNT; k++) {
            const int l = order[k];
            const int on = l == L_SPR ? sprite_line(w, sc, r, y) : l == L_RBG0 ? rbg0_line(w, sc, r, y) : nbg_line(w, sc, r, l, y);
            if (!on) continue;
            if (l == L_SPR) spr = 1;
            lp[nl] = sc->px[l] + 8;
            lid[nl++] = (uint8_t)l;
        }
        const uint32_t back_px = offset_px(&off[L_COUNT], back);
        for (int x = 0; x < width; x++) {
            uint32_t top = 0, second = 0;
            int tl = 0, sl = 0, k = 0, shadow = 0;
            if (spr) {
                const uint32_t p = lp[0][x];
                if (p & PX_SHADOW) shadow = 1; else top = p;
                k = 1;
            }
            for (; k < nl; k++) {
                const uint32_t p = lp[k][x], pr = p & 0x07000000;
                if (pr > (top & 0x07000000)) { second = top; sl = tl; top = p; tl = k; }
                else if (pr > (second & 0x07000000)) { second = p; sl = k; }
            }
            if (!(top & 0x07000000)) { dst[x] = back_px; continue; }
            const int l = lid[tl];
            uint32_t col = offset_px(&off[l], top);
            if ((top & PX_CC) && (l == L_SPR || (ccctl >> bit[l]) & 1)) {
                const uint32_t under = second & 0x07000000 ? offset_px(&off[lid[sl]], second) : back;
                col = blend(col, under, l == L_SPR ? sc->ratio[x + 8] : ratio[l], add);
            }
            if (shadow && l != L_SPR) col = (col >> 1) & 0x7F7F7F;
            dst[x] = col;
        }
    }
}
