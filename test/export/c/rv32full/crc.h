/* crc.h: the C interface of crc.o (libcrc.a), made by mote build --lib
 * from crc.mt for the rv32full (docs/export.md §4). Do not edit. */
#ifndef MOTE_CRC_H
#define MOTE_CRC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Pair Pair;
struct Pair {
	uint16_t lo;
	uint32_t hi;
};

/* crc.mt:31: stack 0 bytes */
uint32_t mote_crc32(const uint8_t *data, size_t data_len);
/* crc.mt:38: stack 0 bytes */
uint32_t mote_crc32_calls(void);
/* crc.mt:40: stack 0 bytes */
uint32_t mote_crc32_last(void);
/* crc.mt:43: stack 0 bytes */
uint8_t mote_add8(uint8_t a, uint8_t b);
/* crc.mt:46: stack 16 bytes */
Pair mote_split(uint32_t v);
/* crc.mt:51: stack 0 bytes */
uint32_t mote_div(uint32_t a, uint32_t b);

/* A check of the Mote code failed: code 1 overflow, 2 division by zero,
 * 3 shift, 4 bounds, 5 unreachable, 6 cancelled, 7 unwrap; pc the address
 * of the check. The library's own mote_trap is weak and returns, and the
 * library then resets the part (the manifest's RESET store); define it to do
 * otherwise. */
void mote_trap(uint32_t code, uint32_t pc);

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(Pair) == 8 && _Alignof(Pair) == 4, "Pair as Mote lays it out");
_Static_assert(offsetof(Pair, lo) == 0, "Pair.lo as Mote lays it out");
_Static_assert(offsetof(Pair, hi) == 4, "Pair.hi as Mote lays it out");
#endif

#ifdef __cplusplus
}
#endif
#endif
