// mote: cparse --asserts
// --asserts: the constants, sizes, alignments and offsets as C11
// _Static_assert lines, for a C compiler of the target to check
// (test/cparse/abi_check.sh).
#define LIMIT 0x100
#define NAME "abc"
enum level { LOW, HIGH = 9 };
struct item { char tag; long long big; short s; unsigned bits : 3; };
typedef struct { char c; int i; } anon_t;
typedef unsigned short u16;
union u { char c[3]; short s; };
