// mote: cparse -E -DFLAG -D VALUE=42 -DTEXT="str" -D EXPR=(1+2) -DEMPTY= -I inc/a
// -D NAME (which is 1), -D NAME=VALUE and -I on the command line.
FLAG VALUE TEXT EXPR [EMPTY]
#include <common.h>
#if FLAG == 1 && VALUE == 42 && EXPR == 3
values
#endif
