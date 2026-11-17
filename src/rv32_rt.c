/* The RV32 backend's runtime (docs/rv32.md §3, §4, §6.6, §7): the startup,
 * the trap entry with the jump table of the manifest's interrupts, the
 * trap handler and its stubs, and the helpers. Everything here is machine
 * code written out by hand; the registers a helper may change are the
 * caller-saved ones of RV32E (a0-a5, t0-t2), so one body serves every part. */

#include "rv32_impl.h"
#include "diag.h"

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
	/* the trap entry, when the program binds an interrupt: mtvec, direct */
	int bound = 0;
	for (uint32_t v = 0; v < T->ir->nvectors; v++)
		bound |= T->ir->vectors[v].fn != NULL;
	if (bound) {
		struct thumb_fn *fn = thumb_part(T, "__irq", THF_RUNTIME);
		fn->vector = -200;
		R->irq_sym = thumb_sym(T, TS_FN, thumb_part_index(T, fn));
		/* what it stacks: ra, t0-t2, a0-a5 (a6, a7, t3-t6), gp and tp */
		R->irq_frame = R->e ? 48 : 80;
		rv_la(T, T0, R->irq_sym, 0);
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
	if (T->has_ram) {
		/* .ramtext (docs/rv32.md §8): its bytes follow the .data image */
		rv_la(T, T0, thumb_sym(T, TS_RAMLOAD, 0), 0);
		rv_li(T, T1, img->ramtext_start);
		rv_la(T, T2, thumb_sym(T, TS_RAMEND, 0), 0);
		copy_loop(T, 1, 1);
		T->ram_loop = T->cur->nmi - 1;
	}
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
	if (bound) {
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
	uint32_t wr = handlers_write(T) | 1u << X_RA | 1u << X_T0 | 1u << X_T1 | 1u << X_A0 | 1u << X_A1;
	uint8_t saved[18];
	uint32_t ns = 0;
	for (uint32_t k = 0; k < (R->e ? 12u : 18u); k++)
		if (wr >> all[k] & 1)
			saved[ns++] = all[k];
	R->irq_frame = R->e ? 4 * ns : (4 * ns + 15) & ~15u;
	uint32_t F = R->irq_frame;
	uint32_t loop = thumb_label(T), out = thumb_label(T), table = thumb_label(T), bad = thumb_label(T);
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
	 * the last bound one */
	if (!R->irq_full && nb && nb <= 4 && 14 * nb + 4 < 4 * top + 12) {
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
			} else if (fn->vector == -2) {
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
