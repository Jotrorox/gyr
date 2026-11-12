/* The cpu engine's cycle contract, checked (docs/program.md §17.3): the
 * engine's contract() gives its routine and, for each pin event and loop
 * pass, the halfwords run from its anchor and the core cycles they must
 * take; this counts them again with the instruction set's own cycle table
 * (stack_code_path: the simulator's decoder and cycles), refuses a
 * difference at the statement, and keeps the lines mote timing prints. */

#include "contract.h"
#include "diag.h"
#include "stack.h"
#include "types_impl.h"

#include <stdio.h>
#include <string.h>

/* The field named name of a struct value, or NULL. */
static const struct cval *cfield(const struct cval *sv, const char *name)
{
	const struct node *s = sv && sv->kind == CV_STRUCT && sv->ty && sv->ty->decl ? sv->ty->decl->node
		: NULL;
	for (uint32_t i = 0; s && i < s->n && i < sv->u.agg.n; i++)
		if (!strcmp(s->list[i]->name, name))
			return &sv->u.agg.e[i];
	return NULL;
}

static uint64_t cint(const struct cval *sv, const char *name)
{
	const struct cval *f = cfield(sv, name);
	return f && (f->kind == CV_INT || f->kind == CV_BOOL) ? (uint64_t)f->u.i : 0;
}

#define LINE_MAX_ 160

int contract_check(struct program *p, struct prog_use *u, const struct cval *c)
{
	const struct cval *code = cfield(c, "code"), *ev = cfield(c, "ev");
	if (!code || code->kind != CV_ARRAY || !ev || ev->kind != CV_ARRAY)
		return 0;
	uint32_t n = (uint32_t)cint(c, "len");
	if (n > code->u.agg.n)
		n = code->u.agg.n;
	uint16_t *words = arena_alloc(&p->a, (n + 1) * sizeof *words);
	for (uint32_t i = 0; i < n; i++)
		words[i] = (uint16_t)code->u.agg.e[i].u.i;
	int isa = cint(c, "isa") ? STACK_THUMB : STACK_AVR;
	int v8m = cint(c, "isa") == 2;   /* the Cortex-M33: its decoder and its cycles */
	uint32_t sio = (uint32_t)cint(c, "sio");
	uint64_t hz = cint(c, "hz");
	size_t cap = 2 * LINE_MAX_ + 128 + (size_t)ev->u.agg.n * LINE_MAX_, len = 0;
	char *text = arena_alloc(&p->a, cap);
	len += (size_t)snprintf(text + len, cap - len,
				"program %s on the cpu engine at %llu Hz: its cycle contract, counted with "
				"the instruction set's cycles\n     want  counted  at       what\n",
				u->d->name, (unsigned long long)hz);
	int errors = 0;
	for (uint32_t k = 0; k < ev->u.agg.n; k++) {
		const struct cval *e = &ev->u.agg.e[k], *path = cfield(e, "path"), *sp = cfield(e, "sp");
		if (!path || path->kind != CV_ARRAY || !sp)
			continue;
		uint16_t pairs[64];
		uint32_t np = path->u.agg.n / 2;
		if (np > 32)
			np = 32;
		for (uint32_t i = 0; i < 2 * np; i++)
			pairs[i] = (uint16_t)path->u.agg.e[i].u.i;
		uint64_t want = cint(e, "want"), got = 0;
		char why[160];
		span at = {(uint32_t)cint(sp, "file"), (uint32_t)cint(sp, "start"), (uint32_t)cint(sp, "end")};
		int kind = (int)cint(e, "kind");
		const char *what = kind == 2 ? "a pass of the loop" : kind == 1 ? "a pin read" : "a pin write";
		if (stack_code_path(isa, v8m, words, n, pairs, np, (int)cint(e, "taken"), sio, &got, why,
				    sizeof why) != 0) {
			error_at(at, "the cpu engine's contract for %s here is not code of its routine: %s "
				 "(docs/program.md §17.3)", what, why);
			errors++;
			continue;
		}
		if (got != want) {
			error_at(at, "the cpu engine's routine reaches %s here %llu core cycles after its "
				 "anchor by the instruction set's cycle table, where its contract says %llu "
				 "(docs/program.md §17.3)", what, (unsigned long long)got,
				 (unsigned long long)want);
			errors++;
		}
		char pos[32];
		snprintf(pos, sizeof pos, "@%u:%u", (unsigned)cint(sp, "line"), (unsigned)cint(sp, "col"));
		uint64_t te = cint(e, "te");
		if (len + LINE_MAX_ < cap)
			len += (size_t)snprintf(text + len, cap - len, "%9llu %8llu  %-8s %s, %llu program "
						"cycle%s from its anchor\n", (unsigned long long)want,
						(unsigned long long)got, pos, what, (unsigned long long)te,
						te == 1 ? "" : "s");
	}
	/* the mode and why (docs/program.md §17.11) */
	uint64_t mode = cint(c, "mode"), gap = cint(c, "gap"), min = cint(c, "min");
	u->isr = mode == 2;
	u->allow = (uint32_t)cint(c, "allow");
	char g[48];
	if (gap >= 0xFFFFFFFFu)
		snprintf(g, sizeof g, "no two pin events in a region");
	else
		snprintf(g, sizeof g, "shortest gap %llu cycles", (unsigned long long)gap);
	if (len + LINE_MAX_ < cap && mode == 2)
		len += (size_t)snprintf(text + len, cap - len, "isr mode%s: %s >= minimum %llu (a yield's "
					"round trip %llu, the step's code, %u for other interrupts)\n",
					cint(c, "forced") ? " (mote.toml)" : "", g, (unsigned long long)min,
					(unsigned long long)cint(c, "ymin"), u->allow);
	else if (len + LINE_MAX_ < cap && cint(c, "forced"))
		len += (size_t)snprintf(text + len, cap - len, "a burst (mote.toml)\n");
	else if (len + LINE_MAX_ < cap)
		len += (size_t)snprintf(text + len, cap - len, "a burst: %s%s%llu\n", g,
					gap >= 0xFFFFFFFFu ? "; isr minimum " : " < isr minimum ",
					(unsigned long long)min);
	u->contract = text;
	return errors;
}

void contract_print(const struct program *p, const struct stack_info *si, FILE *out)
{
	const struct prog_table *t = p->progs;
	for (uint32_t i = 0; t && i < t->n; i++) {
		const struct prog_use *u = &t->v[i];
		if (!u->contract || !u->load)
			continue;
		fputs(u->contract, out);
		if (!u->isr || !si)
			continue;
		/* what delays a step beyond its latency: the longest other
		 * interrupt (one runs to its end before the step's can start) */
		uint64_t worst = 0;
		const char *who = NULL;
		int unbounded = 0;
		for (uint32_t k = 0; k < si->nentries; k++) {
			uint32_t f = si->entries[k];
			const char *name = si->img->fns[f].name;
			if (!strncmp(name, "hal.engines.cpu.tick", 20))
				continue;
			if (si->p[f].status == STS_UNBOUNDED) {
				unbounded = 1;
				who = name;
			} else if (!unbounded && si->p[f].worst > worst) {
				worst = si->p[f].worst;
				who = name;
			}
		}
		if (!who)
			fprintf(out, "jitter: each pin event comes its step's interrupt latency after its "
				"compare, the same every step; no other interrupt delays it\n");
		else if (unbounded)
			fprintf(out, "jitter: the isr %s has no bound on its cycles, so it may delay a step "
				"without one (the allowance is %u)\n", who, u->allow);
		else
			fprintf(out, "jitter: each pin event comes its step's interrupt latency after its "
				"compare, up to %llu cycles later when the isr %s runs first (the allowance is "
				"%u%s)\n", (unsigned long long)worst, who, u->allow,
				worst > u->allow ? ", which it exceeds" : "");
	}
}
