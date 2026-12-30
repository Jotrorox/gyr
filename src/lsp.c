/* gyr lsp: the language server (docs/lsp.md). JSON-RPC over stdin and
 * stdout with Content-Length framing; every open document is an overlay
 * over the file system for the front end, which runs on every change and
 * whose diagnostics are published per file. Editor queries read the last
 * checked tree or check another root on demand.
 *
 * Like the file I/O of diag.c and driver.c, this is infrastructure under
 * the passes: the documents and the messages are malloc'd buffers that
 * live as long as the client keeps them; everything a check makes is in
 * an arena freed before the next one. */

#define _XOPEN_SOURCE 700  /* realpath, clock_gettime, getrusage */
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE   /* ru_maxrss, which macOS hides from strict POSIX */
#endif

#include "driver.h"
#include "cache.h"
#include "diag.h"
#include "json.h"
#include "ir.h"
#include "manifest.h"
#include "path.h"
#include "resolve.h"
#include "roots.h"
#include "types.h"

#include "comptime.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define LSP_MAX_DOCS 64         /* open documents */
#define LSP_MAX_HEADER 1024     /* bytes of one header line */
#define LSP_MAX_PATH 4096

/* JSON-RPC and LSP error codes. */
enum {
	RPC_PARSE_ERROR = -32700,
	RPC_INVALID_REQUEST = -32600,
	RPC_METHOD_NOT_FOUND = -32601,
	RPC_INVALID_PARAMS = -32602,
	RPC_NOT_INITIALIZED = -32002,
};

struct doc {
	char *uri;              /* as the client sent it */
	char *path;             /* the file path it names, absolute; NULL: not a file: URI */
	char *real;             /* realpath of path when the file exists, else path */
	char *text;             /* the buffer, NUL-terminated */
	size_t len;
	char *cover;            /* the root whose last check loaded this file, or NULL */
	int fresh;              /* opened since the last publication: it gets one, [] if clean */
};

struct range {
	uint32_t l0, c0, l1, c1;
};

struct related {
	const char *uri;
	struct range r;
	const char *msg;
};

struct diagnostic {
	const char *uri;
	struct range r;
	int severity;           /* 1 error, 2 warning */
	const char *msg;
	struct related *rel;
	uint32_t nrel, caprel;
};

/* Files of the live program, indexed by source map ID. */
struct loaded {
	const char *real;
	const char *uri;
};

/* The roots a local of the live program may hold (from roots_observe). */
struct rootinfo {
	struct decl *d;
	char *text;
};

/* What was last published for a URI. */
struct published {
	char *uri;
	char *json;             /* the diagnostics array */
};

/* A successful edit borrows the baseline's declaration identities. The
 * query view lasts until the next check, never across two edits. */
struct edited_item {
	struct node **slot, *old, *fresh;
	struct edited_item *next;
};

struct edited_binding {
	struct node *item, *init;
	struct cval *value;
	struct edited_binding *next;
};

struct edited_file {
	uint32_t old, fresh;
	struct edited_file *next;
};

struct moved_span {
	span *slot, old, fresh;
	struct moved_span *next;
};

struct query_view {
	arena a;
	struct diag_scope scope;
	struct edited_file *files;
	struct edited_item *items;
	struct edited_binding *bindings;
	struct moved_span *moves;
	uint32_t nbindings;
	int active, stale;
};

struct server {
	const struct opts *o;
	struct doc docs[LSP_MAX_DOCS];
	int ndocs;
	int initialized, shut_down;
	char *workspace;  /* initialize.rootUri, when it names a local directory */
	int utf8;               /* position encoding: 1 utf-8, 0 utf-16 */
	int profile;            /* --profile: each check's time and RSS on stderr */
	struct jw out;
	/* The cycle: every check after one change, and what they reported. */
	arena cycle;
	struct diagnostic *diags;
	uint32_t ndiags, capdiags;
	const char *cur_root;   /* the root of the check running (cycle arena) */
	const char *cur_root_uri;
	/* The live program: the last check's, kept for hover and definition. */
	int live;
	struct program prog;
	struct query_view view;
	arena live_a;
	const char *live_root;  /* live arena */
	struct loaded *files;
	uint32_t nfiles, capfiles;
	struct rootinfo *roots;
	uint32_t nroots, caproots;
	/* What is published now. */
	struct published *pub;
	uint32_t npub, cappub;
	uint32_t checks;
	/* Recent successful diagnostic checks, never pointers into an old tree. */
	uint8_t clean[LSP_MAX_DOCS][SHA256_LEN], key[SHA256_LEN];
	uint32_t nclean, next_clean, keyed_files;
	int keyed, reused, baseline, query;
	uint8_t graph[SHA256_LEN];
	size_t baseline_names;
};

/* ---- small helpers ------------------------------------------------------- */

static char *xstrdup(const char *s)
{
	size_t n = strlen(s);
	char *d = malloc(n + 1);
	if (!d)
		abort();
	memcpy(d, s, n + 1);
	return d;
}

static void *grow(arena *a, void *p, uint32_t n, uint32_t *cap, size_t sz)
{
	if (n < *cap)
		return p;
	uint32_t c = *cap ? *cap * 2 : 8;
	void *q = arena_alloc(a, c * sz);
	if (n)
		memcpy(q, p, n * sz);
	*cap = c;
	return q;
}

/* realpath of path, or path made absolute when it does not exist. */
static char *canonical(const char *path)
{
	char *r = realpath(path, NULL);
	if (r)
		return r;
	if (path_is_abs(path))
		return xstrdup(path);
	char cwd[LSP_MAX_PATH];
	if (!getcwd(cwd, sizeof cwd))
		return xstrdup(path);
	size_t n = strlen(cwd) + strlen(path) + 2;
	char *a = malloc(n);
	if (!a)
		abort();
	snprintf(a, n, "%s/%s", cwd, path);
	return a;
}

/* file:///a%20b → /a b; NULL for any other URI. */
static char *uri_path(const char *uri)
{
	if (strncmp(uri, "file://", 7) != 0)
		return NULL;
	const char *p = uri + 7;
	if (!strncmp(p, "localhost/", 10))
		p += 9;
	if (*p != '/')
		return NULL;
	char *out = malloc(strlen(p) + 1);
	if (!out)
		abort();
	size_t n = 0;
	for (; *p; p++) {
		int h1, h2;
		if (*p == '%' && p[1] && p[2] &&
		    (h1 = (p[1] >= '0' && p[1] <= '9') ? p[1] - '0' : (p[1] | 32) >= 'a' && (p[1] | 32) <= 'f' ? (p[1] | 32) - 'a' + 10 : -1) >= 0 &&
		    (h2 = (p[2] >= '0' && p[2] <= '9') ? p[2] - '0' : (p[2] | 32) >= 'a' && (p[2] | 32) <= 'f' ? (p[2] | 32) - 'a' + 10 : -1) >= 0) {
			out[n++] = (char)(h1 << 4 | h2);
			p += 2;
		} else {
			out[n++] = *p;
		}
	}
	out[n] = '\0';
	if (strlen(out) != n || n == 0) {  /* a %00 */
		free(out);
		return NULL;
	}
#ifdef _WIN32
	/* file:///C:/a (or C%3A) names C:/a */
	if (n >= 3 && out[0] == '/' && ((out[1] | 32) >= 'a' && (out[1] | 32) <= 'z') && out[2] == ':')
		memmove(out, out + 1, n);
#endif
	return out;
}

/* /a b → file:///a%20b, in a. */
static const char *path_uri(arena *a, const char *path)
{
	static const char hex[] = "0123456789ABCDEF";
	size_t n = strlen(path);
	char *u = arena_alloc(a, 8 + 3 * n + 1), *q = u;
	memcpy(q, "file://", 7);
	q += 7;
	int drive = 0;
#ifdef _WIN32
	/* C:/a → file:///C:/a, the drive's colon as it is */
	drive = n >= 2 && ((path[0] | 32) >= 'a' && (path[0] | 32) <= 'z') && path[1] == ':';
	if (drive)
		*q++ = '/';
#endif
	for (const unsigned char *p = (const unsigned char *)path; *p; p++) {
		unsigned c = *p;
		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
		    c == '/' || c == '-' || c == '.' || c == '_' || c == '~' ||
		    (drive && p == (const unsigned char *)path + 1)) {
			*q++ = (char)c;
		} else {
			*q++ = '%';
			*q++ = hex[c >> 4];
			*q++ = hex[c & 15];
		}
	}
	*q = '\0';
	return u;
}

static struct doc *doc_by_uri(struct server *s, const char *uri)
{
	for (int i = 0; i < s->ndocs; i++)
		if (!strcmp(s->docs[i].uri, uri))
			return &s->docs[i];
	return NULL;
}

static struct doc *doc_by_real(struct server *s, const char *real)
{
	for (int i = 0; i < s->ndocs; i++)
		if (s->docs[i].real && !strcmp(s->docs[i].real, real))
			return &s->docs[i];
	return NULL;
}

/* The URI diagnostics of the file at real go to: the open document's own
 * URI when it is open (clients match by string), else file://real. */
static const char *real_uri(struct server *s, arena *a, const char *real)
{
	struct doc *d = doc_by_real(s, real);
	return d ? arena_strndup(a, d->uri, strlen(d->uri)) : path_uri(a, real);
}

/* ---- positions (docs/lsp.md §3) ------------------------------------------ */

/* The length of the UTF-8 sequence at s[0..n): 1 for an invalid byte. */
static size_t u8len(const unsigned char *s, size_t n)
{
	unsigned c = s[0];
	size_t k = c < 0x80 ? 1 : c >= 0xC2 && c <= 0xDF ? 2 : c >= 0xE0 && c <= 0xEF ? 3
		: c >= 0xF0 && c <= 0xF4 ? 4 : 1;
	if (k > n)
		return 1;
	for (size_t i = 1; i < k; i++)
		if ((s[i] & 0xC0) != 0x80)
			return 1;
	return k;
}

/* Code units of text[from..to) in the server's encoding. */
static uint32_t units(const struct server *s, const char *text, size_t from, size_t to)
{
	uint32_t u = 0;
	for (size_t i = from; i < to;) {
		size_t k = u8len((const unsigned char *)text + i, to - i);
		u += s->utf8 ? (uint32_t)k : k == 4 ? 2 : 1;
		i += k;
	}
	return u;
}

/* The byte offset of LSP position (line, ch) in text: past the end of a
 * line is its end (before \r\n), past the last line is the end. */
static size_t offset_of(const struct server *s, const char *text, size_t len, int64_t line,
			int64_t ch)
{
	size_t i = 0;
	for (int64_t l = 0; l < line; l++) {
		const char *nl = memchr(text + i, '\n', len - i);
		if (!nl)
			return len;
		i = (size_t)(nl - text) + 1;
	}
	const char *nl = memchr(text + i, '\n', len - i);
	size_t end = nl ? (size_t)(nl - text) : len;
	if (end > i && text[end - 1] == '\r')
		end--;
	int64_t u = 0;
	while (i < end) {
		size_t k = u8len((const unsigned char *)text + i, end - i);
		int64_t w = s->utf8 ? (int64_t)k : k == 4 ? 2 : 1;
		if (u + w > ch)
			break;
		u += w;
		i += k;
	}
	return i;
}

/* The LSP position of byte off of diag file f. */
static void pos_of(const struct server *s, uint32_t f, uint32_t off, uint32_t *line, uint32_t *ch)
{
	const struct source_file *sf = diag_file(f);
	uint32_t l, c;
	if (off > sf->len)
		off = sf->len;
	diag_line_col(f, off, &l, &c);
	*line = l - 1;
	*ch = units(s, sf->text, off - (c - 1), off);
}

static struct range range_of(const struct server *s, span sp)
{
	struct range r;
	uint32_t end = sp.end < sp.start ? sp.start : sp.end;
	pos_of(s, sp.file, sp.start, &r.l0, &r.c0);
	pos_of(s, sp.file, end, &r.l1, &r.c1);
	return r;
}

static void jw_pos(struct jw *w, uint32_t line, uint32_t ch)
{
	jw_obj(w);
	jw_key(w, "line");
	jw_int(w, line);
	jw_key(w, "character");
	jw_int(w, ch);
	jw_end(w);
}

static void jw_range(struct jw *w, struct range r)
{
	jw_obj(w);
	jw_key(w, "start");
	jw_pos(w, r.l0, r.c0);
	jw_key(w, "end");
	jw_pos(w, r.l1, r.c1);
	jw_end(w);
}

/* ---- output -------------------------------------------------------------- */

static void send(struct server *s)
{
	printf("Content-Length: %zu\r\n\r\n", s->out.len);
	fwrite(s->out.buf, 1, s->out.len, stdout);
	fflush(stdout);
	jw_reset(&s->out);
}

static void begin_response(struct server *s, const struct json *id)
{
	jw_reset(&s->out);
	jw_obj(&s->out);
	jw_key(&s->out, "jsonrpc");
	jw_str(&s->out, "2.0");
	jw_key(&s->out, "id");
	jw_value(&s->out, id, 0);
	jw_key(&s->out, "result");
}

static void end_response(struct server *s)
{
	jw_end(&s->out);
	send(s);
}

static void respond_null(struct server *s, const struct json *id)
{
	begin_response(s, id);
	jw_null(&s->out);
	end_response(s);
}

static void respond_error(struct server *s, const struct json *id, int code, const char *msg)
{
	jw_reset(&s->out);
	jw_obj(&s->out);
	jw_key(&s->out, "jsonrpc");
	jw_str(&s->out, "2.0");
	jw_key(&s->out, "id");
	jw_value(&s->out, id, 0);
	jw_key(&s->out, "error");
	jw_obj(&s->out);
	jw_key(&s->out, "code");
	jw_int(&s->out, code);
	jw_key(&s->out, "message");
	jw_str(&s->out, msg);
	jw_end(&s->out);
	jw_end(&s->out);
	send(s);
}

static void begin_notification(struct server *s, const char *method)
{
	jw_reset(&s->out);
	jw_obj(&s->out);
	jw_key(&s->out, "jsonrpc");
	jw_str(&s->out, "2.0");
	jw_key(&s->out, "method");
	jw_str(&s->out, method);
	jw_key(&s->out, "params");
}

static void show_message(struct server *s, int type, const char *msg)
{
	begin_notification(s, "window/showMessage");
	jw_obj(&s->out);
	jw_key(&s->out, "type");
	jw_int(&s->out, type);
	jw_key(&s->out, "message");
	jw_str(&s->out, msg);
	jw_end(&s->out);
	jw_end(&s->out);
	send(s);
}

/* ---- the overlay and the sink (docs/lsp.md §4) --------------------------- */

static const char *overlay(void *ctx, const char *path, size_t *len)
{
	struct server *s = ctx;
	if (s->ndocs == 0)
		return NULL;
	char *real = canonical(path);
	struct doc *d = doc_by_real(s, real);
	free(real);
	if (!d)
		return NULL;
	*len = d->len;
	return d->text;
}

/* The URI of diag file f, from the live arena's cache. */
static const char *file_uri(struct server *s, uint32_t f)
{
	/* Diagnostics can arrive out of order. Populate through f once so
	 * completing the source map after a check stays linear. */
	while (s->nfiles <= f) {
		s->files = grow(&s->live_a, s->files, s->nfiles, &s->capfiles, sizeof *s->files);
		char *real = canonical(diag_file(s->nfiles)->name);
		struct loaded *file = &s->files[s->nfiles++];
		file->real = arena_strndup(&s->live_a, real, strlen(real));
		file->uri = real_uri(s, &s->live_a, real);
		free(real);
	}
	return s->files[f].uri;
}

static void sink(void *ctx, const char *level, span sp, const char *msg)
{
	struct server *s = ctx;
	int located = sp.file != UINT32_MAX;
	const char *uri = located ? file_uri(s, sp.file) : s->cur_root_uri;
	struct range r = {0, 0, 0, 0};
	if (located)
		r = range_of(s, sp);
	char *m = arena_strndup(&s->cycle, msg, strlen(msg));
	const char *u = arena_strndup(&s->cycle, uri, strlen(uri));
	if (!strcmp(level, "note")) {
		if (!s->ndiags)
			return;
		struct diagnostic *d = &s->diags[s->ndiags - 1];
		d->rel = grow(&s->cycle, d->rel, d->nrel, &d->caprel, sizeof *d->rel);
		d->rel[d->nrel++] = (struct related){u, r, m};
		return;
	}
	s->diags = grow(&s->cycle, s->diags, s->ndiags, &s->capdiags, sizeof *s->diags);
	s->diags[s->ndiags++] = (struct diagnostic){u, r, strcmp(level, "warning") ? 1 : 2, m,
						   NULL, 0, 0};
}

static void observe_root(void *ctx, struct decl *d, const char *roots)
{
	struct server *s = ctx;
	if (!roots[0])
		return;
	struct rootinfo *ri = NULL;
	for (uint32_t i = 0; i < s->nroots && !ri; i++)
		if (s->roots[i].d == d)
			ri = &s->roots[i];
	if (!ri) {
		s->roots = grow(&s->live_a, s->roots, s->nroots, &s->caproots, sizeof *s->roots);
		ri = &s->roots[s->nroots++];
		ri->d = d;
		ri->text = arena_strndup(&s->live_a, roots, strlen(roots));
		return;
	}
	/* The union: each root named once, in the order first seen. */
	char buf[1024];
	snprintf(buf, sizeof buf, "%s", ri->text);
	const char *p = roots;
	while (*p) {
		const char *e = strstr(p, ", ");
		size_t n = e ? (size_t)(e - p) : strlen(p);
		int seen = 0;
		for (const char *q = buf; *q && !seen;) {
			const char *qe = strstr(q, ", ");
			size_t qn = qe ? (size_t)(qe - q) : strlen(q);
			seen = qn == n && !strncmp(q, p, n);
			q += qn + (qe ? 2 : 0);
		}
		if (!seen && strlen(buf) + n + 3 < sizeof buf)
			snprintf(buf + strlen(buf), sizeof buf - strlen(buf), ", %.*s", (int)n, p);
		p += n + (e ? 2 : 0);
	}
	ri->text = arena_strndup(&s->live_a, buf, strlen(buf));
}

/* ---- checks (docs/lsp.md §4) --------------------------------------------- */

/* Restore the pristine program before comparing the next edit with it.
 * Calls from other files keep pointing at the same top-level declaration. */
static void exchange_view(struct query_view *v, int install)
{
	for (struct edited_file *f = v->files; f; f = f->next)
		diag_swap_files(f->old, f->fresh);
	/* A declaration can be reached from more than one use. Assign
	 * absolute positions so each such visit has the same effect. */
	for (struct moved_span *m = v->moves; m; m = m->next)
		*m->slot = install ? m->fresh : m->old;
	for (struct edited_binding *b = v->bindings; b; b = b->next) {
		struct node *x = b->item->c;
		b->item->c = b->init;
		b->init = x;
		if (b->item->decl->kind == DK_CONST) {
			struct cval *val = b->item->decl->val;
			b->item->decl->val = b->value;
			b->value = val;
		}
	}
	for (struct edited_item *i = v->items; i; i = i->next) {
		struct node *x = install ? i->fresh : i->old;
		*i->slot = x;
		x->decl = i->old->decl;
		x->decl->node = x;
		x->decl->sp = x->nsp;
	}
}

static void drop_view(struct query_view *v)
{
	if (v->active) {
		exchange_view(v, 0);
		diag_scope_end(&v->scope);
	}
	arena_free(&v->a);
	*v = (struct query_view){0};
}

static void drop_live(struct server *s)
{
	drop_view(&s->view);
	s->baseline = 0;
	if (s->live) {
		types_reset();
		program_free(&s->prog);
		s->live = 0;
	}
	arena_free(&s->live_a);
	s->files = NULL;
	s->nfiles = s->capfiles = 0;
	s->roots = NULL;
	s->nroots = s->caproots = 0;
	s->live_root = NULL;
}

/* The project root of a document: src/main.gyr of the nearest gyr.toml
 * above it, when that exists and the document is under its src/. */
static char *project_main(const char *real)
{
	char dir[LSP_MAX_PATH];
	snprintf(dir, sizeof dir, "%s", real);
	for (int depth = 0; depth < 32; depth++) {
		char *slash = strrchr(dir, '/');
		if (!slash || slash == dir)
			return NULL;
		*slash = '\0';
		char probe[LSP_MAX_PATH + 32];
		struct stat st;
		snprintf(probe, sizeof probe, "%s/gyr.toml", dir);
		if (stat(probe, &st) != 0 || !S_ISREG(st.st_mode))
			continue;
		snprintf(probe, sizeof probe, "%s/src/main.gyr", dir);
		size_t n = strlen(dir);
		if (stat(probe, &st) != 0 || strncmp(real, dir, n) != 0 ||
		    strncmp(real + n, "/src/", 5) != 0)
			return NULL;
		return canonical(probe);
	}
	return NULL;
}

/* Fingerprint after discovery, including the files loaded for target selection,
 * dependency manifests and headers. Repeating discovery detects new files and
 * changes to module lookup, even for files the editor does not have open. */
static void input_graph(struct cache_buf *w, const char *root, const struct program *p, uint32_t first)
{
	cache_put_str(w, root);
	cache_put_str(w, p->family);
	cache_put_str(w, p->arch);
	cache_put_str(w, p->gpu_backend);
	cache_put_str(w, p->proj);
	cache_put_str(w, p->root);
	cache_put_str(w, p->lock_deps);
	cache_put_u(w, p->nmods);
	for (uint32_t i = 0; i < p->nmods; i++) {
		const struct module *m = p->mods[i];
		cache_put_str(w, m->name);
		cache_put_str(w, m->dir);
		cache_put_u(w, m->nfiles);
		for (uint32_t j = 0; j < m->nfiles; j++) {
			uint32_t id = m->files[j].root->sp.file;
			cache_put_u(w, id - first);
		}
	}
}

/* Options are constant for the session. Only a check with no diagnostics
 * and no external compile-time inputs can populate this ring. */
static int reuse_check(void *ctx, const struct program *p)
{
	struct server *s = ctx;
	if (diag_error_count() || diag_warning_count())
		return 0;
	struct cache_buf w = {.a = &s->live_a};
	input_graph(&w, s->live_root, p, 0);
	sha256(w.b, w.n, s->graph);
	uint32_t n = diag_file_count();
	for (uint32_t i = 0; i < n; i++) {
		const struct source_file *f = diag_file(i);
		cache_put_str(&w, f->name);
		struct sha256 hash;
		uint8_t digest[SHA256_LEN];
		sha256_init(&hash);
		cache_check_source(&hash, f);
		sha256_final(&hash, digest);
		cache_put_bytes(&w, digest, sizeof digest);
	}
	sha256(w.b, w.n, s->key);
	s->keyed = 1;
	s->keyed_files = n;
	for (uint32_t i = 0; !s->query && i < s->nclean; i++)
		if (!memcmp(s->key, s->clean[i], SHA256_LEN)) {
			s->reused = 1;
			return 1;
		}
	return 0;
}

/* A second pass can load extra imports from a generated shader. Only
 * reuse when every file read after keying was already in the graph. */
static int covered_inputs(const struct server *s)
{
	if (!s->keyed || diag_error_count() || diag_warning_count() || s->prog.external_inputs)
		return 0;
	for (uint32_t i = s->keyed_files; i < diag_file_count(); i++) {
		const struct source_file *f = diag_file(i);
		if (!f->loaded)
			continue;
		uint32_t j = 0;
		for (; j < s->keyed_files; j++) {
			const struct source_file *g = diag_file(j);
			if (g->loaded && f->len == g->len && !strcmp(f->name, g->name) &&
			    !memcmp(f->text, g->text, f->len))
				break;
		}
		if (j == s->keyed_files)
			return 0;
	}
	return 1;
}

/* A scalar leaf can change its entire computation without changing
 * callees, static touches or aliases. Screen fresh syntax before resolving
 * it, then check the resolved bindings and types in both versions. */
static int scalar_expr(const struct node *x, int typed)
{
	if (!x)
		return 0;
	switch (x->kind) {
	case N_BLOCK:
		for (uint32_t i = 0; i < x->n; i++)
			if (!scalar_expr(x->list[i], typed))
				return 0;
		return 1;
	case N_BINDING:
		return (x->op == TOK_KW_LET || x->op == TOK_KW_VAR) && x->a->kind == N_IDENT &&
		       (!x->b || x->b->kind == N_IDENT) && !x->d && scalar_expr(x->c, typed);
	case N_ASSIGN:
		return x->a->kind == N_IDENT && scalar_expr(x->a, typed) && scalar_expr(x->b, typed);
	case N_RETURN:
		return !x->b && scalar_expr(x->a, typed);
	case N_IF:
		return scalar_expr(x->a, typed) && scalar_expr(x->b, typed) &&
		       (!x->c || scalar_expr(x->c, typed));
	default: break;
	}
	if (typed && (!x->ty || (x->ty->kind != TY_INT && x->ty->kind != TY_INTLIT &&
				 x->ty->kind != TY_FLOAT && x->ty->kind != TY_BOOL)))
		return 0;
	switch (x->kind) {
	case N_IDENT:
		return !typed || (x->decl && (x->decl->kind == DK_PARAM || x->decl->kind == DK_LOCAL));
	case N_INT: case N_BYTE: case N_DECIMAL: case N_BOOL:
		return 1;
	case N_UNARY:
		if (x->op == TOK_KW_COMPTIME)
			return 0;
		/* fall through */
	case N_PAREN:
		return scalar_expr(x->a, typed);
	case N_BINARY:
		return scalar_expr(x->a, typed) && scalar_expr(x->b, typed);
	default:
		return 0;
	}
}

static int scalar_leaf(const struct node *fn)
{
	return !fn->attrs && !(fn->flags & NF_ASYNC) && scalar_expr(fn->c, 1);
}

/* In a larger body admit only literals assigned directly to runtime
 * storage. In particular never change a type, index, range, argument,
 * pattern or comptime expression. Lowering checks the resulting IR too. */
static int stored_literal(const struct node *x, span at)
{
	if (!x || at.start < x->sp.start || at.end > x->sp.end)
		return 0;
	const struct node *v = NULL;
	switch (x->kind) {
	case N_FIELD_INIT: v = x->a; break;
	case N_ASSIGN: v = x->b; break;
	case N_BINDING:
		if (x->op != TOK_KW_LET && x->op != TOK_KW_VAR)
			return 0;
		v = x->c;
		break;
	case N_ARRAY:
		for (uint32_t i = 0; i < x->n; i++)
			if (x->list[i]->sp.start == at.start) {
				v = x->list[i];
				break;
			}
		break;
	case N_BLOCK: case N_STRUCT_LIT:
		for (uint32_t i = 0; i < x->n; i++)
			if (stored_literal(x->list[i], at))
				return 1;
		return 0;
	default: return 0;
	}
	if (!v)
		return 0;
	if (v->kind == N_STRUCT_LIT || v->kind == N_ARRAY)
		return stored_literal(v, at);
	return v->sp.start == at.start && v->sp.end == at.end &&
	       (v->kind == N_DECIMAL || v->kind == N_INT || v->kind == N_BOOL || v->kind == N_BYTE);
}

/* Compare tokens between bodies, including newlines. Ignoring trivia is
 * safe only at the same relative offsets outside a body. */
struct displacement {
	uint32_t end;
	int64_t delta;
};

struct cursor {
	const char *text;
	const struct token *t;
	uint32_t n, pos;
	arena *a;
	struct displacement *moves;
	uint32_t nmoves, cap;
	int stale;
};

/* After a replaced leaf body or literal, every token moves by the
 * same number of bytes until the next replacement. */
static void replacement(struct cursor *c, span before, span after)
{
	int64_t delta = c->nmoves ? c->moves[c->nmoves - 1].delta : 0;
	if ((int64_t)after.start - before.start != delta)
		c->stale = 1;  /* trivia moved independently of the literal */
	if ((int64_t)after.end - before.end == delta)
		return;
	c->moves = grow(c->a, c->moves, c->nmoves, &c->cap, sizeof *c->moves);
	c->moves[c->nmoves++] = (struct displacement){before.end, (int64_t)after.end - before.end};
}

static uint32_t moved_offset(const struct cursor *c, uint32_t offset)
{
	uint32_t lo = 0, hi = c->nmoves;
	while (lo < hi) {
		uint32_t mid = lo + (hi - lo) / 2;
		if (c->moves[mid].end <= offset)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo ? (uint32_t)(offset + c->moves[lo - 1].delta) : offset;
}

static void move_span(struct query_view *v, const struct cursor *c, uint32_t file, span *sp)
{
	if (sp->file != file || sp->end < c->moves[0].end)
		return;
	span fresh = {file, moved_offset(c, sp->start), moved_offset(c, sp->end)};
	if (fresh.start == sp->start && fresh.end == sp->end)
		return;
	struct moved_span *m = arena_alloc(c->a, sizeof *m);
	*m = (struct moved_span){sp, *sp, fresh, v->moves};
	v->moves = m;
}

/* Collect before installing, so a failed check leaves no partial edits. */
static void move_tree(struct query_view *v, const struct cursor *c, uint32_t file,
		      struct node *x, int depth)
{
	if (!x || v->stale)
		return;
	if (depth > 1000) {
		v->stale = 1;
		return;
	}
	move_span(v, c, file, &x->sp);
	move_span(v, c, file, &x->nsp);
	move_span(v, c, file, &x->aux);
	if (x->decl)
		move_span(v, c, file, &x->decl->sp);
	move_tree(v, c, file, x->attrs, depth + 1);
	move_tree(v, c, file, x->a, depth + 1);
	move_tree(v, c, file, x->b, depth + 1);
	move_tree(v, c, file, x->c, depth + 1);
	move_tree(v, c, file, x->d, depth + 1);
	for (uint32_t i = 0; i < x->n; i++)
		move_tree(v, c, file, x->list[i], depth + 1);
}

static int compare_region(struct cursor *a, struct cursor *b, uint32_t end, uint32_t next,
			  const struct node *body)
{
	if (!body && end - a->pos != next - b->pos)
		return 0;
	while (a->n && a->t->sp.start < end) {
		if (!b->n || b->t->sp.start >= next)
			return 0;
		span x = a->t->sp, y = b->t->sp;
		if (body)
			replacement(a, x, y);
		if (!body && x.start - a->pos != y.start - b->pos)
			return 0;
		if (a->t->kind != b->t->kind || x.end - x.start != y.end - y.start ||
		    memcmp(a->text + x.start, b->text + y.start, x.end - x.start)) {
			if (!body || !stored_literal(body, y) ||
			    (a->t->kind != b->t->kind && a->t->kind != TOK_KW_TRUE && a->t->kind != TOK_KW_FALSE))
				return 0;
		}
		a->t++;
		b->t++;
		a->n--;
		b->n--;
	}
	a->pos = end;
	b->pos = next;
	return !b->n || b->t->sp.start >= next;
}

static void skip_region(struct cursor *c, uint32_t end)
{
	while (c->n && c->t->sp.start < end) {
		c->n--;
		c->t++;
	}
	c->pos = end;
}

/* A freshly checked leaf owns its locals and parameters. Its type names
 * refer to existing declarations, whose positions must stay untouched. */
static void rebase_leaf(struct node *x, uint32_t from, uint32_t to)
{
	if (!x || x->sp.file != from)
		return;
	x->sp.file = to;
	if (x->nsp.file == from)
		x->nsp.file = to;
	if (x->aux.file == from)
		x->aux.file = to;
	if (x->decl && x->decl->sp.file == from)
		x->decl->sp.file = to;
	rebase_leaf(x->a, from, to);
	rebase_leaf(x->b, from, to);
	rebase_leaf(x->c, from, to);
	rebase_leaf(x->d, from, to);
	for (uint32_t i = 0; i < x->n; i++)
		rebase_leaf(x->list[i], from, to);
}

static struct decl *real_decl(struct decl *d);

/* Only a runtime read of a scalar is independent of its value. Never
 * reuse a length, pattern, attribute, default, compile-time computation
 * or another initializer that refers to a changed constant. */
static int runtime_uses(const struct node *x, const struct decl *d, int runtime, int depth)
{
	if (!x || x == d->node || x->kind == N_USE)
		return 1;
	if (depth > 1000 || (real_decl(x->decl) == d && !runtime))
		return 0;
	if (!runtime_uses(x->attrs, d, 0, depth + 1))
		return 0;
	int body = x->kind == N_FN && !x->a && !x->attrs && !(x->flags & NF_ASYNC) &&
		   !diag_file(x->sp.file)->evaluated;
	int arithmetic = runtime && (x->kind == N_PAREN || x->kind == N_RETURN ||
			 (x->kind == N_BINARY && (x->op == TOK_PLUS_WRAP ||
			  x->op == TOK_MINUS_WRAP || x->op == TOK_STAR_WRAP)));
	if (!runtime_uses(x->a, d, arithmetic, depth + 1) || !runtime_uses(x->b, d, arithmetic, depth + 1) ||
	    !runtime_uses(x->c, d, body || (runtime && x->kind == N_BINDING &&
			 (x->op == TOK_KW_LET || x->op == TOK_KW_VAR)), depth + 1) ||
	    !runtime_uses(x->d, d, 0, depth + 1))
		return 0;
	for (uint32_t i = 0; i < x->n; i++)
		if (!runtime_uses(x->list[i], d, runtime && x->kind == N_BLOCK, depth + 1))
			return 0;
	return 1;
}

static int recheck_binding(struct server *s, struct node *x, struct node *value)
{
	struct program *p = &s->prog;
	struct decl *d = x->decl;
	if (!comptime_scalar_binding(p, x) || x->c->kind != value->kind)
		return 0;
	if (d->kind == DK_CONST) {
		if (!d->val || p->ir_value_dependent)
			return 0;
		for (uint32_t i = 0; i < p->nmods; i++) {
			struct module *m = p->mods[i];
			if (!d->pub && m != d->mod)
				continue;
			for (uint32_t j = 0; j < m->nfiles; j++)
				if (!runtime_uses(m->files[j].root, d, 0, 0))
					return 0;
		}
	}
	struct cval *v = comptime_literal(p, d, value);
	if (!v || value->ty != x->c->ty)
		return 0;
	value->sp.file = x->sp.file;
	struct edited_binding *b = arena_alloc(&p->a, sizeof *b);
	*b = (struct edited_binding){x, value, v, s->view.bindings};
	s->view.bindings = b;
	s->view.nbindings++;
	return 1;
}

static int recheck_file(struct server *s, struct node *old, uint32_t file, uint32_t *count)
{
	struct program *p = &s->prog;
	struct query_view *v = &s->view;
	uint32_t id = old->sp.file;
	struct cursor a = {.text = diag_file(id)->text, .a = &p->a}, b = {.text = diag_file(file)->text};
	uint32_t len = diag_file(id)->len, size = diag_file(file)->len;
	a.t = lex(&p->a, id, &a.n);
	b.t = lex(&p->a, file, &b.n);
	/* Parsing can split a token in place. Keep the original stream. */
	struct token *t = arena_alloc(&p->a, b.n * sizeof *t);
	memcpy(t, b.t, b.n * sizeof *t);
	struct node *root = parse_file(&p->a, &p->names, file, t, b.n);
	if (diag_error_count() || diag_warning_count() || root->n != old->n)
		return 0;
	for (uint32_t i = 0; i < root->n; i++) {
		struct node *x = old->list[i], *y = root->list[i];
		if (x->kind != y->kind)
			return 0;
		if (x->kind == N_SHADER || x->kind == N_PROGRAM || x->kind == N_OPAQUE)
			return 0;  /* engines may inspect source spans */
		if ((x->kind != N_FN && x->kind != N_BINDING) || !x->c || !y->c)
			continue;
		span before = x->c->sp, after = y->c->sp;
		if (before.file != id || after.file != file || before.start < a.pos || after.start < b.pos ||
		    !compare_region(&a, &b, before.start, after.start, NULL))
			return 0;
		if (before.end - before.start == after.end - after.start &&
		    !memcmp(a.text + before.start, b.text + after.start, before.end - before.start)) {
			skip_region(&a, before.end);
			skip_region(&b, after.end);
			continue;
		}
		if (x->kind == N_BINDING) {
			if (!recheck_binding(s, x, y->c))
				return 0;
			replacement(&a, before, after);
			skip_region(&a, before.end);
			skip_region(&b, after.end);
			continue;
		}
		int leaf = !p->ir_value_dependent && scalar_leaf(x) && scalar_expr(y->c, 0);
		if (!leaf && !compare_region(&a, &b, before.end, after.end, y->c))
			return 0;
		if (!types_recheck_fn(p, x, y))
			return 0;
		if (leaf) {
			if (!scalar_leaf(y) || !ir_relower_leaf(p, y))
				return 0;
			replacement(&a, before, after);
			rebase_leaf(y, file, id);
			struct edited_item *item = arena_alloc(&p->a, sizeof *item);
			*item = (struct edited_item){&old->list[i], x, y, v->items};
			v->items = item;
			skip_region(&a, before.end);
			skip_region(&b, after.end);
		} else if (!ir_relower_fn(p, x, y))
			return 0;
		(*count)++;
	}
	if (!compare_region(&a, &b, len, size, NULL))
		return 0;
	v->stale |= a.stale;
	if (a.nmoves)
		move_tree(v, &a, id, old, 0);
	struct edited_file *f = arena_alloc(&p->a, sizeof *f);
	*f = (struct edited_file){id, file, v->files};
	v->files = f;
	return 1;
}

struct discovery {
	struct server *s;
	uint32_t first;
	int match;
};

/* Stop the temporary front end before it could reset the live type table.
 * File IDs are relative to the start of this discovery. */
static int compare_graph(void *ctx, const struct program *p)
{
	struct discovery *d = ctx;
	struct cache_buf w = {.a = &d->s->cycle};
	input_graph(&w, d->s->live_root, p, d->first);
	uint8_t digest[SHA256_LEN];
	sha256(w.b, w.n, digest);
	d->match = diag_file_count() - d->first == d->s->keyed_files &&
		   !memcmp(digest, d->s->graph, sizeof digest);
	return 1;
}

static int recheck_inputs(struct server *s, uint32_t first, uint32_t *count)
{
	struct program *p = &s->prog;
	for (uint32_t i = 0; i < s->keyed_files; i++) {
		const struct source_file *a = diag_file(i), *b = diag_file(first + i);
		if (strcmp(a->name, b->name) || a->gyr != b->gyr || a->loaded != b->loaded)
			return 0;
		/* Root observations exist only for files open at baseline time. */
		if (b->overlay && !a->overlay)
			return 0;
		if (a->len == b->len && !memcmp(a->text, b->text, a->len))
			continue;
		if (!a->gyr || !b->overlay)
			return 0;
		/* A family or shader reload may register the same file several
		 * times. Only one checked tree must own this source. */
		struct node *old = NULL;
		for (uint32_t k = 0; k < p->nmods; k++) {
			struct module *m = p->mods[k];
			for (uint32_t j = 0; j < m->nfiles; j++) {
				struct node *r = m->files[j].root;
				if (!strcmp(diag_file(r->sp.file)->name, a->name)) {
					if (old)
						return 0;
					old = r;
				}
			}
		}
		if (!old)
			return 0;
		int seen = 0;
		for (uint32_t j = 0; j < first; j++) {
			const struct source_file *f = diag_file(j);
			if (strcmp(f->name, a->name))
				continue;
			if (f->evaluated || f->len != a->len || memcmp(f->text, a->text, a->len))
				return 0;
			if (j < i) {
				const struct source_file *g = diag_file(first + j);
				if (g->len != b->len || memcmp(g->text, b->text, b->len))
					return 0;
				seen = 1;
			}
		}
		if (!seen && !recheck_file(s, old, first + i, count))
			return 0;
	}
	return 1;
}

/* Revalidate discovery against the last clean, fully checked program.
 * Temporary files have distinct IDs so old and edited spans can be read
 * together. Never retain edited declarations or diagnostics on a miss. */
static int incremental_check(struct server *s, struct opts o, uint32_t *count)
{
	struct diag_held held;
	struct query_view *v = &s->view;
	diag_hold(&held);
	diag_scope_begin(&v->scope);
	struct discovery d = {.s = s, .first = v->scope.first};
	o.reuse_check = compare_graph;
	o.hook_ctx = &d;
	struct program tmp;
	int loaded;
	diag_set_reader(overlay, s);
	module_cache_discovery(1);
	driver_front_end(&o, &tmp, &loaded);
	module_cache_discovery(0);
	diag_set_reader(NULL, NULL);
	program_free(&tmp);
	arena saved = s->prog.a;
	s->prog.a = (arena){0};
	uint32_t types = types_count();
	int ok = d.match && !diag_error_count() && !diag_warning_count() &&
		 recheck_inputs(s, v->scope.first, count) && !diag_error_count() &&
		 !diag_warning_count() && types == types_count() &&
		 arena_used(&s->prog.names.strings) - s->baseline_names <= 1024 * 1024;
	v->a = s->prog.a;
	s->prog.a = saved;
	if (ok && !v->stale) {
		exchange_view(v, 1);
		v->active = 1;
	} else {
		diag_scope_end(&v->scope);
		uint32_t nbindings = v->nbindings;
		drop_view(v);
		if (ok)
			v->nbindings = nbindings;  /* report diagnostic-only reuse */
	}
	diag_unhold(&held, 1);
	return ok;
}

/* Runs the front end on root, collecting its diagnostics into the cycle;
 * the program stays live. */
static void check(struct server *s, const char *root, int query)
{
	uint32_t parsed = module_cache_hits(), units = roots_cache_hits(), count = 0;
	struct timespec t0, t1;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	struct opts o = *s->o;
	o.cmd = CMD_CHECK;
	o.ninputs = 1;
	o.inputs[0] = root;
	o.no_lock = 1;
	o.need_part = 0;
	o.load_hook = NULL;
	drop_view(&s->view);
	if (!query && s->baseline && !strcmp(root, s->live_root) && incremental_check(s, o, &count)) {
		s->reused = 1;
		goto done;
	}
	count = 0;
	drop_live(s);
	diag_reset();
	s->live_root = arena_strndup(&s->live_a, root, strlen(root));
	s->cur_root = s->live_root;
	s->cur_root_uri = real_uri(s, &s->cycle, root);
	o.inputs[0] = s->live_root;
	s->keyed = s->reused = 0;
	s->query = query;
	if (!o.no_cache) {
		o.reuse_check = reuse_check;
		o.hook_ctx = s;
	}
	diag_set_sink(sink, s);
	diag_set_reader(overlay, s);
	roots_observe(observe_root, s);
	int loaded;
	if (driver_front_end(&o, &s->prog, &loaded)) {
		driver_check_lower(&o, &s->prog);
		if (covered_inputs(s)) {
			s->baseline = 1;
			s->baseline_names = arena_used(&s->prog.names.strings);
			memcpy(s->clean[s->next_clean], s->key, SHA256_LEN);
			s->next_clean = (s->next_clean + 1) % LSP_MAX_DOCS;
			if (s->nclean < LSP_MAX_DOCS)
				s->nclean++;
		}
	}
	s->live = 1;
	/* Every file it loaded, for the cover of other documents and for
	 * hover's routing. */
	for (uint32_t f = 0; f < diag_file_count(); f++)
		file_uri(s, f);
	roots_observe(NULL, NULL);
	diag_set_reader(NULL, NULL);
	diag_set_sink(NULL, NULL);
done:
	clock_gettime(CLOCK_MONOTONIC, &t1);
	s->checks++;
	if (s->profile) {
		struct rusage ru;
		getrusage(RUSAGE_SELF, &ru);
		long kb = ru.ru_maxrss;
#ifdef __APPLE__
		kb /= 1024;  /* bytes there, kilobytes elsewhere */
#endif
		const char *slash = strrchr(root, '/');
		char result[64];
		if (s->view.nbindings)
			snprintf(result, sizeof result, "%u bindings and %u functions rechecked", s->view.nbindings, count);
		else if (count)
			snprintf(result, sizeof result, "%u function%s rechecked", count, count == 1 ? "" : "s");
		fprintf(stderr, "lsp: check %u of %s: %.3f ms, peak RSS %ld KB, %u syntax hits, %u root hits, %s\n", s->checks,
			slash ? slash + 1 : root,
			(double)(t1.tv_sec - t0.tv_sec) * 1e3 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e6,
			kb, module_cache_hits() - parsed, roots_cache_hits() - units,
			(count || s->view.nbindings) ? result : s->reused ? "reused" : "checked");
	}
}

/* Did the live program load the file at real? */
static int live_loaded(const struct server *s, const char *real)
{
	for (uint32_t i = 0; s->live && i < s->nfiles; i++)
		if (!strcmp(s->files[i].real, real))
			return 1;
	return 0;
}

/* The root a document is checked under (docs/lsp.md §4.1); malloc'd. */
static char *doc_root(struct server *s, const struct doc *d)
{
	char *pm = project_main(d->real);
	if (pm)
		return pm;
	if (d->cover)
		for (int i = 0; i < s->ndocs; i++) {
			if (&s->docs[i] == d || !s->docs[i].real)
				continue;
			char *r = project_main(s->docs[i].real);
			int same = !strcmp(r ? r : s->docs[i].real, d->cover);
			free(r);
			if (same)
				return xstrdup(d->cover);
		}
	return xstrdup(d->real);
}

static char *diag_json(struct server *s, const struct diagnostic *d)
{
	struct jw w = {0};
	jw_obj(&w);
	jw_key(&w, "range");
	jw_range(&w, d->r);
	jw_key(&w, "severity");
	jw_int(&w, d->severity);
	jw_key(&w, "source");
	jw_str(&w, "gyr");
	jw_key(&w, "message");
	jw_str(&w, d->msg);
	if (d->nrel) {
		jw_key(&w, "relatedInformation");
		jw_arr(&w);
		for (uint32_t i = 0; i < d->nrel; i++) {
			jw_obj(&w);
			jw_key(&w, "location");
			jw_obj(&w);
			jw_key(&w, "uri");
			jw_str(&w, d->rel[i].uri);
			jw_key(&w, "range");
			jw_range(&w, d->rel[i].r);
			jw_end(&w);
			jw_key(&w, "message");
			jw_str(&w, d->rel[i].msg);
			jw_end(&w);
		}
		jw_end(&w);
	}
	jw_end(&w);
	char *r = arena_strndup(&s->cycle, w.buf, w.len);
	jw_free(&w);
	return r;
}

static void publish(struct server *s, const char *uri, const char *json)
{
	begin_notification(s, "textDocument/publishDiagnostics");
	jw_obj(&s->out);
	jw_key(&s->out, "uri");
	jw_str(&s->out, uri);
	jw_key(&s->out, "diagnostics");
	jw_json(&s->out, json, strlen(json));
	jw_end(&s->out);
	jw_end(&s->out);
	send(s);
}

/* Publishes what the cycle found, per URI, against what is published:
 * a changed list is sent, a URI with none now is sent [] once. */
static void publish_cycle(struct server *s)
{
	uint32_t nuri = 0, capuri = 0;
	const char **uris = NULL;
	for (uint32_t i = 0; i < s->ndiags; i++) {
		uint32_t k = 0;
		while (k < nuri && strcmp(uris[k], s->diags[i].uri))
			k++;
		if (k == nuri) {
			uris = grow(&s->cycle, uris, nuri, &capuri, sizeof *uris);
			uris[nuri++] = s->diags[i].uri;
		}
	}
	for (uint32_t k = 0; k < nuri; k++) {
		/* Its diagnostics in report order, each once (two roots may load
		 * one file). */
		struct jw w = {0};
		char **seen = arena_alloc(&s->cycle, (s->ndiags + 1) * sizeof *seen);
		uint32_t nseen = 0;
		jw_arr(&w);
		for (uint32_t i = 0; i < s->ndiags; i++) {
			if (strcmp(s->diags[i].uri, uris[k]))
				continue;
			char *j = diag_json(s, &s->diags[i]);
			int dup = 0;
			for (uint32_t t = 0; t < nseen && !dup; t++)
				dup = !strcmp(seen[t], j);
			if (dup)
				continue;
			seen[nseen++] = j;
			jw_json(&w, j, strlen(j));
		}
		jw_end(&w);
		uint32_t p = 0;
		while (p < s->npub && strcmp(s->pub[p].uri, uris[k]))
			p++;
		if (p < s->npub && !strcmp(s->pub[p].json, w.buf)) {
			jw_free(&w);
			continue;
		}
		publish(s, uris[k], w.buf);
		if (p == s->npub) {
			if (s->npub == s->cappub) {
				s->cappub = s->cappub ? s->cappub * 2 : 8;
				s->pub = realloc(s->pub, s->cappub * sizeof *s->pub);
				if (!s->pub)
					abort();
			}
			s->pub[s->npub].uri = xstrdup(uris[k]);
			s->pub[s->npub].json = NULL;
			s->npub++;
		}
		free(s->pub[p].json);
		s->pub[p].json = xstrdup(w.buf);
		jw_free(&w);
	}
	/* A document just opened and clean: [] once, so the client knows. */
	for (int i = 0; i < s->ndocs; i++) {
		struct doc *d = &s->docs[i];
		uint32_t k = 0;
		while (k < nuri && strcmp(uris[k], d->uri))
			k++;
		if (d->fresh && k == nuri && d->real)
			publish(s, d->uri, "[]");
		d->fresh = 0;
	}
	/* Cleared: published before, nothing now. */
	for (uint32_t p = 0; p < s->npub;) {
		uint32_t k = 0;
		while (k < nuri && strcmp(uris[k], s->pub[p].uri))
			k++;
		if (k < nuri) {
			p++;
			continue;
		}
		publish(s, s->pub[p].uri, "[]");
		free(s->pub[p].uri);
		free(s->pub[p].json);
		s->pub[p] = s->pub[--s->npub];
	}
}

/* Is path one of the n roots? */
static int is_root(char *const *roots, int n, const char *path)
{
	for (int k = 0; k < n; k++)
		if (!strcmp(roots[k], path))
			return 1;
	return 0;
}

/* Re-checks every root of the open documents and publishes (docs/lsp.md
 * §4.1). Project roots go first; a document that is its own root is
 * checked after them, and not at all when a check before it loaded it.
 * When a check finds that it loads a document that was checked as its
 * own root, the round is run again with the new covers, once. */
static void cycle(struct server *s)
{
	for (int round = 0; round < 2; round++) {
		arena_free(&s->cycle);
		s->diags = NULL;
		s->ndiags = s->capdiags = 0;
		char *roots[LSP_MAX_DOCS];
		int nroots = 0, again = 0;
		for (int i = 0; i < s->ndocs; i++) {
			if (!s->docs[i].real)
				continue;
			char *r = doc_root(s, &s->docs[i]);
			if (is_root(roots, nroots, r))
				free(r);
			else
				roots[nroots++] = r;
		}
		const char *done[LSP_MAX_DOCS];
		int ndone = 0;
		for (int pass = 0; pass < 2; pass++)
			for (int k = 0; k < nroots; k++) {
				char *pm = project_main(roots[k]);
				int own = pm == NULL;
				free(pm);
				if (own != (pass == 1))
					continue;
				int skip = 0;
				for (int t = 0; t < ndone && !skip; t++)
					skip = !strcmp(done[t], roots[k]);
				if (skip)
					continue;
				check(s, roots[k], 0);
				for (int i = 0; i < s->ndocs; i++) {
					struct doc *x = &s->docs[i];
					if (!x->real || !strcmp(x->real, roots[k]) || !live_loaded(s, x->real))
						continue;
					if (!x->cover || strcmp(x->cover, roots[k])) {
						free(x->cover);
						x->cover = xstrdup(roots[k]);
						again |= is_root(roots, nroots, x->real);
					}
					if (ndone < LSP_MAX_DOCS)
						done[ndone++] = x->real;
				}
			}
		for (int k = 0; k < nroots; k++)
			free(roots[k]);
		if (!again)
			break;
	}
	publish_cycle(s);
}

/* ---- hover and definition (docs/lsp.md §5, §6) --------------------------- */

/* The node at a position: the smallest name or expression around it. */
struct hit {
	struct node *n;
	span sp;               /* what is hovered: a declared name's span or the node's */
	struct decl *d;        /* what it names or declares; NULL for a plain expression */
	uint32_t width;
};

static void consider(struct hit *h, struct node *x, span sp, struct decl *d, uint32_t off)
{
	if (sp.end <= sp.start || off < sp.start || off >= sp.end)
		return;
	uint32_t w = sp.end - sp.start;
	if (!h->n || w < h->width || (w == h->width && d && !h->d))
		*h = (struct hit){x, sp, d, w};
}

/* The recursion follows the tree, whose depth the parser bounds. */
static void find_at(struct node *x, uint32_t file, uint32_t off, struct hit *h)
{
	if (!x)
		return;
	if (x->sp.file == file) {
		if (x->decl && x->nsp.end > x->nsp.start)
			consider(h, x, x->nsp, x->decl, off);
		if (x->decl && (x->kind == N_IDENT || x->kind == N_MEMBER || x->kind == N_SELF))
			consider(h, x, x->sp, x->decl, off);
		else if (x->ty)
			consider(h, x, x->sp, NULL, off);
	}
	find_at(x->a, file, off, h);
	find_at(x->b, file, off, h);
	find_at(x->c, file, off, h);
	find_at(x->d, file, off, h);
	find_at(x->attrs, file, off, h);
	for (uint32_t i = 0; i < x->n; i++)
		find_at(x->list[i], file, off, h);
}

static struct decl *real_decl(struct decl *d)
{
	for (int k = 0; d && d->kind == DK_IMPORT && k < 16; k++)
		d = d->target;
	return d && d->tmpl ? d->tmpl : d;  /* a #[reflect] function, not its copy */
}

/* A text being built, cut at its size. */
struct sb {
	char b[4096];
	size_t n;
};

DIAG_PRINTF(2, 3)
static void sbf(struct sb *b, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	if (b->n < sizeof b->b) {
		int w = vsnprintf(b->b + b->n, sizeof b->b - b->n, fmt, ap);
		b->n += w > 0 ? (size_t)w : 0;
		if (b->n >= sizeof b->b)
			b->n = sizeof b->b - 1;
	}
	va_end(ap);
}

static const char *tystr(const struct type *t, char *buf, size_t n)
{
	return t ? type_str(t, buf, n) : "?";
}

/* Does a value of type t hold a reference (docs/roots.md §1)? */
static int holds_ref(const struct type *t, int depth)
{
	if (!t || depth > 12)
		return 0;
	switch (t->kind) {
	case TY_REF:
		return 1;
	case TY_ARRAY: case TY_OPTION: case TY_FUTURE: case TY_HANDLE:
		return holds_ref(t->a, depth + 1);
	case TY_RESULT:
		return holds_ref(t->a, depth + 1) || holds_ref(t->b, depth + 1);
	case TY_OPAQUE:
		if (!strcmp(t->name, "Str"))
			return 1;
		/* fall through */
	case TY_TUPLE:
		for (uint32_t i = 0; i < t->n; i++)
			if (holds_ref(t->list[i], depth + 1))
				return 1;
		return 0;
	case TY_STRUCT: {
		const struct node *sn = t->decl ? t->decl->node : NULL;
		for (uint32_t i = 0; sn && i < sn->n; i++)
			if (sn->list[i]->kind == N_FIELD && sn->list[i]->a &&
			    holds_ref(sn->list[i]->a->ty, depth + 1))
				return 1;
		return 0;
	}
	default:
		return 0;
	}
}

static const char *base_name(const char *path)
{
	const char *s = strrchr(path, '/');
	return s ? s + 1 : path;
}

/* "main.gyr:7:28": where sp starts, as error messages say it. */
static void where(struct sb *b, span sp)
{
	uint32_t l, c;
	diag_line_col(sp.file, sp.start, &l, &c);
	sbf(b, "%s:%u:%u", base_name(diag_file(sp.file)->name), l, c);
}

/* One line of Gyr that declares d. */
static void decl_line(struct sb *b, struct decl *d)
{
	char t[256];
	switch (d->kind) {
	case DK_FN: {
		const struct node *fn = d->node;
		sbf(b, "%sfn %s(", fn && (fn->flags & NF_ASYNC) ? "async " : "", d->name);
		for (uint32_t i = 0; fn && i < fn->n; i++) {
			const struct node *prm = fn->list[i];
			sbf(b, "%s%s: %s", i ? ", " : "", prm->name ? prm->name : "_",
			    tystr(prm->decl ? prm->decl->ty : NULL, t, sizeof t));
		}
		sbf(b, ")");
		if (d->ty && d->ty->kind == TY_FN && d->ty->a && d->ty->a->kind != TY_UNIT)
			sbf(b, " -> %s", tystr(d->ty->a, t, sizeof t));
		return;
	}
	case DK_STRUCT: case DK_ENUM: case DK_TRAIT: case DK_TYPE: {
		static const char *const kw[] = {[DK_STRUCT] = "struct", [DK_ENUM] = "enum",
						 [DK_TRAIT] = "trait", [DK_TYPE] = "type"};
		sbf(b, "%s %s", kw[d->kind], d->name);
		if (d->ty && d->ty->laid == 2 && !d->ty->varsize && d->kind != DK_TRAIT)
			sbf(b, "  // %u byte%s, align %u", d->ty->size, d->ty->size == 1 ? "" : "s",
			    d->ty->align);
		return;
	}
	case DK_CONST:
		sbf(b, "const %s: %s", d->name, tystr(d->ty, t, sizeof t));
		if (d->val && d->val->kind == CV_INT)
			sbf(b, " = %" PRId64, d->val->u.i);
		else if (d->val && d->val->kind == CV_FLOAT) {
			if (d->val->ty && d->val->ty->bits == 64) {
				uint64_t w = (uint64_t)d->val->u.i;
				double fv;
				memcpy(&fv, &w, 8);
				sbf(b, " = %.17g", fv);
			} else {
				uint32_t w = (uint32_t)d->val->u.i;
				float fv;
				memcpy(&fv, &w, 4);
				sbf(b, " = %.9g", (double)fv);
			}
		}
		return;
	case DK_STATIC:
		sbf(b, "static %s%s: %s", d->mut ? "var " : "", d->name, tystr(d->ty, t, sizeof t));
		return;
	case DK_LOCAL:
		sbf(b, "%s %s: %s", d->mut ? "var" : "let", d->name, tystr(d->ty, t, sizeof t));
		return;
	case DK_PARAM:
		sbf(b, "%s%s: %s  // parameter", d->mut ? "var " : "", d->name,
		    tystr(d->ty, t, sizeof t));
		return;
	case DK_MODULE:
		sbf(b, "module %s", d->mod ? d->mod->name : d->name);
		return;
	case DK_GENERIC:
		sbf(b, "%s  // generic parameter", d->name);
		return;
	case DK_PROGRAM:
		sbf(b, "program %s", d->name);
		return;
	case DK_SHADER:
		sbf(b, "shader %s", d->name);
		return;
	default:
		sbf(b, "%s: %s", d->name, tystr(d->ty, t, sizeof t));
		return;
	}
}

/* A register: its address, width, fields and reset value. */
static void hover_reg(struct server *s, struct sb *b, struct decl *d, const char *field)
{
	const struct reg_info *ri = d->reg;
	const struct manifest *m = s->prog.manifest;
	const struct mf_reg *mr = NULL;
	for (uint32_t i = 0; m && i < m->nregs && !mr; i++)
		if (m->regs[i].decl == d)
			mr = &m->regs[i];
	unsigned bytes = ri->size ? ri->size : 1;
	sbf(b, "```gyr\nreg %s", d->name);
	if (mr)
		sbf(b, " @0x%02X", mr->addr);
	sbf(b, ": u%u\n", 8 * bytes);
	int w = 1;
	for (uint32_t i = 0; i < ri->n; i++)
		if ((int)strlen(ri->f[i].name) > w)
			w = (int)strlen(ri->f[i].name);
	for (uint32_t i = 0; i < ri->n; i++) {
		const struct reg_field *f = &ri->f[i];
		char pos[32];
		if (f->width == 1)
			snprintf(pos, sizeof pos, "bit %u", f->lsb);
		else
			snprintf(pos, sizeof pos, "bits %u..%u", f->lsb, f->lsb + f->width - 1);
		sbf(b, "  %-*s  %-10s  %s%s\n", w, f->name, pos,
		    strcmp(f->name, "_") ? reg_access_name(f->access) : "reserved",
		    field && !strcmp(field, f->name) ? "  <-" : "");
	}
	if (!ri->n)
		sbf(b, "  %s\n", reg_access_name(ri->access));
	sbf(b, "```\nreset value 0x%0*" PRIX64, 2 * (int)bytes, ri->reset);
}

/* The port and bit of a hal.device.Pin constant, from its value. */
static int pin_of(const struct decl *d, unsigned *port, unsigned *bit)
{
	const struct type *t = d->ty;
	const struct node *sn = t && t->kind == TY_STRUCT && t->decl ? t->decl->node : NULL;
	const struct cval *v = d->val;
	if (!sn || !v || v->kind != CV_STRUCT)
		return 0;
	int got = 0;
	for (uint32_t i = 0, k = 0; i < sn->n; i++) {
		if (sn->list[i]->kind != N_FIELD)
			continue;
		if (k < v->u.agg.n && !strcmp(sn->list[i]->name, "port"))
			*port = (unsigned)v->u.agg.e[k].u.i, got |= 1;
		if (k < v->u.agg.n && !strcmp(sn->list[i]->name, "bit"))
			*bit = (unsigned)v->u.agg.e[k].u.i, got |= 2;
		k++;
	}
	return got == 3;
}

static int is_pin(const struct decl *d)
{
	const struct type *t = d->ty;
	return d->kind == DK_CONST && t && t->kind == TY_STRUCT && t->decl &&
	       !strcmp(t->decl->name, "Pin") && t->decl->mod &&
	       !strcmp(t->decl->mod->name, "hal.device");
}

/* A pin: which it is, and what claimed it. */
static void hover_pin(struct server *s, struct sb *b, struct decl *d)
{
	sbf(b, "```gyr\n");
	decl_line(b, d);
	sbf(b, "\n```\n");
	unsigned port = 0, bit = 0;
	const struct manifest *m = s->prog.manifest;
	if (!pin_of(d, &port, &bit) || !m) {
		sbf(b, "not known: the program does not get as far as the manifest check");
		return;
	}
	sbf(b, "port %c, bit %u; ", (char)port, bit);
	for (uint32_t i = 0; i < m->nclaims; i++) {
		const struct mf_claim *c = &m->claims[i];
		if (c->port != port || c->bit != bit)
			continue;
		if (c->owner)
			sbf(b, "claimed by `%s`, ", c->owner);
		else
			sbf(b, "claimed by ");
		sbf(b, "a call of %s%s%s at ", c->fn->mod ? c->fn->mod->name : "",
		    c->fn->mod ? "." : "", c->fn->name);
		where(b, c->sp);
		return;
	}
	sbf(b, "not claimed by the program");
}

static const char *root_of(const struct server *s, const struct decl *d)
{
	for (uint32_t i = 0; i < s->nroots; i++)
		if (s->roots[i].d == d)
			return s->roots[i].text;
	return NULL;
}

/* The hover text of what h found; 0 when there is nothing to say. */
static int hover_text(struct server *s, const struct hit *h, struct sb *b)
{
	struct decl *d = real_decl(h->d);
	char t[256];
	if (!d) {
		/* A plain expression: its type; a register's field: the register. */
		struct node *x = h->n;
		struct decl *rd = x->kind == N_MEMBER && x->a && x->a->decl ? real_decl(x->a->decl) : NULL;
		if (rd && rd->kind == DK_REG && rd->reg) {
			hover_reg(s, b, rd, x->name);
			return 1;
		}
		sbf(b, "```gyr\n%s\n```", tystr(x->ty, t, sizeof t));
		return 1;
	}
	if (d->kind == DK_ERROR)
		return 0;
	if (d->kind == DK_REG && d->reg) {
		hover_reg(s, b, d, NULL);
		return 1;
	}
	if (is_pin(d)) {
		hover_pin(s, b, d);
		return 1;
	}
	sbf(b, "```gyr\n");
	if (d->kind == DK_BUILTIN)
		sbf(b, "%s  // built in", d->name);
	else
		decl_line(b, d);
	sbf(b, "\n```");
	if ((d->kind == DK_LOCAL || d->kind == DK_PARAM || d->kind == DK_STATIC ||
	     d->kind == DK_CONST) && holds_ref(d->ty, 0)) {
		const char *r = root_of(s, d);
		if (d->kind == DK_PARAM)
			sbf(b, "\nroot: the target of parameter '%s' (the caller's)", d->name);
		else if (d->kind != DK_LOCAL)
			sbf(b, "\nroot: a static");
		else if (r)
			sbf(b, "\nroot: %s", r);
		else
			sbf(b, "\nroot: not inferred (the program has errors before root inference)");
	}
	return 1;
}

/* Query checks never publish or accumulate diagnostics. */
static void query_check(struct server *s, const char *root)
{
	arena_free(&s->cycle);
	s->diags = NULL;
	s->ndiags = s->capdiags = 0;
	check(s, root, 1);
}

/* The live program for document d, checking its root when the live one
 * does not load it. The diag id of its file, or -1. */
static int64_t live_file(struct server *s, struct doc *d)
{
	if (!d->real)
		return -1;
	if ((s->reused && !s->view.active) || !live_loaded(s, d->real)) {
		char *r = doc_root(s, d);
		query_check(s, r);
		free(r);
	}
	/* A target-family or shader reload registers the same source again.
	 * Only the last load owns the live AST. */
	for (uint32_t i = s->nfiles; i; i--)
		if (!strcmp(s->files[i - 1].real, d->real))
			return i - 1;
	return -1;
}

/* The body of a #[reflect] function has its types in its copies, one per
 * type it is called for. What they agree on is the answer there. */
static void find_in_copies(struct server *s, uint32_t file, uint32_t off, struct hit *h)
{
	struct hit best = *h;
	const struct type *ty = NULL;
	for (uint32_t i = 0; i < s->prog.nmods; i++)
		for (uint32_t j = 0; j < s->prog.mods[i]->nfiles; j++) {
			struct src_file *src = &s->prog.mods[i]->files[j];
			for (uint32_t k = 0; src->copies && k < src->root->n; k++) {
				struct hit c = {0};
				find_at(src->root->list[k]->c, file, off, &c);
				const struct type *t = c.d ? c.d->ty : c.n ? c.n->ty : NULL;
				if (!t || (h->n && (c.width > h->width ||
						    (c.width == h->width && h->d && h->d->ty))))
					continue;
				if (ty && ty != t)
					return;
				ty = t;
				best = c;
			}
		}
	*h = best;
}

/* What is at the position params name: 0 found, -1 bad params, 1 nothing. */
static int lookup(struct server *s, const struct json *params, struct hit *h)
{
	const struct json *td = json_get(params, "textDocument");
	const struct json *pos = json_get(params, "position");
	const char *uri = json_get_str(td, "uri");
	int64_t line, ch;
	if (!uri || json_get_int(pos, "line", &line) != 0 ||
	    json_get_int(pos, "character", &ch) != 0 || line < 0 || ch < 0)
		return -1;
	struct doc *d = doc_by_uri(s, uri);
	int64_t f = d ? live_file(s, d) : -1;
	if (f < 0)
		return 1;
	uint32_t off = (uint32_t)offset_of(s, d->text, d->len, line, ch);
	memset(h, 0, sizeof *h);
	for (uint32_t i = 0; i < s->prog.nmods; i++)
		for (uint32_t j = 0; j < s->prog.mods[i]->nfiles; j++) {
			struct node *root = s->prog.mods[i]->files[j].root;
			if (root && root->n && root->list[0]->sp.file == (uint32_t)f &&
			    !s->prog.mods[i]->files[j].copies)
				find_at(root, (uint32_t)f, off, h);
		}
	find_in_copies(s, (uint32_t)f, off, h);
	return h->n ? 0 : 1;
}

static void req_hover(struct server *s, const struct json *id, const struct json *params)
{
	struct hit h;
	int r = lookup(s, params, &h);
	if (r < 0) {
		respond_error(s, id, RPC_INVALID_PARAMS, "hover needs textDocument.uri and a position");
		return;
	}
	static struct sb b;
	b.n = 0;
	b.b[0] = '\0';
	if (r > 0 || !hover_text(s, &h, &b)) {
		respond_null(s, id);
		return;
	}
	begin_response(s, id);
	jw_obj(&s->out);
	jw_key(&s->out, "contents");
	jw_obj(&s->out);
	jw_key(&s->out, "kind");
	jw_str(&s->out, "markdown");
	jw_key(&s->out, "value");
	jw_strn(&s->out, b.b, b.n);
	jw_end(&s->out);
	jw_key(&s->out, "range");
	jw_range(&s->out, range_of(s, h.sp));
	jw_end(&s->out);
	end_response(s);
}

static void req_definition(struct server *s, const struct json *id, const struct json *params)
{
	struct hit h;
	int r = lookup(s, params, &h);
	if (r < 0) {
		respond_error(s, id, RPC_INVALID_PARAMS,
			      "definition needs textDocument.uri and a position");
		return;
	}
	struct decl *d = r == 0 ? real_decl(h.d) : NULL;
	span sp = {UINT32_MAX, 0, 0};
	if (d && d->kind == DK_MODULE && d->mod && d->mod->nfiles && d->mod->files[0].root &&
	    d->mod->files[0].root->n)
		sp = (span){d->mod->files[0].root->list[0]->sp.file, 0, 0};
	else if (d && d->kind != DK_BUILTIN && d->kind != DK_ERROR && d->kind != DK_MODULE &&
		 d->sp.end > d->sp.start)
		sp = d->sp;
	if (sp.file == UINT32_MAX || sp.file >= diag_file_count()) {
		respond_null(s, id);
		return;
	}
	begin_response(s, id);
	jw_obj(&s->out);
	jw_key(&s->out, "uri");
	jw_str(&s->out, file_uri(s, sp.file));
	jw_key(&s->out, "range");
	jw_range(&s->out, range_of(s, sp));
	jw_end(&s->out);
	end_response(s);
}


/* ---- editor queries ------------------------------------------------------ */

/* A request borrows the last checked tree. Build the source index in the
 * message arena: no pointers into a program survive a recheck. */
struct site {
	span sp, scope;
	struct node *x, *parent, *field;
	struct decl *d;
	int copy;              /* seen in a copy of a #[reflect] function */
};

struct query {
	struct server *s;
	arena *a;
	struct doc *doc;
	uint32_t file, off;
	struct module *mod;
	struct src_file *src;
	struct site *sites;
	uint32_t n, cap;
	int copies;            /* indexing copies of #[reflect] functions */
	struct token *tokens;
	uint32_t ntokens;
};

static int same_span(span a, span b)
{
	return a.file == b.file && a.start == b.start && a.end == b.end;
}

static int contains(span sp, uint32_t off)
{
	return sp.start <= off && off < sp.end;
}

static struct node *members(struct node *x)
{
	if (!x)
		return NULL;
	struct decl *d = real_decl(x->decl);
	if (d && (d->kind == DK_STRUCT || d->kind == DK_ENUM))
		return d->node;
	struct type *t = x->ty ? x->ty : d ? d->ty : NULL;
	while (t && t->kind == TY_REF)
		t = t->a;
	if (t && t->kind == TY_BITS)
		return t->node;
	return t && (t->kind == TY_STRUCT || t->kind == TY_ENUM) && t->decl ? t->decl->node : NULL;
}

static struct node *field_of(struct node *x, struct node *parent)
{
	if (x->kind == N_FIELD || x->kind == N_VARIANT)
		return x;
	struct node *owner = NULL;
	if (x->kind == N_MEMBER)
		owner = members(x->a);
	else if (x->kind == N_FIELD_INIT && parent && parent->kind == N_STRUCT_LIT)
		owner = members(parent->a);
	for (uint32_t i = 0; owner && i < owner->n; i++)
		if (owner->list[i]->name == x->name)
			return owner->list[i];
	return NULL;
}

static void index_tree(struct query *q, struct node *x, struct node *parent, span scope)
{
	if (!x || x->kind == N_EXTERN)  /* its functions also occur after the block */
		return;
	span sp = x->kind == N_IDENT ? x->sp : x->nsp;
	if (x->kind == N_SHADER || x->kind == N_PROGRAM)
		sp = x->aux;
	if (x->kind == N_NAMED_ARG && x->name)
		sp = (span){x->sp.file, x->sp.start, x->sp.start + (uint32_t)strlen(x->name)};
	if (x->name && sp.end > sp.start && sp.file == q->file && !(x->flags & NF_IMPLICIT)) {
		const struct source_file *sf = diag_file(sp.file);
		/* Reject synthetic nodes, including expanded struct updates. */
		if (sp.end <= sf->len && sp.end - sp.start == strlen(x->name) &&
		    !memcmp(sf->text + sp.start, x->name, sp.end - sp.start)) {
			struct decl *d = real_decl(x->decl);
			if (x->kind == N_NAMED_ARG && parent && parent->kind == N_CALL && parent->a) {
				struct decl *fn = real_decl(parent->a->decl);
				if (fn && fn->kind == DK_FN && fn->node)
					for (uint32_t i = 0; i < fn->node->n; i++)
						if (fn->node->list[i]->name == x->name)
							d = fn->node->list[i]->decl;
			}
			if (!d && parent && parent->kind == N_FILE && q->mod)
				d = real_decl(symtab_get(&q->mod->items, x->name));
			struct node *field = field_of(x, parent);
			/* A copy leaves out the arms its type does not take, so its
			 * locals are not all of the function's. */
			if (!q->copies || (d ? d->kind != DK_LOCAL && d->kind != DK_PARAM : field != NULL)) {
				q->sites = grow(q->a, q->sites, q->n, &q->cap, sizeof *q->sites);
				q->sites[q->n++] = (struct site){sp, scope, x, parent, field, d, q->copies};
			}
		}
	}
	switch (x->kind) {
	case N_FN: case N_BLOCK: case N_FOR: case N_ARM: case N_SELECT_ARM:
	case N_TRAILING: case N_IF: case N_WHILE: case N_STRUCT: case N_ENUM:
		scope = x->sp;
		break;
	default:
		break;
	}
	index_tree(q, x->a, x, scope);
	index_tree(q, x->b, x, scope);
	index_tree(q, x->c, x, scope);
	index_tree(q, x->d, x, scope);
	index_tree(q, x->attrs, x, scope);
	for (uint32_t i = 0; i < x->n; i++)
		index_tree(q, x->list[i], x, scope);
}

static int site_order(const void *a, const void *b)
{
	const struct site *x = a, *y = b;
	if (x->sp.start != y->sp.start)
		return x->sp.start < y->sp.start ? -1 : 1;
	if (x->copy != y->copy)
		return x->copy - y->copy;
	return (y->d != NULL) - (x->d != NULL);
}

static void index_file(struct query *q, struct module *m, struct src_file *src)
{
	q->mod = m;
	q->src = src;
	q->n = 0;
	struct node *root = src->root;
	if (root && root->n) {
		q->file = root->list[0]->sp.file;
		index_tree(q, root, NULL, root->sp);
		/* What a #[reflect] function of this file names is known in its
		 * copies only. */
		q->copies = 1;
		for (uint32_t i = 0; i < m->nfiles; i++)
			if (m->files[i].copies)
				index_tree(q, m->files[i].root, NULL, root->sp);
		q->copies = 0;
		if (q->n)
			qsort(q->sites, q->n, sizeof *q->sites, site_order);
		uint32_t n = 0;
		for (uint32_t i = 0; i < q->n; i++) {
			struct site *v = &q->sites[i];
			int known = 0;
			for (uint32_t j = n; v->copy && !known && j-- > 0 && same_span(q->sites[j].sp, v->sp);)
				known = q->sites[j].d == v->d && q->sites[j].field == v->field;
			if (!known)
				q->sites[n++] = *v;
		}
		q->n = n;
	}
}

static void index_current(struct query *q)
{
	struct program *p = &q->s->prog;
	for (uint32_t i = 0; i < p->nmods; i++) {
		struct module *m = p->mods[i];
		for (uint32_t j = 0; j < m->nfiles; j++) {
			struct node *r = m->files[j].root;
			if (r && r->n && r->list[0]->sp.file == q->file) {
				index_file(q, m, &m->files[j]);
				return;
			}
		}
	}
}

static struct site *site_at(struct query *q, uint32_t off)
{
	for (size_t i = 0; i < q->n; i++)
		if (contains(q->sites[i].sp, off))
			return &q->sites[i];
	return NULL;
}

static void tokenize(struct query *q)
{
	struct diag_held h;
	diag_hold(&h);
	q->tokens = lex(q->a, q->file, &q->ntokens);
	diag_unhold(&h, 1);
}

static void location(struct server *s, span sp)
{
	struct jw *w = &s->out;
	jw_obj(w);
	jw_key(w, "uri");
	jw_str(w, file_uri(s, sp.file));
	jw_key(w, "range");
	jw_range(w, range_of(s, sp));
	jw_end(w);
}

static void edit(struct jw *w, struct range r, const char *text)
{
	jw_obj(w);
	jw_key(w, "range");
	jw_range(w, r);
	jw_key(w, "newText");
	jw_str(w, text);
	jw_end(w);
}

static void formatting(struct query *q)
{
	struct server *s = q->s;
	struct jw *w = &s->out;
	/* The formatter registers a second source for its round trip. Give
	 * both files a private lifetime, even across repeated format calls. */
	drop_live(s);
	diag_reset();
	uint32_t f = diag_add_file(q->doc->path, q->doc->text, q->doc->len);
	struct diag_held h;
	diag_hold(&h);
	char *text;
	size_t len;
	jw_arr(w);
	if (!driver_format_text(f, q->a, &text, &len) &&
	    (len != q->doc->len || memcmp(text, q->doc->text, len)))
		edit(w, range_of(s, (span){f, 0, (uint32_t)q->doc->len}), text);
	jw_end(w);
	diag_unhold(&h, 1);
	diag_reset();
}

/* LSP SymbolKind. Both outline and workspace search use the flat
 * SymbolInformation form so clients need no hierarchy support. */
static int symbol_kind(struct node *x)
{
	switch (x->kind) {
	case N_FN: return 12;
	case N_STRUCT: return 23;
	case N_ENUM: return 10;
	case N_TRAIT: return 11;
	case N_TYPE_ALIAS: return 5;
	case N_REG: return 7;
	case N_PROGRAM: case N_SHADER: return 2;
	case N_BINDING: return x->op == TOK_KW_CONST ? 14 : 13;
	case N_FIELD: return 8;
	case N_VARIANT: return 22;
	default: return 0;
	}
}

static int matches(const char *name, const char *pattern)
{
	for (; *name && *pattern; name++)
		if (tolower((unsigned char)*name) == tolower((unsigned char)*pattern))
			pattern++;
	return !*pattern;
}

static void symbol(struct server *s, struct node *x, const char *pattern, const char *container)
{
	int kind = symbol_kind(x);
	if (!kind)
		return;
	struct node *n = x->kind == N_BINDING ? x->a : x;
	if (!n || !n->name || !matches(n->name, pattern))
		return;
	span sp = n->kind == N_IDENT ? n->sp : n->nsp;
	if (n->kind == N_SHADER || n->kind == N_PROGRAM)
		sp = n->aux;
	if (sp.end <= sp.start)
		return;
	struct jw *w = &s->out;
	jw_obj(w);
	jw_key(w, "name");
	jw_str(w, n->name);
	jw_key(w, "kind");
	jw_int(w, kind);
	jw_key(w, "location");
	location(s, sp);
	if (container) {
		jw_key(w, "containerName");
		jw_str(w, container);
	}
	jw_end(w);
}

static void symbols(struct server *s, struct node *root, const char *pattern)
{
	for (uint32_t i = 0; root && i < root->n; i++) {
		struct node *x = root->list[i];
		symbol(s, x, pattern, NULL);
		if (x->kind == N_STRUCT || x->kind == N_ENUM || x->kind == N_TRAIT)
			for (uint32_t j = 0; j < x->n; j++)
				symbol(s, x->list[j], pattern, x->name);
	}
}

struct seen_file {
	const char *uri;
	struct seen_file *next;
};

static void workspace_symbols(struct query *q, const char *pattern)
{
	struct server *s = q->s;
	struct seen_file *seen = NULL;
	jw_arr(&s->out);
	for (int k = -1; k < s->ndocs; k++) {
		if (k < 0) {
			/* Search a project before the editor has opened its first file. */
			if (!s->workspace)
				continue;
			char path[LSP_MAX_PATH];
			int n = snprintf(path, sizeof path, "%s/src/main.gyr", s->workspace);
			if (n < 0 || (size_t)n >= sizeof path)
				continue;
			char *root = project_main(path);
			if (!root)
				continue;
			if ((s->reused && !s->view.active) || !live_loaded(s, root))
				query_check(s, root);
			free(root);
		} else if (live_file(s, &s->docs[k]) < 0)
			continue;
		for (uint32_t i = 0; i < s->prog.nmods; i++) {
			struct module *m = s->prog.mods[i];
			if (m->std)
				continue;
			for (uint32_t j = 0; j < m->nfiles; j++) {
				struct node *r = m->files[j].root;
				if (!r || !r->n)
					continue;
				uint32_t f = r->list[0]->sp.file;
				if (diag_file(f)->name[0] == '<')
					continue;
				const char *uri = file_uri(s, f);
				struct seen_file *p = seen;
				while (p && strcmp(p->uri, uri))
					p = p->next;
				if (p)
					continue;
				p = arena_alloc(q->a, sizeof *p);
				p->uri = arena_strndup(q->a, uri, strlen(uri));
				p->next = seen;
				seen = p;
				symbols(s, r, pattern);
			}
		}
	}
	jw_end(&s->out);
}


static int identifier(const char *name)
{
	if (!name || !*name || isdigit((unsigned char)*name) || !strcmp(name, "_"))
		return 0;
	for (const unsigned char *p = (const unsigned char *)name; *p; p++)
		if (!isalnum(*p) && *p != '_')
			return 0;
	for (int k = TOK_KW_AFFINE; k <= TOK_KW_WHILE; k++)
		if (!strcmp(name, tok_spelling(k)))
			return 0;
#define RESERVED(word) if (!strcmp(name, word)) return 0;
	TOK_RESERVED_WORDS(RESERVED)
#undef RESERVED
	return 1;
}

static int declaration(const struct site *v)
{
	return (v->d && same_span(v->d->sp, v->sp)) || v->x == v->field;
}

static int same_symbol(const struct site *v, const struct site *target)
{
	/* A use through an explicit alias keeps its local spelling. */
	if (v->x->name != target->x->name)
		return 0;
	return target->d ? v->d == target->d : target->field && v->field == target->field;
}

static int editable(const struct site *v)
{
	if (!v || !identifier(v->x->name))
		return 0;
	if (!v->d)
		return v->field != NULL;
	return v->d->node && v->d->kind != DK_ERROR && v->d->kind != DK_MODULE &&
	       v->d->mod && !v->d->mod->std && v->d->name == v->x->name;
}

/* Check the declaration's namespace, including the other files of its
 * module. A qualified use does not introduce a binding in the caller. */
static const char *rename_conflict(struct query *q, struct site *target, const char *name)
{
	if (!target->d) {
		for (size_t i = 0; i < q->n; i++) {
			struct site *v = &q->sites[i];
			if (v->x != target->field || !v->parent)
				continue;
			for (uint32_t j = 0; j < v->parent->n; j++) {
				struct node *f = v->parent->list[j];
				if (f != v->x && f->name && !strcmp(f->name, name))
					return "field name already in use";
			}
		}
		return NULL;
	}
	const char *key = intern_cstr(&q->s->prog.names, name);
	struct decl *d = target->d;
	if (d->mod == q->mod && symtab_get(&q->mod->items, key) && key != d->name)
		return "name already in use";
	span scope = {0};
	int unqualified = 0;
	for (size_t i = 0; i < q->n; i++) {
		struct site *v = &q->sites[i];
		if (!same_symbol(v, target))
			continue;
		if (declaration(v))
			scope = v->scope;
		if (v->x->kind == N_IDENT)
			unqualified = 1;
	}
	if (!scope.end && !unqualified)
		return NULL;
	if (symtab_get(&q->src->imports, key) && key != d->name)
		return "name already imported";
	for (size_t i = 0; i < q->n; i++) {
		struct site *v = &q->sites[i];
		if (!v->d || !declaration(v) || v->d == d || v->x->name != key)
			continue;
		if (!scope.end || contains(scope, v->sp.start) || contains(v->scope, d->sp.start))
			return "name already in use";
	}
	return NULL;
}

/* Return an error string on conflicts; the caller discards the partial
 * response. Only source names sharing a resolved declaration are edited. */
static const char *references(struct query *q, const struct json *params, const char *name)
{
	struct server *s = q->s;
	struct jw *w = &s->out;
	struct site *hit = site_at(q, q->off);
	const struct json *include = json_get(json_get(params, "context"), "includeDeclaration");
	if (name) {
		if (!editable(hit) || !identifier(name))
			return "rename requires an editable declaration and a valid identifier";
		jw_obj(w);
		jw_key(w, "changes");
		jw_obj(w);
	} else {
		jw_arr(w);
	}
	if (hit && (hit->d || hit->field)) {
		struct site target = *hit;
		for (uint32_t i = 0; i < s->prog.nmods; i++) {
			struct module *m = s->prog.mods[i];
			if (target.d && target.d->mod != m && !target.d->pub &&
			    target.d->kind != DK_PARAM)
				continue;
			for (uint32_t j = 0; j < m->nfiles; j++) {
				if (m->files[j].copies)
					continue;
				index_file(q, m, &m->files[j]);
				if (name) {
					const char *err = rename_conflict(q, &target, name);
					if (err)
						return err;
				}
				int opened = 0;
				span last = {0};
				for (size_t k = 0; k < q->n; k++) {
					struct site *v = &q->sites[k];
					int match = !name && target.d ? v->d == target.d : same_symbol(v, &target);
					if (!match || same_span(last, v->sp))
						continue;
					last = v->sp;
					if (!name) {
						if (!declaration(v) || (include && include->kind == JSON_TRUE))
							location(s, v->sp);
						continue;
					}
					if (m->std)
						return "cannot rename a standard library symbol";
					if (!opened) {
						jw_key(w, file_uri(s, q->file));
						jw_arr(w);
						opened = 1;
					}
					if (v->x->kind == N_FIELD_INIT && !v->x->a && v->d && v->field) {
						/* A shorthand pattern declares a local and names a field. */
						size_t n = strlen(name) + strlen(v->x->name) + 3;
						char *expanded = arena_alloc(q->a, n);
						snprintf(expanded, n, "%s: %s", target.d ? v->x->name : name,
							 target.d ? name : v->x->name);
						edit(w, range_of(s, v->sp), expanded);
					} else {
						edit(w, range_of(s, v->sp), name);
					}
				}
				if (opened)
					jw_end(w);
			}
		}
	}
	jw_end(w);
	if (name)
		jw_end(w);
	return NULL;
}

/* Keep token indices in lockstep with the legend sent at initialize. */
enum semantic_kind {
	SEM_NAMESPACE, SEM_TYPE, SEM_STRUCT, SEM_ENUM, SEM_VARIANT, SEM_TRAIT,
	SEM_GENERIC, SEM_PARAM, SEM_VARIABLE, SEM_PROPERTY, SEM_FUNCTION, SEM_KEYWORD,
	SEM_STRING, SEM_NUMBER, SEM_COMMENT, SEM_OPERATOR
};

static const char *const legend[] = {
	"namespace", "type", "struct", "enum", "enumMember", "interface", "typeParameter",
	"parameter", "variable", "property", "function", "keyword", "string", "number",
	"comment", "operator"
};

static int classification(const struct site *v)
{
	if (!v)
		return SEM_VARIABLE;
	if (v->field)
		return v->field->kind == N_VARIANT ? SEM_VARIANT : SEM_PROPERTY;
	if (!v->d)
		return v->x->kind == N_MEMBER ? SEM_PROPERTY : SEM_VARIABLE;
	switch (v->d->kind) {
	case DK_MODULE: return SEM_NAMESPACE;
	case DK_STRUCT: return SEM_STRUCT;
	case DK_ENUM: return SEM_ENUM;
	case DK_TYPE: case DK_BUILTIN: return SEM_TYPE;
	case DK_TRAIT: return SEM_TRAIT;
	case DK_GENERIC: return SEM_GENERIC;
	case DK_PARAM: return SEM_PARAM;
	case DK_FN: return SEM_FUNCTION;
	case DK_REG: return SEM_PROPERTY;
	default: return SEM_VARIABLE;
	}
}

static void semantic_token(struct server *s, span sp, int kind, int flags, struct range *prev)
{
	struct range r = range_of(s, sp);
	for (uint32_t l = r.l0; l <= r.l1; l++) {
		uint32_t start = l == r.l0 ? r.c0 : 0, end = r.c1;
		if (l < r.l1) {
			const struct source_file *sf = diag_file(sp.file);
			uint32_t e = sf->line_starts[l + 1] - 1;
			if (e && sf->text[e - 1] == '\r')
				e--;
			end = units(s, sf->text, sf->line_starts[l], e);
		}
		if (end <= start)
			continue;
		jw_int(&s->out, l - prev->l0);
		jw_int(&s->out, l == prev->l0 ? start - prev->c0 : start);
		jw_int(&s->out, end - start);
		jw_int(&s->out, kind);
		jw_int(&s->out, flags);
		prev->l0 = l;
		prev->c0 = start;
	}
}

static void semantic_tokens(struct query *q)
{
	struct jw *w = &q->s->out;
	jw_obj(w);
	jw_key(w, "data");
	jw_arr(w);
	tokenize(q);
	struct range prev = {0};
	size_t site = 0;
	uint32_t from = 0;
	const char *text = q->doc->text;
	for (uint32_t i = 0; i < q->ntokens; i++) {
		struct token t = q->tokens[i];
		for (uint32_t j = from; j + 1 < t.sp.start; j++) {
			if (text[j] != '/' || text[j + 1] != '/')
				continue;
			uint32_t e = j;
			while (e < t.sp.start && text[e] != '\n' && text[e] != '\r')
				e++;
			semantic_token(q->s, (span){q->file, j, e}, SEM_COMMENT, 0, &prev);
			j = e;
		}
		from = t.sp.end;
		int kind, flags = 0;
		switch (t.kind) {
		case TOK_NEWLINE: case TOK_EOF: case TOK_ERROR: continue;
		case TOK_IDENT: {
			while (site < q->n && q->sites[site].sp.start < t.sp.start)
				site++;
			struct site *v = site < q->n && same_span(q->sites[site].sp, t.sp)
				? &q->sites[site] : NULL;
			kind = classification(v);
			if (v && declaration(v))
				flags |= 1;
			if (v && v->d && (v->d->kind == DK_CONST || v->d->kind == DK_LOCAL ||
					  v->d->kind == DK_PARAM) && !v->d->mut)
				flags |= 2;
			break;
		}
		case TOK_INT: case TOK_DECIMAL: kind = SEM_NUMBER; break;
		case TOK_STRING: case TOK_BYTE: case TOK_BYTES: kind = SEM_STRING; break;
		default:
			if (t.kind >= TOK_COMMA)
				continue;
			kind = t.kind <= TOK_KW_WHILE ? SEM_KEYWORD : SEM_OPERATOR;
		}
		semantic_token(q->s, t.sp, kind, flags, &prev);
	}
	jw_end(w);
	jw_end(w);
}


/* Completion candidates, in resolver precedence order. Sort by spelling
 * for deterministic results independent of symbol table slot order. */
struct candidate {
	const char *label;
	struct decl *d;
	int kind;
	size_t rank;
};

struct choices {
	struct query *q;
	const char *prefix;
	size_t len;
	uint32_t n, cap;
	struct candidate *list;
};

static void offer(struct choices *c, const char *label, struct decl *d, int kind)
{
	if (!label || !strcmp(label, "_") || strncmp(label, c->prefix, c->len))
		return;
	c->list = grow(c->q->a, c->list, c->n, &c->cap, sizeof *c->list);
	c->list[c->n] = (struct candidate){label, real_decl(d), kind, c->n};
	c->n++;
}

static void offer_table(struct choices *c, struct symtab *t, int public_only)
{
	for (uint32_t i = 0; i < t->cap; i++) {
		struct decl *d = t->slots[i];
		if (d && (!public_only || d->pub))
			offer(c, d->name, d, 0);
	}
}

static int candidate_order(const void *a, const void *b)
{
	const struct candidate *x = a, *y = b;
	int cmp = strcmp(x->label, y->label);
	return cmp ? cmp : (x->rank > y->rank) - (x->rank < y->rank);
}

static int completion_kind(struct candidate v)
{
	if (v.kind)
		return v.kind;
	if (!v.d)
		return 1;
	switch (v.d->kind) {
	case DK_FN: return 3;
	case DK_ENUM: return 13;
	case DK_STRUCT: return 22;
	case DK_MODULE: return 9;
	case DK_TYPE: case DK_BUILTIN: return 7;
	case DK_REG: return 10;
	case DK_CONST: return 21;
	case DK_TRAIT: return 8;
	case DK_GENERIC: return 25;
	default: return 6;
	}
}

static void visible_names(struct choices *c)
{
	struct query *q = c->q;
	struct program *p = &q->s->prog;
	for (size_t i = q->n; i-- > 0;) {
		struct site *v = &q->sites[i];
		if (!v->d || !declaration(v) || v->sp.end > q->off || !contains(v->scope, q->off))
			continue;
		if (v->parent && v->parent->kind == N_BINDING && v->parent->sp.end > q->off)
			continue;
		if (v->d->kind == DK_LOCAL || v->d->kind == DK_PARAM || v->d->kind == DK_GENERIC)
			offer(c, v->d->name, v->d, 0);
	}
	if (q->src)
		offer_table(c, &q->src->imports, 0);
	if (q->mod)
		offer_table(c, &q->mod->items, 0);
	offer_table(c, &p->builtins, 0);
	for (uint32_t i = 0; i < p->nmods; i++) {
		struct module *m = p->mods[i];
		if (m->name && (!strncmp(m->name, "hal.devices.", 12) ||
				!strncmp(m->name, "hal.hosts.", 10)))
			offer_table(c, &m->items, 1);
	}
	for (int k = TOK_KW_AFFINE; k <= TOK_KW_WHILE; k++)
		offer(c, tok_spelling(k), NULL, 14);
}

static void member_names(struct choices *c, uint32_t dot)
{
	struct query *q = c->q;
	while (dot && isspace((unsigned char)q->doc->text[dot - 1]))
		dot--;
	if (!dot || !q->src)
		return;
	struct hit h = {0};
	find_at(q->src->root, q->file, dot - 1, &h);
	struct site *v = site_at(q, dot - 1);
	struct decl *d = v ? v->d : real_decl(h.d);
	if (d && d->kind == DK_MODULE && d->mod) {
		offer_table(c, &d->mod->items, 1);
	} else if (d && d->reg) {
		for (uint32_t i = 0; i < d->reg->n; i++)
			offer(c, d->reg->f[i].name, NULL, 5);
	} else {
		struct node *owner = members(v ? v->x : h.n);
		for (uint32_t i = 0; owner && i < owner->n; i++) {
			struct node *f = owner->list[i];
			offer(c, f->name, NULL, f->kind == N_VARIANT ? 20 : 5);
		}
	}
}

/* Syntax errors stop resolution. Check a temporary buffer with the
 * unfinished suffix removed or closed. Offsets before it are unchanged.
 * The actual document and its published diagnostics never change. */
static void recover(struct query *q, uint32_t start, uint32_t end, const char *insert)
{
	struct doc *d = q->doc;
	char *original = d->text;
	size_t len = d->len, n = strlen(insert);
	char *tmp = arena_alloc(q->a, start + n + len - end + 1);
	memcpy(tmp, original, start);
	memcpy(tmp + start, insert, n);
	memcpy(tmp + start + n, original + end, len - end);
	d->text = tmp;
	d->len = start + n + len - end;
	drop_live(q->s);
	int64_t f = live_file(q->s, d);
	d->text = original;
	d->len = len;
	q->src = NULL;
	q->mod = NULL;
	q->n = 0;
	if (f >= 0) {
		q->file = (uint32_t)f;
		index_current(q);
	}
}

static void completion(struct query *q)
{
	struct jw *w = &q->s->out;
	const char *text = q->doc->text;
	uint32_t start = q->off;
	while (start && (isalnum((unsigned char)text[start - 1]) || text[start - 1] == '_'))
		start--;
	struct choices c = {.q = q, .prefix = text + start, .len = q->off - start};
	int member = start && text[start - 1] == '.';
	int repaired = member && q->s->prog.parse_errors;
	if (repaired)
		recover(q, start - 1, q->off, "");
	if (member)
		member_names(&c, start - 1);
	else
		visible_names(&c);
	if (c.n)
		qsort(c.list, c.n, sizeof *c.list, candidate_order);
	jw_arr(w);
	for (size_t i = 0; i < c.n; i++) {
		struct candidate v = c.list[i];
		if (i && !strcmp(v.label, c.list[i - 1].label))
			continue;
		jw_obj(w);
		jw_key(w, "label");
		jw_str(w, v.label);
		jw_key(w, "kind");
		jw_int(w, completion_kind(v));
		if (v.d && v.d->kind != DK_BUILTIN) {
			struct sb b = {0};
			decl_line(&b, v.d);
			jw_key(w, "detail");
			jw_str(w, b.b);
		}
		jw_end(w);
	}
	jw_end(w);
	if (repaired)
		drop_live(q->s);
}

/* Walk tokens backwards so nested calls, literals and comments cannot
 * contribute commas to the active argument. */
static void signature_help(struct query *q)
{
	struct jw *w = &q->s->out;
	tokenize(q);
	uint32_t depth = 0, arg = 0, callee = 0;
	for (uint32_t i = q->ntokens; i-- > 0;) {
		struct token t = q->tokens[i];
		if (t.sp.start >= q->off)
			continue;
		if (t.kind == TOK_RPAREN || t.kind == TOK_RBRACKET || t.kind == TOK_RBRACE)
			depth++;
		if (t.kind == TOK_LPAREN || t.kind == TOK_LBRACKET || t.kind == TOK_LBRACE) {
			if (!depth) {
				if (t.kind == TOK_LPAREN && i)
					callee = q->tokens[i - 1].sp.end;
				break;
			}
			depth--;
		}
		if (!depth && t.kind == TOK_COMMA)
			arg++;
	}
	int repaired = callee && q->s->prog.parse_errors;
	if (repaired)
		recover(q, q->off, q->off, ")");
	struct site *v = callee ? site_at(q, callee - 1) : NULL;
	struct decl *d = v ? v->d : NULL;
	if (d && d->kind == DK_FN && d->node) {
		struct sb b = {0};
		decl_line(&b, d);
		jw_obj(w);
		jw_key(w, "signatures");
		jw_arr(w);
		jw_obj(w);
		jw_key(w, "label");
		jw_str(w, b.b);
		jw_key(w, "parameters");
		jw_arr(w);
		for (uint32_t i = 0; i < d->node->n; i++) {
			struct node *p = d->node->list[i];
			jw_obj(w);
			jw_key(w, "label");
			jw_str(w, p->name ? p->name : "_");
			jw_end(w);
		}
		jw_end(w);
		jw_end(w);
		jw_end(w);
		jw_key(w, "activeSignature");
		jw_int(w, 0);
		jw_key(w, "activeParameter");
		jw_int(w, arg);
		jw_end(w);
	} else {
		jw_null(w);
	}
	if (repaired)
		drop_live(q->s);
}


static int read_position(const struct json *p, uint32_t *l, uint32_t *c)
{
	int64_t line, ch;
	if (json_get_int(p, "line", &line) || json_get_int(p, "character", &ch) ||
	    line < 0 || ch < 0 || line > INT32_MAX || ch > INT32_MAX)
		return 0;
	*l = (uint32_t)line;
	*c = (uint32_t)ch;
	return 1;
}

static int before_pos(uint32_t l, uint32_t c, uint32_t line, uint32_t ch)
{
	return l < line || (l == line && c < ch);
}

static int in_range(struct range r, uint32_t l, uint32_t c)
{
	return !before_pos(l, c, r.l0, r.c0) && !before_pos(r.l1, r.c1, l, c);
}

static void hint(struct query *q, struct range r, uint32_t off, int kind,
		 const char *label, const char *tooltip)
{
	uint32_t l, c;
	pos_of(q->s, q->file, off, &l, &c);
	if (!in_range(r, l, c))
		return;
	struct jw *w = &q->s->out;
	jw_obj(w);
	jw_key(w, "position");
	jw_pos(w, l, c);
	jw_key(w, "label");
	jw_str(w, label);
	jw_key(w, "kind");
	jw_int(w, kind);
	if (tooltip) {
		jw_key(w, "tooltip");
		jw_str(w, tooltip);
	}
	jw_end(w);
}

static void inlay_hints(struct query *q, struct range r)
{
	struct jw *w = &q->s->out;
	jw_arr(w);
	for (size_t i = 0; i < q->n; i++) {
		struct site *v = &q->sites[i];
		struct decl *d = v->d;
		struct node *p = v->parent;
		if (!d || !p)
			continue;
		if (p->kind == N_BINDING && p->a == v->x && !p->b && d->ty &&
		    d->ty->kind != TY_ERROR && d->kind == DK_LOCAL) {
			char type[256];
			struct sb b = {0};
			sbf(&b, ": %s", tystr(d->ty, type, sizeof type));
			const char *root = root_of(q->s, d);
			if (root)
				sbf(&b, " (root: %s)", root);
			hint(q, r, v->sp.end, 1, b.b, NULL);
		}
		if (is_pin(d) && !declaration(v)) {
			unsigned port, bit;
			if (pin_of(d, &port, &bit)) {
				struct sb label = {0}, tooltip = {0};
				sbf(&label, " (port %c, bit %u)", (char)port, bit);
				hover_pin(q->s, &tooltip, d);
				hint(q, r, v->sp.end, 1, label.b, tooltip.b);
			}
		}
		if (p->kind == N_CALL && p->a == v->x && d->kind == DK_FN && d->node) {
			for (uint32_t j = 0; j < p->n && j < d->node->n; j++) {
				struct node *a = p->list[j], *param = d->node->list[j];
				if (!param->name || a->kind == N_NAMED_ARG || a->sp.file != q->file ||
				    a->name == param->name || !strcmp(param->name, "_"))
					continue;
				struct sb b = {0};
				sbf(&b, "%s: ", param->name);
				hint(q, r, a->sp.start, 2, b.b, NULL);
			}
		}
	}
	jw_end(w);
}

/* A single insertion, deletion, substitution or transposition. */
static int near_name(const char *a, const char *b)
{
	while (*a && *a == *b)
		a++, b++;
	if (!*a || !*b)
		return (*a && !a[1]) || (*b && !b[1]);
	return !strcmp(a + 1, b) || !strcmp(a, b + 1) || !strcmp(a + 1, b + 1) ||
	       (a[0] == b[1] && a[1] == b[0] && !strcmp(a + 2, b + 2));
}

static const char *correction(struct query *q, struct site *v)
{
	struct choices c = {.q = q, .prefix = ""};
	q->off = v->sp.start;
	visible_names(&c);
	const char *name = NULL;
	for (uint32_t i = 0; i < c.n; i++) {
		struct candidate item = c.list[i];
		if (!item.d || !near_name(v->x->name, item.label))
			continue;
		if (name && strcmp(name, item.label))
			return NULL;  /* ambiguous */
		name = item.label;
	}
	return name;
}

/* A quick fix must still match the checked source, even if the client
 * sends diagnostics from an earlier version of the buffer. */
static void code_actions(struct query *q, const struct json *ctx, struct range r)
{
	struct jw *w = &q->s->out;
	const struct json *diags = json_get(ctx, "diagnostics");
	const struct json *only = json_get(ctx, "only");
	jw_arr(w);
	if (only && only->kind == JSON_ARRAY) {
		uint32_t i = 0;
		while (i < only->n && (only->v[i]->kind != JSON_STRING ||
				       strcmp(only->v[i]->s, "quickfix")))
			i++;
		if (i == only->n) {
			jw_end(w);
			return;
		}
	}
	for (size_t i = 0; i < q->n; i++) {
		struct site *v = &q->sites[i];
		struct decl *d = v->d;
		int unused = d && d->kind == DK_LOCAL && !d->used && declaration(v) && d->name[0] != '_';
		int unknown = !d && v->x->kind == N_IDENT && !q->s->prog.parse_errors;
		if (!unused && !unknown)
			continue;
		struct range at = range_of(q->s, v->sp);
		if (before_pos(at.l1, at.c1, r.l0, r.c0) || before_pos(r.l1, r.c1, at.l0, at.c0))
			continue;
		struct sb msg = {0};
		sbf(&msg, unused ? "unused binding '%s'" : "'%s' is not defined", v->x->name);
		for (uint32_t j = 0; diags && diags->kind == JSON_ARRAY && j < diags->n; j++) {
			const struct json *diag = diags->v[j];
			const char *message = json_get_str(diag, "message");
			uint32_t line, ch;
			if (!message || strcmp(msg.b, message) ||
			    !read_position(json_get(json_get(diag, "range"), "start"), &line, &ch) ||
			    line != at.l0 || ch != at.c0)
				continue;
			struct sb replacement = {0}, title = {0};
			if (unused) {
				if (v->x->kind == N_FIELD_INIT)
					sbf(&replacement, "%s: _", d->name);
				else
					sbf(&replacement, "_%s", d->name);
				sbf(&title, "Mark '%s' as intentionally unused", d->name);
			} else {
				const char *name = correction(q, v);
				if (!name)
					break;
				sbf(&replacement, "%s", name);
				sbf(&title, "Change '%s' to '%s'", v->x->name, name);
			}
			jw_obj(w);
			jw_key(w, "title");
			jw_str(w, title.b);
			jw_key(w, "kind");
			jw_str(w, "quickfix");
			jw_key(w, "diagnostics");
			jw_arr(w);
			jw_value(w, diag, 0);
			jw_end(w);
			jw_key(w, "edit");
			jw_obj(w);
			jw_key(w, "changes");
			jw_obj(w);
			jw_key(w, q->doc->uri);
			jw_arr(w);
			edit(w, at, replacement.b);
			jw_end(w);
			jw_end(w);
			jw_end(w);
			jw_end(w);
			break;
		}
	}
	jw_end(w);
}

static void triggers(struct jw *w, const char *key, const char *a, const char *b)
{
	jw_key(w, key);
	jw_obj(w);
	jw_key(w, "triggerCharacters");
	jw_arr(w);
	jw_str(w, a);
	if (b)
		jw_str(w, b);
	jw_end(w);
	jw_end(w);
}

static void editor_capabilities(struct jw *w)
{
	static const char *const providers[] = {
		"referencesProvider", "documentFormattingProvider", "documentSymbolProvider",
		"workspaceSymbolProvider", "inlayHintProvider", "codeActionProvider"
	};
	for (size_t i = 0; i < sizeof providers / sizeof *providers; i++) {
		jw_key(w, providers[i]);
		jw_bool(w, 1);
	}
	triggers(w, "completionProvider", ".", NULL);
	triggers(w, "signatureHelpProvider", "(", ",");
	jw_key(w, "renameProvider");
	jw_obj(w);
	jw_key(w, "prepareProvider");
	jw_bool(w, 1);
	jw_end(w);
	jw_key(w, "semanticTokensProvider");
	jw_obj(w);
	jw_key(w, "legend");
	jw_obj(w);
	jw_key(w, "tokenTypes");
	jw_arr(w);
	for (size_t i = 0; i < sizeof legend / sizeof *legend; i++)
		jw_str(w, legend[i]);
	jw_end(w);
	jw_key(w, "tokenModifiers");
	jw_arr(w);
	jw_str(w, "declaration");
	jw_str(w, "readonly");
	jw_end(w);
	jw_end(w);
	jw_key(w, "full");
	jw_bool(w, 1);
	jw_end(w);
}

static void editor_request(struct server *s, arena *a, const struct json *id,
			   const char *method, const struct json *params)
{
	struct query q = {.s = s, .a = a};
	const char *uri = json_get_str(json_get(params, "textDocument"), "uri");
	struct jw *w = &s->out;
	const char *error = NULL;
	begin_response(s, id);
	if (!strcmp(method, "workspace/symbol")) {
		const char *pattern = json_get_str(params, "query");
		if (!pattern)
			goto invalid;
		workspace_symbols(&q, pattern);
		end_response(s);
		return;
	}
	static const char *const methods[] = {
		"textDocument/formatting", "textDocument/documentSymbol", "textDocument/semanticTokens/full",
		"textDocument/inlayHint", "textDocument/codeAction", "textDocument/completion",
		"textDocument/signatureHelp", "textDocument/prepareRename", "textDocument/references",
		"textDocument/rename", NULL
	};
	size_t i = 0;
	while (methods[i] && strcmp(methods[i], method))
		i++;
	if (!methods[i]) {
		respond_null(s, id);
		return;
	}
	if (!uri)
		goto invalid;
	method += sizeof "textDocument/" - 1;
	q.doc = doc_by_uri(s, uri);
	if (!q.doc || !q.doc->real) {
		respond_null(s, id);
		return;
	}
	if (!strcmp(method, "formatting")) {
		formatting(&q);
		end_response(s);
		return;
	}
	int64_t f = live_file(s, q.doc);
	if (f < 0) {
		respond_null(s, id);
		return;
	}
	q.file = (uint32_t)f;
	index_current(&q);
	if (!strcmp(method, "semanticTokens/full")) {
		semantic_tokens(&q);
	} else if (!strcmp(method, "documentSymbol")) {
		jw_arr(w);
		symbols(s, q.src ? q.src->root : NULL, "");
		jw_end(w);
	} else if (!strcmp(method, "inlayHint") || !strcmp(method, "codeAction")) {
		const struct json *range = json_get(params, "range");
		struct range r;
		if (!read_position(json_get(range, "start"), &r.l0, &r.c0) ||
		    !read_position(json_get(range, "end"), &r.l1, &r.c1))
			goto invalid;
		if (!strcmp(method, "inlayHint"))
			inlay_hints(&q, r);
		else
			code_actions(&q, json_get(params, "context"), r);
	} else {
		uint32_t l, c;
		if (!read_position(json_get(params, "position"), &l, &c))
			goto invalid;
		q.off = (uint32_t)offset_of(s, q.doc->text, q.doc->len, l, c);
		if (!strcmp(method, "completion"))
			completion(&q);
		else if (!strcmp(method, "signatureHelp"))
			signature_help(&q);
		else if (!strcmp(method, "prepareRename")) {
			struct site *v = site_at(&q, q.off);
			if (editable(v))
				jw_range(w, range_of(s, v->sp));
			else
				jw_null(w);
		} else if (!strcmp(method, "references")) {
			error = references(&q, params, NULL);
		} else if (!strcmp(method, "rename")) {
			const struct json *name = json_get(params, "newName");
			if (!name || name->kind != JSON_STRING || strlen(name->s) != name->len)
				goto invalid;
			error = references(&q, params, name->s);
		}
	}
	if (error)
		respond_error(s, id, RPC_INVALID_PARAMS, error);
	else
		end_response(s);
	return;
invalid:
	respond_error(s, id, RPC_INVALID_PARAMS, "invalid editor request parameters");
}


/* ---- documents ----------------------------------------------------------- */

static void set_text(struct doc *d, const char *text, size_t len)
{
	char *t = malloc(len + 1);
	if (!t)
		abort();
	memcpy(t, text, len);
	t[len] = '\0';
	free(d->text);
	d->text = t;
	d->len = len;
}

static void free_doc(struct doc *d)
{
	free(d->uri);
	free(d->path);
	free(d->real);
	free(d->text);
	free(d->cover);
	memset(d, 0, sizeof *d);
}

static int did_open(struct server *s, const struct json *params)
{
	const struct json *td = json_get(params, "textDocument");
	const char *uri = json_get_str(td, "uri");
	const struct json *text = json_get(td, "text");
	if (!uri || !text || text->kind != JSON_STRING)
		return 0;
	struct doc *d = doc_by_uri(s, uri);
	if (!d) {
		if (s->ndocs == LSP_MAX_DOCS) {
			char msg[512];
			snprintf(msg, sizeof msg, "gyr lsp: too many open documents (the limit is %d, "
				 "LSP_MAX_DOCS); %s is not checked", LSP_MAX_DOCS, uri);
			show_message(s, 1, msg);
			return 0;
		}
		d = &s->docs[s->ndocs++];
		d->uri = xstrdup(uri);
		d->path = uri_path(uri);
		d->real = d->path ? canonical(d->path) : NULL;
	}
	set_text(d, text->s, text->len);
	d->fresh = 1;
	return 1;
}

static int did_change(struct server *s, const struct json *params)
{
	const struct json *td = json_get(params, "textDocument");
	const struct json *ch = json_get(params, "contentChanges");
	struct doc *d = doc_by_uri(s, json_get_str(td, "uri") ? json_get_str(td, "uri") : "");
	if (!d || !ch || ch->kind != JSON_ARRAY)
		return 0;
	for (uint32_t i = 0; i < ch->n; i++) {
		const struct json *c = ch->v[i];
		const struct json *text = json_get(c, "text");
		const struct json *r = json_get(c, "range");
		if (!text || text->kind != JSON_STRING)
			continue;
		if (!r) {
			set_text(d, text->s, text->len);
			continue;
		}
		/* Each range addresses the result of the previous change. */
		const struct json *a = json_get(r, "start"), *e = json_get(r, "end");
		int64_t al, ac, el, ec;
		if (json_get_int(a, "line", &al) || json_get_int(a, "character", &ac) ||
		    json_get_int(e, "line", &el) || json_get_int(e, "character", &ec) || al < 0 ||
		    ac < 0 || el < 0 || ec < 0)
			continue;
		size_t from = offset_of(s, d->text, d->len, al, ac);
		size_t to = offset_of(s, d->text, d->len, el, ec);
		if (to < from) {
			size_t t = from;
			from = to;
			to = t;
		}
		size_t n = from + text->len + (d->len - to);
		char *t = malloc(n + 1);
		if (!t)
			abort();
		memcpy(t, d->text, from);
		memcpy(t + from, text->s, text->len);
		memcpy(t + from + text->len, d->text + to, d->len - to);
		t[n] = '\0';
		free(d->text);
		d->text = t;
		d->len = n;
	}
	return 1;
}

static int did_close(struct server *s, const struct json *params)
{
	const char *uri = json_get_str(json_get(params, "textDocument"), "uri");
	struct doc *d = uri ? doc_by_uri(s, uri) : NULL;
	if (!d)
		return 0;
	free_doc(d);
	int i = (int)(d - s->docs);
	memmove(&s->docs[i], &s->docs[i + 1], (size_t)(s->ndocs - i - 1) * sizeof *d);
	s->ndocs--;
	memset(&s->docs[s->ndocs], 0, sizeof *d);
	/* The live program read its text: it is checked again below. */
	return 1;
}

/* ---- the protocol (docs/lsp.md §1) --------------------------------------- */

static void req_initialize(struct server *s, const struct json *id, const struct json *params)
{
	const struct json *enc = json_get(json_get(json_get(params, "capabilities"), "general"),
					  "positionEncodings");
	s->utf8 = 0;
	for (uint32_t i = 0; enc && enc->kind == JSON_ARRAY && i < enc->n; i++)
		if (enc->v[i]->kind == JSON_STRING && !strcmp(enc->v[i]->s, "utf-8"))
			s->utf8 = 1;
	const char *root = json_get_str(params, "rootUri");
	if (root)
		s->workspace = uri_path(root);
	s->initialized = 1;
	begin_response(s, id);
	struct jw *w = &s->out;
	jw_obj(w);
	jw_key(w, "capabilities");
	jw_obj(w);
	jw_key(w, "positionEncoding");
	jw_str(w, s->utf8 ? "utf-8" : "utf-16");
	jw_key(w, "textDocumentSync");
	jw_obj(w);
	jw_key(w, "openClose");
	jw_bool(w, 1);
	jw_key(w, "change");
	jw_int(w, 2);  /* incremental; full replacements are accepted too */
	jw_end(w);
	jw_key(w, "hoverProvider");
	jw_bool(w, 1);
	jw_key(w, "definitionProvider");
	jw_bool(w, 1);
	editor_capabilities(w);
	jw_end(w);
	jw_key(w, "serverInfo");
	jw_obj(w);
	jw_key(w, "name");
	jw_str(w, "gyr");
	jw_end(w);
	jw_end(w);
	end_response(s);
}

/* One message. Returns -1 to go on, else the exit code. */
static int dispatch(struct server *s, const char *body, size_t len, arena *a)
{
	char err[160];
	struct json *m = json_parse(a, body, len, err, sizeof err);
	if (!m) {
		char msg[200];
		snprintf(msg, sizeof msg, "parse error: %s", err);
		respond_error(s, NULL, RPC_PARSE_ERROR, msg);
		return -1;
	}
	const struct json *id = json_get(m, "id");
	const char *method = json_get_str(m, "method");
	const struct json *params = json_get(m, "params");
	if (m->kind != JSON_OBJECT) {
		respond_error(s, NULL, RPC_INVALID_REQUEST, "a message is a JSON object");
		return -1;
	}
	if (id && id->kind != JSON_STRING && !(id->kind == JSON_NUMBER && id->is_int)) {
		respond_error(s, NULL, RPC_INVALID_REQUEST, "an id is an integer or a string");
		return -1;
	}
	if (!method) {
		if (id && (json_get(m, "result") || json_get(m, "error")))
			return -1;  /* a response: this server sends no requests */
		respond_error(s, id, RPC_INVALID_REQUEST, "a request names its method");
		return -1;
	}
	if (!id) {  /* a notification */
		if (!strcmp(method, "exit"))
			return s->shut_down ? EXIT_OK : EXIT_ERRORS;
		if (!s->initialized || s->shut_down)
			return -1;
		int changed = 0;
		if (!strcmp(method, "textDocument/didOpen"))
			changed = did_open(s, params);
		else if (!strcmp(method, "textDocument/didChange"))
			changed = did_change(s, params);
		else if (!strcmp(method, "textDocument/didClose"))
			changed = did_close(s, params);
		if (changed)
			cycle(s);
		return -1;  /* initialized, didSave, $/..., anything else: nothing to do */
	}
	if (!strcmp(method, "initialize")) {
		if (s->initialized)
			respond_error(s, id, RPC_INVALID_REQUEST, "initialize was already called");
		else
			req_initialize(s, id, params);
		return -1;
	}
	if (!s->initialized) {
		respond_error(s, id, RPC_NOT_INITIALIZED, "the server is not initialized");
		return -1;
	}
	if (s->shut_down) {
		respond_error(s, id, RPC_INVALID_REQUEST, "the server is shut down");
		return -1;
	}
	if (!strcmp(method, "shutdown")) {
		s->shut_down = 1;
		respond_null(s, id);
	} else if (!strcmp(method, "textDocument/hover")) {
		req_hover(s, id, params);
	} else if (!strcmp(method, "textDocument/definition")) {
		req_definition(s, id, params);
	} else if (!strncmp(method, "$/", 2)) {
		respond_error(s, id, RPC_METHOD_NOT_FOUND, "method not found");
	} else {
		editor_request(s, a, id, method, params);
	}
	return -1;
}

/* Reads one framed message: 1 with *body (malloc'd) and *len, 0 at the
 * end of the input, -1 for a frame that is refused (err says why). */
static int read_message(FILE *in, char **body, size_t *len, char *err, size_t errn)
{
	char line[LSP_MAX_HEADER + 1];
	long long clen = -1;
	int any = 0;
	err[0] = '\0';
	for (;;) {
		size_t n = 0;
		int c, over = 0;
		while ((c = getc(in)) != EOF && c != '\n') {
			if (n < LSP_MAX_HEADER)
				line[n++] = (char)c;
			else
				over = 1;
		}
		if (c == EOF)
			return 0;
		if (n && line[n - 1] == '\r')
			n--;
		line[n] = '\0';
		if (n == 0) {
			if (!any)
				continue;  /* blank lines between messages */
			break;
		}
		any = 1;
		if (over) {
			snprintf(err, errn, "a header line is longer than %d bytes (LSP_MAX_HEADER)",
				 LSP_MAX_HEADER);
			continue;
		}
		static const char cl[] = "content-length:";
		size_t k = 0;
		while (k < sizeof cl - 1 && (line[k] | 32) == cl[k])
			k++;
		if (k < sizeof cl - 1)
			continue;  /* Content-Type and the rest */
		const char *p = line + k;
		while (*p == ' ' || *p == '\t')
			p++;
		long long v = 0;
		int digits = 0;
		for (; *p >= '0' && *p <= '9' && v <= (long long)JSON_MAX_BYTES * 16; p++, digits++)
			v = v * 10 + (*p - '0');
		while (*p == ' ' || *p == '\t')
			p++;
		if (!digits || *p) {
			snprintf(err, errn, "Content-Length is not a number");
			continue;
		}
		clen = v;
	}
	if (err[0]) {
		/* Refused; the body, when its length is known, is skipped. */
		for (long long i = 0; i < clen && clen <= (long long)JSON_MAX_BYTES; i++)
			if (getc(in) == EOF)
				return 0;
		return -1;
	}
	if (clen < 0) {
		snprintf(err, errn, "a message needs a Content-Length header");
		return -1;
	}
	if (clen > (long long)JSON_MAX_BYTES) {
		for (long long i = 0; i < clen; i++)
			if (getc(in) == EOF)
				return 0;
		snprintf(err, errn, "a message of %lld bytes is over the limit of %u (JSON_MAX_BYTES)",
			 clen, JSON_MAX_BYTES);
		return -1;
	}
	char *b = malloc((size_t)clen + 1);
	if (!b)
		abort();
	size_t got = fread(b, 1, (size_t)clen, in);
	if (got != (size_t)clen) {
		free(b);
		return 0;
	}
	b[clen] = '\0';
	*body = b;
	*len = (size_t)clen;
	return 1;
}

int cmd_lsp(const struct opts *o)
{
	if (o->ninputs) {
		error_plain("lsp: takes no files; it speaks LSP on stdin and stdout (docs/toolchain.md)");
		return EXIT_USAGE;
	}
	struct server *s = calloc(1, sizeof *s);
	if (!s)
		abort();
	s->o = o;
	s->profile = o->profile;
	module_cache_enable(!o->no_cache);
	roots_cache_enable(!o->no_cache);
	arena a = {0};
	int rc = -1;
	while (rc < 0) {
		char *body = NULL, err[160];
		size_t len = 0;
		int r = read_message(stdin, &body, &len, err, sizeof err);
		if (r == 0) {
			rc = s->shut_down ? EXIT_OK : EXIT_ERRORS;
		} else if (r < 0) {
			char msg[200];
			snprintf(msg, sizeof msg, "parse error: %s", err);
			respond_error(s, NULL, RPC_PARSE_ERROR, msg);
		} else {
			struct timespec t0, t1;
			if (s->profile)
				clock_gettime(CLOCK_MONOTONIC, &t0);
			rc = dispatch(s, body, len, &a);
			if (s->profile) {
				clock_gettime(CLOCK_MONOTONIC, &t1);
				fprintf(stderr, "lsp: message %.3f ms\n",
					(double)(t1.tv_sec - t0.tv_sec) * 1e3 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e6);
			}
			free(body);
			arena_reset(&a);
		}
	}
	arena_free(&a);
	drop_live(s);
	module_cache_enable(0);
	roots_cache_enable(0);
	diag_reset();
	arena_free(&s->cycle);
	for (int i = 0; i < s->ndocs; i++)
		free_doc(&s->docs[i]);
	for (uint32_t i = 0; i < s->npub; i++) {
		free(s->pub[i].uri);
		free(s->pub[i].json);
	}
	free(s->workspace);
	free(s->pub);
	jw_free(&s->out);
	free(s);
	return rc;
}
