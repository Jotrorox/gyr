// mote: cparse
// __attribute__, __extension__ and asm labels are passed over wherever
// GCC allows them (docs/cparse.md §3.2); packed, aligned and noreturn
// are the ones that are read.
__attribute__((unused)) static int a;
static int b __attribute__((unused));
static __attribute__((unused)) int c;
int d __attribute__((section(".data.d"), used)) = 1;
void f1(void) __attribute__((noreturn));
__attribute__((noreturn)) void f2(void);
void __attribute__((weak)) f3(void);
int f4(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void *f5(unsigned n) __attribute__((malloc, alloc_size(1), warn_unused_result));
void f6(int a __attribute__((unused)), int b);
int f7(void) __asm__("_f7_symbol");
extern int g __asm__("_g_symbol") __attribute__((visibility("default")));
__extension__ typedef long long ext_ll;
__extension__ extern int ext_var;
struct __attribute__((packed)) s1 { char a; int b; };
struct s2 { char a; int b; } __attribute__((packed));
struct s3 { char a; int b __attribute__((packed)); };
struct s4 { char a; } __attribute__((aligned(8)));
typedef int aligned_int __attribute__((aligned(16)));
enum __attribute__((packed)) small { SMALL_A, SMALL_B };
void (*fp)(void) __attribute__((unused));
void __attribute__((__interrupt__)) isr(void);
int *__attribute__((nonnull)) *pp2;
__attribute__((deprecated("use g"))) extern int old;
static inline __attribute__((always_inline, unused)) int inl(void) { return 0; }
void f8(void) __attribute__(());
void f9(void) __attribute__((nothrow)) __attribute__((leaf));
