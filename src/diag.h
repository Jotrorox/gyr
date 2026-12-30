#ifndef GYR_DIAG_H
#define GYR_DIAG_H

#include <stddef.h>
#include <stdint.h>
#include "arena.h"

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
	uint8_t loaded, gyr;   /* file system input, parsed as Gyr source */
	uint8_t overlay;      /* from the editor instead of the file system */
	uint8_t evaluated;    /* a function here ran during compile-time evaluation */
};

void diag_mark_evaluated(uint32_t file);

/* Temporarily append files, preserving all live file IDs. */
struct diag_scope {
	arena saved;
	uint32_t first;
};
void diag_scope_begin(struct diag_scope *scope);
void diag_scope_end(const struct diag_scope *scope);
/* Exchange an edited source and its baseline while queries borrow the tree. */
void diag_swap_files(uint32_t a, uint32_t b);

/* Registers text (copied) under name; returns the file id. */
uint32_t diag_add_file(const char *name, const char *text, size_t len);

/* Watch mode observes inputs before they are read, including missing
 * paths and directory probes that can affect module discovery. */
typedef void (*diag_input_fn)(void *ctx, const char *path);
void diag_set_input_observer(diag_input_fn fn, void *ctx);
void diag_input(const char *path);

/* Reads path and registers it. Returns the file id, or -1 after printing an
 * error if the file cannot be read. */
int diag_load_file(const char *path);
int diag_load_gyr(const char *path);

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
/* While prefix is set, a warning outside the files whose name starts with
 * it is neither printed nor counted: the second pass of a program whose
 * shader engine writes source (docs/shader.md §13). NULL: off. */
void diag_keep_warnings(const char *prefix);

int diag_error_count(void);
int diag_warning_count(void);

/* The cache's speculative pass (docs/cache.md §3.4): between diag_hold()
 * and diag_unhold() every message is counted and none is printed (nor
 * passed to a sink); diag_unhold(h, 1) forgets the counts again, so a
 * pass that turned out to report something can be run again for real. */
struct diag_held {
	int errors, warnings, last_suppressed, held;
};
void diag_hold(struct diag_held *h);
void diag_unhold(const struct diag_held *h, int forget);

/* Prints "N errors generated." and "N warnings generated." if any were
 * reported. */
void diag_summary(void);

/* Drops all files and resets counters (for tests, and gyr lsp before
 * each check). */
void diag_reset(void);

/* The number of files registered since the last diag_reset(). */
uint32_t diag_file_count(void);

/* gyr lsp (docs/lsp.md §4). A sink, when set, receives every error,
 * note and warning instead of stderr: level is "error", "note" or
 * "warning", sp.file is UINT32_MAX for one without a location, and msg is
 * the formatted message (valid during the call). The counting and the
 * DIAG_MAX_ERRORS cap are the same; the "too many errors" line is not
 * passed on. NULL restores stderr. */
typedef void (*diag_sink_fn)(void *ctx, const char *level, span sp, const char *msg);
void diag_set_sink(diag_sink_fn fn, void *ctx);

/* gyr lsp's overlay (docs/lsp.md §4): when set, diag_load_file() asks
 * read(ctx, path) first; a non-NULL result (with its length in *len) is
 * the file's text instead of what is on disk. NULL turns it off. */
typedef const char *(*diag_reader_fn)(void *ctx, const char *path, size_t *len);
void diag_set_reader(diag_reader_fn fn, void *ctx);

#endif
