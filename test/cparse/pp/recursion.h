// mote: cparse -E
// A macro is not replaced inside its own expansion (C11 6.10.3.4p2), and
// stays unreplaced afterwards; an argument is expanded before that holds.
#define f(x) f(x) + 1
#define even(n) odd(n)
#define odd(n) even(n)
#define EMPTY
#define DEFER(m) m EMPTY
#define q(x) x
f(2);
f(f(2));
even(4);
q(q)(3);
DEFER(q)(3);
// 6.10.3.4 EXAMPLE: f(2)(9) with #define f(a) a*g and #define g(a) f(a)
// is either 2*9*g or 2*f(9); GCC and this one give 2*9*g.
#undef f
#define f(a) a*g
#define g(a) f(a)
f(2)(9);
