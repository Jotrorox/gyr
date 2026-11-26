/* Core blocks as separate programs, the front end's part: the core
 * blocks, shared statics, flatness, and the SIO FIFOs' users; the rules
 * are docs/cores.md. The statics rule itself walks the call graph and is
 * calls.c's (docs/calls.md §7). Every walk here is over a type, bounded
 * by CORES_MAX_DEPTH. */

#include "cores.h"
#include "calls.h"
#include "manifest.h"
#include "types.h"

#include <stdio.h>
#include <inttypes.h>
#include <string.h>

#define CORES_MAX_DEPTH 32     /* nesting of a type the flatness walk follows */
#define CORES_PATH 160         /* a field path as text */

static int is_core_block(const struct node *x)
{
	return x && x->kind == N_FN && x->op == TOK_KW_CORE;
}

static const char *core_text(const struct node *x, char *buf, size_t n)
{
	const char *src = diag_file(x->aux.file)->text;
	snprintf(buf, n, "%.*s", (int)(x->aux.end - x->aux.start), src + x->aux.start);
	return buf;
}

/* ---- §1 the blocks -------------------------------------------------------- */

/* The item form's items (§1): one async fn main(), and #[isr] fns. */
static int check_items(const struct node *x, const char *name)
{
	int errors = 0;
	const struct node *main = NULL;
	for (uint32_t i = 0; i < x->n; i++) {
		const struct node *it = x->list[i];
		int isr = 0;
		for (uint32_t k = 0; it->kind == N_FN && it->attrs && k < it->attrs->n; k++)
			isr |= it->attrs->list[k]->op == ATTR_ISR + 1;
		if (it->kind == N_FN && it->name && !strcmp(it->name, "main")) {
			if (main) {
				error_at(it->nsp, "core %s has two fn main; its program starts at one", name);
				errors++;
			} else if (!(it->flags & NF_ASYNC) || it->n || it->a || it->attrs ||
				   (it->flags & NF_PUB) ||
				   (it->b && (it->b->kind != N_IDENT || !it->b->name || strcmp(it->b->name, "never")))) {
				error_at(it->nsp, "a core block's items start its program at async fn main(), "
					 "with no parameters or attributes, giving nothing or never: the core runs an executor of "
					 "its own (docs/cores.md §1)");
				errors++;
			}
			main = it;
		} else if (it->kind != N_FN || !isr || (it->flags & (NF_ASYNC | NF_PUB))) {
			error_at(it->kind == N_FN || it->nsp.end ? it->nsp : it->sp, "core %s { … } holds "
				 "its async fn main and the #[isr] fns its core takes; everything else goes at "
				 "the top level, where every program reaches it (docs/cores.md §1)", name);
			errors++;
		}
	}
	if (x->n && !main) {
		error_at(x->nsp, "core %s { … } with items starts its program at async fn main(), and "
			 "has none (docs/cores.md §1)", name);
		errors++;
	}
	return errors;
}

static int find_blocks(struct program *p)
{
	int errors = 0;
	const struct manifest *m = p->manifest;
	memset(p->cores, 0, sizeof p->cores);
	p->ncores = 0;
	for (uint32_t i = 0; i < p->nmods; i++) {
		struct module *mod = p->mods[i];
		for (uint32_t f = 0; f < mod->nfiles; f++) {
			struct node *root = mod->files[f].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				struct node *x = root->list[k];
				char name[64];
				if (!is_core_block(x))
					continue;
				core_text(x, name, sizeof name);
				errors += check_items(x, name);
				if (i != 0) {
					error_at(x->nsp, "core %s { … } is in module %s; a core block is an item "
						 "of the program's root module", name, mod->name);
					errors++;
					continue;
				}
				if (x->attrs || (x->flags & NF_PUB)) {
					error_at(x->nsp, "a core block takes no attributes and is not pub");
					errors++;
				}
				const char *s = name;
				uint32_t n = 0;
				int num = *s >= '0' && *s <= '9';
				while (num && *s >= '0' && *s <= '9' && n < 1000)
					n = n * 10 + (uint32_t)(*s++ - '0');
				/* a part that names its cores (CORES, docs/manifest.md §25):
				 * the block's name is one of them */
				int named = m && m->ncores ? manifest_core_named(m, name) : -1;
				if (m && m->ncores && m->caps.cores >= 2) {
					if (named < 0) {
						char all[96] = "";
						size_t at = 0;
						for (uint32_t q = 0; q < m->ncores && at < sizeof all; q++)
							at += (size_t)snprintf(all + at, sizeof all - at, "%s%s",
									       q ? q + 1 == m->ncores ? " and " : ", " : "",
									       m->cores[q].name);
						error_at(x->nsp, "core %s: the %s's cores are named, %s (its manifest's "
							 "CORES)", name, m->name, all);
						errors++;
						continue;
					}
					num = 1;
					n = (uint32_t)named;
				}
				if (m && m->caps.present && m->caps.cores < 2) {
					error_at(x->nsp, "core %s { … } needs a part with more than one core, and "
						 "the %s has one (CAPS.cores = %u)", name, m->name, m->caps.cores);
					errors++;
				} else if (!num) {
					error_at(x->nsp, "core %s: the %s's cores are numbered, 0 to %u (CAPS.cores "
						 "= %u)", name, m ? m->name : "part's", m ? m->caps.cores - 1u : 1u,
						 m ? m->caps.cores : 2u);
					errors++;
				} else if (n == 0) {
					error_at(x->nsp, "core %s runs the program outside every core block (fn "
						 "main); a core block names another core", name);
					errors++;
				} else if ((m && m->caps.present && n >= m->caps.cores) ||
					   n >= sizeof p->cores / sizeof *p->cores) {
					error_at(x->nsp, "there is no core %s: the %s has %u cores (CAPS.cores), "
						 "numbered 0 to %u", name, m ? m->name : "part",
						 m ? m->caps.cores : 4u, m ? m->caps.cores - 1u : 3u);
					errors++;
				} else if (p->test_image) {
					error_at(x->nsp, "mote test runs one program, core 0's: a test file has no core "
						 "block (test a core's functions from a #[test] fn; docs/cores.md §9)");
					errors++;
				} else if (p->cores[n]) {
					error_at(x->nsp, "core %s has two blocks; a core runs one program, its "
						 "block's statements", name);
					note_at(p->cores[n]->nsp, "the first block of core %s", name);
					errors++;
				} else if (m && m->cortex.present && (m->cortex.nstacks <= n ||
								      !m->cortex.launch[0])) {
					error_at(x->nsp, "the %s's manifest gives core %s no %s (CORTEX.%s, "
						 "docs/manifest.md §16)", m->name, name,
						 m->cortex.nstacks <= n ? "stack" : "start method",
						 m->cortex.nstacks <= n ? "stacks" : "launch");
					errors++;
				} else if (m && m->riscv.present && !m->ncores && (!m->rvlaunch.method ||
								     m->rvlaunch.nstacks <= n)) {
					/* a RISC-V part's are LAUNCH's (docs/manifest.md §24.10) */
					error_at(x->nsp, "the %s's manifest gives core %s no %s (LAUNCH, "
						 "docs/manifest.md §24.10)", m->name, name,
						 !m->rvlaunch.method ? "start method" : "stack");
					errors++;
				} else {
					p->cores[n] = x;
					p->ncores++;
				}
			}
		}
	}
	/* The start method's hook (docs/cores.md §6). */
	if (p->ncores && m && (m->cortex.present || (m->riscv.present && m->rvlaunch.method)) && m->mod) {
		struct decl *d = symtab_get(&m->mod->items, intern_cstr(&p->names, "core_launch"));
		if (!d || d->kind != DK_FN || !d->node || d->node->n != 3) {
			for (uint32_t k = 0; k < sizeof p->cores / sizeof *p->cores; k++)
				if (p->cores[k]) {
					error_at(p->cores[k]->nsp, "the %s's manifest has no fn core_launch("
						 "vectors: u32, sp: u32, entry: u32), the start method (%s) the "
						 "startup calls to start core %u", m->name,
						 m->cortex.present ? m->cortex.launch : m->rvlaunch.method, k);
					errors++;
					break;
				}
		}
	}
	return errors;
}

/* ---- §3, §4 shared statics ------------------------------------------------ */

static int sync_cores(const struct type *t, int any)
{
	const struct node *n = t && t->kind == TY_STRUCT && t->decl ? t->decl->node : NULL;
	for (uint32_t i = 0; n && n->attrs && i < n->attrs->n; i++) {
		const struct node *a = n->attrs->list[i];
		if (a->op == ATTR_SYNC + 1 && (any || (a->n == 1 && a->list[0]->name &&
						      !strcmp(a->list[0]->name, "cores"))))
			return 1;
	}
	return 0;
}

/* The first thing in t that is not flat, with its path appended to path:
 * a reference, a slice or a growing array, a function value, a future, a
 * task handle, an affine value, a cell or a sync primitive. NULL when t
 * is flat. */
static const char *not_flat(struct type *t, char *path, size_t cap, int depth)
{
	if (!t || depth > CORES_MAX_DEPTH)
		return NULL;
	size_t len = strlen(path);
	switch (t->kind) {
	case TY_REF:
		return t->flags ? "a link into a pool" : "a reference";
	case TY_FN:
		return "a function value";
	case TY_FUTURE:
		return "a future";
	case TY_HANDLE:
		return "a task handle";
	case TY_OPAQUE:
		return t->name && !strcmp(t->name, "Str") ? "a reference (a string)" : "a cell or pool";
	case TY_GENERIC:
		return NULL;
	case TY_ARRAY:
		if (t->sub == ARR_FROZEN)
			return "a slice, a reference";
		if (t->sub == ARR_GROW || t->sub == ARR_SHRINK)
			return "a growing array on a data stack";
		snprintf(path + len, cap - len, "[_]");
		return not_flat(t->a, path, cap, depth + 1);
	case TY_OPTION: case TY_RESULT: {
		const char *w = not_flat(t->a, path, cap, depth + 1);
		if (!w && t->kind == TY_RESULT)
			w = not_flat(t->b, path, cap, depth + 1);
		return w;
	}
	case TY_TUPLE:
		for (uint32_t i = 0; i < t->n; i++) {
			snprintf(path + len, cap - len, ".%u", i);
			const char *w = not_flat(t->list[i], path, cap, depth + 1);
			if (w)
				return w;
		}
		path[len] = '\0';
		return NULL;
	case TY_STRUCT: {
		if (type_is_affine(t))
			return "an affine value (a resource of one program)";
		if (sync_cores(t, 1))
			return "a sync primitive";
		if (type_layout(t) != 0)
			return NULL;
		struct type *ft[64];
		uint32_t offs[64];
		uint32_t n = type_fields(t, ft, offs, 64);
		const struct node *sn = t->decl ? t->decl->node : NULL;
		for (uint32_t i = 0; i < n; i++) {
			const char *fname = sn && i < sn->n && sn->list[i]->name ? sn->list[i]->name : "?";
			snprintf(path + len, cap - len, ".%s", fname);
			const char *w = not_flat(ft[i], path, cap, depth + 1);
			if (w)
				return w;
		}
		path[len] = '\0';
		return NULL;
	}
	case TY_ENUM: {
		if (type_is_affine(t))
			return "an affine value (a resource of one program)";
		if (type_layout(t) != 0)
			return NULL;
		const struct node *en = t->decl ? t->decl->node : NULL;
		uint32_t nv = en ? en->n : 0;
		for (uint32_t k = 0; k < nv; k++) {
			struct type *ft[32];
			uint32_t offs[32], toff = 0, tsz = 0;
			int64_t tag;
			uint32_t n = type_variant(t, k, &tag, &tsz, &toff, ft, offs, 32);
			for (uint32_t i = 0; i < n; i++) {
				snprintf(path + len, cap - len, ".%s", en->list[k]->name ? en->list[k]->name
					 : "?");
				const char *w = not_flat(ft[i], path, cap, depth + 1);
				if (w)
					return w;
			}
		}
		path[len] = '\0';
		return NULL;
	}
	default:
		return NULL;
	}
}

/* `in R` of a shared static, else the RAM statics go to: a region of
 * MEMORY that SHARED names. */
static int check_region(struct program *p, struct decl *d)
{
	const struct manifest *m = p->manifest;
	const struct node *x = d->node;
	if (!m || !m->nregions)
		return 0;
	const char *want = x->d ? x->d->name : NULL;
	const struct mf_region *r = NULL;
	for (uint32_t k = 0; k < m->nregions && !r; k++) {
		const struct mf_region *g = &m->regions[k];
		if (want ? !strcmp(g->name, want) : (m->sram.size && g->start <= m->sram.start &&
						     m->sram.start < g->start + g->size))
			r = g;
	}
	if (want && !r) {
		error_at(x->d->sp, "'%s' is in %s, which is no region of the %s's MEMORY", d->name,
			 want, m->name);
		return 1;
	}
	/* without `in`, the first region SHARED names when the statics' own is
	 * not one (docs/power.md §4: the C6's lp_sram) */
	for (uint32_t k = 0; !want && r && !r->shared && p->ncores && k < m->nregions; k++)
		if (m->regions[k].shared && m->regions[k].write)
			r = &m->regions[k];
	if (r && !r->shared && p->ncores) {
		error_at(want ? x->d->sp : d->sp, "shared static '%s' is in %s, which the %s's cores "
			 "do not all reach (SHARED in its manifest names the regions they do)", d->name,
			 r->name, m->name);
		return 1;
	}
	/* a region a reset-on-wake sleep keeps, or a loaded core's own, is one
	 * the RV32 backend places statics in too (docs/power.md §4) */
	int placed = 0;
	for (uint32_t k = 1; r && k < m->ncores; k++)
		placed |= m->cores[k].loaded_by >= 0 && &m->regions[m->cores[k].ram] == r;
	if (want && r && (r->start != m->sram.start || !r->write) && !(r->write && (r->kept || placed))) {
		error_at(x->d->sp, "shared static '%s' is in %s; the statics of this backend live in "
			 "the part's SRAM (%s), so `in` names it", d->name, r->name, m->name);
		return 1;
	}
	return 0;
}

static int check_shared(struct program *p, struct decl *d)
{
	char ty[96], path[CORES_PATH];
	struct type *t = d->ty;
	if (!t || t->kind == TY_ERROR)
		return 0;
	type_str(t, ty, sizeof ty);
	if (d->node->flags & NF_VAR) {
		error_at(d->sp, "shared static '%s' is not var: its type's functions change it", d->name);
		return 1;
	}
	if (!sync_cores(t, 0)) {
		if (sync_cores(t, 1))
			error_at(d->sp, "'%s' is declared shared, and %s is the full executor's, for the "
				 "tasks of one program: between cores use sync.Spsc, sync.Channel or "
				 "sync.Watch (docs/cores.md §4)", d->name, ty);
		else
			error_at(d->sp, "'%s' is declared shared, and %s is no sync type made for two "
				 "cores: a shared static is a sync.Spsc, a sync.Channel or a sync.Watch "
				 "(docs/cores.md §3)", d->name, ty);
		return 1;
	}
	for (uint32_t i = 0; i < t->n; i++) {
		struct type *a = t->list[i];
		if (!a || a->kind == TY_VALUE)
			continue;
		char at[96];
		type_str(a, at, sizeof at);
		snprintf(path, sizeof path, "%s", at);
		const char *w = not_flat(a, path, sizeof path, 0);
		if (w) {
			error_at(d->node->b ? d->node->b->sp : d->sp, "'%s' crosses cores, and what crosses "
				 "must be flat, with no reference at any depth: %s is %s (docs/cores.md §4)",
				 d->name, path, w);
			return 1;
		}
	}
	return check_region(p, d);
}

int cores_check(struct program *p)
{
	int errors = find_blocks(p);
	for (uint32_t i = 0; i < p->nmods; i++) {
		struct module *mod = p->mods[i];
		for (uint32_t f = 0; f < mod->nfiles; f++) {
			struct node *root = mod->files[f].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				struct node *x = root->list[k];
				if (x->kind == N_BINDING && x->op == TOK_KW_STATIC && x->a &&
				    x->a->kind == N_IDENT && x->a->decl && calls_shared_decl(x->a->decl))
					errors += check_shared(p, x->a->decl);
			}
		}
	}
	return errors;
}

/* ---- §5 the SIO FIFOs, §7 the dump ---------------------------------------- */

int cores_spsc_fifo(const struct decl *d)
{
	struct type *t = d ? d->ty : NULL;
	if (cores_shared_kind(d) != 1 || t->n != 2 || !t->list[1] || t->list[1]->kind != TY_VALUE)
		return -1;
	if (type_layout(t->list[0]) != 0)
		return 0;
	return t->list[0]->size <= 4 && t->list[1]->len <= 8;
}

static uint32_t low_bit(uint8_t m)
{
	uint32_t k = 0;
	while (k < 8 && !(m >> k & 1))
		k++;
	return k;
}

int cores_after(struct program *p, int dump, FILE *out)
{
	int errors = 0;
	/* Who uses the FIFO from core a to core b: index a * 4 + b. */
	const struct core_static *user[16] = {0};
	uint8_t fifo_user[16] = {0};
	for (uint32_t c = 0; c < p->ncstatics; c++) {
		const struct core_static *S = &p->cstatics[c];
		int kind = cores_shared_kind(S->d), fifo = cores_spsc_fifo(S->d);
		if (!kind || !calls_shared_decl(S->d))
			continue;
		uint32_t dirs[16], kinds[16], nd = 0;
		if (fifo > 0 && S->producers && S->consumers && (S->producers & S->consumers)) {
			error_at(S->d->sp, "'%s' runs on the SIO FIFO (elements of at most 4 bytes, N at "
				 "most 8), which carries words from one core to the other, and core %u both "
				 "pushes and pops it: its two ends are on two cores (docs/cores.md §4)",
				 S->d->name, low_bit(S->producers & S->consumers));
			errors++;
			continue;
		}
		/* each direction a to b it uses: a FIFO-form Spsc's words, or the
		 * doorbell by which an end on core a wakes an awaiting end on core b:
		 * a ring Spsc's or a Channel's receiver (its senders ring it), their
		 * waiting senders (the receiver rings them), a Watch's readers (its
		 * writer rings them) */
		for (uint32_t a = 0; a < 4; a++)
			for (uint32_t b = 0; b < 4; b++) {
				int pa = S->producers >> a & 1, ca = S->consumers >> a & 1;
				int pb = S->producers >> b & 1, cb = S->consumers >> b & 1;
				int data = fifo > 0 && pa && cb;
				int bell = kind == 3 ? pa && (S->waiters >> b & 1)
					: (fifo <= 0 && pa && cb && (S->waiters >> b & 1)) ||
					  (ca && pb && (S->waiters >> (b + 4) & 1));
				if (a != b && (data || bell)) {
					dirs[nd] = a * 4 + b;
					kinds[nd++] = (uint32_t)data;
				}
			}
		for (uint32_t i = 0; i < nd; i++) {
			uint32_t k = dirs[i];
			if (user[k] && (kinds[i] || fifo_user[k])) {
				error_at(S->d->sp, "'%s' and '%s' both need the SIO FIFO from core %u to core "
					 "%u: a Spsc of elements of at most 4 bytes (N at most 8) runs on it, "
					 "and an awaited end of a ring Spsc, a Channel or a Watch rings the other "
					 "core through it; "
					 "the FIFO has one such user per direction (docs/cores.md §5)",
					 user[k]->d->name, S->d->name, k / 4, k % 4);
				errors++;
			} else if (!user[k] || kinds[i]) {
				user[k] = S;
				fifo_user[k] = (uint8_t)kinds[i];
			}
		}
	}
	if (!dump)
		return errors;
	fprintf(out, "programs\n");
	const struct manifest *mf = p->manifest;
	if (mf && mf->ncores) {
		/* a part that names its cores (docs/manifest.md §25): each program
		 * under its core's name, with what its section gives it */
		for (uint32_t k = 0; k < mf->ncores && k < sizeof p->cores / sizeof *p->cores; k++) {
			const struct mf_core *c = &mf->cores[k];
			int full, levels, has = cores_exec(p, k, &full, &levels);
			if (k && !p->cores[k])
				continue;
			fprintf(out, "  core %-4s %s\n", c->name, k == 0
				? (p->has_exec ? "fn main and its tasks, the ISRs" : "fn main, the ISRs")
				: has ? "its async fn main and its tasks, its ISRs"
				: "its block's statements, no executor");
			fprintf(out, "            %s at %" PRIu64 " Hz, %u bytes in %s, tier %u", c->isa.text,
				c->clock_hz, mf->regions[c->ram].size, mf->regions[c->ram].name, c->tier);
			if (has)
				fprintf(out, ", the %s executor", full ? "full" : "micro");
			if (c->loaded_by >= 0)
				fprintf(out, "; loaded by core %s via %s", mf->cores[c->loaded_by].name, c->via);
			fputc('\n', out);
		}
	} else {
	fprintf(out, "  core 0   %s\n", p->has_exec ? "fn main and its tasks, the ISRs" : "fn main, the ISRs");
	for (uint32_t k = 1; k < sizeof p->cores / sizeof *p->cores; k++)
		if (p->cores[k])
			fprintf(out, "  core %u   %s\n", k, (p->cores[k]->flags & NF_ASYNC) && p->exec_loaded
				? "its async fn main and its tasks, its ISRs" : "its block's statements, no executor");
	}
	if (!p->ncstatics)
		return errors;
	fprintf(out, "statics\n");
	for (uint32_t c = 0; c < p->ncstatics; c++) {
		const struct core_static *S = &p->cstatics[c];
		if (S->d->mod && S->d->mod->std && !calls_shared_decl(S->d))
			continue;   /* the standard library's own: each program's (§2) */
		char who[64] = "";
		size_t len = 0;
		for (uint32_t k = 0; k < 8; k++)
			if (S->progs >> k & 1)
				len += (size_t)snprintf(who + len, sizeof who - len, "%score %u", len ? ", " : "", k);
		const char *kind = S->kind == 0 ? "var" : S->kind == 2 ? "const" : calls_shared_decl(S->d)
			? "shared" : "cell";
		fprintf(out, "  %-14s %-7s %s", S->d->name, kind, who);
		int fifo = cores_spsc_fifo(S->d);
		if (fifo >= 0 && calls_shared_decl(S->d)) {
			fprintf(out, "; ");
			if (S->producers)
				fprintf(out, "core %u pushes%s, ", low_bit(S->producers),
					S->waiters & 0xF0 ? " (awaits)" : "");
			if (S->consumers)
				fprintf(out, "core %u pops%s, ", low_bit(S->consumers),
					S->waiters & 0x0F ? " (awaits)" : "");
			char ty[64];
			type_str(S->d->ty->list[0], ty, sizeof ty);
			if (fifo)
				fprintf(out, "the SIO FIFO");
			else
				fprintf(out, "a ring of %u x %s", (unsigned)S->d->ty->list[1]->len, ty);
			const struct manifest *m = p->manifest;
			for (uint32_t k = 0; !fifo && m && k < m->nregions; k++)
				if (m->regions[k].shared && m->regions[k].start == m->sram.start)
					fprintf(out, " in %s", m->regions[k].name);
		} else if (cores_shared_kind(S->d) >= 2 && calls_shared_decl(S->d)) {
			/* a Channel's senders and receiver, a Watch's writer and readers */
			int ch = cores_shared_kind(S->d) == 2;
			for (int e = 0; e < 2; e++) {
				uint8_t m = e ? S->consumers : S->producers;
				for (uint32_t k = 0; k < 4; k++)
					if (m >> k & 1)
						fprintf(out, "; core %u %s%s", k, e ? (ch ? "receives" : "reads")
							: (ch ? "sends" : "sets"), S->waiters >> (k + (e ? 0 : 4)) & 1
							? " (awaits)" : "");
			}
		}
		fprintf(out, "\n");
	}
	return errors;
}

/* ---- §2 each program's executor ------------------------------------------- */

int cores_exec(const struct program *p, uint32_t k, int *full, int *levels)
{
	int has = k == 0 ? p->has_exec != 0
		: p->exec_loaded && k < sizeof p->cores / sizeof *p->cores && p->cores[k] &&
		  (p->cores[k]->flags & NF_ASYNC);
	*full = has && (k == 0 ? p->exec_full : p->core_full[k]);
	*levels = !*full ? 0 : k == 0 ? p->exec_levels : p->core_levels[k];
	return has;
}

/* The names of a part's cores when its manifest names them (CORES). */
static const char *core_name[4];

void cores_set_names(const char *const names[4])
{
	for (int k = 0; k < 4; k++)
		core_name[k] = names ? names[k] : NULL;
}

int cores_number(const char *name, size_t len)
{
	if (!len)
		return -1;
	if (!core_name[0]) {
		uint32_t n = 0;
		for (size_t i = 0; i < len; i++) {
			if (name[i] < '0' || name[i] > '9' || n >= 1000)
				return -1;
			n = n * 10 + (uint32_t)(name[i] - '0');
		}
		return (int)n;
	}
	for (int k = 0; k < 4 && core_name[k]; k++)
		if (strlen(core_name[k]) == len && !strncmp(core_name[k], name, len))
			return k;
	return -1;
}

uint32_t cores_item_core(const struct node *x)
{
	if (!x || x->kind != N_FN || x->op == TOK_KW_CORE || !x->name || strncmp(x->name, "core.", 5))
		return 0;
	/* core.NAME.FN */
	const char *s = x->name + 5;
	int k = cores_number(s, strcspn(s, "."));
	return k < 0 ? 0 : (uint32_t)k;
}

int cores_shared_kind(const struct decl *d)
{
	const struct type *t = d ? d->ty : NULL;
	if (!t || !sync_cores(t, 0) || !t->decl || !t->decl->name)
		return 0;
	return !strcmp(t->decl->name, "Spsc") ? 1 : !strcmp(t->decl->name, "Channel") ? 2
		: !strcmp(t->decl->name, "Watch") ? 3 : 0;
}

const char *cores_not_flat(struct type *t, char *path, size_t cap)
{
	return not_flat(t, path, cap, 0);
}
