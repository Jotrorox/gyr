// mote: cparse -E
// An invocation's arguments may span lines (C11 6.10.3p10), and a
// function-like macro's name at the end of a replacement takes its
// arguments from what follows (6.10.3.4p1).
#define SUM(a, b, c) a + b + c
#define f(x) [x]
#define g f
#define h() f
SUM(1,
    2,

    3)
g(1)
g
(2)
h()(3)
f
not_a_call
