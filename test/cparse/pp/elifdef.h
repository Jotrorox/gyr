// mote: cparse -E
// #elifdef and #elifndef (C23 6.10.1), which newer vendor headers use.
#define B
#ifdef A
#error A is not defined
#elifdef B
elifdef_taken
#elifndef C
#error an earlier group was taken
#else
#error an earlier group was taken
#endif
#ifdef A
#elifndef A
elifndef_taken
#endif
