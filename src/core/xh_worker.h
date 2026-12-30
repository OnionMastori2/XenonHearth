/* XenonHearth: helper threads for the machine. The machine thread queues work and carries on; a
 * worker does it in order. The host supplies the threads (src/host/xh_machine.cpp on the 360,
 * tools/pc/xf_stdio.c on a PC, where they are optional). */
#ifndef XH_WORKER_H
#define XH_WORKER_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { XH_WORK_SOUND, XH_WORK_SPRITES, XH_WORKERS };
/* Have fn (which empties its own queue) run on the worker; without threads it runs right here. */
void xh_worker_kick(int which, void (*fn)(void));
/* Large copies: the console's own routine is much faster than the C library's. */
void xh_copy(void *dst, const void *src, size_t n);

/* One producer, one consumer: `posted` belongs to the machine thread, `done` to the worker. */
typedef struct { uint32_t posted; uint32_t pad[31]; uint32_t done; uint32_t pad2[31]; } xh_queue_t;
static inline uint32_t xq_done(const xh_queue_t *q) { return __atomic_load_n(&q->done, __ATOMIC_ACQUIRE); }
static inline uint32_t xq_posted(const xh_queue_t *q) { return __atomic_load_n(&q->posted, __ATOMIC_ACQUIRE); }
static inline void xq_post(xh_queue_t *q) { __atomic_store_n(&q->posted, q->posted + 1, __ATOMIC_RELEASE); }
static inline void xq_finish(xh_queue_t *q) { __atomic_store_n(&q->done, q->done + 1, __ATOMIC_RELEASE); }

extern uint64_t xh_waited;      /* time the machine spent in xq_wait(), for the timings on screen */
static inline void xh_relax(void)
{
#if defined(XH_XBOX360)
    __asm__ __volatile__("or 31,31,31");               /* db16cyc: leave the core to the other thread */
#elif defined(__x86_64__)
    __builtin_ia32_pause();
#endif
}
/* Wait until everything up to entry n (exclusive) is done. */
static inline void xq_wait(const xh_queue_t *q, uint32_t n)
{
    if ((int32_t)(xq_done(q) - n) >= 0) return;
#if defined(XH_XBOX360)
    uint64_t a, b;
    __asm__ __volatile__("mftb %0" : "=r"(a));
#endif
    while ((int32_t)(xq_done(q) - n) < 0) xh_relax();
#if defined(XH_XBOX360)
    __asm__ __volatile__("mftb %0" : "=r"(b));
    xh_waited += b - a;
#endif
}

#ifdef __cplusplus
}
#endif
#endif
