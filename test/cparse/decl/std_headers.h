// mote: cparse
// The bundled freestanding headers (docs/cparse.md §7.4): <stdint.h>,
// <stddef.h>, <stdbool.h>, <limits.h>. What they declare is not printed
// (-v prints it); what this header makes of it is.
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <limits.h>
struct packet {
	uint8_t kind;
	uint16_t length;
	uint32_t sequence;
	uint64_t stamp;
	int8_t delta;
	bool valid;
	size_t size;
	ptrdiff_t diff;
	uintptr_t address;
	wchar_t wide;
	intmax_t max;
};
#define MY_U8_MAX UINT8_MAX
#define MY_I16_MIN INT16_MIN
#define MY_U32_MAX UINT32_MAX
#define MY_I64_MAX INT64_MAX
#define MY_I64_MIN INT64_MIN
#define MY_U64_MAX UINT64_MAX
#define MY_INT_MAX INT_MAX
#define MY_INT_MIN INT_MIN
#define MY_UINT_MAX UINT_MAX
#define MY_CHAR_BIT CHAR_BIT
#define MY_SIZE_MAX SIZE_MAX
#define MY_C INT64_C(5)
#define MY_UC UINT32_C(7)
#define MY_TRUE true
#define MY_NULL NULL
#define MY_OFFSET offsetof(struct packet, sequence)
size_t packet_size(const struct packet *p);
