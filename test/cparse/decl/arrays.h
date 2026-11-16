// mote: cparse
// Arrays with constant sizes (C11 6.7.6.2): an integer constant
// expression of any shape, several dimensions, no size at all.
#define N 4
enum { ROWS = 3, COLS = N * 2 };
extern int a[10];
extern int b[N];
extern int c[N + 1];
extern int d[ROWS][COLS];
extern int e[sizeof(int) * 2];
extern int f[(N > 2) ? 8 : 16];
extern int g[];
extern int h[][3];
extern char i[1 << 4];
extern unsigned char j[0x20];
extern int *k[5];
extern int (*l)[5];
extern int (*m[2])[3];
extern long long n[2][3][4];
extern char o[sizeof(struct { int x; char y[5]; })];
extern int q[N][N][N];
typedef char buf_t[64];
extern buf_t r[2];
extern int s['A'];
extern int t[0];
