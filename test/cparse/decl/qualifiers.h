// mote: cparse
// const, volatile, restrict and _Atomic (C11 6.7.3), written the ways
// vendor headers write them, GCC's spellings among them.
extern const int ci;
extern int const ci2;
extern volatile int vi;
extern const volatile int cvi;
extern volatile const int cvi2;
extern __const int gci;
extern __volatile__ int gvi;
extern _Atomic int ai;
typedef volatile unsigned int vu32;
typedef const vu32 cvu32;
extern vu32 reg_a;
extern cvu32 reg_b;
extern const vu32 reg_c;
struct regs { vu32 ctrl; cvu32 status; volatile unsigned char data[4]; };
void copy(char *restrict dst, const char *__restrict src, unsigned n);
void copy2(char *__restrict__ dst, const char *restrict src);
extern const struct regs *const base;
extern const char *const volatile weird;
