/* XenonHearth: the VDP2 picture renderer. Works on a snapshot, any range of lines, no globals:
 * several threads can each draw a part of the same picture. */
#ifndef XH_VDP2_DRAW_H
#define XH_VDP2_DRAW_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const uint8_t *vram, *cram;         /* 512 KB and 4 KB, as the Saturn stores them */
    const uint8_t *fb;                  /* VDP1 display framebuffer */
    const uint16_t (*regs)[0x90];       /* registers of each line */
    int width, height;                  /* picture size in pixels */
    int disp_width;                     /* TVMD width: window coordinates are hi-res units */
    int eight;                          /* VDP1 framebuffer holds bytes */
} vdp2_view_t;

/* Working memory of one thread. */
typedef struct {
    uint32_t px[6][704 + 16];
    uint8_t ratio[704 + 16];
    uint8_t mask[704 + 16];
    uint32_t pal[2048];                 /* colour RAM as 0x00RRGGBB, bit 31 = colour MSB */
    int pal_mode;
} vdp2_scratch_t;

/* Draws lines y0..y1-1. dst is the top left of the whole picture, pitch in pixels; pixels are
 * 0x00RRGGBB. */
void vdp2_draw_lines(const vdp2_view_t *w, vdp2_scratch_t *sc, int y0, int y1, uint32_t *dst, int pitch);

#ifdef __cplusplus
}
#endif
#endif
