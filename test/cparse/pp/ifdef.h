// mote: cparse -E
// Conditional inclusion: nesting, and a skipped group in which nothing
// is looked at but the directives that open and close groups (C11
// 6.10.1p6): no unknown directive, no stray quote, no #error counts there.
#define A
#ifdef A
a_defined
# ifndef B
b_not_defined
# else
#  error not reached
# endif
#else
#error not reached
#endif
#ifdef B
#error not reached
#bogus directive
it's got a stray quote " and an unbalanced ( and a /* comment
with #endif inside */
# if nonsense ( ) ) 1 / 0
# else
# endif
#include "no/such/file.h"
#define C 1
#else
b_else
#endif
#ifdef C
#error C was defined in a skipped group
#endif
#ifndef A
#elif defined(A)
elif_taken
#endif
#   ifdef   A   // spaces around the #, and a comment
spaced
#   endif
