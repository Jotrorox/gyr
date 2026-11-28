/* The headers bundled with the C parser (docs/cparse.md §7.4): the
 * freestanding ones of C11 4p6, written from the standard's synopses on
 * top of what the prelude predefines for the target, and the few
 * declarations of hosted headers vendor headers cannot do without.
 * They are found last, after every search directory, so a real C library
 * on the path is used instead. Each text stays under the 4095 bytes C11
 * promises for a string literal. */

#include "cparse.h"

#include <string.h>

static const struct {
	const char *name;
	const char *text;
} headers[] = {
	{"stdint.h",
	 "#pragma once\n"
	 "typedef __INT8_TYPE__ int8_t;\ntypedef __UINT8_TYPE__ uint8_t;\n"
	 "typedef __INT16_TYPE__ int16_t;\ntypedef __UINT16_TYPE__ uint16_t;\n"
	 "typedef __INT32_TYPE__ int32_t;\ntypedef __UINT32_TYPE__ uint32_t;\n"
	 "typedef __INT64_TYPE__ int64_t;\ntypedef __UINT64_TYPE__ uint64_t;\n"
	 "typedef int8_t int_least8_t;\ntypedef uint8_t uint_least8_t;\n"
	 "typedef int16_t int_least16_t;\ntypedef uint16_t uint_least16_t;\n"
	 "typedef int32_t int_least32_t;\ntypedef uint32_t uint_least32_t;\n"
	 "typedef int64_t int_least64_t;\ntypedef uint64_t uint_least64_t;\n"
	 "typedef int8_t int_fast8_t;\ntypedef uint8_t uint_fast8_t;\n"
	 "typedef int16_t int_fast16_t;\ntypedef uint16_t uint_fast16_t;\n"
	 "typedef int32_t int_fast32_t;\ntypedef uint32_t uint_fast32_t;\n"
	 "typedef int64_t int_fast64_t;\ntypedef uint64_t uint_fast64_t;\n"
	 "typedef __INTPTR_TYPE__ intptr_t;\ntypedef __UINTPTR_TYPE__ uintptr_t;\n"
	 "typedef __INTMAX_TYPE__ intmax_t;\ntypedef __UINTMAX_TYPE__ uintmax_t;\n"
	 "#define INT8_MAX __INT8_MAX__\n#define INT8_MIN (-INT8_MAX - 1)\n#define UINT8_MAX __UINT8_MAX__\n"
	 "#define INT16_MAX __INT16_MAX__\n#define INT16_MIN (-INT16_MAX - 1)\n#define UINT16_MAX __UINT16_MAX__\n"
	 "#define INT32_MAX __INT32_MAX__\n#define INT32_MIN (-INT32_MAX - 1)\n#define UINT32_MAX __UINT32_MAX__\n"
	 "#define INT64_MAX __INT64_MAX__\n#define INT64_MIN (-INT64_MAX - 1)\n#define UINT64_MAX __UINT64_MAX__\n"
	 "#define INT_LEAST8_MAX INT8_MAX\n#define INT_LEAST8_MIN INT8_MIN\n#define UINT_LEAST8_MAX UINT8_MAX\n"
	 "#define INT_LEAST16_MAX INT16_MAX\n#define INT_LEAST16_MIN INT16_MIN\n#define UINT_LEAST16_MAX UINT16_MAX\n"
	 "#define INT_LEAST32_MAX INT32_MAX\n#define INT_LEAST32_MIN INT32_MIN\n#define UINT_LEAST32_MAX UINT32_MAX\n"
	 "#define INT_LEAST64_MAX INT64_MAX\n#define INT_LEAST64_MIN INT64_MIN\n#define UINT_LEAST64_MAX UINT64_MAX\n"
	 "#define INT_FAST8_MAX INT8_MAX\n#define INT_FAST8_MIN INT8_MIN\n#define UINT_FAST8_MAX UINT8_MAX\n"
	 "#define INT_FAST16_MAX INT16_MAX\n#define INT_FAST16_MIN INT16_MIN\n#define UINT_FAST16_MAX UINT16_MAX\n"
	 "#define INT_FAST32_MAX INT32_MAX\n#define INT_FAST32_MIN INT32_MIN\n#define UINT_FAST32_MAX UINT32_MAX\n"
	 "#define INT_FAST64_MAX INT64_MAX\n#define INT_FAST64_MIN INT64_MIN\n#define UINT_FAST64_MAX UINT64_MAX\n"
	 "#define INTPTR_MAX __INTPTR_MAX__\n#define INTPTR_MIN (-INTPTR_MAX - 1)\n#define UINTPTR_MAX __UINTPTR_MAX__\n"
	 "#define INTMAX_MAX __INTMAX_MAX__\n#define INTMAX_MIN (-INTMAX_MAX - 1)\n#define UINTMAX_MAX __UINTMAX_MAX__\n"
	 "#define PTRDIFF_MAX __PTRDIFF_MAX__\n#define PTRDIFF_MIN (-PTRDIFF_MAX - 1)\n#define SIZE_MAX __SIZE_MAX__\n"
	 "#define WCHAR_MAX __WCHAR_MAX__\n"
	 "#define INT8_C(c) __INT8_C(c)\n#define UINT8_C(c) __UINT8_C(c)\n"
	 "#define INT16_C(c) __INT16_C(c)\n#define UINT16_C(c) __UINT16_C(c)\n"
	 "#define INT32_C(c) __INT32_C(c)\n#define UINT32_C(c) __UINT32_C(c)\n"
	 "#define INT64_C(c) __INT64_C(c)\n#define UINT64_C(c) __UINT64_C(c)\n"
	 "#define INTMAX_C(c) __INTMAX_C(c)\n#define UINTMAX_C(c) __UINTMAX_C(c)\n"},
	{"stddef.h",
	 "#pragma once\n"
	 "typedef __SIZE_TYPE__ size_t;\ntypedef __PTRDIFF_TYPE__ ptrdiff_t;\ntypedef __WCHAR_TYPE__ wchar_t;\n"
	 "typedef struct { long long __ll; long double __ld; } max_align_t;\n"
	 "#define NULL ((void *)0)\n"
	 "#define offsetof(type, member) __builtin_offsetof(type, member)\n"},
	{"stdbool.h",
	 "#pragma once\n#define bool _Bool\n#define true 1\n#define false 0\n"
	 "#define __bool_true_false_are_defined 1\n"},
	{"stdarg.h",
	 "#pragma once\ntypedef __builtin_va_list va_list;\ntypedef __builtin_va_list __gnuc_va_list;\n"
	 "#define va_start(ap, last) ((void)0)\n#define va_end(ap) ((void)0)\n"
	 "#define va_arg(ap, type) (*(type *)0)\n#define va_copy(dst, src) ((void)0)\n"},
	{"limits.h",
	 "#pragma once\n#define CHAR_BIT __CHAR_BIT__\n"
	 "#define SCHAR_MAX __SCHAR_MAX__\n#define SCHAR_MIN (-SCHAR_MAX - 1)\n#define UCHAR_MAX (SCHAR_MAX * 2 + 1)\n"
	 "#ifdef __CHAR_UNSIGNED__\n#define CHAR_MIN 0\n#define CHAR_MAX UCHAR_MAX\n"
	 "#else\n#define CHAR_MIN SCHAR_MIN\n#define CHAR_MAX SCHAR_MAX\n#endif\n"
	 "#define MB_LEN_MAX 1\n"
	 "#define SHRT_MAX __SHRT_MAX__\n#define SHRT_MIN (-SHRT_MAX - 1)\n#define USHRT_MAX (SHRT_MAX * 2U + 1U)\n"
	 "#define INT_MAX __INT_MAX__\n#define INT_MIN (-INT_MAX - 1)\n#define UINT_MAX (INT_MAX * 2U + 1U)\n"
	 "#define LONG_MAX __LONG_MAX__\n#define LONG_MIN (-LONG_MAX - 1L)\n#define ULONG_MAX (LONG_MAX * 2UL + 1UL)\n"
	 "#define LLONG_MAX __LONG_LONG_MAX__\n#define LLONG_MIN (-LLONG_MAX - 1LL)\n"
	 "#define ULLONG_MAX (LLONG_MAX * 2ULL + 1ULL)\n"},
	{"stdalign.h",
	 "#pragma once\n#define alignas _Alignas\n#define alignof _Alignof\n"
	 "#define __alignas_is_defined 1\n#define __alignof_is_defined 1\n"},
	{"stdnoreturn.h", "#pragma once\n#define noreturn _Noreturn\n"},
	{"iso646.h",
	 "#pragma once\n#define and &&\n#define and_eq &=\n#define bitand &\n#define bitor |\n#define compl ~\n"
	 "#define not !\n#define not_eq !=\n#define or ||\n#define or_eq |=\n#define xor ^\n#define xor_eq ^=\n"},
	{"inttypes.h",
	 "#pragma once\n#include <stdint.h>\n"
	 "#define PRId8 \"d\"\n#define PRIi8 \"i\"\n#define PRIu8 \"u\"\n#define PRIx8 \"x\"\n#define PRIX8 \"X\"\n"
	 "#define PRId16 \"d\"\n#define PRIi16 \"i\"\n#define PRIu16 \"u\"\n#define PRIx16 \"x\"\n#define PRIX16 \"X\"\n"
	 "#define PRId32 __MOTE_PRI32__ \"d\"\n#define PRIi32 __MOTE_PRI32__ \"i\"\n#define PRIu32 __MOTE_PRI32__ \"u\"\n"
	 "#define PRIx32 __MOTE_PRI32__ \"x\"\n#define PRIX32 __MOTE_PRI32__ \"X\"\n"
	 "#define PRId64 \"lld\"\n#define PRIi64 \"lli\"\n#define PRIu64 \"llu\"\n#define PRIx64 \"llx\"\n"
	 "#define PRIX64 \"llX\"\n"
	 "#define PRIdPTR \"d\"\n#define PRIiPTR \"i\"\n#define PRIuPTR \"u\"\n#define PRIxPTR \"x\"\n"
	 "#define PRIXPTR \"X\"\n"
	 "#define PRIdMAX \"lld\"\n#define PRIiMAX \"lli\"\n#define PRIuMAX \"llu\"\n#define PRIxMAX \"llx\"\n"
	 "#define PRIXMAX \"llX\"\n"},
	/* The hosted headers below declare what C11 7 says they declare, and no
	 * more than vendor headers were seen to use. */
	{"stdio.h",
	 "#pragma once\n#include <stddef.h>\n#include <stdarg.h>\n"
	 "typedef struct __mote_FILE FILE;\ntypedef long fpos_t;\n"
	 "extern FILE *stdin;\nextern FILE *stdout;\nextern FILE *stderr;\n"
	 "#define EOF (-1)\n#define BUFSIZ 1024\n#define SEEK_SET 0\n#define SEEK_CUR 1\n#define SEEK_END 2\n"
	 "int printf(const char *restrict, ...);\nint fprintf(FILE *restrict, const char *restrict, ...);\n"
	 "int sprintf(char *restrict, const char *restrict, ...);\n"
	 "int snprintf(char *restrict, size_t, const char *restrict, ...);\n"
	 "int vprintf(const char *restrict, va_list);\nint vfprintf(FILE *restrict, const char *restrict, va_list);\n"
	 "int vsprintf(char *restrict, const char *restrict, va_list);\n"
	 "int vsnprintf(char *restrict, size_t, const char *restrict, va_list);\n"
	 "int scanf(const char *restrict, ...);\nint sscanf(const char *restrict, const char *restrict, ...);\n"
	 "int fputc(int, FILE *);\nint fputs(const char *restrict, FILE *restrict);\nint putc(int, FILE *);\n"
	 "int putchar(int);\nint puts(const char *);\nint fgetc(FILE *);\nint getc(FILE *);\nint getchar(void);\n"
	 "char *fgets(char *restrict, int, FILE *restrict);\nint ungetc(int, FILE *);\n"
	 "FILE *fopen(const char *restrict, const char *restrict);\nint fclose(FILE *);\nint fflush(FILE *);\n"
	 "size_t fread(void *restrict, size_t, size_t, FILE *restrict);\n"
	 "size_t fwrite(const void *restrict, size_t, size_t, FILE *restrict);\n"
	 "int fseek(FILE *, long, int);\nlong ftell(FILE *);\nvoid rewind(FILE *);\nint feof(FILE *);\n"
	 "int ferror(FILE *);\nvoid clearerr(FILE *);\nvoid perror(const char *);\nint remove(const char *);\n"
	 "int rename(const char *, const char *);\n"},
	{"stdlib.h",
	 "#pragma once\n#include <stddef.h>\n"
	 "typedef struct { int quot; int rem; } div_t;\ntypedef struct { long quot; long rem; } ldiv_t;\n"
	 "typedef struct { long long quot; long long rem; } lldiv_t;\n"
	 "#define EXIT_SUCCESS 0\n#define EXIT_FAILURE 1\n#define RAND_MAX __INT_MAX__\n"
	 "void *malloc(size_t);\nvoid *calloc(size_t, size_t);\nvoid *realloc(void *, size_t);\nvoid free(void *);\n"
	 "void *aligned_alloc(size_t, size_t);\n"
	 "_Noreturn void abort(void);\n_Noreturn void exit(int);\n_Noreturn void _Exit(int);\n"
	 "int atexit(void (*)(void));\nchar *getenv(const char *);\nint system(const char *);\n"
	 "int atoi(const char *);\nlong atol(const char *);\nlong long atoll(const char *);\n"
	 "double atof(const char *);\ndouble strtod(const char *restrict, char **restrict);\n"
	 "float strtof(const char *restrict, char **restrict);\n"
	 "long strtol(const char *restrict, char **restrict, int);\n"
	 "long long strtoll(const char *restrict, char **restrict, int);\n"
	 "unsigned long strtoul(const char *restrict, char **restrict, int);\n"
	 "unsigned long long strtoull(const char *restrict, char **restrict, int);\n"
	 "int rand(void);\nvoid srand(unsigned);\nint abs(int);\nlong labs(long);\nlong long llabs(long long);\n"
	 "div_t div(int, int);\nldiv_t ldiv(long, long);\nlldiv_t lldiv(long long, long long);\n"
	 "void qsort(void *, size_t, size_t, int (*)(const void *, const void *));\n"
	 "void *bsearch(const void *, const void *, size_t, size_t, int (*)(const void *, const void *));\n"},
	{"string.h",
	 "#pragma once\n#include <stddef.h>\n"
	 "void *memcpy(void *restrict, const void *restrict, size_t);\nvoid *memmove(void *, const void *, size_t);\n"
	 "void *memset(void *, int, size_t);\nint memcmp(const void *, const void *, size_t);\n"
	 "void *memchr(const void *, int, size_t);\nsize_t strlen(const char *);\n"
	 "char *strcpy(char *restrict, const char *restrict);\nchar *strncpy(char *restrict, const char *restrict, size_t);\n"
	 "char *strcat(char *restrict, const char *restrict);\nchar *strncat(char *restrict, const char *restrict, size_t);\n"
	 "int strcmp(const char *, const char *);\nint strncmp(const char *, const char *, size_t);\n"
	 "char *strchr(const char *, int);\nchar *strrchr(const char *, int);\nchar *strstr(const char *, const char *);\n"
	 "size_t strspn(const char *, const char *);\nsize_t strcspn(const char *, const char *);\n"
	 "char *strpbrk(const char *, const char *);\nchar *strtok(char *restrict, const char *restrict);\n"
	 "char *strerror(int);\n"},
	{"errno.h", "#pragma once\nint *__errno(void);\n#define errno (*__errno())\n"},
	/* C11 7.29, as far as vendor headers use it (SDL3's SDL_stdinc.h) */
	{"wchar.h",
	 "#pragma once\n#include <stddef.h>\n#include <stdarg.h>\n"
	 "typedef unsigned int wint_t;\ntypedef struct { int __count; unsigned int __value; } mbstate_t;\n"
	 "#define WEOF ((wint_t)-1)\n#define WCHAR_MAX __WCHAR_MAX__\n"
	 "size_t wcslen(const wchar_t *);\nint wcscmp(const wchar_t *, const wchar_t *);\n"
	 "int wcsncmp(const wchar_t *, const wchar_t *, size_t);\n"
	 "wchar_t *wcscpy(wchar_t *restrict, const wchar_t *restrict);\n"
	 "wchar_t *wcsncpy(wchar_t *restrict, const wchar_t *restrict, size_t);\n"
	 "wchar_t *wcschr(const wchar_t *, wchar_t);\nwchar_t *wcsstr(const wchar_t *, const wchar_t *);\n"
	 "wchar_t *wmemcpy(wchar_t *restrict, const wchar_t *restrict, size_t);\n"
	 "wchar_t *wmemset(wchar_t *, wchar_t, size_t);\n"},
	/* time_t is 64 bits, as newlib (since 3.0) and the BSDs have it */
	{"time.h",
	 "#pragma once\n#include <stddef.h>\n"
	 "typedef long long time_t;\ntypedef unsigned long clock_t;\n"
	 "struct tm { int tm_sec; int tm_min; int tm_hour; int tm_mday; int tm_mon; int tm_year; int tm_wday;\n"
	 "  int tm_yday; int tm_isdst; };\n"
	 "struct timespec { time_t tv_sec; long tv_nsec; };\n"
	 "clock_t clock(void);\ntime_t time(time_t *);\ndouble difftime(time_t, time_t);\ntime_t mktime(struct tm *);\n"
	 "struct tm *gmtime(const time_t *);\nstruct tm *localtime(const time_t *);\n"
	 "size_t strftime(char *restrict, size_t, const char *restrict, const struct tm *restrict);\n"},
	/* POSIX's, as far as vendor headers use them */
	{"sys/types.h",
	 "#pragma once\n#include <stddef.h>\n#include <stdint.h>\n"
	 "typedef __PTRDIFF_TYPE__ ssize_t;\ntypedef long off_t;\ntypedef int pid_t;\ntypedef unsigned short uid_t;\n"
	 "typedef unsigned short gid_t;\ntypedef unsigned int mode_t;\ntypedef long suseconds_t;\n"
	 "typedef unsigned long useconds_t;\ntypedef long long time_t;\ntypedef unsigned long clock_t;\n"
	 "typedef unsigned char u_char;\ntypedef unsigned short u_short;\ntypedef unsigned int u_int;\n"
	 "typedef unsigned long u_long;\ntypedef unsigned short ushort;\ntypedef unsigned int uint;\n"
	 "typedef unsigned long ulong;\n"
	 "typedef uint8_t u_int8_t;\ntypedef uint16_t u_int16_t;\ntypedef uint32_t u_int32_t;\n"
	 "typedef uint64_t u_int64_t;\n"},
	{"sys/time.h",
	 "#pragma once\n#include <sys/types.h>\n#include <time.h>\n"
	 "struct timeval { time_t tv_sec; suseconds_t tv_usec; };\n"
	 "struct timezone { int tz_minuteswest; int tz_dsttime; };\n"
	 "int gettimeofday(struct timeval *restrict, void *restrict);\n"},
	{"sys/param.h",
	 "#pragma once\n#include <sys/types.h>\n"
	 "#define MIN(a, b) (((a) < (b)) ? (a) : (b))\n#define MAX(a, b) (((a) > (b)) ? (a) : (b))\n"},
	/* newlib's and the BSDs' <sys/cdefs.h>, as far as vendor headers lean on it */
	{"sys/cdefs.h",
	 "#pragma once\n"
	 "#define __CONCAT1(x, y) x ## y\n#define __CONCAT(x, y) __CONCAT1(x, y)\n"
	 "#define __STRING(x) #x\n#define __XSTRING(x) __STRING(x)\n"
	 "#define __P(protos) protos\n#define __BEGIN_DECLS\n#define __END_DECLS\n"
	 "#define __GNUC_PREREQ__(ma, mi) (__GNUC__ > (ma) || (__GNUC__ == (ma) && __GNUC_MINOR__ >= (mi)))\n"
	 "#define __unused __attribute__((__unused__))\n#define __used __attribute__((__used__))\n"
	 "#define __packed __attribute__((__packed__))\n#define __aligned(x) __attribute__((__aligned__(x)))\n"
	 "#define __section(x) __attribute__((__section__(x)))\n"
	 "#define __always_inline __inline__ __attribute__((__always_inline__))\n"
	 "#define __noinline __attribute__((__noinline__))\n#define __weak_symbol __attribute__((__weak__))\n"
	 "#define __dead2 __attribute__((__noreturn__))\n#define __pure2 __attribute__((__const__))\n"
	 "#define __pure __attribute__((__pure__))\n"
	 "#define __printflike(f, v) __attribute__((__format__(__printf__, f, v)))\n"
	 "#define __scanflike(f, v) __attribute__((__format__(__scanf__, f, v)))\n"
	 "#define __result_use_check __attribute__((__warn_unused_result__))\n"
	 "#define __predict_true(e) __builtin_expect((e), 1)\n#define __predict_false(e) __builtin_expect((e), 0)\n"
	 "#define __restrict restrict\n"},
	{"assert.h",
	 "#undef assert\n#define assert(e) ((void)0)\n"
	 "#ifndef static_assert\n#define static_assert _Static_assert\n#endif\n"},
};

const char *cparse_builtin_header(const char *name)
{
	for (size_t i = 0; i < sizeof headers / sizeof headers[0]; i++)
		if (!strcmp(headers[i].name, name))
			return headers[i].text;
	return NULL;
}
