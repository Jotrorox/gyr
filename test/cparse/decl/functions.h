// mote: cparse
// Prototypes (C11 6.7.6.3): no parameters, unnamed ones, a variable
// argument list, arrays and functions as parameters (which are pointers,
// 6.7.6.3p7-8), and a declaration without a prototype.
void f_void(void);
int f_noproto();
int f_named(int a, char b, long c);
int f_unnamed(int, char, long);
int f_mixed(int a, char, long c);
int f_variadic(const char *fmt, ...);
void f_array(int a[], int b[10], char c[2][3]);
void f_array_static(int a[static 4], int b[const 2], int n);
void f_fn(int cb(int), void done(void));
char *f_ret_ptr(void);
const char *f_ret_cptr(int);
void f_struct(struct point *p);
unsigned long long f_wide(unsigned long long);
void f_qual(const int a, volatile char *b, int *restrict c);
extern int f_extern(void);
static int f_static(void);
_Noreturn void f_noreturn(void);
void f_register(register int r);
int f_a(void), f_b(int), *f_c(void);
