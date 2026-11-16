// mote: cparse
// sizeof, _Alignof and offsetof are constants (C11 6.6p6) where a size
// or a value is written; offsetof reaches members of anonymous structs
// and elements of arrays (C11 7.19p3).
#include <stddef.h>
struct inner { char c; int i; };
struct outer {
	char tag;
	struct inner in;
	struct { short anon_s; long long anon_ll; };
	union { int u_i; char u_c; };
	struct inner arr[3];
	char tail;
};
enum offsets {
	OFF_TAG = offsetof(struct outer, tag),
	OFF_IN = offsetof(struct outer, in),
	OFF_IN_I = offsetof(struct outer, in.i),
	OFF_ANON_S = offsetof(struct outer, anon_s),
	OFF_ANON_LL = offsetof(struct outer, anon_ll),
	OFF_U_C = offsetof(struct outer, u_c),
	OFF_ARR_2 = offsetof(struct outer, arr[2]),
	OFF_ARR_2_I = offsetof(struct outer, arr[2].i),
	OFF_TAIL = offsetof(struct outer, tail),
	SIZE_OUTER = sizeof(struct outer),
	ALIGN_OUTER = _Alignof(struct outer),
	SIZE_INNER_ARR = sizeof(struct inner[4]),
	SIZE_PTR = sizeof(struct outer *),
	SIZE_FN_PTR = sizeof(void (*)(void)),
};
extern char sized_by_struct[sizeof(struct outer)];
extern char sized_by_offset[offsetof(struct outer, tail) + 1];
extern struct outer one;
extern char sized_by_object[sizeof(one)];
extern char sized_by_object2[sizeof one];
#define OUTER_SIZE sizeof(struct outer)
#define TAIL_OFFSET offsetof(struct outer, tail)
