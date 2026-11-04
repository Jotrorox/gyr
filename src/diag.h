#ifndef MOTE_DIAG_H
#define MOTE_DIAG_H

#include <stddef.h>
#include <stdint.h>

/* Source map and diagnostics.
 *
 * Files are registered with the source map and identified by a small
 * integer. A span is a half-open byte range [start, end) in one file.
 * error_at() prints
 *
 *     file:line:col: error: message
 *       12 | the source line
 *          |     ^~~~~
 *
 * to stderr. Errors are collected, not fatal: after DIAG_MAX_ERRORS the
 * rest are counted but suppressed. The pass that produced them decides
 * whether to continue, using diag_error_count(). */

#define DIAG_MAX_ERRORS 20

typedef struct span {
	uint32_t file;
	uint32_t start;
	uint32_t end;
} span;

struct source_file {
	const char *name;
	const char *text;     /* NUL-terminated */
	uint32_t len;
	uint32_t *line_starts;
	uint32_t nlines;
};

/* Registers text (copied) under name; returns the file id. */
uint32_t diag_add_file(const char *name, const char *text, size_t len);

/* Reads path and registers it. Returns the file id, or -1 after printing an
 * error if the file cannot be read. */
int diag_load_file(const char *path);

const struct source_file *diag_file(uint32_t file);

/* 1-based line and column (in bytes) of a byte offset. */
void diag_line_col(uint32_t file, uint32_t offset, uint32_t *line, uint32_t *col);

#if defined(__GNUC__) || defined(__clang__)
#define DIAG_PRINTF(f, a) __attribute__((format(printf, f, a)))
#else
#define DIAG_PRINTF(f, a)
#endif

void error_at(span sp, const char *fmt, ...) DIAG_PRINTF(2, 3);
/* Secondary location attached to the preceding error. */
void note_at(span sp, const char *fmt, ...) DIAG_PRINTF(2, 3);
/* Error without a source location (bad file, bad option, ...). */
void error_plain(const char *fmt, ...) DIAG_PRINTF(1, 2);
/* A warning: printed like an error with "warning:", but not counted as
 * one, so the pass goes on and the exit code is not affected. After
 * DIAG_MAX_ERRORS warnings the rest are counted but suppressed. Notes
 * after it attach to it. */
void warning_at(span sp, const char *fmt, ...) DIAG_PRINTF(2, 3);
/* A warning without a source location (the simulator's run-time
 * warnings); counted like warning_at. */
void warning_plain(const char *fmt, ...) DIAG_PRINTF(1, 2);

int diag_error_count(void);
int diag_warning_count(void);

/* Prints "N errors generated." and "N warnings generated." if any were
 * reported. */
void diag_summary(void);

/* Drops all files and resets counters (for tests). */
void diag_reset(void);

#endif
