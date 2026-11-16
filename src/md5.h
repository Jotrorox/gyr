#ifndef MOTE_MD5_H
#define MOTE_MD5_H

/* MD5 (RFC 1321), on the host: the entry esp-idf appends to a partition
 * table and the ROM loader's SPI_FLASH_MD5, which mote flash verifies an
 * ESP part's flash with (docs/esp.md §4, §8). Not a security hash: it
 * only detects corruption here. */

#include <stddef.h>
#include <stdint.h>

#define MD5_LEN 16 /* bytes of a digest */

struct md5 {
	uint32_t s[4];   /* the state, A B C D */
	uint64_t len;    /* message bytes taken so far */
	uint8_t buf[64]; /* the bytes of a block not yet full */
};

void md5_init(struct md5 *m);
void md5_update(struct md5 *m, const void *data, size_t n);
void md5_final(struct md5 *m, uint8_t out[MD5_LEN]);
/* The three in one. */
void md5(const void *data, size_t n, uint8_t out[MD5_LEN]);

#endif
