#include "diag.h"
#include "arena.h"

#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static arena diag_arena;
static struct source_file *files;
static uint32_t nfiles, files_cap;

static int nerrors;
static int nrepeated;        /* of them, those that repeat a printed one */
/* The errors printed, by where they are and what they say. */
static struct { span sp; uint64_t text; } printed[DIAG_MAX_ERRORS];
static int nprinted;
static int nwarnings;
static int last_suppressed;  /* notes follow the fate of their error */
static diag_sink_fn sink;    /* gyr lsp: diagnostics go here, not to stderr */
static void *sink_ctx;
static int held;             /* diag_hold(): counted, not printed */
static diag_reader_fn reader;  /* gyr lsp: open documents over the disk */
static void *reader_ctx;

void diag_set_sink(diag_sink_fn fn, void *ctx)
{
	sink = fn;
	sink_ctx = ctx;
}

void diag_set_reader(diag_reader_fn fn, void *ctx)
{
	reader = fn;
	reader_ctx = ctx;
}

uint32_t diag_file_count(void)
{
	return nfiles;
}

void diag_scope_begin(struct diag_scope *scope)
{
	scope->first = nfiles;
	scope->saved = diag_arena;
	diag_arena = (arena){0};
}

void diag_scope_end(const struct diag_scope *scope)
{
	arena_free(&diag_arena);
	diag_arena = scope->saved;
	nfiles = scope->first;
}

void diag_swap_files(uint32_t a, uint32_t b)
{
	assert(a < nfiles && b < nfiles);
	struct source_file tmp = files[a];
	files[a] = files[b];
	files[b] = tmp;
}

void diag_mark_evaluated(uint32_t file)
{
	if (file < nfiles)
		files[file].evaluated = 1;
}

DIAG_PRINTF(3, 0)
static void to_sink(const char *level, span sp, const char *fmt, va_list ap)
{
	char msg[1024];
	vsnprintf(msg, sizeof msg, fmt, ap);
	sink(sink_ctx, level, sp, msg);
}

uint32_t diag_add_file(const char *name, const char *text, size_t len)
{
	if (len > UINT32_MAX - 1) {
		fprintf(stderr, "gyr: %s: file too large\n", name);
		exit(2);
	}
	if (nfiles == files_cap) {
		files_cap = files_cap ? files_cap * 2 : 8;
		files = realloc(files, files_cap * sizeof *files);
		if (!files) {
			fputs("gyr: out of memory\n", stderr);
			abort();
		}
	}

	struct source_file *f = &files[nfiles];
	f->name = arena_strndup(&diag_arena, name, strlen(name));
	f->text = arena_strndup(&diag_arena, text, len);
	f->len = (uint32_t)len;

	uint32_t n = 1;
	for (size_t i = 0; i < len; i++)
		n += text[i] == '\n';
	f->line_starts = arena_alloc(&diag_arena, n * sizeof *f->line_starts);
	f->line_starts[0] = 0;
	f->nlines = 1;
	f->loaded = f->gyr = f->overlay = f->evaluated = 0;
	for (size_t i = 0; i < len; i++)
		if (text[i] == '\n')
			f->line_starts[f->nlines++] = (uint32_t)i + 1;

	return nfiles++;
}

int diag_load_gyr(const char *path)
{
	int id = diag_load_file(path);
	if (id >= 0)
		files[id].gyr = 1;
	return id;
}

static diag_input_fn input_observer;
static void *input_ctx;

void diag_set_input_observer(diag_input_fn fn, void *ctx)
{
	input_observer = fn;
	input_ctx = ctx;
}

void diag_input(const char *path)
{
	if (input_observer) {
		int saved = errno;
		input_observer(input_ctx, path);
		errno = saved;
	}
}

int diag_load_file(const char *path)
{
	diag_input(path);
	if (reader) {
		size_t olen;
		const char *text = reader(reader_ctx, path, &olen);
		if (text) {
			uint32_t id = diag_add_file(path, text, olen);
			files[id].loaded = files[id].overlay = 1;
			return (int)id;
		}
	}
	FILE *fp = fopen(path, "rb");
	if (!fp) {
		error_plain("cannot open '%s': %s", path, strerror(errno));
		return -1;
	}

	size_t cap = 4096, len = 0;
	char *buf = malloc(cap);
	for (;;) {
		if (!buf) {
			fputs("gyr: out of memory\n", stderr);
			abort();
		}
		len += fread(buf + len, 1, cap - len, fp);
		if (len < cap)
			break;
		cap *= 2;
		buf = realloc(buf, cap);
	}
	int bad = ferror(fp);
	fclose(fp);
	if (bad) {
		free(buf);
		error_plain("cannot read '%s'", path);
		return -1;
	}

	uint32_t id = diag_add_file(path, buf, len);
	files[id].loaded = 1;
	free(buf);
	return (int)id;
}

const struct source_file *diag_file(uint32_t file)
{
	assert(file < nfiles);
	return &files[file];
}

static uint32_t line_index(const struct source_file *f, uint32_t offset)
{
	uint32_t lo = 0, hi = f->nlines;  /* last line start <= offset */
	while (hi - lo > 1) {
		uint32_t mid = lo + (hi - lo) / 2;
		if (f->line_starts[mid] <= offset)
			lo = mid;
		else
			hi = mid;
	}
	return lo;
}

void diag_line_col(uint32_t file, uint32_t offset, uint32_t *line, uint32_t *col)
{
	const struct source_file *f = diag_file(file);
	if (offset > f->len)
		offset = f->len;
	uint32_t li = line_index(f, offset);
	*line = li + 1;
	*col = offset - f->line_starts[li] + 1;
}

static int digits(uint32_t n)
{
	int d = 1;
	while (n >= 10) {
		n /= 10;
		d++;
	}
	return d;
}

static void print_excerpt(span sp)
{
	const struct source_file *f = diag_file(sp.file);
	uint32_t start = sp.start > f->len ? f->len : sp.start;
	uint32_t li = line_index(f, start);
	uint32_t ls = f->line_starts[li];
	uint32_t le = ls;
	while (le < f->len && f->text[le] != '\n')
		le++;
	uint32_t text_end = le;
	if (text_end > ls && f->text[text_end - 1] == '\r')
		text_end--;

	/* Clamp the range to the first line; always show at least one caret. */
	uint32_t end = sp.end < start ? start : sp.end;
	if (end > le)
		end = le;
	if (end <= start)
		end = start + 1;

	int w = digits(li + 1);
	if (w < 4)
		w = 4;

	fprintf(stderr, "%*u | %.*s\n", w, li + 1, (int)(text_end - ls), f->text + ls);
	fprintf(stderr, "%*s | ", w, "");
	for (uint32_t i = ls; i < start; i++)
		fputc(f->text[i] == '\t' ? '\t' : ' ', stderr);
	fputc('^', stderr);
	for (uint32_t i = start + 1; i < end; i++)
		fputc('~', stderr);
	fputc('\n', stderr);
}

DIAG_PRINTF(3, 0)
static void emit(const char *level, span sp, const char *fmt, va_list ap)
{
	if (held)
		return;
	if (sink) {
		to_sink(level, sp, fmt, ap);
		return;
	}
	const struct source_file *f = diag_file(sp.file);
	uint32_t line, col;
	diag_line_col(sp.file, sp.start, &line, &col);
	fprintf(stderr, "%s:%u:%u: %s: ", f->name, line, col, level);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	print_excerpt(sp);
}

/* Counts an error; returns 1 if it should be printed. */
static int admit_error(void)
{
	nerrors++;
	if (nerrors - nrepeated <= DIAG_MAX_ERRORS) {
		last_suppressed = 0;
		return 1;
	}
	if (nerrors - nrepeated == DIAG_MAX_ERRORS + 1 && !sink && !held)
		fprintf(stderr, "gyr: too many errors (limit %d), further errors suppressed\n",
			DIAG_MAX_ERRORS);
	last_suppressed = 1;
	return 0;
}

/* Was this error printed before, at the same place? A loop over a type's
 * fields and a #[reflect] fn are checked once for each field and type
 * (reflect.h), and a mistake in them is one mistake. It counts, so that the
 * pass that finds it stops, but is not printed again. */
DIAG_PRINTF(2, 0)
static int repeats(span sp, const char *fmt, va_list ap)
{
	char msg[1024];
	uint64_t h = 14695981039346656037u;
	if (held)
		return 0;
	vsnprintf(msg, sizeof msg, fmt, ap);
	for (const char *s = msg; *s; s++)
		h = (h ^ (unsigned char)*s) * 1099511628211u;
	for (int i = 0; i < nprinted; i++)
		if (printed[i].text == h && printed[i].sp.file == sp.file &&
		    printed[i].sp.start == sp.start && printed[i].sp.end == sp.end) {
			nerrors++;
			nrepeated++;
			last_suppressed = 1;
			return 1;
		}
	if (nprinted < DIAG_MAX_ERRORS) {
		printed[nprinted].sp = sp;
		printed[nprinted++].text = h;
	}
	return 0;
}

void error_at(span sp, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	int again = repeats(sp, fmt, ap);
	va_end(ap);
	if (again || !admit_error())
		return;
	va_start(ap, fmt);
	emit("error", sp, fmt, ap);
	va_end(ap);
}

void note_at(span sp, const char *fmt, ...)
{
	if (last_suppressed)
		return;
	va_list ap;
	va_start(ap, fmt);
	emit("note", sp, fmt, ap);
	va_end(ap);
}

void error_plain(const char *fmt, ...)
{
	if (!admit_error())
		return;
	if (held)
		return;
	va_list ap;
	va_start(ap, fmt);
	if (sink) {
		to_sink("error", (span){UINT32_MAX, 0, 0}, fmt, ap);
		va_end(ap);
		return;
	}
	fputs("gyr: error: ", stderr);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
}

/* docs/shader.md §13: the second pass of a program prints only the
 * warnings of the generated files, the first printed the others. */
static const char *keep_warnings;

void diag_keep_warnings(const char *prefix)
{
	keep_warnings = prefix;
}

static int warning_dropped(span sp)
{
	if (!keep_warnings)
		return 0;
	const struct source_file *f = sp.file == UINT32_MAX ? NULL : diag_file(sp.file);
	int keep = f && f->name && !strncmp(f->name, keep_warnings, strlen(keep_warnings));
	if (!keep)
		last_suppressed = 1;   /* and its notes */
	return !keep;
}

void warning_at(span sp, const char *fmt, ...)
{
	if (warning_dropped(sp))
		return;
	nwarnings++;
	last_suppressed = nwarnings > DIAG_MAX_ERRORS;
	if (last_suppressed)
		return;
	va_list ap;
	va_start(ap, fmt);
	emit("warning", sp, fmt, ap);
	va_end(ap);
}

void warning_plain(const char *fmt, ...)
{
	if (warning_dropped((span){UINT32_MAX, 0, 0}))
		return;
	nwarnings++;
	last_suppressed = nwarnings > DIAG_MAX_ERRORS;
	if (last_suppressed)
		return;
	if (held)
		return;
	va_list ap;
	va_start(ap, fmt);
	if (sink) {
		to_sink("warning", (span){UINT32_MAX, 0, 0}, fmt, ap);
		va_end(ap);
		return;
	}
	fputs("gyr: warning: ", stderr);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
}

int diag_error_count(void)
{
	return nerrors;
}

void diag_hold(struct diag_held *h)
{
	h->errors = nerrors;
	h->warnings = nwarnings;
	h->last_suppressed = last_suppressed;
	h->held = held;
	held = 1;
}

void diag_unhold(const struct diag_held *h, int forget)
{
	held = h->held;
	if (forget) {
		nerrors = h->errors;
		nwarnings = h->warnings;
		last_suppressed = h->last_suppressed;
	}
}

int diag_warning_count(void)
{
	return nwarnings;
}

void diag_summary(void)
{
	int n = nerrors - nrepeated;
	if (n)
		fprintf(stderr, "%d error%s generated.\n", n, n == 1 ? "" : "s");
	if (nwarnings)
		fprintf(stderr, "%d warning%s generated.\n", nwarnings, nwarnings == 1 ? "" : "s");
}

void diag_reset(void)
{
	free(files);
	files = NULL;
	nfiles = files_cap = 0;
	arena_free(&diag_arena);
	nerrors = 0;
	nrepeated = nprinted = 0;
	nwarnings = 0;
	last_suppressed = 0;
}
