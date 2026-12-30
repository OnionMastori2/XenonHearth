/* PC side of the core's file and backup-memory hooks (for tools/pc/fhrun.c). */
#include "disc.h"
#include <stdio.h>
#include <stdlib.h>

struct xf { FILE *f; uint32_t size; };

xf_t *xf_open(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    xf_t *x = (xf_t *)malloc(sizeof *x);
    fseek(f, 0, SEEK_END);
    x->f = f;
    x->size = (uint32_t)ftell(f);
    return x;
}
void xf_close(xf_t *x) { if (x) { fclose(x->f); free(x); } }
uint32_t xf_size(xf_t *x) { return x->size; }
int xf_read(xf_t *x, uint32_t pos, void *out, uint32_t n)
{
    return fseek(x->f, (long)pos, SEEK_SET) || fread(out, 1, n, x->f) != n ? -1 : 0;
}

size_t xh_bram_read(const char *path, uint8_t *ram, size_t n)
{
    FILE *f = path && path[0] ? fopen(path, "rb") : NULL;
    if (!f) return 0;
    n = fread(ram, 1, n, f);
    fclose(f);
    return n;
}
void xh_bram_write(const char *path, const uint8_t *ram, size_t n)
{
    FILE *f = path && path[0] ? fopen(path, "wb") : NULL;
    if (!f) return;
    fwrite(ram, 1, n, f);
    fclose(f);
}

#include "saturn.h"
#include <time.h>
void xh_local_time(xh_clock_t *c)
{
    time_t t = time(NULL);
    const struct tm *m = localtime(&t);
    c->year = m->tm_year + 1900; c->month = m->tm_mon + 1; c->day = m->tm_mday; c->wday = m->tm_wday;
    c->hour = m->tm_hour; c->minute = m->tm_min; c->second = m->tm_sec;
}

/* Workers: threads with --threads, otherwise the work is done where it is queued. */
#include "xh_worker.h"
#include <pthread.h>
#include <string.h>
int xh_pc_threads;
static struct { pthread_t t; volatile unsigned kicks; void (*fn)(void); int up; } s_w[XH_WORKERS];
static void *worker(void *a)
{
    const int k = (int)(intptr_t)a;
    unsigned seen = 0;
    for (;;) {
        while (__atomic_load_n(&s_w[k].kicks, __ATOMIC_ACQUIRE) == seen) xh_relax();
        seen = __atomic_load_n(&s_w[k].kicks, __ATOMIC_ACQUIRE);
        s_w[k].fn();
    }
    return NULL;
}
void xh_worker_kick(int which, void (*fn)(void))
{
    if (!xh_pc_threads) { fn(); return; }
    s_w[which].fn = fn;
    __atomic_add_fetch(&s_w[which].kicks, 1, __ATOMIC_RELEASE);
    if (!s_w[which].up) { s_w[which].up = 1; pthread_create(&s_w[which].t, NULL, worker, (void *)(intptr_t)which); }
}
void xh_copy(void *d, const void *s, size_t n) { memcpy(d, s, n); }
