// mote: cparse -E
// The number of arguments (C11 6.10.3p4) and an argument list that does
// not end.
#define ZERO() 0
#define ONE(a) a
#define TWO(a, b) a b
#define REST(a, ...) a __VA_ARGS__
// error@+1: macro 'TWO' takes 2 arguments, not 1
TWO(1)
// error@+1: macro 'TWO' takes 2 arguments, not 3
TWO(1, 2, 3)
// error@+1: macro 'ZERO' takes 0 arguments, not 1
ZERO(1)
// error@+1: macro 'ONE' takes 1 argument, not 2
ONE(1, 2)
ok REST() ONE() REST(1) REST(1, 2) ZERO()
// error@+1: the argument list of macro 'ONE' has no ')'
ONE(1, (2
