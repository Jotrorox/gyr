/* Member unused.o of libcrc.a: nothing wants adler32, so the archive walk
 * leaves the member out, and never_defined stays unasked for. */
#include <stddef.h>
#include <stdint.h>

extern uint32_t never_defined(uint32_t);

uint32_t adler32(const uint8_t *data, size_t len)
{
	uint32_t a = 1, b = 0;
	for (size_t i = 0; i < len; i++) {
		a = (a + data[i]) % 65521u;
		b = (b + a) % 65521u;
	}
	return never_defined(b << 16 | a);
}
