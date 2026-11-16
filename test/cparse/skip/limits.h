// mote: cparse
// The other fixed limits of a declaration.
extern char too_big[0x7fffffff + 1];
struct big { char a[0x7fffffff]; char b[0x7fffffff]; };
extern int a[2][0x7fffffff];
struct ok { int x; } __attribute__((aligned(3)));
struct ok2 { int x; } __attribute__((aligned(n)));
int _Alignas(3) bad_alignas;
int after;
