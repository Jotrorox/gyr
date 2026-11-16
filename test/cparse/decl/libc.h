// mote: cparse
// The bundled hosted headers declare what vendor headers mention of the
// C library: FILE, va_list, the string and allocation functions.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <inttypes.h>
#include <sys/types.h>
#include <sys/time.h>
#include <errno.h>
typedef int (*vprintf_like_t)(const char *, va_list);
vprintf_like_t set_vprintf(vprintf_like_t func);
void log_write(int level, const char *tag, const char *format, ...) __attribute__((format(printf, 3, 4)));
void log_writev(int level, const char *tag, const char *format, va_list args);
extern FILE *log_file;
struct stamp { struct timeval tv; time_t seconds; ssize_t n; off_t at; };
#define FMT "value " PRIu32 " and " PRId64 "\n"
#define THE_END EOF
