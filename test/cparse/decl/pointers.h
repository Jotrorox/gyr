// mote: cparse
// Pointers and where a qualifier binds (C11 6.7.6.1).
extern int *p;
extern const int *pc;
extern int const *pc2;
extern int *const cp;
extern const int *const cpc;
extern int **pp;
extern int *const *pcp;
extern int **const cpp;
extern volatile int *pv;
extern const volatile int *pcv;
extern int *restrict pr;
extern int *volatile vp;
extern void *v;
extern const void *cv;
extern char **argv;
extern const char *const names[4];
extern int *a, b, **c;
extern struct opaque *handle;
extern struct opaque **handles;
