/* The C boundary's glue (docs/cabi.md): [c] of gyr.toml, the link of a
 * program's C objects, and gyr size --unsafe. The types that cross are
 * the type checker's (c_repr_why, types.c), the calls ir_lower.c's, the
 * linker link.c's. */

#include "cabi.h"

#include "comptime.h"
#include "deps.h"
#include "diag.h"
#include "host.h"
#include "path.h"
#include "thumb.h"
#include "types_impl.h"

#include <stdlib.h>
#include <string.h>

/* ---- [c] of gyr.toml (docs/cabi.md §7) --------------------------------------- */

struct toml {
	uint32_t file;
	const char *s;
	uint32_t i, len;
};

static void ws(struct toml *t, int newlines)
{
	for (;;) {
		while (t->i < t->len && (t->s[t->i] == ' ' || t->s[t->i] == '\t' || t->s[t->i] == '\r' ||
					 (newlines && t->s[t->i] == '\n')))
			t->i++;
		if (t->i < t->len && t->s[t->i] == '#') {
			while (t->i < t->len && t->s[t->i] != '\n')
				t->i++;
			continue;
		}
		return;
	}
}

/* A basic string at t->i into buf: 0, or -1. */
static int str(struct toml *t, char *buf, size_t cap)
{
	size_t n = 0;
	if (t->i >= t->len || t->s[t->i] != '"')
		return -1;
	t->i++;
	while (t->i < t->len && t->s[t->i] != '"' && t->s[t->i] != '\n') {
		char c = t->s[t->i++];
		if (c == '\\' && t->i < t->len)
			c = t->s[t->i++];
		if (n + 1 < cap)
			buf[n++] = c;
		else
			return -1;
	}
	if (t->i >= t->len || t->s[t->i] != '"')
		return -1;
	t->i++;
	buf[n] = 0;
	return 0;
}

/* Past a value this reader does not take: to the end of its line, or of
 * its array when that runs over several. */
static void skip_value(struct toml *t)
{
	int depth = 0;
	while (t->i < t->len && (t->s[t->i] != '\n' || depth > 0)) {
		char c = t->s[t->i];
		if (c == '"') {
			for (t->i++; t->i < t->len && t->s[t->i] != '"' && t->s[t->i] != '\n'; t->i++)
				if (t->s[t->i] == '\\')
					t->i++;
		} else if (c == '[') {
			depth++;
		} else if (c == ']') {
			depth--;
		} else if (c == '#') {
			while (t->i < t->len && t->s[t->i] != '\n')
				t->i++;
			continue;
		}
		if (t->i < t->len)
			t->i++;
	}
}

/* ["a", "b"], over one line or several: each string to add(). 0, or -1. */
static int str_list(struct toml *t, span key, const char *name,
		    int (*add)(struct c_cfg *c, const char *v, span sp), struct c_cfg *c)
{
	if (t->i >= t->len || t->s[t->i] != '[') {
		error_at(key, "[c] %s is a list of strings, as in %s = [\"vendor/libx.a\"]", name, name);
		skip_value(t);
		return -1;
	}
	t->i++;
	for (;;) {
		ws(t, 1);
		if (t->i < t->len && t->s[t->i] == ']') {
			t->i++;
			return 0;
		}
		char v[256];
		uint32_t a = t->i;
		if (str(t, v, sizeof v) != 0) {
			error_at(key, "[c] %s is a list of strings of at most 255 bytes, as in %s = "
				 "[\"vendor/libx.a\"]", name, name);
			skip_value(t);
			return -1;
		}
		if (add(c, v, (span){t->file, a, t->i}) != 0) {
			skip_value(t);
			return -1;
		}
		ws(t, 1);
		if (t->i < t->len && t->s[t->i] == ',')
			t->i++;
	}
}

static int add_file(struct c_cfg *c, const char *v, span sp)
{
	if (c->nfiles == CFG_MAX_C_FILES) {
		error_at(sp, "[c] names more than CFG_MAX_C_FILES (%d) archives and objects",
			 CFG_MAX_C_FILES);
		return -1;
	}
	snprintf(c->files[c->nfiles].path, sizeof c->files[0].path, "%s", v);
	c->files[c->nfiles++].sp = sp;
	return 0;
}

static int add_symbols(struct c_cfg *c, const char *v, span sp)
{
	if (add_file(c, v, sp) != 0)
		return -1;
	c->files[c->nfiles - 1].symbols = 1;
	return 0;
}

static int add_ram(struct c_cfg *c, const char *v, span sp)
{
	if (c->nram == CFG_MAX_C_RAM || strlen(v) >= sizeof c->ram[0]) {
		error_at(sp, "[c] ram_sections lists at most CFG_MAX_C_RAM (%d) patterns of at most %zu "
			 "bytes", CFG_MAX_C_RAM, sizeof c->ram[0] - 1);
		return -1;
	}
	snprintf(c->ram[c->nram++], sizeof c->ram[0], "%s", v);
	return 0;
}

struct shared_ctx {
	struct c_cfg *c;
	uint8_t os_only;
	int allow_dup;
};

static int add_shared_os(struct shared_ctx *sc, const char *v, span sp)
{
	struct c_cfg *c = sc->c;
	if (!v[0]) {
		error_at(sp, "[c] shared names a library by an empty string");
		return -1;
	}
	for (uint32_t i = 0; i < c->nshared; i++)
		if (!strcmp(c->shared[i].name, v) && c->shared[i].os_only == sc->os_only) {
			if (sc->allow_dup)
				return 0;
			error_at(sp, "[c] shared names '%s' twice", v);
			return -1;
		}
	if (c->nshared == CFG_MAX_C_SHARED) {
		error_at(sp, "[c] shared names more than CFG_MAX_C_SHARED (%d) libraries", CFG_MAX_C_SHARED);
		return -1;
	}
	snprintf(c->shared[c->nshared].name, sizeof c->shared[0].name, "%s", v);
	c->shared[c->nshared].sp = sp;
	c->shared[c->nshared].os_only = sc->os_only;
	c->nshared++;
	return 0;
}

static int parse_shared_str_list(struct toml *t, span ksp, struct shared_ctx *sc)
{
	if (t->i >= t->len || t->s[t->i] != '[') {
		error_at(ksp, "[c] shared must be a list of strings");
		skip_value(t);
		return -1;
	}
	t->i++;
	int bad = 0;
	for (;;) {
		ws(t, 1);
		if (t->i >= t->len) {
			error_at(ksp, "[c] shared: expected ']'");
			return -1;
		}
		if (t->s[t->i] == ']') {
			t->i++;
			return bad ? -1 : 0;
		}
		uint32_t a = t->i;
		char v[256];
		if (str(t, v, sizeof v) != 0) {
			error_at(ksp, "[c] shared: expected a string");
			skip_value(t);
			return -1;
		}
		span sp = {t->file, a, t->i};
		if (add_shared_os(sc, v, sp) != 0)
			bad = 1;
		ws(t, 1);
		if (t->i < t->len && t->s[t->i] == ',') {
			t->i++;
			continue;
		}
		if (t->i < t->len && t->s[t->i] == ']') {
			t->i++;
			return bad ? -1 : 0;
		}
		error_at(ksp, "[c] shared: expected ',' or ']'");
		return -1;
	}
}

/* Parses [c] / [c.linux] / [c.macos] / [c.ios] / [c.android] / [c.windows] section header.
 * Returns 1 if matching, with *os_only set (0 for [c], 1+HOST_OS_* for OS-specific). */
int cabi_section(const char *s, uint32_t n, uint8_t *os_only)
{
	while (n && (*s == ' ' || *s == '\t')) {
		s++;
		n--;
	}
	while (n && (s[n - 1] == ' ' || s[n - 1] == '\t'))
		n--;
	if (n == 1 && s[0] == 'c') {
		*os_only = 0;
		return 1;
	}
	if (n == 7 && !memcmp(s, "c.linux", 7)) {
		*os_only = (uint8_t)(HOST_OS_LINUX + 1);
		return 1;
	}
	if (n == 7 && !memcmp(s, "c.macos", 7)) {
		*os_only = (uint8_t)(HOST_OS_MACOS + 1);
		return 1;
	}
	if (n == 9 && !memcmp(s, "c.android", 9)) {
		*os_only = (uint8_t)(HOST_OS_ANDROID + 1);
		return 1;
	}
	if (n == 5 && !memcmp(s, "c.ios", 5)) {
		*os_only = (uint8_t)(HOST_OS_IOS + 1);
		return 1;
	}
	if (n == 9 && !memcmp(s, "c.windows", 9)) {
		*os_only = (uint8_t)(HOST_OS_WINDOWS + 1);
		return 1;
	}
	return 0;
}

/* Reads [c] / [c.<os>] shared entries from a dependency package's gyr.toml. */
int cabi_dep_shared(struct c_cfg *c, const char *dir)
{
	char path[4200];
	snprintf(path, sizeof path, "%s/gyr.toml", dir);
	int file = diag_load_file(path);
	if (file < 0)
		return 0;
	const struct source_file *f = diag_file((uint32_t)file);
	struct toml t = {(uint32_t)file, f->text, 0, f->len};
	int bad = 0, in_c = 0;
	uint8_t os_only = 0;
	while (t.i < t.len) {
		ws(&t, 1);
		if (t.i >= t.len)
			break;
		if (t.s[t.i] == '[') {
			uint32_t s = ++t.i;
			while (t.i < t.len && t.s[t.i] != ']' && t.s[t.i] != '\n')
				t.i++;
			in_c = cabi_section(t.s + s, t.i - s, &os_only);
			skip_value(&t);
			continue;
		}
		uint32_t ka = t.i;
		while (t.i < t.len && (t.s[t.i] == '_' || t.s[t.i] == '-' || (t.s[t.i] >= 'a' && t.s[t.i] <= 'z') ||
				       (t.s[t.i] >= 'A' && t.s[t.i] <= 'Z') || (t.s[t.i] >= '0' && t.s[t.i] <= '9')))
			t.i++;
		uint32_t kb = t.i;
		char key[32];
		snprintf(key, sizeof key, "%.*s", (int)(kb - ka), t.s + ka);
		ws(&t, 0);
		if (!in_c || t.i >= t.len || t.s[t.i] != '=' || strcmp(key, "shared")) {
			skip_value(&t);
			continue;
		}
		t.i++;
		ws(&t, 0);
		span ksp = {t.file, ka, kb};
		struct shared_ctx sc = {c, os_only, 1};
		bad |= parse_shared_str_list(&t, ksp, &sc) != 0;
	}
	return bad ? -1 : 0;
}

/* Native inputs are selected before host_check loads the manifest.
 * Use the same section number as cabi_section, or zero off mobile. */
uint8_t cabi_mobile_os(const struct program *p)
{
	if (p->family && !strcmp(p->family, "android"))
		return HOST_OS_ANDROID + 1;
	if (p->family && !strcmp(p->family, "ios"))
		return HOST_OS_IOS + 1;
	return 0;
}

int cabi_config(struct program *p)
{
	struct c_cfg *c = arena_alloc(&p->a, sizeof *c);
	p->c = c;
	if (!p->toml)
		return 0;
	uint8_t mobile_os = cabi_mobile_os(p);
	char path[4200];
	snprintf(path, sizeof path, "%sgyr.toml", p->proj ? p->proj : "");
	int file = diag_load_file(path);
	if (file < 0)
		return -1;
	const struct source_file *f = diag_file((uint32_t)file);
	struct toml t = {(uint32_t)file, f->text, 0, f->len};
	int bad = 0, in_c = 0;
	uint8_t os_only = 0;
	while (t.i < t.len) {
		ws(&t, 1);
		if (t.i >= t.len)
			break;
		if (t.s[t.i] == '[') {
			uint32_t s = ++t.i;
			while (t.i < t.len && t.s[t.i] != ']' && t.s[t.i] != '\n')
				t.i++;
			in_c = cabi_section(t.s + s, t.i - s, &os_only);
			skip_value(&t);
			continue;
		}
		uint32_t ka = t.i;
		while (t.i < t.len && (t.s[t.i] == '_' || t.s[t.i] == '-' || (t.s[t.i] >= 'a' && t.s[t.i] <= 'z') ||
				       (t.s[t.i] >= 'A' && t.s[t.i] <= 'Z') || (t.s[t.i] >= '0' && t.s[t.i] <= '9')))
			t.i++;
		uint32_t kb = t.i;
		char key[32];
		snprintf(key, sizeof key, "%.*s", (int)(kb - ka), t.s + ka);
		ws(&t, 0);
		if (!in_c || t.i >= t.len || t.s[t.i] != '=') {
			skip_value(&t);
			continue;
		}
		t.i++;
		ws(&t, 0);
		span ksp = {t.file, ka, kb};
		if ((!os_only || os_only == mobile_os) && (!strcmp(key, "archives") || !strcmp(key, "objects"))) {
			bad |= str_list(&t, ksp, key, add_file, c) != 0;
		} else if (!os_only && !strcmp(key, "symbols")) {
			bad |= str_list(&t, ksp, key, add_symbols, c) != 0;
		} else if (!os_only && !strcmp(key, "ram_sections")) {
			bad |= str_list(&t, ksp, key, add_ram, c) != 0;
		} else if (!strcmp(key, "shared")) {   /* docs/host.md §19.1 */
			struct shared_ctx sc = {c, os_only, 0};
			bad |= parse_shared_str_list(&t, ksp, &sc) != 0;
		} else if (!os_only && (!strcmp(key, "stack_bound") || !strcmp(key, "blob_heap"))) {
			int heap = key[0] == 'b';
			char v[64];
			uint64_t n = 0;
			int ok;
			if (t.i < t.len && t.s[t.i] == '"') {
				ok = str(&t, v, sizeof v) == 0 && ct_parse_size(v, &n) == 0;
			} else {
				uint32_t a = t.i;
				while (t.i < t.len && t.s[t.i] >= '0' && t.s[t.i] <= '9' && n < (1u << 31))
					n = n * 10 + (uint64_t)(t.s[t.i++] - '0');
				ok = t.i > a;
			}
			if (!ok || n == 0 || n > (1u << 30)) {
				if (heap)
					error_at(ksp, "[c] blob_heap is the heap the C objects allocate from, in "
						 "bytes or as a size: blob_heap = \"48 KB\"");
				else
					error_at(ksp, "[c] stack_bound is the stack a C call may use, in bytes or "
						 "as a size: stack_bound = \"2 KB\"");
				bad = 1;
			} else if (heap) {
				c->blob_heap = (uint32_t)n;
			} else {
				c->stack_bound = (uint32_t)n;
			}
			skip_value(&t);
		} else {
			skip_value(&t);   /* headers, blobs, …: other commands' */
		}
	}
	for (int k = 0; p->deps && k < p->deps->n; k++)
		if (p->deps->d[k].dir && p->deps->d[k].dir[0])
			bad |= cabi_dep_shared(c, p->deps->d[k].dir) != 0;
	return bad ? -1 : 0;
}

void cabi_path(const struct program *p, uint32_t k, char *buf, size_t cap)
{
	const char *f = p->c->files[k].path;
	snprintf(buf, cap, "%s%s", path_is_abs(f) ? "" : p->proj ? p->proj : "", f);
}

uint32_t cabi_stack_bound(const struct program *p, const struct ir_func *f)
{
	if (f && f->c_stack)
		return f->c_stack;
	if (p->c && p->c->stack_bound)
		return p->c->stack_bound;
	return p->manifest ? CABI_STACK_PART : CABI_STACK_HOST;
}

/* ---- the link (docs/link.md §7) ------------------------------------------------ */

int cabi_uses_c(const struct ir_program *ir)
{
	if (ir->p->c && (ir->p->c->nfiles || ir->p->c->blob_heap))
		return 1;
	for (uint32_t i = 0; i < ir->nfuncs; i++)
		if (ir->funcs[i]->flags & IRF_EXTERN)
			return 1;
	return 0;
}

/* Every #[c_callback] fn and every exported one (docs/export.md §1) of
 * the program, to f. */
static void each_callback(const struct program *p, void (*f)(void *ctx, struct node *fn), void *ctx)
{
	for (uint32_t i = 0; i < p->nmods; i++)
		for (uint32_t fi = 0; fi < p->mods[i]->nfiles; fi++) {
			struct node *root = p->mods[i]->files[fi].root;
			for (uint32_t k = 0; root && k < root->n; k++)
				if (root->list[k]->kind == N_FN && root->list[k]->decl &&
				    (fn_is_c_callback(root->list[k]) || fn_is_c_export(root->list[k])))
					f(ctx, root->list[k]);
		}
}

struct provide {
	struct link *L;
	struct node *seen[256];
	uint32_t n;
	int errors;
};

static void provide(void *ctx, struct node *fn)
{
	struct provide *P = ctx;
	for (uint32_t i = 0; i < P->n; i++)
		if (P->seen[i]->name == fn->name) {
			if (fn_is_c_export(fn) || fn_is_c_export(P->seen[i]))
				return;   /* cabi_names has said so (docs/export.md §1) */
			error_at(fn->nsp, "two #[c_callback] functions are named '%s': C sees one symbol of "
				 "that name", fn->name);
			note_at(P->seen[i]->nsp, "the other is here");
			P->errors++;
			return;
		}
	if (P->n == sizeof P->seen / sizeof P->seen[0]) {
		if (!P->errors++)
			error_at(fn->nsp, "more than %zu #[c_callback] functions",
				 sizeof P->seen / sizeof P->seen[0]);
		return;
	}
	P->seen[P->n++] = fn;
	link_provide(P->L, fn->name);
}

struct link *cabi_link(const struct ir_program *ir, arena *a, int isa, int sub, int *failed)
{
	const struct program *p = ir->p;
	*failed = 0;
	if (!cabi_uses_c(ir))
		return NULL;
	int before = diag_error_count();
	struct link *L = link_new(a, isa, sub);
	for (uint32_t k = 0; p->c && k < p->c->nram; k++)
		link_ram_sections(L, p->c->ram[k]);
	for (uint32_t k = 0; p->c && k < p->c->nfiles; k++) {
		char path[4400];
		cabi_path(p, k, path, sizeof path);
		if (p->c->files[k].symbols)
			link_add_symbols(L, path);
		else
			link_add_file(L, path);
	}
	if (p->c && p->c->blob_heap)
		link_heap(L, p->c->blob_heap);
	struct provide *P = arena_alloc(a, sizeof *P);
	P->L = L;
	each_callback(p, provide, P);
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		const struct ir_func *f = ir->funcs[i];
		if (!(f->flags & IRF_EXTERN) || !f->decl)
			continue;
		uint32_t line, col;
		diag_line_col(f->sp.file, f->sp.start, &line, &col);
		const char *file = diag_file(f->sp.file)->name;
		size_t n = strlen(file) + 64;
		char *who = arena_alloc(a, n);
		snprintf(who, n, "the Gyr program (%s:%u)", file, line);
		link_want(L, f->decl->name, who);
	}
	if (diag_error_count() != before || link_resolve(L) != 0) {
		*failed = 1;
		return NULL;
	}
	return L;
}

struct wanted {
	const struct ir_program *ir;
	const struct link *L;
	struct decl **out;
	uint32_t n, max;
};

static void wanted(void *ctx, struct node *fn)
{
	struct wanted *W = ctx;
	if (!link_referenced(W->L, fn->name))
		return;
	for (uint32_t i = 0; i < W->ir->nentries; i++)
		if (W->ir->entries[i]->decl == fn->decl)
			return;
	if (W->n < W->max)
		W->out[W->n++] = fn->decl;
}

uint32_t cabi_wanted_callbacks(const struct ir_program *ir, const struct link *L,
			       struct decl **out, uint32_t max)
{
	struct wanted W = {ir, L, out, 0, max};
	each_callback(ir->p, wanted, &W);
	return W.n;
}

/* ---- the names C sees (docs/export.md §1) -------------------------------------- */

static int c_keyword(const char *s)
{
	static const char *const kw[] = {
		"auto", "bool", "break", "case", "char", "const", "continue", "default", "do",
		"double", "else", "enum", "extern", "false", "float", "for", "goto", "if", "inline",
		"int", "long", "register", "restrict", "return", "short", "signed", "sizeof",
		"static", "struct", "switch", "true", "typedef", "union", "unsigned", "void",
		"volatile", "while", "_Alignas", "_Alignof", "_Atomic", "_Bool", "_Complex",
		"_Generic", "_Imaginary", "_Noreturn", "_Static_assert", "_Thread_local",
	};
	for (size_t i = 0; i < sizeof kw / sizeof *kw; i++)
		if (!strcmp(s, kw[i]))
			return 1;
	return 0;
}

int cabi_c_keyword(const char *s)
{
	return c_keyword(s);
}

struct cname {
	struct node *n;
	uint8_t kind;    /* 0 export, 1 callback, 2 extern declaration */
};

int cabi_names(struct program *p)
{
	int errors = 0;
	arena a = {0};
	uint32_t cap = 256, n = 0;
	struct cname *v = arena_alloc(&a, cap * sizeof *v);
	for (uint32_t i = 0; i < p->nmods; i++)
		for (uint32_t fi = 0; fi < p->mods[i]->nfiles; fi++) {
			struct node *root = p->mods[i]->files[fi].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				struct node *x = root->list[k];
				if (x->kind != N_FN || !x->name)
					continue;
				int kind = fn_is_c_export(x) ? 0 : fn_is_c_callback(x) ? 1
					: (x->flags & NF_EXTERN) && !x->c ? 2 : -1;
				if (kind < 0)
					continue;
				if (n == cap) {
					struct cname *w = arena_alloc(&a, 2 * cap * sizeof *w);
					memcpy(w, v, n * sizeof *v);
					v = w;
					cap *= 2;
				}
				v[n++] = (struct cname){x, (uint8_t)kind};
			}
		}
	uint32_t nexp = 0;
	for (uint32_t i = 0; i < n; i++) {
		struct node *x = v[i].n;
		if (v[i].kind != 0)
			continue;
		if (++nexp == EXPORT_MAX + 1) {
			error_at(x->nsp, "more than EXPORT_MAX = %d exported functions", EXPORT_MAX);
			errors++;
		}
		if (host_is_mobile(p->host_mf) && !p->lib && !strcmp(x->name, "gyr_frame") &&
		    symtab_get(&p->mods[0]->items, intern_cstr(&p->names, "main"))) {
			error_at(x->nsp, "choose one entry point: async fn main() or pub extern \"C\" fn gyr_frame()");
			errors++;
		} else if (!strcmp(x->name, "gyr_trap")) {
			error_at(x->nsp, "the name gyr_trap is the library's trap hook (docs/toolchain.md)");
			errors++;
		} else if (c_keyword(x->name)) {
			error_at(x->nsp, "'%s' is a C keyword: the header could not declare it", x->name);
			errors++;
		}
		for (uint32_t j = 0; j < n; j++) {
			struct node *y = v[j].n;
			if (j == i || strcmp(y->name, x->name) || (v[j].kind == 0 && j < i))
				continue;   /* two exports: once, at the first */
			char at[300];
			uint32_t line, col;
			diag_line_col(y->nsp.file, y->nsp.start, &line, &col);
			snprintf(at, sizeof at, "%s:%u", diag_file(y->nsp.file)->name, line);
			if (v[j].kind == 0)
				error_at(x->nsp, "two exported functions are named '%s': C sees one symbol of "
					 "that name", x->name);
			else
				error_at(x->nsp, "'%s' is exported here and %s at %s: C sees one symbol of that "
					 "name", x->name, v[j].kind == 1 ? "is a #[c_callback] fn"
					 : "declared extern \"C\"", at);
			if (v[j].kind == 0)
				note_at(y->nsp, "the other is here");
			errors++;
		}
	}
	arena_free(&a);
	return errors;
}

/* ---- gyr size --unsafe (docs/cabi.md §8) --------------------------------------- */

static void where(span sp, char *buf, size_t n)
{
	uint32_t line, col;
	diag_line_col(sp.file, sp.start, &line, &col);
	snprintf(buf, n, "%s:%u", diag_file(sp.file)->name, line);
}

static int is_extern_decl(const struct decl *d)
{
	return d && d->kind == DK_FN && d->node && d->node->kind == N_FN &&
	       (d->node->flags & NF_EXTERN) && !d->node->c;
}

static const struct decl *real_decl(const struct decl *d)
{
	while (d && d->kind == DK_IMPORT && d->target)
		d = d->target;
	return d;
}

/* The extern function a call node calls, or NULL. */
static const struct decl *extern_callee(const struct node *x)
{
	if (x->kind != N_CALL || !x->a || (x->a->kind != N_IDENT && x->a->kind != N_MEMBER))
		return NULL;
	const struct decl *d = real_decl(x->a->decl);
	return is_extern_decl(d) ? d : NULL;
}

/* An address: what C sees as a pointer. */
static int is_address(const struct type *t)
{
	if (!t)
		return 0;
	if (t->kind == TY_OPTION)
		t = t->a;
	return t->kind == TY_PTR || t->kind == TY_REF;
}

struct uwalk {
	FILE *out;
	const struct decl *count;       /* pass 1: calls of this function */
	uint32_t calls;
	const struct node *cb;          /* pass 2: sites that pass this callback */
	int crossings;                  /* pass 3: print each pointer that crosses */
	uint32_t ncross;
};

static void walk(struct uwalk *w, const struct node *x, int depth)
{
	if (!x || depth > 512)
		return;
	const struct decl *d = extern_callee(x);
	if (d) {
		char at[300];
		where(x->sp, at, sizeof at);
		if (d == w->count)
			w->calls++;
		const struct type *ft = d->ty;
		for (uint32_t i = 0; i < x->n; i++) {
			const struct node *a = x->list[i]->kind == N_NAMED_ARG ? x->list[i]->a : x->list[i];
			/* positional arguments: parameter i (a named one is found by name) */
			uint32_t pi = i;
			if (x->list[i]->kind == N_NAMED_ARG)
				for (uint32_t j = 0; j < d->node->n; j++)
					if (d->node->list[j]->name == x->list[i]->name)
						pi = j;
			const struct type *pt = ft && ft->kind == TY_FN && pi < ft->n ? ft->list[pi] : NULL;
			const char *pn = pi < d->node->n ? d->node->list[pi]->name : "?";
			if (w->cb && pt && pt->kind == TY_FN && a && (a->kind == N_IDENT || a->kind == N_MEMBER) &&
			    real_decl(a->decl) == w->cb->decl)
				fprintf(w->out, "    passed to %s at %s\n", d->name, at);
			if (w->crossings && is_address(pt)) {
				fprintf(w->out, "  %s  %s into %s (%s)\n", at, tys(pt), d->name, pn);
				w->ncross++;
			}
		}
		if (w->crossings && ft && ft->kind == TY_FN && is_address(ft->a)) {
			fprintf(w->out, "  %s  %s out of %s\n", at, tys(ft->a), d->name);
			w->ncross++;
		}
	}
	const struct node *k[4] = {x->a, x->b, x->c, x->d};
	for (int i = 0; i < 4; i++)
		walk(w, k[i], depth + 1);
	for (uint32_t i = 0; i < x->n; i++)
		walk(w, x->list[i], depth + 1);
}

/* Every function body of the program, to walk(). */
static void walk_program(const struct program *p, struct uwalk *w)
{
	for (uint32_t i = 0; i < p->nmods; i++)
		for (uint32_t fi = 0; fi < p->mods[i]->nfiles; fi++) {
			const struct node *root = p->mods[i]->files[fi].root;
			for (uint32_t k = 0; root && k < root->n; k++)
				if (root->list[k]->kind == N_FN && root->list[k]->c)
					walk(w, root->list[k]->c, 0);
		}
}

static const struct ir_func *ir_of(const struct ir_program *ir, const struct decl *d)
{
	for (uint32_t i = 0; ir && i < ir->nfuncs; i++)
		if (ir->funcs[i]->decl == d)
			return ir->funcs[i];
	return NULL;
}

static void print_extern_fn(const struct program *p, const struct ir_program *ir, const struct node *fn,
			    FILE *out)
{
	struct uwalk w = {.out = out, .count = fn->decl};
	walk_program(p, &w);
	const struct ir_func *f = ir_of(ir, fn->decl);
	const struct type *ft = fn->decl ? fn->decl->ty : NULL;
	/* a function that is not in the image has its bound all the same */
	struct ir_func decl_only = {0};
	uint64_t n;
	for (uint32_t i = 0; fn->attrs && i < fn->attrs->n; i++)
		if (fn->attrs->list[i]->op == ATTR_STACK_BOUND + 1 && fn->attrs->list[i]->n == 1 &&
		    int_literal(fn->attrs->list[i]->list[0], &n) == 0)
			decl_only.c_stack = (uint32_t)n;
	fprintf(out, "    %s: %s, %u call%s%s, stack bound %u bytes\n", fn->name, ft ? tys(ft) : "?", w.calls,
		w.calls == 1 ? "" : "s", f ? "" : w.calls ? ", none kept" : "",
		cabi_stack_bound(p, f ? f : &decl_only));
}

struct cbprint {
	const struct program *p;
	const struct ir_program *ir;
	const struct link *L;
	FILE *out;
	uint32_t n;
};

static void print_callback(void *ctx, struct node *fn)
{
	struct cbprint *C = ctx;
	char at[300];
	where(fn->nsp, at, sizeof at);
	const struct ir_func *f = ir_of(C->ir, fn->decl);
	fprintf(C->out, "  %s  %s: %s%s\n", at, fn->name, fn->decl->ty ? tys(fn->decl->ty) : "?",
		f ? "" : " (not in the image: C is never given it)");
	struct uwalk w = {.out = C->out, .cb = fn};
	walk_program(C->p, &w);
	const char *who[LINK_MAX_WANTERS];
	uint32_t nw = C->L ? link_wanters(C->L, fn->name, who, LINK_MAX_WANTERS) : 0;
	for (uint32_t i = 0; i < nw && i < LINK_MAX_WANTERS; i++)
		fprintf(C->out, "    called by name from %s\n", who[i]);
	if (nw > LINK_MAX_WANTERS)
		fprintf(C->out, "    and from %u more objects\n", nw - LINK_MAX_WANTERS);
	C->n++;
}

static void count_callback(void *ctx, struct node *fn)
{
	(void)fn;
	++*(uint32_t *)ctx;
}

/* The [c] blob_heap's line (docs/link.md §12). */
static void print_heap(const struct link *L, FILE *out)
{
	uint32_t addr = 0, n = L ? link_heap_size(L, &addr) : 0;
	if (n)
		fprintf(out, "blob heap ([c] blob_heap): %u bytes of bss at 0x%08x, for the C objects alone\n", n,
			addr);
}

void cabi_print_size(const struct link *L, FILE *out)
{
	uint32_t n = L ? link_nobjects(L) : 0;
	if (!n) {
		print_heap(L, out);
		return;
	}
	uint32_t tot[LINK__NREGIONS] = {0};
	for (uint32_t i = 0; i < n; i++) {
		struct link_object_info o;
		link_object_info(L, i, &o);
		for (int r = 0; r < LINK__NREGIONS; r++)
			tot[r] += o.size[r];
	}
	fprintf(out, "linked C objects: %u, %u bytes of flash, %u of data, %u of bss\n", n, tot[LINK_FLASH],
		tot[LINK_DATA], tot[LINK_BSS]);
	for (uint32_t i = 0; i < n; i++) {
		struct link_object_info o;
		link_object_info(L, i, &o);
		fprintf(out, "  %-32s %6u flash %6u data %6u bss\n", o.name, o.size[LINK_FLASH],
			o.size[LINK_DATA], o.size[LINK_BSS]);
	}
	print_heap(L, out);
}

/* A module that binds the C objects (docs/link.md §8.1): one other than
 * the program's own that declares an extern "C" function (a generated
 * c.NAME module does) or a #[c_callback]. */
static int binds_c(const struct module *m)
{
	if (!m->dir && !strcmp(m->name, "main"))
		return 0;
	for (uint32_t fi = 0; fi < m->nfiles; fi++) {
		const struct node *root = m->files[fi].root;
		for (uint32_t k = 0; root && k < root->n; k++) {
			const struct node *x = root->list[k];
			if (x->kind == N_EXTERN || (x->kind == N_FN && (is_extern_decl(x->decl) || fn_is_c_callback(x))))
				return 1;
		}
	}
	return 0;
}

/* m is below b: its directory inside b's. */
static int below(const struct module *m, const struct module *b)
{
	size_t n = b->dir ? strlen(b->dir) : 0;
	return n && m->dir && !strncmp(m->dir, b->dir, n) && m->dir[n] == '/';
}

void cabi_print_gyr(const struct program *p, const struct link *L, const struct thumb_image *img,
		     uint32_t flash, FILE *out, FILE *log)
{
	uint32_t n = L ? link_nobjects(L) : 0;
	if (!n || !img)
		return;
	uint32_t c = 0;
	for (uint32_t i = 0; i < n; i++) {
		struct link_object_info o;
		link_object_info(L, i, &o);
		c += o.size[LINK_FLASH] + o.size[LINK_DATA];   /* .data's initial values are in flash */
	}
	uint32_t nf = 0;
	for (uint32_t i = 0; i < p->nmods; i++)
		for (uint32_t fi = 0; fi < p->mods[i]->nfiles; fi++)
			if (p->mods[i]->files[fi].root && p->mods[i]->files[fi].root->sp.file + 1 > nf)
				nf = p->mods[i]->files[fi].root->sp.file + 1;
	arena a = {0};
	const struct thumb_file_size *sizes = thumb_file_sizes(img, &a, nf);
	uint32_t gyr = flash > c ? flash - c : 0, b = 0, attributed = 0;
	char names[512];
	size_t len = 0;
	int more = 0;
	names[0] = 0;
	for (uint32_t i = 0; i < p->nmods; i++) {
		const struct module *m = p->mods[i];
		int top = binds_c(m), in = top;
		for (uint32_t j = 0; !in && j < p->nmods; j++)
			in = j != i && binds_c(p->mods[j]) && below(m, p->mods[j]);
		uint32_t code = 0, data = 0;
		for (uint32_t fi = 0; fi < m->nfiles; fi++)
			if (m->files[fi].root) {
				uint32_t file = m->files[fi].root->sp.file;
				const struct thumb_file_size *s = &sizes[file];
				code += s->code;
				data += s->flash;
				if (log && m->nfiles > 1 && (s->code || s->flash))
					fprintf(log, "  source: %s %u bytes\n", diag_file(file)->name, s->code + s->flash);
			}
		attributed += code + data;
		if (log && (code || data))
			fprintf(log, "module: %s %u bytes (%u code, %u flash constants)%s\n",
				m->name, code + data, code, data, in ? " [binding]" : "");
		if (!in)
			continue;
		b += code + data;
		if (!top) {
			more = 1;
		} else if (len + strlen(m->name) + 3 < sizeof names) {
			len += (size_t)snprintf(names + len, sizeof names - len, "%s%s", len ? ", " : "", m->name);
		} else if (len + 6 < sizeof names && !strstr(names, ", ...")) {
			len += (size_t)snprintf(names + len, sizeof names - len, ", ...");
		}
	}
	if (log && gyr > attributed)
		fprintf(log, "module: <other> %u bytes (runtime, initial data, padding and unmapped code)\n",
			gyr - attributed);
	arena_free(&a);
	fprintf(out, "gyr code %u bytes of flash beside the C objects' %u: %u of the program, %u of the "
		"modules that bind them", gyr, c, gyr > b ? gyr - b : 0, b);
	if (len)
		fprintf(out, " (%s%s)", names, more ? ", and the modules below them" : "");
	fprintf(out, "\n");
}

void cabi_print_unsafe(const struct program *p, const struct ir_program *ir, const struct link *L,
		       FILE *out)
{
	/* 1. extern blocks and functions, in the order of the source */
	uint32_t nblocks = 0, nfns = 0;
	for (uint32_t i = 0; i < p->nmods; i++)
		for (uint32_t fi = 0; fi < p->mods[i]->nfiles; fi++) {
			const struct node *root = p->mods[i]->files[fi].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				const struct node *x = root->list[k];
				nblocks += x->kind == N_EXTERN ||
					   (x->kind == N_FN && is_extern_decl(x->decl) && x->op != TOK_KW_EXTERN);
				nfns += x->kind == N_FN && is_extern_decl(x->decl);
			}
		}
	fprintf(out, "extern \"C\": %u declaration%s, %u function%s\n", nblocks, nblocks == 1 ? "" : "s", nfns,
		nfns == 1 ? "" : "s");
	for (uint32_t i = 0; i < p->nmods; i++)
		for (uint32_t fi = 0; fi < p->mods[i]->nfiles; fi++) {
			const struct node *root = p->mods[i]->files[fi].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				const struct node *x = root->list[k];
				char at[300];
				if (x->kind == N_EXTERN) {
					where(x->sp, at, sizeof at);
					fprintf(out, "  %s  extern \"C\" { %u function%s }\n", at, x->n,
						x->n == 1 ? "" : "s");
				} else if (x->kind == N_FN && is_extern_decl(x->decl)) {
					if (x->op != TOK_KW_EXTERN) {
						where(x->sp, at, sizeof at);
						fprintf(out, "  %s  extern \"C\" fn\n", at);
					}
					print_extern_fn(p, ir, x, out);
				}
			}
		}
	/* 2. callbacks */
	uint32_t ncb = 0;
	each_callback(p, count_callback, &ncb);
	fprintf(out, "callbacks: %u\n", ncb);
	struct cbprint C = {p, ir, L, out, 0};
	each_callback(p, print_callback, &C);
	/* 3. pointers that cross */
	fprintf(out, "pointers that cross:\n");
	struct uwalk w = {.out = out, .crossings = 1};
	walk_program(p, &w);
	for (uint32_t i = 0; i < p->nmods; i++)
		for (uint32_t fi = 0; fi < p->mods[i]->nfiles; fi++) {
			const struct node *root = p->mods[i]->files[fi].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				const struct node *x = root->list[k];
				const struct type *ft = x->decl ? x->decl->ty : NULL;
				if (x->kind != N_FN || !x->decl || !fn_is_c_callback(x) || !ft || ft->kind != TY_FN)
					continue;
				for (uint32_t j = 0; j < ft->n && j < x->n; j++)
					if (is_address(ft->list[j])) {
						char at[300];
						where(x->list[j]->sp, at, sizeof at);
						fprintf(out, "  %s  %s from C into the callback %s (%s)\n", at,
							tys(ft->list[j]), x->name, x->list[j]->name);
						w.ncross++;
					}
				if (is_address(ft->a)) {
					char at[300];
					where(x->nsp, at, sizeof at);
					fprintf(out, "  %s  %s to C out of the callback %s\n", at, tys(ft->a), x->name);
					w.ncross++;
				}
			}
		}
	fprintf(out, "  %u in all\n", w.ncross);
	/* 4. indirect calls in Gyr code: #[dispatch] functions (docs/simd.md §8),
	 * listed when there are any */
	uint32_t nind = 0;
	for (uint32_t i = 0; ir && i < ir->nfuncs; i++)
		for (uint32_t b = 0; b < ir->funcs[i]->nblocks; b++)
			for (uint32_t k = 0; k < ir->funcs[i]->blocks[b].n; k++) {
				const struct ir_insn *in = &ir->funcs[i]->blocks[b].ins[k];
				nind += in->op == IR_INTRINSIC && in->aux == IRI_CALL_PTR;
			}
	if (nind) {
		fprintf(out, "indirect calls: %u\n", nind);
		for (uint32_t i = 0; i < ir->nfuncs; i++) {
			const struct ir_func *f = ir->funcs[i];
			for (uint32_t b = 0; b < f->nblocks; b++)
				for (uint32_t k = 0; k < f->blocks[b].n; k++) {
					const struct ir_insn *in = &f->blocks[b].ins[k];
					if (in->op != IR_INTRINSIC || in->aux != IRI_CALL_PTR || !in->callee)
						continue;
					char at[300];
					where(in->sp, at, sizeof at);
					fprintf(out, "  %s  in %s: #[dispatch] %s, one of", at, f->name,
						in->callee->decl ? in->callee->decl->name : "?");
					for (uint32_t j = 0; j < ir->nfuncs; j++)
						if ((ir->funcs[j]->flags & IRF_DISPATCH) &&
						    ir->funcs[j]->decl == in->callee->decl)
							fprintf(out, " %s", ir->funcs[j]->name);
					fprintf(out, "\n");
				}
		}
	}
	/* 5. what was linked */
	if (L && link_nobjects(L)) {
		cabi_print_size(L, out);
	} else {
		fprintf(out, "linked C objects: 0\n");
		print_heap(L, out);
	}
}
