/* UF2 files (docs/flash.md §9.1): the writer, the reader that checks a
 * file back, the block table, and the CRC-32 of the RP2040's boot ROM. */

#include "uf2.h"

#include <inttypes.h>
#include <string.h>

uint32_t crc32_mpeg2_more(uint32_t crc, const uint8_t *b, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		crc ^= (uint32_t)b[i] << 24;
		for (int k = 0; k < 8; k++)
			crc = crc & 0x80000000u ? crc << 1 ^ 0x04C11DB7u : crc << 1;
	}
	return crc;
}

uint32_t crc32_mpeg2(const uint8_t *b, size_t n)
{
	return crc32_mpeg2_more(0xFFFFFFFFu, b, n);
}

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

uint32_t uf2_count(uint32_t n)
{
	return (n + UF2_PAYLOAD - 1) / UF2_PAYLOAD;
}

void uf2_encode(uint8_t *out, uint32_t addr, const uint8_t *b, uint32_t n, uint32_t family)
{
	uint32_t total = uf2_count(n);
	memset(out, 0, (size_t)total * UF2_BLOCK);
	for (uint32_t k = 0; k < total; k++) {
		uint8_t *blk = out + (size_t)k * UF2_BLOCK;
		uint32_t off = k * UF2_PAYLOAD, len = n - off < UF2_PAYLOAD ? n - off : UF2_PAYLOAD;
		put32(blk, UF2_MAGIC0);
		put32(blk + 4, UF2_MAGIC1);
		put32(blk + 8, UF2_FLAG_FAMILY);
		put32(blk + 12, addr + off);
		put32(blk + 16, UF2_PAYLOAD);
		put32(blk + 20, k);
		put32(blk + 24, total);
		put32(blk + 28, family);
		memcpy(blk + 32, b + off, len);   /* the rest of the 476 bytes stays 0 */
		put32(blk + UF2_BLOCK - 4, UF2_MAGIC_END);
	}
}

int uf2_read(arena *a, const uint8_t *file, size_t len, struct uf2_file *f, char *err,
	     size_t errlen)
{
	memset(f, 0, sizeof *f);
	if (!len || len % UF2_BLOCK) {
		snprintf(err, errlen, "%zu bytes are not a whole number of 512-byte UF2 blocks", len);
		return -1;
	}
	if (len / UF2_BLOCK > UF2_MAX_BLOCKS) {
		snprintf(err, errlen, "%zu blocks are more than UF2_MAX_BLOCKS = %d", len / UF2_BLOCK,
			 UF2_MAX_BLOCKS);
		return -1;
	}
	uint32_t n = (uint32_t)(len / UF2_BLOCK);
	f->blocks = arena_alloc(a, n * sizeof *f->blocks);
	for (uint32_t k = 0; k < n; k++) {
		const uint8_t *b = file + (size_t)k * UF2_BLOCK;
		uint32_t flags = get32(b + 8), addr = get32(b + 12), size = get32(b + 16);
		uint32_t no = get32(b + 20), total = get32(b + 24), family = get32(b + 28);
		if (get32(b) != UF2_MAGIC0 || get32(b + 4) != UF2_MAGIC1 ||
		    get32(b + UF2_BLOCK - 4) != UF2_MAGIC_END) {
			snprintf(err, errlen, "block %u: its magic numbers are not UF2's (0x%08" PRIx32
				 " 0x%08" PRIx32 " ... 0x%08" PRIx32 ")", k, get32(b), get32(b + 4),
				 get32(b + UF2_BLOCK - 4));
			return -1;
		}
		if (!(flags & UF2_FLAG_FAMILY)) {
			snprintf(err, errlen, "block %u has no family ID (flags 0x%08" PRIx32 ", without "
				 "0x2000), so no boot ROM would know it is for its part", k, flags);
			return -1;
		}
		if (flags != UF2_FLAG_FAMILY) {
			snprintf(err, errlen, "block %u has flags 0x%08" PRIx32 "; mote reads blocks with "
				 "the family flag (0x2000) and no other", k, flags);
			return -1;
		}
		if (k && family != f->family) {
			snprintf(err, errlen, "block %u is for family 0x%08" PRIx32 ", and block 0 for "
				 "0x%08" PRIx32, k, family, f->family);
			return -1;
		}
		if (size != UF2_PAYLOAD) {
			snprintf(err, errlen, "block %u carries %" PRIu32 " data bytes, not 256", k, size);
			return -1;
		}
		if (addr % UF2_PAYLOAD) {
			snprintf(err, errlen, "block %u is for 0x%08" PRIx32 ", which is not 256-aligned",
				 k, addr);
			return -1;
		}
		if (no != k || total != n) {
			snprintf(err, errlen, "block %u says it is block %" PRIu32 " of %" PRIu32 ", and "
				 "the file holds %u", k, no, total, n);
			return -1;
		}
		if (k && addr < f->blocks[k - 1].addr + UF2_PAYLOAD) {
			snprintf(err, errlen, "block %u at 0x%08" PRIx32 " overlaps or comes before block "
				 "%u at 0x%08" PRIx32, k, addr, k - 1, f->blocks[k - 1].addr);
			return -1;
		}
		if (addr > UINT32_MAX - UF2_PAYLOAD + 1) {
			snprintf(err, errlen, "block %u at 0x%08" PRIx32 " ends beyond the address space",
				 k, addr);
			return -1;
		}
		f->family = family;
		f->blocks[k].addr = addr;
		f->blocks[k].data = b + 32;
	}
	f->n = n;
	return 0;
}

void uf2_print(const struct uf2_file *f, const char *name, const char *part, FILE *out)
{
	fprintf(out, "uf2 %s: %u block%s of 256 bytes, family 0x%08" PRIx32, name, f->n,
		f->n == 1 ? "" : "s", f->family);
	if (part)
		fprintf(out, " (%s)", part);
	fputc('\n', out);
	for (uint32_t k = 0; k < f->n;) {
		uint32_t e = k + 1;
		while (e < f->n && f->blocks[e].addr == f->blocks[e - 1].addr + UF2_PAYLOAD)
			e++;
		uint32_t crc = 0xFFFFFFFFu;
		for (uint32_t i = k; i < e; i++)
			crc = crc32_mpeg2_more(crc, f->blocks[i].data, UF2_PAYLOAD);
		fprintf(out, "  0x%08" PRIx32 "..0x%08" PRIx32 "  blocks %u..%u  crc32 0x%08" PRIx32 "\n",
			f->blocks[k].addr, f->blocks[e - 1].addr + UF2_PAYLOAD, k, e - 1, crc);
		k = e;
	}
}
