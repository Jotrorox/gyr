// mote: cparse
// extern "C" outside a guard, as a C++-only header has it: the block's
// braces and the linkage are passed over.
extern "C" {
int in_block(void);
typedef int in_block_t;
extern "C" int nested_single(void);
}
extern "C" int single(void);
int after(void);
