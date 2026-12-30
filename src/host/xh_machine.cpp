/* XenonHearth: runs the Saturn. Hardware threads (two share each core):
 *
 *   0  main: menus, Direct3D
 *   1  sound: 68000, SCSP and its effects (core/scsp.c)
 *   2  the machine: both SH-2s, SCU, CD block, one frame at a time. Its core is left to it.
 *   3  storage and disc read-ahead, nearly always asleep; helps drawing when it falls behind
 *   4  picture drawing (VDP2)
 *   5  sprites (VDP1), then picture drawing
 *
 * The machine follows the sound: it runs a frame whenever less than a few frames of audio wait to
 * be played. That keeps it at the Saturn's speed on any display mode, and never lets sound break
 * up while there is time to spare. */
#include "xh_host.h"
#include "vdp2_draw.h"
extern "C" {
#include "xh_worker.h"
}
#include <string.h>
#include <stdio.h>

extern "C" void (*vdp2_present_hook)(saturn_t *s, const vdp2_view_t *view);

#define SLOTS 4
#define DRAWERS 3
#define STRIP 16                    /* lines a drawer takes at a time */
#define AUDIO_AHEAD 5               /* frames of sound to keep waiting, about 83 ms */

/* XH_AUTOTEST: a build for emulators and debugging. Plays FireHearth's gameplay_inputs.txt from
 * power-on as fast as it can and logs checksums of pictures and sound; tools/pc/fhrun --crc prints
 * the same ones on a PC. */
#ifdef XH_AUTOTEST
#define AUTOTEST 1
static uint16_t autotest_pad(int f)
{
    if ((f >= 2300 && f <= 2310) || (f >= 3005 && f <= 3015)) return (uint16_t)~0x0800;
    if (f >= 3100 && f <= 6706) return (f - 3100) % 90 <= 6 ? (uint16_t)~0x0400 : 0xFFFF;
    if (f >= 6800 && f <= 6950) return (uint16_t)~0x2000;
    if (f >= 7000 && f <= 7150) return (uint16_t)~0x4000;
    if (f >= 7200 && f <= 7350) return (uint16_t)~0x1000;
    if (f >= 7400 && f <= 7550) return (uint16_t)~0x8000;
    return 0xFFFF;
}
#else
#define AUTOTEST 0
#endif

enum { SLOT_FREE, SLOT_FILL, SLOT_DRAW, SLOT_READY, SLOT_SHOWN };

struct slot_t {
    volatile LONG state;
    int strips, next, done;             /* all under s_cs */
    vdp2_view_t v;
    uint8_t *vram, *fb;
    uint8_t cram[0x1000];
    uint16_t regs[256][0x90];
    uint32_t *px;
    LARGE_INTEGER t0;
    int frame, serial;
};

static slot_t s_slot[SLOTS];
static CRITICAL_SECTION s_cs;
static int s_ready = -1, s_shown = -1;
static HANDLE s_work[DRAWERS];

static volatile LONG s_state = MACHINE_LOADING, s_run, s_stopped = 1, s_restart;
static volatile LONG s_pad = 0xFFFF;
static volatile LONG s_ach;
static char s_error[256];
static machine_perf_t s_perf;
static double s_tick_ms;

/* ---------------------------------------------------------------- pictures */

/* Pictures are drawn in strips, handed out one by one. A picture is done when its strips are, no
 * matter who drew them: a drawer that gets no processor time must not hold anything up. */

/* The next strip to draw: its slot, or -1. Drawer 2 shares the machine's core, so it only helps
 * when a second picture is already waiting. */
static int take_strip(int me, int *strip)
{
    int n = -1, waiting = 0;
    EnterCriticalSection(&s_cs);
    for (int i = 0; i < SLOTS; i++) {
        const slot_t *s = &s_slot[i];
        if (s->state != SLOT_DRAW) continue;
        waiting++;
        if (s->next < s->strips && (n < 0 || s->serial < s_slot[n].serial)) n = i;
    }
    if (me == 2 && waiting < 2) n = -1;
    if (n >= 0) *strip = s_slot[n].next++;
    LeaveCriticalSection(&s_cs);
    return n;
}

static void strip_done(slot_t *s)
{
    EnterCriticalSection(&s_cs);
    if (++s->done == s->strips) {
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
#ifdef XH_AUTOTEST
        if (s->frame % 50 == 0) xh_log("PIC %d %08x\n", s->frame, (unsigned)disc_crc32(s->px, (size_t)s->v.width * s->v.height * 4));
#endif
        s_perf.draw_ms = (float)((double)(t.QuadPart - s->t0.QuadPart) * s_tick_ms);
        if (s_ready >= 0 && s_slot[s_ready].serial > s->serial) { s->state = SLOT_FREE; s_perf.dropped++; }
        else {
            if (s_ready >= 0) { s_slot[s_ready].state = SLOT_FREE; s_perf.dropped++; }
            s->state = SLOT_READY;
            s_ready = (int)(s - s_slot);
        }
    }
    LeaveCriticalSection(&s_cs);
}

static DWORD WINAPI draw_thread(void *arg)
{
    const int me = (int)(intptr_t)arg;
    vdp2_scratch_t *sc = (vdp2_scratch_t *)malloc(sizeof *sc);
#ifdef XH_STARVE                        /* test: this drawer never gets to run */
    if (me == XH_STARVE) Sleep(INFINITE);
#endif
    for (;;) {
        int k;
        const int n = take_strip(me, &k);
        if (n < 0) { WaitForSingleObject(s_work[me], INFINITE); continue; }
        slot_t *s = &s_slot[n];
        const int h = s->v.height, y = k * STRIP;
        vdp2_draw_lines(&s->v, sc, y, y + STRIP < h ? y + STRIP : h, s->px, s->v.width);
        strip_done(s);
    }
}

/* Called by the machine at the end of the picture. Never waits: when drawing is behind, a picture
 * is left out, and the game and its sound go on. */
static void present(saturn_t *m, const vdp2_view_t *view)
{
    int n;
    for (;;) {
        int idle = 0, oldest = -1;
        n = -1;
        EnterCriticalSection(&s_cs);
        for (int i = 0; i < SLOTS; i++) {
            const slot_t *s = &s_slot[i];
            if (s->state == SLOT_FREE) n = i;
            else if (s->state == SLOT_DRAW && !s->next) { idle++; if (oldest < 0 || s->serial < s_slot[oldest].serial) oldest = i; }
        }
        if (!AUTOTEST && idle >= 2) { s_slot[oldest].state = SLOT_FREE; s_perf.dropped++; if (n < 0) n = oldest; }
        if (n >= 0) s_slot[n].state = SLOT_FILL;
        LeaveCriticalSection(&s_cs);
        if (n >= 0 || !AUTOTEST) break;
        Sleep(1);
    }
    if (n < 0) { s_perf.dropped++; return; }
    slot_t *s = &s_slot[n];
    QueryPerformanceCounter(&s->t0);
    const uint8_t mine = (uint8_t)(1 << n);             /* only what changed since this slot's last copy */
    for (int p = 0, q; p < 128; p = q + 1) {
        for (q = p; q < 128 && (sat_v2_dirty[q] & mine); q++) sat_v2_dirty[q] &= (uint8_t)~mine;
        if (q > p) XMemCpy(s->vram + p * 4096, view->vram + p * 4096, (size_t)(q - p) * 4096);
    }
    XMemCpy(s->fb, view->fb, (size_t)(view->height < 256 ? view->height : 256) * 1024);
    memcpy(s->cram, view->cram, sizeof s->cram);
    XMemCpy(s->regs, view->regs, (size_t)view->height * sizeof s->regs[0]);
    s->frame = (int)m->frame_count;
    s->v = *view;
    s->v.vram = s->vram;
    s->v.fb = s->fb;
    s->v.cram = s->cram;
    s->v.regs = (const uint16_t (*)[0x90])s->regs;
    static int serial;
    EnterCriticalSection(&s_cs);
    s->serial = ++serial;
    s->next = s->done = 0;
    s->strips = (s->v.height + STRIP - 1) / STRIP;
    s->state = SLOT_DRAW;
    LeaveCriticalSection(&s_cs);
    for (int d = 0; d < DRAWERS; d++) SetEvent(s_work[d]);
}

const uint32_t *machine_picture(int *w, int *h)
{
    const uint32_t *px = NULL;
    EnterCriticalSection(&s_cs);
    if (s_ready >= 0 && s_shown < 0) {
        s_shown = s_ready;
        s_ready = -1;
        s_slot[s_shown].state = SLOT_SHOWN;
        px = s_slot[s_shown].px;
        *w = s_slot[s_shown].v.width;
        *h = s_slot[s_shown].v.height;
    }
    LeaveCriticalSection(&s_cs);
    return px;
}

void machine_picture_done()
{
    EnterCriticalSection(&s_cs);
    if (s_shown >= 0) { s_slot[s_shown].state = SLOT_FREE; s_shown = -1; }
    LeaveCriticalSection(&s_cs);
}

/* ---------------------------------------------------------------- the machine's helpers */

extern "C" void xh_copy(void *dst, const void *src, size_t n) { XMemCpy(dst, src, n); }

struct worker_t {
    HANDLE wake;
    void (*fn)(void);
    volatile LONG kicks, asleep;
    volatile LONG busy;                 /* time at work since the last look, in counter ticks */
};
static worker_t s_worker[XH_WORKERS];

static DWORD WINAPI worker_thread(void *arg)
{
    worker_t *w = (worker_t *)arg;
    LONG seen = 0;
    for (;;) {
        /* work comes every few microseconds while the machine runs: look around before sleeping */
        const int patience = w == &s_worker[XH_WORK_SOUND] ? 20000 : 200;
        for (int spin = 0; w->kicks == seen && spin < patience; spin++) YieldProcessor();
        if (w->kicks == seen) {
            w->asleep = 1;
            __sync();
            if (w->kicks == seen) WaitForSingleObject(w->wake, INFINITE);
            w->asleep = 0;
            continue;
        }
        seen = w->kicks;
        __lwsync();
        LARGE_INTEGER a, b;
        QueryPerformanceCounter(&a);
        w->fn();
        QueryPerformanceCounter(&b);
        InterlockedExchangeAdd(&w->busy, (LONG)(b.QuadPart - a.QuadPart));
    }
}

extern "C" void xh_worker_kick(int which, void (*fn)(void))
{
    worker_t *w = &s_worker[which];
    w->fn = fn;
    __lwsync();
    w->kicks++;                         /* only the machine thread writes this */
    __sync();
    if (w->asleep) SetEvent(w->wake);
}

/* A finished frame of sound, on the sound worker. */
static volatile LONG s_frames_run, s_frames_heard;

static void sound_ready(const int16_t *stereo, int frames)
{
#ifdef XH_AUTOTEST
    static uint32_t snd, n;
    snd = snd * 31 + disc_crc32(stereo, (size_t)frames * 4);
    if (++n % 50 == 0) xh_log("SND %d %08x\n", (int)n, (unsigned)snd);
#endif
    audio_submit(stereo, frames);
    InterlockedIncrement(&s_frames_heard);
}

/* ------------------------------------------------------------ achievements
 *
 * Read from the game's own tables in work RAM (FireHearth docs/SUBSYSTEMS.md, "Party table"):
 * three 10-byte records at 0x060BFC4A (Hikaru, Umi, Fuu): +0 weapon level as the menu shows it,
 * +1/+2 HP max/HP, +3/+4 MP max/MP, +6 spells learned. 0x060BFC68 is the jewel count,
 * 0x060A13CC the main mode: 2 = playing, 3 = the ending. */
static uint32_t earned()
{
    const uint8_t *m = xh_wram_hi;
    const uint32_t mode = xh_ld32(&m[0xA13CC]);
    static int ending;
    uint32_t e = 0;
    int lv[3], sp[3];
    if (m[0xBFBB8]) return 0;                           /* the developers' debug flag */
    for (int k = 0; k < 3; k++) {
        const int8_t *r = (const int8_t *)&m[0xBFC4A + 10 * k];
        if (r[0] < 0 || r[0] > 3 || r[1] <= 0 || r[2] < 0 || r[2] > r[1] || r[3] < 0 || r[4] < 0 || r[4] > r[3] || r[6] < 0 || r[6] > 3) return 0;
        lv[k] = r[0];
        sp[k] = r[6];
    }
    if (mode == 3) { if (++ending > 60) e |= 1u << 11; } else ending = 0;
    if (mode != 2) return e;
    if (lv[0] >= 1 && lv[1] >= 1 && lv[2] >= 1) e |= 1u << 0;
    if (sp[2] >= 2) e |= 1u << 1;
    if (lv[0] >= 2) e |= 1u << 2;
    if (lv[1] >= 2) e |= 1u << 3;
    if (lv[2] >= 2) e |= 1u << 4;
    if (sp[2] >= 3) e |= 1u << 5;
    if (lv[0] >= 3) e |= 1u << 6;
    if (lv[1] >= 3) e |= 1u << 7;
    if (lv[2] >= 3) e |= 1u << 8;
    if (sp[0] >= 3 && sp[1] >= 3 && sp[2] >= 3) e |= 1u << 9;
    if (xh_ld16(&m[0xBFC68]) >= 999) e |= 1u << 10;
    return e;
}

/* ---------------------------------------------------------------- the machine */

static disc_t s_disc;

static saturn_t *power_on()
{
    saturn_t *s = saturn_create(&s_disc, "", s_error, sizeof s_error);
    if (!s) return NULL;
    if (native_attach(s, NATIVE_ON, s_error, sizeof s_error)) { saturn_destroy(s); return NULL; }
    return s;
}

static DWORD WINAPI machine_thread(void *)
{
    saturn_t *s = NULL;
    if (!disc_open(&s_disc, "game:\\disc\\rayearth.cue", s_error, sizeof s_error)) s = power_on();
    if (!s) {
        xh_log("machine: %s\n", s_error);
        s_state = MACHINE_FAILED;
        return 1;
    }
    vdp2_present_hook = present;
    scsp_frame_hook = sound_ready;
    s_state = MACHINE_READY;
    xh_log("machine: ready\n");
    int ach_wait = 0;
    for (;;) {
        if (s_restart) {
            native_detach(s);
            s->bram.dirty = 0;
            saturn_destroy(s);
            s = power_on();
            s_ach = 0;
            s_restart = 0;
            if (!s) { s_state = MACHINE_FAILED; return 1; }
        }
        if (!s_run) { s_stopped = 1; Sleep(5); continue; }
        s_stopped = 0;
        if (!AUTOTEST && audio_queued() + (int)(s_frames_run - s_frames_heard) >= AUDIO_AHEAD) { Sleep(1); continue; }
        LARGE_INTEGER a, b;
        QueryPerformanceCounter(&a);
#ifdef XH_AUTOTEST
        s_pad = autotest_pad((int)s->frame_count);
#endif
        saturn_set_pad(s, 0, (uint16_t)s_pad);
        saturn_run_frame(s);
        QueryPerformanceCounter(&b);
        s_perf.wait_ms = (float)((double)xh_waited * s_tick_ms);
        xh_waited = 0;
        s_perf.frame_ms = (float)((double)(b.QuadPart - a.QuadPart) * s_tick_ms);
        s_frames_run++;
        s_perf.sound_ms = (float)(InterlockedExchange(&s_worker[XH_WORK_SOUND].busy, 0) * s_tick_ms);
        s_perf.sprite_ms = (float)(InterlockedExchange(&s_worker[XH_WORK_SPRITES].busy, 0) * s_tick_ms);
#ifdef XH_AUTOTEST
        if (s->frame_count % 50 == 0) xh_log("RAM %d %08x  %.1f ms\n", (int)s->frame_count, (unsigned)disc_crc32(xh_wram_hi + 0x4000, 0xBC000), s_perf.frame_ms);
#endif
        if (++ach_wait >= 30) {
            ach_wait = 0;
            const uint32_t e = earned();
            if (e & ~(uint32_t)s_ach) InterlockedOr(&s_ach, (LONG)e);
        }
        if (s->reset_requested || s->quit) { s_restart = 1; }
    }
}

void machine_start()
{
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    s_tick_ms = 1000.0 / (double)f.QuadPart;
    InitializeCriticalSection(&s_cs);
    for (int i = 0; i < SLOTS; i++) {
        s_slot[i].vram = (uint8_t *)malloc(0x80000);
        s_slot[i].fb = (uint8_t *)malloc(0x40000);
        s_slot[i].px = (uint32_t *)malloc(704 * 256 * 4);
    }
    static const DWORD wcpu[XH_WORKERS] = { 1, 5 };
    for (int k = 0; k < XH_WORKERS; k++) {
        s_worker[k].wake = CreateEvent(NULL, FALSE, FALSE, NULL);
        HANDLE t = CreateThread(NULL, 256 * 1024, worker_thread, &s_worker[k], CREATE_SUSPENDED, NULL);
        XSetThreadProcessor(t, wcpu[k]);
        SetThreadPriority(t, THREAD_PRIORITY_ABOVE_NORMAL);
        ResumeThread(t);
    }
    static const DWORD cpu[DRAWERS] = { 4, 5, 3 };      /* not 0: the menus' thread waits for the display there without giving way */
    for (int d = 0; d < DRAWERS; d++) {
        s_work[d] = CreateEvent(NULL, FALSE, FALSE, NULL);
        HANDLE t = CreateThread(NULL, 64 * 1024, draw_thread, (void *)(intptr_t)d, CREATE_SUSPENDED, NULL);
        XSetThreadProcessor(t, cpu[d]);
        ResumeThread(t);
    }
    HANDLE t = CreateThread(NULL, 256 * 1024, machine_thread, NULL, CREATE_SUSPENDED, NULL);
    XSetThreadProcessor(t, 2);
    SetThreadPriority(t, THREAD_PRIORITY_ABOVE_NORMAL);
    ResumeThread(t);
}

machine_state_t machine_state() { return (machine_state_t)s_state; }
const char *machine_error() { return s_error; }
void machine_pad(uint16_t bits) { s_pad = bits; }
uint32_t machine_achievements() { return (uint32_t)s_ach; }
const char *machine_progress()
{
    static char t[64];
    const uint8_t *m = xh_wram_hi;
    snprintf(t, sizeof t, "stage %d  weapons %d %d %d  spells %d %d %d", xh_ld16(&m[0xBFBCC]), (int8_t)m[0xBFC4A], (int8_t)m[0xBFC54], (int8_t)m[0xBFC5E],
             (int8_t)m[0xBFC50], (int8_t)m[0xBFC5A], (int8_t)m[0xBFC64]);
    return t;
}
void machine_perf(machine_perf_t *p) { *p = s_perf; s_perf.dropped = 0; }

void machine_run(bool on)
{
    s_run = on;
    audio_pause(!on);
    while (!on && !s_stopped && s_state == MACHINE_READY) Sleep(1);
}

void machine_restart()
{
    s_restart = 1;
    while (s_restart && s_state == MACHINE_READY) Sleep(1);
}
