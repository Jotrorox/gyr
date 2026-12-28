/* Module loading, item declaration and import binding: everything the
 * resolver does before it looks inside a signature or body. */

#define _XOPEN_SOURCE 700

#include "resolve.h"
#include "bindgen.h"
#include "deps.h"
#include "lex.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* ---- symbol tables ------------------------------------------------------- */

static uint32_t name_hash(const char *name)
{
	uintptr_t h = (uintptr_t)name;  /* interned: the pointer is the identity */
	h ^= h >> 17;
	h *= 0x9e3779b1u;
	return (uint32_t)(h ^ (h >> 15));
}

struct decl *symtab_get(const struct symtab *t, const char *name)
{
	if (!t->cap)
		return NULL;
	for (uint32_t i = name_hash(name) & (t->cap - 1);; i = (i + 1) & (t->cap - 1)) {
		struct decl *d = t->slots[i];
		if (!d || d->name == name)
			return d;
	}
}

/* Adds d unless its name is taken; returns the existing decl in that case. */
static struct decl *symtab_put(struct symtab *t, struct decl *d)
{
	struct decl *old = symtab_get(t, d->name);
	if (old)
		return old;
	if ((t->count + 1) * 2 > t->cap) {
		struct symtab bigger = {calloc(t->cap ? t->cap * 2 : 16, sizeof *t->slots),
					t->cap ? t->cap * 2 : 16, 0};
		if (!bigger.slots)
			abort();
		for (uint32_t i = 0; i < t->cap; i++)
			if (t->slots[i])
				symtab_put(&bigger, t->slots[i]);
		free(t->slots);
		*t = bigger;
	}
	uint32_t i = name_hash(d->name) & (t->cap - 1);
	while (t->slots[i])
		i = (i + 1) & (t->cap - 1);
	t->slots[i] = d;
	t->count++;
	return NULL;
}

static struct decl *new_decl(struct program *p, enum decl_kind k, const char *name,
			     span sp, struct node *node, struct module *m)
{
	struct decl *d = arena_alloc(&p->a, sizeof *d);
	d->kind = k;
	d->name = name;
	d->sp = sp;
	d->node = node;
	d->mod = m;
	return d;
}

/* ---- builtins ------------------------------------------------------------ */

/* What core/ will provide once it exists, so programs can be resolved
 * today. Kept to the names the language document assigns to core. */
static const char *const builtin_names[] = {
	"u8", "u16", "u32", "u64", "i8", "i16", "i32", "i64", "usize", "isize",
	"u16le", "u16be", "u32le", "u32be", "u64le", "u64be",
	"i16le", "i16be", "i32le", "i32be", "i64le", "i64be",
	"varint", "f32", "f64", "bool", "never", "type", "Str", "Int", "q",
	/* SIMD lanes (docs/simd.md §2). */
	"simd", "mask",
	"Option", "Some", "None", "Result", "Ok", "Err", "Atomic", "Critical", "Pool",
	"core", "io",
	/* Units: opaque quantities made only by the unit methods. */
	"Duration", "Frequency", "Voltage", "Cycles",
	/* What spawn returns. */
	"Handle",
	/* A program's handle as a type, Program<P, Loaded> (docs/program.md §4). */
	"Program", "Loaded", "Running",
	/* A shader's handle as a type, Shader<S, Loaded> (docs/shader.md §4). */
	"Shader",
	/* assert(c): traps when c is false (docs/tools.md §2.3). */
	"assert", "is_reachable",
};

static void add_builtins(struct program *p)
{
	for (size_t i = 0; i < sizeof builtin_names / sizeof *builtin_names; i++) {
		const char *name = intern_cstr(&p->names, builtin_names[i]);
		symtab_put(&p->builtins, new_decl(p, DK_BUILTIN, name, (span){0, 0, 0}, NULL, NULL));
	}
}

/* ---- loading ------------------------------------------------------------- */

static char *xstrcat3(const char *a, const char *b, const char *c)
{
	size_t na = strlen(a), nb = strlen(b), nc = strlen(c);
	char *s = malloc(na + nb + nc + 1);
	if (!s)
		abort();
	memcpy(s, a, na);
	memcpy(s + na, b, nb);
	memcpy(s + na + nb, c, nc + 1);
	return s;
}

static int is_dir(const char *path)
{
	struct stat st;
	return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static int is_file(const char *path)
{
	struct stat st;
	return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

/* Lexes and parses one file into the program's arena. NULL if it cannot
 * be read (*unreadable is set). A file with errors still gives a tree;
 * p->parse_errors counts them, and the program is not resolved. */
static struct node *load_file(struct program *p, const char *path, int *unreadable)
{
	int before = diag_error_count();
	int file = diag_load_file(path);
	*unreadable = file < 0;
	if (file < 0)
		return NULL;
	uint32_t n;
	/* The tokens are needed only while parsing, but opaque blocks
	 * (program, shader, core) keep pointers into them, so they live in
	 * the program's arena with the tree. */
	struct token *toks = lex(&p->a, (uint32_t)file, &n);
	struct node *root = parse_file(&p->a, &p->names, (uint32_t)file, toks, n);
	if (diag_error_count() != before)
		p->parse_errors++;
	return root;
}

static struct module *new_module(struct program *p, const char *name, char *dir)
{
	struct module *m = arena_alloc(&p->a, sizeof *m);
	m->name = name;
	m->dir = dir;
	m->self = (struct decl){.kind = DK_MODULE, .pub = 1, .name = name, .mod = m};
	if (p->nmods == p->capmods) {
		p->capmods = p->capmods ? p->capmods * 2 : 8;
		p->mods = realloc(p->mods, p->capmods * sizeof *p->mods);
		if (!p->mods)
			abort();
	}
	p->mods[p->nmods++] = m;
	return m;
}

struct src_file *module_add_file(struct module *m, struct node *root)
{
	m->files = realloc(m->files, (m->nfiles + 1) * sizeof *m->files);
	if (!m->files)
		abort();
	m->files[m->nfiles] = (struct src_file){.root = root};
	return &m->files[m->nfiles++];
}

static void declare_items(struct program *p, struct module *m, struct node *file);

static int cmp_cstr(const void *a, const void *b)
{
	return strcmp(*(char *const *)a, *(char *const *)b);
}

/* Loads the .gyr files of dir (shown in diagnostics as path) as a module.
 * NULL if dir holds none, so it is not a module. */
static int file_wanted(const char *family, const char *const *files, size_t n, size_t i);
static int arch_wanted(const char *arch, const char *const *files, size_t n, size_t i);

static struct module *load_dir(struct program *p, const char *path, char *dir, const char *name)
{
	DIR *d = opendir(dir);
	if (!d)
		return NULL;
	char **names = NULL;
	size_t n = 0;
	struct dirent *e;
	while ((e = readdir(d)) != NULL) {
		size_t len = strlen(e->d_name);
		if (e->d_name[0] == '.' || len < 5 || strcmp(e->d_name + len - 4, ".gyr") != 0)
			continue;
		char *full = xstrcat3(dir, "/", e->d_name);
		int regular = is_file(full);
		free(full);
		if (!regular)
			continue;
		names = realloc(names, (n + 1) * sizeof *names);
		if (!names)
			abort();
		names[n++] = xstrcat3(e->d_name, "", "");
	}
	closedir(d);
	if (n == 0) {
		free(names);
		return NULL;
	}
	qsort(names, n, sizeof *names, cmp_cstr);
	struct module *m = new_module(p, intern_cstr(&p->names, name), dir);
	for (size_t i = 0; i < n; i++) {
		char *fp = xstrcat3(path, "/", names[i]);
		if (file_wanted(p->family ? p->family : "avr", (const char *const *)names, n, i) &&
		    arch_wanted(p->arch, (const char *const *)names, n, i)) {
			int unreadable;
			struct node *root = load_file(p, fp, &unreadable);
			if (root) {
				module_add_file(m, root);
				declare_items(p, m, root);
			}
		}
		free(fp);
	}
	for (size_t i = 0; i < n; i++)
		free(names[i]);
	free(names);
	return m;
}

/* The families a module directory's NAME.FAMILY.gyr files name (docs/
 * manifest.md §19): the parts' and, for a host (docs/host.md §1), the
 * host's operating system under "host", the files every host shares. */
static const char *const families[] = {
	"avr", "arm", "esp", "nrf", "host", "darwin", "macos", "ios", "linux", "windows", "wasm",
};

/* NAME.FAMILY.gyr: the family's index and, in *stem, NAME's length; -1
 * for any other file (*stem: the length before ".gyr"). */
static int variant_of(const char *file, size_t *stem)
{
	const char *slash = strrchr(file, '/');
	if (slash)
		file = slash + 1;
	size_t len = strlen(file);
	*stem = len >= 4 ? len - 4 : 0;
	for (int k = 0; k < (int)(sizeof families / sizeof *families); k++) {
		size_t fl = strlen(families[k]);
		if (len > fl + 5 && file[len - 5 - fl] == '.' && !strncmp(file + len - 4 - fl, families[k], fl)) {
			*stem = len - 5 - fl;
			return k;
		}
	}
	return -1;
}

static int same_stem(const char *a, size_t na, const char *b, size_t nb)
{
	const char *sa = strrchr(a, '/'), *sb = strrchr(b, '/');
	a = sa ? sa + 1 : a;
	b = sb ? sb + 1 : b;
	return na == nb && !strncmp(a, b, na);
}

/* The family a family's files fall back on where a module has none of
 * its own (docs/manifest.md §19): an ESP part's registers sit on a 32-bit
 * bus as a Cortex-M part's do, so the Arm files that rest on the
 * manifest's hooks alone (exec.event, exec.micro, the full executor's
 * clock) serve it too. Both Apple systems share NAME.darwin.gyr before
 * falling back on NAME.host.gyr, what every host shares.
 * -1: none. */
static int family_index(const char *name)
{
	for (int k = 0; k < (int)(sizeof families / sizeof *families); k++)
		if (!strcmp(families[k], name))
			return k;
	return -1;
}

static int family_parent(int k)
{
	if (!strcmp(families[k], "esp") || !strcmp(families[k], "nrf"))
		return family_index("arm");   /* an ESP part's, a Nordic nRF part's: the Arm files */
	if (!strcmp(families[k], "macos") || !strcmp(families[k], "ios"))
		return family_index("darwin");
	if (!strcmp(families[k], "darwin") || !strcmp(families[k], "linux") || !strcmp(families[k], "windows") ||
	    !strcmp(families[k], "wasm"))
		return family_index("host");   /* an OS's files fall back on every host's */
	return -1;
}

/* Distance to an ancestor in the family tree, or -1 for no match. */
static int family_rank(const char *family, int v)
{
	int rank = 0;
	for (int k = family_index(family); k >= 0; k = family_parent(k), rank++)
		if (k == v)
			return rank;
	return -1;
}

/* Whether files[i] of a module directory is loaded for the family (1) or
 * skipped (0): of NAME.gyr and the NAME.FAMILY.gyr beside it, the family's
 * own file is loaded, else its parent's (family_parent), else NAME.gyr. */
static int file_wanted(const char *family, const char *const *files, size_t n, size_t i)
{
	size_t stem;
	int v = variant_of(files[i], &stem);
	int rank = v >= 0 ? family_rank(family, v) : (int)(sizeof families / sizeof *families);
	if (rank < 0)
		return 0;
	for (size_t j = 0; j < n; j++) {
		size_t sj;
		int vj = variant_of(files[j], &sj);
		if (j == i || vj < 0 || !same_stem(files[i], stem, files[j], sj))
			continue;
		int rj = family_rank(family, vj);
		if (rj >= 0 && rj < rank)
			return 0;   /* a closer file of the same name */
	}
	return 1;
}

/* The module `use c.SEG…` names, made by gyr bindgen from SEG/….h
 * (docs/bindgen.md §5) on first use; after an error, an empty module, so
 * that the use reports nothing more. */
static struct module *c_module(struct program *p, const char *const *segs, uint32_t k,
			       const char *dotted)
{
	char *key = xstrcat3("<c>/", dotted, "");
	for (uint32_t i = 0; i < p->nmods; i++)
		if (p->mods[i]->dir && strcmp(p->mods[i]->dir, key) == 0) {
			free(key);
			return p->mods[i];
		}
	const char *name, *text;
	size_t len;
	int failed = bindgen_module(p, segs, k, p->c_target, p->c_locked, &name, &text, &len);
	struct module *m = new_module(p, intern_cstr(&p->names, dotted), key);
	if (failed) {
		p->parse_errors += failed < 0;   /* 1: the program will be loaded again */
		return m;
	}
	int before = diag_error_count();
	uint32_t file = diag_add_file(name, text, len), n;
	struct token *toks = lex(&p->a, file, &n);
	struct node *root = parse_file(&p->a, &p->names, file, toks, n);
	if (diag_error_count() != before)
		p->parse_errors++;
	module_add_file(m, root);
	declare_items(p, m, root);
	return m;
}

/* A part's second core section (docs/manifest.md §24.10): NAME.riscv.gyr
 * is loaded when the program's arch is "riscv" ([target] arch, --target
 * PART-riscv) and then NAME.gyr beside it is not; for any other arch the
 * .riscv.gyr file is skipped. *stem: NAME's length. */
static int is_riscv_file(const char *file, size_t *stem)
{
	const char *slash = strrchr(file, '/');
	if (slash)
		file = slash + 1;
	size_t len = strlen(file);
	*stem = len >= 4 ? len - 4 : 0;
	if (len > 10 && !strcmp(file + len - 10, ".riscv.gyr")) {
		*stem = len - 10;
		return 1;
	}
	return 0;
}

static int arch_wanted(const char *arch, const char *const *files, size_t n, size_t i)
{
	size_t stem;
	int riscv = arch && !strcmp(arch, "riscv");
	if (is_riscv_file(files[i], &stem))
		return riscv;
	if (!riscv)
		return 1;
	for (size_t j = 0; j < n; j++) {
		size_t sj;
		if (is_riscv_file(files[j], &sj) && same_stem(files[i], stem, files[j], sj))
			return 0;
	}
	return 1;
}

/* The module for path segments names[0..k), loading it on first use;
 * NULL if no candidate directory is a module. */
static struct module *find_module_found(struct program *p, const char *const *names, uint32_t k);

static uint32_t memo_hash(const char *key)
{
	return (uint32_t)(((uintptr_t)key >> 3) * 2654435761u);
}

/* The same, a name found once found again without asking the file system
 * (docs/cache.md §8): every `use` of a module of a large project resolved
 * its directory through realpath, which reads the working directory each
 * time. The memo is keyed by the interned dotted name; a name that was
 * not found is not kept. */
static struct module *find_module_named(struct program *p, const char *const *names, uint32_t k)
{
	/* `gpu.backend` is std.gpu's backend of the program's shader engine
	 * (docs/gpu.md §10.1): gpu.metal for msl, gpu.vulkan for spirv */
	if (k == 2 && !strcmp(names[0], "gpu") && !strcmp(names[1], "backend")) {
		const char *b = p->gpu_backend ? p->gpu_backend : "gpu.vulkan";
		const char *dot = strchr(b, '.');
		if (dot && !strchr(dot + 1, '.') && dot - b < 64) {
			char first[64];
			snprintf(first, sizeof first, "%.*s", (int)(dot - b), b);
			const char *alias[2] = {intern_cstr(&p->names, first), intern_cstr(&p->names, dot + 1)};
			return find_module_named(p, alias, 2);
		}
	}
	char dotted[1024];
	size_t dl = 0;
	for (uint32_t i = 0; i < k && dl < sizeof dotted; i++)
		dl += (size_t)snprintf(dotted + dl, sizeof dotted - dl, "%s%s", i ? "." : "", names[i]);
	if (dl >= sizeof dotted)
		return find_module_found(p, names, k);
	const char *key = intern(&p->names, dotted, dl);
	uint32_t h = memo_hash(key);
	for (uint32_t i = 0; p->memo && i < p->capmemo; i++) {
		uint32_t at = (h + i) & (p->capmemo - 1);
		if (!p->memo[at].key)
			break;
		if (p->memo[at].key == key)
			return p->memo[at].m;
	}
	struct module *m = find_module_found(p, names, k);
	if (!m)
		return NULL;
	if (2 * (p->nmemo + 1) > p->capmemo) {   /* doubled in the program's arena */
		uint32_t cap = p->capmemo ? 2 * p->capmemo : 64;
		struct module_memo *t = arena_alloc(&p->a, cap * sizeof *t);
		for (uint32_t i = 0; i < p->capmemo; i++) {
			if (!p->memo[i].key)
				continue;
			uint32_t at = memo_hash(p->memo[i].key) & (cap - 1);
			while (t[at].key)
				at = (at + 1) & (cap - 1);
			t[at] = p->memo[i];
		}
		p->memo = t;
		p->capmemo = cap;
	}
	uint32_t at = h & (p->capmemo - 1);
	while (p->memo[at].key)
		at = (at + 1) & (p->capmemo - 1);
	p->memo[at].key = key;
	p->memo[at].m = m;
	p->nmemo++;
	return m;
}

static struct module *find_module_found(struct program *p, const char *const *names, uint32_t k)
{
	char rel[1024] = "", dotted[1024] = "";
	size_t len = 0;
	for (uint32_t i = 0; i < k; i++) {
		int w = snprintf(rel + len, sizeof rel - len, "%s%s", i ? "/" : "", names[i]);
		if (w < 0 || (size_t)w >= sizeof rel - len)
			return NULL;
		len += (size_t)w;
	}
	for (uint32_t i = 0, dl = 0; i < k && dl < sizeof dotted; i++)
		dl += (uint32_t)snprintf(dotted + dl, sizeof dotted - dl, "%s%s", i ? "." : "",
					 names[i]);

	/* `use std.bytes` names std/bytes explicitly; `use bytes`, `use hal.x`
	 * and `use aht20` (std/drivers/aht20, as `use drivers.aht20` does) find
	 * the same directories when the project has no module of that name. */
	enum { NCANDS = 5, FIRST_STD = 2 };
	char *cands[NCANDS] = {NULL, xstrcat3(p->root, rel, ""), NULL, NULL, NULL};
	/* A [deps] entry comes first, for `use NAME…` and `use drivers.NAME…`
	 * (docs/deps.md §3): the package, or src/REST below it. */
	uint32_t skip = k > 1 && !strcmp(names[0], "drivers");
	const struct dep *dp = deps_find(p, names[skip]);
	if (dp) {
		const char *rest = rel;
		for (uint32_t s = 0; s <= skip; s++)
			rest += strlen(names[s]) + (s + 1 < k);
		cands[0] = xstrcat3(dp->shown, *rest ? "/src/" : "", rest);
	}
	if (p->std) {
		cands[2] = xstrcat3(p->std, "/", rel);
		cands[3] = xstrcat3(p->std, "/drivers/", rel);
		if (k > 1 && !strcmp(names[0], "std"))
			cands[4] = xstrcat3(p->std, "/", rel + 4);
	}
	struct module *found = NULL;
	for (int c = 0; c < NCANDS && !found; c++) {
		if (!cands[c] || !is_dir(cands[c][0] ? cands[c] : "."))
			continue;
		/* A package (docs/drivers.md §1): a directory with a gyr.toml and
		 * a src/ directory is the module of its src/. */
		char *toml = xstrcat3(cands[c], "/gyr.toml", ""), *src = xstrcat3(cands[c], "/src", "");
		if (cands[c][0] && is_file(toml) && is_dir(src)) {
			free(cands[c]);
			cands[c] = src;
			src = NULL;
		}
		free(toml);
		free(src);
		char *dir = realpath(cands[c][0] ? cands[c] : ".", NULL);
		if (!dir)
			continue;
		for (uint32_t i = 0; i < p->nmods && !found; i++)
			if (p->mods[i]->dir && strcmp(p->mods[i]->dir, dir) == 0)
				found = p->mods[i];
		if (found) {
			free(dir);
			break;
		}
		found = load_dir(p, cands[c], dir, dotted);
		if (!found)
			free(dir);
		else if (c >= FIRST_STD)
			found->std = 1;
	}
	/* An engine of an accelerated trait is one file, std/hal/accel/NAME.gyr
	 * (docs/accel.md §4): the module hal.accel.NAME. */
	if (!found && p->std && k == 3 && !strcmp(names[0], "hal") && !strcmp(names[1], "accel")) {
		char *shown = xstrcat3(p->std, "/", rel), *file = xstrcat3(shown, ".gyr", "");
		char *real = is_file(file) ? realpath(file, NULL) : NULL;
		for (uint32_t i = 0; real && i < p->nmods && !found; i++)
			if (p->mods[i]->dir && strcmp(p->mods[i]->dir, real) == 0)
				found = p->mods[i];
		if (found) {
			free(real);
		} else if (real) {
			int unreadable;
			struct node *root = load_file(p, file, &unreadable);
			if (root) {
				found = new_module(p, intern_cstr(&p->names, dotted), real);
				found->std = 1;
				module_add_file(found, root);
				declare_items(p, found, root);
			} else {
				free(real);
			}
		}
		free(shown);
		free(file);
	}
	for (int c = 0; c < NCANDS; c++)
		free(cands[c]);
	/* use c.NAME: the module bindgen makes of NAME.h when the project has
	 * none of that name (docs/bindgen.md §5) */
	if (!found && k > 1 && !strcmp(names[0], "c"))
		found = c_module(p, names + 1, k - 1, dotted);
	return found;
}

static struct module *find_module(struct program *p, struct node **segs, uint32_t k)
{
	const char *names[64];
	if (k > 64)
		return NULL;
	for (uint32_t i = 0; i < k; i++)
		names[i] = segs[i]->name;
	return find_module_named(p, names, k);
}

/* Sets p->root: the nearest directory at or above the first input's that
 * holds a gyr.toml (its src/ if present), else the input's directory;
 * and p->proj: the directory of that gyr.toml, else the same. */
static void find_root(struct program *p, const char *input)
{
	const char *slash = strrchr(input, '/');
	char base[1024];
	snprintf(base, sizeof base, "%.*s", slash ? (int)(slash - input + 1) : 0, input);
	char up[1024] = "";
	for (int depth = 0; depth < 32; depth++) {
		char dir[2048], probe[2100];
		snprintf(dir, sizeof dir, "%s%s", base, up);
		snprintf(probe, sizeof probe, "%sgyr.toml", dir);
		if (is_file(probe)) {
			p->proj = arena_strndup(&p->a, dir, strlen(dir));
			p->toml = 1;
			snprintf(probe, sizeof probe, "%ssrc", dir);
			if (is_dir(probe))
				strncat(dir, "src/", sizeof dir - strlen(dir) - 1);
			p->root = arena_strndup(&p->a, dir, strlen(dir));
			return;
		}
		char *real = realpath(dir[0] ? dir : ".", NULL);
		int top = !real || strcmp(real, "/") == 0;
		free(real);
		if (top)
			break;
		strncat(up, "../", sizeof up - strlen(up) - 1);
	}
	p->root = arena_strndup(&p->a, base, strlen(base));
	p->proj = p->root;
}

int program_find_proj(const char *input, char *buf, size_t cap)
{
	struct program q;
	memset(&q, 0, sizeof q);
	find_root(&q, input);
	int found = q.toml && strlen(q.proj) < cap;
	if (found)
		snprintf(buf, cap, "%s", q.proj);
	arena_free(&q.a);
	return found;
}

/* ---- pass 1: declarations ------------------------------------------------ */

void resolve_dup(const char *name, span sp, span first)
{
	error_at(sp, "duplicate definition of '%s'", name);
	note_at(first, "'%s' is first defined here", name);
}

static void declare(struct program *p, struct module *m, enum decl_kind k, const char *name,
		    span sp, struct node *node)
{
	if (!name)
		return;
	struct decl *d = new_decl(p, k, name, sp, node, m);
	d->pub = (node->flags & NF_PUB) != 0;
	struct decl *old = symtab_put(&m->items, d);
	if (old && !(node->kind == N_FN && node->op == TOK_KW_CORE))   /* cores_check names it */
		resolve_dup(name, sp, old->sp);
	if (node->kind == N_IDENT)
		node->decl = old ? old : d;
}

/* Names bound by a top-level const or static pattern. */
static void declare_pattern(struct program *p, struct module *m, enum decl_kind k,
			    struct node *item, struct node *x)
{
	if (!x)
		return;
	if (x->kind == N_IDENT && strcmp(x->name, "_") != 0) {
		struct decl *d = new_decl(p, k, x->name, x->sp, item, m);
		d->pub = (item->flags & NF_PUB) != 0;
		struct decl *old = symtab_put(&m->items, d);
		if (old)
			resolve_dup(x->name, x->sp, old->sp);
		x->decl = old ? old : d;
	} else if (x->kind == N_PAREN) {
		declare_pattern(p, m, k, item, x->a);
	} else if (x->kind == N_TUPLE || x->kind == N_ARRAY) {
		for (uint32_t i = 0; i < x->n; i++)
			declare_pattern(p, m, k, item, x->list[i]);
	}
}

static void declare_items(struct program *p, struct module *m, struct node *file)
{
	for (uint32_t i = 0; i < file->n; i++) {
		struct node *x = file->list[i];
		switch (x->kind) {
		case N_FN: declare(p, m, DK_FN, x->name, x->nsp, x); break;
		case N_STRUCT: declare(p, m, DK_STRUCT, x->name, x->nsp, x); break;
		case N_ENUM: declare(p, m, DK_ENUM, x->name, x->nsp, x); break;
		case N_TYPE_ALIAS: declare(p, m, DK_TYPE, x->name, x->nsp, x); break;
		case N_TRAIT: declare(p, m, DK_TRAIT, x->name, x->nsp, x); break;
		case N_REG: declare(p, m, DK_REG, x->name, x->nsp, x); break;
		case N_BINDING:
			declare_pattern(p, m, x->op == TOK_KW_CONST ? DK_CONST : DK_STATIC, x, x->a);
			break;
		case N_SHADER:
			if (x->aux.end > x->aux.start) {
				const char *text = diag_file(x->aux.file)->text + x->aux.start;
				x->name = intern(&p->names, text, x->aux.end - x->aux.start);
				declare(p, m, DK_SHADER, x->name, x->aux, x);
			}
			break;
		case N_OPAQUE: case N_PROGRAM:
			if (x->op != TOK_KW_CORE) {
				const char *text = diag_file(x->aux.file)->text + x->aux.start;
				x->name = intern(&p->names, text, x->aux.end - x->aux.start);
				declare(p, m, DK_PROGRAM, x->name, x->aux, x);
			}
			break;
		default:
			break;
		}
	}
}

/* ---- pass 1b: imports ---------------------------------------------------- */

static span path_span(struct node **segs, uint32_t n)
{
	span sp = segs[0]->sp;
	sp.end = segs[n - 1]->sp.end;
	return sp;
}

static void path_str(char *buf, size_t size, struct node **segs, uint32_t n)
{
	size_t len = 0;
	buf[0] = '\0';
	for (uint32_t i = 0; i < n && len < size; i++)
		len += (size_t)snprintf(buf + len, size - len, "%s%s", i ? "." : "", segs[i]->name);
}

struct pub_leaf {
	struct module *m;
	struct src_file *f;
	struct node **segs;
	uint32_t n;
	struct node *leaf;
	const char *name;
	int done;
	struct pub_leaf *next;
};

static int mod_pub_scanned(const struct module *m)
{
	for (uint32_t i = 0; i < m->nfiles; i++)
		if (!m->files[i].pub_scanned)
			return 0;
	return 1;
}

static int has_pending_pub(const struct pub_leaf *pending, const struct module *m, const char *name)
{
	for (const struct pub_leaf *pl = pending; pl; pl = pl->next)
		if (!pl->done && pl->m == m && pl->name == name)
			return 1;
	return 0;
}

static void resolve_pub_uses(struct program *p);

/* Binds one leaf of a use tree: the path segs[0..n), named alias or by its
 * last segment. When defer is set (inside resolve_pub_uses), returns 0 if
 * the target module has not yet resolved a pending `pub use` that may supply
 * the needed name. */
static int bind_leaf(struct program *p, struct module *m, struct src_file *f,
		     struct node **segs, uint32_t n, struct node *leaf, int is_pub,
		     int defer, const struct pub_leaf *pending)
{
	char path[512];
	const char *self = intern_cstr(&p->names, "self");
	int self_seg = n > 1 && segs[n - 1]->name == self;  /* use a.{self} */
	uint32_t want = n - (uint32_t)self_seg;

	/* The longest prefix that is a module; step through any pub-re-exported
	 * modules before looking up the final item. */
	struct module *target_mod = NULL;
	uint32_t k;
	for (k = want; k > 0; k--)
		if ((target_mod = find_module(p, segs, k)) != NULL)
			break;
	if (!defer && target_mod)
		resolve_pub_uses(p);
	struct decl *target = &p->error;
	int failed = 0;
	while (target_mod && k + 1 < want) {
		struct decl *mid = symtab_get(&target_mod->items, segs[k]->name);
		if (!mid) {
			if (defer && (!mod_pub_scanned(target_mod) ||
				      has_pending_pub(pending, target_mod, segs[k]->name)))
				return 0;
			break;
		}
		if (!mid->pub && (target_mod != m || is_pub))
			break;
		struct decl *real = mid;
		while (real->kind == DK_IMPORT && real->target)
			real = real->target;
		if (real->kind == DK_MODULE && real->mod) {
			segs[k - 1]->decl = &target_mod->self;
			segs[k]->decl = real;
			target_mod = real->mod;
			k++;
			if (!defer)
				resolve_pub_uses(p);
		} else if (real->kind == DK_ERROR) {
			failed = 1;
			break;
		} else {
			break;
		}
	}
	if (failed) {
		/* Error already reported on the re-export. */
	} else if (!target_mod || k + 1 < want) {
		if (target_mod && pending && has_pending_pub(pending, target_mod, segs[k]->name)) {
			error_at(segs[k]->sp, "cyclic 'pub use' of '%s'", segs[k]->name);
		} else {
			uint32_t shown = target_mod ? want - 1 : want;
			path_str(path, sizeof path, segs, shown);
			error_at(path_span(segs, shown), "cannot find module '%s' in the project "
				 "or the standard library", path);
		}
	} else if (k == want) {
		target = &target_mod->self;
		segs[k - 1]->decl = target;
	} else {
		struct node *item = segs[want - 1];
		segs[k - 1]->decl = &target_mod->self;
		target = symtab_get(&target_mod->items, item->name);
		if (!target) {
			if (defer && (!mod_pub_scanned(target_mod) ||
				      has_pending_pub(pending, target_mod, item->name)))
				return 0;
			if (pending && has_pending_pub(pending, target_mod, item->name))
				error_at(item->sp, "cyclic 'pub use' of '%s'", item->name);
			else
				error_at(item->sp, "module '%s' has no item '%s'", target_mod->name,
					 item->name);
			target = &p->error;
		} else {
			if (!target->pub && (target_mod != m || is_pub)) {
				error_at(item->sp, "'%s' is private to module '%s'; mark it 'pub' "
					 "to use it here", item->name, target_mod->name);
				note_at(target->sp, "'%s' is defined here", item->name);
			}
			while (target->kind == DK_IMPORT && target->target)
				target = target->target;
		}
		item->decl = target;
	}
	if (self_seg)
		segs[n - 1]->decl = target;

	const char *name = leaf->name ? leaf->name : segs[want - 1]->name;
	span sp = leaf->name ? leaf->nsp : segs[n - 1]->sp;
	struct decl *d = new_decl(p, DK_IMPORT, name, sp, leaf, m);
	d->pub = is_pub;
	d->target = target;
	struct decl *old = symtab_put(&f->imports, d);
	if (old) {
		error_at(sp, "'%s' is imported twice", name);
		note_at(old->sp, "'%s' is first imported here", name);
		return 1;
	}
	struct decl *item = symtab_get(&m->items, name);
	if (item) {
		if (is_pub && item->kind == DK_IMPORT) {
			resolve_dup(name, sp, item->sp);
		} else {
			error_at(sp, "'%s' is imported, but this module also defines '%s'", name,
				 name);
			note_at(item->sp, "'%s' is defined here", name);
		}
	} else if (is_pub) {
		symtab_put(&m->items, d);
	}
	return 1;
}

/* Walks a use tree; prefix holds the segments of enclosing trees. */
static void bind_tree(struct program *p, struct module *m, struct src_file *f,
		      struct node *t, struct node **prefix, uint32_t np)
{
	struct node *segs[64];
	if (np + t->n > 64 || t->n == 0)
		return;
	if (np)   /* no prefix at a file's top: memcpy takes no NULL */
		memcpy(segs, prefix, np * sizeof *segs);
	memcpy(segs + np, t->list, t->n * sizeof *segs);
	if (t->a) {
		for (uint32_t i = 0; i < t->a->n; i++)
			bind_tree(p, m, f, t->a->list[i], segs, np + t->n);
	} else {
		bind_leaf(p, m, f, segs, np + t->n, t, 0, 0, NULL);
	}
}

/* Collects leaves of a `pub use` tree onto the pending list so transitive
 * re-exports resolve in dependency order regardless of module load order. */
static void collect_pub_tree(struct program *p, struct module *m, struct src_file *f,
			     struct node *t, struct node **prefix, uint32_t np,
			     struct pub_leaf **head, struct pub_leaf **tail)
{
	struct node *segs[64];
	if (np + t->n > 64 || t->n == 0)
		return;
	if (np)
		memcpy(segs, prefix, np * sizeof *segs);
	memcpy(segs + np, t->list, t->n * sizeof *segs);
	uint32_t total = np + t->n;
	if (t->a) {
		for (uint32_t i = 0; i < t->a->n; i++)
			collect_pub_tree(p, m, f, t->a->list[i], segs, total, head, tail);
		return;
	}
	struct pub_leaf *pl = arena_alloc(&p->a, sizeof *pl);
	pl->m = m;
	pl->f = f;
	pl->segs = arena_alloc(&p->a, total * sizeof *pl->segs);
	memcpy(pl->segs, segs, total * sizeof *pl->segs);
	pl->n = total;
	pl->leaf = t;
	const char *self = intern_cstr(&p->names, "self");
	int self_seg = total > 1 && segs[total - 1]->name == self;
	uint32_t want = total - (uint32_t)self_seg;
	pl->name = t->name ? t->name : segs[want - 1]->name;
	if (*tail)
		(*tail)->next = pl;
	else
		*head = pl;
	*tail = pl;
}

/* Resolves `pub use` re-exports across all loaded modules to a fixed point
 * before non-pub imports look up items in those modules. */
static void resolve_pub_uses(struct program *p)
{
	struct pub_leaf *head = NULL, *tail = NULL;
	for (;;) {
		int progress = 0;
		for (uint32_t i = 0; i < p->nmods; i++) {
			struct module *m = p->mods[i];
			for (uint32_t j = 0; j < m->nfiles; j++) {
				struct src_file *f = &m->files[j];
				if (f->pub_scanned)
					continue;
				f->pub_scanned = 1;
				for (uint32_t k = 0; k < f->root->n; k++) {
					struct node *x = f->root->list[k];
					if (x->kind == N_USE && (x->flags & NF_PUB) && x->a)
						collect_pub_tree(p, m, f, x->a, NULL, 0, &head,
								 &tail);
				}
			}
		}
		uint32_t mods_before = p->nmods;
		for (struct pub_leaf *pl = head; pl; pl = pl->next) {
			if (pl->done)
				continue;
			if (bind_leaf(p, pl->m, pl->f, pl->segs, pl->n, pl->leaf, 1, 1, head)) {
				pl->done = 1;
				progress = 1;
			}
		}
		if (!progress && p->nmods == mods_before)
			break;
	}
	for (struct pub_leaf *pl = head; pl; pl = pl->next) {
		if (!pl->done) {
			bind_leaf(p, pl->m, pl->f, pl->segs, pl->n, pl->leaf, 1, 0, head);
			pl->done = 1;
		}
	}
}

static void bind_imports(struct program *p, struct module *m)
{
	resolve_pub_uses(p);
	for (uint32_t i = 0; i < m->nfiles; i++) {
		struct src_file *f = &m->files[i];
		for (uint32_t j = 0; j < f->root->n; j++) {
			struct node *x = f->root->list[j];
			if (x->kind == N_USE && !(x->flags & NF_PUB) && x->a)
				bind_tree(p, m, f, x->a, NULL, 0);
		}
	}
}

/* ---- program ------------------------------------------------------------- */

/* In a project (a gyr.toml with a src/ directory), src/ is the root
 * module: every .gyr file in it belongs to the program, not only the ones
 * named on the command line, since a module is a directory. Elsewhere (a
 * single file, a test directory of independent cases) the files named are
 * the whole root module. */
static int load_siblings(struct program *p, struct module *root, const char *const *files,
			 int nfiles)
{
	size_t rl = strlen(p->root);
	if (!p->toml || rl < 4 || strcmp(p->root + rl - 4, "src/") != 0)
		return 0;
	char *rdir = realpath(p->root, NULL);
	if (!rdir)
		return 0;
	char **named = calloc((size_t)nfiles + 1, sizeof *named);
	if (!named)
		abort();
	int inside = 0;
	for (int i = 0; i < nfiles; i++) {
		named[i] = realpath(files[i], NULL);
		const char *slash = named[i] ? strrchr(named[i], '/') : NULL;
		if (slash && (size_t)(slash - named[i]) == strlen(rdir) &&
		    !strncmp(named[i], rdir, strlen(rdir)))
			inside = 1;
	}
	int rc = 0;
	DIR *d = inside ? opendir(rdir) : NULL;
	char **sib = NULL;
	size_t ns = 0;
	struct dirent *e;
	while (d && (e = readdir(d)) != NULL) {
		size_t len = strlen(e->d_name);
		if (e->d_name[0] == '.' || len < 5 || strcmp(e->d_name + len - 4, ".gyr") != 0)
			continue;
		char *full = xstrcat3(rdir, "/", e->d_name);
		int seen = !is_file(full);
		for (int i = 0; i < nfiles && !seen; i++)
			seen = named[i] && !strcmp(named[i], full);
		if (seen) {
			free(full);
			continue;
		}
		sib = realloc(sib, (ns + 1) * sizeof *sib);
		if (!sib)
			abort();
		sib[ns++] = full;
	}
	if (d)
		closedir(d);
	if (ns)
		qsort(sib, ns, sizeof *sib, cmp_cstr);
	for (size_t i = 0; i < ns; i++) {
		int unreadable;
		struct node *file = rc ? NULL : load_file(p, sib[i], &unreadable);
		if (!rc && unreadable)
			rc = -1;
		if (file) {
			module_add_file(root, file);
			declare_items(p, root, file);
		}
		free(sib[i]);
	}
	free(sib);
	for (int i = 0; i < nfiles; i++)
		free(named[i]);
	free(named);
	free(rdir);
	return rc;
}

int program_load(struct program *p, const char *const *files, int nfiles, const char *std)
{
	return program_load_deps(p, files, nfiles, std, NULL);
}

int program_load_deps(struct program *p, const char *const *files, int nfiles, const char *std,
		      const struct deps_opts *dop)
{
	memset(p, 0, sizeof *p);
	intern_init(&p->names);
	p->error.kind = DK_ERROR;
	p->std = std;
	p->arch = dop && dop->arch ? dop->arch : NULL;
	add_builtins(p);
	if (nfiles == 0) {
		/* No program, only modules added with program_add_module() (gyr
		 * sim loads a device manifest this way): an empty root module in
		 * the current directory. */
		p->root = p->proj = "";
		new_module(p, intern_cstr(&p->names, "main"), NULL);
		return 0;
	}
	p->family = dop && dop->family ? dop->family : NULL;
	p->gpu_backend = dop && dop->gpu_backend ? dop->gpu_backend : NULL;
	p->c_target = dop ? dop->target : NULL;
	p->c_host = dop ? dop->host : NULL;
	p->wasm_scalar = dop && dop->wasm_scalar;
	p->c_locked = dop ? dop->locked : 0;
	find_root(p, files[0]);
	/* Dependencies before any use is bound (docs/deps.md §1). */
	if (dop && p->toml)
		p->dep_errors = deps_resolve(p, dop);

	struct module *root = new_module(p, intern_cstr(&p->names, "main"), NULL);
	for (int i = 0; i < nfiles; i++) {
		int unreadable;
		struct node *file = load_file(p, files[i], &unreadable);
		if (unreadable)
			return -1;
		if (!file)
			continue;
		module_add_file(root, file);
		declare_items(p, root, file);
	}
	if (load_siblings(p, root, files, nfiles) != 0)
		return -1;
	/* Binding imports loads modules, which appends to p->mods. A
	 * dependency that did not resolve would only make a cascade of
	 * missing modules. */
	for (uint32_t i = 0; i < p->nmods && !p->dep_errors; i++)
		bind_imports(p, p->mods[i]);
	return 0;
}

struct node *program_add_root_text(struct program *p, const char *name, const char *text,
				   size_t len)
{
	return program_add_text(p, p->mods[0], name, text, len);
}

struct node *program_add_text(struct program *p, struct module *m, const char *name,
			      const char *text, size_t len)
{
	int before = diag_error_count();
	uint32_t file = diag_add_file(name, text, len);
	uint32_t n;
	struct token *toks = lex(&p->a, file, &n);
	struct node *root = parse_file(&p->a, &p->names, file, toks, n);
	if (diag_error_count() != before)
		p->parse_errors++;
	module_add_file(m, root);
	declare_items(p, m, root);
	uint32_t first = p->nmods;
	struct src_file *f = &m->files[m->nfiles - 1];
	resolve_pub_uses(p);
	for (uint32_t j = 0; j < root->n; j++)
		if (root->list[j]->kind == N_USE && !(root->list[j]->flags & NF_PUB) &&
		    root->list[j]->a)
			bind_tree(p, m, f, root->list[j]->a, NULL, 0);
	for (uint32_t i = first; i < p->nmods; i++)
		bind_imports(p, p->mods[i]);
	return root;
}

struct module *program_add_module(struct program *p, const char *dotted)
{
	const char *names[64];
	char seg[256];
	uint32_t k = 0;
	for (const char *s = dotted; *s && k < 64;) {
		size_t n = strcspn(s, ".");
		if (n == 0 || n >= sizeof seg)
			return NULL;
		memcpy(seg, s, n);
		seg[n] = '\0';
		names[k++] = intern_cstr(&p->names, seg);
		s += n + (s[n] == '.');
	}
	uint32_t first = p->nmods;
	struct module *m = k ? find_module_named(p, names, k) : NULL;
	/* A newly loaded module may load others while its imports bind. */
	for (uint32_t i = first; i < p->nmods; i++)
		bind_imports(p, p->mods[i]);
	return m;
}

void program_free(struct program *p)
{
	for (uint32_t i = 0; i < p->nmods; i++) {
		struct module *m = p->mods[i];
		for (uint32_t j = 0; j < m->nfiles; j++)
			free(m->files[j].imports.slots);
		free(m->files);
		free(m->items.slots);
		free(m->dir);
	}
	free(p->mods);
	free(p->builtins.slots);
	intern_free(&p->names);
	arena_free(&p->a);
}
