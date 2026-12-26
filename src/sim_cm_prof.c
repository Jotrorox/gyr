/* The Cortex-M simulator's profile (docs/sim_cm.md §9.9), also of its RV32
 * cores (docs/sim_rv32.md §9.9): every call and
 * every exception timed from its first instruction to the end of the
 * instruction that returns, without the exceptions that landed in it and
 * without the memory's extra cycles, so that each number is what gyr
 * timing computes "as from SRAM" (docs/stack.md §10). */

#include "sim_avr.h"
#include "sim_cm_impl.h"

#include <inttypes.h>
#include <string.h>

/* One open call or exception of a core. */
struct prof_frame {
	uint32_t entry;           /* its first instruction */
	uint32_t ret, sp;         /* a call: where it returns to, and SP there */
	uint8_t isr;
	uint64_t start, isr0;     /* cycles, and the core's isr_total, at its first instruction */
	int64_t extra0, iextra0;  /* the core's extra and isr_extra then */
	uint64_t istart;          /* an exception: the cycles before its entry (or its chain's) */
	int64_t ixstart;          /* and the extra then */
	uint64_t cisr0;           /* an exception: isr_total and isr_extra at its chain's entry */
	int64_t ciextra0;
	uint64_t miss0, imiss0;   /* the core's cache misses and those inside exceptions then */
	uint64_t imstart;         /* an exception: the misses before it */
	uint64_t cimiss0;         /* and isr_miss at its chain's entry */
};

struct prof_core {
	struct prof_frame f[CMS_MAX_PROFILE_DEPTH];
	uint32_t n;
	int64_t extra;            /* memory cycles beyond the TRM's 2-cycle memory, so far */
	uint64_t isr_total;       /* cycles of exceptions that returned (entry to unstacking) */
	int64_t isr_extra;        /* the extra cycles inside them */
	uint64_t chain_istart;    /* the exception that just returned or tail-chains */
	int64_t chain_ixstart;
	uint64_t chain_isr0;      /* and isr_total, isr_extra at its chain's entry */
	int64_t chain_iextra0;
	uint64_t miss, isr_miss;  /* the cycles of cache misses so far, and inside exceptions */
	uint64_t chain_imstart;
	uint64_t chain_imiss0;    /* and isr_miss at its chain's entry */
};

struct prof_entry {
	uint32_t addr;
	uint64_t calls, min, max;
	uint64_t real_max, miss_max;  /* the most cycles with the misses, the most misses */
};

struct cms_prof {
	struct prof_core core[CM_MAX_CORES];
	struct prof_entry e[CMS_MAX_PROFILE];
	uint32_t ne;
	uint8_t full, deep;
	const struct sim_sym *syms;
	uint32_t nsyms;
	uint32_t *starts;         /* the functions' first addresses, ascending */
	uint32_t nstarts;
};

void cms_set_profile(struct cms *s, const struct sim_sym *syms, uint32_t n)
{
	if (!s->prof) {
		s->prof = arena_alloc(s->a, sizeof *s->prof);
		memset(s->prof, 0, sizeof *s->prof);
	}
	s->prof->syms = syms;
	s->prof->nsyms = n;
	s->prof->starts = arena_alloc(s->a, (n + 1) * sizeof *s->prof->starts);
	s->prof->nstarts = 0;
	for (uint32_t k = 0; k < n; k++) {   /* insertion, ascending */
		uint32_t j = s->prof->nstarts++;
		for (; j > 0 && s->prof->starts[j - 1] > syms[k].addr; j--)
			s->prof->starts[j] = s->prof->starts[j - 1];
		s->prof->starts[j] = syms[k].addr;
	}
}

static struct prof_entry *entry_of(struct cms_prof *p, uint32_t addr, int add)
{
	uint32_t h = (addr >> 1) * 2654435761u % CMS_MAX_PROFILE;
	for (uint32_t k = 0; k < CMS_MAX_PROFILE; k++) {
		struct prof_entry *e = &p->e[(h + k) % CMS_MAX_PROFILE];
		if (e->calls && e->addr == addr)
			return e;
		if (!e->calls) {
			if (!add)
				return NULL;
			if (p->ne + 1 >= CMS_MAX_PROFILE) {
				if (!p->full)
					error_plain("the profile times at most CMS_MAX_PROFILE = %d functions; the "
						    "others are not timed", CMS_MAX_PROFILE);
				p->full = 1;
				return NULL;
			}
			p->ne++;
			e->addr = addr;
			return e;
		}
	}
	return NULL;
}

static void record(struct cms_prof *p, uint32_t addr, uint64_t c, uint64_t miss)
{
	struct prof_entry *e = entry_of(p, addr, 1);
	if (!e)
		return;
	if (c + miss > e->real_max)
		e->real_max = c + miss;
	if (miss > e->miss_max)
		e->miss_max = miss;
	if (!e->calls || c < e->min)
		e->min = c;
	if (c > e->max)
		e->max = c;
	e->calls++;
}

static struct prof_frame *push(struct cms *s, struct cm_core *c, uint32_t entry)
{
	struct prof_core *pc = &s->prof->core[c->id];
	if (pc->n == CMS_MAX_PROFILE_DEPTH) {
		if (!s->prof->deep)
			error_plain("at 0x%08" PRIx32 " (cycle %" PRIu64 "): the profile follows at most "
				    "CMS_MAX_PROFILE_DEPTH = %d nested calls; the deeper ones are not timed",
				    c->ipc, c->cycles, CMS_MAX_PROFILE_DEPTH);
		s->prof->deep = 1;
		return NULL;
	}
	struct prof_frame *f = &pc->f[pc->n++];
	memset(f, 0, sizeof *f);
	f->entry = entry;
	f->start = c->cycles;
	f->isr0 = pc->isr_total;
	f->extra0 = pc->extra;
	f->iextra0 = pc->isr_extra;
	f->miss0 = pc->miss;
	f->imiss0 = pc->isr_miss;
	return f;
}

/* The table cycles of frame f, open until now. */
static uint64_t measured(const struct prof_core *pc, const struct cm_core *c, const struct prof_frame *f)
{
	int64_t x = (int64_t)(c->cycles - f->start) - (int64_t)(pc->isr_total - f->isr0) -
		    ((pc->extra - f->extra0) - (pc->isr_extra - f->iextra0));
	return x > 0 ? (uint64_t)x : 0;
}

/* The cycles of the cache misses in frame f, open until now (docs/sim_cm.md
 * §9.9): what gyr timing's XIP bound covers. */
static uint64_t misses(const struct prof_core *pc, const struct prof_frame *f)
{
	return (pc->miss - f->miss0) - (pc->isr_miss - f->imiss0);
}

/* The first address of the function that holds addr: the greatest start
 * not above it (0: none). */
static uint32_t part_of(const struct cms_prof *p, uint32_t addr)
{
	uint32_t lo = 0, hi = p->nstarts;
	while (lo < hi) {
		uint32_t mid = lo + (hi - lo) / 2;
		if (p->starts[mid] <= addr)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo ? p->starts[lo - 1] : 0;
}

/* One instruction of core c, either ISA's: call 1 when it calls (a bl or
 * blx, an RV32 jal or jalr that links), 2 when it is a jump through a
 * linking call (a bl to a place inside its own function); ret when it may
 * return (docs/sim_cm.md §9.9, docs/sim_rv32.md §9.9). */
static void prof_step(struct cms *s, struct cm_core *c, int call, int ret, uint32_t next, int extra)
{
	struct prof_core *pc = &s->prof->core[c->id];
	pc->extra += extra;
	pc->miss += s->ins_miss;
	/* A call to a place inside its own function, not its entry, is a far
	 * jump (docs/thumb.md §6.3: Thumb-1's b reaches 2 KiB; docs/stack.md
	 * §10 reads it so): no call, and no frame that would never return
	 * (the full executor's run loop on the RP2040). */
	if (call == 2 && s->prof->nstarts) {
		uint32_t at = part_of(s->prof, c->ipc);
		if (at && at == part_of(s->prof, c->pc) && c->pc != at)
			return;
	}
	if (call) {
		struct prof_frame *f = push(s, c, c->pc);
		if (f) {
			f->ret = next;
			f->sp = cms_sp(c);
		}
		return;
	}
	if (!ret)
		return;
	/* The call it returns from, and every frame above it (left without a
	 * return: a bl used as a far jump). */
	uint32_t sp = cms_sp(c);
	for (uint32_t k = pc->n; k-- > 0;) {
		const struct prof_frame *f = &pc->f[k];
		if (f->isr)
			break;
		if (f->ret != c->pc || f->sp != sp)
			continue;
		record(s->prof, f->entry, measured(pc, c, f), misses(pc, f));
		pc->n = k;
		return;
	}
}

void cms_prof_insn(struct cms *s, struct cm_core *c, const struct cm_insn *i, uint32_t next, int extra)
{
	int call = i->op == CM_BL ? 2 : i->op == CM_BLX;
	int ret = i->op == CM_BX || ((i->op == CM_POP || i->op == CM_LDM_W) && (i->list & 0x8000)) ||
		  ((i->op == CM_MOV_HI || i->op == CM_ADD_HI) && i->rd == 15);
	prof_step(s, c, call, ret, next, extra);
}

void cms_prof_rv(struct cms *s, struct cm_core *c, int call, int ret, uint32_t next, int extra)
{
	prof_step(s, c, call ? 2 : 0, ret, next, extra);
}

void cms_prof_enter(struct cms *s, struct cm_core *c, unsigned cost, int tail)
{
	struct prof_core *pc = &s->prof->core[c->id];
	struct prof_frame *f = push(s, c, c->pc);
	if (!f)
		return;
	f->isr = 1;
	if (tail) {
		f->istart = pc->chain_istart;
		f->ixstart = pc->chain_ixstart;
		f->cisr0 = pc->chain_isr0;
		f->ciextra0 = pc->chain_iextra0;
		f->imstart = pc->chain_imstart;
		f->cimiss0 = pc->chain_imiss0;
	} else {
		f->istart = c->cycles - cost;
		f->ixstart = pc->extra;
		f->cisr0 = pc->isr_total;
		f->ciextra0 = pc->isr_extra;
		f->imstart = pc->miss;
		f->cimiss0 = pc->isr_miss;
	}
}

void cms_prof_exc_return(struct cms *s, struct cm_core *c)
{
	struct prof_core *pc = &s->prof->core[c->id];
	for (uint32_t k = pc->n; k-- > 0;) {
		const struct prof_frame *f = &pc->f[k];
		if (!f->isr)
			continue;
		record(s->prof, f->entry, measured(pc, c, f), misses(pc, f));
		pc->chain_istart = f->istart;
		pc->chain_ixstart = f->ixstart;
		pc->chain_isr0 = f->cisr0;
		pc->chain_iextra0 = f->ciextra0;
		pc->chain_imstart = f->imstart;
		pc->chain_imiss0 = f->cimiss0;
		pc->n = k;
		return;
	}
	pc->chain_istart = c->cycles;
	pc->chain_ixstart = pc->extra;
	pc->chain_isr0 = pc->isr_total;
	pc->chain_iextra0 = pc->isr_extra;
	pc->chain_imstart = pc->miss;
	pc->chain_imiss0 = pc->isr_miss;
}

/* An exception (chain) returned, unstacking: its cycles, entry to the end
 * of the unstacking, count as an exception's, less the exceptions nested
 * in it, which counted when they returned (priority executors nest three
 * deep, docs/exec.md §15). */
void cms_prof_resumed(struct cms *s, struct cm_core *c)
{
	struct prof_core *pc = &s->prof->core[c->id];
	pc->isr_total += (c->cycles - pc->chain_istart) - (pc->isr_total - pc->chain_isr0);
	pc->isr_extra += (pc->extra - pc->chain_ixstart) - (pc->isr_extra - pc->chain_iextra0);
	pc->isr_miss += (pc->miss - pc->chain_imstart) - (pc->isr_miss - pc->chain_imiss0);
}

void cms_prof_reset(struct cms *s, int core)
{
	s->prof->core[core].n = 0;   /* the open calls end with the reset */
}

int cms_profile(const struct cms *s, uint32_t addr, uint64_t *calls, uint64_t *min, uint64_t *max)
{
	if (!s->prof)
		return 0;
	const struct prof_entry *e = entry_of(s->prof, addr, 0);
	if (!e)
		return 0;
	*calls = e->calls;
	*min = e->min;
	*max = e->max;
	return 1;
}

int cms_profile_misses(const struct cms *s, uint32_t addr, uint64_t *real_max, uint64_t *miss_max)
{
	if (!s->prof)
		return 0;
	const struct prof_entry *e = entry_of(s->prof, addr, 0);
	if (!e)
		return 0;
	*real_max = e->real_max;
	*miss_max = e->miss_max;
	return 1;
}

void cms_prof_report(const struct cms *s, FILE *out)
{
	const struct cms_prof *p = s->prof;
	uint32_t order[CMS_MAX_PROFILE], n = 0;
	for (uint32_t k = 0; k < CMS_MAX_PROFILE; k++)
		if (p->e[k].calls)
			order[n++] = k;
	for (uint32_t i = 1; i < n; i++)   /* by address */
		for (uint32_t j = i; j > 0 && p->e[order[j - 1]].addr > p->e[order[j]].addr; j--) {
			uint32_t x = order[j];
			order[j] = order[j - 1];
			order[j - 1] = x;
		}
	fprintf(out, "profile     calls       min       max  function\n");
	for (uint32_t i = 0; i < n; i++) {
		const struct prof_entry *e = &p->e[order[i]];
		const char *name = "";
		for (uint32_t k = 0; k < p->nsyms; k++)
			if (p->syms[k].addr == e->addr)
				name = p->syms[k].name;
		/* entered, but no function's entry: code run from data, which only
		 * the cpu engine's routine is (docs/program.md §17.6) */
		if (!name[0] && p->nsyms)
			name = "(code in data: the cpu engine's routine)";
		fprintf(out, "  %14" PRIu64 " %9" PRIu64 " %9" PRIu64 "  0x%08" PRIx32 "%s%s\n", e->calls,
			e->min, e->max, e->addr, name[0] ? " " : "", name);
	}
}

uint32_t cms_resets(const struct cms *s)
{
	return s->nresets;
}

/* The deferred log's UART decoder (docs/fmt.md §6), as the AVR
 * simulator's: the script's machinery decodes the pin at the baud. */
int cms_log_uart(struct cms *s, const char *pin, uint32_t baud)
{
	return simc_log_uart(&s->sc, pin, baud);
}

int cms_frame_uart(struct cms *s, char *pin, size_t cap, uint32_t *baud)
{
	return simc_frame_uart(&s->sc, pin, cap, baud);
}

uint32_t cms_uart_bytes(const struct cms *s, int u, const uint8_t **bytes, const uint64_t **times)
{
	return simc_uart_bytes(&s->sc, u, bytes, times);
}
