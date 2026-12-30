/* XenonHearth: file reads for the core, with a small cache.
 *
 * The CD block asks for one 2 KB sector at a time, in order. Each open file keeps a few 128 KB
 * blocks and a helper thread fetches the block after the one being read, so the emulated drive
 * does not wait for the real one. */
#include "xh_host.h"
#include <stdio.h>
#include <string.h>

extern "C" {
struct xf;
typedef struct xf xf_t;
}

#define BLOCK (128 * 1024)
#define NBLOCKS 8

struct block_t { uint32_t index; uint32_t used; int valid; uint8_t *data; };
struct xf {
    HANDLE h;
    uint32_t size;
    CRITICAL_SECTION cs;            /* the file handle and the blocks */
    block_t b[NBLOCKS];
    uint32_t clock;
    volatile LONG want;             /* block to fetch ahead, -1 = none */
};

static HANDLE s_wake;
static xf *s_files[8];
static CRITICAL_SECTION s_list;

/* The block, read if needed. Called with cs held. */
static block_t *get_block(xf *f, uint32_t index)
{
    block_t *old = &f->b[0];
    for (int i = 0; i < NBLOCKS; i++) {
        block_t *b = &f->b[i];
        if (b->valid && b->index == index) { b->used = ++f->clock; return b; }
        if (!b->valid) { if (old->valid) old = b; }
        else if (old->valid && b->used < old->used) old = b;
    }
    DWORD got = 0;
    old->valid = 0;
    if (SetFilePointer(f->h, (LONG)(index * BLOCK), NULL, FILE_BEGIN) == INVALID_SET_FILE_POINTER) return NULL;
    if (!ReadFile(f->h, old->data, BLOCK, &got, NULL)) return NULL;
    if (got < BLOCK) memset(old->data + got, 0, BLOCK - got);
    old->index = index;
    old->valid = 1;
    old->used = ++f->clock;
    return old;
}

static DWORD WINAPI ahead_thread(void *)
{
    for (;;) {
        WaitForSingleObject(s_wake, INFINITE);
        EnterCriticalSection(&s_list);
        for (int i = 0; i < 8; i++) {
            xf *f = s_files[i];
            if (!f) continue;
            const LONG w = InterlockedExchange(&f->want, -1);
            if (w < 0) continue;
            EnterCriticalSection(&f->cs);
            get_block(f, (uint32_t)w);
            LeaveCriticalSection(&f->cs);
        }
        LeaveCriticalSection(&s_list);
    }
}

extern "C" xf_t *xf_open(const char *path)
{
    static bool ready;
    if (!ready) {
        ready = true;
        InitializeCriticalSection(&s_list);
        s_wake = CreateEvent(NULL, FALSE, FALSE, NULL);
        HANDLE t = CreateThread(NULL, 64 * 1024, ahead_thread, NULL, CREATE_SUSPENDED, NULL);
        XSetThreadProcessor(t, 3);
        ResumeThread(t);
    }
    HANDLE h = CreateFile(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { xh_log("cannot open %s (error %u)\n", path, (unsigned)GetLastError()); return NULL; }
    xf *f = (xf *)calloc(1, sizeof *f);
    uint8_t *mem = (uint8_t *)malloc(BLOCK * NBLOCKS);
    if (!f || !mem) { free(f); free(mem); CloseHandle(h); return NULL; }
    f->h = h;
    f->size = GetFileSize(h, NULL);
    f->want = -1;
    InitializeCriticalSection(&f->cs);
    for (int i = 0; i < NBLOCKS; i++) f->b[i].data = mem + i * BLOCK;
    EnterCriticalSection(&s_list);
    for (int i = 0; i < 8; i++) if (!s_files[i]) { s_files[i] = f; break; }
    LeaveCriticalSection(&s_list);
    return f;
}

extern "C" void xf_close(xf_t *f)
{
    if (!f) return;
    EnterCriticalSection(&s_list);
    for (int i = 0; i < 8; i++) if (s_files[i] == f) s_files[i] = NULL;
    LeaveCriticalSection(&s_list);
    CloseHandle(f->h);
    DeleteCriticalSection(&f->cs);
    free(f->b[0].data);
    free(f);
}

extern "C" uint32_t xf_size(xf_t *f) { return f->size; }

extern "C" int xf_read(xf_t *f, uint32_t pos, void *out, uint32_t n)
{
    uint8_t *o = (uint8_t *)out;
    int rc = 0;
    uint32_t last = 0;
    if (pos > f->size || n > f->size - pos) return -1;
    EnterCriticalSection(&f->cs);
    while (n) {
        const uint32_t i = pos / BLOCK, off = pos % BLOCK, k = n < BLOCK - off ? n : BLOCK - off;
        const block_t *b = get_block(f, i);
        if (!b) { rc = -1; break; }
        memcpy(o, b->data + off, k);
        o += k; pos += k; n -= k;
        last = i;
    }
    bool have = (last + 1) * (uint32_t)BLOCK >= f->size;
    for (int i = 0; i < NBLOCKS && !have; i++) have = f->b[i].valid && f->b[i].index == last + 1;
    LeaveCriticalSection(&f->cs);
    if (!rc && !have) { InterlockedExchange(&f->want, (LONG)(last + 1)); SetEvent(s_wake); }
    return rc;
}

extern "C" void xh_local_time(xh_clock_t *c)
{
    SYSTEMTIME t;
    GetLocalTime(&t);
    c->year = t.wYear; c->month = t.wMonth; c->day = t.wDay; c->wday = t.wDayOfWeek;
    c->hour = t.wHour; c->minute = t.wMinute; c->second = t.wSecond;
}
