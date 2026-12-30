/* XenonHearth: VDP2 registers, and the hand-over of each finished picture to the renderer in
 * vdp2_draw.c. Register behaviour is FireHearth's. */
#include "saturn.h"
#include "vdp2_draw.h"
#include "video_log.h"

#include <string.h>

void vdp2_reset(saturn_t *s)
{
    vdp2_t *v = &s->vdp2;
    memset(v->vram, 0, sizeof v->vram);
    memset(v->cram, 0, sizeof v->cram);
    memset(v->regs, 0, sizeof v->regs);
    memset(v->line_regs_valid, 0, sizeof v->line_regs_valid);
    v->disp_lines = 224;
    v->disp_width = 320;
    v->frame_w = 320;
    v->frame_h = 224;
}

static void update_mode(vdp2_t *v)
{
    uint16_t tvmd = v->regs[0];
    static const int widths[8] = {320, 352, 640, 704, 320, 352, 640, 704};
    static const int heights[4] = {224, 240, 256, 256};
    v->disp_width = widths[tvmd & 7];
    v->disp_lines = heights[(tvmd >> 4) & 3];
    if (v->disp_lines > 240) v->disp_lines = 240;      /* NTSC */
}

uint16_t vdp2_reg_read(saturn_t *s, uint32_t off)
{
    vdp2_t *v = &s->vdp2;
    off &= 0x1FE;
    switch (off) {
    case 0x004:                                         /* TVSTAT */
        return (uint16_t)((v->vblank ? 8 : 0) | (v->hblank ? 4 : 0) | (v->odd ? 2 : 0));
    case 0x008: return (uint16_t)(v->hblank ? v->disp_width : 0);
    case 0x00A: return (uint16_t)(v->line & 0x3FF);
    case 0x006: return 0;                               /* VRSIZE: 4 Mbit, version 0 */
    default: return off < 0x120 ? v->regs[off >> 1] : 0;
    }
}

void vdp2_reg_write(saturn_t *s, uint32_t off, uint16_t val)
{
    vdp2_t *v = &s->vdp2;
    off &= 0x1FE;
    if (off >= 0x120) return;
    if (off == 0x004 || off == 0x008 || off == 0x00A) return;
    v->regs[off >> 1] = val;
    if (off == 0x000) update_mode(v);
}

void vdp2_latch_line(saturn_t *s, int line)
{
    vdp2_t *v = &s->vdp2;
    if (line < 0 || line >= 256) return;
    memcpy(v->line_regs[line], v->regs, sizeof v->regs);
    v->line_regs_valid[line] = 1;
}

/* Where a picture goes when a host renders it on other threads (NULL: right here). */
void (*vdp2_present_hook)(saturn_t *s, const vdp2_view_t *view);

void vdp2_render_frame(saturn_t *s)
{
    vdp2_t *v = &s->vdp2;
    const vdp1_t *v1 = &s->vdp1;
    vdp2_view_t w;
    vlog_compose(s);
    w.vram = v->vram;
    w.cram = v->cram;
    w.fb = v1->fb[v1->draw_fb ^ 1];
    w.width = v->disp_width > 352 ? v->disp_width / 2 : v->disp_width;
    w.height = v->disp_lines;
    w.disp_width = v->disp_width;
    w.eight = v1->tvmr & 1;
    v->frame_w = w.width;
    v->frame_h = w.height;
    if (saturn_skip_video != 2) {
        for (int y = 0; y < w.height; y++)
            if (!v->line_regs_valid[y]) memcpy(v->line_regs[y], v->regs, sizeof v->regs);
        w.regs = (const uint16_t (*)[0x90])v->line_regs;
        vdp1_sync();
        if (vdp2_present_hook) vdp2_present_hook(s, &w);
        else {
            static vdp2_scratch_t sc;
            vdp2_draw_lines(&w, &sc, 0, w.height, v->frame, w.width);
        }
    }
    memset(v->line_regs_valid, 0, sizeof v->line_regs_valid);
}
