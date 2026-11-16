/* The callback fixture, libfold.a (docs/cabi.md §6): C calls back into
 * Mote two ways. fold() calls a function pointer Mote passed; report()
 * calls mote_report by name, a symbol the Mote image defines with a
 * #[c_callback] function. A struct goes by value and comes back by
 * value, and one comes back through the result address. */
#include <stddef.h>
#include <stdint.h>

struct pair {
	uint16_t lo;
	uint16_t hi;
};

struct stats {
	uint32_t sum;
	uint32_t count;
	uint8_t min;
	uint8_t max;
};

extern uint32_t mote_report(uint32_t code, uint32_t value);

uint32_t fold(const uint8_t *data, size_t len, uint32_t (*step)(uint32_t acc, uint8_t b),
	      uint32_t acc)
{
	for (size_t i = 0; i < len; i++)
		acc = step(acc, data[i]);
	return acc;
}

uint32_t report(uint32_t value)
{
	return mote_report(7, value) + 1;
}

struct pair swap_pair(struct pair p)
{
	struct pair r = { p.hi, p.lo };
	return r;
}

struct stats measure(const uint8_t *data, size_t len)
{
	struct stats s = { 0, (uint32_t)len, 255, 0 };
	for (size_t i = 0; i < len; i++) {
		s.sum += data[i];
		if (data[i] < s.min)
			s.min = data[i];
		if (data[i] > s.max)
			s.max = data[i];
	}
	return s;
}

uint64_t wide(uint8_t a, uint64_t b, uint16_t c, uint64_t d, int8_t e)
{
	return b + d + a + c + (uint64_t)(int64_t)e;
}

void bump(uint32_t *counter, const struct stats *s)
{
	if (counter && s)
		*counter += s->count;
}
