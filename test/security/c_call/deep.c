/* The C side of test/security/c_call (docs/security.md §8): a recursion
 * whose every level keeps a 64-byte buffer on the stack, so that deep(n)
 * takes about 80 bytes a level. mote.toml's [c] stack_bound says it takes
 * 32 bytes, which is a lie: mote stack believes it, the guard does not. */
#include <stdint.h>

uint32_t deep(uint32_t n)
{
	volatile uint8_t buf[64];
	buf[0] = (uint8_t)n;
	buf[63] = (uint8_t)(n >> 8);
	if (n == 0)
		return 0;
	return deep(n - 1) + buf[0] + buf[63];
}
