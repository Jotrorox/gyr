// mote: cparse -E
// Object-like macros (C11 6.10.3): replacement, rescanning, and a macro
// that names itself, which is not replaced again (6.10.3.4p2).
#define N 16
#define M (N + 1)
#define EMPTY
#define self self + 1
#define a b
#define b a
int x[N];
int y[M];
EMPTY int EMPTY z EMPTY;
int self;
int a, b;
#define N2 N N
N2
