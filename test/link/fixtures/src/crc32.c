/* The CRC-32 of zlib and IEEE 802.3 (reflected, polynomial 0xEDB88320,
 * initial value and final xor 0xFFFFFFFF), by a nibble table: its check
 * value, the CRC of "123456789", is 0xCBF43926.
 *
 * Member crc32.o of libcrc.a (docs/link.md §9). It needs crc32_update
 * from the member crc32_update.o, has a word in .data (the seed) and a
 * word in .bss (the calls so far), so that linking it places all four
 * kinds of section and walks the archive twice. */
#include <stddef.h>
#include <stdint.h>

uint32_t crc32_update(uint32_t crc, const uint8_t *data, size_t len);

uint32_t crc_seed = 0xFFFFFFFFu;
uint32_t crc_calls;

uint32_t crc32(const uint8_t *data, size_t len)
{
	crc_calls++;
	return ~crc32_update(crc_seed, data, len);
}

uint32_t crc32_calls(void)
{
	return crc_calls;
}
