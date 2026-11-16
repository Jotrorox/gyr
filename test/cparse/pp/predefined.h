// mote: cparse -E
// The predefined macros (C11 6.10.8, and GCC's __COUNTER__ and
// __INCLUDE_LEVEL__). __DATE__ and __TIME__ are fixed: a build is the
// same every time.
#include "inc/level.h"
__FILE__ __LINE__
__LINE__ __LINE__
__COUNTER__ __COUNTER__ __COUNTER__
__INCLUDE_LEVEL__
__STDC__ __STDC_VERSION__ __STDC_HOSTED__
__DATE__ __TIME__
#define WHERE __FILE__ ":" LINE_STR(__LINE__)
#define LINE_STR(x) LINE_STR2(x)
#define LINE_STR2(x) #x
WHERE
#if defined(__MOTE_CPARSE__) && defined(__GNUC__) && __CHAR_BIT__ == 8
identifies_itself
#endif
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
little_endian
#endif
