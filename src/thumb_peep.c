/* The machine-level clean-up of the Thumb backend (docs/thumb.md §6.13):
 * after every function is selected and allocated, its machine
 * instructions are rewritten by facts the selection of one IR instruction
 * at a time cannot see: what the registers hold (a constant, a literal's
 * word), which registers and flags are live, and what a call to another
 * function of the program really changes. Each rewrite is local and
 * checked against those facts, which are computed again after it. */

#include <assert.h>
#include <string.h>

#include "arena.h"
#include "ir.h"
#include "thumb_impl.h"

#define FL_NZ (1u << 16)          /* the N and Z flags as a register of the liveness */
#define FL_CV (1u << 17)          /* C and V */
#define FL (FL_NZ | FL_CV)
#define ALL_REGS 0xffffu
#define B(r) (1u << (r))
#define RET_DEFAULT (T_CALLER | B(RLR))
#define PEEP_MAX_ROUNDS 512       /* rewrites of one function */
#define PEEP_KNOWN_ROUNDS 32      /* passes of the known-value flow before it gives up */
#define PEEP_MAX_READERS 64       /* readers of one definition that a rewrite renames */
#define PEEP_MAX_SITES 64         /* loads of one value a promotion takes */
#define PEEP_MAX_WALK 4096        /* instructions one walk() visits */

/* What a low register holds: nothing known, the number v, or the word of
 * literal v of the function. As in thumb.c, known compares whole arrays
 * with memcmp. A byte-sized kind leaves three indeterminate bytes. */
struct kv {
	uint32_t kind;
	uint32_t v;
};

struct peep {
	struct thumb *T;
	struct thumb_fn *fn;
	const uint32_t *clob;     /* per part: the registers a call of it changes */
	const uint8_t *done;      /* per part: clob is known */
	arena *a;
	struct thumb_mi *mi;
	uint32_t n;
	uint32_t nl;
	uint32_t *label_at;       /* per label: its index, or n */
	uint8_t *targeted;        /* per label: a branch's target */
	uint8_t *it;              /* per instruction: an IT block covers it */
	uint32_t *use, *kill, *mod, *ref;   /* ref: the registers its fields name */
	uint32_t *live;           /* live before each instruction (and flags); live[n] = 0 */
	struct kv *kin;           /* 8 per instruction: what r0-r7 hold before it */
	uint32_t ret_use;         /* what a return reads */
	int no_saves;             /* main: r4-r7 need not be kept */
	uint16_t pushed;          /* the prologue's push list */
	struct kv promoted;       /* the value promote() made a definition of */
	uint32_t rejected[PEEP_MAX_SITES];   /* promotions tried and undone (value keys) */
	uint32_t nrejected;
};

/* ---- what an instruction reads and writes ---------------------------------------------- */

static int is_branch_op(int op)
{
	switch (op) {
	case CM_B: case CM_BCOND: case CM_B_W: case CM_BCOND_W: case CM_TBB: case CM_TBH: case CM_CBZ:
	case CM_CBNZ: case CM_BL: case CM_UDF: case CM_UDF_W: case CM_SVC: case CM_BKPT: case CM_LDR_LIT:
	case CM_ADR: case CM_ADR_W:
		return 1;
	default:
		return 0;
	}
}

/* The flags a condition reads. */
static uint32_t cond_flags(int c)
{
	switch (c) {
	case C_EQ: case C_NE: case C_MI: case C_PL: return FL_NZ;
	case C_HS: case C_LO: case C_VS: case C_VC: return FL_CV;
	case C_AL: return 0;
	default: return FL;
	}
}

/* Registers an IR function reads as its arguments (docs/thumb.md §5). */
static uint32_t arg_regs(const struct thumb *T, const struct ir_func *f)
{
	const struct thumb_abi *a = &T->abi[f->mark];
	uint32_t r = f->sret ? B(R0) : 0;
	for (uint32_t j = 0; j < a->np; j++)
		for (uint32_t k = 0; a->reg[j] >= 0 && k < a->nreg[j] && a->reg[j] + k < 4; k++)
			r |= B(a->reg[j] + k);
	return r;
}

/* The part a BL calls, when it is a function of the program; else -1. */
static int64_t callee_part(const struct thumb *T, const struct thumb_mi *m)
{
	if (m->kind != TK_BL || m->site || m->target >= T->nsyms)
		return -1;
	const struct thumb_sym *y = &T->syms[m->target];
	if (y->kind != TS_FN || y->idx >= T->img->nfns || !T->img->fns[y->idx].ir)
		return -1;
	return y->idx;
}

/* use, kill (always written), mod (maybe written) and the registers its
 * fields name of an instruction outside an IT block. 0 when the
 * instruction is not one this pass knows. */
static int op_regs(const struct peep *P, const struct thumb_mi *m, uint32_t *u, uint32_t *k, uint32_t *md,
		   uint32_t *rf)
{
	uint32_t use = 0, def = 0, fk = 0, fm = 0, ref = 0;
	unsigned rd = m->rd, rn = m->rn, rm = m->rm, ra = m->ra;
	int reg = (m->flags & CMF_REG) != 0, wb = (m->flags & CMF_W) != 0;
	switch (m->op) {
	case CM_LSL_I:
		use = B(rm), def = B(rd), fk = FL_NZ, fm = m->imm ? FL_CV : 0;
		break;
	case CM_LSR_I: case CM_ASR_I:
		use = B(rm), def = B(rd), fk = FL_NZ, fm = FL_CV;
		break;
	case CM_ADD_R: case CM_SUB_R: use = B(rn) | B(rm), def = B(rd), fk = FL; break;
	case CM_ADD_I3: case CM_SUB_I3: use = B(rn), def = B(rd), fk = FL; break;
	case CM_MOV_I: def = B(rd), fk = FL_NZ; break;
	case CM_CMP_I: use = B(rd), fk = FL; break;
	case CM_ADD_I8: case CM_SUB_I8: use = def = B(rd), fk = FL; break;
	case CM_AND: case CM_EOR: case CM_ORR: case CM_BIC: case CM_MUL:
		use = B(rd) | B(rm), def = B(rd), fk = FL_NZ;
		break;
	case CM_LSL_R: case CM_LSR_R: case CM_ASR_R: case CM_ROR:
		use = B(rd) | B(rm), def = B(rd), fk = FL_NZ, fm = FL_CV;
		break;
	case CM_ADC: case CM_SBC: use = B(rd) | B(rm) | FL_CV, def = B(rd), fk = FL; break;
	case CM_MVN: use = B(rm), def = B(rd), fk = FL_NZ; break;
	case CM_RSB: use = B(rm), def = B(rd), fk = FL; break;
	case CM_TST: use = B(rd) | B(rm), fk = FL_NZ; break;
	case CM_CMP_R: case CM_CMN: case CM_CMP_HI: use = B(rd) | B(rm), fk = FL; break;
	case CM_ADD_HI:
		if (rd == RPC)
			return 0;
		use = B(rd) | B(rm), def = B(rd);
		break;
	case CM_MOV_HI:
		if (rd == RPC)
			return 0;
		use = B(rm), def = B(rd);
		break;
	case CM_STR_R: case CM_STRH_R: case CM_STRB_R: use = B(rd) | B(rn) | B(rm); break;
	case CM_LDRSB_R: case CM_LDR_R: case CM_LDRH_R: case CM_LDRB_R: case CM_LDRSH_R:
		use = B(rn) | B(rm), def = B(rd);
		break;
	case CM_STR_I: case CM_STRB_I: case CM_STRH_I: use = B(rd) | B(rn); break;
	case CM_LDR_I: case CM_LDRB_I: case CM_LDRH_I: use = B(rn), def = B(rd); break;
	case CM_STR_SP: use = B(rd) | B(RSP); break;
	case CM_LDR_SP: use = B(RSP), def = B(rd); break;
	case CM_ADD_RSP: use = B(RSP), def = B(rd); break;
	case CM_ADD_SP: case CM_SUB_SP: use = def = B(RSP); break;
	case CM_SXTH: case CM_SXTB: case CM_UXTH: case CM_UXTB: case CM_REV: case CM_REV16: case CM_REVSH:
		use = B(rm), def = B(rd);
		break;
	case CM_PUSH:
		use = (m->list & 0xffu) | (m->list & 0x4000 ? B(RLR) : 0) | B(RSP), def = B(RSP);
		ref = m->list & 0xffu;
		break;
	case CM_POP:
		use = B(RSP), def = (m->list & 0xffu) | B(RSP);
		ref = m->list & 0xffu;
		if (m->list & 0x8000)
			use |= P->ret_use;
		break;
	case CM_STM: use = B(rn) | (m->list & 0xffu), def = B(rn); break;
	case CM_LDM: use = B(rn), def = (m->list & 0xffu) | (m->list & B(rn) ? 0 : B(rn)); break;
	case CM_BX:
		use = B(rm) | (rm == RLR ? P->ret_use : ALL_REGS | FL);
		break;
	case CM_BLX:
		use = 0xfu | B(rm), def = T_CALLER | B(RLR), fk = FL;
		break;
	case CM_CPS: case CM_NOP: case CM_WFI: case CM_WFE: case CM_SEV: case CM_YIELD: case CM_HINT:
	case CM_DSB: case CM_DMB: case CM_ISB: case CM_CLREX:
		break;
	case CM_MSR: use = B(rn) | FL, fm = FL; break;
	case CM_MRS: use = FL, def = B(rd); break;
	case CM_IT: use = cond_flags(m->cond); break;
	case CM_AND_W: case CM_BIC_W: case CM_ORR_W: case CM_ORN_W: case CM_EOR_W: case CM_ADD_W:
	case CM_ADC_W: case CM_SBC_W: case CM_SUB_W: case CM_RSB_W: case CM_TST_W: case CM_TEQ_W:
	case CM_CMP_W: case CM_CMN_W: case CM_MOV_W: case CM_MVN_W: {
		int cmp = m->op == CM_TST_W || m->op == CM_TEQ_W || m->op == CM_CMP_W || m->op == CM_CMN_W;
		int mv = m->op == CM_MOV_W || m->op == CM_MVN_W;
		int arith = m->op == CM_ADD_W || m->op == CM_ADC_W || m->op == CM_SBC_W || m->op == CM_SUB_W ||
			    m->op == CM_RSB_W || m->op == CM_CMP_W || m->op == CM_CMN_W;
		use = (mv ? 0 : B(rn)) | (reg ? B(rm) : 0);
		if (reg && m->sh == 4)
			use |= FL_CV;
		if (m->op == CM_ADC_W || m->op == CM_SBC_W)
			use |= FL_CV;
		def = cmp ? 0 : B(rd);
		if (cmp || (m->flags & CMF_S))
			fk = arith ? FL : FL_NZ, fm = arith ? 0 : FL_CV;
		break;
	}
	case CM_SHIFT_W:
		use = B(rn) | B(rm), def = B(rd);
		if (m->flags & CMF_S)
			fk = FL_NZ, fm = FL_CV;
		break;
	case CM_MOVW: def = B(rd); break;
	case CM_MOVT: use = def = B(rd); break;
	case CM_ADDW: case CM_SUBW: use = B(rn), def = B(rd); break;
	case CM_LDR_W: case CM_LDRB_W: case CM_LDRH_W: case CM_LDRSB_W: case CM_LDRSH_W:
		if (rn == RPC)
			return 0;
		use = B(rn) | (reg ? B(rm) : 0), def = B(rd) | (wb ? B(rn) : 0);
		break;
	case CM_STR_W: case CM_STRB_W: case CM_STRH_W:
		use = B(rd) | B(rn) | (reg ? B(rm) : 0), def = wb ? B(rn) : 0;
		break;
	case CM_PLD: case CM_PLI: use = B(rn) | (reg ? B(rm) : 0); break;
	case CM_LDRD: use = B(rn), def = B(rd) | B(ra) | (wb ? B(rn) : 0); break;
	case CM_STRD: use = B(rd) | B(ra) | B(rn), def = wb ? B(rn) : 0; break;
	case CM_LDM_W:
		if (m->list & 0x8000)
			return 0;
		use = B(rn), def = m->list | (wb ? B(rn) : 0);
		break;
	case CM_STM_W: use = B(rn) | m->list, def = wb ? B(rn) : 0; break;
	case CM_MUL_W: case CM_SDIV: case CM_UDIV: use = B(rn) | B(rm), def = B(rd); break;
	case CM_MLA: case CM_MLS: use = B(rn) | B(rm) | B(ra), def = B(rd); break;
	case CM_UMULL: case CM_SMULL: use = B(rn) | B(rm), def = B(rd) | B(ra); break;
	case CM_UMLAL: case CM_SMLAL: use = B(rn) | B(rm) | B(rd) | B(ra), def = B(rd) | B(ra); break;
	case CM_BFI: use = B(rd) | B(rn), def = B(rd); break;
	case CM_BFC: use = def = B(rd); break;
	case CM_UBFX: case CM_SBFX: use = B(rn), def = B(rd); break;
	case CM_CLZ: case CM_RBIT: case CM_REV_W: case CM_REV16_W: case CM_REVSH_W: case CM_SXTB_W:
	case CM_SXTH_W: case CM_UXTB_W: case CM_UXTH_W: case CM_SSAT: case CM_USAT:
		use = B(rm), def = B(rd);
		if (m->op == CM_SSAT || m->op == CM_USAT)
			fm = FL;   /* Q */
		break;
	case CM_LDREX: case CM_LDA: case CM_LDAEX: use = B(rn), def = B(rd); break;
	case CM_STREX: case CM_STLEX: use = B(rd) | B(rn), def = B(ra); break;
	case CM_STL: use = B(rd) | B(rn); break;
	case CM_VMOV_SR: case CM_VMSR: use = B(rd); break;
	case CM_VMOV_RS: def = B(rd); break;
	case CM_VMRS:
		if (rd == RPC)
			fk = FL;
		else
			def = B(rd);
		break;
	case CM_VSEL: use = cond_flags(m->cond); break;
	case CM_VADD: case CM_VSUB: case CM_VMUL: case CM_VNMUL: case CM_VDIV: case CM_VSQRT: case CM_VABS:
	case CM_VNEG: case CM_VMLA: case CM_VMLS: case CM_VNMLA: case CM_VNMLS: case CM_VFMA: case CM_VFMS:
	case CM_VFNMA: case CM_VFNMS: case CM_VCMP: case CM_VMOV: case CM_VMOV_I: case CM_VCVT_TOI:
	case CM_VCVT_TOF: case CM_VCVT_FIX: case CM_VMAXNM: case CM_VMINNM: case CM_VRINT:
		break;
	case CM_VLDR: case CM_VSTR: use = B(rn); break;
	case CM_VLDM: case CM_VSTM: use = B(rn), def = wb ? B(rn) : 0; break;
	default:
		return 0;
	}
	*u = use;
	*k = def | fk;
	*md = def | fk | fm;
	*rf = ref ? ref : (use | def) & ALL_REGS & ~(uint32_t)B(RSP);
	return 1;
}

/* Is m a transfer that ends a stretch of straight-line code (a branch, a
 * call, a return)? */
static int is_transfer(const struct thumb_mi *m)
{
	if (m->kind == TK_B || m->kind == TK_BL || m->kind == TK_FARCALL)
		return 1;
	return m->kind == TK_OP &&
	       (m->op == CM_BX || m->op == CM_BLX ||
		((m->op == CM_POP || m->op == CM_LDM_W) && (m->list & 0x8000)));
}

/* Nothing falls through m. */
static int is_barrier(const struct thumb_mi *m)
{
	if (m->kind == TK_B)
		return m->cond == C_AL && !(m->flags & TB_CB);
	if (m->kind == TK_BL)
		return m->site != 0;   /* a trap stub's BL does not return */
	return m->kind == TK_OP &&
	       (m->op == CM_BX || ((m->op == CM_POP || m->op == CM_LDM_W) && (m->list & 0x8000)));
}

/* ---- the facts of one function --------------------------------------------------------- */

static int it_len(const struct thumb_mi *m)
{
	unsigned mk = (unsigned)m->imm;
	return mk & 1 ? 4 : mk & 2 ? 3 : mk & 4 ? 2 : 1;
}

/* use, kill, mod and ref of every instruction; 0 when the function holds
 * something this pass does not know (it is left as it is). */
static int facts(struct peep *P)
{
	uint32_t n = P->n;
	struct thumb *T = P->T;
	P->label_at = arena_alloc(P->a, (P->nl + 1) * sizeof *P->label_at);
	P->targeted = arena_alloc(P->a, P->nl + 1);
	P->it = arena_alloc(P->a, n + 1);
	P->use = arena_alloc(P->a, (n + 1) * sizeof *P->use);
	P->kill = arena_alloc(P->a, (n + 1) * sizeof *P->kill);
	P->mod = arena_alloc(P->a, (n + 1) * sizeof *P->mod);
	P->ref = arena_alloc(P->a, (n + 1) * sizeof *P->ref);
	for (uint32_t l = 0; l <= P->nl; l++)
		P->label_at[l] = n;
	int cover = 0;
	for (uint32_t i = 0; i < n; i++) {
		const struct thumb_mi *m = &P->mi[i];
		uint32_t u = 0, k = 0, md = 0, rf = 0;
		switch (m->kind) {
		case TK_LABEL:
			if (m->target >= P->nl || cover)
				return 0;
			P->label_at[m->target] = i;
			break;
		case TK_BLOCK: case TK_LOOP: case TK_MARK:
			break;
		case TK_B:
			if (m->target >= P->nl || cover)
				return 0;
			P->targeted[m->target] = 1;
			u = cond_flags(m->cond);
			if (m->flags & TB_CB)
				u = B(m->rn), rf = B(m->rn);
			break;
		case TK_LIT:
			if (m->rd >= 8 || m->target >= P->fn->nlits)
				return 0;
			k = md = rf = B(m->rd);
			break;
		case TK_BL: {
			if (m->site)
				break;   /* a trap stub: it reads nothing and does not return */
			int64_t c = callee_part(T, m);
			u = c >= 0 ? arg_regs(T, T->img->fns[c].ir) : 0xfu;
			k = md = (c >= 0 && P->done[c] ? P->clob[c] : RET_DEFAULT) | FL;
			break;
		}
		case TK_FARCALL:
			u = 0xfu | B(R12);
			k = md = RET_DEFAULT | FL;
			break;
		case TK_OP:
			if (is_branch_op(m->op) || !op_regs(P, m, &u, &k, &md, &rf))
				return 0;
			if (cover) {
				/* a conditional instruction: it may not write */
				P->it[i] = 1;
				cover--;
				if (m->op == CM_IT)
					return 0;
				md |= k;
				k = 0;
				if (m->op < CM_CBZ)
					md &= ~FL;   /* 16-bit ones do not set flags in an IT block */
			}
			if (m->op == CM_IT)
				cover = it_len(m);
			break;
		default:
			return 0;   /* a pool or a word: not before layout */
		}
		P->use[i] = u, P->kill[i] = k, P->mod[i] = md, P->ref[i] = rf;
	}
	if (cover)
		return 0;
	for (uint32_t l = 0; l < P->nl; l++)
		if (P->targeted[l] && P->label_at[l] == n)
			return 0;
	return 1;
}

/* The registers live after i (its successors' live-in). */
static uint32_t live_out(const struct peep *P, uint32_t i)
{
	const struct thumb_mi *m = &P->mi[i];
	uint32_t out = is_barrier(m) ? 0 : P->live[i + 1];
	if (m->kind == TK_B)
		out |= P->live[P->label_at[m->target]];
	return out;
}

static void liveness(struct peep *P)
{
	uint32_t n = P->n;
	P->live = arena_alloc(P->a, (n + 1) * sizeof *P->live);
	/* monotone: each pass only adds, so it settles; a pass per loop level */
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t i = n; i-- > 0;) {
			uint32_t in = P->use[i] | (live_out(P, i) & ~P->kill[i]);
			if (in != P->live[i]) {
				P->live[i] = in;
				changed = 1;
			}
		}
	}
}

static struct kv lit_kv(const struct thumb *T, const struct thumb_fn *fn, uint32_t l)
{
	const struct thumb_lit *L = &fn->lits[l];
	if (L->fix)
		return (struct kv){2, l};
	if (L->sym == UINT32_MAX)
		return (struct kv){1, L->value};
	const struct thumb_sym *y = &T->syms[L->sym];
	if (y->kind == TS_STATIC && T->img->statics[y->idx].space == IRS_RAM && !T->img->lib)
		return (struct kv){1, T->img->statics[y->idx].addr + L->value};
	return (struct kv){2, l};
}

static int kv_eq(struct kv a, struct kv b)
{
	return a.kind && a.kind == b.kind && a.v == b.v;
}

/* m's effect on what r0-r7 hold. */
static void kv_step(const struct peep *P, uint32_t i, struct kv *kn)
{
	const struct thumb_mi *m = &P->mi[i];
	struct kv nv = {0, 0};
	int set = -1;
	if (m->kind == TK_LIT) {
		nv = lit_kv(P->T, P->fn, m->target);
		set = m->rd;
	} else if (m->kind == TK_OP && !P->it[i] && m->rd < 8) {
		set = m->rd;
		const struct kv *s = m->rm < 8 ? &kn[m->rm] : NULL, *t = m->rn < 8 ? &kn[m->rn] : NULL;
		switch (m->op) {
		case CM_MOV_I: nv = (struct kv){1, (uint32_t)m->imm}; break;
		case CM_MOVW: nv = (struct kv){1, (uint32_t)m->imm}; break;
		case CM_MOV_W: if (!(m->flags & CMF_REG)) nv = (struct kv){1, (uint32_t)m->imm}; break;
		case CM_MVN_W: if (!(m->flags & CMF_REG)) nv = (struct kv){1, ~(uint32_t)m->imm}; break;
		case CM_MOVT:
			if (kn[m->rd].kind == 1)
				nv = (struct kv){1, (kn[m->rd].v & 0xffff) | (uint32_t)m->imm << 16};
			break;
		case CM_LSL_I:
			if (s && s->kind == 1 && m->imm < 32)
				nv = (struct kv){1, s->v << m->imm};
			else if (s && m->imm == 0)
				nv = *s;
			break;
		case CM_MVN: if (s && s->kind == 1) nv = (struct kv){1, ~s->v}; break;
		case CM_RSB: if (s && s->kind == 1) nv = (struct kv){1, 0u - s->v}; break;
		case CM_ADD_I8: if (kn[m->rd].kind == 1) nv = (struct kv){1, kn[m->rd].v + (uint32_t)m->imm}; break;
		case CM_SUB_I8: if (kn[m->rd].kind == 1) nv = (struct kv){1, kn[m->rd].v - (uint32_t)m->imm}; break;
		case CM_ADD_I3: if (t && t->kind == 1) nv = (struct kv){1, t->v + (uint32_t)m->imm}; break;
		case CM_SUB_I3: if (t && t->kind == 1) nv = (struct kv){1, t->v - (uint32_t)m->imm}; break;
		case CM_MOV_HI: if (s) nv = *s; break;
		case CM_ADD_W: case CM_SUB_W:
			if (!(m->flags & CMF_REG) && t && t->kind == 1)
				nv = (struct kv){1, m->op == CM_ADD_W ? t->v + (uint32_t)m->imm : t->v - (uint32_t)m->imm};
			break;
		case CM_ADDW: case CM_SUBW:
			if (t && t->kind == 1)
				nv = (struct kv){1, m->op == CM_ADDW ? t->v + (uint32_t)m->imm : t->v - (uint32_t)m->imm};
			break;
		default:
			set = -1;
			break;
		}
	}
	for (int r = 0; r < 8; r++)
		if (P->mod[i] & B(r))
			kn[r] = (struct kv){0, 0};
	if (set >= 0)
		kn[set] = nv;
}

static void kv_meet(struct kv *a, uint8_t *top, const struct kv *b)
{
	if (*top) {
		memcpy(a, b, 8 * sizeof *a);
		*top = 0;
		return;
	}
	for (int r = 0; r < 8; r++)
		if (!kv_eq(a[r], b[r]))
			a[r] = (struct kv){0, 0};
}

/* What r0-r7 hold before each instruction: at a label a branch targets,
 * the meet of the fall-through and every branch to it, iterated from
 * "anything" to a fixed point (or nothing known at the labels after
 * PEEP_KNOWN_ROUNDS passes). */
static void known(struct peep *P)
{
	uint32_t n = P->n, nl = P->nl;
	P->kin = arena_alloc(P->a, (n + 1) * 8 * sizeof *P->kin);
	struct kv *lin = arena_alloc(P->a, (nl + 1) * 8 * sizeof *lin);
	struct kv *nw = arena_alloc(P->a, (nl + 1) * 8 * sizeof *nw);
	uint8_t *top = arena_alloc(P->a, nl + 1), *ntop = arena_alloc(P->a, nl + 1);
	memset(top, 1, nl + 1);
	int settled = 0;
	for (int round = 0; round <= PEEP_KNOWN_ROUNDS && !settled; round++) {
		int last = round == PEEP_KNOWN_ROUNDS;
		if (last) {
			memset(top, 0, nl + 1);
			memset(lin, 0, (nl + 1) * 8 * sizeof *lin);
		}
		memset(ntop, 1, nl + 1);
		memset(nw, 0, (nl + 1) * 8 * sizeof *nw);
		struct kv kn[8];
		memset(kn, 0, sizeof kn);
		int dead = 0;
		for (uint32_t i = 0; i < n; i++) {
			const struct thumb_mi *m = &P->mi[i];
			if (m->kind == TK_LABEL && P->targeted[m->target]) {
				uint32_t l = m->target;
				if (!dead)
					kv_meet(&nw[8 * l], &ntop[l], kn);
				if (dead && top[l]) {
					dead = 1;
				} else {
					uint8_t t = (uint8_t)dead;
					if (!top[l])
						kv_meet(kn, &t, &lin[8 * l]);
					dead = 0;
				}
			}
			memcpy(&P->kin[8 * i], kn, sizeof kn);
			if (dead)
				memset(&P->kin[8 * i], 0, sizeof kn);
			if (dead || m->kind == TK_LABEL)
				continue;
			if (m->kind == TK_B)
				kv_meet(&nw[8 * m->target], &ntop[m->target], kn);
			kv_step(P, i, kn);
			if (is_barrier(m))
				dead = 1;
		}
		memset(&P->kin[8 * n], 0, sizeof kn);
		settled = last || (!memcmp(ntop, top, nl + 1) && !memcmp(nw, lin, (nl + 1) * 8 * sizeof *nw));
		memcpy(top, ntop, nl + 1);
		memcpy(lin, nw, (nl + 1) * 8 * sizeof *nw);
	}
}

static int analyse(struct peep *P)
{
	P->n = P->fn->nmi;
	P->mi = P->fn->mi;
	P->nl = P->fn->nlabels;
	if (!facts(P))
		return 0;
	liveness(P);
	known(P);
	return 1;
}

/* ---- rewrites ------------------------------------------------------------------------------ */

/* Renames m's reads of register `from` to `to` (both low); 0 when a read
 * of it cannot be renamed alone (the field is also the one written, or
 * the read is implied: a list, a call, a return). With apply 0, only
 * says. */
static int rename_reads(struct thumb_mi *m, int from, int to, int apply)
{
	if (m->kind == TK_B) {
		if (!(m->flags & TB_CB) || m->rn != from)
			return 0;
		if (apply)
			m->rn = (uint8_t)to;
		return 1;
	}
	if (m->kind != TK_OP)
		return 0;
	int rd = 0, rn = 0, rm = 0, ra = 0;   /* the fields that read */
	int reg = (m->flags & CMF_REG) != 0;
	switch (m->op) {
	case CM_LSL_I: case CM_LSR_I: case CM_ASR_I: case CM_MVN: case CM_RSB: case CM_SXTH: case CM_SXTB:
	case CM_UXTH: case CM_UXTB: case CM_REV: case CM_REV16: case CM_REVSH: case CM_MOV_HI:
	case CM_CLZ: case CM_RBIT: case CM_REV_W: case CM_REV16_W: case CM_REVSH_W: case CM_SXTB_W:
	case CM_SXTH_W: case CM_UXTB_W: case CM_UXTH_W:
		rm = 1;
		break;
	case CM_ADD_R: case CM_SUB_R: case CM_LDRSB_R: case CM_LDR_R: case CM_LDRH_R: case CM_LDRB_R:
	case CM_LDRSH_R: case CM_SHIFT_W: case CM_MUL_W: case CM_SDIV: case CM_UDIV: case CM_UMULL:
	case CM_SMULL:
		rn = rm = 1;
		break;
	case CM_ADD_I3: case CM_SUB_I3: case CM_LDR_I: case CM_LDRB_I: case CM_LDRH_I: case CM_ADDW:
	case CM_SUBW: case CM_UBFX: case CM_SBFX: case CM_LDREX: case CM_LDA: case CM_LDAEX: case CM_BFI:
		rn = 1;
		break;
	case CM_CMP_I: case CM_STR_SP:
		rd = 1;
		break;
	case CM_TST: case CM_CMP_R: case CM_CMN: case CM_CMP_HI:
		rd = rm = 1;
		break;
	case CM_AND: case CM_EOR: case CM_ORR: case CM_BIC: case CM_MUL: case CM_ADC: case CM_SBC:
	case CM_LSL_R: case CM_LSR_R: case CM_ASR_R: case CM_ROR: case CM_ADD_HI:
		rm = 1;   /* rd is read and written: not renamed */
		break;
	case CM_STR_R: case CM_STRH_R: case CM_STRB_R:
		rd = rn = rm = 1;
		break;
	case CM_STR_I: case CM_STRB_I: case CM_STRH_I: case CM_STL:
		rd = rn = 1;
		break;
	case CM_LDR_W: case CM_LDRB_W: case CM_LDRH_W: case CM_LDRSB_W: case CM_LDRSH_W: case CM_PLD:
	case CM_PLI:
		if (m->flags & CMF_W)
			return 0;
		rn = 1, rm = reg;
		break;
	case CM_STR_W: case CM_STRB_W: case CM_STRH_W:
		if (m->flags & CMF_W)
			return 0;
		rd = rn = 1, rm = reg;
		break;
	case CM_STRD:
		if (m->flags & CMF_W)
			return 0;
		rd = rn = ra = 1;
		break;
	case CM_LDRD:
		if (m->flags & CMF_W)
			return 0;
		rn = 1;
		break;
	case CM_MLA: case CM_MLS:
		rn = rm = ra = 1;
		break;
	case CM_STREX: case CM_STLEX:
		rd = rn = 1;
		break;
	case CM_AND_W: case CM_BIC_W: case CM_ORR_W: case CM_ORN_W: case CM_EOR_W: case CM_ADD_W:
	case CM_ADC_W: case CM_SBC_W: case CM_SUB_W: case CM_RSB_W: case CM_TST_W: case CM_TEQ_W:
	case CM_CMP_W: case CM_CMN_W:
		rn = 1, rm = reg;
		break;
	case CM_MOV_W: case CM_MVN_W:
		rm = reg;
		break;
	case CM_SSAT: case CM_USAT:
		rm = 1;
		break;
	case CM_VMOV_SR: case CM_VMSR:
		rd = 1;
		break;
	case CM_VLDR: case CM_VSTR:
		rn = 1;
		break;
	default:
		return 0;
	}
	/* two-address: rd is read and written, so its read cannot be renamed */
	switch (m->op) {
	case CM_AND: case CM_EOR: case CM_ORR: case CM_BIC: case CM_MUL: case CM_ADC: case CM_SBC:
	case CM_LSL_R: case CM_LSR_R: case CM_ASR_R: case CM_ROR: case CM_ADD_HI: case CM_BFI:
		if (m->rd == from)
			return 0;
		break;
	default:
		break;
	}
	int any = (rd && m->rd == from) || (rn && m->rn == from) || (rm && m->rm == from) || (ra && m->ra == from);
	if (!any)
		return 0;
	if (apply) {
		if (rd && m->rd == from)
			m->rd = (uint8_t)to;
		if (rn && m->rn == from)
			m->rn = (uint8_t)to;
		if (rm && m->rm == from)
			m->rm = (uint8_t)to;
		if (ra && m->ra == from)
			m->ra = (uint8_t)to;
	}
	return 1;
}

static int is_marker(const struct thumb_mi *m)
{
	return m->kind == TK_BLOCK || m->kind == TK_LOOP || m->kind == TK_MARK;
}

/* A definition of a constant at j: a literal's load, or MOVS, MOV.W,
 * MVN.W, MOVW, and with the instruction after MOVS that makes the rest of
 * thumb_imm's two-instruction constants. Its length and value, or 0. */
static uint32_t site(const struct peep *P, uint32_t j, struct kv *val)
{
	const struct thumb_mi *m = &P->mi[j];
	if (P->it[j] || m->pro || m->rd >= 8)
		return 0;
	if (m->kind == TK_LIT) {
		if (m->fix)
			return 0;
		*val = lit_kv(P->T, P->fn, m->target);
		return 1;
	}
	if (m->kind != TK_OP)
		return 0;
	uint32_t v;
	switch (m->op) {
	case CM_MOV_I: case CM_MOVW: v = (uint32_t)m->imm; break;
	case CM_MOV_W: if (m->flags & (CMF_REG | CMF_S)) return 0; v = (uint32_t)m->imm; break;
	case CM_MVN_W: if (m->flags & (CMF_REG | CMF_S)) return 0; v = ~(uint32_t)m->imm; break;
	default: return 0;
	}
	*val = (struct kv){1, v};
	if (m->op != CM_MOV_I || j + 1 >= P->n || P->it[j + 1])
		return 1;
	const struct thumb_mi *x = &P->mi[j + 1];
	if (x->kind != TK_OP || x->rd != m->rd || x->pro)
		return 1;
	if (x->op == CM_LSL_I && x->rm == m->rd && x->imm > 0 && x->imm < 32)
		val->v = v << x->imm;
	else if (x->op == CM_MVN && x->rm == m->rd)
		val->v = ~v;
	else if (x->op == CM_RSB && x->rm == m->rd)
		val->v = 0u - v;
	else if (x->op == CM_ADD_I8)
		val->v = v + (uint32_t)x->imm;
	else
		return 1;
	return 2;
}

/* Can the definition at [j, j + len) of rd be left out, its readers up
 * to rd's next definition renamed to rk, which holds the same value
 * there (rk == rd: it holds it already, nothing is renamed)? The readers
 * go to rd_at (at most PEEP_MAX_READERS). */
static int window(const struct peep *P, uint32_t j, uint32_t len, int rd, int rk, uint32_t *rd_at, uint32_t *nr)
{
	uint32_t fw = 0;
	for (uint32_t k = j; k < j + len; k++)
		fw |= P->mod[k] & FL;
	if (fw & P->live[j + len])
		return 0;
	*nr = 0;
	if (rk == rd)
		return 1;
	for (uint32_t i = j + len; i < P->n; i++) {
		struct thumb_mi *m = &P->mi[i];
		if (is_marker(m))
			continue;
		if (m->kind == TK_LABEL || P->it[i] || (m->kind == TK_OP && m->op == CM_IT))
			return !(P->live[i] & B(rd));
		if (P->use[i] & B(rd)) {
			if (!rename_reads(m, rd, rk, 0) || *nr == PEEP_MAX_READERS)
				return 0;
			/* a read the fields do not name (a call's argument, a return) */
			if ((P->use[i] & B(rd)) && !(P->ref[i] & B(rd)))
				return 0;
			rd_at[(*nr)++] = i;
		}
		if (P->kill[i] & B(rd))
			return 1;
		if ((P->mod[i] & (B(rk) | B(rd))) || is_transfer(m))
			return !(live_out(P, i) & B(rd));
	}
	return 1;
}

/* window()'s question across branches and labels, for a definition of
 * the constant val: every reader of rd the definition at j reaches before
 * rd is written again finds both rd and rk holding val there (whichever
 * way it was reached) and can name rk instead. At most PEEP_MAX_WALK
 * instructions are visited. */
static int walk(const struct peep *P, uint32_t j, uint32_t len, int rd, int rk, struct kv val, uint32_t *rd_at,
		uint32_t *nr)
{
	uint32_t fw = 0;
	for (uint32_t k = j; k < j + len; k++)
		fw |= P->mod[k] & FL;
	if ((fw & P->live[j + len]) || rk == rd)
		return 0;
	*nr = 0;
	uint8_t *seen = arena_alloc(P->a, P->n + 1);
	uint32_t *stack = arena_alloc(P->a, (P->n + 2) * sizeof *stack);
	uint32_t sp = 0, steps = 0;
	stack[sp++] = j + len;
	while (sp) {
		uint32_t i = stack[--sp];
		if (i >= P->n || seen[i])
			continue;
		seen[i] = 1;
		if (++steps > PEEP_MAX_WALK)
			return 0;
		struct thumb_mi *m = &P->mi[i];
		if (P->it[i] || (m->kind == TK_OP && m->op == CM_IT)) {
			if (P->live[i] & B(rd))
				return 0;
			continue;
		}
		if (P->use[i] & B(rd)) {
			if (!(P->ref[i] & B(rd)) || !rename_reads(m, rd, rk, 0) || !kv_eq(P->kin[8 * i + rd], val) ||
			    !kv_eq(P->kin[8 * i + rk], val) || *nr == PEEP_MAX_READERS)
				return 0;
			rd_at[(*nr)++] = i;
		}
		if (P->kill[i] & B(rd))
			continue;
		if (P->mod[i] & B(rd))
			return 0;
		if (m->kind == TK_B)
			stack[sp++] = P->label_at[m->target];
		if (!is_barrier(m))
			stack[sp++] = i + 1;
	}
	return 1;
}

static void drop(struct peep *P, uint32_t j, uint32_t len)
{
	for (uint32_t k = j; k < j + len; k++) {
		struct thumb_mi *m = &P->mi[k];
		uint8_t pro = m->pro;
		uint32_t file = m->file, pos = m->pos;
		memset(m, 0, sizeof *m);
		m->kind = TK_MARK;           /* removed by compact() */
		m->target = UINT32_MAX;
		m->pro = pro, m->file = file, m->pos = pos;
	}
}

static void compact(struct peep *P)
{
	struct thumb_fn *fn = P->fn;
	uint32_t w = 0;
	for (uint32_t i = 0; i < fn->nmi; i++)
		if (!(fn->mi[i].kind == TK_MARK && fn->mi[i].target == UINT32_MAX))
			fn->mi[w++] = fn->mi[i];
	fn->nmi = w;
}

/* A known value's definition at j left out: rd holds it already, or
 * another register does and rd's readers read that one instead. */
static int rewrite_copies(struct peep *P)
{
	uint32_t at[PEEP_MAX_READERS], nr;
	for (uint32_t j = 0; j < P->n; j++) {
		struct kv val;
		uint32_t len = site(P, j, &val);
		if (!len || !val.kind)
			continue;
		const struct kv *kn = &P->kin[8 * j];
		int rd = P->mi[j].rd;
		for (int pass = 0; pass < 2; pass++)
			for (int rk = 0; rk < 8; rk++) {
				if ((pass == 0) != (rk == rd) || !kv_eq(kn[rk], val))
					continue;
				if (!window(P, j, len, rd, rk, at, &nr) && !walk(P, j, len, rd, rk, val, at, &nr))
					continue;
				for (uint32_t k = 0; k < nr; k++)
					rename_reads(&P->mi[at[k]], rd, rk, 1);
				drop(P, j, len);
				return 1;
			}
	}
	return 0;
}

/* The source of a register copy at j (mov rd, rm; adds rd, rm, #0; movs
 * rd, rm), both low; else -1. */
static int copy_source(const struct peep *P, uint32_t j)
{
	const struct thumb_mi *m = &P->mi[j];
	if (m->kind != TK_OP || P->it[j] || m->pro || m->rd >= 8)
		return -1;
	if ((m->op == CM_MOV_HI || (m->op == CM_LSL_I && m->imm == 0)) && m->rm < 8)
		return m->rm;
	if (m->op == CM_ADD_I3 && m->imm == 0 && m->rn < 8)
		return m->rn;
	if (m->op == CM_MOV_W && (m->flags & CMF_REG) && !(m->flags & CMF_S) && m->shn == 0 && m->sh == 0 &&
	    m->rm < 8)
		return m->rm;
	return -1;
}

/* A copy rd <- rm left out, rd's readers reading rm (which nothing
 * changes before them); a copy of a register to itself left out. */
static int rewrite_moves(struct peep *P)
{
	uint32_t at[PEEP_MAX_READERS], nr;
	for (uint32_t j = 0; j < P->n; j++) {
		int rs = copy_source(P, j);
		if (rs < 0)
			continue;
		int rd = P->mi[j].rd;
		if (!window(P, j, 1, rd, rs, at, &nr))
			continue;
		for (uint32_t k = 0; k < nr; k++)
			rename_reads(&P->mi[at[k]], rd, rs, 1);
		drop(P, j, 1);
		return 1;
	}
	return 0;
}

/* adds rx, ra, rb and right after it a load or store at [rx, #0], rx
 * read by nothing after: the access at [ra, rb]. */
static int rewrite_addr(struct peep *P)
{
	for (uint32_t j = 0; j + 1 < P->n; j++) {
		struct thumb_mi *m = &P->mi[j];
		if (m->kind != TK_OP || m->op != CM_ADD_R || P->it[j] || m->pro || (P->mod[j] & FL & P->live[j + 1]))
			continue;
		uint32_t k = j + 1;
		while (k < P->n && is_marker(&P->mi[k]))
			k++;
		if (k >= P->n || P->it[k])
			continue;
		struct thumb_mi *x = &P->mi[k];
		static const struct { uint8_t imm, reg; } ops[] = {
			{CM_LDR_I, CM_LDR_R}, {CM_LDRB_I, CM_LDRB_R}, {CM_LDRH_I, CM_LDRH_R},
			{CM_STR_I, CM_STR_R}, {CM_STRB_I, CM_STRB_R}, {CM_STRH_I, CM_STRH_R},
		};
		int op = -1;
		for (size_t q = 0; q < sizeof ops / sizeof *ops; q++)
			if (x->kind == TK_OP && x->op == ops[q].imm)
				op = ops[q].reg;
		int store = op == CM_STR_R || op == CM_STRB_R || op == CM_STRH_R;
		if (op < 0 || x->imm != 0 || x->rn != m->rd || (store && x->rd == m->rd))
			continue;
		/* rx dead after the access (a load into rx writes it) */
		if (!(P->kill[k] & B(m->rd)) && (live_out(P, k) & B(m->rd)))
			continue;
		x->op = (uint8_t)op;
		x->rn = m->rn;
		x->rm = m->rm;
		drop(P, j, 1);
		return 1;
	}
	return 0;
}

/* The offset form of a load or store at [rx, #o] with o + k for its
 * base rb: 1 and m rewritten (apply), or 0 when o + k does not encode. */
static int offset_access(const struct thumb *T, struct thumb_mi *m, int rx, int rb, int32_t k, int apply)
{
	if (m->kind != TK_OP || m->rn != rx)
		return 0;
	uint32_t sz, lim;
	int w;
	switch (m->op) {
	case CM_LDR_I: case CM_STR_I: sz = 4, lim = 124, w = 0; break;
	case CM_LDRH_I: case CM_STRH_I: sz = 2, lim = 62, w = 0; break;
	case CM_LDRB_I: case CM_STRB_I: sz = 1, lim = 31, w = 0; break;
	case CM_LDR_W: case CM_STR_W: case CM_LDRH_W: case CM_STRH_W: case CM_LDRB_W: case CM_STRB_W:
	case CM_LDRSB_W: case CM_LDRSH_W:
		if (m->flags & (CMF_REG | CMF_W | CMF_T))
			return 0;
		sz = 1, lim = 4095, w = 1;
		break;
	default:
		return 0;
	}
	/* a store of rx itself keeps rx as its value */
	int store = m->op == CM_STR_I || m->op == CM_STRH_I || m->op == CM_STRB_I || m->op == CM_STR_W ||
		    m->op == CM_STRH_W || m->op == CM_STRB_W;
	if (store && m->rd == rx)
		return 0;
	int64_t o = (int64_t)m->imm + k;
	if (o < 0)
		return 0;
	int op = m->op;
	if (!w && ((uint64_t)o > lim || o % sz)) {
		if (!T->v8m || o > 4095)
			return 0;
		static const uint8_t wide[][2] = {{CM_LDR_I, CM_LDR_W}, {CM_STR_I, CM_STR_W}, {CM_LDRH_I, CM_LDRH_W},
						  {CM_STRH_I, CM_STRH_W}, {CM_LDRB_I, CM_LDRB_W}, {CM_STRB_I, CM_STRB_W}};
		for (size_t q = 0; q < sizeof wide / sizeof *wide; q++)
			if (wide[q][0] == m->op)
				op = wide[q][1];
	} else if ((uint64_t)o > lim) {
		return 0;
	}
	if (apply) {
		if (op != m->op) {
			m->op = (uint8_t)op;
			m->flags = CMF_P | CMF_U;
		}
		m->rn = (uint8_t)rb;
		m->imm = (int32_t)o;
	}
	return 1;
}

/* rx = rb + k (adds rx, rb, #k; or mov rx, rb and adds rx, #k) whose
 * every reader up to rx's next definition is a load or store at [rx, #o]:
 * those at [rb, #o + k], the addition left out, while rb is unchanged. */
static int rewrite_offset(struct peep *P)
{
	for (uint32_t j = 0; j < P->n; j++) {
		struct thumb_mi *m = &P->mi[j];
		if (m->kind != TK_OP || P->it[j] || m->pro || m->rd >= 8)
			continue;
		int rx = m->rd, rb;
		int32_t k;
		uint32_t len = 1;
		if (m->op == CM_ADD_I3 && m->rn < 8 && m->rn != rx) {
			rb = m->rn, k = m->imm;
		} else if (m->op == CM_MOV_HI && m->rm < 8 && m->rm != rx && j + 1 < P->n && !P->it[j + 1] &&
			   P->mi[j + 1].kind == TK_OP && P->mi[j + 1].op == CM_ADD_I8 && P->mi[j + 1].rd == rx &&
			   !P->mi[j + 1].pro) {
			rb = m->rm, k = P->mi[j + 1].imm, len = 2;
		} else {
			continue;
		}
		uint32_t fw = 0;
		for (uint32_t q = j; q < j + len; q++)
			fw |= P->mod[q] & FL;
		if (fw & P->live[j + len])
			continue;
		uint32_t at[PEEP_MAX_READERS], nr = 0;
		int ok = 0;
		for (uint32_t i = j + len; i < P->n; i++) {
			struct thumb_mi *x = &P->mi[i];
			if (is_marker(x))
				continue;
			if (x->kind == TK_LABEL || P->it[i] || (x->kind == TK_OP && x->op == CM_IT)) {
				ok = !(P->live[i] & B(rx));
				break;
			}
			if (P->use[i] & B(rx)) {
				if (!offset_access(P->T, x, rx, rb, k, 0) || nr == PEEP_MAX_READERS)
					break;
				at[nr++] = i;
			}
			if (P->kill[i] & B(rx)) {
				ok = 1;
				break;
			}
			if ((P->mod[i] & (B(rb) | B(rx))) || is_transfer(x)) {
				ok = !(live_out(P, i) & B(rx));
				break;
			}
			if (i + 1 == P->n)
				ok = 1;
		}
		if (!ok || !nr)
			continue;
		for (uint32_t q = 0; q < nr; q++)
			offset_access(P->T, &P->mi[at[q]], rx, rb, k, 1);
		drop(P, j, len);
		return 1;
	}
	return 0;
}

/* str rt, [sp, #o] and right after it ldr rl, [sp, #o]: the load goes
 * (rl == rt) or is `mov rl, rt`. */
static int rewrite_spill(struct peep *P)
{
	for (uint32_t j = 0; j + 1 < P->n; j++) {
		struct thumb_mi *m = &P->mi[j];
		if (m->kind != TK_OP || m->op != CM_STR_SP || P->it[j])
			continue;
		uint32_t k = j + 1;
		while (k < P->n && is_marker(&P->mi[k]))
			k++;
		if (k >= P->n || P->it[k])
			continue;
		struct thumb_mi *x = &P->mi[k];
		if (x->kind != TK_OP || x->op != CM_LDR_SP || x->imm != m->imm || x->fix != m->fix)
			continue;
		if (x->rd == m->rd) {
			drop(P, k, 1);
			return 1;
		}
		uint8_t rd = x->rd, rt = m->rd, pro = x->pro;
		uint32_t file = x->file, pos = x->pos;
		memset(x, 0, sizeof *x);
		x->kind = TK_OP;
		x->op = CM_MOV_HI;
		x->rd = x->rn = rd;
		x->rm = rt;
		x->file = file, x->pos = pos, x->pro = pro;
		return 1;
	}
	return 0;
}

/* The bits of the value register r holds before instruction i, from its
 * definition in the straight code before i: a byte or halfword load or
 * extension, a logical shift right, a small constant, and or/xor/and of
 * such (at most depth levels); 32 when not known. */
static unsigned width_at(const struct peep *P, uint32_t i, int r, int depth)
{
	for (uint32_t k = i; k-- > 0;) {
		const struct thumb_mi *m = &P->mi[k];
		if (is_marker(m))
			continue;
		if (m->kind == TK_LABEL || m->kind == TK_B || P->it[k] || (m->kind == TK_OP && m->op == CM_IT))
			return 32;
		if (!(P->mod[k] & B(r)))
			continue;
		if (m->kind != TK_OP || !(P->kill[k] & B(r)) || m->rd != r)
			return 32;
		switch (m->op) {
		case CM_LDRB_I: case CM_LDRB_R: case CM_LDRB_W: case CM_UXTB: case CM_UXTB_W: return 8;
		case CM_LDRH_I: case CM_LDRH_R: case CM_LDRH_W: case CM_UXTH: case CM_UXTH_W: return 16;
		case CM_LSR_I: return m->imm >= 1 && m->imm <= 32 ? 32u - (unsigned)m->imm : 32;
		case CM_MOV_I: return m->imm ? 32u - (unsigned)__builtin_clz((unsigned)m->imm) : 0;
		case CM_ORR: case CM_EOR: case CM_AND: {
			if (!depth || m->rm >= 8)
				return 32;
			unsigned a = width_at(P, k, r, depth - 1), b = width_at(P, k, m->rm, depth - 1);
			return m->op == CM_AND ? (a < b ? a : b) : (a > b ? a : b);
		}
		default:
			return 32;
		}
	}
	return 32;
}

/* uxtb/uxth of a value that fits already: a copy (rewrite_moves takes
 * it), or nothing when in place. */
static int rewrite_ext(struct peep *P)
{
	for (uint32_t j = 0; j < P->n; j++) {
		struct thumb_mi *m = &P->mi[j];
		if (m->kind != TK_OP || P->it[j] || m->pro || m->rd >= 8 || m->rm >= 8)
			continue;
		unsigned w = m->op == CM_UXTB || (m->op == CM_UXTB_W && !m->shn) ? 8
			   : m->op == CM_UXTH || (m->op == CM_UXTH_W && !m->shn) ? 16 : 0;
		if (!w || width_at(P, j, m->rm, 3) > w)
			continue;
		if (m->rd == m->rm) {
			drop(P, j, 1);
			return 1;
		}
		uint8_t rd = m->rd, rm = m->rm;
		m->op = CM_MOV_HI;
		m->rn = rd;
		m->rm = rm;
		m->flags = 0, m->shn = 0;
		return 1;
	}
	return 0;
}

/* cmp r, #0 right after the instruction that wrote r and set N and Z
 * from it, C and V read by nothing after: the compare goes. */
static int rewrite_cmp0(struct peep *P)
{
	for (uint32_t j = 1; j < P->n; j++) {
		struct thumb_mi *m = &P->mi[j];
		if (m->kind != TK_OP || m->op != CM_CMP_I || m->imm || P->it[j] || m->pro || m->rd >= 8 ||
		    (live_out(P, j) & FL_CV))
			continue;
		uint32_t k = j;
		while (k-- > 0 && is_marker(&P->mi[k]))
			;
		if (k >= j || P->it[k])
			continue;
		const struct thumb_mi *x = &P->mi[k];
		if (x->kind != TK_OP || x->rd != m->rd || !(P->kill[k] & FL_NZ) || !(P->kill[k] & B(m->rd)) ||
		    x->op == CM_IT)
			continue;
		drop(P, j, 1);
		return 1;
	}
	return 0;
}

/* The next instruction after j that is not a marker, or P->n. */
static uint32_t next_real(const struct peep *P, uint32_t j)
{
	while (++j < P->n && is_marker(&P->mi[j]))
		;
	return j;
}

/* ARMv8-M Main: a test that every bit of K is set, `and.w rx, ry, #K ;
 * cmp.w rx, #K ; beq/bne`, rx dead after the branch and the flags too, as
 * `mvns rx, ry ; tst.w rx, #K`: ry & K == K exactly when ~ry & K == 0, so
 * Z is the same; two bytes fewer, the same cycles (docs/thumb.md §6.13). */
static int rewrite_tst(struct peep *P)
{
	for (uint32_t j = 0; j + 2 < P->n; j++) {
		struct thumb_mi *a = &P->mi[j];
		if (a->kind != TK_OP || a->op != CM_AND_W || (a->flags & (CMF_REG | CMF_S)) || P->it[j] ||
		    a->pro || a->rd >= 8 || a->rn >= 8)
			continue;
		uint32_t k = next_real(P, j), b = k < P->n ? next_real(P, k) : P->n;
		if (b >= P->n)
			continue;
		struct thumb_mi *c = &P->mi[k];
		const struct thumb_mi *br = &P->mi[b];
		if (c->kind != TK_OP || c->op != CM_CMP_W || (c->flags & CMF_REG) || c->rn != a->rd ||
		    c->imm != a->imm || P->it[k] || br->kind != TK_B ||
		    (br->cond != C_EQ && br->cond != C_NE) || P->it[b] ||
		    (live_out(P, b) & (FL | B(a->rd))))
			continue;
		struct thumb_mi was = *a;
		memset(a, 0, sizeof *a);
		a->kind = TK_OP;
		a->op = CM_MVN;
		a->rd = was.rd;
		a->rm = was.rn;
		a->file = was.file, a->pos = was.pos;
		c->op = CM_TST_W;
		c->rd = c->rn = was.rd;
		return 1;
	}
	return 0;
}

/* A literal's load made cheaper (docs/thumb.md §6.13): from what a
 * register holds, `adds`/`subs` of a small difference (16 bits, so the
 * load's word may go), and when it is the literal's only load (its word
 * goes) `add.w`/`sub.w`/`addw`/`subw` of a larger one or `mov.w`/`mvn.w`/
 * `movw` of the number (ARMv8-M Main), or ARMv6-M's two-instruction
 * constants of thumb_imm. */
static int rewrite_lits(struct peep *P)
{
	const struct thumb *T = P->T;
	for (uint32_t j = 0; j < P->n; j++) {
		struct thumb_mi *m = &P->mi[j];
		struct kv val;
		if (m->kind != TK_LIT || !site(P, j, &val) || val.kind != 1)
			continue;
		uint32_t uses = 0;
		for (uint32_t i = 0; i < P->n; i++)
			uses += P->mi[i].kind == TK_LIT && P->mi[i].target == m->target;
		int fl_dead = !(P->live[j + 1] & FL);
		const struct kv *kn = &P->kin[8 * j];
		uint32_t v = val.v;
		int rd = m->rd;
		struct thumb_mi x;
		memset(&x, 0, sizeof x);
		x.kind = TK_OP;
		x.rd = (uint8_t)rd;
		x.file = m->file, x.pos = m->pos;
		int found = 0;
		/* 16 bits from rd itself or from another register */
		if (fl_dead && kn[rd].kind == 1 && kn[rd].v != v && (v - kn[rd].v <= 255 || kn[rd].v - v <= 255)) {
			x.op = v - kn[rd].v <= 255 ? CM_ADD_I8 : CM_SUB_I8;
			x.rn = (uint8_t)rd;
			x.imm = (int32_t)(x.op == CM_ADD_I8 ? v - kn[rd].v : kn[rd].v - v);
			found = 1;
		}
		for (int r = 0; r < 8 && !found && fl_dead; r++)
			if (r != rd && kn[r].kind == 1 && kn[r].v != v && (v - kn[r].v <= 7 || kn[r].v - v <= 7)) {
				x.op = v - kn[r].v <= 7 ? CM_ADD_I3 : CM_SUB_I3;
				x.rn = (uint8_t)r;
				x.imm = (int32_t)(x.op == CM_ADD_I3 ? v - kn[r].v : kn[r].v - v);
				found = 1;
			}
		if (!found && uses != 1)
			continue;
		/* ARMv8-M Main: 32 bits from a register, or the number itself */
		for (int r = 0; r < 8 && !found && T->v8m; r++) {
			if (kn[r].kind != 1)
				continue;
			uint32_t d = v - kn[r].v;
			if (thumb_mod_imm(d) || thumb_mod_imm(0u - d)) {
				x.op = thumb_mod_imm(d) ? CM_ADD_W : CM_SUB_W;
				x.imm = (int32_t)(x.op == CM_ADD_W ? d : 0u - d);
			} else if (d <= 4095 || 0u - d <= 4095) {
				x.op = d <= 4095 ? CM_ADDW : CM_SUBW;
				x.imm = (int32_t)(x.op == CM_ADDW ? d : 0u - d);
			} else {
				continue;
			}
			x.rn = (uint8_t)r;
			found = 1;
		}
		if (!found && T->v8m) {
			if (thumb_mod_imm(v))
				x.op = CM_MOV_W, x.imm = (int32_t)v;
			else if (thumb_mod_imm(~v))
				x.op = CM_MVN_W, x.imm = (int32_t)~v;
			else if (v <= 0xffff)
				x.op = CM_MOVW, x.imm = (int32_t)v;
			found = x.op != 0;
		}
		if (found) {
			*m = x;
			return 1;
		}
		/* ARMv6-M: movs and lsls, mvns, adds or negs, when the flags are dead */
		if (T->v8m || !fl_dead)
			continue;
		struct thumb_mi y = x;
		x.op = CM_MOV_I;
		int tz = v ? __builtin_ctz(v) : 0;
		if (~v <= 255)
			x.imm = (int32_t)~v, y.op = CM_MVN, y.rm = (uint8_t)rd;
		else if ((v >> tz) <= 255)
			x.imm = (int32_t)(v >> tz), y.op = CM_LSL_I, y.rm = (uint8_t)rd, y.imm = tz;
		else if (v <= 510)
			x.imm = 255, y.op = CM_ADD_I8, y.rn = (uint8_t)rd, y.imm = (int32_t)(v - 255);
		else if (0u - v <= 255)
			x.imm = (int32_t)(0u - v), y.op = CM_RSB, y.rm = (uint8_t)rd;
		else
			continue;
		*m = x;
		struct thumb_fn *fn = P->fn;
		struct thumb_mi *nm = arena_alloc(T->a, (fn->nmi + 2) * sizeof *nm);
		memcpy(nm, fn->mi, (j + 1) * sizeof *nm);
		nm[j + 1] = y;
		memcpy(nm + j + 2, fn->mi + j + 1, (fn->nmi - j - 1) * sizeof *nm);
		fn->mi = nm;
		fn->nmi++;
		fn->capmi = fn->nmi;
		return 1;
	}
	return 0;
}

/* An instruction without effects but on registers whose result no one
 * reads: a constant, a literal, data processing (not a load: an io
 * register's read may matter). */
static int rewrite_dead(struct peep *P)
{
	for (uint32_t j = 0; j < P->n; j++) {
		struct thumb_mi *m = &P->mi[j];
		if (P->it[j] || m->pro)
			continue;
		int pure = m->kind == TK_LIT;
		if (m->kind == TK_OP)
			switch (m->op) {
			case CM_LSL_I: case CM_LSR_I: case CM_ASR_I: case CM_ADD_R: case CM_SUB_R: case CM_ADD_I3:
			case CM_SUB_I3: case CM_MOV_I: case CM_ADD_I8: case CM_SUB_I8: case CM_AND: case CM_EOR:
			case CM_ORR: case CM_BIC: case CM_MVN: case CM_RSB: case CM_MUL: case CM_MOV_HI:
			case CM_SXTH: case CM_SXTB: case CM_UXTH: case CM_UXTB: case CM_REV: case CM_REV16:
			case CM_REVSH: case CM_AND_W: case CM_BIC_W: case CM_ORR_W: case CM_ORN_W: case CM_EOR_W:
			case CM_ADD_W: case CM_SUB_W: case CM_RSB_W: case CM_MOV_W: case CM_MVN_W: case CM_MOVW:
			case CM_ADDW: case CM_SUBW: case CM_MUL_W: case CM_UBFX: case CM_SBFX: case CM_BFI:
			case CM_BFC: case CM_UXTB_W: case CM_UXTH_W: case CM_SXTB_W: case CM_SXTH_W:
				pure = m->rd < RSP && !(P->mod[j] & B(RSP));
				break;
			default:
				break;
			}
		if (!pure)
			continue;
		uint32_t out = live_out(P, j);
		if (P->mod[j] & out)
			continue;
		drop(P, j, 1);
		return 1;
	}
	return 0;
}

/* ---- promotion of a value used often into a free register -------------------------------- */

static uint32_t mi_bytes(const struct thumb_mi *m)
{
	switch (m->kind) {
	case TK_OP: return m->op > CM_IT || m->op == CM_MSR || m->op == CM_MRS || m->op == CM_DSB ||
			   m->op == CM_DMB || m->op == CM_ISB ? 4 : 2;
	case TK_LIT: case TK_B: case TK_FARCALL: return 2;
	case TK_BL: return 4;
	default: return 0;
	}
}

/* The bytes of the function's code and the literal words it loads. */
static uint32_t fn_bytes(const struct thumb_fn *fn, arena *a)
{
	uint8_t *used = arena_alloc(a, fn->nlits + 1);
	uint32_t b = 0;
	for (uint32_t i = 0; i < fn->nmi; i++) {
		b += mi_bytes(&fn->mi[i]);
		if (fn->mi[i].kind == TK_LIT && !used[fn->mi[i].target]) {
			used[fn->mi[i].target] = 1;
			b += 4;
		}
	}
	return b;
}

/* May r hold val through the whole function: one the function may use
 * without saving it, changed by no call, and either named by no
 * instruction (but the prologue's push and the epilogues' pops) and live
 * nowhere, or written only by definitions of val and not live at the
 * entry (so that it holds val wherever it is read)? 2 in the second
 * case. */
static int reg_free(const struct peep *P, int r, struct kv val)
{
	if (r >= 4 && !P->no_saves && !(P->pushed & B(r)))
		return 0;
	int sites = 0, named = 0;
	for (uint32_t i = 0; i < P->n; i++) {
		const struct thumb_mi *m = &P->mi[i];
		if (m->kind == TK_OP &&
		    (m->op == CM_PUSH || m->op == CM_POP || m->op == CM_STM_W || m->op == CM_LDM_W) &&
		    m->pro)
			continue;
		struct kv w;
		uint32_t len = m->rd == r ? site(P, i, &w) : 0;
		if (len && kv_eq(w, val)) {
			sites = 1;
			i += len - 1;
			continue;
		}
		if (P->mod[i] & B(r))
			return 0;
		named |= ((P->ref[i] | P->live[i]) & B(r)) != 0;
	}
	if (!named)
		return 1;
	return sites && !(P->live[0] & B(r)) ? 2 : 0;
}

/* Blocks of the machine code and their immediate dominators. */
struct cfg {
	uint32_t nb;
	uint32_t *start;          /* per block: its first instruction */
	uint32_t *of;             /* per instruction: its block */
	uint32_t *idom;           /* UINT32_MAX: unreachable */
	uint32_t *rpo;            /* per block: its reverse post-order number */
	uint32_t *npred, **pred;
};

static void succs(const struct peep *P, const struct cfg *G, uint32_t b, uint32_t *s, uint32_t *ns)
{
	uint32_t end = b + 1 < G->nb ? G->start[b + 1] : P->n;
	*ns = 0;
	uint32_t last = end;
	for (uint32_t i = G->start[b]; i < end; i++)
		if (!is_marker(&P->mi[i]) && P->mi[i].kind != TK_LABEL)
			last = i;
	if (last == end) {
		if (end < P->n)
			s[(*ns)++] = G->of[end];
		return;
	}
	const struct thumb_mi *m = &P->mi[last];
	if (m->kind == TK_B)
		s[(*ns)++] = G->of[P->label_at[m->target]];
	if (!is_barrier(m) && end < P->n)
		s[(*ns)++] = G->of[end];
}

static uint32_t intersect(const struct cfg *G, uint32_t a, uint32_t b)
{
	while (a != b) {
		while (G->rpo[a] > G->rpo[b])
			a = G->idom[a];
		while (G->rpo[b] > G->rpo[a])
			b = G->idom[b];
	}
	return a;
}

static void build_cfg(const struct peep *P, struct cfg *G)
{
	uint32_t n = P->n;
	G->of = arena_alloc(P->a, (n + 1) * sizeof *G->of);
	G->start = arena_alloc(P->a, (n + 1) * sizeof *G->start);
	G->nb = 0;
	int lead = 1;
	for (uint32_t i = 0; i < n; i++) {
		const struct thumb_mi *m = &P->mi[i];
		if (m->kind == TK_LABEL)
			lead = 1;
		if (lead)
			G->start[G->nb++] = i;
		lead = 0;
		G->of[i] = G->nb - 1;
		if (m->kind == TK_B || is_barrier(m))
			lead = 1;
	}
	uint32_t nb = G->nb;
	G->of[n] = nb;
	G->idom = arena_alloc(P->a, (nb + 1) * sizeof *G->idom);
	G->rpo = arena_alloc(P->a, (nb + 1) * sizeof *G->rpo);
	G->npred = arena_alloc(P->a, (nb + 1) * sizeof *G->npred);
	G->pred = arena_alloc(P->a, (nb + 1) * sizeof *G->pred);
	uint32_t s[2], ns;
	for (uint32_t b = 0; b < nb; b++) {
		succs(P, G, b, s, &ns);
		for (uint32_t k = 0; k < ns; k++)
			G->npred[s[k]]++;
	}
	for (uint32_t b = 0; b < nb; b++) {
		G->pred[b] = arena_alloc(P->a, (G->npred[b] + 1) * sizeof **G->pred);
		G->npred[b] = 0;
	}
	for (uint32_t b = 0; b < nb; b++) {
		succs(P, G, b, s, &ns);
		for (uint32_t k = 0; k < ns; k++)
			G->pred[s[k]][G->npred[s[k]]++] = b;
	}
	/* reverse post-order by an explicit stack */
	uint32_t *order = arena_alloc(P->a, (nb + 1) * sizeof *order);
	uint32_t *stack = arena_alloc(P->a, (nb + 1) * sizeof *stack);
	uint8_t *state = arena_alloc(P->a, nb + 1);
	uint32_t no = 0, sp = 0;
	for (uint32_t b = 0; b < nb; b++)
		G->rpo[b] = UINT32_MAX, G->idom[b] = UINT32_MAX;
	if (nb)
		stack[sp++] = 0, state[0] = 1;
	while (sp) {
		uint32_t b = stack[sp - 1];
		succs(P, G, b, s, &ns);
		int pushed = 0;
		for (uint32_t k = 0; k < ns && !pushed; k++)
			if (!state[s[k]]) {
				state[s[k]] = 1;
				stack[sp++] = s[k];
				pushed = 1;
			}
		if (!pushed) {
			order[no++] = b;
			sp--;
		}
	}
	for (uint32_t k = 0; k < no; k++)
		G->rpo[order[k]] = no - 1 - k;
	if (!nb)
		return;
	G->idom[0] = 0;
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t k = no; k-- > 0;) {
			uint32_t b = order[k];
			if (b == 0)
				continue;
			uint32_t d = UINT32_MAX;
			for (uint32_t p = 0; p < G->npred[b]; p++) {
				uint32_t q = G->pred[b][p];
				if (G->idom[q] == UINT32_MAX)
					continue;
				d = d == UINT32_MAX ? q : intersect(G, q, d);
			}
			if (d != G->idom[b]) {
				G->idom[b] = d;
				changed = 1;
			}
		}
	}
}

static int dominates(const struct cfg *G, uint32_t a, uint32_t b)
{
	while (b != a && b != 0 && G->idom[b] != UINT32_MAX)
		b = G->idom[b];
	return b == a;
}

/* Is block b the head of a loop (a predecessor it dominates)? */
static int loop_head(const struct cfg *G, uint32_t b)
{
	for (uint32_t p = 0; p < G->npred[b]; p++)
		if (G->idom[G->pred[b][p]] != UINT32_MAX && dominates(G, b, G->pred[b][p]))
			return 1;
	return 0;
}

static uint32_t value_key(struct kv v)
{
	return v.v * 2654435761u ^ v.kind;
}

/* Inserts the copy of the definition at [j, j + len) with rd renamed rf
 * before instruction at. */
static void insert_copy(struct peep *P, uint32_t at, uint32_t j, uint32_t len, int rf)
{
	struct thumb_fn *fn = P->fn;
	struct thumb_mi copy[2];
	for (uint32_t k = 0; k < len; k++) {
		copy[k] = P->mi[j + k];
		copy[k].rd = (uint8_t)rf;
		if (copy[k].kind == TK_OP && copy[k].rn == P->mi[j].rd)
			copy[k].rn = (uint8_t)rf;
		if (copy[k].kind == TK_OP && copy[k].rm == P->mi[j].rd)
			copy[k].rm = (uint8_t)rf;
		const struct thumb_mi *near = &fn->mi[at < fn->nmi ? at : fn->nmi - 1];
		copy[k].file = near->file, copy[k].pos = near->pos;
		copy[k].pro = 0;
	}
	struct thumb_mi *n = arena_alloc(P->T->a, (fn->nmi + len + 1) * sizeof *n);
	memcpy(n, fn->mi, at * sizeof *n);
	memcpy(n + at, copy, len * sizeof *n);
	memcpy(n + at + len, fn->mi + at, (fn->nmi - at) * sizeof *n);
	fn->mi = n;
	fn->nmi += len;
	fn->capmi = fn->nmi;
}

/* A value several definitions make, into a register the function does
 * not use, defined once where it dominates them: the definitions then go
 * (rewrite_copies), when that saves bytes. 1 when one was made. */
static int promote(struct peep *P)
{
	struct cfg G;
	build_cfg(P, &G);
	uint32_t *sites = arena_alloc(P->a, (P->n + 1) * sizeof *sites);
	uint32_t at[PEEP_MAX_READERS], nr;
	int64_t best = 0;
	uint32_t best_at = 0, best_j = 0, best_len = 0;
	int best_r = -1;
	for (uint32_t j0 = 0; j0 < P->n; j0++) {
		struct kv val;
		uint32_t len0 = site(P, j0, &val);
		if (!len0 || !val.kind || G.idom[G.of[j0]] == UINT32_MAX)
			continue;
		/* the first definition of each value only */
		int seen = 0;
		for (uint32_t k = 0; k < P->nrejected && !seen; k++)
			seen = P->rejected[k] == value_key(val);
		for (uint32_t j = 0; j < j0 && !seen; j++) {
			struct kv w;
			seen = site(P, j, &w) && kv_eq(w, val);
		}
		if (seen)
			continue;
		uint32_t ns = 0;
		for (uint32_t j = j0; j < P->n && ns < PEEP_MAX_SITES; j++) {
			struct kv w;
			if (site(P, j, &w) && kv_eq(w, val) && G.idom[G.of[j]] != UINT32_MAX)
				sites[ns++] = j;
		}
		if (ns < 2)
			continue;
		for (int rf = 0; rf < 8; rf++) {
			int fr = reg_free(P, rf, val);
			if (!fr)
				continue;
			int64_t gain = 0;
			uint32_t dom = UINT32_MAX, nd = 0, cheap = UINT32_MAX, cheap_len = 0, cheap_b = UINT32_MAX;
			for (uint32_t k = 0; k < ns; k++) {
				uint32_t j = sites[k];
				struct kv w;
				uint32_t len = site(P, j, &w);
				uint32_t b = 0;
				for (uint32_t q = j; q < j + len; q++)
					b += mi_bytes(&P->mi[q]);
				if (b < cheap_b)
					cheap = j, cheap_len = len, cheap_b = b;
				if (!window(P, j, len, P->mi[j].rd, rf, at, &nr))
					continue;
				gain += b;
				nd++;
				dom = dom == UINT32_MAX ? G.of[j] : intersect(&G, dom, G.of[j]);
			}
			if (nd < 2)
				continue;
			while (dom != 0 && loop_head(&G, dom))
				dom = G.idom[dom];
			/* the insertion point: the block's first instruction, after
			 * the prologue in the first block */
			uint32_t p = G.start[dom];
			uint32_t end = dom + 1 < G.nb ? G.start[dom + 1] : P->n;
			while (p < end && (P->mi[p].kind == TK_LABEL || is_marker(&P->mi[p]) || P->mi[p].pro == 1))
				p++;
			uint32_t fw = 0;
			for (uint32_t q = cheap; q < cheap + cheap_len; q++)
				fw |= P->mod[q] & FL;
			if (fw & P->live[p])
				continue;
			gain -= cheap_b;
			/* on a tie, a register the function writes anyway: its
			 * callers keep the others (thumb_peephole's clobbers) */
			int64_t score = gain * 2 + (fr == 2);
			if (gain > 0 && score > best) {
				best = score;
				best_at = p, best_j = cheap, best_len = cheap_len, best_r = rf;
			}
		}
	}
	if (best_r < 0)
		return 0;
	site(P, best_j, &P->promoted);
	insert_copy(P, best_at, best_j, best_len, best_r);
	return 1;
}

/* ---- a function, and the program -------------------------------------------------------- */

static void peep_fn(struct thumb *T, struct thumb_fn *fn, const uint32_t *clob, const uint8_t *done)
{
	struct peep P;
	memset(&P, 0, sizeof P);
	P.T = T;
	P.fn = fn;
	P.clob = clob;
	P.done = done;
	arena a = {0};
	P.a = &a;
	const struct ir_func *f = fn->ir;
	const struct thumb_abi *abi = &T->abi[f->mark];
	P.no_saves = (f->flags & (IRF_MAIN | IRF_START)) != 0;
	P.ret_use = B(RSP) | B(RLR) | (abi->ret >= 1 || abi->retagg ? B(R0) : 0) | (abi->ret >= 2 ? B(R1) : 0) |
		    (P.no_saves ? 0 : 0x0ff0u);
	for (uint32_t i = 0; i < fn->nmi; i++)
		if (fn->mi[i].kind == TK_OP &&
		    (fn->mi[i].op == CM_PUSH || (fn->mi[i].op == CM_STM_W && fn->mi[i].rn == RSP)) &&
		    fn->mi[i].pro == 1)
			P.pushed |= fn->mi[i].list;
	uint32_t snap_n = 0, snap_bytes = 0;
	struct thumb_mi *snap = NULL;
	struct kv snap_val = {0, 0};
	for (int round = 0; round < PEEP_MAX_ROUNDS; round++) {
		arena_reset(&a);
		if (!analyse(&P))
			break;
		if (rewrite_copies(&P) || rewrite_moves(&P) || rewrite_addr(&P) || rewrite_offset(&P) ||
		    rewrite_spill(&P) || rewrite_ext(&P) || rewrite_cmp0(&P) || rewrite_tst(&P) || rewrite_dead(&P) ||
		    rewrite_lits(&P)) {
			compact(&P);
			continue;
		}
		/* nothing more to rewrite: keep the last promotion if it paid */
		if (snap) {
			if (fn_bytes(fn, &a) >= snap_bytes) {
				fn->mi = snap;
				fn->nmi = fn->capmi = snap_n;
				if (P.nrejected < PEEP_MAX_SITES)
					P.rejected[P.nrejected++] = value_key(snap_val);
			}
			snap = NULL;
			continue;
		}
		uint32_t before = fn_bytes(fn, &a);
		struct thumb_mi *copy = arena_alloc(T->a, (fn->nmi + 1) * sizeof *copy);
		memcpy(copy, fn->mi, fn->nmi * sizeof *copy);
		uint32_t n0 = fn->nmi;
		if (!promote(&P))
			break;
		snap = copy, snap_n = n0, snap_bytes = before;
		snap_val = P.promoted;
	}
	arena_free(&a);
}

/* The registers fn's code may change, for its callers: what it writes of
 * r0-r3, r12 and lr, and what its calls change. */
static uint32_t clobbers(const struct thumb *T, const struct thumb_fn *fn, const uint32_t *clob,
			 const uint8_t *done)
{
	uint32_t c = B(RLR);
	for (uint32_t i = 0; i < fn->nmi; i++) {
		const struct thumb_mi *m = &fn->mi[i];
		switch (m->kind) {
		case TK_LIT: c |= B(m->rd); break;
		case TK_BL: {
			int64_t k = callee_part(T, m);
			c |= m->site ? 0 : k >= 0 && done[k] ? clob[k] : RET_DEFAULT;
			break;
		}
		case TK_FARCALL: c |= RET_DEFAULT; break;
		case TK_OP: {
			uint32_t u, k, md, rf;
			struct peep P;
			memset(&P, 0, sizeof P);
			if (!op_regs(&P, m, &u, &k, &md, &rf))
				return RET_DEFAULT;
			c |= md & ALL_REGS;
			if (m->op == CM_BLX)
				c |= RET_DEFAULT;
			break;
		}
		default:
			break;
		}
	}
	return c & RET_DEFAULT;
}

void thumb_peephole(struct thumb *T)
{
	struct thumb_image *img = T->img;
	if (img->opt == 2)
		return;
	uint32_t np = img->nfns;
	arena a = {0};
	uint32_t *clob = arena_alloc(&a, (np + 1) * sizeof *clob);
	uint8_t *done = arena_alloc(&a, np + 1), *state = arena_alloc(&a, np + 1);
	uint32_t *stack = arena_alloc(&a, (np + 1) * sizeof *stack);
	uint32_t *next = arena_alloc(&a, (np + 1) * sizeof *next);
	/* the functions, callees before their callers (a cycle: the first
	 * reached keeps the default) */
	for (uint32_t s = 0; s < np; s++) {
		if (!img->fns[s].ir || state[s])
			continue;
		uint32_t sp = 0;
		stack[sp++] = s, state[s] = 1, next[s] = 0;
		while (sp) {
			uint32_t f = stack[sp - 1];
			struct thumb_fn *fn = &img->fns[f];
			int descended = 0;
			while (next[f] < fn->nmi && !descended) {
				int64_t c = callee_part(T, &fn->mi[next[f]++]);
				if (c >= 0 && !state[c]) {
					state[c] = 1, next[c] = 0;
					stack[sp++] = (uint32_t)c;
					descended = 1;
				}
			}
			if (descended)
				continue;
			sp--;
			peep_fn(T, fn, clob, done);
			clob[f] = clobbers(T, fn, clob, done);
			done[f] = 1;
		}
	}
	arena_free(&a);
}
