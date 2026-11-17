/* The RV32 backend's runtime (docs/rv32.md §3, §4, §6.6, §7): the startup,
 * the trap entry with the jump table of the manifest's interrupts, the
 * trap handler and its stubs, and the helpers. Everything here is machine
 * code written out by hand; the registers a helper may change are the
 * caller-saved ones of RV32E (a0-a5, t0-t2), so one body serves every part. */

#include "rv32_impl.h"
#include "diag.h"
#include "guard.h"
#include "stacks.h"

#include <assert.h>
#include <string.h>

#define E(op, rd, rs1, rs2, imm) rv_op(T, (op), (rd), (rs1), (rs2), (int32_t)(imm))
#define T0 X_T0
#define T1 X_T1
#define T2 X_T2
#define A0 X_A0
#define A1 X_A1
#define A2 X_A2
#define A3 X_A3
#define A4 X_A4
#define A5 X_A5

static const char *const helper_names[RH__COUNT] = {
	"__mul32", "__udiv32", "__urem32", "__div32", "__rem32",
	"__mul64", "__udiv64", "__urem64", "__div64", "__rem64",
	"__ovf_umul64", "__ovf_smul64", "__shl64", "__shr64", "__sar64",
	"__spin", "__memcpy", "__fill",
};

uint32_t rv_helper(struct thumb *T, int id)
{
	struct rv32 *R = T->rvx;
	if (R->helper[id] == UINT32_MAX) {
		struct thumb_fn *cur = T->cur;
		struct thumb_fn *fn = thumb_part(T, helper_names[id], THF_HELPER);
		fn->vector = id;
		R->helper[id] = thumb_sym(T, TS_FN, thumb_part_index(T, fn));
		T->cur = cur;
	}
	return R->helper[id];
}

static const uint8_t trap_codes[IRT__COUNT] = {1, 2, 3, 4, 5, 6, 7, 5, 7, 4};
static const char *const trap_stub_names[IRT__COUNT] = {
	"__trap_overflow", "__trap_div_zero", "__trap_shift", "__trap_bounds", "__trap_unreachable",
	"__trap_cancelled", "__trap_unwrap", "__trap_unreachable", "__trap_unwrap", "__trap_bounds",
};

uint32_t rv_trap_stub(struct thumb *T, int reason)
{
	/* the reasons that share a code share a stub */
	for (int r = 0; r < reason; r++)
		if (trap_codes[r] == trap_codes[reason]) {
			reason = r;
			break;
		}
	if (T->trap_sym[reason] == UINT32_MAX) {
		struct thumb_fn *cur = T->cur;
		if (T->trap_main == UINT32_MAX) {
			struct thumb_fn *tf = thumb_part(T, "__trap", THF_RUNTIME);
			tf->vector = -2;
			T->trap_main = thumb_sym(T, TS_FN, thumb_part_index(T, tf));
		}
		struct thumb_fn *fn = thumb_part(T, trap_stub_names[reason], THF_RUNTIME);
		fn->vector = -3 - reason;
		T->trap_sym[reason] = thumb_sym(T, TS_FN, thumb_part_index(T, fn));
		T->cur = cur;
	}
	return T->trap_sym[reason];
}

/* ---- the startup (docs/rv32.md §3) -------------------------------------------------- */

/* A word loop from t0 (source, or none) to t1 up to t2. */
static void copy_loop(struct thumb *T, int copy, uint32_t words)
{
	uint32_t l = thumb_label(T);
	rv_place(T, l);
	if (copy) {
		E(RV_LW, A0, T0, 0, 0);
		E(RV_ADDI, T0, T0, 0, 4);
	}
	E(RV_SW, 0, T1, copy ? A0 : X_ZERO, 0);
	E(RV_ADDI, T1, T1, 0, 4);
	rv_b(T, RV_BLTU, T1, T2, l);
	thumb_loop_mark(T, l, words, 0);
}

void rv_emit_init(struct thumb *T, struct thumb_fn *init)
{
	struct thumb_image *img = T->img;
	struct rv32 *R = T->rvx;
	const struct mf_riscv *rv = &T->m->riscv;
	(void)init;
	/* sp takes its value whole: built in t0 first, so that the simulator's
	 * watermark never sees lui's half of it (docs/sim_rv32.md §7) */
	if (rv_simm12((int32_t)img->stack_top) || !(img->stack_top & 0xFFF)) {
		rv_li(T, X_SP, img->stack_top);
	} else {
		rv_li(T, T0, img->stack_top);
		rv_mv(T, X_SP, T0);
	}
	if (R->gpbase)   /* the statics' base (docs/rv32.md §5) */
		rv_li(T, X_GP, R->gp);
	/* the trap entry, when the program binds an interrupt: mtvec, direct */
	int bound = 0;
	for (uint32_t v = 0; v < T->ir->nvectors; v++)
		bound |= T->ir->vectors[v].fn != NULL;
	if (bound) {
		struct thumb_fn *fn = thumb_part(T, "__irq", THF_RUNTIME);
		fn->vector = -200;
		R->irq_sym = thumb_sym(T, TS_FN, thumb_part_index(T, fn));
		/* what it stacks, at most: ra, t0-t2, a0-a5 (a6, a7, t3-t6), gp and tp
		 * (emit_irq sets what it does) */
		R->irq_frame = R->e ? 48 : 80;
		if (R->lp) {
			/* a loaded core: vectored, at its table, whose every entry
			 * jumps to the trap entry (docs/rv32.md §16) */
			rv_li(T, T0, img->base | 1);
		} else {
			rv_la(T, T0, R->irq_sym, 0);
			if (R->matrix)   /* vectored: line l enters at the base + 4 l (§4.1) */
				E(RV_ORI, T0, T0, 0, 1);
		}
		rv_csr(T, RV_CSRRW, X_ZERO, T0, RV_CSR_MTVEC, 0);
	} else if (T->guard) {
		/* the guards' handler takes every exception (docs/security.md §10) */
		rv_la(T, T0, R->guard_sym, 0);
		rv_csr(T, RV_CSRRW, X_ZERO, T0, RV_CSR_MTVEC, 0);
	}
	if (img->data_size) {
		uint32_t n = img->data_size / 4;
		rv_la(T, T0, thumb_sym(T, TS_DATALOAD, 0), 0);
		rv_li(T, T1, img->data_start);
		if (n <= 3) {
			for (uint32_t k = 0; k < n; k++) {
				E(RV_LW, A0, T0, 0, 4 * k);
				E(RV_SW, 0, T1, A0, 4 * k);
			}
		} else {
			rv_addi(T, T2, T1, (int32_t)img->data_size, A0);
			copy_loop(T, 1, n);
		}
	}
	if (img->bss_size) {
		uint32_t n = img->bss_size / 4;
		rv_li(T, T1, img->bss_start);
		if (n <= 4) {
			for (uint32_t k = 0; k < n; k++)
				E(RV_SW, 0, T1, X_ZERO, 4 * k);
		} else {
			rv_addi(T, T2, T1, (int32_t)img->bss_size, A0);
			copy_loop(T, 0, n);
		}
	}
	if (img->kept_size) {
		/* the kept statics (docs/power.md §3): their initial bytes at
		 * every boot but a wake from a reset-on-wake sleep, which the
		 * manifest's WAKE_RESET tells */
		uint32_t skip = thumb_label(T);
		const struct manifest *mf = T->m;
		if (mf->wake_reset.reg) {
			rv_li(T, T0, mf->wake_reset.reg);
			E(RV_LW, T0, T0, 0, 0);
			rv_li(T, T1, mf->wake_reset.mask);
			E(RV_AND, T0, T0, T1, 0);
			rv_li(T, T1, mf->wake_reset.value);
			rv_b(T, RV_BEQ, T0, T1, skip);
		}
		rv_la(T, T0, thumb_sym(T, TS_KEPTLOAD, 0), 0);
		rv_li(T, T1, img->kept_start);
		rv_addi(T, T2, T1, (int32_t)img->kept_size, A0);
		copy_loop(T, 1, img->kept_size / 4);
		rv_place(T, skip);
	}
	if (T->has_ram) {
		/* .ramtext (docs/rv32.md §8): its bytes follow the .data image */
		rv_la(T, T0, thumb_sym(T, TS_RAMLOAD, 0), 0);
		rv_li(T, T1, img->ramtext_start);
		rv_la(T, T2, thumb_sym(T, TS_RAMEND, 0), 0);
		copy_loop(T, 1, 1);
		T->ram_loop = T->cur->nmi - 1;
	}
	if (T->guard)   /* once .data, .bss and .ramtext are in place (docs/security.md §10) */
		rv_call(T, R->pmp_sym);
	if (T->boot_record) {
		/* the trap word: a trap of this boot's reset gets bit 15; anything
		 * else becomes 1, power-on (docs/rv32.md §7) */
		uint32_t pon = thumb_label(T), done = thumb_label(T);
		rv_li(T, T2, img->trap_word);
		E(RV_LW, A0, T2, 0, 0);
		E(RV_SRLI, A1, A0, 0, 16);        /* the complement */
		E(RV_SLLI, A0, A0, 0, 16);
		E(RV_SRLI, A0, A0, 0, 16);        /* the word */
		E(RV_XOR, T0, A0, A1, 0);
		rv_li(T, T1, 0xFFFF);
		rv_b(T, RV_BNE, T0, T1, pon);     /* the halves do not agree */
		E(RV_SRLI, T0, A0, 0, 15);
		rv_b(T, RV_BNE, T0, X_ZERO, pon); /* reported already */
		E(RV_SRLI, T0, A0, 0, 12);
		rv_b(T, RV_BEQ, T0, X_ZERO, pon); /* no reason */
		E(RV_ADDI, T0, T1, 0, 1);         /* 0x10000 */
		E(RV_SRLI, T0, T0, 0, 1);         /* bit 15 */
		E(RV_OR, A0, A0, T0, 0);
		rv_j(T, done);
		rv_place(T, pon);
		E(RV_ADDI, A0, X_ZERO, 0, 1);
		rv_place(T, done);
		E(RV_XOR, T0, A0, T1, 0);         /* its complement */
		E(RV_SLLI, T0, T0, 0, 16);
		E(RV_OR, T0, T0, A0, 0);
		E(RV_SW, 0, T2, T0, 0);
	}
	if (bound && R->lp) {
		/* its one line in mie, and the interrupts on (docs/rv32.md §16) */
		rv_li(T, T0, 1u << T->m->view_core->load.line);
		rv_csr(T, RV_CSRRS, X_ZERO, T0, RV_CSR_MIE, 0);
		rv_csr(T, RV_CSRRSI, X_ZERO, 0, RV_CSR_MSTATUS, 8);
	} else if (bound && R->matrix) {
		/* the interrupt matrix (§4.1): source s of the k-th binding to line
		 * k + 1, every line level-triggered at priority 1, the threshold 1
		 * (priority 0 never interrupts), the lines enabled; a source still
		 * needs its enable in its block */
		uint32_t mask = 0;
		for (uint32_t k = 0; k < R->nlines; k++) {
			rv_li(T, T0, rv->mx_map + 4 * R->line_src[k]);
			rv_li(T, T1, k + 1);
			E(RV_SW, 0, T0, T1, 0);
			rv_li(T, T0, rv->mx_priority + 4 * (k + 1));
			E(RV_ADDI, T1, X_ZERO, 0, 1);
			E(RV_SW, 0, T0, T1, 0);
			mask |= 2u << k;
		}
		rv_li(T, T0, rv->mx_kind);
		E(RV_SW, 0, T0, X_ZERO, 0);
		rv_li(T, T0, rv->mx_threshold);
		E(RV_ADDI, T1, X_ZERO, 0, 1);
		E(RV_SW, 0, T0, T1, 0);
		rv_li(T, T0, rv->mx_enable);
		rv_li(T, T1, mask);
		E(RV_SW, 0, T0, T1, 0);
		rv_csr(T, RV_CSRRSI, X_ZERO, 0, RV_CSR_MSTATUS, 8);
	} else if (bound) {
		/* the external interrupt and the interrupts on, as a Cortex-M part
		 * starts: a line still needs its enable at the controller (the
		 * enable words, §4) and in its block */
		rv_li(T, T0, RV_MIP_MEIP);
		rv_csr(T, RV_CSRRS, X_ZERO, T0, RV_CSR_MIE, 0);
		rv_csr(T, RV_CSRRSI, X_ZERO, 0, RV_CSR_MSTATUS, 8);
	}
	if (T->init_hook != UINT32_MAX)
		rv_call(T, T->init_hook);
	/* The other cores (docs/cores.md §6, docs/rv32.md §10): every static
	 * is in place, so each core block's entry part is started by the
	 * manifest's start method with the trap entry (mtvec's value: the
	 * "vector table" of the handshake), the core's stack (LAUNCH.stacks)
	 * and its entry. */
	static const char *const core_names[4] = {"__core0", "__core1", "__core2", "__core3"};
	for (uint32_t k = 1; k < 4 && T->launch_hook != UINT32_MAX; k++) {
		if (T->core_sym[k] == UINT32_MAX || k >= T->m->rvlaunch.nstacks)
			continue;
		struct thumb_fn *c = thumb_part(T, core_names[k], THF_CORE);
		uint32_t idx = thumb_part_index(T, c);
		img->core_part[k] = idx;
		img->core_top[k] = T->m->rvlaunch.stacks[k];
		if (R->irq_sym != UINT32_MAX)
			rv_la(T, A0, R->irq_sym, 0);
		else
			rv_li(T, A0, img->base);
		rv_li(T, A1, img->core_top[k]);
		rv_la(T, A2, thumb_sym(T, TS_FN, idx), 0);
		rv_call(T, T->launch_hook);
	}
	(void)rv;
	if (!T->main_never) {
		uint32_t l = thumb_label(T);
		rv_call(T, T->fn_sym[img->fns[T->main_fn].ir->mark]);
		rv_csr(T, RV_CSRRCI, X_ZERO, 0, RV_CSR_MSTATUS, 8);
		rv_place(T, l);
		E(RV_EBREAK, 0, 0, 0, 0);
		rv_j(T, l);
	}
	/* fn main() -> never follows the startup, which falls into it; over
	 * the IMAGE_DEF block, which comes between them, it jumps */
	if (T->main_never && R->imagedef_part != UINT32_MAX)
		rv_jsym(T, T->fn_sym[img->fns[T->main_fn].ir->mark]);
	if (R->vectors_part != UINT32_MAX) {
		/* a loaded core's table (docs/rv32.md §16): 32 entries of 4 bytes,
		 * each a jal to the trap entry, or an ebreak when nothing is bound */
		struct thumb_fn *b = &img->fns[R->vectors_part], *was = T->cur;
		T->cur = b;
		for (uint32_t k = 0; k < 32; k++) {
			if (R->irq_sym != UINT32_MAX) {
				struct thumb_mi *m = thumb_mi(T, TK_B);
				m->op = RV_JAL;
				m->flags = 2;
				m->target = UINT32_MAX;
				m->imm = (int32_t)R->irq_sym;
			} else {
				struct thumb_mi *w = thumb_mi(T, TK_WORD);
				w->target = UINT32_MAX;
				w->imm = 0x00100073;   /* ebreak */
			}
		}
		T->cur = was;
	}
	if (R->imagedef_part != UINT32_MAX) {
		struct thumb_fn *b = &img->fns[R->imagedef_part], *was = T->cur;
		T->cur = b;
		for (uint32_t k = 0; k < T->m->imagedef.nwords; k++) {
			struct thumb_mi *w = thumb_mi(T, TK_WORD);
			w->target = UINT32_MAX;
			w->imm = (int32_t)T->m->imagedef.words[k];
		}
		img->imagedef_words = T->m->imagedef.nwords;
		T->cur = was;
	}
	/* Each core's entry: the trap entry and its interrupts on when its
	 * program binds a vector, its block, and asleep should the block end. */
	for (uint32_t k = 1; k < 4; k++) {
		if (!img->core_part[k])
			continue;
		T->cur = &img->fns[img->core_part[k]];
		if (R->gpbase)
			rv_li(T, X_GP, R->gp);
		int own = 0;
		for (uint32_t v = 0; v < T->ir->nvectors; v++)
			own |= T->ir->vectors[v].fn && (T->ir->vectors[v].fn->core & 3) == k;
		if (own) {
			rv_la(T, T0, R->irq_sym, 0);
			rv_csr(T, RV_CSRRW, X_ZERO, T0, RV_CSR_MTVEC, 0);
			rv_li(T, T0, RV_MIP_MEIP);
			rv_csr(T, RV_CSRRS, X_ZERO, T0, RV_CSR_MIE, 0);
			rv_csr(T, RV_CSRRSI, X_ZERO, 0, RV_CSR_MSTATUS, 8);
		}
		rv_call(T, T->core_sym[k]);
		uint32_t l = thumb_label(T);
		rv_place(T, l);
		E(RV_WFI, 0, 0, 0, 0);
		rv_j(T, l);
	}
}

/* ---- the delay (docs/rv32.md §6.8) -------------------------------------------------- */

/* The cycles of one instruction as the part's table has them. */
static unsigned cyc(struct thumb *T, int op, int unused)
{
	struct rv_insn i;
	(void)unused;
	memset(&i, 0, sizeof i);
	i.op = (uint8_t)op;
	i.size = 4;
	return rv_cycles(&i, T->rvx->timing);
}

int rv_emit_delay(struct thumb *T, uint64_t c, int r)
{
	/* 1: addi r, r, -1 ; beq r, zero, 2f ; jal 1b ; 2: nop — the exit is a
	 * forward branch, never predicted taken, and the way back a jump, so
	 * a pass costs the same whatever the predictor holds; the nop takes
	 * the branch's target (no 32-bit instruction at 4n + 2 is jumped to) */
	unsigned taken = T->rvx->timing == RV_TIMING_C3 ? 3 : 2;   /* a branch taken, not predicted so */
	unsigned pass = cyc(T, RV_ADDI, 0) + cyc(T, RV_BEQ, 0) + cyc(T, RV_JAL, 0);
	unsigned last = cyc(T, RV_ADDI, 0) + taken + cyc(T, RV_ADDI, 0);
	if (c < last + 1 + pass) {
		for (uint64_t k = 0; k < c; k++)
			E(RV_ADDI, X_ZERO, X_ZERO, 0, 0);
		return 0;
	}
	/* c = li + pass * (n - 1) + last + pad */
	for (unsigned li = 1; li <= 2; li++) {
		uint64_t n = (c - li - last) / pass + 1, pad = (c - li - last) % pass;
		if (n > 0xFFFFFFFFull)
			return -1;
		int32_t s = (int32_t)(uint32_t)n;
		unsigned need = rv_simm12(s) || (T->rvx->zbs && !(n & (n - 1))) || !(n & 0xFFF) ? 1 : 2;
		if (need != li)
			continue;
		rv_li(T, r, (uint32_t)n);
		uint32_t l = thumb_label(T), out = thumb_label(T);
		rv_place(T, l);
		E(RV_ADDI, r, r, 0, -1);
		rv_b(T, RV_BEQ, r, X_ZERO, out);
		rv_j(T, l);
		rv_place(T, out);
		thumb_loop_mark(T, l, (int64_t)n, 0);
		E(RV_ADDI, X_ZERO, X_ZERO, 0, 0);
		for (uint64_t k = 0; k < pad; k++)
			E(RV_ADDI, X_ZERO, X_ZERO, 0, 0);
		return 0;
	}
	return -1;
}

/* ---- the helpers (docs/rv32.md §6.6) ------------------------------------------------- */

static void ret(struct thumb *T)
{
	E(RV_JALR, X_ZERO, X_RA, 0, 0);
}

/* lo, hi <- -(lo, hi), through t0. */
static void neg64(struct thumb *T, int lo, int hi)
{
	E(RV_SLTU, T0, X_ZERO, lo, 0);
	E(RV_SUB, lo, X_ZERO, lo, 0);
	E(RV_SUB, hi, X_ZERO, hi, 0);
	E(RV_SUB, hi, hi, T0, 0);
}

/* a0 * a1 by shifts and adds (a part without M). */
static void emit_mul32(struct thumb *T)
{
	uint32_t l = thumb_label(T), skip = thumb_label(T), done = thumb_label(T);
	rv_mv(T, T0, A0);
	E(RV_ADDI, A0, X_ZERO, 0, 0);
	rv_b(T, RV_BEQ, A1, X_ZERO, done);
	rv_place(T, l);
	E(RV_ANDI, T1, A1, 0, 1);
	rv_b(T, RV_BEQ, T1, X_ZERO, skip);
	E(RV_ADD, A0, A0, T0, 0);
	rv_place(T, skip);
	E(RV_SLLI, T0, T0, 0, 1);
	E(RV_SRLI, A1, A1, 0, 1);
	rv_b(T, RV_BNE, A1, X_ZERO, l);
	thumb_loop_mark(T, l, 32, 1);
	rv_place(T, done);
	ret(T);
}

/* The restoring division of a0 by a1, 32 passes: the quotient in a0, the
 * remainder in t0. */
static void udivmod32(struct thumb *T)
{
	uint32_t l = thumb_label(T), skip = thumb_label(T);
	E(RV_ADDI, T0, X_ZERO, 0, 0);
	E(RV_ADDI, T1, X_ZERO, 0, 32);
	rv_place(T, l);
	E(RV_SRLI, T2, A0, 0, 31);
	E(RV_SLLI, A0, A0, 0, 1);
	E(RV_SLLI, T0, T0, 0, 1);
	E(RV_OR, T0, T0, T2, 0);
	rv_b(T, RV_BLTU, T0, A1, skip);
	E(RV_SUB, T0, T0, A1, 0);
	E(RV_ORI, A0, A0, 0, 1);
	rv_place(T, skip);
	E(RV_ADDI, T1, T1, 0, -1);
	rv_b(T, RV_BNE, T1, X_ZERO, l);
	thumb_loop_mark(T, l, 32, 0);
}

static void emit_udiv32(struct thumb *T, int rem)
{
	udivmod32(T);
	if (rem)
		rv_mv(T, A0, T0);
	ret(T);
}

/* Signed: towards zero, the remainder with the dividend's sign. */
static void emit_sdiv32(struct thumb *T, int rem)
{
	uint32_t p1 = thumb_label(T), p2 = thumb_label(T), p3 = thumb_label(T);
	if (rem)
		rv_mv(T, A2, A0);       /* the dividend's sign */
	else
		E(RV_XOR, A2, A0, A1, 0);       /* the quotient's */
	rv_b(T, RV_BGE, A0, X_ZERO, p1);
	E(RV_SUB, A0, X_ZERO, A0, 0);
	rv_place(T, p1);
	rv_b(T, RV_BGE, A1, X_ZERO, p2);
	E(RV_SUB, A1, X_ZERO, A1, 0);
	rv_place(T, p2);
	udivmod32(T);
	if (rem)
		rv_mv(T, A0, T0);
	rv_b(T, RV_BGE, A2, X_ZERO, p3);
	E(RV_SUB, A0, X_ZERO, A0, 0);
	rv_place(T, p3);
	ret(T);
}

/* The low 64 bits of a0:a1 times a2:a3. */
static void emit_mul64(struct thumb *T)
{
	if (T->rvx->m) {
		E(RV_MUL, A1, A1, A2, 0);       /* the cross products' low words */
		E(RV_MUL, A3, A3, A0, 0);
		E(RV_ADD, A1, A1, A3, 0);
		E(RV_MULHU, T0, A0, A2, 0);
		E(RV_MUL, A0, A0, A2, 0);
		E(RV_ADD, A1, A1, T0, 0);
		ret(T);
		return;
	}
	uint32_t l = thumb_label(T), skip = thumb_label(T), done = thumb_label(T);
	E(RV_ADDI, T0, X_ZERO, 0, 0);
	E(RV_ADDI, T1, X_ZERO, 0, 0);
	rv_place(T, l);
	E(RV_OR, T2, A2, A3, 0);
	rv_b(T, RV_BEQ, T2, X_ZERO, done);
	E(RV_ANDI, T2, A2, 0, 1);
	rv_b(T, RV_BEQ, T2, X_ZERO, skip);
	E(RV_ADD, T0, T0, A0, 0);
	E(RV_SLTU, T2, T0, A0, 0);
	E(RV_ADD, T1, T1, A1, 0);
	E(RV_ADD, T1, T1, T2, 0);
	rv_place(T, skip);
	E(RV_SRLI, T2, A0, 0, 31);
	E(RV_SLLI, A0, A0, 0, 1);
	E(RV_SLLI, A1, A1, 0, 1);
	E(RV_OR, A1, A1, T2, 0);
	E(RV_SLLI, T2, A3, 0, 31);
	E(RV_SRLI, A2, A2, 0, 1);
	E(RV_OR, A2, A2, T2, 0);
	E(RV_SRLI, A3, A3, 0, 1);
	rv_j(T, l);
	thumb_loop_mark(T, l, 64, 1);
	rv_place(T, done);
	rv_mv(T, A0, T0);
	rv_mv(T, A1, T1);
	ret(T);
}

/* The restoring division of a0:a1 by a2:a3, 64 passes: the quotient in
 * a0:a1, the remainder in t0:t1. */
static void emit_udiv64(struct thumb *T, int rem)
{
	uint32_t l = thumb_label(T), skip = thumb_label(T), sub = thumb_label(T);
	E(RV_ADDI, T0, X_ZERO, 0, 0);
	E(RV_ADDI, T1, X_ZERO, 0, 0);
	E(RV_ADDI, T2, X_ZERO, 0, 64);
	rv_place(T, l);
	E(RV_SRLI, A4, T0, 0, 31);
	E(RV_SLLI, T1, T1, 0, 1);
	E(RV_OR, T1, T1, A4, 0);
	E(RV_SRLI, A4, A1, 0, 31);
	E(RV_SLLI, T0, T0, 0, 1);
	E(RV_OR, T0, T0, A4, 0);
	E(RV_SRLI, A4, A0, 0, 31);
	E(RV_SLLI, A1, A1, 0, 1);
	E(RV_OR, A1, A1, A4, 0);
	E(RV_SLLI, A0, A0, 0, 1);
	rv_b(T, RV_BLTU, T1, A3, skip);
	rv_b(T, RV_BNE, T1, A3, sub);
	rv_b(T, RV_BLTU, T0, A2, skip);
	rv_place(T, sub);
	E(RV_SLTU, A4, T0, A2, 0);
	E(RV_SUB, T0, T0, A2, 0);
	E(RV_SUB, T1, T1, A3, 0);
	E(RV_SUB, T1, T1, A4, 0);
	E(RV_ORI, A0, A0, 0, 1);
	rv_place(T, skip);
	E(RV_ADDI, T2, T2, 0, -1);
	rv_b(T, RV_BNE, T2, X_ZERO, l);
	thumb_loop_mark(T, l, 64, 0);
	if (rem) {
		rv_mv(T, A0, T0);
		rv_mv(T, A1, T1);
	}
	ret(T);
}

static void emit_sdiv64(struct thumb *T, int rem)
{
	uint32_t p1 = thumb_label(T), p2 = thumb_label(T), p3 = thumb_label(T);
	E(RV_ADDI, X_SP, X_SP, 0, -16);
	E(RV_SW, 0, X_SP, X_RA, 12);
	if (rem)
		E(RV_SW, 0, X_SP, A1, 8);           /* the dividend's sign */
	else {
		E(RV_XOR, T0, A1, A3, 0);           /* the quotient's */
		E(RV_SW, 0, X_SP, T0, 8);
	}
	rv_b(T, RV_BGE, A1, X_ZERO, p1);
	neg64(T, A0, A1);
	rv_place(T, p1);
	rv_b(T, RV_BGE, A3, X_ZERO, p2);
	neg64(T, A2, A3);
	rv_place(T, p2);
	rv_call(T, rv_helper(T, rem ? RH_UREM64 : RH_UDIV64));
	E(RV_LW, T1, X_SP, 0, 8);
	rv_b(T, RV_BGE, T1, X_ZERO, p3);
	neg64(T, A0, A1);
	rv_place(T, p3);
	E(RV_LW, X_RA, X_SP, 0, 12);
	E(RV_ADDI, X_SP, X_SP, 0, 16);
	ret(T);
}

/* 1 when a0:a1 times a2:a3 does not fit 64 bits, else 0: a is 0, or the
 * product divided by a is b again (docs/rv32.md §6.6). Signed: -1 times
 * the least number overflows; any other a as unsigned, with the signed
 * division. */
static void emit_ovf_mul64(struct thumb *T, int sgn)
{
	uint32_t zero = thumb_label(T), go = thumb_label(T), out = thumb_label(T);
	E(RV_OR, T0, A0, A1, 0);
	rv_b(T, RV_BEQ, T0, X_ZERO, zero);
	if (sgn) {
		/* a == -1: overflow exactly when b is the least number */
		E(RV_AND, T0, A0, A1, 0);
		E(RV_ADDI, T0, T0, 0, 1);
		rv_b(T, RV_BNE, T0, X_ZERO, go);
		E(RV_SLLI, T0, A3, 0, 1);
		E(RV_OR, T0, T0, A2, 0);            /* 0 for 0x8000000000000000 (and for 0: -1 * 0 fits) */
		E(RV_SLTIU, T0, T0, 0, 1);
		E(RV_SRLI, A0, A3, 0, 31);
		E(RV_AND, A0, A0, T0, 0);
		ret(T);
		rv_place(T, go);
	}
	E(RV_ADDI, X_SP, X_SP, 0, -32);
	E(RV_SW, 0, X_SP, X_RA, 28);
	E(RV_SW, 0, X_SP, A0, 0);
	E(RV_SW, 0, X_SP, A1, 4);
	E(RV_SW, 0, X_SP, A2, 8);
	E(RV_SW, 0, X_SP, A3, 12);
	rv_call(T, rv_helper(T, RH_MUL64));
	E(RV_LW, A2, X_SP, 0, 0);
	E(RV_LW, A3, X_SP, 0, 4);
	rv_call(T, rv_helper(T, sgn ? RH_DIV64 : RH_UDIV64));
	E(RV_LW, T0, X_SP, 0, 8);
	E(RV_LW, T1, X_SP, 0, 12);
	E(RV_XOR, A0, A0, T0, 0);
	E(RV_XOR, A1, A1, T1, 0);
	E(RV_OR, A0, A0, A1, 0);
	E(RV_SLTU, A0, X_ZERO, A0, 0);
	E(RV_LW, X_RA, X_SP, 0, 28);
	E(RV_ADDI, X_SP, X_SP, 0, 32);
	rv_j(T, out);
	rv_place(T, zero);
	E(RV_ADDI, A0, X_ZERO, 0, 0);
	rv_place(T, out);
	ret(T);
}

/* a0:a1 shifted by a2 (below 64): 0 left, 1 right, 2 arithmetic right. */
static void emit_shift64(struct thumb *T, int kind)
{
	uint32_t small = thumb_label(T), done = thumb_label(T);
	E(RV_ADDI, T0, A2, 0, -32);
	rv_b(T, RV_BLT, T0, X_ZERO, small);
	if (kind == 0) {
		E(RV_SLL, A1, A0, T0, 0);
		E(RV_ADDI, A0, X_ZERO, 0, 0);
	} else {
		E(kind == 2 ? RV_SRA : RV_SRL, A0, A1, T0, 0);
		if (kind == 2)
			E(RV_SRAI, A1, A1, 0, 31);
		else
			E(RV_ADDI, A1, X_ZERO, 0, 0);
	}
	ret(T);
	rv_place(T, small);
	rv_b(T, RV_BEQ, A2, X_ZERO, done);
	E(RV_SUB, T1, X_ZERO, A2, 0);           /* 32 - n, as a shift takes it */
	if (kind == 0) {
		E(RV_SRL, T1, A0, T1, 0);
		E(RV_SLL, A1, A1, A2, 0);
		E(RV_OR, A1, A1, T1, 0);
		E(RV_SLL, A0, A0, A2, 0);
	} else {
		E(RV_SLL, T1, A1, T1, 0);
		E(RV_SRL, A0, A0, A2, 0);
		E(RV_OR, A0, A0, T1, 0);
		E(kind == 2 ? RV_SRA : RV_SRL, A1, A1, A2, 0);
	}
	rv_place(T, done);
	ret(T);
}

/* The run-time delay: a0:a1 nanoseconds, less the nanoseconds of one pass
 * until it borrows. */
static void emit_spin(struct thumb *T)
{
	/* its back edge is predicted once it was taken (Hazard3); the C3's takes 3 */
	unsigned pass = 3 * cyc(T, RV_ADD, 0) + (T->rvx->timing == RV_TIMING_C3 ? 3 : 1);
	uint64_t hz = T->m->clock_hz ? T->m->clock_hz : 1;
	uint64_t ns = (1000000000ull * pass + hz - 1) / hz;
	uint32_t l = thumb_label(T);
	rv_li(T, T1, ns > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)ns);
	rv_place(T, l);
	E(RV_SLTU, T0, A0, T1, 0);
	E(RV_SUB, A0, A0, T1, 0);
	E(RV_SUB, A1, A1, T0, 0);
	rv_b(T, RV_BGE, A1, X_ZERO, l);
	thumb_loop_mark(T, l, -1, 0);
	ret(T);
}

/* dst a0, src a1, n a2: words when all three are aligned, else bytes. */
static void emit_memcpy(struct thumb *T)
{
	uint32_t bytes = thumb_label(T), wl = thumb_label(T), bl = thumb_label(T), done = thumb_label(T);
	rv_b(T, RV_BEQ, A2, X_ZERO, done);
	E(RV_ADD, A2, A2, A1, 0);               /* the source's end */
	E(RV_OR, T0, A0, A1, 0);
	E(RV_OR, T0, T0, A2, 0);
	E(RV_ANDI, T0, T0, 0, 3);
	rv_b(T, RV_BNE, T0, X_ZERO, bytes);
	rv_place(T, wl);
	E(RV_LW, T0, A1, 0, 0);
	E(RV_SW, 0, A0, T0, 0);
	E(RV_ADDI, A1, A1, 0, 4);
	E(RV_ADDI, A0, A0, 0, 4);
	rv_b(T, RV_BNE, A1, A2, wl);
	thumb_loop_mark(T, wl, -1, 0);
	ret(T);
	rv_place(T, bytes);
	rv_place(T, bl);
	E(RV_LBU, T0, A1, 0, 0);
	E(RV_SB, 0, A0, T0, 0);
	E(RV_ADDI, A1, A1, 0, 1);
	E(RV_ADDI, A0, A0, 0, 1);
	rv_b(T, RV_BNE, A1, A2, bl);
	thumb_loop_mark(T, bl, -1, 0);
	rv_place(T, done);
	ret(T);
}

/* dst a0, the element at a1 of a2 bytes, a3 times. */
static void emit_fill(struct thumb *T)
{
	uint32_t outer = thumb_label(T), inner = thumb_label(T), done = thumb_label(T);
	rv_place(T, outer);
	rv_b(T, RV_BEQ, A3, X_ZERO, done);
	rv_mv(T, T0, A1);
	rv_mv(T, T1, A2);
	rv_place(T, inner);
	E(RV_LBU, T2, T0, 0, 0);
	E(RV_SB, 0, A0, T2, 0);
	E(RV_ADDI, T0, T0, 0, 1);
	E(RV_ADDI, A0, A0, 0, 1);
	E(RV_ADDI, T1, T1, 0, -1);
	rv_b(T, RV_BNE, T1, X_ZERO, inner);
	thumb_loop_mark(T, inner, -1, 0);
	E(RV_ADDI, A3, A3, 0, -1);
	rv_j(T, outer);
	thumb_loop_mark(T, outer, -1, 0);
	rv_place(T, done);
	ret(T);
}

static void emit_helper(struct thumb *T, int id)
{
	switch (id) {
	case RH_MUL32: emit_mul32(T); break;
	case RH_UDIV32: emit_udiv32(T, 0); break;
	case RH_UREM32: emit_udiv32(T, 1); break;
	case RH_DIV32: emit_sdiv32(T, 0); break;
	case RH_REM32: emit_sdiv32(T, 1); break;
	case RH_MUL64: emit_mul64(T); break;
	case RH_UDIV64: emit_udiv64(T, 0); break;
	case RH_UREM64: emit_udiv64(T, 1); break;
	case RH_DIV64: emit_sdiv64(T, 0); break;
	case RH_REM64: emit_sdiv64(T, 1); break;
	case RH_OVF_UMUL64: emit_ovf_mul64(T, 0); break;
	case RH_OVF_SMUL64: emit_ovf_mul64(T, 1); break;
	case RH_SHL64: emit_shift64(T, 0); break;
	case RH_SHR64: emit_shift64(T, 1); break;
	case RH_SAR64: emit_shift64(T, 2); break;
	case RH_SPIN: emit_spin(T); break;
	case RH_MEMCPY: emit_memcpy(T); break;
	default: emit_fill(T); break;
	}
}

/* ---- the trap handler (docs/rv32.md §7) ---------------------------------------------- */

static void emit_trap(struct thumb *T)
{
	struct thumb_image *img = T->img;
	uint32_t hang = thumb_label(T);
	rv_csr(T, RV_CSRRCI, X_ZERO, 0, RV_CSR_MSTATUS, 8);
	E(RV_ADDI, T0, X_RA, 0, -4);            /* the jal that called the stub */
	rv_li(T, T1, img->trap_word);
	E(RV_SW, 0, T1, T0, -4);                /* its address, whole */
	/* the word: the reason in bits 12-14, the halfword offset from the
	 * image's start in bits 0-11, its complement in the high half */
	rv_li(T, T2, img->base);
	E(RV_SUB, T0, T0, T2, 0);
	E(RV_SLLI, T0, T0, 0, 19);
	E(RV_SRLI, T0, T0, 0, 20);
	E(RV_SLLI, A0, A0, 0, 12);
	E(RV_OR, A0, A0, T0, 0);
	E(RV_XORI, T0, A0, 0, -1);
	E(RV_SLLI, T0, T0, 0, 16);
	E(RV_OR, T0, T0, A0, 0);
	E(RV_SW, 0, T1, T0, 0);
	if (T->on_trap != UINT32_MAX)
		rv_call(T, T->on_trap);             /* the Trap in a0, by value */
	if (T->m->rvhal.reset_reg) {
		rv_li(T, T0, T->m->rvhal.reset_reg);
		rv_li(T, T1, T->m->rvhal.reset_value);
		E(RV_SW, 0, T0, T1, 0);
	}
	rv_place(T, hang);
	rv_j(T, hang);
}

/* A library's __trap (docs/rv32.md §15, docs/export.md §5): the code in
 * a0, the faulting jal's address in a1, a call of mote_trap through
 * __trap_hook (auipc t0 ; addi t0 ; jalr zero, 0(t0): the pair is
 * relocated against the global symbol, so a C definition wins), then the
 * reset. mote_trap's own definition, weak in the object, returns. */
static void emit_trap_lib(struct thumb *T)
{
	struct thumb_fn *self = T->cur;
	struct thumb_fn *hook = thumb_part(T, "mote_trap", THF_RUNTIME);
	uint32_t hi = thumb_part_index(T, hook);
	struct thumb_fn *ven = thumb_part(T, "__trap_hook", THF_RUNTIME);
	uint32_t vsym = thumb_sym(T, TS_FN, thumb_part_index(T, ven));
	T->img->trap_hook = hi;
	hook->vector = ven->vector = -1;
	T->cur = self;
	uint32_t hang = thumb_label(T);
	E(RV_ADDI, A1, X_RA, 0, -4);            /* the jal that called the stub */
	rv_call(T, vsym);
	if (T->m->rvhal.reset_reg) {
		rv_li(T, T0, T->m->rvhal.reset_reg);
		rv_li(T, T1, T->m->rvhal.reset_value);
		E(RV_SW, 0, T0, T1, 0);
	}
	rv_place(T, hang);
	rv_j(T, hang);
	T->cur = ven;
	rv_la(T, T0, thumb_sym(T, TS_HOOK, hi), 0);
	E(RV_JALR, X_ZERO, T0, 0, 0);
	T->cur = hook;
	E(RV_JALR, X_ZERO, X_RA, 0, 0);
	T->cur = self;
}

/* The trap entry (docs/rv32.md §4): the caller-saved registers and the
 * code generator's gp and tp on the stack; then, for the external
 * interrupt, Xh3irq's loop: meinext names the next request to serve, four
 * times its number, which indexes the jump table of the manifest's
 * interrupts; each handler returns to the loop. Anything else (an
 * exception, an interrupt nothing binds) stops in __bad_trap. */
/* The registers the bound handlers and everything they call may write
 * (bit x), the parts' code being there; ~0 when some part it reaches is
 * not (docs/rv32.md §4). A worklist over the parts, each once. */
static uint32_t handlers_write(struct thumb *T)
{
	const struct ir_program *ir = T->ir;
	struct thumb_image *img = T->img;
	arena a = {0};
	uint32_t *work = arena_alloc(&a, (img->nfns + 1) * sizeof *work), n = 0, w = 0;
	uint8_t *seen = arena_alloc(&a, img->nfns + 1);
	memset(seen, 0, img->nfns + 1);
	for (uint32_t v = 0; v < ir->nvectors; v++) {
		const struct ir_func *h = ir->vectors[v].fn;
		if (!h)
			continue;
		uint32_t s = T->fn_sym[h->mark], p = T->syms[s].idx;
		if (!seen[p]) {
			seen[p] = 1;
			work[n++] = p;
		}
	}
	while (w < n && w != UINT32_MAX) {
		const struct thumb_fn *f = &img->fns[work[w++]];
		if (!f->nmi) {
			w = UINT32_MAX;
			break;
		}
		for (uint32_t k = 0; k < f->nmi; k++) {
			const struct thumb_mi *m = &f->mi[k];
			if (m->kind == TK_OP || m->kind == TK_LIT)
				T->rvx->irq_written |= 1u << (m->rd & 31);
			if (m->kind == TK_B && m->target == UINT32_MAX) {   /* a tail jump to a part */
				const struct thumb_sym *y = &T->syms[(uint32_t)m->imm];
				if (y->kind != TS_FN) {
					w = UINT32_MAX;
					break;
				}
				if (!seen[y->idx]) {
					seen[y->idx] = 1;
					work[n++] = y->idx;
				}
				continue;
			}
			if (m->kind != TK_BL)
				continue;
			T->rvx->irq_written |= 1u << X_RA;
			const struct thumb_sym *y = &T->syms[m->target];
			if (y->kind != TS_FN) {
				w = UINT32_MAX;
				break;
			}
			if (!seen[y->idx]) {
				seen[y->idx] = 1;
				work[n++] = y->idx;
			}
		}
	}
	arena_free(&a);
	return w == UINT32_MAX ? ~0u : T->rvx->irq_written;
}

static void emit_irq(struct thumb *T, struct thumb_fn *fn)
{
	struct rv32 *R = T->rvx;
	const struct ir_program *ir = T->ir;
	static const uint8_t all[] = {X_RA, X_T0, X_T1, X_T2, X_A0, X_A1, X_A2, X_A3, X_A4, X_A5, X_GP, X_TP,
				      X_A6, X_A7, X_T3, X_T4, X_T5, X_T6};
	/* what it stacks: of the registers a call may change (and the code
	 * generator's gp and tp), those the handlers write and its own ra,
	 * t0, t1, a0, a1; in a frame that keeps sp 16-byte aligned (4 on
	 * RV32E) */
	R->irq_written = 0;
	uint32_t top = 0, nb = 0;
	for (uint32_t v = 0; v < ir->nvectors; v++)
		if (ir->vectors[v].fn && ir->vectors[v].number >= 1 && (uint32_t)ir->vectors[v].number - 1 >= top)
			top = (uint32_t)ir->vectors[v].number;
	for (uint32_t n = 0; n < top; n++) {
		int any = 0;
		for (uint32_t v = 0; v < ir->nvectors; v++)
			any |= ir->vectors[v].fn && ir->vectors[v].number == (int)(1 + n);
		nb += (uint32_t)any;
	}
	/* Few sources, far apart: a test per bound source instead of the
	 * table (docs/rv32.md §4), 12 bytes each against 4 per source up to
	 * the last bound one; a1 holds the table's address */
	int tests = !R->irq_full && nb && nb <= 4 && 14 * nb + 4 < 4 * top + 12;
	uint32_t wr = handlers_write(T) | 1u << X_RA | 1u << X_T0 | 1u << X_T1 | 1u << X_A0 | (tests ? 0 : 1u << X_A1);
	uint8_t saved[18];
	uint32_t ns = 0;
	for (uint32_t k = 0; k < (R->e ? 12u : 18u); k++)
		if (wr >> all[k] & 1)
			saved[ns++] = all[k];
	R->irq_frame = R->e ? 4 * ns : (4 * ns + 15) & ~15u;
	uint32_t F = R->irq_frame;
	uint32_t loop = thumb_label(T), out = thumb_label(T), table = thumb_label(T), bad = thumb_label(T);
	uint32_t exc = thumb_label(T);
	if (T->guard) {
		/* an exception goes to the guards' handler before the stack is
		 * touched: on a stack overflow sp is in the guard (docs/security.md §10) */
		rv_csr(T, RV_CSRRW, X_ZERO, T0, RV_CSR_MSCRATCH, 0);
		rv_csr(T, RV_CSRRS, T0, X_ZERO, RV_CSR_MCAUSE, 0);
		rv_b(T, RV_BGE, T0, X_ZERO, exc);
		rv_csr(T, RV_CSRRS, T0, X_ZERO, RV_CSR_MSCRATCH, 0);
	}
	E(RV_ADDI, X_SP, X_SP, 0, -(int32_t)F);
	for (uint32_t k = 0; k < ns; k++)
		E(RV_SW, 0, X_SP, saved[k], 4 * k);
	/* an interrupt (mcause bit 31): the external one, the only one mie
	 * enables (§3); an exception has the bit clear */
	rv_csr(T, RV_CSRRS, A0, X_ZERO, RV_CSR_MCAUSE, 0);
	rv_b(T, RV_BGE, A0, X_ZERO, bad);
	rv_place(T, loop);
	rv_csr(T, RV_CSRRSI, A0, 0, RV_CSR_MEINEXT, 1);   /* the next request, and meicontext updated */
	rv_b(T, RV_BLT, A0, X_ZERO, out);                   /* noirq */
	if (tests) {
		for (uint32_t n = 0; n < top; n++) {
			uint32_t by[4] = {UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX}, at[4], ncore = 0, one = 0;
			for (uint32_t v = 0; v < ir->nvectors; v++)
				if (ir->vectors[v].fn && ir->vectors[v].number == (int)(1 + n)) {
					uint32_t c = ir->vectors[v].fn->core & 3;
					ncore += by[c] == UINT32_MAX;
					by[c] = T->fn_sym[ir->vectors[v].fn->mark];
					one = c;
				}
			if (!ncore)
				continue;
			int lastone = 1;   /* the last bound source fails to bad itself */
			for (uint32_t v = 0; v < ir->nvectors; v++)
				lastone &= !(ir->vectors[v].fn && ir->vectors[v].number > (int)(1 + n));
			uint32_t next = lastone ? bad : thumb_label(T);
			if (n) {
				rv_li(T, T0, 4 * n);
				rv_b(T, RV_BNE, A0, T0, next);
			} else {
				rv_b(T, RV_BNE, A0, X_ZERO, next);
			}
			if (ncore == 1) {
				rv_call(T, by[one]);
				rv_j(T, loop);
			} else {
				/* a source both programs bind: the core that took it
				 * (mhartid) chooses the handler (docs/rv32.md §10) */
				rv_csr(T, RV_CSRRS, T1, X_ZERO, RV_CSR_MHARTID, 0);
				for (uint32_t c = 1; c < 4; c++) {
					if (by[c] == UINT32_MAX)
						continue;
					at[c] = thumb_label(T);
					E(RV_ADDI, T0, X_ZERO, 0, (int32_t)c);
					rv_b(T, RV_BEQ, T1, T0, at[c]);
				}
				if (by[0] != UINT32_MAX) {
					rv_call(T, by[0]);
					rv_j(T, loop);
				} else {
					rv_j(T, bad);
				}
				for (uint32_t c = 1; c < 4; c++) {
					if (by[c] == UINT32_MAX)
						continue;
					rv_place(T, at[c]);
					rv_call(T, by[c]);
					rv_j(T, loop);
				}
			}
			if (!lastone)
				rv_place(T, next);
		}
		rv_place(T, out);
		for (uint32_t k = 0; k < ns; k++)
			E(RV_LW, saved[k], X_SP, 0, 4 * k);
		E(RV_ADDI, X_SP, X_SP, 0, (int32_t)F);
		E(RV_MRET, 0, 0, 0, 0);
		rv_place(T, bad);
		E(RV_EBREAK, 0, 0, 0, 0);
		rv_j(T, bad);
		if (T->guard) {   /* as below: an exception to the guards' handler */
			rv_place(T, exc);
			rv_csr(T, RV_CSRRS, T0, X_ZERO, RV_CSR_MSCRATCH, 0);
			rv_jsym(T, R->guard_sym);
		}
		(void)table;
		(void)fn;
		return;
	}
	{
		struct thumb_mi *m = thumb_mi(T, TK_LIT);        /* the table's address */
		m->rd = A1;
		m->target = UINT32_MAX;
		m->imm = (int32_t)table;
	}
	E(RV_ADD, A1, A1, A0, 0);
	E(RV_JALR, X_RA, A1, 0, 0);
	rv_j(T, loop);
	rv_place(T, out);
	for (uint32_t k = 0; k < ns; k++)
		E(RV_LW, saved[k], X_SP, 0, 4 * k);
	E(RV_ADDI, X_SP, X_SP, 0, (int32_t)F);
	E(RV_MRET, 0, 0, 0, 0);
	rv_place(T, bad);
	E(RV_EBREAK, 0, 0, 0, 0);
	rv_j(T, bad);
	if (T->guard) {
		rv_place(T, exc);
		rv_csr(T, RV_CSRRS, T0, X_ZERO, RV_CSR_MSCRATCH, 0);
		rv_jsym(T, R->guard_sym);
	}
	/* the jump table: entry n is external interrupt n's handler; it ends
	 * at the last one bound (an interrupt the program does not bind is
	 * one it cannot enable: the enable words are checked, §4), or holds
	 * every source when an enable is computed at run time */
	uint32_t last = 0;
	for (uint32_t v = 0; v < ir->nvectors; v++)
		if (ir->vectors[v].fn && ir->vectors[v].number >= 1 && (uint32_t)ir->vectors[v].number - 1 > last)
			last = (uint32_t)ir->vectors[v].number - 1;
	if (R->irq_full && T->m->nvectors > 1)
		last = T->m->nvectors - 2;
	rv_place(T, table);
	uint32_t far[64], nfar = 0;   /* handlers in SRAM (#[ram]), beyond a jal's reach */
	uint32_t disp[64], ndisp = 0; /* sources two programs bind: label, source */
	for (uint32_t n = 0; n <= last; n++) {
		const struct ir_func *h = NULL;
		unsigned cores = 0;
		for (uint32_t v = 0; v < ir->nvectors; v++)
			if (ir->vectors[v].fn && ir->vectors[v].number == (int)(1 + n)) {
				h = ir->vectors[v].fn;
				cores |= 1u << (h->core & 3);
			}
		struct thumb_mi *m = thumb_mi(T, TK_B);
		m->op = RV_JAL;
		m->flags = 2;   /* a table entry: always the 4-byte jal */
		if (cores & (cores - 1)) {
			/* a source both programs bind: to a stub that asks which
			 * core took it (docs/rv32.md §10) */
			if (ndisp == sizeof disp / sizeof *disp) {
				error_at(h->sp, "the trap entry dispatches at most 32 sources by core");
				T->errors++;
				m->target = bad;
				continue;
			}
			m->target = thumb_label(T);
			disp[ndisp++] = m->target;
			disp[ndisp++] = n;
		} else if (h && (h->flags & IRF_RAM) && nfar == sizeof far / sizeof *far) {
			error_at(h->sp, "#[ram] #[isr] %s: the trap entry reaches at most 32 handlers in SRAM through "
				 "its veneers", h->name);
			T->errors++;
		} else if (h && (h->flags & IRF_RAM)) {
			/* through a veneer after the table: auipc t0 ; jalr zero, t0 */
			m->target = thumb_label(T);
			far[nfar++] = m->target;
			far[nfar++] = T->fn_sym[h->mark];
		} else if (h) {
			m->target = UINT32_MAX;
			m->imm = (int32_t)T->fn_sym[h->mark];
		} else {
			m->target = bad;
		}
	}
	for (uint32_t k = 0; k + 1 < nfar; k += 2) {
		rv_place(T, far[k]);
		rv_la(T, T0, far[k + 1], 0);
		E(RV_JALR, X_ZERO, T0, 0, 0);
	}
	/* each dispatch: mhartid (the core's number, docs/sim_rv32.md §5),
	 * then a tail jump to that core's handler, which returns to the loop
	 * through ra as a table entry's does:
	 *     csrrs t0, mhartid, zero ; addi t1, zero, 1 ; beq t0, t1, 1f ;
	 *     jal zero, h0 ; 1: jal zero, h1 */
	for (uint32_t k = 0; k + 1 < ndisp; k += 2) {
		rv_place(T, disp[k]);
		uint32_t by[4] = {UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX}, at[4];
		for (uint32_t v = 0; v < ir->nvectors; v++)
			if (ir->vectors[v].fn && ir->vectors[v].number == (int)(1 + disp[k + 1]))
				by[ir->vectors[v].fn->core & 3] = T->fn_sym[ir->vectors[v].fn->mark];
		rv_csr(T, RV_CSRRS, T0, X_ZERO, RV_CSR_MHARTID, 0);
		for (uint32_t c = 1; c < 4; c++) {
			if (by[c] == UINT32_MAX)
				continue;
			at[c] = thumb_label(T);
			E(RV_ADDI, T1, X_ZERO, 0, (int32_t)c);
			rv_b(T, RV_BEQ, T0, T1, at[c]);
		}
		if (by[0] != UINT32_MAX)
			rv_jsym(T, by[0]);
		else
			rv_j(T, bad);
		for (uint32_t c = 1; c < 4; c++) {
			if (by[c] == UINT32_MAX)
				continue;
			rv_place(T, at[c]);
			rv_jsym(T, by[c]);
		}
	}
	(void)fn;
}

/* The trap entry of a loaded core (docs/rv32.md §16): one line its
 * sources share; the status register's bits say which ask, and each bound
 * source's handler runs while its bit is set, the register read again
 * after each; an exception goes to the ebreak. */
static void emit_irq_lp(struct thumb *T)
{
	struct rv32 *R = T->rvx;
	const struct ir_program *ir = T->ir;
	const struct mf_core *lc = T->m->view_core;
	static const uint8_t saved[] = {X_RA, X_T0, X_T1, X_T2, X_A0, X_A1, X_A2, X_A3, X_A4, X_A5, X_GP, X_TP,
					X_A6, X_A7, X_T3, X_T4, X_T5, X_T6};
	uint32_t ns = R->e ? 12 : 18, F = R->irq_frame;
	uint32_t loop = thumb_label(T), out = thumb_label(T), bad = thumb_label(T);
	E(RV_ADDI, X_SP, X_SP, 0, -(int32_t)F);
	for (uint32_t k = 0; k < ns; k++)
		E(RV_SW, 0, X_SP, saved[k], 4 * k);
	rv_csr(T, RV_CSRRS, A0, X_ZERO, RV_CSR_MCAUSE, 0);
	rv_b(T, RV_BGE, A0, X_ZERO, bad);
	rv_place(T, loop);
	rv_li(T, T0, lc->load.status);
	E(RV_LW, A0, T0, 0, 0);
	for (uint32_t b = 0; b < lc->load.nsources && b < 32; b++) {
		const struct ir_func *h = NULL;
		for (uint32_t v = 0; v < ir->nvectors; v++)
			if (ir->vectors[v].fn && lc->load.source[b] == ir->vectors[v].number)
				h = ir->vectors[v].fn;
		if (!h)
			continue;
		uint32_t next = thumb_label(T);
		E(RV_SRLI, T1, A0, 0, (int32_t)b);
		E(RV_ANDI, T1, T1, 0, 1);
		rv_b(T, RV_BEQ, T1, X_ZERO, next);
		rv_call(T, T->fn_sym[h->mark]);
		rv_j(T, loop);
		rv_place(T, next);
	}
	rv_place(T, out);
	for (uint32_t k = 0; k < ns; k++)
		E(RV_LW, saved[k], X_SP, 0, 4 * k);
	E(RV_ADDI, X_SP, X_SP, 0, (int32_t)F);
	E(RV_MRET, 0, 0, 0, 0);
	rv_place(T, bad);
	E(RV_EBREAK, 0, 0, 0, 0);
	rv_j(T, bad);
}

/* The trap entry on an interrupt matrix (docs/rv32.md §4.1): mtvec is
 * vectored, so the table at __irq has a 4-byte jal a slot, slot 0 the
 * exceptions' (to the ebreak), slot l line l's, every line's to the common
 * part: the caller-saved registers, gp and tp on the stack, mcause's line
 * indexes the jump table of the lines' handlers, and back with mret. A
 * line that is still pending traps again at once. */
static void emit_irq_matrix(struct thumb *T)
{
	struct rv32 *R = T->rvx;
	static const uint8_t saved[] = {X_RA, X_T0, X_T1, X_T2, X_A0, X_A1, X_A2, X_A3, X_A4, X_A5, X_GP, X_TP,
					X_A6, X_A7, X_T3, X_T4, X_T5, X_T6};
	uint32_t ns = R->e ? 12 : 18, F = R->irq_frame;
	uint32_t common = thumb_label(T), table = thumb_label(T), bad = thumb_label(T);
	for (uint32_t l = 0; l <= R->nlines; l++) {
		struct thumb_mi *m = thumb_mi(T, TK_B);
		m->op = RV_JAL;
		m->flags = 2;   /* a slot: always the 4-byte jal */
		m->target = l ? common : bad;
		if (!l && T->guard) {
			/* an exception of a guard build to the guards' handler, before
			 * the stack is touched (docs/security.md §10) */
			m->target = UINT32_MAX;
			m->imm = (int32_t)R->guard_sym;
		}
	}
	rv_place(T, common);
	E(RV_ADDI, X_SP, X_SP, 0, -(int32_t)F);
	for (uint32_t k = 0; k < ns; k++)
		E(RV_SW, 0, X_SP, saved[k], 4 * k);
	rv_csr(T, RV_CSRRS, A0, X_ZERO, RV_CSR_MCAUSE, 0);
	E(RV_ANDI, A0, A0, 0, 31);                          /* the line */
	E(RV_SLLI, A0, A0, 0, 2);
	{
		struct thumb_mi *m = thumb_mi(T, TK_LIT);        /* the table's address */
		m->rd = A1;
		m->target = UINT32_MAX;
		m->imm = (int32_t)table;
	}
	E(RV_ADD, A1, A1, A0, 0);
	E(RV_JALR, X_RA, A1, 0, -4);                        /* line 1 is the table's first entry */
	for (uint32_t k = 0; k < ns; k++)
		E(RV_LW, saved[k], X_SP, 0, 4 * k);
	E(RV_ADDI, X_SP, X_SP, 0, (int32_t)F);
	E(RV_MRET, 0, 0, 0, 0);
	rv_place(T, bad);
	E(RV_EBREAK, 0, 0, 0, 0);
	rv_j(T, bad);
	/* the jump table: entry k is line k + 1's handler */
	rv_place(T, table);
	uint32_t far[64], nfar = 0;   /* handlers in SRAM (#[ram]), beyond a jal's reach */
	for (uint32_t k = 0; k < R->nlines; k++) {
		const struct ir_func *h = R->line_fn[k];
		struct thumb_mi *m = thumb_mi(T, TK_B);
		m->op = RV_JAL;
		m->flags = 2;
		if (h->flags & IRF_RAM) {
			m->target = thumb_label(T);
			far[nfar++] = m->target;
			far[nfar++] = T->fn_sym[h->mark];
		} else {
			m->target = UINT32_MAX;
			m->imm = (int32_t)T->fn_sym[h->mark];
		}
	}
	for (uint32_t k = 0; k + 1 < nfar; k += 2) {
		rv_place(T, far[k]);
		rv_la(T, T0, far[k + 1], 0);
		E(RV_JALR, X_ZERO, T0, 0, 0);
	}
}

/* ---- the guards (docs/security.md §10) ------------------------------------------------ */

int rv_guard_table(struct thumb *T)
{
	struct thumb_image *img = T->img;
	const struct manifest *m = T->m;
	struct rv32 *R = T->rvx;
	struct guard_layout l;
	memset(&l, 0, sizeof l);
	l.part = m->name;
	l.granule = T->guard;
	l.stack_guard = R->stack_guard;
	l.flash_start = m->flash.start;
	l.flash_size = m->flash.size;
	l.rom_start = m->protect.rom_start;
	l.rom_size = m->protect.rom_size;
	l.ram_start = m->sram.start;
	l.ram_size = m->sram.size;
	l.io_start = m->io_base;
	l.io_end = m->io_end;
	l.statics_end = img->bss_start + img->bss_size;
	if (T->has_ram) {
		/* before layout the code in SRAM counts as one granule */
		l.ramtext_start = img->ramtext_start;
		l.ramtext_size = img->ramtext_size ? img->ramtext_size : T->guard;
		l.statics_end = l.ramtext_start + l.ramtext_size;
	}
	l.cores[0].top = img->stack_top;   /* one hart: core blocks are not supported (docs/rv32.md §10) */
	l.ncores = 1;
	const struct ds_info *ds = T->p->stacks;
	if (ds && ds->has_region && ds->guard && T->ir->ds_region)
		for (uint32_t i = 0; i < img->nstatics; i++)
			if (img->statics[i].ir == T->ir->ds_region)
				for (uint32_t k = 0; k < ds->ns && l.ndata < GUARD_MAX_DATA; k++) {
					l.data[l.ndata].stack = (uint8_t)k;
					l.data[l.ndata++].at = img->statics[i].addr + ds->s[k].guard_at;
				}
	if (!img->guard) {
		img->guard = arena_alloc(T->a, sizeof *img->guard);
		img->guard_pmp = arena_alloc(T->a, sizeof *img->guard_pmp);
	}
	struct guard_table *t = img->guard;
	struct guard_pmp *e = img->guard_pmp;
	if (guard_build(&l, t) || guard_encode_pmp(t, m->protect.regions, m->protect.kind == MF_PROT_PMP, e))
		return 1;
	if (T->guard_rows && (t->n != T->guard_rows || e->n > R->pmp_entries)) {
		/* the code was emitted for the table before layout */
		error_plain("[security] mpu = \"guard\": the region table changed with the layout (%u rows, "
			    "%u PMP entries; the code has %u and %u)", t->n, e->n, T->guard_rows, R->pmp_entries);
		return 1;
	}
	memset(T->guard_word, 0, sizeof T->guard_word);
	for (uint32_t k = 0; k < e->n; k++)
		T->guard_word[TG_RBAR(k)] = e->addr[k];
	for (uint32_t k = 0; k < 4; k++)
		T->guard_word[TG_RLAR(k)] = guard_pmpcfg(e, k);
	for (uint32_t c = 0; c < GUARD_MAX_CORES; c++)
		T->guard_word[TG_LIMIT(c)] = t->limit[c];
	for (uint32_t k = 0; k < t->n; k++) {
		T->guard_word[TG_ROW_START(k)] = t->rows[k].start;
		T->guard_word[TG_ROW_END(k)] = t->rows[k].end;
	}
	return 0;
}

/* rd <- word idx of the guards' table: the value itself when the table
 * does not move with the layout (no #[ram] code), else its literal. */
static void guard_li(struct thumb *T, int rd, uint32_t idx)
{
	if (!T->has_ram)
		rv_li(T, rd, T->guard_word[idx]);
	else
		rv_la(T, rd, thumb_sym(T, TS_GUARD, idx), 0);
}

/* __pmp (§10): the PMP's addresses, then its configuration registers,
 * whose entries lock as they are written: every entry the table has, the
 * others off. With #[ram] code every entry of the unit is written from
 * the words the layout fills in. */
static void emit_pmp(struct thumb *T)
{
	uint32_t regions = T->m->protect.regions;
	for (uint32_t k = 0; k < T->rvx->pmp_entries; k++) {
		guard_li(T, T0, TG_RBAR(k));
		rv_csr(T, RV_CSRRW, X_ZERO, T0, RV_CSR_PMPADDR0 + k, 0);
	}
	for (uint32_t k = 0; k < (regions + 3) / 4; k++) {
		if (!T->has_ram && !T->guard_word[TG_RLAR(k)]) {
			rv_csr(T, RV_CSRRW, X_ZERO, X_ZERO, RV_CSR_PMPCFG0 + k, 0);
			continue;
		}
		guard_li(T, T0, TG_RLAR(k));
		rv_csr(T, RV_CSRRW, X_ZERO, T0, RV_CSR_PMPCFG0 + k, 0);
	}
	E(RV_JALR, X_ZERO, X_RA, 0, 0);
}

/* __guard (§10): every exception of a guard build, using no stack. Each
 * register into the save area (t0 by way of mscratch); the kind from
 * mcause and the address: mtval for an access fault (mepc for a fetch's),
 * or, where the core leaves mtval 0 (Hazard3), the load's or store's
 * address worked out from its encoding at mepc and the saved base
 * register; the row of the table that holds it, a data access in a stack
 * guard a stack overflow; the trap word and ~address beside it; the
 * #[trap] hook on the hart's whole stack; the reset. */
static void emit_guard(struct thumb *T)
{
	struct thumb_image *img = T->img;
	struct rv32 *R = T->rvx;
	const struct guard_table *t = img->guard;
	uint32_t nregs = R->e ? 16 : 32;
	uint32_t l_exec = thumb_label(T), l_data = thumb_label(T), l_kind = thumb_label(T);
	uint32_t l_comp = thumb_label(T), l_reg32 = thumb_label(T), l_store = thumb_label(T);
	uint32_t l_csp = thumb_label(T), l_cswsp = thumb_label(T), l_sp = thumb_label(T);
	uint32_t l_fetch = thumb_label(T), l_row = thumb_label(T), l_word = thumb_label(T);
	uint32_t hang = thumb_label(T);
	rv_csr(T, RV_CSRRW, X_ZERO, T0, RV_CSR_MSCRATCH, 0);
	rv_li(T, T0, R->guard_save);
	E(RV_SW, 0, T0, X_ZERO, 0);
	for (uint32_t k = 1; k < nregs; k++)
		if (k != X_T0)
			E(RV_SW, 0, T0, (int)k, 4 * k);
	rv_csr(T, RV_CSRRS, T1, X_ZERO, RV_CSR_MSCRATCH, 0);
	E(RV_SW, 0, T0, T1, 4 * X_T0);
	rv_csr(T, RV_CSRRS, A0, X_ZERO, RV_CSR_MCAUSE, 0);
	rv_csr(T, RV_CSRRS, A1, X_ZERO, RV_CSR_MEPC, 0);
	E(RV_ADDI, T1, X_ZERO, 0, RV_EXC_FETCH_ACCESS);
	rv_b(T, RV_BEQ, A0, T1, l_exec);
	E(RV_ADDI, T1, X_ZERO, 0, RV_EXC_LOAD_ACCESS);
	rv_b(T, RV_BEQ, A0, T1, l_data);
	E(RV_ADDI, T1, X_ZERO, 0, RV_EXC_STORE_ACCESS);
	rv_b(T, RV_BEQ, A0, T1, l_data);
	E(RV_ADDI, A0, X_ZERO, 0, GUARD_TRAP_OTHER);   /* the address: mepc */
	rv_j(T, l_kind);
	rv_place(T, l_exec);
	E(RV_ADDI, A0, X_ZERO, 0, GUARD_TRAP_EXEC);    /* the address: mepc, the fetch's */
	rv_j(T, l_kind);
	rv_place(T, l_data);
	E(RV_ADDI, A0, X_ZERO, 0, GUARD_TRAP_DATA);
	rv_csr(T, RV_CSRRS, T1, X_ZERO, RV_CSR_MTVAL, 0);
	{
		uint32_t decode = thumb_label(T);
		rv_b(T, RV_BEQ, T1, X_ZERO, decode);
		rv_mv(T, A1, T1);
		rv_j(T, l_kind);
		rv_place(T, decode);
	}
	/* the encoding at mepc: its base register's number into t1, its
	 * offset into a3 */
	E(RV_LHU, T1, A1, 0, 0);
	E(RV_ANDI, T2, T1, 0, 3);
	E(RV_ADDI, A2, X_ZERO, 0, 3);
	rv_b(T, RV_BNE, T2, A2, l_comp);
	E(RV_LHU, T2, A1, 0, 2);
	E(RV_SLLI, T2, T2, 0, 16);
	E(RV_OR, T1, T1, T2, 0);
	E(RV_SRAI, A3, T1, 0, 20);                      /* a load's: imm[11:0] */
	E(RV_ANDI, T2, T1, 0, 0x7F);
	E(RV_ADDI, A2, X_ZERO, 0, 0x23);
	rv_b(T, RV_BEQ, T2, A2, l_store);
	E(RV_ADDI, A2, X_ZERO, 0, 0x2F);
	rv_b(T, RV_BNE, T2, A2, l_reg32);
	E(RV_ADDI, A3, X_ZERO, 0, 0);                   /* an AMO, lr.w or sc.w: none */
	rv_j(T, l_reg32);
	rv_place(T, l_store);
	E(RV_SRAI, A3, T1, 0, 25);                      /* a store's: imm[11:5], imm[4:0] */
	E(RV_SLLI, A3, A3, 0, 5);
	E(RV_SRLI, T2, T1, 0, 7);
	E(RV_ANDI, T2, T2, 0, 31);
	E(RV_OR, A3, A3, T2, 0);
	rv_place(T, l_reg32);
	E(RV_SRLI, T1, T1, 0, 15);
	E(RV_ANDI, T1, T1, 0, 31);
	rv_j(T, l_fetch);
	rv_place(T, l_comp);
	rv_b(T, RV_BNE, T2, X_ZERO, l_csp);
	E(RV_SRLI, A3, T1, 0, 7);                       /* c.lw, c.sw: uimm[5:3] at 12:10 */
	E(RV_ANDI, A3, A3, 0, 0x38);
	E(RV_SRLI, T2, T1, 0, 4);                       /* uimm[2] at 6 */
	E(RV_ANDI, T2, T2, 0, 4);
	E(RV_OR, A3, A3, T2, 0);
	E(RV_SLLI, T2, T1, 0, 1);                       /* uimm[6] at 5 */
	E(RV_ANDI, T2, T2, 0, 0x40);
	E(RV_OR, A3, A3, T2, 0);
	E(RV_SRLI, T1, T1, 0, 7);                       /* rs1' at 9:7 */
	E(RV_ANDI, T1, T1, 0, 7);
	E(RV_ADDI, T1, T1, 0, 8);
	rv_j(T, l_fetch);
	rv_place(T, l_csp);
	E(RV_SRLI, T2, T1, 0, 15);
	rv_b(T, RV_BNE, T2, X_ZERO, l_cswsp);
	E(RV_SRLI, A3, T1, 0, 7);                       /* c.lwsp: uimm[5] at 12 */
	E(RV_ANDI, A3, A3, 0, 0x20);
	E(RV_SRLI, T2, T1, 0, 2);                       /* uimm[4:2] at 6:4 */
	E(RV_ANDI, T2, T2, 0, 0x1C);
	E(RV_OR, A3, A3, T2, 0);
	E(RV_SLLI, T2, T1, 0, 4);                       /* uimm[7:6] at 3:2 */
	E(RV_ANDI, T2, T2, 0, 0xC0);
	E(RV_OR, A3, A3, T2, 0);
	rv_j(T, l_sp);
	rv_place(T, l_cswsp);
	E(RV_SRLI, A3, T1, 0, 7);                       /* c.swsp: uimm[5:2] at 12:9 */
	E(RV_ANDI, A3, A3, 0, 0x3C);
	E(RV_SRLI, T2, T1, 0, 1);                       /* uimm[7:6] at 8:7 */
	E(RV_ANDI, T2, T2, 0, 0xC0);
	E(RV_OR, A3, A3, T2, 0);
	rv_place(T, l_sp);
	E(RV_ADDI, T1, X_ZERO, 0, X_SP);
	rv_place(T, l_fetch);
	E(RV_SLLI, T1, T1, 0, 2);
	E(RV_ADD, T1, T1, T0, 0);
	E(RV_LW, T1, T1, 0, 0);                         /* the base register as it was */
	E(RV_ADD, A1, T1, A3, 0);
	rv_place(T, l_kind);
	/* the row: the first whose start <= a1 < end */
	for (uint32_t k = 0; k < t->n; k++) {
		uint32_t next = thumb_label(T);
		E(RV_ADDI, A2, X_ZERO, 0, (int32_t)k);
		guard_li(T, T1, TG_ROW_START(k));
		rv_b(T, RV_BLTU, A1, T1, next);
		guard_li(T, T1, TG_ROW_END(k));
		rv_b(T, RV_BLTU, A1, T1, l_row);
		rv_place(T, next);
	}
	E(RV_ADDI, A2, X_ZERO, 0, (int32_t)t->n);
	rv_place(T, l_row);
	/* a data access in a stack guard (rows 0..): a stack overflow */
	E(RV_ADDI, T1, X_ZERO, 0, 1);
	rv_b(T, RV_BGEU, A2, T1, l_word);
	rv_b(T, RV_BNE, A0, T1, l_word);
	E(RV_ADDI, A0, X_ZERO, 0, GUARD_TRAP_STACK);
	rv_place(T, l_word);
	/* the word: code 4, the kind in bits 8-11, the row in bits 0-7; its
	 * complement in the high half; ~address beside it */
	E(RV_SLLI, A0, A0, 0, 8);
	E(RV_OR, A0, A0, A2, 0);
	E(RV_LUI, T1, 0, 0, 4);                         /* 0x4000: code 4 */
	E(RV_OR, A0, A0, T1, 0);
	rv_li(T, T2, img->trap_word);
	E(RV_XORI, T1, A1, 0, -1);
	E(RV_SW, 0, T2, T1, -4);
	E(RV_XORI, T1, A0, 0, -1);
	E(RV_SLLI, T1, T1, 0, 16);
	E(RV_OR, T1, T1, A0, 0);
	E(RV_SW, 0, T2, T1, 0);
	if (T->on_trap != UINT32_MAX) {
		/* the hook on the hart's whole stack: the faulting one may be full */
		rv_li(T, T0, img->stack_top);
		rv_mv(T, X_SP, T0);
		rv_call(T, T->on_trap);                 /* the Trap in a0, by value */
	}
	if (T->m->rvhal.reset_reg) {
		rv_li(T, T0, T->m->rvhal.reset_reg);
		rv_li(T, T1, T->m->rvhal.reset_value);
		E(RV_SW, 0, T0, T1, 0);
	}
	rv_place(T, hang);
	rv_j(T, hang);
}

void rv_emit_runtime(struct thumb *T)
{
	for (int more = 1; more && !T->errors;) {
		more = 0;
		for (uint32_t i = 0; i < T->img->nfns; i++) {
			struct thumb_fn *fn = &T->img->fns[i];
			if ((fn->kind != THF_HELPER && fn->kind != THF_RUNTIME) || fn->nmi)
				continue;
			T->cur = fn;
			T->src_file = 0;
			T->src_pos = 0;
			T->rvx->t2_known = 0;
			if (fn->kind == THF_HELPER) {
				emit_helper(T, fn->vector);
			} else if (fn->vector == -200 && T->rvx->matrix) {
				emit_irq_matrix(T);
			} else if (fn->vector == -200 && T->rvx->lp) {
				emit_irq_lp(T);
			} else if (fn->vector == -200) {
				/* the trap entry last: it stacks what the handlers'
				 * code writes, helpers included */
				int other = 0;
				for (uint32_t j = 0; j < T->img->nfns; j++) {
					const struct thumb_fn *o = &T->img->fns[j];
					other |= j != i && !o->nmi && (o->kind == THF_HELPER || o->kind == THF_RUNTIME) &&
						 o->vector != -1;
				}
				if (other) {
					more = 1;
					continue;
				}
				emit_irq(T, fn);
			} else if (fn->vector == -201) {
				emit_pmp(T);
			} else if (fn->vector == -202) {
				emit_guard(T);
			} else if (fn->vector == -2) {
				if (T->img->lib)
					emit_trap_lib(T);
				else
					emit_trap(T);
			} else if (fn->vector <= -3) {
				int reason = -3 - fn->vector;
				E(RV_ADDI, A0, X_ZERO, 0, trap_codes[reason]);
				rv_jsym(T, T->trap_main);
			}
			fn->vector = -1;
			more = 1;
		}
	}
}
