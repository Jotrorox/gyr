/* Accelerated traits (docs/accel.md §2): the resolution.
 *
 * A module of the standard library that holds an accelerated trait says
 * so, `pub const ACCEL: Str = "sha256"`, and marks the functions the
 * compiler resolves `#[accel]`: its software implementation. A part's
 * manifest lists its engines, `pub const ACCEL: [Accel] = [Accel { name:
 * "sha256", engine: "rp2350_sha256" }]`, and the engine is the module
 * hal.accel.rp2350_sha256, one file, whose #[accel] functions have the
 * names and signatures of the trait module's.
 *
 * accel_load runs before names are resolved, as modules_require does, and
 * reads both from the trees: for each trait the program loads it picks
 * the engine when the manifest lists one and gyr.toml's [accel] does not
 * say "software", and loads the engine's module. pass_reach (opt.c) then
 * makes every call of a trait module's #[accel] function reach the
 * engine's (accel_target), so the software one is never lowered unless
 * something else calls it. */

#include "accel.h"

#include "ast.h"
#include "diag.h"
#include "types.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The top-level binding NAME of module m (its initialiser), or NULL. */
static const struct node *binding(const struct module *m, const char *name)
{
	for (uint32_t f = 0; f < m->nfiles; f++) {
		const struct node *root = m->files[f].root;
		for (uint32_t k = 0; root && k < root->n; k++) {
			const struct node *x = root->list[k];
			if (x->kind == N_BINDING && x->a && x->a->name && !strcmp(x->a->name, name))
				return x->c;
		}
	}
	return NULL;
}

/* A string literal's text without its quotes, into buf. */
static int literal_text(const struct node *x, char *buf, size_t n)
{
	if (!x || x->kind != N_STRING)
		return 0;
	const struct source_file *sf = diag_file(x->sp.file);
	uint32_t a = x->sp.start + 1, b = x->sp.end ? x->sp.end - 1 : 0;
	if (b <= a || b > sf->len || b - a >= n)
		return 0;
	memcpy(buf, sf->text + a, b - a);
	buf[b - a] = '\0';
	return 1;
}

static const struct module *device_of(const struct program *p)
{
	for (uint32_t i = 0; i < p->nmods; i++)
		if (!strncmp(p->mods[i]->name, "hal.devices.", 12) && binding(p->mods[i], "DEVICE"))
			return p->mods[i];
	return NULL;
}

static const char *part_of(const struct program *p)
{
	const struct module *dev = device_of(p);
	return dev ? strrchr(dev->name, '.') + 1 : "part";
}

/* The kth entry of the manifest's ACCEL: its name and engine. */
static int listed(const struct program *p, uint32_t k, char *name, size_t nn, char *engine,
		  size_t ne)
{
	const struct module *dev = device_of(p);
	const struct node *list = dev ? binding(dev, "ACCEL") : NULL;
	if (!list || list->kind != N_ARRAY || k >= list->n)
		return 0;
	const struct node *e = list->list[k];
	name[0] = engine[0] = 0;
	for (uint32_t f = 0; e->kind == N_STRUCT_LIT && f < e->n; f++) {
		const struct node *fi = e->list[f];
		if (fi->kind != N_FIELD_INIT || !fi->name)
			continue;
		if (!strcmp(fi->name, "name"))
			literal_text(fi->a, name, nn);
		else if (!strcmp(fi->name, "engine"))
			literal_text(fi->a, engine, ne);
	}
	return 1;
}

int accel_listed(const struct program *p, uint32_t k, char *buf, size_t n)
{
	char engine[ACCEL_NAME];
	return listed(p, k, buf, n, engine, sizeof engine);
}

int accel_engine(const struct program *p, const char *name, char *buf, size_t n)
{
	char nm[ACCEL_NAME];
	for (uint32_t k = 0; listed(p, k, nm, sizeof nm, buf, n); k++)
		if (!strcmp(nm, name) && buf[0])
			return 1;
	buf[0] = 0;
	return 0;
}

/* [accel] of gyr.toml: its keys and what each says, ACCEL_SOFT for
 * "software", ACCEL_HARD for "hardware" (anything else is an error), and
 * the line of each for the warning about a key no trait takes. */
#define ACCEL_KEYS 16
struct accel_toml {
	char key[ACCEL_KEYS][ACCEL_NAME];
	uint8_t cfg[ACCEL_KEYS], used[ACCEL_KEYS];
	int line[ACCEL_KEYS];
	uint32_t n;
	char path[1100];
};

static int read_toml(const struct program *p, struct accel_toml *t)
{
	int errors = 0;
	t->n = 0;
	if (!p->toml)
		return 0;
	snprintf(t->path, sizeof t->path, "%sgyr.toml", p->proj ? p->proj : "");
	FILE *f = fopen(t->path, "r");
	if (!f)
		return 0;
	char line[512];
	int in = 0, lineno = 0;
	while (fgets(line, sizeof line, f)) {
		char *s = line;
		lineno++;
		while (*s == ' ' || *s == '\t')
			s++;
		if (*s == '[') {
			in = !strncmp(s, "[accel]", 7);
			continue;
		}
		if (!in || *s == '#' || *s == '\n' || *s == '\r' || !*s)
			continue;
		size_t k = strcspn(s, " \t=");
		char *v = s + k;
		while (*v == ' ' || *v == '\t')
			v++;
		if (*v++ != '=' || k == 0 || k >= ACCEL_NAME)
			continue;
		while (*v == ' ' || *v == '\t')
			v++;
		int cfg = !strncmp(v, "\"software\"", 10) ? ACCEL_SOFT
			: !strncmp(v, "\"hardware\"", 10) ? ACCEL_HARD : ACCEL_AUTO;
		if (cfg == ACCEL_AUTO) {
			v[strcspn(v, "\r\n")] = 0;
			error_plain("%s:%d: [accel] %.*s must be \"software\" or \"hardware\", not %s",
				    t->path, lineno, (int)k, s, v);
			errors++;
			continue;
		}
		if (t->n == ACCEL_KEYS) {
			error_plain("%s:%d: [accel] has more than %d keys (ACCEL_KEYS)", t->path, lineno,
				    ACCEL_KEYS);
			errors++;
			break;
		}
		memcpy(t->key[t->n], s, k);
		t->key[t->n][k] = 0;
		t->cfg[t->n] = (uint8_t)cfg;
		t->used[t->n] = 0;
		t->line[t->n++] = lineno;
	}
	fclose(f);
	return errors;
}

/* What [accel] says of NAME: ACCEL_AUTO when it does not name it. */
static int toml_accel(struct accel_toml *t, const char *name)
{
	for (uint32_t i = 0; i < t->n; i++)
		if (!strcmp(t->key[i], name)) {
			t->used[i] = 1;
			return t->cfg[i];
		}
	return ACCEL_AUTO;
}

int accel_load(struct program *p)
{
	p->naccel = 0;
	if (!device_of(p))
		return 0;
	static struct accel_toml toml;   /* one load at a time; too big for the stack */
	int errors = read_toml(p, &toml);
	/* loading an engine appends modules, which may hold a trait in turn */
	for (uint32_t i = 0; i < p->nmods; i++) {
		struct module *m = p->mods[i];
		char name[ACCEL_NAME], engine[ACCEL_NAME], dotted[ACCEL_NAME + 16];
		if (!m->std || !literal_text(binding(m, "ACCEL"), name, sizeof name))
			continue;
		if (p->naccel == ACCEL_MAX) {
			error_plain("the program uses more than %d accelerated traits (ACCEL_MAX)",
				    ACCEL_MAX);
			return errors + 1;
		}
		struct accel_choice *a = &p->accel[p->naccel++];
		memset(a, 0, sizeof *a);
		a->name = intern_cstr(&p->names, name);
		a->soft = m;
		accel_engine(p, name, engine, sizeof engine);
		a->engine = intern_cstr(&p->names, engine);
		a->cfg = (uint8_t)toml_accel(&toml, name);
		if (a->cfg == ACCEL_HARD && !engine[0]) {
			error_plain("gyr.toml: [accel] %s = \"hardware\", and the %s has no %s engine (its "
				    "manifest's ACCEL, docs/concept.md)", name, part_of(p), name);
			errors++;
		}
		if (!engine[0] || a->cfg == ACCEL_SOFT)
			continue;
		snprintf(dotted, sizeof dotted, "hal.accel.%s", engine);
		a->hard = program_add_module(p, dotted);
		if (!a->hard) {
			error_plain("the %s's manifest lists the engine '%s' for %s, and hal/accel/%s.gyr is "
				    "not a file of the standard library", part_of(p), engine, name, engine);
			errors++;
		}
	}
	/* a key no trait of the program takes: most likely a typo, which
	 * would leave the engine in use */
	for (uint32_t i = 0; i < toml.n; i++)
		if (!toml.used[i])
			warning_plain("%s:%d: [accel] %s names no accelerated trait the program uses "
				      "(docs/concept.md)", toml.path, toml.line[i], toml.key[i]);
	return errors;
}

static int is_accel_fn(const struct decl *d)
{
	if (!d || d->kind != DK_FN || !d->node || d->node->kind != N_FN)
		return 0;
	const struct node *as = d->node->attrs;
	for (uint32_t i = 0; as && i < as->n; i++)
		if (as->list[i]->op == ATTR_ACCEL + 1)
			return 1;
	return 0;
}

struct decl *accel_target(const struct program *p, const struct decl *fn)
{
	if (!p->naccel || !fn || !fn->mod || !fn->mod->std)
		return NULL;
	for (uint32_t i = 0; i < p->naccel; i++) {
		const struct accel_choice *a = &p->accel[i];
		if (a->soft != fn->mod || !a->hard || !is_accel_fn(fn))
			continue;
		struct decl *t = symtab_get(&a->hard->items, fn->name);
		return is_accel_fn(t) ? t : NULL;
	}
	return NULL;
}

/* Find references for all selected engines in one walk. A reference
 * from the engine itself does not make the program claim it. */
static void find_calls(const struct program *p, const struct module *from,
		       const struct node *x, int depth, uint8_t *called)
{
	if (!x || depth > 400)
		return;
	if (x->kind == N_IDENT || x->kind == N_MEMBER) {
		const struct decl *d = x->decl;
		while (d && d->kind == DK_IMPORT)
			d = d->target;
		if (is_accel_fn(d))
			for (uint32_t i = 0; i < p->naccel; i++) {
				const struct accel_choice *a = &p->accel[i];
				if (a->soft == d->mod && a->hard && a->hard != from)
					called[i] = 1;
			}
	}
	find_calls(p, from, x->a, depth + 1, called);
	find_calls(p, from, x->b, depth + 1, called);
	find_calls(p, from, x->c, depth + 1, called);
	find_calls(p, from, x->d, depth + 1, called);
	for (uint32_t i = 0; i < x->n; i++)
		find_calls(p, from, x->list[i], depth + 1, called);
}

void accel_find_calls(const struct program *p, uint8_t called[ACCEL_MAX])
{
	memset(called, 0, ACCEL_MAX);
	for (uint32_t m = 0; m < p->nmods; m++) {
		uint32_t i = 0;
		while (i < p->naccel && (!p->accel[i].hard || called[i]))
			i++;
		if (i == p->naccel)
			break;
		const struct module *mod = p->mods[m];
		for (uint32_t f = 0; f < mod->nfiles; f++)
			find_calls(p, mod, mod->files[f].root, 0, called);
	}
}

int accel_check(struct program *p)
{
	int errors = 0;
	for (uint32_t i = 0; i < p->naccel; i++) {
		const struct accel_choice *a = &p->accel[i];
		uint32_t n = 0;
		for (uint32_t f = 0; a->hard && f < a->hard->nfiles; f++) {
			const struct node *root = a->hard->files[f].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				const struct node *x = root->list[k];
				if (x->kind != N_FN || !x->decl || !is_accel_fn(x->decl))
					continue;
				n++;
				struct decl *s = symtab_get(&a->soft->items, x->decl->name);
				if (!is_accel_fn(s)) {
					error_at(x->nsp, "'%s' is #[accel], and %s, the module of %s, has no "
						 "#[accel] fn of that name for it to stand in for", x->name,
						 a->soft->name, a->name);
					errors++;
				} else if (s->ty != x->decl->ty) {
					char t1[256], t2[256];
					error_at(x->nsp, "the engine's '%s' is %s, and %s's is %s: an engine keeps "
						 "the signature of the function it stands in for", x->name,
						 type_str(x->decl->ty, t1, sizeof t1), a->soft->name,
						 type_str(s->ty, t2, sizeof t2));
					note_at(s->node->nsp, "the software '%s' is here", x->name);
					errors++;
				}
			}
		}
		if (a->hard && !n) {
			error_plain("%s, the %s's engine for %s, has no #[accel] fn", a->hard->name,
				    part_of(p), a->name);
			errors++;
		}
	}
	return errors;
}

int accel_has(const struct program *p, const struct decl *d)
{
	char name[ACCEL_NAME], engine[ACCEL_NAME];
	if (!d || d->kind != DK_TRAIT || !d->mod ||
	    !literal_text(binding(d->mod, "ACCEL"), name, sizeof name))
		return -1;
	return accel_engine(p, name, engine, sizeof engine);
}

void accel_why(const struct program *p, const struct accel_choice *a, char *buf, size_t n)
{
	const char *part = part_of(p);
	if (a->hard)
		snprintf(buf, n, "the %s's manifest lists the engine %s", part, a->engine);
	else if (a->cfg == ACCEL_SOFT && a->engine[0])
		snprintf(buf, n, "[accel] %s = \"software\" in gyr.toml; the %s has the engine %s",
			 a->name, part, a->engine);
	else
		snprintf(buf, n, "the %s has no %s engine", part, a->name);
}
