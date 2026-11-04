/* The runtime parts of an AVR image (docs/avr.md §3, §4, §6.6, §6.8, §7):
 * the vector table, the startup, the trap handler with its stubs, the
 * arithmetic helpers and the delays. Each is a part (struct avr_fn) made
 * on first use and filled by avr_emit_runtime() after the functions. */

#include "avr_impl.h"
#include "diag.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define IO_SPL 0x5D
#define IO_SPH 0x5E

static const char *const helper_names[H__KINDS] = {"mul", "smul", "udiv", "urem", "div", "rem",
						   "spin"};

static int widx(uint32_t w)
{
	return w <= 1 ? 0 : w == 2 ? 1 : w <= 4 ? 2 : 3;
}

uint32_t avr_helper(struct avr *A, int kind, uint32_t w)
{
	int id = kind * 4 + widx(w);
	if (A->helper_sym[id] != UINT32_MAX)
		return A->helper_sym[id];
	char buf[16];
	if (kind == H_SPIN)
		snprintf(buf, sizeof buf, "__spin");
	else
		snprintf(buf, sizeof buf, "__%s%u", helper_names[kind], 1u << widx(w));
	size_t n = strlen(buf);
	struct avr_fn *fn = avr_part(A, arena_strndup(A->a, buf, n), AVRF_HELPER);
	fn->vector = id;  /* which helper, until its body is emitted */
	A->helper_sym[id] = avr_sym(A, SYM_FN, avr_part_index(A, fn));
	return A->helper_sym[id];
}

uint32_t avr_trap_stub(struct avr *A, int reason)
{
	if (A->trap_sym[reason] != UINT32_MAX)
		return A->trap_sym[reason];
	if (A->trap_main == UINT32_MAX) {
		struct avr_fn *t = avr_part(A, "__trap", AVRF_RUNTIME);
		t->ret_addr = 0;
		t->vector = -2;
		A->trap_main = avr_sym(A, SYM_FN, avr_part_index(A, t));
	}
	char buf[32];
	snprintf(buf, sizeof buf, "__trap_%s", ir_trap_name(reason));
	struct avr_fn *fn = avr_part(A, arena_strndup(A->a, buf, strlen(buf)), AVRF_RUNTIME);
	fn->vector = -3 - reason;
	A->trap_sym[reason] = avr_sym(A, SYM_FN, avr_part_index(A, fn));
	return A->trap_sym[reason];
}

static void ldi(struct avr *A, int d, int k)
{
	avr_op(A, AVR_LDI, d, 0, k & 0xFF);
}

/* ---- vectors and startup -------------------------------------------------- */

void avr_emit_vectors(struct avr *A, struct avr_fn *vec)
{
	(void)vec;
	const struct manifest *m = A->m;
	struct ir_program *ir = A->ir;
	/* The table ends at the last vector the program binds when
	 * vector_enables() proved that no unbound vector's interrupt can be
	 * enabled (opt = "size", docs/avr.md §4): the entries after it are
	 * never jumped to. With no vector bound there is then no table at
	 * all, and the startup is at the reset vector. */
	uint32_t nv = m->nvectors;
	if (A->vec_trunc) {
		nv = 0;
		for (uint32_t k = 0; k < ir->nvectors; k++)
			if (ir->vectors[k].fn && ir->vectors[k].number >= 0 &&
			    (uint32_t)ir->vectors[k].number + 1 > nv)
				nv = (uint32_t)ir->vectors[k].number + 1;
	}
	for (uint32_t v = 0; v < nv && v < m->nvectors; v++) {
		if (v == 0) {
			avr_rjmp_sym(A, A->init_sym);
			continue;
		}
		uint32_t sym = UINT32_MAX;
		for (uint32_t k = 0; k < ir->nvectors; k++)
			if (ir->vectors[k].number == (int)v && ir->vectors[k].fn)
				sym = A->fn_sym[ir->vectors[k].fn->mark];
		if (sym == UINT32_MAX) {
			if (A->img->opt == AVR_OPT_SIZE) {
				sym = avr_sym(A, SYM_ABS, 0);
			} else {
				if (A->sym_bad == UINT32_MAX) {
					struct avr_fn *b = avr_part(A, "__bad_interrupt", AVRF_RUNTIME);
					b->ret_addr = 2;   /* the interrupt pushes the PC */
					b->vector = -1;
					A->sym_bad = avr_sym(A, SYM_FN, avr_part_index(A, b));
				}
				sym = A->sym_bad;
			}
		}
		avr_rjmp_sym(A, sym);
	}
}

/* The bit of field name in register r, or dflt. */
static int field_bit(const struct manifest *m, const char *reg, const char *name, int dflt)
{
	const struct mf_reg *r = manifest_reg(m, reg);
	if (!r || !r->decl || !r->decl->reg)
		return dflt;
	for (uint32_t i = 0; i < r->decl->reg->n; i++)
		if (!strcmp(r->decl->reg->f[i].name, name))
			return r->decl->reg->f[i].lsb;
	return dflt;
}

/* X runs from where it is up to end (exclusive), doing body each byte;
 * when X stays below 256 bytes from where it starts (start), its low
 * byte alone says when it is done. */
static void loop_to(struct avr *A, uint32_t start, uint32_t end, int lpm, uint32_t count)
{
	int whole = end - start >= 256;
	if (whole)
		ldi(A, 25, (int)(end >> 8));
	uint32_t l = avr_label(A);
	avr_place(A, l);
	if (lpm) {
		struct avr_mi *mi = avr_mi(A, MI_OP);
		mi->op = AVR_LPMZ;
		mi->d = R_TMP;
		mi->mode = AVR_POSTINC;
		avr_st(A, R_XL, AVR_POSTINC, R_TMP);
	} else {
		avr_st(A, R_XL, AVR_POSTINC, R_ZERO);
	}
	avr_op(A, AVR_CPI, R_XL, 0, (int)(end & 0xFF));
	if (whole)
		avr_op(A, AVR_CPC, R_XH, 25, 0);
	avr_br(A, SR_Z, 0, l);
	avr_loop_mark(A, l, count);
}

void avr_emit_init(struct avr *A, struct avr_fn *init)
{
	(void)init;
	struct avr_image *img = A->img;
	avr_op(A, AVR_EOR, R_ZERO, R_ZERO, 0);
	if (A->boot_record && A->wdtcr && A->mcusr && A->img->reserved >= 2) {
		/* The boot record (docs/avr.md §7): MCUSR read and cleared, the
		 * watchdog stopped, and the reserved word turned into what
		 * power.wake_cause() reads: a trap the handler wrote just before
		 * this watchdog reset gets bit 15 set (so a later reset does not
		 * report it again); any other reset leaves MCUSR's flags in the
		 * low byte and 0 above. */
		int wde = field_bit(A->m, "WDTCR", "wde", 3), wdce = field_bit(A->m, "WDTCR", "wdce", 4);
		int wdrf = field_bit(A->m, "MCUSR", "wdrf", 3);
		avr_in(A, 24, A->mcusr);
		avr_out(A, A->mcusr, R_ZERO);
		ldi(A, 25, (1 << wdce) | (1 << wde));
		avr_out(A, A->wdtcr, 25);
		avr_out(A, A->wdtcr, R_ZERO);
		uint32_t plain = avr_label(A), done = avr_label(A);
		struct avr_mi *m = avr_mi(A, MI_OP);
		m->op = AVR_SBRS;
		m->d = 24;
		m->b = (uint8_t)wdrf;
		avr_rjmp(A, plain);
		avr_in(A, 25, (uint16_t)A->ramend);
		m = avr_mi(A, MI_OP);
		m->op = AVR_SBRC;
		m->d = 25;
		m->b = 7;
		avr_rjmp(A, plain);
		avr_op(A, AVR_CPI, 25, 0, 0x10);
		avr_br(A, SR_C, 1, plain);
		avr_op(A, AVR_ORI, 25, 0, 0x80);
		avr_out(A, (uint16_t)A->ramend, 25);
		avr_rjmp(A, done);
		avr_place(A, plain);
		avr_out(A, (uint16_t)A->ramend, R_ZERO);
		avr_out(A, (uint16_t)(A->ramend - 1), 24);
		avr_place(A, done);
	} else if (A->trap_main != UINT32_MAX && A->wdtcr && A->mcusr) {
		int wde = field_bit(A->m, "WDTCR", "wde", 3), wdce = field_bit(A->m, "WDTCR", "wdce", 4);
		avr_out(A, A->mcusr, R_ZERO);
		ldi(A, 24, (1 << wdce) | (1 << wde));
		avr_out(A, A->wdtcr, 24);
		avr_out(A, A->wdtcr, R_ZERO);
	}
	/* SP only when something uses the stack: a call, a push, an
	 * interrupt, or a main that returns; Y only for main's frame. */
	int stack = A->ir->nvectors || !A->main_never;
	for (uint32_t f = 0; f < img->nfns && !stack; f++)
		for (uint32_t i = 0; i < img->fns[f].nmi && !stack; i++) {
			const struct avr_mi *m = &img->fns[f].mi[i];
			stack = m->kind == MI_RCALL || (m->kind == MI_OP && m->op == AVR_PUSH);
		}
	/* SP keeps its reset value, RAMEND, when that is where the stack
	 * starts (no reserved bytes in use, no frame of main above it). */
	stack = stack && img->sp0 != A->ramend;
	if (stack || A->main_frame) {
		ldi(A, R_YL, (int)(img->sp0 & 0xFF));
		ldi(A, R_YH, (int)(img->sp0 >> 8));
	}
	img->sets_sp = (uint8_t)stack;
	if (stack) {
		avr_out(A, IO_SPH, R_YH);
		avr_out(A, IO_SPL, R_YL);
	}
	if (img->data_size) {
		ldi(A, R_XL, (int)(img->data_start & 0xFF));
		ldi(A, R_XH, (int)(img->data_start >> 8));
		uint32_t s = avr_sym(A, SYM_DATALOAD, 0);
		avr_ldi_sym(A, R_ZL, s, 0, 0);
		avr_ldi_sym(A, R_ZH, s, 1, 0);
		loop_to(A, img->data_start, img->data_start + img->data_size, 1, img->data_size);
	}
	if (img->bss_size) {
		/* The smallest of three (docs/avr.md §3): `sts a, r1` per byte
		 * (4 bytes each), `st X+, r1` per byte (2 each, after X is
		 * loaded unless the .data copy left it there), or the loop. */
		uint32_t n = img->bss_size, xset = img->data_size ? 0 : 4;
		uint32_t c_sts = 4 * n, c_st = xset + 2 * n, c_loop = xset + 6 + (n >= 256 ? 4 : 0);
		if (c_sts <= c_st && c_sts <= c_loop) {
			for (uint32_t i = 0; i < n; i++) {
				struct avr_mi *mi = avr_mi(A, MI_OP);
				mi->op = AVR_STS;
				mi->d = R_ZERO;
				mi->k = (uint16_t)(img->bss_start + i);
			}
		} else {
			if (!img->data_size) {
				ldi(A, R_XL, (int)(img->bss_start & 0xFF));
				ldi(A, R_XH, (int)(img->bss_start >> 8));
			}
			if (c_st <= c_loop)
				for (uint32_t i = 0; i < n; i++)
					avr_st(A, R_XL, AVR_POSTINC, R_ZERO);
			else
				loop_to(A, img->data_size ? img->data_start + img->data_size : img->bss_start,
					img->bss_start + img->bss_size, 0, img->bss_size);
		}
	}
	uint32_t main_sym = A->fn_sym[A->img->fns[A->main_fn].ir->mark];
	/* The program has ISRs: interrupts on (docs/avr.md §3); the micro
	 * executor sets I itself before its first poll (docs/exec.md §3). */
	if (A->ir->nvectors && !(A->img->fns[A->main_fn].ir->flags & IRF_START))
		avr_sreg(A, AVR_BSET, SR_I);
	if (A->main_never)  /* main follows: fall into it */
		return;
	avr_rcall(A, main_sym);
	avr_sreg(A, AVR_BCLR, SR_I);
	uint32_t l = avr_label(A);
	avr_place(A, l);
	avr_op(A, AVR_BREAK, 0, 0, 0);
	avr_rjmp(A, l);
}

/* ---- traps (docs/avr.md §7) ------------------------------------------------- */

static void emit_trap(struct avr *A)
{
	avr_sreg(A, AVR_BCLR, SR_I);
	avr_op(A, AVR_POP, R_ZH, 0, 0);   /* the return address: high byte first */
	avr_op(A, AVR_POP, R_ZL, 0, 0);
	avr_op(A, AVR_SBIW, R_ZL, 0, 1);   /* the word address of the rcall */
	avr_op(A, AVR_ANDI, R_ZH, 0, 0x0F);
	avr_op(A, AVR_OR, R_ZH, 24, 0);
	if (A->img->reserved >= 2) {
		struct avr_mi *m = avr_mi(A, MI_OP);
		m->op = AVR_STS;
		m->d = R_ZL;
		m->k = (uint16_t)(A->ramend - 1);
	}
	if (A->img->reserved >= 1) {
		struct avr_mi *m = avr_mi(A, MI_OP);
		m->op = AVR_STS;
		m->d = R_ZH;
		m->k = (uint16_t)A->ramend;
	}
	/* The program's #[trap] fn on_trap(t: Trap), with the word as its
	 * Trap: a two-byte struct, passed by value in r25:r24 (docs/avr.md
	 * §5, §7). */
	if (A->on_trap != UINT32_MAX) {
		avr_op(A, AVR_MOVW, 24, R_ZL, 0);
		avr_rcall(A, A->on_trap);
	}
	if (A->wdtcr) {
		int wde = field_bit(A->m, "WDTCR", "wde", 3), wdce = field_bit(A->m, "WDTCR", "wdce", 4);
		ldi(A, 24, (1 << wdce) | (1 << wde));
		avr_out(A, A->wdtcr, 24);
		ldi(A, 24, 1 << wde);
		avr_out(A, A->wdtcr, 24);
	}
	uint32_t l = avr_label(A);
	avr_place(A, l);
	avr_rjmp(A, l);
}

/* ---- helpers (docs/avr.md §6.6) ----------------------------------------------- */

/* Operand registers of a helper for w bytes: a, b (the calling
 * convention), and a work run r of w registers that overlaps neither. */
static void helper_regs(uint32_t w, uint8_t *a, uint8_t *b, uint8_t *r)
{
	uint32_t sizes[2] = {w, w};
	uint8_t base[2];
	avr_arg_regs(sizes, 2, base);
	static const uint8_t r4[4] = {26, 27, 30, 31};
	for (uint32_t i = 0; i < w; i++) {
		a[i] = (uint8_t)(base[0] + i);
		b[i] = (uint8_t)(base[1] + i);
		r[i] = w == 8 ? (uint8_t)(2 + i) : r4[i];
	}
}

static void push_range(struct avr *A, int lo, int hi)
{
	for (int r = lo; r <= hi; r++)
		avr_op(A, AVR_PUSH, r, 0, 0);
}

static void pop_range(struct avr *A, int lo, int hi)
{
	for (int r = hi; r >= lo; r--)
		avr_op(A, AVR_POP, r, 0, 0);
}

/* Z flag <- (x == 0), using r0. */
static void test_zero(struct avr *A, const uint8_t *x, uint32_t w)
{
	avr_op(A, AVR_MOV, R_TMP, x[0], 0);
	for (uint32_t i = 1; i < w; i++)
		avr_op(A, AVR_OR, R_TMP, x[i], 0);
	if (w == 1)
		avr_op(A, AVR_AND, R_TMP, R_TMP, 0);
}

/* x <- -x, in place. */
static void negate(struct avr *A, const uint8_t *x, uint32_t w)
{
	for (uint32_t i = 0; i < w; i++)
		avr_op(A, AVR_COM, x[i], 0, 0);
	avr_sreg(A, AVR_BSET, SR_C);
	for (uint32_t i = 0; i < w; i++)
		avr_op(A, AVR_ADC, x[i], R_ZERO, 0);
}

/* When bit 7 of r is set: x <- -x. */
static void negate_if(struct avr *A, int r, const uint8_t *x, uint32_t w)
{
	uint32_t skip = avr_label(A);
	avr_rbit(A, AVR_SBRS, r, 7);
	avr_rjmp(A, skip);
	negate(A, x, w);
	avr_place(A, skip);
}

static void emit_mul(struct avr *A, uint32_t w)
{
	uint8_t a[8], b[8], p[8];
	helper_regs(w, a, b, p);
	if (w == 8)
		push_range(A, 2, 17);
	avr_sreg(A, AVR_BCLR, SR_T);
	for (uint32_t i = 0; i < w; i++)
		avr_op(A, AVR_MOV, p[i], R_ZERO, 0);
	uint32_t loop = avr_label(A), done = avr_label(A), noadd = avr_label(A), nov = avr_label(A);
	avr_place(A, loop);
	test_zero(A, b, w);
	avr_br(A, SR_Z, 1, done);
	for (uint32_t i = w; i-- > 0;)
		avr_op(A, i == w - 1 ? AVR_LSR : AVR_ROR, b[i], 0, 0);
	avr_br(A, SR_C, 0, noadd);
	for (uint32_t i = 0; i < w; i++)
		avr_op(A, i ? AVR_ADC : AVR_ADD, p[i], a[i], 0);
	avr_br(A, SR_C, 0, noadd);
	avr_sreg(A, AVR_BSET, SR_T);
	avr_place(A, noadd);
	test_zero(A, b, w);
	avr_br(A, SR_Z, 1, done);
	for (uint32_t i = 0; i < w; i++)
		avr_op(A, i ? AVR_ADC : AVR_ADD, a[i], a[i], 0);
	avr_br(A, SR_C, 0, nov);
	avr_sreg(A, AVR_BSET, SR_T);
	avr_place(A, nov);
	avr_rjmp(A, loop);
	/* b loses a bit each pass: at most 8w passes (docs/avr.md §6.6). */
	avr_loop_mark_max(A, loop, 8 * (int64_t)w);
	avr_place(A, done);
	for (uint32_t i = 0; i < w; i++)
		avr_op(A, AVR_MOV, a[i], p[i], 0);
	if (w == 8)
		pop_range(A, 2, 17);
	avr_op(A, AVR_RET, 0, 0, 0);
}

static void emit_smul(struct avr *A, uint32_t w)
{
	uint8_t a[8], b[8], p[8];
	helper_regs(w, a, b, p);
	if (w == 8)
		push_range(A, 10, 17);
	avr_op(A, AVR_MOV, R_TMP, a[w - 1], 0);
	avr_op(A, AVR_EOR, R_TMP, b[w - 1], 0);
	avr_op(A, AVR_PUSH, R_TMP, 0, 0);
	negate_if(A, a[w - 1], a, w);
	negate_if(A, b[w - 1], b, w);
	avr_rcall(A, avr_helper(A, H_MUL, w));
	avr_op(A, AVR_POP, R_TMP, 0, 0);
	uint32_t fits = avr_label(A), ovf = avr_label(A), sign = avr_label(A);
	avr_rbit(A, AVR_SBRS, a[w - 1], 7);
	avr_rjmp(A, fits);
	/* The top bit is set: only MIN of a negative product fits. */
	avr_rbit(A, AVR_SBRS, R_TMP, 7);
	avr_rjmp(A, ovf);
	avr_op(A, AVR_CPI, a[w - 1], 0, 0x80);
	for (uint32_t i = 0; i + 1 < w; i++)
		avr_op(A, AVR_CPC, a[i], R_ZERO, 0);
	avr_br(A, SR_Z, 1, fits);
	avr_place(A, ovf);
	avr_sreg(A, AVR_BSET, SR_T);
	avr_place(A, fits);
	(void)sign;
	negate_if(A, R_TMP, a, w);
	if (w == 8)
		pop_range(A, 10, 17);
	avr_op(A, AVR_RET, 0, 0, 0);
}

static void emit_udiv(struct avr *A, uint32_t w, int rem)
{
	uint8_t a[8], b[8], r[8];
	helper_regs(w, a, b, r);
	if (w == 8)
		push_range(A, 2, 9);
	ldi(A, 26, (int)(8 * w));
	avr_op(A, AVR_MOV, R_ZERO, 26, 0);
	for (uint32_t i = 0; i < w; i++)
		avr_op(A, AVR_EOR, r[i], r[i], 0);
	uint32_t loop = avr_label(A), skip = avr_label(A), sub = avr_label(A);
	avr_place(A, loop);
	for (uint32_t i = 0; i < w; i++)
		avr_op(A, i ? AVR_ADC : AVR_ADD, a[i], a[i], 0);
	for (uint32_t i = 0; i < w; i++)
		avr_op(A, AVR_ADC, r[i], r[i], 0);
	avr_br(A, SR_C, 1, sub);  /* the remainder passed w bytes: it is above b */
	for (uint32_t i = 0; i < w; i++)
		avr_op(A, i ? AVR_CPC : AVR_CP, r[i], b[i], 0);
	avr_br(A, SR_C, 1, skip);
	avr_place(A, sub);
	for (uint32_t i = 0; i < w; i++)
		avr_op(A, i ? AVR_SBC : AVR_SUB, r[i], b[i], 0);
	avr_op(A, AVR_INC, a[0], 0, 0);
	avr_place(A, skip);
	avr_op(A, AVR_DEC, R_ZERO, 0, 0);
	avr_br(A, SR_Z, 0, loop);
	avr_loop_mark(A, loop, 8 * w);
	if (rem)
		for (uint32_t i = 0; i < w; i++)
			avr_op(A, AVR_MOV, a[i], r[i], 0);
	if (w == 8)
		pop_range(A, 2, 9);
	avr_op(A, AVR_RET, 0, 0, 0);
}

static void emit_div(struct avr *A, uint32_t w, int rem)
{
	uint8_t a[8], b[8], r[8];
	helper_regs(w, a, b, r);
	if (w == 8)
		push_range(A, 10, 17);
	avr_op(A, AVR_MOV, R_TMP, a[w - 1], 0);
	if (!rem)
		avr_op(A, AVR_EOR, R_TMP, b[w - 1], 0);
	avr_op(A, AVR_PUSH, R_TMP, 0, 0);
	negate_if(A, a[w - 1], a, w);
	negate_if(A, b[w - 1], b, w);
	avr_rcall(A, avr_helper(A, rem ? H_UREM : H_UDIV, w));
	avr_op(A, AVR_POP, R_TMP, 0, 0);
	negate_if(A, R_TMP, a, w);
	if (w == 8)
		pop_range(A, 10, 17);
	avr_op(A, AVR_RET, 0, 0, 0);
}

static void emit_spin(struct avr *A)
{
	/* 8 cycles of subi/sbci and a taken brcc: 10 cycles a pass. */
	uint64_t step = (10ull * 1000000000ull + A->m->clock_hz / 2) / A->m->clock_hz;
	uint32_t loop = avr_label(A);
	avr_place(A, loop);
	for (int i = 0; i < 8; i++)
		avr_op(A, i ? AVR_SBCI : AVR_SUBI, 18 + i, 0, (int)((step >> (8 * i)) & 0xFF));
	avr_br(A, SR_C, 0, loop);
	avr_loop_mark(A, loop, -1);
	avr_op(A, AVR_RET, 0, 0, 0);
}

void avr_emit_runtime(struct avr *A)
{
	struct avr_image *img = A->img;
	/* Parts made on demand, in the order they were made; emitting one
	 * may make another (a signed helper calls the unsigned one). */
	for (uint32_t i = 0; i < img->nfns; i++) {
		struct avr_fn *fn = &img->fns[i];
		if (fn->nmi || (fn->kind != AVRF_HELPER && fn->kind != AVRF_RUNTIME))
			continue;
		A->cur = fn;
		if (fn->kind == AVRF_HELPER) {
			int id = fn->vector, kind = id / 4;
			uint32_t w = 1u << (id % 4);
			fn->vector = -1;
			switch (kind) {
			case H_MUL: emit_mul(A, w); break;
			case H_SMUL: emit_smul(A, w); break;
			case H_UDIV: emit_udiv(A, w, 0); break;
			case H_UREM: emit_udiv(A, w, 1); break;
			case H_DIV: emit_div(A, w, 0); break;
			case H_REM: emit_div(A, w, 1); break;
			default: emit_spin(A); break;
			}
			uint32_t pushed = 0;
			for (uint32_t k = 0; k < fn->nmi; k++)
				pushed += fn->mi[k].kind == MI_OP && fn->mi[k].op == AVR_PUSH;
			fn->pushed = pushed;
		} else if (fn->vector == -1) {
			avr_op(A, AVR_RETI, 0, 0, 0);
		} else if (fn->vector == -2) {
			emit_trap(A);
			fn->vector = -1;
		} else {
			int reason = -3 - fn->vector;
			fn->vector = -1;
			ldi(A, 24, (reason + 1) << 4);
			avr_rjmp_sym(A, A->trap_main);
			fn->ret_addr = 2;
		}
	}
}

/* ---- delays (docs/avr.md §6.8) -------------------------------------------------- */

static void pad(struct avr *A, uint64_t c)
{
	for (; c >= 2; c -= 2)
		avr_op(A, AVR_RJMP, 0, 0, 0);  /* rjmp .+0: 2 cycles, 1 word */
	if (c)
		avr_op(A, AVR_NOP, 0, 0, 0);
}

int avr_emit_delay(struct avr *A, uint64_t c)
{
	static const uint8_t regs[4] = {R_XL, R_XH, R_ZL, R_ZH};
	if (c < 6) {
		pad(A, c);
		return 0;
	}
	int bytes;
	uint64_t n, fixed;
	if (c <= 3 * 256 + 2) {
		bytes = 1;
		n = c / 3;
		fixed = 0;
	} else if (c <= 4ull * 65536 + 4) {
		bytes = 2;
		n = (c - 1) / 4;
		fixed = 1;
	} else if (c <= 5ull * (1ull << 24) + 6) {
		bytes = 3;
		n = (c - 2) / 5;
		fixed = 2;
	} else if (c <= 6ull * (1ull << 32) + 8) {
		bytes = 4;
		n = (c - 3) / 6;
		fixed = 3;
	} else {
		return -1;
	}
	uint64_t per = bytes == 1 ? 3 : (uint64_t)bytes + 2;
	for (int i = 0; i < bytes; i++)
		ldi(A, regs[i], (int)((n >> (8 * i)) & 0xFF));
	uint32_t loop = avr_label(A);
	avr_place(A, loop);
	if (bytes == 1) {
		avr_op(A, AVR_DEC, R_XL, 0, 0);
	} else if (bytes == 2) {
		avr_op(A, AVR_SBIW, R_XL, 0, 1);
	} else {
		for (int i = 0; i < bytes; i++)
			avr_op(A, i ? AVR_SBCI : AVR_SUBI, regs[i], 0, i ? 0 : 1);
	}
	avr_br(A, SR_Z, 0, loop);
	avr_loop_mark(A, loop, (int64_t)n);
	pad(A, c - (per * n + fixed));
	return 0;
}
