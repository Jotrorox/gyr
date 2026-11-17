/* power.c: sleep that resets, the front end's and the image's side (Phase
 * 3 task 59). The specification is docs/power.md: a reset-on-wake sleep
 * typed never (§2), the kept statics (§4) and the warning for a static
 * such a sleep forgets (§5). */

#include "power.h"

#include "diag.h"
#include "intern.h"
#include "ir.h"
#include "manifest.h"
#include "resolve.h"
#include "types.h"

#include <string.h>

#define POWER_MAX_WRITES 64       /* the warning names at most this many statics */

/* The device module: the one hal.devices.NAME loaded, or NULL. */
static struct module *device_mod(const struct program *p)
{
	struct module *dev = NULL;
	uint32_t n = 0;
	for (uint32_t i = 0; i < p->nmods; i++)
		if (p->mods[i]->name && !strncmp(p->mods[i]->name, "hal.devices.", 12)) {
			dev = p->mods[i];
			n++;
		}
	return n == 1 ? dev : NULL;
}

static struct node *unparen(struct node *x)
{
	while (x && x->kind == N_PAREN)
		x = x->a;
	return x;
}

/* A string literal's text without its quotes (no escapes: POWER's mode
 * names are identifiers). */
static int lit_is(const struct node *x, const char *want)
{
	if (!x || x->kind != N_STRING)
		return 0;
	const struct source_file *f = diag_file(x->sp.file);
	if (!f || x->sp.end < x->sp.start + 2)
		return 0;
	size_t n = x->sp.end - x->sp.start - 2;
	return strlen(want) == n && !strncmp(f->text + x->sp.start + 1, want, n);
}

static struct node *field_of(struct node *lit, const char *name)
{
	for (uint32_t i = 0; lit && i < lit->n; i++)
		if (lit->list[i]->kind == N_FIELD_INIT && lit->list[i]->name && !strcmp(lit->list[i]->name, name))
			return lit->list[i]->a;
	return NULL;
}

int power_mode_resets(struct program *p, const char *mode)
{
	struct module *m = device_mod(p);
	if (!m || !mode)
		return 0;
	struct decl *d = symtab_get(&m->items, intern_cstr(&p->names, "POWER"));
	struct node *a = d && d->kind == DK_CONST && d->node ? unparen(d->node->c) : NULL;
	if (!a || a->kind != N_ARRAY)
		return 0;
	for (uint32_t i = 0; i < a->n; i++) {
		struct node *row = a->list[i];
		if (row->kind != N_STRUCT_LIT || !lit_is(field_of(row, "mode"), mode))
			continue;
		struct node *r = unparen(field_of(row, "reset_on_wake"));
		return r && r->kind == N_BOOL && r->op == TOK_KW_TRUE;
	}
	return 0;
}

static struct node *fn_attr(struct node *fn, int kind)
{
	for (uint32_t i = 0; fn && fn->attrs && i < fn->attrs->n; i++)
		if (fn->attrs->list[i]->op == kind + 1)
			return fn->attrs->list[i];
	return NULL;
}

/* The call's argument for parameter k of fn (positional or named). */
static struct node *arg_of(const struct node *call, const struct node *fn, uint32_t k)
{
	const char *pname = fn->list[k]->name;
	uint32_t pos = 0;
	for (uint32_t i = 0; i < call->n; i++) {
		struct node *a = call->list[i];
		if (a->kind == N_NAMED_ARG) {
			if (a->name == pname)
				return a->a;
		} else if (pos++ == k) {
			return a;
		}
	}
	return NULL;
}

const char *power_call_resets(struct program *p, const struct node *call)
{
	struct node *callee = call ? unparen(call->a) : NULL;
	struct decl *fd = callee && (callee->kind == N_IDENT || callee->kind == N_MEMBER) ? callee->decl : NULL;
	struct node *a = fd && fd->kind == DK_FN && fd->node ? fn_attr(fd->node, ATTR_WAKE) : NULL;
	if (!a || a->n != 2)
		return NULL;
	struct node *mn = unparen(a->list[0]), *fn = fd->node;
	if (!mn || mn->kind != N_IDENT)
		return NULL;
	uint32_t km = 0;
	while (km < fn->n && fn->list[km]->name != mn->name)
		km++;
	if (km == fn->n)
		return NULL;
	struct node *arg = unparen(arg_of(call, fn, km));
	/* Mode.DeepSleep: a variant of the manifest's enum Mode, by name */
	if (!arg || arg->kind != N_MEMBER || !arg->name || !arg->a || arg->a->kind != N_IDENT ||
	    !arg->a->decl || arg->a->decl->kind != DK_ENUM)
		return NULL;
	return power_mode_resets(p, arg->name) ? arg->name : NULL;
}

int power_region_name(const char *space)
{
	return space && strcmp(space, "flash") && strcmp(space, "ram") && strcmp(space, "eeprom") &&
	       strcmp(space, "mapped");
}

static int shared_decl(const struct decl *d)
{
	const struct node *x = d->node;
	return x && ((x->flags & NF_SHARED) || (x->b && x->b->kind == N_TY_SHARED));
}

/* The region index of the statics' own region (the one holding
 * DEVICE.sram), or -1. */
static int sram_region(const struct manifest *m)
{
	for (uint32_t k = 0; m && k < m->nregions; k++)
		if (m->sram.size && m->regions[k].start <= m->sram.start &&
		    m->sram.start < m->regions[k].start + m->regions[k].size)
			return (int)k;
	return -1;
}

int power_static_region(const struct program *p, const struct decl *d)
{
	const struct manifest *m = p->manifest;
	if (!m || !d || d->kind != DK_STATIC || !d->node)
		return 0;
	const char *want = d->node->d ? d->node->d->name : NULL;
	int own = sram_region(m), k = -1;
	if (want && power_region_name(want)) {
		for (uint32_t i = 0; i < m->nregions && k < 0; i++)
			if (!strcmp(m->regions[i].name, want))
				k = (int)i;
	} else if (!want && shared_decl(d) && own >= 0 && !m->regions[own].shared && p->ncores) {
		/* a shared static without `in`: the first region SHARED names
		 * (docs/cores.md §3: "chosen by the compiler from the manifest") */
		for (uint32_t i = 0; i < m->nregions && k < 0; i++)
			if (m->regions[i].shared && m->regions[i].write)
				k = (int)i;
	}
	return k < 0 || k == own ? 0 : 1 + k;
}

/* ---- the check and the warning (§4, §5) --------------------------------- */

struct pw {
	struct program *p;
	const struct manifest *m;
	struct node *sleep;          /* the first reset-on-wake sleep of the program's own code */
	const char *mode;
	struct decl *seen[POWER_MAX_WRITES];
	uint32_t nseen;
};

static void find_sleep(struct pw *w, struct node *x, int depth)
{
	if (!x || w->sleep || depth > 400)
		return;
	if (x->kind == N_CALL) {
		const char *mode = power_call_resets(w->p, x);
		if (mode) {
			w->sleep = x;
			w->mode = mode;
			return;
		}
	}
	find_sleep(w, x->a, depth + 1);
	find_sleep(w, x->b, depth + 1);
	find_sleep(w, x->c, depth + 1);
	find_sleep(w, x->d, depth + 1);
	for (uint32_t i = 0; i < x->n; i++)
		find_sleep(w, x->list[i], depth + 1);
}

/* The static a place's root is (a field or an element of one). */
static struct decl *static_root(struct node *x)
{
	x = unparen(x);
	while (x && (x->kind == N_MEMBER || x->kind == N_INDEX) && !(x->kind == N_MEMBER && x->decl))
		x = unparen(x->a);
	if (x && (x->kind == N_IDENT || x->kind == N_MEMBER) && x->decl && x->decl->kind == DK_STATIC)
		return x->decl;
	return NULL;
}

/* Is the static kept by the reset-on-wake mode (in a kept region)? */
static int kept(const struct pw *w, const struct decl *d)
{
	int k = power_static_region(w->p, d);
	return k && w->m->regions[k - 1].kept;
}

static void kept_list(const struct manifest *m, char *buf, size_t n)
{
	buf[0] = 0;
	uint32_t c = 0, total = 0;
	for (uint32_t k = 0; k < m->nregions; k++)
		total += m->regions[k].kept;
	for (uint32_t k = 0; k < m->nregions; k++)
		if (m->regions[k].kept) {
			c++;
			snprintf(buf + strlen(buf), n - strlen(buf), "%s%s", c == 1 ? "" : c == total ? " and " : ", ",
				 m->regions[k].name);
		}
	if (!c)
		snprintf(buf, n, "nothing");
}

static void written(struct pw *w, struct node *place, span sp)
{
	struct decl *d = static_root(place);
	if (!d || !d->mut || !d->mod || d->mod->std || kept(w, d))
		return;
	for (uint32_t i = 0; i < w->nseen; i++)
		if (w->seen[i] == d)
			return;
	if (w->nseen == POWER_MAX_WRITES)
		return;
	w->seen[w->nseen++] = d;
	char keeps[160], first[64] = "";
	kept_list(w->m, keeps, sizeof keeps);
	for (uint32_t k = 0; k < w->m->nregions && !first[0]; k++)
		if (w->m->regions[k].kept)
			snprintf(first, sizeof first, "%s", w->m->regions[k].name);
	warning_at(sp, "'%s' is written here, and power.sleep(Mode.%s, …) resets the %s on waking, which "
		   "keeps only %s: at the next boot '%s' starts again from its initial value; to keep it, "
		   "declare it in %s (docs/power.md §5)", d->name, w->mode, w->m->name, keeps, d->name,
		   first[0] ? first : "a kept region");
	note_at(w->sleep->sp, "the sleep that resets is here");
}

static void find_writes(struct pw *w, struct node *x, int depth)
{
	if (!x || depth > 400)
		return;
	if (x->kind == N_ASSIGN)
		written(w, x->a, x->sp);
	else if (x->kind == N_UNARY && (x->flags & NF_MUT) && x->op == TOK_AMP)
		written(w, x->a, x->sp);
	if (x->kind == N_BINDING && (x->op == TOK_KW_STATIC || x->op == TOK_KW_CONST))
		return;   /* an initialiser runs at no time the sleep can forget */
	find_writes(w, x->a, depth + 1);
	find_writes(w, x->b, depth + 1);
	find_writes(w, x->c, depth + 1);
	find_writes(w, x->d, depth + 1);
	for (uint32_t i = 0; i < x->n; i++)
		find_writes(w, x->list[i], depth + 1);
}

/* `in R` of each static: a region of MEMORY the statics may live in, the
 * statics' own or a kept one. */
static int check_regions(struct program *p)
{
	const struct manifest *m = p->manifest;
	int errors = 0, own = sram_region(m);
	for (uint32_t i = 0; i < p->nmods; i++)
		for (uint32_t f = 0; f < p->mods[i]->nfiles; f++) {
			struct node *root = p->mods[i]->files[f].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				struct node *x = root->list[k];
				if (x->kind != N_BINDING || x->op != TOK_KW_STATIC || !x->d || !x->decl ||
				    !power_region_name(x->d->name) || shared_decl(x->decl))
					continue;   /* a shared static's `in`: cores_check (docs/cores.md §3) */
				const char *want = x->d->name;
				int r = -1;
				for (uint32_t g = 0; m && g < m->nregions && r < 0; g++)
					if (!strcmp(m->regions[g].name, want))
						r = (int)g;
				if (r < 0) {
					if (m && m->nregions)
						error_at(x->d->sp, "'%s' is in %s, which is no region of the %s's MEMORY "
							 "(a static's `in` names flash, ram, eeprom, mapped or a region)",
							 x->decl->name, want, m->name);
					else
						error_at(x->d->sp, "unknown memory space '%s'; expected flash, ram, eeprom "
							 "or mapped", want);
					errors++;
				} else if (r != own && (!m->regions[r].write || !m->regions[r].kept)) {
					char keeps[160];
					kept_list(m, keeps, sizeof keeps);
					error_at(x->d->sp, "'%s' is in %s; a static lives in the region of the %s's "
						 "statics (%s) or in one a reset-on-wake sleep keeps (%s; docs/power.md §4)",
						 x->decl->name, want, m->name, own >= 0 ? m->regions[own].name : "SRAM",
						 keeps);
					errors++;
				}
			}
		}
	return errors;
}

int power_check(struct program *p)
{
	int errors = check_regions(p);
	if (errors || !p->manifest)
		return errors;
	struct pw w;
	memset(&w, 0, sizeof w);
	w.p = p;
	w.m = p->manifest;
	/* the program's own code: the modules that are not the standard library's */
	for (uint32_t i = 0; i < p->nmods && !w.sleep; i++) {
		if (p->mods[i]->std)
			continue;
		for (uint32_t f = 0; f < p->mods[i]->nfiles; f++)
			find_sleep(&w, p->mods[i]->files[f].root, 0);
	}
	if (!w.sleep)
		return 0;
	for (uint32_t i = 0; i < p->nmods; i++) {
		if (p->mods[i]->std)
			continue;
		for (uint32_t f = 0; f < p->mods[i]->nfiles; f++) {
			struct node *root = p->mods[i]->files[f].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				struct node *x = root->list[k];
				/* a loaded core's block runs on through the sleep (docs/power.md §5) */
				if (x->kind == N_FN && x->op == TOK_KW_CORE && p->manifest && x->name &&
				    !strncmp(x->name, "core.", 5)) {
					int c = manifest_core_named(p->manifest, x->name + 5);
					if (c > 0 && p->manifest->cores[c].loaded_by >= 0)
						continue;
				}
				if (x->kind == N_FN)
					find_writes(&w, x->c, 0);
			}
		}
	}
	return 0;
}

/* ---- the kept statics' addresses (§4) ------------------------------------- */

uint32_t power_place(struct program *p, struct ir_program *ir, struct ir_program *lp, int lp_region)
{
	const struct manifest *m = p->manifest;
	uint32_t top[64] = {0}, low = 0;
	if (!m || !ir)
		return 0;
	for (uint32_t k = 0; k < m->nregions && k < 64; k++)
		top[k] = m->regions[k].start + m->regions[k].size;
	for (uint32_t i = 0; i < ir->nstatics; i++) {
		struct ir_static *s = ir->statics[i];
		if (!s->region || s->region > m->nregions || s->region > 64 || !s->ty)
			continue;
		uint32_t k = s->region - 1, al = s->ty->align > 4 ? s->ty->align : 4;
		uint32_t at = (top[k] - s->ty->size) & ~(al - 1);
		if (at < m->regions[k].start || top[k] - m->regions[k].start < s->ty->size) {
			error_at(s->sp, "the statics placed in %s do not fit its %u bytes", m->regions[k].name,
				 m->regions[k].size);
			return 0;
		}
		s->addr = at;
		top[k] = at;
		for (uint32_t j = 0; lp && j < lp->nstatics; j++)
			if (lp->statics[j]->decl && lp->statics[j]->decl == s->decl) {
				lp->statics[j]->addr = at;
				lp->statics[j]->ext = 1;
			}
	}
	if (lp_region >= 0 && lp_region < 64 && top[lp_region] != m->regions[lp_region].start + m->regions[lp_region].size)
		low = top[lp_region];
	return low;
}
