/* What mote bindgen writes and what it leaves out (docs/bindgen.md §3,
 * §4), one case per declaration; run.sh generates it for the arm and avr
 * ABIs against test/bindgen/expected/cases.*. */
#ifndef CASES_H
#define CASES_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cases_dep.h"

/* constants: integers of their C type, a string, floats, an address */
#define ANSWER 42
#define MASK 0x80000000u
#define NEGATIVE (-5)
#define BIG_SIGNED 1000
#define WIDE 0x123456789ull
#define NAME "cases"
#define ESCAPED "a\tb"
#define HALF 0.5f
#define THIRD 0.333
#define REGS ((volatile uint32_t *)0x40014000)
#define TWICE(x) ((x) * 2)
#define TYPED ((dep_word_t)7)
#define YES true
#define TRUTH ((bool)1)

/* enums */
enum color { RED, GREEN = 4, BLUE };
typedef enum { MODE_A = 1, MODE_B = 2 } mode_t;
typedef enum level { LOW, HIGH, ON = 1 } level_t;
enum { FLAG_X = 8, FLAG_Y = 16 };
enum errors { E_FAIL = -1, E_OK = 0, E_BIG = 0x10000 };
enum keywordy { match = 1 };

/* types */
typedef uint8_t u8;
typedef unsigned int uint;
typedef uint uint_alias;
typedef struct point { int16_t x; int16_t y; } point_t;
typedef struct { uint32_t a; bool b; } anon_t;
typedef struct opaque_s opaque_t;
typedef void (*callback_t)(uint value);
typedef double real_t;
typedef int16_t loop;
typedef int Result;
typedef struct samename { int a; } samename;

struct shape {
	point_t origin;
	point_t corners[4];
	enum color fill;
	level_t level;
	char label[8];
	callback_t on_draw;
	const struct shape *next;
	uint64_t id;
	dep_struct_t dep;
};

union number { int32_t i; float f; };
struct with_union { union number n; };
struct bits { unsigned a : 3; unsigned b : 5; };
struct __attribute__((packed)) tight { uint8_t c; uint32_t w; };
struct flexible { uint32_t n; uint8_t data[]; };
struct anonymous_member { struct { int a; }; int b; };
struct keywords { int type; int fn; int self; };
struct with_double { double d; };
struct empty_tag;
struct __attribute__((aligned(8))) over_aligned { int a; };
struct Option { int some; };
struct stat { int size; };

/* functions */
void plain(void);
int add(int a, int b);
uint32_t unnamed(uint32_t, uint8_t);
bool flag(bool b);
char letter(char c, signed char s, unsigned char u);
long long wider(unsigned long long x, long y, short z);
float scale(float f);
void pointers(void *out, const void *in, char *s, const char *cs, uint8_t **pp);
void structs(point_t p, point_t *pp, const anon_t *a, opaque_t *o, struct empty_tag *e);
void enums(enum color c, mode_t m, level_t l, enum level *lp);
void callbacks(callback_t cb, void (*inline_cb)(int, int), int (*with_result)(void));
void keyword_params(int type, int match, int in, int a0);
uint_alias aliases(uint u, u8 b, loop l);
void depends(dep_word_t w, dep_struct_t *s);

int printf_like(const char *fmt, ...);
int no_prototype();
double half(double x);
real_t real(real_t x);
void by_union(union number n);
void by_bits(struct bits b);
void by_va(va_list ap);
callback_t returns_callback(void);
void takes_fp_param(void (*cb)(void (*inner)(void)));
static inline int inline_add(int a, int b) { return a + b; }
void match(void);
void type(void);
int stat(const char *path, struct stat *st);
void dup_names(int, int a0);
void takes_variadic_cb(void (*cb)(int, ...));
struct empty_tag by_opaque(void);
void by_samename(samename s, Result r);
void plain(void);
int point;

extern int counter;
__int128 huge(void);

#endif
