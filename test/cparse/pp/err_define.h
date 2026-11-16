// mote: cparse -E
// Malformed #define lines (C11 6.10.3).
// error@+1: #define needs a macro name
#define
// error@+1: #define needs a macro name
#define 3 4
// error@+1: 'defined' cannot be a macro name
#define defined 1
// error@+1: macro 'F' names parameter 'a' twice
#define F(a, a) a
// error@+1: the parameter list of macro 'G' has no ')'
#define G(a, b
// error@+1: unexpected '1' in the parameter list of macro 'H'
#define H(1) x
// error@+1: unexpected ',' in the parameter list of macro 'I'
#define I(a,,b) x
// error@+1: unexpected ')' in the parameter list of macro 'J'
#define J(a,) x
// error@+1: unexpected ',' in the parameter list of macro 'K'
#define K(..., b) x
// error@+1: '##' at the start or the end of macro 'L'
#define L ## x
// error@+1: '##' at the start or the end of macro 'M'
#define M(a) a ##
// error@+1: '__LINE__' is built in and cannot be defined
#define __LINE__ 5
// error@+1: '__FILE__' is built in and cannot be undefined
#undef __FILE__
F G H I J K L M
