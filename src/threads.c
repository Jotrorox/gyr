/* threads.c: #[thread] fns on a host, the front end's part (Phase 4 task
 * 76). The specification is docs/threads.md: what a thread fn is and how
 * it may look (§1); its program, its statics, the runtime and std.thread
 * are elsewhere (§2-§7). */

#include "threads.h"

#include "diag.h"
#include "host.h"
#include "types.h"

#include <string.h>

int threads_owner(const struct type *t)
{
	if (!t || t->kind != TY_STRUCT || !t->decl || !t->decl->mod || !t->decl->mod->std)
		return 0;
	const char *mod = t->decl->mod->name;
	if (!strncmp(mod, "std.", 4))
		mod += 4;
	return (!strcmp(mod, "mem") && !strcmp(t->name, "Buffer")) ||
	       (!strcmp(mod, "mem.region") && !strcmp(t->name, "Region"));
}

int threads_is_thread(const struct node *x)
{
	for (uint32_t i = 0; x && x->kind == N_FN && x->attrs && i < x->attrs->n; i++)
		if (x->attrs->list[i]->op == ATTR_THREAD + 1)
			return 1;
	return 0;
}

uint32_t threads_index(const struct program *p, const struct node *x)
{
	for (uint32_t k = 0; x && k < p->nthreads; k++)
		if (p->threads[k] == x)
			return k + 1;
	return 0;
}

int threads_gives_value(const struct node *x)
{
	const struct type *ft = x && x->decl ? x->decl->ty : NULL;
	const struct type *r = ft && ft->kind == TY_FN ? ft->a : NULL;
	return r && r->kind == TY_INT && r->bits == 64 && r->flags == INT_SIGNED;
}

/* Holds thread fn x to its form (§1). */
static int check_form(struct node *x)
{
	const struct type *ft = x->decl ? x->decl->ty : NULL;
	const struct type *r = ft && ft->kind == TY_FN ? ft->a : NULL;
	if (x->n) {
		error_at(x->nsp, "a #[thread] fn takes no parameters: what it works on comes through "
			 "qget (docs/stdlib.md)");
		return 1;
	}
	if (x->a && x->a->n) {
		error_at(x->nsp, "a #[thread] fn is not generic");
		return 1;
	}
	if (r && r->kind != TY_UNIT && r->kind != TY_NEVER && !threads_gives_value(x)) {
		char t[96];
		type_str(r, t, sizeof t);
		error_at(x->nsp, "a #[thread] fn gives nothing back (its end is the thread's), or an i64 "
			 "to thread.blocking; not %s (docs/stdlib.md)", t);
		return 1;
	}
	return 0;
}

int threads_check(struct program *p)
{
	int errors = 0;
	p->nthreads = 0;
	if (!p->host_mf)
		return 0;
	for (uint32_t i = 0; i < p->nmods; i++)
		for (uint32_t f = 0; f < p->mods[i]->nfiles; f++) {
			struct node *root = p->mods[i]->files[f].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				struct node *x = root->list[k];
				if (!threads_is_thread(x))
					continue;
				if (!p->host_mf->caps.threads) {
					if (!p->mods[i]->std) {
						error_at(x->nsp, "#[thread] needs threads, which host %s does not provide",
							 p->host_mf->name);
						errors++;
					}
					continue;
				}
				if (check_form(x)) {
					errors++;
					continue;
				}
				if (p->nthreads == THREADS_MAX_PROGS) {
					error_at(x->nsp, "the program has more than %d #[thread] fns "
						 "(THREADS_MAX_PROGS)", THREADS_MAX_PROGS);
					return errors + 1;
				}
				p->threads[p->nthreads++] = x;
			}
		}
	return errors;
}
