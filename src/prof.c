/* gyr prof's attribution (Phase 4, task 84; docs/prof.md §4, §6): the
 * profiling image's sample lines read, each sample's places mapped to
 * source functions through the image's line table and the program's
 * syntax trees, to a task through main's task pointer, to a thread by its
 * id, and the table or the folded stacks printed. Everything lives in one
 * arena, freed when the report is printed. */

#include "prof.h"
#include "a64.h"
#include "arena.h"
#include "ast.h"
#include "diag.h"
#include "host.h"
#include "ir.h"
#include "lex.h"
#include "resolve.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#define PLACES_MAX (2u + PROF_DEPTH)

struct prec {
	uint64_t tid, task, pc, lr;
	uint64_t f[PROF_DEPTH];
	uint8_t tag, nf;
};

/* A function of the program's text: its file and its first and last
 * positions (line << 20 | column). */
struct srcfn {
	uint32_t file;
	uint64_t from, to;
	const char *name;
};

/* A count by name: the rows of a section, and what they are made of. */
struct centry {
	const char *key;
	uint64_t n;
	uint32_t order;
};

struct cmap {
	struct centry *e;
	uint32_t cap, n;
};

struct prof {
	arena a;
	const struct program *p;
	const struct ir_program *ir;
	const struct a64_image *img;
	int x86, linux_;
	/* the run's lines */
	int begun, ended;
	uint64_t source, event, hz, text, mainid, ds, records, lost, cpu_us;
	struct prec *r;
	uint32_t nr, capr;
	/* the image's tables, sorted by address */
	const struct host_func_rec **funcs;
	uint32_t nfuncs;
	const struct host_line_rec **lines;
	uint32_t nlines;
	int32_t *line_fn;    /* memo: line record -> srcfn, -1 none, -2 not looked up */
	struct srcfn *fns;
	uint32_t nfns, capfns;
	uint64_t slide;
	/* the sections */
	struct cmap self, self_line, total, lines_m, tasks, task_of, inst_tag, threads, flame;
	uint32_t nthreads_seen;
	uint64_t other_tid[PROF_THREADS_MAX];
	uint32_t nother;
};

static uint32_t hash_str(const char *s)
{
	uint32_t h = 2166136261u;
	for (; *s; s++)
		h = (h ^ (uint8_t)*s) * 16777619u;
	return h;
}

/* The entry of key, made with count 0 when it is new. */
static struct centry *cmap_get(struct prof *P, struct cmap *m, const char *key)
{
	if (2 * (m->n + 1) > m->cap) {
		uint32_t nc = m->cap ? m->cap * 2 : 64;
		struct centry *ne = arena_alloc(&P->a, nc * sizeof *ne);
		for (uint32_t i = 0; i < m->cap; i++) {
			if (!m->e[i].key)
				continue;
			uint32_t h = hash_str(m->e[i].key) & (nc - 1);
			while (ne[h].key)
				h = (h + 1) & (nc - 1);
			ne[h] = m->e[i];
		}
		m->e = ne;
		m->cap = nc;
	}
	uint32_t h = hash_str(key) & (m->cap - 1);
	while (m->e[h].key) {
		if (!strcmp(m->e[h].key, key))
			return &m->e[h];
		h = (h + 1) & (m->cap - 1);
	}
	m->e[h].key = arena_strndup(&P->a, key, strlen(key));
	m->e[h].order = m->n++;
	return &m->e[h];
}

static void cmap_add(struct prof *P, struct cmap *m, const char *key, uint64_t n)
{
	cmap_get(P, m, key)->n += n;
}

static int by_count(const void *a, const void *b)
{
	const struct centry *x = *(const struct centry *const *)a, *y = *(const struct centry *const *)b;
	if (x->n != y->n)
		return x->n > y->n ? -1 : 1;
	return strcmp(x->key, y->key);
}

static int by_key(const void *a, const void *b)
{
	const struct centry *x = *(const struct centry *const *)a, *y = *(const struct centry *const *)b;
	return strcmp(x->key, y->key);
}

/* The entries of m, sorted by cmp, into an arena array. */
static struct centry **cmap_sorted(struct prof *P, const struct cmap *m,
				   int (*cmp)(const void *, const void *))
{
	struct centry **v = arena_alloc(&P->a, (m->n + 1) * sizeof *v);
	uint32_t k = 0;
	for (uint32_t i = 0; i < m->cap; i++)
		if (m->e[i].key)
			v[k++] = &m->e[i];
	if (k)
		qsort(v, k, sizeof *v, cmp);
	return v;
}

/* ---- the program's functions ---------------------------------------------- */

static uint64_t pos_of(uint32_t file, uint32_t off)
{
	uint32_t l, c;
	diag_line_col(file, off, &l, &c);
	return (uint64_t)l << 20 | (c & 0xFFFFFu);
}

static void add_fn(struct prof *P, const struct node *fn, const char *mod)
{
	if (fn->sp.file == UINT32_MAX || !diag_file(fn->sp.file) || fn->sp.end <= fn->sp.start)
		return;
	if (P->nfns == PROF_FUNCS_MAX) {
		if (P->nfns++ == PROF_FUNCS_MAX)
			error_plain("prof: the program has more than PROF_FUNCS_MAX = %u functions; the "
				    "rest are named by their image function", PROF_FUNCS_MAX);
		return;
	}
	if (P->nfns == P->capfns) {
		uint32_t nc = P->capfns ? P->capfns * 2 : 256;
		struct srcfn *nf = arena_alloc(&P->a, nc * sizeof *nf);
		if (P->nfns)
			memcpy(nf, P->fns, P->nfns * sizeof *nf);
		P->fns = nf;
		P->capfns = nc;
	}
	char buf[512];
	const char *nm = fn->name ? fn->name : fn->op == TOK_KW_CORE ? "core" : "?";
	if (mod && strcmp(mod, "main"))
		snprintf(buf, sizeof buf, "%s.%s", mod, nm);
	else
		snprintf(buf, sizeof buf, "%s", nm);
	struct srcfn *s = &P->fns[P->nfns++];
	s->file = fn->sp.file;
	s->from = pos_of(fn->sp.file, fn->sp.start);
	s->to = pos_of(fn->sp.file, fn->sp.end - 1);
	s->name = arena_strndup(&P->a, buf, strlen(buf));
}

static int srcfn_cmp(const void *a, const void *b)
{
	const struct srcfn *x = a, *y = b;
	if (x->file != y->file)
		return x->file < y->file ? -1 : 1;
	if (x->from != y->from)
		return x->from < y->from ? -1 : 1;
	return x->to > y->to ? -1 : x->to < y->to;   /* the outer one first */
}

/* Every fn of the program's modules: the file's items, and the fns of a
 * struct, enum or trait (bounded: items hold no items deeper than that). */
static void collect_fns(struct prof *P)
{
	for (uint32_t m = 0; m < P->p->nmods; m++) {
		const struct module *mod = P->p->mods[m];
		for (uint32_t f = 0; f < mod->nfiles; f++) {
			const struct node *root = mod->files[f].root;
			for (uint32_t i = 0; root && i < root->n; i++) {
				const struct node *it = root->list[i];
				if (!it)
					continue;
				if (it->kind == N_FN) {
					add_fn(P, it, mod->name);
				} else if (it->kind == N_STRUCT || it->kind == N_ENUM || it->kind == N_TRAIT) {
					for (uint32_t k = 0; k < it->n; k++)
						if (it->list[k] && it->list[k]->kind == N_FN)
							add_fn(P, it->list[k], mod->name);
				}
			}
		}
	}
	if (P->nfns > PROF_FUNCS_MAX)
		P->nfns = PROF_FUNCS_MAX;
	if (P->nfns)
		qsort(P->fns, P->nfns, sizeof *P->fns, srcfn_cmp);
}

/* The function of the program's text at (file, pos), or -1: fns do not
 * nest, so it is the last one that starts at or before it, when it holds it. */
static int32_t fn_at(const struct prof *P, uint32_t file, uint64_t pos)
{
	uint32_t lo = 0, hi = P->nfns;   /* the first entry after (file, pos) */
	while (lo < hi) {
		uint32_t mid = lo + (hi - lo) / 2;
		const struct srcfn *s = &P->fns[mid];
		if (s->file < file || (s->file == file && s->from <= pos))
			lo = mid + 1;
		else
			hi = mid;
	}
	if (!lo)
		return -1;
	const struct srcfn *s = &P->fns[lo - 1];
	return s->file == file && s->to >= pos ? (int32_t)(lo - 1) : -1;
}

/* ---- the image's tables ---------------------------------------------------- */

static int func_cmp(const void *a, const void *b)
{
	const struct host_func_rec *x = *(const struct host_func_rec *const *)a;
	const struct host_func_rec *y = *(const struct host_func_rec *const *)b;
	return x->vaddr < y->vaddr ? -1 : x->vaddr > y->vaddr;
}

static int line_cmp(const void *a, const void *b)
{
	const struct host_line_rec *x = *(const struct host_line_rec *const *)a;
	const struct host_line_rec *y = *(const struct host_line_rec *const *)b;
	return x->vaddr < y->vaddr ? -1 : x->vaddr > y->vaddr;
}

static void index_image(struct prof *P)
{
	const struct a64_image *img = P->img;
	P->funcs = arena_alloc(&P->a, (img->nfuncs + 1) * sizeof *P->funcs);
	for (uint32_t i = 0; i < img->nfuncs; i++)
		if (img->funcs[i].size)
			P->funcs[P->nfuncs++] = &img->funcs[i];
	if (P->nfuncs)
		qsort(P->funcs, P->nfuncs, sizeof *P->funcs, func_cmp);
	P->lines = arena_alloc(&P->a, (img->nlines + 1) * sizeof *P->lines);
	for (uint32_t i = 0; i < img->nlines; i++)
		P->lines[P->nlines++] = &img->lines[i];
	if (P->nlines)
		qsort(P->lines, P->nlines, sizeof *P->lines, line_cmp);
	P->line_fn = arena_alloc(&P->a, (P->nlines + 1) * sizeof *P->line_fn);
	for (uint32_t i = 0; i < P->nlines; i++)
		P->line_fn[i] = -2;
}

static int in_text(const struct prof *P, uint64_t v)
{
	return v >= P->img->text_vaddr && v < P->img->text_vaddr + P->img->text_size;
}

static const struct host_func_rec *func_of(const struct prof *P, uint64_t v)
{
	uint32_t lo = 0, hi = P->nfuncs;
	while (lo < hi) {
		uint32_t mid = lo + (hi - lo) / 2;
		if (P->funcs[mid]->vaddr <= v)
			lo = mid + 1;
		else
			hi = mid;
	}
	if (!lo)
		return NULL;
	const struct host_func_rec *f = P->funcs[lo - 1];
	return v < f->vaddr + f->size ? f : NULL;
}

/* The line record of v (the last at or before it, in v's function), or -1. */
static int32_t line_of(const struct prof *P, uint64_t v, const struct host_func_rec *f)
{
	uint32_t lo = 0, hi = P->nlines;
	while (lo < hi) {
		uint32_t mid = lo + (hi - lo) / 2;
		if (P->lines[mid]->vaddr <= v)
			lo = mid + 1;
		else
			hi = mid;
	}
	if (!lo || !f || P->lines[lo - 1]->vaddr < f->vaddr)
		return -1;
	return (int32_t)(lo - 1);
}

/* Is v (in the image) a return address: is the instruction before it a call? */
static int is_ret(const struct prof *P, uint64_t v)
{
	const struct a64_image *img = P->img;
	if (!in_text(P, v) || v < img->text_vaddr + 6)
		return 0;
	const uint8_t *b = img->text + (v - img->text_vaddr);
	if (!P->x86) {
		if ((v & 3) || v < img->text_vaddr + 4)
			return 0;
		uint32_t w = (uint32_t)b[-4] | (uint32_t)b[-3] << 8 | (uint32_t)b[-2] << 16 | (uint32_t)b[-1] << 24;
		return (w & 0xFC000000u) == 0x94000000u || (w & 0xFFFFFC1Fu) == 0xD63F0000u;
	}
	return b[-5] == 0xE8 || (b[-2] == 0xFF && (b[-1] & 0xF8) == 0xD0) ||
	       (b[-3] == 0x41 && b[-2] == 0xFF && (b[-1] & 0xF8) == 0xD0) ||
	       (b[-6] == 0xFF && b[-5] == 0x15);
}

/* The source position of an image address. */
struct place {
	const char *name;      /* its function */
	const char *outer;     /* the image function's own, when the place was inlined into it */
	const struct host_line_rec *line;
	const struct host_func_rec *fn;
};

/* The source function an image function was made from, or NULL. */
static const char *fn_source(const struct prof *P, const struct host_func_rec *f)
{
	const struct ir_func *g = f ? f->ir_fn : NULL;
	const struct node *n = g && g->decl ? g->decl->node : NULL;
	if (!n || n->sp.file == UINT32_MAX || !diag_file(n->sp.file))
		return NULL;
	int32_t k = fn_at(P, n->sp.file, pos_of(n->sp.file, n->sp.start));
	return k >= 0 ? P->fns[k].name : NULL;
}

static void place_of(struct prof *P, uint64_t v, struct place *pl)
{
	pl->fn = func_of(P, v);
	pl->line = NULL;
	pl->outer = fn_source(P, pl->fn);
	int32_t li = line_of(P, v, pl->fn);
	if (li >= 0) {
		pl->line = P->lines[li];
		if (P->line_fn[li] == -2)
			P->line_fn[li] = fn_at(P, pl->line->file,
					       (uint64_t)pl->line->line << 20 | (pl->line->col & 0xFFFFFu));
		if (P->line_fn[li] >= 0) {
			pl->name = P->fns[P->line_fn[li]].name;
			if (pl->outer && !strcmp(pl->outer, pl->name))
				pl->outer = NULL;
			return;
		}
	}
	pl->name = pl->fn ? pl->fn->name : "?";
	pl->outer = NULL;
}

/* A file's name as the table shows it: std's files from std's root. */
static const char *file_name(const struct prof *P, uint32_t file)
{
	const struct source_file *sf = diag_file(file);
	if (!sf)
		return "?";
	const char *n = sf->name, *std = P->p->std;
	size_t sl = std ? strlen(std) : 0;
	while (sl > 1 && std[sl - 1] == '/')
		sl--;
	if (sl && !strncmp(n, std, sl) && n[sl] == '/') {
		static char buf[1100];
		snprintf(buf, sizeof buf, "std%s", n + sl);
		return buf;
	}
	return n;
}

/* ---- the lines ------------------------------------------------------------- */

static const struct host_func_rec *func_named(const struct prof *P, const char *name)
{
	for (uint32_t i = 0; i < P->img->nfuncs; i++)
		if (P->img->funcs[i].name && !strcmp(P->img->funcs[i].name, name))
			return &P->img->funcs[i];
	return NULL;
}

/* The address after the first call in f of the function at target (an
 * image address; 0: the first call through a register), or 0. */
static uint64_t call_in(const struct prof *P, const struct host_func_rec *f, uint64_t target)
{
	const struct a64_image *img = P->img;
	if (f->vaddr < img->text_vaddr || f->vaddr + f->size > img->text_vaddr + img->text_size)
		return 0;
	const uint8_t *b = img->text + (f->vaddr - img->text_vaddr);
	for (uint32_t o = 0; !P->x86 && o + 4 <= f->size; o += 4) {
		uint32_t w = (uint32_t)b[o] | (uint32_t)b[o + 1] << 8 | (uint32_t)b[o + 2] << 16 |
			     (uint32_t)b[o + 3] << 24;
		if (!target && (w & 0xFFFFFC1Fu) == 0xD63F0000u)
			return f->vaddr + o + 4;
		if (!target || (w & 0xFC000000u) != 0x94000000u)
			continue;
		int64_t imm = (int64_t)(w & 0x03FFFFFFu);
		if (imm & 0x02000000)
			imm -= 0x04000000;
		if (f->vaddr + o + (uint64_t)(imm * 4) == target)
			return f->vaddr + o + 4;
	}
	for (uint32_t o = 0; P->x86 && o + 5 <= f->size; o++) {
		if (!target && b[o] == 0xFF && (b[o + 1] & 0xF8) == 0xD0)
			return f->vaddr + o + 2;
		if (!target || b[o] != 0xE8)
			continue;
		int32_t rel = (int32_t)((uint32_t)b[o + 1] | (uint32_t)b[o + 2] << 8 | (uint32_t)b[o + 3] << 16 |
					(uint32_t)b[o + 4] << 24);
		if (f->vaddr + o + 5 + (uint64_t)(int64_t)rel == target)
			return f->vaddr + o + 5;
	}
	return 0;
}

static int task_addr(const struct prof *P, const char *name, uint64_t k, uint64_t *v);

/* A number of the lines, or a symbol of the image (docs/prof.md §6):
 * @NAME[+OFF], @CALLER>CALLEE (the return address of CALLER's first call
 * of CALLEE), %TASK#I (instance I's state), ds+OFF. */
static int token(struct prof *P, const char *t, size_t n, uint64_t *v, uint32_t lineno)
{
	char buf[300];
	if (n >= sizeof buf) {
		error_plain("prof: samples line %u: a token of %zu bytes", lineno, n);
		return -1;
	}
	memcpy(buf, t, n);
	buf[n] = '\0';
	uint64_t off = 0;
	char *plus = strchr(buf, '+');
	if (plus && (buf[0] == '@' || buf[0] == '=' || !strncmp(buf, "ds+", 3))) {
		char *end;
		off = strtoull(plus + 1, &end, 16);
		if (*end || end == plus + 1) {
			error_plain("prof: samples line %u: '%s': the offset after + is hex", lineno, buf);
			return -1;
		}
		*plus = '\0';
	}
	if (!strcmp(buf, "ds")) {
		*v = P->ds + off;
		return 0;
	}
	if (buf[0] == '=') {   /* =FILE:LINE: the line's first instruction */
		char *colon = strrchr(buf, ':'), *end = NULL;
		unsigned long line = colon ? strtoul(colon + 1, &end, 10) : 0;
		uint64_t best = UINT64_MAX;
		if (colon && end && !*end && line) {
			*colon = '\0';
			for (uint32_t i = 0; i < P->nlines; i++)
				if (P->lines[i]->line == line && P->lines[i]->vaddr < best &&
				    !strcmp(file_name(P, P->lines[i]->file), buf + 1))
					best = P->lines[i]->vaddr;
			*colon = ':';
		}
		if (best == UINT64_MAX) {
			error_plain("prof: samples line %u: no instruction of the image is at %s", lineno,
				    buf + 1);
			return -1;
		}
		*v = best + P->slide + off;
		return 0;
	}
	if (buf[0] == '%') {
		char *hash = strchr(buf, '#'), *end;
		uint64_t k = 0;
		if (hash) {
			*hash = '\0';
			k = strtoull(hash + 1, &end, 10);
		}
		if ((hash && (*end || end == hash + 1)) || task_addr(P, buf + 1, k, v) != 0) {
			error_plain("prof: samples line %u: no task %s with an instance %" PRIu64, lineno,
				    buf + 1, k);
			return -1;
		}
		return 0;
	}
	if (buf[0] == '@') {
		char *gt = strchr(buf, '>');
		if (gt) {
			*gt = '\0';
			int any = !strcmp(gt + 1, "*");
			const struct host_func_rec *f = func_named(P, buf + 1);
			const struct host_func_rec *g = any ? NULL : func_named(P, gt + 1);
			uint64_t at = f && (g || any) ? call_in(P, f, g ? g->vaddr : 0) : 0;
			if (!at) {
				error_plain("prof: samples line %u: the image's %s makes no call of %s", lineno,
					    buf + 1, gt + 1);
				return -1;
			}
			*v = at + P->slide + off;
			return 0;
		}
		const struct host_func_rec *f = func_named(P, buf + 1);
		if (f) {
			*v = f->vaddr + P->slide + off;
			return 0;
		}
		const struct a64_image *img = P->img;
		for (uint32_t i = 0; i < img->nstatics; i++)
			if (img->statics[i].name && !strcmp(img->statics[i].name, buf + 1)) {
				*v = img->statics[i].vaddr + P->slide + off;
				return 0;
			}
		error_plain("prof: samples line %u: the image has no function or static %s", lineno, buf + 1);
		return -1;
	}
	char *end;
	*v = strtoull(buf, &end, 16);
	if (*end || !n) {
		error_plain("prof: samples line %u: '%s' is not a hex number, @SYMBOL, @CALLER>CALLEE, "
			    "=FILE:LINE, %%TASK#I or ds+OFF", lineno, buf);
		return -1;
	}
	return 0;
}

/* The numbers of a line after its word, at most max. */
static int numbers(struct prof *P, const char *s, const char *e, uint64_t *out, uint32_t max,
		   uint32_t *n, uint32_t lineno)
{
	*n = 0;
	while (s < e) {
		while (s < e && *s == ' ')
			s++;
		if (s >= e)
			break;
		const char *t = s;
		while (s < e && *s != ' ')
			s++;
		if (*n == max) {
			error_plain("prof: samples line %u has more than %u numbers", lineno, max);
			return -1;
		}
		if (token(P, t, (size_t)(s - t), &out[(*n)++], lineno) != 0)
			return -1;
	}
	return 0;
}

const char *prof_errno_name(unsigned long e)
{
	switch (e) {
	case 1: return "EPERM";
	case 2: return "ENOENT";
	case 12: return "ENOMEM";
	case 13: return "EACCES";
	case 19: return "ENODEV";
	case 22: return "EINVAL";
	case 24: return "EMFILE";
	case 38: return "ENOSYS";
	case 95: return "EOPNOTSUPP";
	default: return "?";
	}
}

int prof_is_line(const char *line, size_t n)
{
	return n >= 10 && !memcmp(line, "gyr: prof ", 10);
}

static int read_lines(struct prof *P, const char *text, size_t len)
{
	uint32_t lineno = 0;
	for (size_t at = 0; at < len;) {
		const char *s = text + at, *nl = memchr(s, '\n', len - at);
		const char *e = nl ? nl : text + len;
		at = (size_t)(e - text) + 1;
		lineno++;
		if (!prof_is_line(s, (size_t)(e - s)))
			continue;
		s += 10;
		uint64_t v[PLACES_MAX + 8];
		uint32_t n;
		if ((size_t)(e - s) >= 6 && !memcmp(s, "begin ", 6)) {
			if (numbers(P, s + 6, e, v, 7, &n, lineno) != 0)
				return -1;
			if (n != 7 || v[0] != 1) {
				error_plain("prof: samples line %u: a begin line of version 1 has 7 numbers: 1 "
					    "SOURCE EVENT HZ TEXT MAIN DS (docs/toolchain.md)", lineno);
				return -1;
			}
			P->begun = 1;
			P->source = v[1];
			P->event = v[2];
			P->hz = v[3];
			P->text = v[4];
			P->mainid = v[5];
			P->ds = v[6];
			P->slide = P->text - P->img->text_vaddr;
		} else if ((size_t)(e - s) >= 2 && !memcmp(s, "s ", 2)) {
			if (!P->begun) {
				error_plain("prof: samples line %u: a sample before the begin line", lineno);
				return -1;
			}
			if (numbers(P, s + 2, e, v, 5 + PROF_DEPTH, &n, lineno) != 0)
				return -1;
			if (n < 5) {
				error_plain("prof: samples line %u: a sample has TID TASK TAG PC LR and its frames",
					    lineno);
				return -1;
			}
			if (P->nr == PROF_SAMPLES) {
				error_plain("prof: more than PROF_SAMPLES = %u samples", PROF_SAMPLES);
				return -1;
			}
			if (P->nr == P->capr) {
				uint32_t nc = P->capr ? P->capr * 2 : 1024;
				struct prec *nrr = arena_alloc(&P->a, nc * sizeof *nrr);
				if (P->nr)
					memcpy(nrr, P->r, P->nr * sizeof *nrr);
				P->r = nrr;
				P->capr = nc;
			}
			struct prec *r = &P->r[P->nr++];
			r->tid = v[0];
			r->task = v[1];
			r->tag = (uint8_t)v[2];
			r->pc = v[3];
			r->lr = v[4];
			r->nf = (uint8_t)(n - 5);
			for (uint32_t k = 5; k < n; k++)
				r->f[k - 5] = v[k];
		} else if ((size_t)(e - s) >= 4 && !memcmp(s, "end ", 4)) {
			if (numbers(P, s + 4, e, v, 3, &n, lineno) != 0)
				return -1;
			if (n != 3) {
				error_plain("prof: samples line %u: an end line has RECORDS LOST CPU_US", lineno);
				return -1;
			}
			P->ended = 1;
			P->records = v[0];
			P->lost = v[1];
			P->cpu_us = v[2];
		}
	}
	return 0;
}

/* ---- attribution ----------------------------------------------------------- */

static const char *state_name(uint8_t tag, char *buf, size_t n)
{
	uint8_t s = tag & 0x7F;
	const char *c = tag & 0x80 ? ", cancelled" : "";
	if (s == 0)
		snprintf(buf, n, "idle%s", c);
	else if (s == 1)
		snprintf(buf, n, "start%s", c);
	else if (s == 0x7F)
		snprintf(buf, n, "done%s", c);
	else
		snprintf(buf, n, "point %u%s", s - 2u, c);
	return buf;
}

static uint64_t static_addr(const struct prof *P, const char *name)
{
	for (uint32_t i = 0; name && i < P->img->nstatics; i++)
		if (P->img->statics[i].name && !strcmp(P->img->statics[i].name, name))
			return P->img->statics[i].vaddr + P->slide;
	return 0;
}

/* The task a pointer points into: its row and its instance's, or 0. */
static int task_of(const struct prof *P, uint64_t ptr, char *task, size_t tn, char *inst, size_t in)
{
	const struct ir_program *ir = P->ir;
	for (uint32_t t = 0; ir && t < ir->ntasks; t++) {
		const struct ir_task *T = &ir->tasks[t];
		const char *nm = T->m && T->m->name ? T->m->name : "?";
		uint64_t base = 0, size = 0, step = 0;
		if (T->dynstack) {
			if (!P->ds || T->dynstack - 1 >= IR_MAX_DS)
				continue;
			base = P->ds + ir->ds_base[T->dynstack - 1];
			step = T->isize;
			size = (uint64_t)T->slots * step;
		} else if (T->st) {
			base = static_addr(P, T->st->name);
			step = T->m ? T->m->size : 0;
			size = (uint64_t)T->slots * step;
		}
		if (!base || !step || ptr < base || ptr >= base + size)
			continue;
		uint64_t k = (ptr - base) / step;
		if (T->dynstack || T->slots > 1) {
			snprintf(task, tn, "%s", nm);
			snprintf(inst, in, "%s #%" PRIu64, nm, k);
		} else {
			snprintf(task, tn, "%s", nm);
			inst[0] = '\0';
		}
		return 1;
	}
	return 0;
}

/* Instance k of task name's state address (docs/prof.md §6), 0 or -1. */
static int task_addr(const struct prof *P, const char *name, uint64_t k, uint64_t *v)
{
	const struct ir_program *ir = P->ir;
	for (uint32_t t = 0; ir && t < ir->ntasks; t++) {
		const struct ir_task *T = &ir->tasks[t];
		if (!T->m || !T->m->name || strcmp(T->m->name, name) || k >= T->slots)
			continue;
		if (T->dynstack && T->dynstack - 1 < IR_MAX_DS) {
			*v = P->ds + ir->ds_base[T->dynstack - 1] + k * T->isize;
			return 0;
		}
		uint64_t base = T->st ? static_addr(P, T->st->name) : 0;
		if (base) {
			*v = base + k * T->m->size;
			return 0;
		}
	}
	return -1;
}

static int is_wait(const char *n)
{
	return !strcmp(n, "os.wake.wait") || !strcmp(n, "os.kqueue.wait") || !strcmp(n, "os.uring.wait") ||
	       !strcmp(n, "os.epoll.wait") || !strcmp(n, "os.iocp.wait");
}

static int is_executor(const char *n)
{
	return !strncmp(n, "exec.", 5) || !strncmp(n, "os.wake.", 8) || !strncmp(n, "os.kqueue.", 10) ||
	       !strncmp(n, "os.uring.", 9) || !strncmp(n, "os.epoll.", 9) || !strncmp(n, "os.iocp.", 8);
}

/* The thread's row: main, or the thread fn whose program its places are in. */
static void thread_name(struct prof *P, const struct prec *r, const struct place *pl, uint32_t np,
			char *buf, size_t n)
{
	if (r->tid == P->mainid) {
		snprintf(buf, n, "main");
		return;
	}
	const char *fn = NULL;
	for (uint32_t k = np; k-- > 0 && !fn;) {
		const struct ir_func *f = pl[k].fn ? pl[k].fn->ir_fn : NULL;
		if (f && f->thread && f->thread <= P->p->nthreads && P->p->threads[f->thread - 1])
			fn = P->p->threads[f->thread - 1]->name;
	}
	uint32_t idx = 0;
	while (idx < P->nother && P->other_tid[idx] != r->tid)
		idx++;
	if (idx == P->nother && P->nother < PROF_THREADS_MAX)
		P->other_tid[P->nother++] = r->tid;
	if (P->linux_)
		snprintf(buf, n, "%s (tid %" PRIu64 ")", fn ? fn : "thread", r->tid);
	else
		snprintf(buf, n, "%s (thread %u)", fn ? fn : "thread", idx + 2);
}

static void attribute(struct prof *P, const struct prec *r)
{
	uint64_t back = P->x86 ? 1 : 4;
	struct place pl[PLACES_MAX];
	uint32_t np = 0;
	int sys = 0;
	uint64_t pc = r->pc - P->slide, lr = r->lr - P->slide;
	uint32_t from = 0;   /* the first frame not yet taken */
	if (in_text(P, pc)) {
		place_of(P, pc, &pl[np++]);
		if (is_ret(P, lr) && (r->nf == 0 || r->f[0] != r->lr)) {
			const struct host_func_rec *lf = func_of(P, lr);
			if (lf && lf != pl[0].fn)
				place_of(P, lr - back, &pl[np++]);
		}
	} else {
		sys = 1;
		if (is_ret(P, lr)) {
			place_of(P, lr - back, &pl[np++]);
			if (r->nf && r->f[0] == r->lr)
				from = 1;
		} else {
			while (from < r->nf && !in_text(P, r->f[from] - P->slide))
				from++;
			if (from < r->nf)
				place_of(P, r->f[from++] - P->slide - back, &pl[np++]);
		}
	}
	for (uint32_t k = from; k < r->nf && np < PLACES_MAX; k++) {
		uint64_t v = r->f[k] - P->slide;
		if (in_text(P, v))
			place_of(P, v - back, &pl[np++]);
	}

	char key[1200];
	/* self */
	const char *self = np ? pl[0].name : "(outside the image)";
	snprintf(key, sizeof key, "%s%s", self, sys && np ? " (system)" : "");
	cmap_add(P, &P->self, key, 1);
	char where[1100] = "";
	if (np && pl[0].line)
		snprintf(where, sizeof where, "%s:%u", file_name(P, pl[0].line->file), pl[0].line->line);
	char k2[2400];
	snprintf(k2, sizeof k2, "%s\t%s", key, where);
	cmap_add(P, &P->self_line, k2, 1);
	cmap_add(P, &P->lines_m, where[0] ? where : self, 1);
	/* the sample's functions, innermost first: each place's, and the image
	 * function it was inlined into */
	const char *nm[2 * PLACES_MAX];
	uint32_t nn = 0;
	for (uint32_t k = 0; k < np; k++) {
		nm[nn++] = pl[k].name;
		if (pl[k].outer)
			nm[nn++] = pl[k].outer;
	}
	/* total: each function once */
	for (uint32_t k = 0; k < nn; k++) {
		int seen = 0;
		for (uint32_t j = 0; j < k && !seen; j++)
			seen = !strcmp(nm[j], nm[k]);
		if (!seen)
			cmap_add(P, &P->total, nm[k], 1);
	}
	/* the task */
	char task[300] = "-", inst[300] = "", row[700];
	if (r->tid != P->mainid) {
		snprintf(row, sizeof row, "(other threads)");
	} else if (r->task && task_of(P, r->task, task, sizeof task, inst, sizeof inst)) {
		snprintf(row, sizeof row, "%s", task);
		if (inst[0]) {
			char sb[64], tk[800];
			snprintf(tk, sizeof tk, "%s\t%s", inst, state_name(r->tag, sb, sizeof sb));
			cmap_add(P, &P->inst_tag, tk, 1);
			snprintf(tk, sizeof tk, "%s\t%s", task, inst);
			cmap_add(P, &P->task_of, tk, 1);
		} else {
			char sb[64], tk[800];
			snprintf(tk, sizeof tk, "%s\t%s", task, state_name(r->tag, sb, sizeof sb));
			cmap_add(P, &P->inst_tag, tk, 1);
		}
	} else if (r->task) {
		snprintf(row, sizeof row, "(a task at 0x%" PRIx64 ")", r->task);
	} else {
		const char *w = NULL;
		int ex = 0;
		for (uint32_t k = 0; k < nn; k++) {
			if (!w && is_wait(nm[k]))
				w = nm[k];
			ex |= is_executor(nm[k]);
		}
		if (w)
			snprintf(row, sizeof row, "(executor) the wait call: %s", w);
		else
			snprintf(row, sizeof row, "%s", ex ? "(executor)" : "(no task)");
	}
	if (P->ir && P->ir->ntasks)
		cmap_add(P, &P->tasks, row, 1);
	/* the thread */
	char thr[300];
	thread_name(P, r, pl, np, thr, sizeof thr);
	cmap_add(P, &P->threads, thr, 1);
	/* the folded stack: outermost first */
	const char *ft = "-";
	if (inst[0])
		ft = inst;
	else if (r->tid == P->mainid && P->ir && P->ir->ntasks)
		ft = row;
	char st[8192];
	size_t sn = (size_t)snprintf(st, sizeof st, "%s;%s", thr, ft);
	for (uint32_t k = nn; k-- > 0 && sn < sizeof st - 300;)
		sn += (size_t)snprintf(st + sn, sizeof st - sn, ";%s%s", nm[k],
				       k == 0 && sys ? " (system)" : "");
	if (!np)
		snprintf(st + sn, sizeof st - sn, ";(outside the image)");
	cmap_add(P, &P->flame, st, 1);
}

/* ---- printing -------------------------------------------------------------- */

static void pct(uint64_t n, uint64_t of, char *buf, size_t sz)
{
	uint64_t t = of ? (n * 1000 + of / 2) / of : 0;
	snprintf(buf, sz, "%3" PRIu64 ".%" PRIu64 " %%", t / 10, t % 10);
}

static int name_width(struct centry **v, uint32_t n, uint32_t top, size_t extra)
{
	size_t w = 8;
	for (uint32_t i = 0; i < n && i < top; i++) {
		const char *t = strchr(v[i]->key, '\t');
		size_t l = t ? (size_t)(t - v[i]->key) : strlen(v[i]->key);
		if (l + extra > w)
			w = l + extra;
	}
	return (int)(w > 60 ? 60 : w);
}

static void rest_line(uint32_t from, uint32_t n, struct centry **v, uint64_t total)
{
	if (from >= n)
		return;
	uint64_t s = 0;
	for (uint32_t i = from; i < n; i++)
		s += v[i]->n;
	char pb[32];
	pct(s, total, pb, sizeof pb);
	printf("          %7" PRIu64 "  %s  … %u more (-v prints every row)\n", s, pb, n - from);
}

/* The line most of a self row's samples were at. */
static const char *best_line(struct prof *P, struct centry **sl, uint32_t nsl, const char *key)
{
	size_t kl = strlen(key);
	const char *best = "";
	uint64_t bn = 0;
	for (uint32_t i = 0; i < nsl; i++)
		if (!strncmp(sl[i]->key, key, kl) && sl[i]->key[kl] == '\t' && sl[i]->n > bn) {
			bn = sl[i]->n;
			best = sl[i]->key + kl + 1;
		}
	(void)P;
	return best;
}

static void print_section(struct prof *P, const char *title, const char *col, const struct cmap *m,
			  uint32_t top, uint64_t total, int with_line)
{
	if (!m->n)
		return;
	struct centry **v = cmap_sorted(P, m, by_count);
	struct centry **sl = with_line ? cmap_sorted(P, &P->self_line, by_key) : NULL;
	int w = name_width(v, m->n, top, 0);
	if (with_line)
		printf("%-9s %7s  %7s  %-*s  line\n", title, "samples", "%", w, col);
	else
		printf("%-9s %7s  %7s  %s\n", title, "samples", "%", col);
	for (uint32_t i = 0; i < m->n && i < top; i++) {
		char pb[32];
		pct(v[i]->n, total, pb, sizeof pb);
		if (with_line)
			printf("          %7" PRIu64 "  %s  %-*s  %s\n", v[i]->n, pb, w, v[i]->key,
			       best_line(P, sl, P->self_line.n, v[i]->key));
		else
			printf("          %7" PRIu64 "  %s  %s\n", v[i]->n, pb, v[i]->key);
	}
	rest_line(top, m->n, v, total);
}

/* The tasks: each task's row, then its instances indented, each with the
 * state most of its samples were in. */
static void print_tasks(struct prof *P, uint32_t top, uint64_t total)
{
	if (!P->tasks.n)
		return;
	struct centry **v = cmap_sorted(P, &P->tasks, by_count);
	struct centry **inst = cmap_sorted(P, &P->task_of, by_count);
	struct centry **tags = cmap_sorted(P, &P->inst_tag, by_count);
	printf("%-9s %7s  %7s  %s\n", "tasks", "samples", "%", "task");
	for (uint32_t i = 0; i < P->tasks.n; i++) {
		const char *t = v[i]->key;
		size_t tl = strlen(t);
		uint32_t ni = 0;
		for (uint32_t k = 0; k < P->task_of.n; k++)
			if (!strncmp(inst[k]->key, t, tl) && inst[k]->key[tl] == '\t')
				ni++;
		char pb[32];
		pct(v[i]->n, total, pb, sizeof pb);
		if (ni)
			printf("          %7" PRIu64 "  %s  %s (%u instance%s)\n", v[i]->n, pb, t, ni,
			       ni == 1 ? "" : "s");
		else if (t[0] != '(') {
			const char *st = "";
			for (uint32_t k = 0; k < P->inst_tag.n && !*st; k++)
				if (!strncmp(tags[k]->key, t, tl) && tags[k]->key[tl] == '\t')
					st = tags[k]->key + tl + 1;
			printf("          %7" PRIu64 "  %s  %s, mostly at %s\n", v[i]->n, pb, t, st);
		} else
			printf("          %7" PRIu64 "  %s  %s\n", v[i]->n, pb, t);
		uint32_t shown = 0;
		for (uint32_t k = 0; k < P->task_of.n; k++) {
			if (strncmp(inst[k]->key, t, tl) || inst[k]->key[tl] != '\t')
				continue;
			if (shown++ == top) {
				uint64_t s = 0;
				uint32_t more = 0;
				for (uint32_t j = k; j < P->task_of.n; j++)
					if (!strncmp(inst[j]->key, t, tl) && inst[j]->key[tl] == '\t') {
						s += inst[j]->n;
						more++;
					}
				pct(s, total, pb, sizeof pb);
				printf("          %7" PRIu64 "  %s    … %u more instances (-v prints every row)\n",
				       s, pb, more);
				break;
			}
			const char *in = inst[k]->key + tl + 1;
			size_t il = strlen(in);
			const char *st = "";
			for (uint32_t j = 0; j < P->inst_tag.n && !*st; j++)
				if (!strncmp(tags[j]->key, in, il) && tags[j]->key[il] == '\t')
					st = tags[j]->key + il + 1;
			pct(inst[k]->n, total, pb, sizeof pb);
			printf("          %7" PRIu64 "  %s    %s, mostly at %s\n", inst[k]->n, pb, in, st);
		}
	}
}

static const char *event_name(uint64_t source, uint64_t ev)
{
	if (source == PROF_SRC_TIMER)
		return ev == PROF_GOT_THREAD ? "SuspendThread" : "ITIMER_PROF";
	switch (ev) {
	case PROF_GOT_CYCLES: return "cycles";
	case PROF_GOT_CYCLES_USER: return "cycles (user)";
	case PROF_GOT_CLOCK: return "cpu-clock";
	case PROF_GOT_CLOCK_USER: return "cpu-clock (user)";
	default: return "?";
	}
}

long prof_report(const struct prof_opts *po, const struct program *p, const struct ir_program *ir,
		 const struct a64_image *img, const char *text, size_t len)
{
	struct prof *P = calloc(1, sizeof *P);
	if (!P)
		abort();
	P->p = p;
	P->ir = ir;
	P->img = img;
	P->x86 = img->host && img->host->arch == HOST_ARCH_X86_64;
	P->linux_ = img->host && img->host->os == HOST_OS_LINUX;
	long res = -1;
	index_image(P);
	collect_fns(P);
	if (read_lines(P, text, len) != 0)
		goto out;
	if (!P->begun) {
		error_plain("prof: the run wrote no samples (no 'gyr: prof begin' line): it ended before "
			    "main returned, exit was called or a trap was reported (killed, or a fault: "
			    "docs/toolchain.md)");
		goto out;
	}
	for (uint32_t i = 0; i < P->nr; i++)
		attribute(P, &P->r[i]);
	uint64_t total = P->nr;
	if (po->flame) {
		FILE *f = po->flame_out ? po->flame_out : stdout;
		struct centry **v = cmap_sorted(P, &P->flame, by_key);
		for (uint32_t i = 0; i < P->flame.n; i++)
			fprintf(f, "%s %" PRIu64 "\n", v[i]->key, v[i]->n);
		if (!po->flame_out) {
			res = (long)total;
			goto out;
		}
	}
	char cpu[64] = "", per[48] = "";
	if (P->ended && P->cpu_us) {
		snprintf(cpu, sizeof cpu, " over %" PRIu64 ".%03" PRIu64 " s of CPU", P->cpu_us / 1000000,
			 P->cpu_us / 1000 % 1000);
		snprintf(per, sizeof per, ", %" PRIu64 " a second", total * 1000000 / P->cpu_us);
	}
	uint32_t nthreads = P->threads.n;
	printf("prof      %s (%s, %s %s%s at %" PRIu64 " Hz, %" PRIu64 " sample%s%s%s, %" PRIu64
	       " lost, %u thread%s, %zu bytes of image)\n", po->label, img->host ? img->host->name : "?",
	       P->source == PROF_SRC_PERF ? "perf" : "timer", event_name(P->source, P->event),
	       P->source == PROF_SRC_TIMER && P->linux_ ? " (main's thread first)" : "", P->hz, total,
	       total == 1 ? "" : "s", cpu, per, P->lost, nthreads, nthreads == 1 ? "" : "s", img->size);
	if (P->lost)
		warning_plain("prof: %" PRIu64 " samples were lost: the image's buffer holds PROF_SAMPLES "
			      "= %u (docs/toolchain.md)", P->lost, PROF_SAMPLES);
	uint32_t top = po->verbose ? UINT32_MAX : PROF_TOP;
	print_section(P, "self", "function", &P->self, top, total, 1);
	print_section(P, "total", "function", &P->total, top, total, 0);
	print_section(P, "lines", "line", &P->lines_m, top, total, 0);
	print_tasks(P, top, total);
	if (P->threads.n > 1 || P->nother)
		print_section(P, "threads", "thread", &P->threads, top, total, 0);
	res = (long)total;
out:
	arena_free(&P->a);
	free(P);
	return res;
}
