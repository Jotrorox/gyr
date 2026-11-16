// mote: cparse -E
// ## (C11 6.10.3.3): two tokens made one; an empty argument is a
// placemarker; the result is rescanned and may name a macro; what makes
// no single token stays two.
#define CAT(a, b) a ## b
#define XCAT(a, b) CAT(a, b)
#define hello 99
#define ONE 1
CAT(foo, bar)
CAT(1, 2)
CAT(x, 1)
CAT(hel, lo)
CAT(, right)
CAT(left, )
CAT(,)
CAT(ONE, ONE)
XCAT(ONE, ONE)
CAT(<, <)
CAT(<<, =)
CAT(., 5)
CAT(1e, 5)
CAT(+, -)
#define TRIPLE(a, b, c) a ## b ## c
TRIPLE(x, y, z)
TRIPLE(x, , z)
TRIPLE(, , z)
#define REG(n) REG_ ## n ## _BASE
REG(UART0)
