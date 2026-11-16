// mote: cparse
// _Static_assert (C11 6.7.10): one that holds is passed over; one that
// fails on this ABI is listed, because it says the layout here is not
// what the header counts on; one the parser cannot value is not checked.
struct s { char a; int b; };
_Static_assert(sizeof(struct s) == 8, "size");
_Static_assert(sizeof(int) == 4, "int");
_Static_assert(1, "always");
_Static_assert(sizeof(struct s) == 5, "it is not packed");
_Static_assert(0, "never");
_Static_assert(some_function(3) == 1, "not a constant");
_Static_assert(__builtin_offsetof(struct s, b) == 4, "offset");
struct with_assert {
	int x;
	_Static_assert(sizeof(int) == 4, "inside a struct");
	int y;
};
#include <assert.h>
static_assert(sizeof(long) == 4, "through assert.h");
int after;
