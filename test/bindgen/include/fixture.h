/* The C side of the linker's fixture archives (test/link/fixtures/src:
 * crc32.c, crc32_update.c, fold.c), as a vendor would ship it: what
 * mote bindgen reads for the round trip of docs/bindgen.md §7. */
#ifndef FIXTURE_H
#define FIXTURE_H

#include <stddef.h>
#include <stdint.h>

#define CRC32_CHECK 0xCBF43926u   /* the CRC-32 of "123456789" */
#define FOLD_SEED 5

/* libcrc.a */
extern uint32_t crc_seed;
uint32_t crc32(const uint8_t *data, size_t len);
uint32_t crc32_calls(void);
uint32_t crc32_update(uint32_t crc, const uint8_t *data, size_t len);

/* libfold.a */
struct pair {
	uint16_t lo;
	uint16_t hi;
};

typedef struct stats {
	uint32_t sum;
	uint32_t count;
	uint8_t min;
	uint8_t max;
} stats_t;

typedef uint32_t (*fold_step_t)(uint32_t acc, uint8_t b);

uint32_t fold(const uint8_t *data, size_t len, fold_step_t step, uint32_t acc);
uint32_t report(uint32_t value);
struct pair swap_pair(struct pair p);
stats_t measure(const uint8_t *data, size_t len);
uint64_t wide(uint8_t a, uint64_t b, uint16_t c, uint64_t d, int8_t e);
void bump(uint32_t *counter, const stats_t *s);

/* Mote's side: report() calls it by name */
extern uint32_t mote_report(uint32_t code, uint32_t value);

#endif
