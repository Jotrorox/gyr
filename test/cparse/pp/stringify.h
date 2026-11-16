// mote: cparse -E
// # (C11 6.10.3.2): the argument's spelling, white space between its
// tokens as one space, " and \ escaped inside strings and characters.
#define STR(x) #x
#define XSTR(x) STR(x)
#define N 42
STR(abc)
STR(  a   +   b  )
STR("quoted \n" 'c' '\\')
STR(N)
XSTR(N)
STR()
#define STR2(x, y) #x #y
STR2(1, 2)
#define MSG(x) "value of " #x
MSG(count)
