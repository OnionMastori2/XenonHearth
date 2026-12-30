/* XenonHearth: big-endian memory access. On the 360 these are plain loads and stores. */
#ifndef XH_MEM_H
#define XH_MEM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* High work RAM, 1 MB at 0x06000000: a fixed array so that its address is a constant. */
extern uint8_t xh_wram_hi[0x100000];

typedef uint16_t __attribute__((may_alias)) xh_u16a;
typedef uint32_t __attribute__((may_alias)) xh_u32a;

#if defined(__BIG_ENDIAN__) || (defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
#define XH_BIG_ENDIAN 1
static inline uint16_t xh_ld16(const void *p) { return *(const xh_u16a *)p; }
static inline uint32_t xh_ld32(const void *p) { return *(const xh_u32a *)p; }
static inline void xh_st16(void *p, uint16_t v) { *(xh_u16a *)p = v; }
static inline void xh_st32(void *p, uint32_t v) { *(xh_u32a *)p = v; }
#else
#define XH_BIG_ENDIAN 0
static inline uint16_t xh_ld16(const void *p) { return __builtin_bswap16(*(const xh_u16a *)p); }
static inline uint32_t xh_ld32(const void *p) { return __builtin_bswap32(*(const xh_u32a *)p); }
static inline void xh_st16(void *p, uint16_t v) { *(xh_u16a *)p = __builtin_bswap16(v); }
static inline void xh_st32(void *p, uint32_t v) { *(xh_u32a *)p = __builtin_bswap32(v); }
#endif

#ifdef __cplusplus
}
#endif
#endif
