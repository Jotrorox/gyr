/* The AVR backend: instruction selection, function code, statics and the
 * driver (docs/avr.md). avr_ra.c allocates registers, avr_rt.c emits the
 * runtime parts, avr_out.c lays the image out, encodes it and prints it.
 *
 * Code is generated as machine instructions (struct avr_mi) into parts
 * (struct avr_fn); labels are local to a part, symbols global. Every
 * value is processed byte by byte, low byte first, through an operand
 * view (struct ov) that is a register run, a frame slot (Y+q) or an
 * immediate, so all widths share one code path (docs/avr.md §6). */

#include "avr_impl.h"
#include "fmt.h"
#include "comptime.h"
#include "opt.h"
#include "opt_speed.h"
#include "diag.h"

#include <assert.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

/* Instructions of the backend's own, on its copy of a function (agg_regs,
 * docs/avr.md §5): the bytes of a register that holds an aggregate. */
enum {
	X_EXTRACT = IR__COUNT + 1,   /* %d = bytes k.. of a[0] */
	X_INSERT,                    /* bytes k..k+j of dst <- a[n-1]; a[0] is dst when n == 2 */
};

/* ---- sizes and the calling convention ------------------------------------- */

uint32_t avr_scalar_size(struct type *t)
{
	if (!t || t->kind == TY_UNIT || t->kind == TY_NEVER || type_layout(t) != 0)
		return 0;
	return t->size;
}

uint32_t avr_arg_regs(const uint32_t *sizes, uint32_t n, uint8_t *base)
{
	uint32_t mask = 0;
	int reg = 26, stack = 0;
	for (uint32_t i = 0; i < n; i++) {
		int sz = (int)((sizes[i] + 1) & ~1u);
		base[i] = 0;
		if (!sz)
			continue;
		if (stack || reg - sz < 8) {
			stack = 1;
			continue;
		}
		reg -= sz;
		base[i] = (uint8_t)reg;
		mask |= (uint32_t)(((1ull << sz) - 1) << reg);
	}
	return mask;
}

uint32_t avr_stack_args(const uint32_t *sizes, uint32_t n, const uint8_t *base, uint32_t *off)
{
	uint32_t total = 0;
	for (uint32_t i = 0; i < n; i++) {
		off[i] = total;
		if (sizes[i] && !base[i])
			total += sizes[i];
	}
	return total;
}

uint8_t avr_ret_reg(uint32_t n)
{
	return n <= 2 ? 24 : n <= 4 ? 22 : 18;
}

/* The convention of c (docs/avr.md §5): avr-gcc's. A scalar parameter
 * passes its bytes; an aggregate (byval) passes its bytes too, by value,
 * in registers by the same rule or on the stack; the hidden sret address
 * passes 2 bytes, unless the result is an aggregate of at most 8 bytes,
 * which comes back in registers as a scalar of its size would. */
static void abi_of(const struct ir_func *c, struct avr_abi *a)
{
	memset(a, 0, sizeof *a);
	a->np = c->nparams < IR_MAX_ARGS + 1 ? c->nparams : IR_MAX_ARGS + 1;
	uint32_t rs = c->ret && c->ret->kind != TY_UNIT && c->ret->kind != TY_NEVER
		? avr_scalar_size(c->ret) : 0;
	a->retagg = c->sret && rs >= 1 && rs <= 8;
	a->ret = !c->sret || a->retagg ? rs : 0;
	for (uint32_t j = 0; j < a->np; j++) {
		struct type *t = c->regs[j].ty;
		if (c->sret && j == 0)
			a->size[j] = a->retagg ? 0 : 2;
		else if (c->byval && c->byval[j] && t && t->kind == TY_REF)
			a->size[j] = avr_scalar_size(t->a);
		else
			a->size[j] = avr_scalar_size(t);
	}
	a->mask = avr_arg_regs(a->size, a->np, a->base);
	a->stack = avr_stack_args(a->size, a->np, a->base, a->off);
}

/* Is parameter j of c an aggregate passed by value on the stack? Its
 * register then holds the address of those bytes in the callee. */
static int byval_on_stack(const struct avr *A, const struct ir_func *c, uint32_t j)
{
	const struct avr_abi *a = &A->abi[c->mark];
	return j < a->np && c->byval && c->byval[j] && !(c->sret && j == 0) && a->size[j] &&
	       !a->base[j];
}

static int is_signed(const struct type *t)
{
	return t && t->kind == TY_INT && (t->flags & INT_SIGNED);
}

static int is_be(const struct type *t)
{
	if (!t || t->kind != TY_INT || !(t->flags & INT_ENDIAN) || !t->name)
		return 0;
	size_t n = strlen(t->name);
	return n >= 2 && !strcmp(t->name + n - 2, "be");
}

static int log2_exact(uint64_t v)
{
	if (!v || (v & (v - 1)))
		return -1;
	int k = 0;
	while (v >>= 1)
		k++;
	return k;
}

/* A mul/div/rem done inline as a shift or a mask (docs/avr.md §6.6):
 * returns 1 and the shift (or mask width) for a power of two. *swap: the
 * immediate is the left operand of a mul. */
static int arith_inline(const struct ir_func *f, const struct ir_insn *in, int *k, int *swap)
{
	struct type *t = avr_rty(f, in->dst);
	uint32_t n = avr_scalar_size(t);
	uint64_t m = n >= 8 ? ~0ull : (1ull << (8 * n)) - 1;
	*swap = 0;
	if (in->op == IR_MUL) {
		for (int s = 0; s < 2; s++) {
			const struct ir_opnd *o = &in->a[s ? 0 : 1];
			if (o->kind == IRO_IMM && (*k = log2_exact((uint64_t)o->imm & m)) >= 0) {
				*swap = s;
				return 1;
			}
		}
		return 0;
	}
	if ((in->op == IR_DIV || in->op == IR_REM) && !is_signed(t) && in->a[1].kind == IRO_IMM &&
	    (*k = log2_exact((uint64_t)in->a[1].imm & m)) >= 0)
		return 1;
	return 0;
}

/* The helper an instruction calls, as kind and width, or -1. */
static int helper_of(const struct avr *A, const struct ir_func *f, const struct ir_insn *in, uint32_t *w)
{
	int k, swap;
	switch (in->op) {
	case IR_MUL: case IR_DIV: case IR_REM:
		if (arith_inline(f, in, &k, &swap))
			return -1;
		*w = avr_scalar_size(avr_rty(f, in->dst));
		if (in->op == IR_MUL) {
			if (A->avr5 && (*w == 1 || *w == 2))
				return -1;
			return H_MUL;
		}
		if (is_signed(avr_rty(f, in->dst)))
			return in->op == IR_DIV ? H_DIV : H_REM;
		return in->op == IR_DIV ? H_UDIV : H_UREM;
	case IR_CHECK_MUL: case IR_OVF_MUL: {
		struct type *t = in->op == IR_CHECK_MUL ? in->ty
			: in->a[0].kind == IRO_REG ? avr_rty(f, in->a[0].reg)
			: in->a[1].kind == IRO_REG ? avr_rty(f, in->a[1].reg) : NULL;
		if (!t)
			return -1;  /* both immediate: folded by lowering */
		*w = avr_scalar_size(t);
		if (A->avr5 && *w == 1)
			return -1;
		return is_signed(t) ? H_SMUL : H_MUL;
	}
	case IR_INTRINSIC:
		if (in->aux == IRI_UNIT) {
			*w = avr_scalar_size(avr_rty(f, in->dst));
			int64_t s = ir_unit_scale(in->name);
			if (log2_exact((uint64_t)s) >= 0 || (A->avr5 && (*w == 1 || *w == 2)))
				return -1;
			return H_MUL;
		}
		if (in->aux == IRI_SPIN && in->n == 1 && in->a[0].kind == IRO_REG) {
			*w = 8;
			return H_SPIN;
		}
		if (in->aux == IRI_UART_TX) {
			*w = 1;
			return H_UART;
		}
		if (in->aux == IRI_RUN_CODE) {   /* a call through Z (docs/avr.md §6.10) */
			*w = 2;
			return H_RUN;
		}
		return -1;
	default:
		return -1;
	}
}

int avr_calllike(struct avr *A, const struct ir_func *f, const struct ir_insn *in, uint32_t *args)
{
	*args = 0;
	uint32_t sizes[IR_MAX_ARGS + 1];
	uint8_t base[IR_MAX_ARGS + 1];
	if (in->op == IR_CALL) {
		*args = A->abi[in->callee->mark].mask;
		return 1;
	}
	uint32_t w;
	int h = helper_of(A, f, in, &w);
	if (h < 0)
		return 0;
	if (h == H_UART) {
		*args = REGBIT(UART_BYTE_REG) | REGBIT(UART_MASK_REG);
		return 1;
	}
	sizes[0] = sizes[1] = w;
	*args = avr_arg_regs(sizes, h == H_SPIN ? 1 : 2, base);
	return 1;
}

/* The bit time of a uart_tx (docs/avr.md §6.9); 0 when it is no bit time
 * the transmitter can make (the error comes when it is emitted). */
static uint32_t uart_cycles_of(struct avr *A, const struct ir_insn *in)
{
	uint64_t c;
	char err[300];
	if (in->n < 3 || in->a[2].kind != IRO_IMM ||
	    fmt_uart_cycles(A->m->clock_hz, (uint64_t)in->a[2].imm, A->m->name, &c, err, sizeof err))
		return 0;
	return (uint32_t)c;
}

uint32_t avr_clobbers(struct avr *A, const struct ir_func *f, const struct ir_insn *in)
{
	uint32_t w;
	if (in->op == IR_INTRINSIC && helper_of(A, f, in, &w) == H_UART) {
		uint32_t c = uart_cycles_of(A, in);
		return c ? avr_uart_clobbers(c) : MASK_CALL_USED;
	}
	return MASK_CALL_USED;
}

/* ---- emission ------------------------------------------------------------- */

struct avr_mi *avr_mi(struct avr *A, int kind)
{
	struct avr_fn *fn = A->cur;
	if (fn->nmi == fn->capmi) {
		uint32_t cap = fn->capmi ? fn->capmi * 2 : 64;
		if (cap > AVR_MAX_MI) {
			if (fn->capmi < AVR_MAX_MI + 1) {
				error_plain("fn %s needs more than AVR_MAX_MI (%u) machine instructions",
					    fn->name, AVR_MAX_MI);
				A->errors++;
			}
			fn->capmi = AVR_MAX_MI + 1;
			fn->nmi = 0;  /* keep going without growing; the image is dropped */
		} else {
			struct avr_mi *n = arena_alloc(A->a, cap * sizeof *n);
			if (fn->nmi)
				memcpy(n, fn->mi, fn->nmi * sizeof *n);
			fn->mi = n;
			fn->capmi = cap;
		}
	}
	struct avr_mi *m = &fn->mi[fn->nmi++];
	memset(m, 0, sizeof *m);
	m->kind = (uint8_t)kind;
	m->file = A->src_file;
	m->pos = A->src_pos;
	return m;
}

void avr_op(struct avr *A, int op, int d, int r, int k)
{
	switch (op) {
	case AVR_LDI: case AVR_SUBI: case AVR_SBCI: case AVR_ANDI: case AVR_ORI: case AVR_CPI:
		assert(d >= 16 && d <= 31 && k >= 0 && k <= 255);
		break;
	case AVR_ADIW: case AVR_SBIW:
		assert((d == 24 || d == 26 || d == 28 || d == 30) && k >= 0 && k <= 63);
		break;
	case AVR_MOVW:
		assert(!(d & 1) && !(r & 1));
		break;
	case AVR_MULS:
		assert(d >= 16 && d <= 31 && r >= 16 && r <= 31);
		break;
	default:
		assert(d >= 0 && d <= 31 && r >= 0 && r <= 31);
		break;
	}
	/* `ori r, a ; ori r, b` is `ori r, a|b`, and `andi` likewise (docs/
	 * avr.md §6.1): the flags are the second one's either way. Not when
	 * the first is the instruction a skip skips. */
	struct avr_fn *fn = A->cur;
	if ((op == AVR_ORI || op == AVR_ANDI) && fn->nmi) {
		struct avr_mi *p = &fn->mi[fn->nmi - 1], *q = fn->nmi > 1 ? &fn->mi[fn->nmi - 2] : NULL;
		int skip = q && q->kind == MI_OP && (q->op == AVR_SBRC || q->op == AVR_SBRS ||
						     q->op == AVR_SBIC || q->op == AVR_SBIS ||
						     q->op == AVR_CPSE);
		if (p->kind == MI_OP && p->op == op && p->d == d && !skip) {
			p->k = (uint16_t)(op == AVR_ORI ? (p->k | k) : (p->k & k));
			return;
		}
	}
	struct avr_mi *m = avr_mi(A, MI_OP);
	m->op = (uint8_t)op;
	m->d = (uint8_t)d;
	m->r = (uint8_t)r;
	m->k = (uint16_t)k;
}

void avr_ldd(struct avr *A, int d, int ptr, int q)
{
	assert((ptr == R_YL || ptr == R_ZL) && q >= 0 && q <= 63);
	struct avr_mi *m = avr_mi(A, MI_OP);
	m->op = AVR_LDD;
	m->d = (uint8_t)d;
	m->ptr = (uint8_t)ptr;
	m->k = (uint16_t)q;
}

void avr_std(struct avr *A, int ptr, int q, int r)
{
	assert((ptr == R_YL || ptr == R_ZL) && q >= 0 && q <= 63);
	struct avr_mi *m = avr_mi(A, MI_OP);
	m->op = AVR_STD;
	m->d = (uint8_t)r;
	m->ptr = (uint8_t)ptr;
	m->k = (uint16_t)q;
}

void avr_ld(struct avr *A, int d, int ptr, int mode)
{
	if (ptr != R_XL && mode == AVR_PLAIN) {
		avr_ldd(A, d, ptr, 0);
		return;
	}
	assert(!(mode && (d == ptr || d == ptr + 1)));
	struct avr_mi *m = avr_mi(A, MI_OP);
	m->op = AVR_LD;
	m->d = (uint8_t)d;
	m->ptr = (uint8_t)ptr;
	m->mode = (uint8_t)mode;
}

void avr_st(struct avr *A, int ptr, int mode, int r)
{
	if (ptr != R_XL && mode == AVR_PLAIN) {
		avr_std(A, ptr, 0, r);
		return;
	}
	assert(!(mode && (r == ptr || r == ptr + 1)));
	struct avr_mi *m = avr_mi(A, MI_OP);
	m->op = AVR_ST;
	m->d = (uint8_t)r;
	m->ptr = (uint8_t)ptr;
	m->mode = (uint8_t)mode;
}

static int in_io(struct avr *A, uint16_t a)
{
	return a >= A->m->io_base && a < A->m->io_end;
}

void avr_in(struct avr *A, int d, uint16_t a)
{
	struct avr_mi *m = avr_mi(A, MI_OP);
	m->d = (uint8_t)d;
	if (in_io(A, a)) {
		m->op = AVR_IN;
		m->k = (uint16_t)(a - A->m->io_base);
	} else {
		m->op = AVR_LDS;
		m->k = a;
	}
}

void avr_out(struct avr *A, uint16_t a, int r)
{
	struct avr_mi *m = avr_mi(A, MI_OP);
	m->d = (uint8_t)r;
	if (in_io(A, a)) {
		m->op = AVR_OUT;
		m->k = (uint16_t)(a - A->m->io_base);
	} else {
		m->op = AVR_STS;
		m->k = a;
	}
}

void avr_bit(struct avr *A, int op, uint16_t a, int bit)
{
	assert(a >= A->m->io_base && a < A->m->io_bit_end);
	struct avr_mi *m = avr_mi(A, MI_OP);
	m->op = (uint8_t)op;
	m->k = (uint16_t)(a - A->m->io_base);
	m->b = (uint8_t)bit;
}

void avr_sreg(struct avr *A, int op, int bit)
{
	struct avr_mi *m = avr_mi(A, MI_OP);
	m->op = (uint8_t)op;
	m->b = (uint8_t)bit;
}

void avr_rbit(struct avr *A, int op, int r, int bit)
{
	struct avr_mi *m = avr_mi(A, MI_OP);
	m->op = (uint8_t)op;
	m->d = (uint8_t)r;
	m->b = (uint8_t)bit;
}

uint32_t avr_label(struct avr *A)
{
	return A->cur->nlabels++;
}

void avr_place(struct avr *A, uint32_t label)
{
	avr_mi(A, MI_LABEL)->target = label;
}

void avr_br(struct avr *A, int bit, int set, uint32_t label)
{
	struct avr_mi *m = avr_mi(A, MI_BR);
	m->b = (uint8_t)bit;
	m->set = (uint8_t)set;
	m->target = label;
}

void avr_rjmp(struct avr *A, uint32_t label)
{
	avr_mi(A, MI_RJMP)->target = label;
}

void avr_rjmp_sym(struct avr *A, uint32_t sym)
{
	struct avr_mi *m = avr_mi(A, MI_RJMP);
	m->target = sym;
	m->sym = 1;
	m->lng = (uint8_t)A->long_jumps;
}

void avr_rcall(struct avr *A, uint32_t sym)
{
	struct avr_mi *m = avr_mi(A, MI_RCALL);
	m->target = sym;
	m->lng = (uint8_t)A->long_jumps;
}

void avr_ldi_sym(struct avr *A, int d, uint32_t sym, int hi, int32_t addend)
{
	assert(d >= 16);
	struct avr_mi *m = avr_mi(A, MI_LDI_SYM);
	m->d = (uint8_t)d;
	m->target = sym;
	m->b = (uint8_t)hi;
	m->addend = addend;
}

void avr_loop_mark(struct avr *A, uint32_t head, int64_t trips)
{
	struct avr_mi *m = avr_mi(A, MI_LOOP);
	m->target = head;
	m->trips = trips;
}

void avr_loop_mark_max(struct avr *A, uint32_t head, int64_t trips)
{
	avr_loop_mark(A, head, trips);
	A->cur->mi[A->cur->nmi - 1].b = 1;
}

static void mov(struct avr *A, int d, int r)
{
	if (d != r)
		avr_op(A, AVR_MOV, d, r, 0);
}

static void ldi(struct avr *A, int d, int k)
{
	avr_op(A, AVR_LDI, d, 0, k & 0xFF);
}

/* ---- parts and symbols ---------------------------------------------------- */

struct avr_fn *avr_part(struct avr *A, const char *name, int kind)
{
	struct avr_image *img = A->img;
	assert(img->nfns < A->nparts_max);
	struct avr_fn *fn = &img->fns[img->nfns++];
	memset(fn, 0, sizeof *fn);
	fn->name = name;
	fn->kind = (uint8_t)kind;
	fn->vector = -1;
	fn->ret_addr = 2;
	return fn;
}

uint32_t avr_part_index(struct avr *A, const struct avr_fn *fn)
{
	return (uint32_t)(fn - A->img->fns);
}

uint32_t avr_sym(struct avr *A, int kind, uint32_t idx)
{
	if (A->nsyms == A->capsyms) {
		uint32_t cap = A->capsyms ? A->capsyms * 2 : 64;
		struct avr_sym *n = arena_alloc(A->a, cap * sizeof *n);
		if (A->nsyms)
			memcpy(n, A->syms, A->nsyms * sizeof *n);
		A->syms = n;
		A->capsyms = cap;
	}
	A->syms[A->nsyms].kind = (uint8_t)kind;
	A->syms[A->nsyms].idx = idx;
	return A->nsyms++;
}

/* ---- operand views -------------------------------------------------------- */

enum { OV_REG = 1, OV_FRAME, OV_IMM };

struct ov {
	uint8_t kind;
	uint8_t n;           /* bytes */
	uint8_t reg;
	uint16_t off;
	uint64_t imm;
};

/* The code generator of one IR function. */
struct cg {
	struct avr *A;
	struct avr_fn *fn;
	struct ir_func *f;
	struct avr_ra ra;
	int stack_params;        /* some parameter arrives on the stack: Y is needed */
	uint32_t *slot_off;      /* Y + off of each slot */
	uint32_t frame;          /* F */
	uint32_t *uses;          /* uses of each register */
	int isr, is_main;
	int has_call;
	/* A comparison fused with the cbr that follows it. */
	int fused;
	uint8_t fbit, fset;
	uint32_t open_mark;      /* 1 + the side-table mark whose range is open, or 0 */
	uint32_t open_mark_slot; /* slot index when the open mark is on a frame slot */
	uint32_t cur_block;
	span sp;                 /* the instruction being generated */
	/* Bit tests (docs/avr.md §6.1): per block, the cbr that tests one
	 * bit with a skip instruction, and the instructions it absorbed. */
	struct bt *bt;
	uint8_t **absorbed;
	uint32_t *cast_src;      /* per register: 1 + the byte an absorbed cast widens */
	uint32_t *abs_addr;      /* per register: 1 + the RAM address it holds, read by lds/sts */
	uint32_t z_holds;        /* 1 + the register whose address an elem left in Z */
	/* The flags of `cpi r, k` (one byte) the last compare left, for the
	 * same compare at the start of a block it branches to alone: block,
	 * register, immediate (flags_block UINT32_MAX: none). */
	uint32_t flags_block, *npred, *pred1;
	int flags_reg;
	int64_t flags_imm;
	int *end_reg;            /* per block: the register its last compare left in the
				  * flags at its end (0: none), and the immediate */
	int64_t *end_imm;
	uint32_t z_base, z_prev; /* 1 + the register a RAM load or store just copied to Z
				  * (z_prev: as the instruction before left it) */
};

/* A cbr whose condition is one bit: true when bit `bit` of the I/O
 * register `io` (sbic/sbis) or of byte `byte` of IR register `vreg`
 * (sbrc/sbrs) equals `val`. */
struct bt {
	uint8_t on;              /* 1: I/O register, 2: IR register */
	uint8_t bit, val;
	uint16_t io;
	uint32_t vreg, byte;
};

static struct ov ov_imm(uint64_t v, uint32_t n)
{
	struct ov o = {OV_IMM, (uint8_t)n, 0, 0, v};
	return o;
}

static struct ov ov_vreg(struct cg *g, uint32_t r)
{
	struct ov o = {0, 0, 0, 0, 0};
	const struct avr_loc *l = &g->ra.loc[r];
	o.n = l->size ? l->size : (uint8_t)avr_scalar_size(avr_rty(g->f, r));
	if (l->kind == LOC_REG) {
		o.kind = OV_REG;
		o.reg = l->reg;
	} else if (l->kind == LOC_FRAME) {
		o.kind = OV_FRAME;
		o.off = l->off;
	} else {
		o.kind = OV_IMM;  /* never live: reads as 0 */
	}
	return o;
}

static struct ov ov_of(struct cg *g, const struct ir_opnd *a, uint32_t n)
{
	if (a->kind == IRO_IMM)
		return ov_imm((uint64_t)a->imm, n);
	struct ov o = ov_vreg(g, a->reg);
	return o;
}

/* The register holding byte i of o: emits a load into s (an upper
 * register when o may be an immediate) for a frame or immediate byte. The
 * register is read-only to the caller (it may be r1). */
static int rd(struct cg *g, const struct ov *o, uint32_t i, int s)
{
	if (i >= o->n)
		return R_ZERO;
	switch (o->kind) {
	case OV_REG:
		return o->reg + (int)i;
	case OV_FRAME:
		avr_ldd(g->A, s, R_YL, o->off + (int)i);
		return s;
	default: {
		int b = (int)((o->imm >> (8 * i)) & 0xFF);
		if (!b)
			return R_ZERO;
		if (s < 16) {
			ldi(g->A, R_XH, b);
			mov(g->A, s, R_XH);
		} else {
			ldi(g->A, s, b);
		}
		return s;
	}
	}
}

static uint8_t imm_byte(const struct ov *o, uint32_t i)
{
	return i >= 8 ? 0 : (uint8_t)(o->imm >> (8 * i));
}

/* The register to compute byte i of the destination d in (s for a frame
 * destination); wdone() then stores it. */
static int wd(const struct ov *d, uint32_t i, int s)
{
	return d->kind == OV_REG ? d->reg + (int)i : s;
}

static void wdone(struct cg *g, const struct ov *d, uint32_t i, int r)
{
	if (d->kind == OV_REG)
		mov(g->A, d->reg + (int)i, r);
	else if (d->kind == OV_FRAME)
		avr_std(g->A, R_YL, d->off + (int)i, r);
}

/* Bytes k..k+n of o. */
static struct ov sub_ov(struct ov o, uint32_t k, uint32_t n)
{
	o.n = (uint8_t)n;
	if (o.kind == OV_REG)
		o.reg = (uint8_t)(o.reg + k);
	else if (o.kind == OV_FRAME)
		o.off = (uint16_t)(o.off + k);
	else
		o.imm = k < 8 ? o.imm >> (8 * k) : 0;
	return o;
}

/* d <- s, byte by byte (s widened with zeros). */
static void copy_ov(struct cg *g, const struct ov *d, const struct ov *s)
{
	struct avr *A = g->A;
	if (d->kind == OV_REG && s->kind == OV_REG && d->reg == s->reg)
		return;
	for (uint32_t i = 0; i < d->n; i++) {
		if (d->kind == OV_REG && s->kind == OV_REG && !((d->reg + i) & 1) && !((s->reg + i) & 1) &&
		    i + 1 < d->n && i + 1 < s->n) {
			avr_op(A, AVR_MOVW, d->reg + (int)i, s->reg + (int)i, 0);
			i++;
			continue;
		}
		if (d->kind == OV_REG) {
			int dr = d->reg + (int)i;
			if (s->kind == OV_IMM && i < s->n && imm_byte(s, i) && dr >= 16)
				ldi(A, dr, imm_byte(s, i));
			else if (s->kind == OV_FRAME && i < s->n)
				avr_ldd(A, dr, R_YL, s->off + (int)i);
			else
				mov(A, dr, rd(g, s, i, R_XL));
		} else {
			wdone(g, d, i, rd(g, s, i, R_XL));
		}
	}
}

/* Pointer register pair ptr (X or Z) <- the address in o (its first two
 * bytes). */
static void to_ptr(struct cg *g, int ptr, const struct ov *o)
{
	struct avr *A = g->A;
	switch (o->kind) {
	case OV_REG:
		avr_op(A, AVR_MOVW, ptr, o->reg, 0);
		break;
	case OV_FRAME:
		avr_ldd(A, ptr, R_YL, o->off);
		avr_ldd(A, ptr + 1, R_YL, o->off + 1);
		break;
	default:
		ldi(A, ptr, (int)(o->imm & 0xFF));
		ldi(A, ptr + 1, (int)((o->imm >> 8) & 0xFF));
		break;
	}
}

/* The first two bytes of d <- the pointer pair ptr. */
static void from_ptr(struct cg *g, const struct ov *d, int ptr)
{
	if (d->kind == OV_REG) {
		avr_op(g->A, AVR_MOVW, d->reg, ptr, 0);
	} else if (d->kind == OV_FRAME) {
		avr_std(g->A, R_YL, d->off, ptr);
		avr_std(g->A, R_YL, d->off + 1, ptr + 1);
	}
}

/* ptr += c (ptr is X, Y or Z). */
static void ptr_add(struct avr *A, int ptr, uint32_t c)
{
	c &= 0xFFFF;
	if (!c)
		return;
	if (c <= 63) {
		avr_op(A, AVR_ADIW, ptr, 0, (int)c);
	} else if (c >= 0x10000 - 63) {
		avr_op(A, AVR_SBIW, ptr, 0, (int)(0x10000 - c));
	} else {
		uint32_t n = (0x10000 - c) & 0xFFFF;
		avr_op(A, AVR_SUBI, ptr, 0, (int)(n & 0xFF));
		avr_op(A, AVR_SBCI, ptr + 1, 0, (int)(n >> 8));
	}
}

/* ---- parallel moves ------------------------------------------------------- */

enum { PM_REG, PM_FRAME, PM_IMM };
struct pm {
	uint8_t dst;
	uint8_t kind;
	uint8_t src;     /* PM_REG: register; PM_IMM: the byte */
	uint16_t off;    /* PM_FRAME: Y + off */
};

/* Performs the byte moves m[0..n) as if all sources were read first.
 * Destinations are distinct registers; r0 breaks cycles. */
static void pmove(struct avr *A, struct pm *m, int n)
{
	int done[64] = {0};
	assert(n <= 64);
	for (int i = 0; i < n; i++)
		if (m[i].kind == PM_REG && m[i].src == m[i].dst)
			done[i] = 1;
	for (;;) {
		int pending = 0, progress = 0;
		for (int i = 0; i < n; i++) {
			if (done[i] || m[i].kind != PM_REG)
				continue;
			pending = 1;
			int blocked = 0;
			for (int j = 0; j < n && !blocked; j++)
				blocked = j != i && !done[j] && m[j].kind == PM_REG && m[j].src == m[i].dst;
			if (blocked)
				continue;
			/* A pair that moves as a unit: movw. */
			int pair = -1;
			if (!(m[i].dst & 1) && !(m[i].src & 1))
				for (int j = 0; j < n; j++)
					if (j != i && !done[j] && m[j].kind == PM_REG &&
					    m[j].dst == m[i].dst + 1 && m[j].src == m[i].src + 1) {
						int b2 = 0;
						for (int k = 0; k < n && !b2; k++)
							b2 = k != j && k != i && !done[k] && m[k].kind == PM_REG &&
							     m[k].src == m[j].dst;
						if (!b2)
							pair = j;
					}
			if (pair >= 0) {
				avr_op(A, AVR_MOVW, m[i].dst, m[i].src, 0);
				done[pair] = 1;
			} else {
				mov(A, m[i].dst, m[i].src);
			}
			done[i] = 1;
			progress = 1;
		}
		if (!pending)
			break;
		if (!progress) {  /* a cycle: park one source in r0 */
			for (int i = 0; i < n; i++) {
				if (done[i] || m[i].kind != PM_REG)
					continue;
				uint8_t s = m[i].src;
				mov(A, R_TMP, s);
				for (int j = 0; j < n; j++)
					if (!done[j] && m[j].kind == PM_REG && m[j].src == s)
						m[j].src = R_TMP;
				break;
			}
		}
	}
	for (int i = 0; i < n; i++) {
		if (m[i].kind == PM_FRAME) {
			avr_ldd(A, m[i].dst, R_YL, m[i].off);
		} else if (m[i].kind == PM_IMM) {
			if (m[i].dst >= 16)
				ldi(A, m[i].dst, m[i].src);
			else if (!m[i].src)
				mov(A, m[i].dst, R_ZERO);
			else {
				ldi(A, R_XL, m[i].src);
				mov(A, m[i].dst, R_XL);
			}
		}
	}
}

/* Adds the moves of o's n bytes into registers base.. to m. */
static int pm_add(struct pm *m, int k, const struct ov *o, uint32_t n, int base)
{
	for (uint32_t i = 0; i < n; i++, k++) {
		m[k].dst = (uint8_t)(base + (int)i);
		if (i >= o->n) {
			m[k].kind = PM_IMM;
			m[k].src = 0;
		} else if (o->kind == OV_REG) {
			m[k].kind = PM_REG;
			m[k].src = (uint8_t)(o->reg + i);
		} else if (o->kind == OV_FRAME) {
			m[k].kind = PM_FRAME;
			m[k].off = (uint16_t)(o->off + i);
		} else {
			m[k].kind = PM_IMM;
			m[k].src = imm_byte(o, i);
		}
	}
	return k;
}

/* d <- the n bytes in registers base.. (a result). */
static void from_regs(struct cg *g, const struct ov *d, int base)
{
	if (d->kind == OV_REG) {
		struct pm m[8];
		struct ov s = {OV_REG, d->n, (uint8_t)base, 0, 0};
		int k = pm_add(m, 0, &s, d->n, d->reg);
		pmove(g->A, m, k);
	} else if (d->kind == OV_FRAME) {
		for (uint32_t i = 0; i < d->n; i++)
			avr_std(g->A, R_YL, d->off + (int)i, base + (int)i);
	}
}

/* ---- arithmetic ------------------------------------------------------------ */

static struct ov dst_ov(struct cg *g, const struct ir_insn *in)
{
	return ov_vreg(g, in->dst);
}

static int same_loc(const struct ov *a, const struct ov *b)
{
	return a->kind == b->kind && a->kind != OV_IMM &&
	       (a->kind == OV_REG ? a->reg == b->reg : a->off == b->off);
}

/* d <- a op b for add sub and or xor, n = d->n bytes. */
static void binop(struct cg *g, int irop, const struct ov *d, const struct ov *a, const struct ov *b)
{
	struct avr *A = g->A;
	uint32_t n = d->n;
	/* With an immediate, the result is computed in place: copy a first
	 * when the result's registers are not a's and do not overlap them. */
	int apart = d->kind == OV_REG && b->kind == OV_IMM && !same_loc(d, a) &&
		    (a->kind != OV_REG || a->reg >= d->reg + n || a->reg + a->n <= d->reg);
	if (d->kind == OV_REG && n == 1 && b->kind == OV_IMM && (same_loc(d, a) || apart) &&
	    (irop == IR_ADD || irop == IR_SUB)) {
		uint8_t v = imm_byte(b, 0);
		int inc = (irop == IR_ADD && v == 1) || (irop == IR_SUB && v == 0xFF);
		int dec = (irop == IR_ADD && v == 0xFF) || (irop == IR_SUB && v == 1);
		if (inc || dec) {
			if (apart)
				copy_ov(g, d, a);
			avr_op(A, inc ? AVR_INC : AVR_DEC, d->reg, 0, 0);
			return;
		}
	}
	if (apart && d->reg >= 16 && irop != IR_XOR) {
		copy_ov(g, d, a);
		a = d;
	}
	if (d->kind == OV_REG && same_loc(d, a) && b->kind == OV_IMM && d->reg >= 16) {
		uint64_t mask = n >= 8 ? ~0ull : (1ull << (8 * n)) - 1;
		if (irop == IR_ADD || irop == IR_SUB) {
			uint64_t v = (irop == IR_ADD ? (uint64_t)0 - b->imm : b->imm) & mask;
			if (n == 2 && d->reg == 24 && (v <= 63 || v >= 0x10000 - 63)) {
				if (v)
					avr_op(A, v <= 63 ? AVR_SBIW : AVR_ADIW, 24, 0,
					       (int)(v <= 63 ? v : 0x10000 - v));
				return;
			}
			int started = 0;
			for (uint32_t i = 0; i < n; i++) {
				int byte = (int)((v >> (8 * i)) & 0xFF);
				if (!started && !byte)
					continue;
				avr_op(A, started ? AVR_SBCI : AVR_SUBI, d->reg + (int)i, 0, byte);
				started = 1;
			}
			return;
		}
		if (irop == IR_AND || irop == IR_OR) {
			for (uint32_t i = 0; i < n; i++) {
				int byte = imm_byte(b, i);
				if (irop == IR_AND && byte != 0xFF)
					avr_op(A, AVR_ANDI, d->reg + (int)i, 0, byte);
				if (irop == IR_OR && byte)
					avr_op(A, AVR_ORI, d->reg + (int)i, 0, byte);
			}
			return;
		}
	}
	int comm = irop != IR_SUB;
	for (uint32_t i = 0; i < n; i++) {
		int op = irop == IR_ADD ? (i ? AVR_ADC : AVR_ADD)
		       : irop == IR_SUB ? (i ? AVR_SBC : AVR_SUB)
		       : irop == IR_AND ? AVR_AND : irop == IR_OR ? AVR_OR : AVR_EOR;
		int ra = rd(g, a, i, R_XL);
		int rb = rd(g, b, i, R_XH);
		int r = wd(d, i, R_XL);
		if (r == ra) {
			avr_op(A, op, r, rb, 0);
		} else if (r == rb) {
			if (comm) {
				avr_op(A, op, r, ra, 0);
			} else {
				mov(A, R_TMP, ra);
				avr_op(A, op, R_TMP, rb, 0);
				r = R_TMP;
			}
		} else {
			mov(A, r, ra);
			avr_op(A, op, r, rb, 0);
		}
		wdone(g, d, i, r);
	}
}

/* The flags of a op b (add or sub) over n bytes, without a result:
 * C is the unsigned carry or borrow, V the signed overflow. */
static void arith_flags(struct cg *g, int irop, const struct ov *a, const struct ov *b, uint32_t n)
{
	struct avr *A = g->A;
	for (uint32_t i = 0; i < n; i++) {
		int ra = rd(g, a, i, R_XL);
		if (irop == IR_SUB) {
			if (!i && b->kind == OV_IMM && ra >= 16 && ra != R_ZERO) {
				avr_op(A, AVR_CPI, ra, 0, imm_byte(b, 0));
				continue;
			}
			int rb = rd(g, b, i, R_XH);
			avr_op(A, i ? AVR_CPC : AVR_CP, ra, rb, 0);
		} else {
			mov(A, R_TMP, ra);
			int rb = rd(g, b, i, R_XH);
			avr_op(A, i ? AVR_ADC : AVR_ADD, R_TMP, rb, 0);
		}
	}
}

/* The comparison of a and b (a − b): its condition for op, after an
 * immediate right operand of gt/le becomes ge/lt of one more. */
struct cc { uint8_t bit, set; };

static struct cc compare(struct cg *g, int op, const struct type *t, struct ov a, struct ov b)
{
	int sgn = is_signed(t);
	uint32_t n = a.n > b.n ? a.n : b.n;
	if (t && t->kind == TY_INT)
		n = avr_scalar_size((struct type *)t);
	if ((op == IR_GT || op == IR_LE) && b.kind == OV_IMM) {
		uint64_t mask = n >= 8 ? ~0ull : (1ull << (8 * n)) - 1;
		uint64_t max = sgn ? mask >> 1 : mask;
		if ((b.imm & mask) != max) {
			b.imm = (b.imm + 1) & mask;
			op = op == IR_GT ? IR_GE : IR_LT;
		}
	}
	if (op == IR_GT || op == IR_LE) {
		struct ov t2 = a;
		a = b;
		b = t2;
		op = op == IR_GT ? IR_LT : IR_GE;
	}
	a.n = b.n = (uint8_t)n;
	/* The same comparison the block's only predecessor branched on, with
	 * nothing between: the flags still hold it. */
	if (n == 1 && a.kind == OV_REG && b.kind == OV_IMM && g->flags_block != UINT32_MAX &&
	    g->flags_reg == a.reg && g->flags_imm == (int64_t)(b.imm & 0xFF)) {
		struct cc c;
		switch (op) {
		case IR_EQ: c.bit = SR_Z; c.set = 1; break;
		case IR_NE: c.bit = SR_Z; c.set = 0; break;
		case IR_LT: c.bit = sgn ? SR_S : SR_C; c.set = 1; break;
		default: c.bit = sgn ? SR_S : SR_C; c.set = 0; break;
		}
		return c;
	}
	/* x == 0 on a byte the instruction just before computed: its Z flag
	 * says it already (dec, subi, and, ...). */
	const struct avr_fn *cf = g->A->cur;
	const struct avr_mi *last = cf->nmi ? &cf->mi[cf->nmi - 1] : NULL;
	int zset = (op == IR_EQ || op == IR_NE) && n == 1 && b.kind == OV_IMM && !(b.imm & 0xFF) &&
		   a.kind == OV_REG && last && last->kind == MI_OP && last->d == a.reg;
	if (zset)
		switch (last->op) {
		case AVR_DEC: case AVR_INC: case AVR_SUBI: case AVR_ANDI: case AVR_ORI: case AVR_AND:
		case AVR_OR: case AVR_EOR: case AVR_SUB: case AVR_ADD: case AVR_COM: case AVR_NEG:
			break;
		default:
			zset = 0;
		}
	/* x == 0 on bytes the subtraction just before computed, low byte
	 * first: sub/subi sets Z by the low byte, and each sbc/sbci keeps it
	 * only while its byte is 0 too, so Z holds the whole value's test
	 * (the count of a two-byte wait, `left -%= 1; if left == 0`). */
	if (!zset && (op == IR_EQ || op == IR_NE) && n > 1 && n <= cf->nmi && b.kind == OV_IMM &&
	    !(b.imm & (n >= 8 ? ~0ull : (1ull << (8 * n)) - 1)) && a.kind == OV_REG) {
		zset = 1;
		for (uint32_t i = 0; i < n && zset; i++) {
			const struct avr_mi *m = &cf->mi[cf->nmi - n + i];
			zset = m->kind == MI_OP && m->d == a.reg + i &&
			       (i ? m->op == AVR_SBCI || m->op == AVR_SBC : m->op == AVR_SUBI || m->op == AVR_SUB);
		}
	}
	if (!zset)
		arith_flags(g, IR_SUB, &a, &b, n);
	if (n == 1 && a.kind == OV_REG && b.kind == OV_IMM && !zset) {
		g->flags_reg = a.reg;
		g->flags_imm = (int64_t)(b.imm & 0xFF);
		g->flags_block = g->cur_block;
	}
	struct cc c;
	switch (op) {
	case IR_EQ: c.bit = SR_Z; c.set = 1; break;
	case IR_NE: c.bit = SR_Z; c.set = 0; break;
	case IR_LT: c.bit = sgn ? SR_S : SR_C; c.set = 1; break;
	default: c.bit = sgn ? SR_S : SR_C; c.set = 0; break;  /* ge */
	}
	return c;
}

/* d (a bool) <- the condition c of the flags. */
static void set_bool(struct cg *g, const struct ov *d, struct cc c)
{
	struct avr *A = g->A;
	int r = d->kind == OV_REG && d->reg >= 16 ? d->reg : R_XL;
	uint32_t l = avr_label(A);
	ldi(A, r, 1);
	avr_br(A, c.bit, c.set, l);
	ldi(A, r, 0);
	avr_place(A, l);
	wdone(g, d, 0, r);
}

/* One bit of shift of d in place: left, or right (arith: keep the sign). */
static void shift1(struct cg *g, const struct ov *d, int left, int arith)
{
	struct avr *A = g->A;
	uint32_t n = d->n;
	for (uint32_t j = 0; j < n; j++) {
		uint32_t i = left ? j : n - 1 - j;
		int r = d->kind == OV_REG ? d->reg + (int)i : R_XL;
		if (d->kind == OV_FRAME)
			avr_ldd(A, r, R_YL, d->off + (int)i);
		int op = left ? (j ? AVR_ADC : AVR_ADD) : (j ? AVR_ROR : arith ? AVR_ASR : AVR_LSR);
		avr_op(A, op, r, left ? r : 0, 0);
		if (d->kind == OV_FRAME)
			avr_std(A, R_YL, d->off + (int)i, r);
	}
}

/* The sign of byte i of a, as 0x00 or 0xFF, into s. */
static int sign_into(struct cg *g, const struct ov *a, uint32_t i, int s)
{
	struct avr *A = g->A;
	if (a->kind == OV_IMM) {
		ldi(A, s, (imm_byte(a, i) & 0x80) ? 0xFF : 0);
		return s;
	}
	mov(A, s, rd(g, a, i, s));
	avr_op(A, AVR_ADD, s, s, 0);
	avr_op(A, AVR_SBC, s, s, 0);
	return s;
}

static void shift_imm(struct cg *g, int left, int arith, const struct ov *d, const struct ov *a,
		      uint64_t k)
{
	uint32_t n = d->n;
	if (k > 8 * n)
		k = 8 * n;
	uint32_t k8 = (uint32_t)(k / 8), kb = (uint32_t)(k % 8);
	int fill = R_ZERO;
	if (!left && arith && (k8 || k >= 8 * n))
		fill = sign_into(g, a, n - 1, R_XH);
	if (k >= 8 * n) {
		for (uint32_t i = 0; i < n; i++)
			wdone(g, d, i, fill);
		return;
	}
	if (k8 || !same_loc(d, a)) {
		if (left) {
			for (uint32_t i = n; i-- > 0;)
				wdone(g, d, i, i >= k8 ? rd(g, a, i - k8, R_XL) : R_ZERO);
		} else {
			for (uint32_t i = 0; i < n; i++)
				wdone(g, d, i, i + k8 < n ? rd(g, a, i + k8, R_XL) : fill);
		}
	}
	for (uint32_t b = 0; b < kb; b++)
		shift1(g, d, left, arith);
}

static void shift_var(struct cg *g, int left, int arith, const struct ov *d, const struct ov *a,
		      const struct ov *cnt)
{
	struct avr *A = g->A;
	int c = rd(g, cnt, 0, R_XH);
	mov(A, R_TMP, c);
	copy_ov(g, d, a);
	uint32_t end = avr_label(A), loop = avr_label(A);
	avr_op(A, AVR_AND, R_TMP, R_TMP, 0);
	avr_br(A, SR_Z, 1, end);
	avr_place(A, loop);
	shift1(g, d, left, arith);
	avr_op(A, AVR_DEC, R_TMP, 0, 0);
	avr_br(A, SR_Z, 0, loop);
	/* The amount is below the width (docs/avr.md §6.1). */
	avr_loop_mark_max(A, loop, 8 * (int64_t)d->n - 1);
	avr_place(A, end);
}

/* d <- a converted from type ft to type tt (docs/avr.md §6.1, cast). */
static void cast_ov(struct cg *g, const struct ov *d, const struct ov *a, const struct type *ft,
		    const struct type *tt)
{
	uint32_t n = a->n, m = d->n;
	int fbe = is_be(ft), tbe = is_be(tt);
	int fill = R_ZERO;
	if (m > n && is_signed(ft))
		fill = sign_into(g, a, fbe ? 0 : n - 1, R_XH);
	for (uint32_t i = 0; i < m; i++) {
		uint32_t di = tbe ? m - 1 - i : i;
		int r = i < n ? rd(g, a, fbe ? n - 1 - i : i, R_XL) : fill;
		wdone(g, d, di, r);
	}
}

/* ---- the helpers of docs/avr.md §6.6, called like functions ----------------- */

/* Calls helper sym with operands ops (each w bytes, widened), the result
 * (w bytes) into d when d is not NULL. */
static void call_helper(struct cg *g, uint32_t sym, const struct ov *ops, uint32_t nops, uint32_t w,
			const struct ov *d)
{
	uint32_t sizes[2] = {w, w};
	uint8_t base[2];
	avr_arg_regs(sizes, nops, base);
	struct pm m[16];
	int k = 0;
	for (uint32_t i = 0; i < nops; i++)
		k = pm_add(m, k, &ops[i], w, base[i]);
	pmove(g->A, m, k);
	avr_rcall(g->A, sym);
	g->has_call = 1;
	if (d)
		from_regs(g, d, avr_ret_reg(w));
}

/* ---- addresses ----------------------------------------------------------------- */

static uint32_t align_up(uint32_t v, uint32_t a)
{
	return a > 1 ? (v + a - 1) / a * a : v;
}

static int is_fat(const struct type *ref)
{
	const struct type *t = ref && ref->kind == TY_REF ? ref->a : NULL;
	return t && t->kind == TY_ARRAY && t->sub != ARR_FIXED && t->sub != ARR_CAP;
}

static int ref_space(const struct type *ref)
{
	int s = ref && ref->kind == TY_REF ? ir_space_of(ref->name) : IRS_NONE;
	return s == IRS_NONE ? IRS_RAM : s;
}

/* The type a pointer operand points at. */
static struct type *pointee(struct cg *g, const struct ir_opnd *o)
{
	if (o->kind != IRO_REG)
		return NULL;
	struct type *t = avr_rty(g->f, o->reg);
	return t && t->kind == TY_REF ? t->a : NULL;
}

/* The offset of the elements of a [T; ..N] (after its length prefix). */
static uint32_t cap_prefix(const struct type *arr, uint32_t *pre)
{
	*pre = cap_len_size(arr->len);
	return align_up(*pre, arr->a->align);
}

/* d <- p + off (two-byte addresses). */
static void addr_plus(struct cg *g, const struct ov *d, const struct ov *p, uint32_t off)
{
	struct avr *A = g->A;
	off &= 0xFFFF;
	if (d->kind == OV_REG && p->kind == OV_REG && (d->reg >= 16 || !off)) {
		if (d->reg != p->reg)
			avr_op(A, AVR_MOVW, d->reg, p->reg, 0);
		if (off && d->reg == 24 && (off <= 63 || off >= 0x10000 - 63)) {
			ptr_add(A, 24, off);
		} else if (off) {
			uint32_t nn = (0x10000 - off) & 0xFFFF;
			avr_op(A, AVR_SUBI, d->reg, 0, (int)(nn & 0xFF));
			avr_op(A, AVR_SBCI, d->reg + 1, 0, (int)(nn >> 8));
		}
		return;
	}
	to_ptr(g, R_XL, p);
	ptr_add(A, R_XL, off);
	from_ptr(g, d, R_XL);
}

/* ptr (X, or Z when the element size is a power of two) <- the address of
 * element idx of the array or slice at p. An index made by a cast from a
 * byte that the code generator absorbed (docs/avr.md §6.2) is that byte
 * with a zero high byte. */
static void elem_addr(struct cg *g, const struct ir_opnd *po, const struct ir_opnd *io, int ptr)
{
	struct avr *A = g->A;
	struct type *rt = po->kind == IRO_REG ? avr_rty(g->f, po->reg) : NULL;
	struct type *arr = rt && rt->kind == TY_REF ? rt->a : NULL;
	assert(arr && arr->kind == TY_ARRAY);
	type_layout(arr->a);
	uint32_t es = align_up(arr->a->size, arr->a->align), pre = 0, off = 0;
	if (arr->sub == ARR_CAP)
		off = cap_prefix(arr, &pre);
	struct ov p = ov_of(g, po, 2);
	if (io->kind == IRO_IMM) {
		to_ptr(g, ptr, &p);
		ptr_add(A, ptr, off + (uint32_t)io->imm * es);
		return;
	}
	struct ov ix = ov_of(g, io, 2);
	if (g->cast_src && g->cast_src[io->reg]) {
		ix = ov_vreg(g, g->cast_src[io->reg] - 1);
		ix.n = 1;
	}
	int k = log2_exact(es);
	assert(ptr == R_XL || k >= 0);
	if (k == 0 && p.kind != OV_IMM) {
		/* ptr <- p + idx */
		to_ptr(g, ptr, &p);
		for (uint32_t i = 0; i < 2; i++) {
			int r = rd(g, &ix, i, R_TMP);
			avr_op(A, i ? AVR_ADC : AVR_ADD, ptr + (int)i, r, 0);
		}
		ptr_add(A, ptr, off);
		return;
	}
	if (k >= 0) {
		if (ix.n == 1) {
			mov(A, ptr, rd(g, &ix, 0, ptr));
			mov(A, ptr + 1, R_ZERO);
		} else {
			to_ptr(g, ptr, &ix);
		}
		for (int b = 0; b < k; b++) {
			avr_op(A, AVR_ADD, ptr, ptr, 0);
			avr_op(A, AVR_ADC, ptr + 1, ptr + 1, 0);
		}
	} else {
		if (ix.n == 1) {
			mov(A, R_ZL, rd(g, &ix, 0, R_ZL));
			mov(A, R_ZH, R_ZERO);
		} else {
			to_ptr(g, R_ZL, &ix);
		}
		mov(A, R_XL, R_ZERO);
		mov(A, R_XH, R_ZERO);
		for (uint32_t b = 0; es >> b; b++) {
			if ((es >> b) & 1) {
				avr_op(A, AVR_ADD, R_XL, R_ZL, 0);
				avr_op(A, AVR_ADC, R_XH, R_ZH, 0);
			}
			if (es >> (b + 1)) {
				avr_op(A, AVR_ADD, R_ZL, R_ZL, 0);
				avr_op(A, AVR_ADC, R_ZH, R_ZH, 0);
			}
		}
	}
	/* ptr += base */
	if (p.kind == OV_IMM) {
		ptr_add(A, ptr, (uint32_t)p.imm + off);
		return;
	}
	for (uint32_t i = 0; i < 2; i++) {
		int r = p.kind == OV_REG ? p.reg + (int)i : R_TMP;
		if (p.kind == OV_FRAME)
			avr_ldd(A, R_TMP, R_YL, p.off + (int)i);
		avr_op(A, i ? AVR_ADC : AVR_ADD, ptr + (int)i, r, 0);
	}
	ptr_add(A, ptr, off);
}

/* ---- memory ------------------------------------------------------------------ */

static void unsupported(struct cg *g, const char *what)
{
	error_at(g->sp, "%s is not supported by the AVR backend", what);
	g->A->errors++;
}

/* d <- n bytes at Z (+ off) in space sp. */
static void load_z(struct cg *g, const struct ov *d, int sp, uint32_t off)
{
	struct avr *A = g->A;
	if (sp == IRS_FLASH && off)
		ptr_add(A, R_ZL, off);
	for (uint32_t i = 0; i < d->n; i++) {
		int r = wd(d, i, R_TMP);
		if (sp == IRS_FLASH) {
			struct avr_mi *m = avr_mi(A, MI_OP);
			m->op = AVR_LPMZ;
			m->d = (uint8_t)r;
			m->mode = AVR_POSTINC;
		} else {
			avr_ldd(A, r, R_ZL, (int)(off + i));
		}
		wdone(g, d, i, r);
	}
}

/* n bytes at Z (+ off) <- v (ram). */
static void store_z(struct cg *g, const struct ov *v, uint32_t n, uint32_t off)
{
	for (uint32_t i = 0; i < n; i++)
		avr_std(g->A, R_ZL, (int)(off + i), rd(g, v, i, R_XL));
}

static int space_ok(struct cg *g, int sp)
{
	if (sp == IRS_EEPROM || sp == IRS_MAPPED) {
		if (!g->A->space_refused)  /* else said once, at the static */
			unsupported(g, sp == IRS_EEPROM ? "eeprom memory" : "mapped memory");
		return 0;
	}
	return 1;
}

static void gen_load(struct cg *g, const struct ir_insn *in, int zheld)
{
	struct avr *A = g->A;
	struct ov d = dst_ov(g, in);
	if (in->space == IRS_IO || (in->a[0].kind == IRO_IMM && in->space == IRS_RAM)) {
		uint16_t addr = (uint16_t)in->a[0].imm;
		for (uint32_t i = 0; i < d.n; i++) {  /* low byte first */
			int r = wd(&d, i, R_XL);
			avr_in(A, r, (uint16_t)(addr + i));
			wdone(g, &d, i, r);
		}
		return;
	}
	if (!space_ok(g, in->space))
		return;
	if (in->a[0].kind == IRO_REG && g->abs_addr[in->a[0].reg]) {
		uint16_t addr = (uint16_t)(g->abs_addr[in->a[0].reg] - 1 + (in->k ? in->k - 1 : 0));
		for (uint32_t i = 0; i < d.n; i++) {
			int r = wd(&d, i, R_XL);
			avr_in(A, r, (uint16_t)(addr + i));
			wdone(g, &d, i, r);
		}
		return;
	}
	struct ov p = ov_of(g, &in->a[0], 2);
	int same = in->space == IRS_RAM && in->a[0].kind == IRO_REG && g->z_prev == in->a[0].reg + 1;
	if (!zheld && !same)   /* an elem just left the address in Z: ldd Z+k reads through it */
		to_ptr(g, R_ZL, &p);
	load_z(g, &d, in->space, in->k ? in->k - 1 : 0);
	/* Z still holds the address for the next access through it. */
	if (in->space == IRS_RAM && in->a[0].kind == IRO_REG && in->dst != in->a[0].reg)
		g->z_base = in->a[0].reg + 1;
}

/* Is the register named name, at addr, one sbi reaches and whose every
 * field acts only on the ones written to it (w1t, w1c, or reserved)? */
static int only_ones_act(struct avr *A, const char *name, uint16_t addr)
{
	const struct mf_reg *r = name ? manifest_reg(A->m, name) : NULL;
	if (!r || !r->decl || !r->decl->reg || !r->decl->reg->n || r->size != 1 ||
	    addr < A->m->io_base || addr >= A->m->io_bit_end)
		return 0;
	const struct reg_info *ri = r->decl->reg;
	for (uint32_t k = 0; k < ri->n; k++)
		if (strcmp(ri->f[k].name, "_") && ri->f[k].access != RA_W1T && ri->f[k].access != RA_W1C)
			return 0;
	return 1;
}

static void gen_store(struct cg *g, const struct ir_insn *in)
{
	struct avr *A = g->A;
	uint32_t n = in->a[1].kind == IRO_REG ? avr_scalar_size(avr_rty(g->f, in->a[1].reg)) : 0;
	if (!n && in->a[0].kind == IRO_IMM) {
		const struct mf_reg *r = in->name ? manifest_reg(A->m, in->name) : NULL;
		n = r ? r->size : 1;
	} else if (!n) {
		struct type *t = in->k && in->ty ? in->ty : pointee(g, &in->a[0]);
		n = t ? avr_scalar_size(t) : 1;
	}
	struct ov v = ov_of(g, &in->a[1], n);
	if (in->space == IRS_IO && in->a[0].kind == IRO_IMM && n == 1 && v.kind == OV_IMM &&
	    log2_exact(v.imm & 0xFF) >= 0 && only_ones_act(A, in->name, (uint16_t)in->a[0].imm)) {
		/* PINB = 1 << b: on a register where only written ones act (w1t,
		 * w1c), sbi writes that one bit (docs/avr.md §6.2). */
		avr_bit(A, AVR_SBI, (uint16_t)in->a[0].imm, log2_exact(v.imm & 0xFF));
		return;
	}
	if (in->space == IRS_IO || (in->a[0].kind == IRO_IMM && in->space == IRS_RAM)) {
		uint16_t addr = (uint16_t)in->a[0].imm;
		for (uint32_t i = n; i-- > 0;)  /* high byte first */
			avr_out(A, (uint16_t)(addr + i), rd(g, &v, i, R_XL));
		return;
	}
	if (!space_ok(g, in->space))
		return;
	if (in->a[0].kind == IRO_REG && g->abs_addr[in->a[0].reg]) {
		uint16_t addr = (uint16_t)(g->abs_addr[in->a[0].reg] - 1 + (in->k ? in->k - 1 : 0));
		for (uint32_t i = 0; i < n; i++)
			avr_out(A, (uint16_t)(addr + i), rd(g, &v, i, R_XL));
		return;
	}
	struct ov p = ov_of(g, &in->a[0], 2);
	if (!(in->a[0].kind == IRO_REG && g->z_prev == in->a[0].reg + 1))
		to_ptr(g, R_ZL, &p);
	store_z(g, &v, n, in->k ? in->k - 1 : 0);
	if (in->a[0].kind == IRO_REG)
		g->z_base = in->a[0].reg + 1;
}

/* The counted copy and fill loops of docs/avr.md §6.2: count (≤ 255) in
 * r0, loaded before X and Z are set when ldi_first, else 255 from r1. */
static void count_r0(struct avr *A, uint32_t c)
{
	if (c == 255 || c == 0) {  /* r1 may hold a byte of a copy here */
		avr_op(A, AVR_EOR, R_TMP, R_TMP, 0);
		avr_op(A, AVR_DEC, R_TMP, 0, 0);
	} else {
		ldi(A, R_XL, (int)c);
		mov(A, R_TMP, R_XL);
	}
}

static void gen_memcpy(struct cg *g, const struct ir_insn *in)
{
	struct avr *A = g->A;
	struct type *t = in->ty;
	if (!space_ok(g, in->space))
		return;
	type_layout(t);
	uint32_t size = t->size;
	if (!size)
		return;
	struct ov dst = ov_of(g, &in->a[0], 2), src = ov_of(g, &in->a[1], 2);
	int flash = in->space == IRS_FLASH;
	uint32_t first = size % 255 ? size % 255 : 255;
	if (size > 4)
		count_r0(A, first);
	to_ptr(g, R_ZL, &src);
	to_ptr(g, R_XL, &dst);
	if (size <= 4) {
		for (uint32_t i = 0; i < size; i++) {
			if (flash) {
				struct avr_mi *m = avr_mi(A, MI_OP);
				m->op = AVR_LPMZ;
				m->d = R_TMP;
				m->mode = AVR_POSTINC;
			} else {
				avr_ld(A, R_TMP, R_ZL, AVR_POSTINC);
			}
			avr_st(A, R_XL, AVR_POSTINC, R_TMP);
		}
		return;
	}
	for (uint32_t done = 0, c = first; done < size; done += c, c = 255) {
		if (done)
			count_r0(A, 255);
		uint32_t loop = avr_label(A);
		avr_place(A, loop);
		if (flash) {
			struct avr_mi *m = avr_mi(A, MI_OP);
			m->op = AVR_LPMZ;
			m->d = R_ZERO;
			m->mode = AVR_POSTINC;
		} else {
			avr_ld(A, R_ZERO, R_ZL, AVR_POSTINC);
		}
		avr_st(A, R_XL, AVR_POSTINC, R_ZERO);
		avr_op(A, AVR_DEC, R_TMP, 0, 0);
		avr_br(A, SR_Z, 0, loop);
		avr_loop_mark(A, loop, c);
	}
	avr_op(A, AVR_EOR, R_ZERO, R_ZERO, 0);
}

static void gen_fill(struct cg *g, const struct ir_insn *in)
{
	struct avr *A = g->A;
	struct type *t = in->ty;
	type_layout(t);
	struct type *et = t->a;
	uint32_t n = t->len, esz = avr_scalar_size(et), es = align_up(et->size, et->align);
	if (!n || !es)
		return;
	if (!ir_is_scalar(et)) {
		/* An aggregate element: v is its address; each element is a copy
		 * of its bytes, ld/st through Z and X, the elements counted in r1
		 * (docs/avr.md §6.2). */
		struct ov src = ov_of(g, &in->a[1], 2), dst = ov_of(g, &in->a[0], 2);
		for (uint32_t done = 0; done < n; done += 255) {
			uint32_t c = n - done < 255 ? n - done : 255;
			if (!done)
				to_ptr(g, R_XL, &dst);
			ldi(A, R_ZL, (int)c);
			mov(A, R_ZERO, R_ZL);
			uint32_t head = avr_label(A);
			avr_place(A, head);
			to_ptr(g, R_ZL, &src);
			for (uint32_t i = 0; i < es; i++) {
				avr_ld(A, R_TMP, R_ZL, AVR_POSTINC);
				avr_st(A, R_XL, AVR_POSTINC, R_TMP);
			}
			avr_op(A, AVR_DEC, R_ZERO, 0, 0);
			avr_br(A, SR_Z, 0, head);
			avr_loop_mark(A, head, c);
		}
		return;
	}
	struct ov v = ov_of(g, &in->a[1], esz);
	struct ov dst = ov_of(g, &in->a[0], 2);
	int pre = esz <= 2 && v.kind != OV_REG;
	uint32_t first = n % 255 ? n % 255 : 255;
	int loop = n * es > 8;
	if (loop)
		count_r0(A, first);
	to_ptr(g, R_XL, &dst);
	int vr[2] = {0, 0};
	if (pre)
		for (uint32_t i = 0; i < esz; i++)
			vr[i] = rd(g, &v, i, R_ZL + (int)i);
	for (uint32_t done = 0, c = loop ? first : n; done < n; done += c, c = 255) {
		uint32_t head = 0;
		if (loop) {
			if (done)
				count_r0(A, 255);
			head = avr_label(A);
			avr_place(A, head);
		}
		for (uint32_t e = 0; e < (loop ? 1 : c); e++)
			for (uint32_t i = 0; i < es; i++) {
				int r = i >= esz ? R_ZERO : pre ? vr[i] : rd(g, &v, i, R_ZL);
				avr_st(A, R_XL, AVR_POSTINC, r);
			}
		if (loop) {
			avr_op(A, AVR_DEC, R_TMP, 0, 0);
			avr_br(A, SR_Z, 0, head);
			avr_loop_mark(A, head, c);
		}
	}
}

/* The type of the aggregate at the pointer operand o, and its space. */
static struct type *agg_at(struct cg *g, const struct ir_opnd *o, int *sp)
{
	struct type *rt = o->kind == IRO_REG ? avr_rty(g->f, o->reg) : NULL;
	*sp = ref_space(rt);
	return rt && rt->kind == TY_REF ? rt->a : NULL;
}

static int is_niche(const struct type *t)
{
	return t && t->kind == TY_OPTION && t->a->kind == TY_REF;
}

static uint32_t tag_size(struct type *t)
{
	if (t->kind == TY_ENUM) {
		int64_t tag;
		uint32_t ts, po;
		struct type *ft[256];
		uint32_t offs[256];
		type_variant(t, 0, &tag, &ts, &po, ft, offs, 256);
		return ts;
	}
	return 1;
}

static void gen_len(struct cg *g, const struct ir_insn *in)
{
	struct ov d = dst_ov(g, in);
	struct type *rt = in->a[0].kind == IRO_REG ? avr_rty(g->f, in->a[0].reg) : NULL;
	if (is_fat(rt)) {
		struct ov p = ov_of(g, &in->a[0], 4), hi = p;
		hi.n = 2;
		if (hi.kind == OV_REG)
			hi.reg += 2;
		else if (hi.kind == OV_FRAME)
			hi.off += 2;
		else
			hi.imm >>= 16;
		copy_ov(g, &d, &hi);
		return;
	}
	int sp;
	struct type *arr = agg_at(g, &in->a[0], &sp);
	if (!arr || arr->kind != TY_ARRAY || arr->sub != ARR_CAP) {
		struct ov k = ov_imm(arr && arr->kind == TY_ARRAY ? arr->len : 0, d.n);
		copy_ov(g, &d, &k);
		return;
	}
	if (!space_ok(g, sp))
		return;
	uint32_t pre;
	cap_prefix(arr, &pre);
	struct ov p = ov_of(g, &in->a[0], 2);
	to_ptr(g, R_ZL, &p);
	struct ov lo = d;
	lo.n = (uint8_t)(pre < d.n ? pre : d.n);   /* a 4-byte length: its low bytes */
	load_z(g, &lo, sp, 0);
	for (uint32_t i = pre; i < d.n; i++)
		wdone(g, &d, i, R_ZERO);
}

static struct avr_mark *new_mark(struct avr *A)
{
	if (A->nmarks == A->capmarks) {
		uint32_t cap = A->capmarks ? 2 * A->capmarks : 16;
		struct avr_mark *nm = arena_alloc(A->a, cap * sizeof *nm);
		if (A->nmarks)
			memcpy(nm, A->marks, A->nmarks * sizeof *nm);
		A->marks = nm;
		A->capmarks = cap;
	}
	struct avr_mark *mk = &A->marks[A->nmarks++];
	memset(mk, 0, sizeof *mk);
	return mk;
}

static void gen_set_len(struct cg *g, const struct ir_insn *in)
{
	int sp;
	struct type *arr = agg_at(g, &in->a[0], &sp);
	uint32_t pre;
	cap_prefix(arr, &pre);
	struct ov p = ov_of(g, &in->a[0], 2), n = ov_of(g, &in->a[1], 2);
	to_ptr(g, R_ZL, &p);
	store_z(g, &n, pre < n.n ? pre : n.n, 0);
	for (uint32_t i = n.n; i < pre; i++)   /* a 4-byte length: zeros above */
		avr_std(g->A, R_ZL, (int)i, R_ZERO);
	/* The side table (docs/avr.md §9): a length set at a static address
	 * (a static, or a slot of a frame) makes the elements beyond it
	 * free until the length can change again: a constant length a fixed
	 * range, a length computed at run time (pop, push) a tail whose start
	 * the simulator reads from the length itself. */
	if (in->a[0].kind != IRO_REG ||
	    (in->a[1].kind == IRO_IMM && (uint64_t)in->a[1].imm >= arr->len))
		return;
	/* The array's address: a register written once, by global or addr. */
	const struct ir_insn *def = NULL;
	uint32_t ndefs = 0;
	for (uint32_t b = 0; b < g->f->nblocks; b++)
		for (uint32_t i = 0; i < g->f->blocks[b].n; i++)
			if (g->f->blocks[b].ins[i].dst == in->a[0].reg) {
				def = &g->f->blocks[b].ins[i];
				ndefs++;
			}
	if (ndefs != 1)
		def = NULL;
	struct avr *A = g->A;
	uint32_t sym = UINT32_MAX, base = 0;
	int frame = 0;
	const char *name = NULL;
	if (def && def->op == IR_GLOBAL && def->glob && def->glob->id < A->nids &&
	    A->static_of_id[def->glob->id] != UINT32_MAX) {
		sym = A->static_sym[A->static_of_id[def->glob->id]];
		name = def->glob->name;
	} else if (def && def->op == IR_ADDR) {
		base = g->slot_off[def->k];
		frame = 1;
		g->open_mark_slot = def->k;
		name = g->f->slots[def->k].name ? g->f->slots[def->k].name : "a slot";
	} else {
		return;
	}
	type_layout(arr->a);
	uint32_t es = align_up(arr->a->size, arr->a->align), off = cap_prefix(arr, &pre);
	struct avr_mark *mk = new_mark(A);
	mk->fn = avr_part_index(A, g->fn);
	mk->sym = sym;
	mk->frame = (uint8_t)frame;
	mk->hi = base + off + arr->len * es;
	char buf[160];
	if (in->a[1].kind == IRO_IMM) {
		mk->lo = base + off + (uint32_t)in->a[1].imm * es;
		snprintf(buf, sizeof buf, "%s[%u..%u] after set_len", name, (unsigned)in->a[1].imm,
			 (unsigned)arr->len);
	} else {
		mk->lo = base + off;
		mk->tail = 1;
		mk->len_off = base;
		mk->len_bytes = (uint8_t)pre;
		mk->esize = es;
		snprintf(buf, sizeof buf, "%s[len..%u] after set_len", name, (unsigned)arr->len);
	}
	mk->name = arena_strndup(A->a, buf, strlen(buf));
	avr_mi(A, MI_MARK)->target = 2 * (A->nmarks - 1);
	g->open_mark = A->nmarks;
}

/* Closes the open side-table range (before an instruction that may change
 * a length, and at the end of a block). */
static void close_mark(struct cg *g)
{
	if (g->open_mark) {
		avr_mi(g->A, MI_MARK)->target = 2 * (g->open_mark - 1) + 1;
		g->open_mark = 0;
	}
}

/* Could a RAM store write into the capacity array whose tail mark is open
 * (e.g. a push writing arr[len] immediately before set_len(arr, len + 1)
 * after branch threading merged push into the same block)? */
static int store_hits_mark(struct cg *g, const struct ir_insn *in)
{
	if (!g->open_mark || in->op != IR_STORE || in->space != IRS_RAM)
		return 0;
	if (in->a[0].kind != IRO_REG)
		return 1;
	const struct avr_mark *mk = &g->A->marks[g->open_mark - 1];
	uint32_t r = in->a[0].reg;
	for (int hop = 0; hop < 8; hop++) {
		const struct ir_insn *def = NULL;
		uint32_t ndefs = 0;
		for (uint32_t b = 0; b < g->f->nblocks; b++)
			for (uint32_t i = 0; i < g->f->blocks[b].n; i++)
				if (g->f->blocks[b].ins[i].dst == r) {
					def = &g->f->blocks[b].ins[i];
					ndefs++;
				}
		if (ndefs != 1 || !def)
			return 1;
		if (def->op == IR_GLOBAL && def->glob && def->glob->id < g->A->nids &&
		    g->A->static_of_id[def->glob->id] != UINT32_MAX) {
			uint32_t sym = g->A->static_sym[g->A->static_of_id[def->glob->id]];
			return !mk->frame && mk->sym == sym;
		}
		if (def->op == IR_ADDR)
			return mk->frame && def->k == g->open_mark_slot;
		if ((def->op == IR_ELEM || def->op == IR_FIELD || def->op == IR_PAYLOAD ||
		     def->op == IR_COPY) && def->n && def->a[0].kind == IRO_REG) {
			r = def->a[0].reg;
			continue;
		}
		return 1;
	}
	return 1;
}

static void gen_get_tag(struct cg *g, const struct ir_insn *in)
{
	struct avr *A = g->A;
	struct ov d = dst_ov(g, in);
	int sp;
	struct type *t = agg_at(g, &in->a[0], &sp);
	if (!space_ok(g, sp))
		return;
	struct ov p = ov_of(g, &in->a[0], 2);
	to_ptr(g, R_ZL, &p);
	if (is_niche(t)) {
		/* 0 is None: a pointer's two bytes, or a pool link's one
		 * (docs/bytes.md §5.1) */
		int one = type_layout(t->a) == 0 && t->a->size == 1;
		if (sp == IRS_FLASH) {
			struct avr_mi *m = avr_mi(A, MI_OP);
			m->op = AVR_LPMZ;
			m->d = R_XL;
			m->mode = one ? AVR_PLAIN : AVR_POSTINC;
			if (!one) {
				m = avr_mi(A, MI_OP);
				m->op = AVR_LPMZ;
				m->d = R_XH;
				m->mode = AVR_PLAIN;
			}
		} else {
			avr_ldd(A, R_XL, R_ZL, 0);
			if (!one)
				avr_ldd(A, R_XH, R_ZL, 1);
		}
		if (one)
			avr_op(A, AVR_OR, R_XL, R_XL, 0);
		else
			avr_op(A, AVR_OR, R_XL, R_XH, 0);
		struct cc c = {SR_Z, 0};
		set_bool(g, &d, c);
		for (uint32_t i = 1; i < d.n; i++)
			wdone(g, &d, i, R_ZERO);
		return;
	}
	uint32_t ts = tag_size(t);
	struct ov lo = d;
	lo.n = (uint8_t)(ts < d.n ? ts : d.n);
	load_z(g, &lo, sp, 0);
	for (uint32_t i = lo.n; i < d.n; i++)
		wdone(g, &d, i, R_ZERO);
}

static void gen_set_tag(struct cg *g, const struct ir_insn *in)
{
	int sp;
	struct type *t = agg_at(g, &in->a[0], &sp);
	struct ov p = ov_of(g, &in->a[0], 2);
	if (is_niche(t)) {
		if (in->k == 0) {
			to_ptr(g, R_ZL, &p);
			avr_std(g->A, R_ZL, 0, R_ZERO);
			if (!(type_layout(t->a) == 0 && t->a->size == 1))  /* a pool link: one byte */
				avr_std(g->A, R_ZL, 1, R_ZERO);
		}
		return;
	}
	uint32_t ts = tag_size(t);
	struct ov k = ov_imm(in->k, ts);
	to_ptr(g, R_ZL, &p);
	store_z(g, &k, ts, 0);
}

/* The byte offset of field k (FIELD) or of payload field j of variant k
 * (PAYLOAD) in the aggregate t. */
static uint32_t field_off(struct type *t, const struct ir_insn *in)
{
	struct type *ft[256];
	uint32_t offs[256];
	type_layout(t);
	if (in->op == IR_FIELD) {
		uint32_t n = type_fields(t, ft, offs, 256);
		return in->k < n && offs[in->k] != UINT32_MAX ? offs[in->k] : 0;
	}
	if (t->kind == TY_OPTION || t->kind == TY_RESULT)
		return is_niche(t) ? 0 : align_up(1, t->align);
	int64_t tag;
	uint32_t ts, po;
	uint32_t n = type_variant(t, in->k, &tag, &ts, &po, ft, offs, 256);
	return po + (in->j < n ? offs[in->j] : 0);
}

/* ---- calls ----------------------------------------------------------------------- */

/* The operand a call passes for its callee's parameter j. */
static struct ir_opnd call_arg(const struct ir_insn *in, uint32_t j)
{
	struct ir_opnd o;
	if (in->callee->sret && j == 0) {
		o.kind = IRO_REG;
		o.reg = in->sret;
		o.imm = 0;
		return o;
	}
	return in->a[j - (in->callee->sret ? 1 : 0)];
}

/* SP += c, through Z (call-used, free after a call's result is out). */
static void sp_add(struct avr *A, uint32_t c)
{
	if (c <= 6) {
		for (uint32_t i = 0; i < c; i++)
			avr_op(A, AVR_POP, R_TMP, 0, 0);
		return;
	}
	avr_in(A, R_ZL, 0x5D);
	avr_in(A, R_ZH, 0x5E);
	ptr_add(A, R_ZL, c);
	avr_in(A, R_TMP, 0x5F);
	avr_sreg(A, AVR_BCLR, SR_I);
	avr_out(A, 0x5E, R_ZH);
	avr_out(A, 0x5F, R_TMP);
	avr_out(A, 0x5D, R_ZL);
}

static void gen_call(struct cg *g, const struct ir_insn *in)
{
	struct avr *A = g->A;
	struct ir_func *c = in->callee;
	uint32_t np = c->nparams;
	if (np > IR_MAX_ARGS + 1) {
		unsupported(g, "a call with this many arguments");
		return;
	}
	const struct avr_abi *ab = &A->abi[c->mark];
	/* The stack arguments (docs/avr.md §5): pushed last byte first, so
	 * the first one ends up lowest, right above the return address. They
	 * are pushed before the register arguments move, which the pushes
	 * do not disturb. An aggregate is pushed from its bytes in memory. */
	for (uint32_t j = np; j-- > 0;) {
		if (!ab->size[j] || ab->base[j])
			continue;
		struct ir_opnd o = call_arg(in, j);
		if (byval_on_stack(A, c, j)) {
			struct ov p = ov_of(g, &o, 2);
			to_ptr(g, R_ZL, &p);
			ptr_add(A, R_ZL, ab->size[j]);
			for (uint32_t i = ab->size[j]; i-- > 0;) {
				avr_ld(A, R_TMP, R_ZL, AVR_PREDEC);
				avr_op(A, AVR_PUSH, R_TMP, 0, 0);
			}
			continue;
		}
		struct ov v = ov_of(g, &o, ab->size[j]);
		for (uint32_t i = ab->size[j]; i-- > 0;)
			avr_op(A, AVR_PUSH, rd(g, &v, i, R_XL), 0, 0);
	}
	struct pm m[64];
	int k = 0;
	const uint8_t *used = A->pused[c->mark];
	for (uint32_t j = 0; j < np; j++) {
		if (!ab->size[j] || !used[j] || !ab->base[j])
			continue;
		struct ir_opnd o = call_arg(in, j);
		struct ov v = ov_of(g, &o, ab->size[j]);
		k = pm_add(m, k, &v, ab->size[j], ab->base[j]);
	}
	pmove(A, m, k);
	avr_rcall(A, A->fn_sym[c->mark]);
	A->cur->mi[A->cur->nmi - 1].k = (uint16_t)ab->stack;
	g->has_call = 1;
	if (ab->stack)
		sp_add(A, ab->stack);
	if (in->dst != IR_NONE) {
		struct ov d = dst_ov(g, in);
		from_regs(g, &d, avr_ret_reg(d.n));
	}
}

/* The parameters, from where they arrive to where they live. Stack
 * parameters are read through X from Y + F + pushed + 3 (the return
 * address is between them and the prologue's pushes), an offset
 * finish_func fills in. */
static void gen_entry(struct cg *g)
{
	struct ir_func *f = g->f;
	struct avr *A = g->A;
	const struct avr_abi *ab = &A->abi[f->mark];
	uint32_t np = ab->np;
	struct pm m[64];
	int k = 0;
	for (uint32_t j = 0; j < np; j++) {
		const struct avr_loc *l = &g->ra.loc[j];
		uint32_t n = ab->size[j];
		if (l->kind == LOC_NONE || !n || !ab->base[j])
			continue;
		if (l->kind == LOC_FRAME) {
			for (uint32_t i = 0; i < n; i++)
				avr_std(A, R_YL, l->off + (int)i, ab->base[j] + (int)i);
			continue;
		}
		struct ov s = {OV_REG, (uint8_t)n, ab->base[j], 0, 0};
		k = pm_add(m, k, &s, n, l->reg);
	}
	pmove(A, m, k);
	/* Then the stack parameters (their registers are no argument's); an
	 * aggregate stays where the caller pushed it, and its register gets
	 * the address. */
	uint32_t xat = UINT32_MAX;   /* the stack argument offset X points at */
	for (uint32_t j = 0; j < np; j++) {
		const struct avr_loc *l = &g->ra.loc[j];
		uint32_t n = ab->size[j];
		if (l->kind == LOC_NONE || !n || ab->base[j])
			continue;
		if (xat == UINT32_MAX) {
			avr_op(A, AVR_MOVW, R_XL, R_YL, 0);
			struct avr_mi *lo = avr_mi(A, MI_OP), *hi;
			lo->op = AVR_SUBI;
			lo->d = R_XL;
			lo->argfix = 1;
			hi = avr_mi(A, MI_OP);
			hi->op = AVR_SBCI;
			hi->d = R_XH;
			hi->argfix = 2;
			xat = 0;
		}
		if (ab->off[j] != xat)
			ptr_add(A, R_XL, ab->off[j] - xat);
		xat = ab->off[j];
		if (byval_on_stack(A, f, j)) {
			struct ov d = ov_vreg(g, j);
			from_ptr(g, &d, R_XL);
			continue;
		}
		for (uint32_t i = 0; i < n; i++) {
			if (l->kind == LOC_FRAME) {
				avr_ld(A, R_TMP, R_XL, AVR_POSTINC);
				avr_std(A, R_YL, l->off + (int)i, R_TMP);
			} else {
				avr_ld(A, l->reg + (int)i, R_XL, AVR_POSTINC);
			}
		}
		xat = ab->off[j] + n;
	}
}

/* ---- checks ---------------------------------------------------------------------- */

/* A call of reason's trap stub, recorded as a trap site with the span of
 * the IR instruction being generated (docs/avr.md §7). */
static void trap_call(struct cg *g, int reason)
{
	struct avr *A = g->A;
	avr_rcall(A, avr_trap_stub(A, reason));
	if (A->nsites == A->capsites) {
		uint32_t cap = A->capsites ? 2 * A->capsites : 16;
		struct avr_trap_site *ns = arena_alloc(A->a, cap * sizeof *ns);
		if (A->nsites)
			memcpy(ns, A->sites, A->nsites * sizeof *ns);
		A->sites = ns;
		A->capsites = cap;
	}
	A->sites[A->nsites] = (struct avr_trap_site){0, (uint8_t)reason, g->sp};
	A->nsites++;
	if (A->cur->nmi)
		A->cur->mi[A->cur->nmi - 1].site = A->nsites;
}

static void trap_unless(struct cg *g, struct cc ok, int reason)
{
	struct avr *A = g->A;
	uint32_t l = avr_label(A);
	avr_br(A, ok.bit, ok.set, l);
	trap_call(g, reason);
	avr_place(A, l);
}

static struct type *opnd_type(struct cg *g, const struct ir_opnd *o, struct type *dflt)
{
	return o->kind == IRO_REG ? avr_rty(g->f, o->reg) : dflt;
}

static uint64_t type_mask(uint32_t n)
{
	return n >= 8 ? ~0ull : (1ull << (8 * n)) - 1;
}

/* Hardware 8x8 -> 16 multiply overflow check on Avr5: leaves SR_Z == 1 iff
 * no overflow, and restores r1 = 0. */
static void mul_ovf1_avr5(struct cg *g, const struct ov *a, const struct ov *b, int sgn)
{
	struct avr *A = g->A;
	int ra = rd(g, a, 0, R_XL);
	int rb = rd(g, b, 0, R_XH);
	if (sgn) {
		if (ra < 16) {
			mov(A, R_XL, ra);
			ra = R_XL;
		}
		if (rb < 16) {
			mov(A, R_XH, rb);
			rb = R_XH;
		}
		avr_op(A, AVR_MULS, ra, rb, 0);
		avr_op(A, AVR_MOV, R_XL, R_ZERO, 0);
		avr_op(A, AVR_EOR, R_ZERO, R_ZERO, 0);
		avr_op(A, AVR_ADD, R_TMP, R_TMP, 0);
		avr_op(A, AVR_SBC, R_TMP, R_TMP, 0);
		avr_op(A, AVR_CP, R_XL, R_TMP, 0);
	} else {
		avr_op(A, AVR_MUL, ra, rb, 0);
		avr_op(A, AVR_MOV, R_TMP, R_ZERO, 0);
		avr_op(A, AVR_EOR, R_ZERO, R_ZERO, 0);
		avr_op(A, AVR_AND, R_TMP, R_TMP, 0);
	}
}

/* Hardware 1- or 2-byte wrapping multiply on Avr5 via AVR_MUL. */
static void mul_avr5(struct cg *g, const struct ov *d, const struct ov *a, const struct ov *b, uint32_t w)
{
	struct avr *A = g->A;
	if (w == 1) {
		int ra = rd(g, a, 0, R_XL);
		int rb = rd(g, b, 0, R_XH);
		avr_op(A, AVR_MUL, ra, rb, 0);
		avr_op(A, AVR_EOR, R_ZERO, R_ZERO, 0);
		wdone(g, d, 0, R_TMP);
		return;
	}
	int a0 = rd(g, a, 0, R_XL);
	int b0 = rd(g, b, 0, R_XH);
	if (a0 == R_ZERO || b0 == R_ZERO) {
		mov(A, R_ZL, R_ZERO);
		mov(A, R_ZH, R_ZERO);
	} else {
		avr_op(A, AVR_MUL, a0, b0, 0);
		avr_op(A, AVR_MOVW, R_ZL, R_TMP, 0);
	}
	int need_b1 = a0 != R_ZERO && (b->kind != OV_IMM || imm_byte(b, 1));
	int need_a1 = b0 != R_ZERO && (a->kind != OV_IMM || imm_byte(a, 1));
	if (need_b1) {
		int b1 = rd(g, b, 1, R_XH);
		avr_op(A, AVR_MUL, a0, b1, 0);
		avr_op(A, AVR_ADD, R_ZH, R_TMP, 0);
	}
	if (need_a1) {
		if (b0 == R_XH && need_b1)
			b0 = rd(g, b, 0, R_XH);
		int a1 = rd(g, a, 1, R_XL);
		avr_op(A, AVR_MUL, a1, b0, 0);
		avr_op(A, AVR_ADD, R_ZH, R_TMP, 0);
	}
	avr_op(A, AVR_EOR, R_ZERO, R_ZERO, 0);
	if (d->kind == OV_REG && (d->reg & 1)) {
		mov(A, d->reg, R_ZL);
		mov(A, d->reg + 1, R_ZH);
	} else {
		from_ptr(g, d, R_ZL);
	}
}

static void gen_check(struct cg *g, const struct ir_insn *in)
{
	struct avr *A = g->A;
	struct type *t = in->ty;
	uint32_t n = t ? avr_scalar_size(t) : 2;
	int sgn = is_signed(t);
	switch (in->op) {
	case IR_CHECK_ADD: case IR_CHECK_SUB: {
		struct ov a = ov_of(g, &in->a[0], n), b = ov_of(g, &in->a[1], n);
		arith_flags(g, in->op == IR_CHECK_ADD ? IR_ADD : IR_SUB, &a, &b, n);
		struct cc ok = {sgn ? SR_V : SR_C, 0};
		trap_unless(g, ok, in->aux);
		break;
	}
	case IR_CHECK_MUL: {
		struct ov ops[2] = {ov_of(g, &in->a[0], n), ov_of(g, &in->a[1], n)};
		if (A->avr5 && n == 1) {
			mul_ovf1_avr5(g, &ops[0], &ops[1], sgn);
			struct cc ok = {SR_Z, 1};
			trap_unless(g, ok, in->aux);
			break;
		}
		uint32_t w;
		int h = helper_of(A, g->f, in, &w);
		call_helper(g, avr_helper(A, h, w), ops, 2, w, NULL);
		struct cc ok = {SR_T, 0};
		trap_unless(g, ok, in->aux);
		break;
	}
	case IR_CHECK_DIV: {
		struct ov a = ov_of(g, &in->a[0], n), b = ov_of(g, &in->a[1], n);
		if (b.kind != OV_IMM) {
			struct ov z = ov_imm(0, n);
			arith_flags(g, IR_SUB, &b, &z, n);
			struct cc ok = {SR_Z, 0};
			trap_unless(g, ok, in->aux);
		} else if (!(b.imm & type_mask(n))) {
			trap_call(g, in->aux);
		}
		if (!sgn)
			break;
		uint64_t m1 = type_mask(n), min = (m1 >> 1) + 1;
		if ((b.kind == OV_IMM && (b.imm & m1) != m1) || (a.kind == OV_IMM && (a.imm & m1) != min))
			break;
		uint32_t ok = avr_label(A);
		if (b.kind != OV_IMM) {
			struct ov all = ov_imm(m1, n);
			arith_flags(g, IR_SUB, &b, &all, n);
			avr_br(A, SR_Z, 0, ok);
		}
		if (a.kind != OV_IMM) {
			struct ov mn = ov_imm(min, n);
			arith_flags(g, IR_SUB, &a, &mn, n);
			avr_br(A, SR_Z, 0, ok);
		}
		trap_call(g, in->aux);
		avr_place(A, ok);
		break;
	}
	case IR_CHECK_NEG: {
		if (!sgn)
			break;
		struct ov a = ov_of(g, &in->a[0], n), mn = ov_imm((type_mask(n) >> 1) + 1, n);
		arith_flags(g, IR_SUB, &a, &mn, n);
		struct cc ok = {SR_Z, 0};
		trap_unless(g, ok, in->aux);
		break;
	}
	case IR_CHECK_SHIFT: {
		struct type *nt = opnd_type(g, &in->a[0], t);
		uint32_t nn = avr_scalar_size(nt);
		struct ov a = ov_of(g, &in->a[0], nn), w = ov_imm(8 * n, nn);
		arith_flags(g, IR_SUB, &a, &w, nn);
		struct cc ok = {SR_C, 1};
		trap_unless(g, ok, in->aux);
		break;
	}
	case IR_CHECK_LT: {
		struct ov a = ov_of(g, &in->a[0], 2), b = ov_of(g, &in->a[1], 2);
		arith_flags(g, IR_SUB, &a, &b, 2);
		struct cc ok = {SR_C, 1};
		trap_unless(g, ok, in->aux);
		break;
	}
	default: {  /* check_le a, b: b - a must not borrow */
		struct ov a = ov_of(g, &in->a[0], 2), b = ov_of(g, &in->a[1], 2);
		arith_flags(g, IR_SUB, &b, &a, 2);
		struct cc ok = {SR_C, 0};
		trap_unless(g, ok, in->aux);
		break;
	}
	}
}

/* ---- registers: field_rmw ---------------------------------------------------------- */

static void gen_field_rmw(struct cg *g, const struct ir_insn *in)
{
	struct avr *A = g->A;
	uint16_t addr = (uint16_t)in->a[0].imm;
	const struct mf_reg *r = in->name ? manifest_reg(A->m, in->name) : NULL;
	uint32_t size = r ? r->size : in->mask > 0xFF ? 2 : 1;
	int bitok = addr >= A->m->io_base && addr < A->m->io_bit_end;
	const struct ir_opnd *v = &in->a[1];
	if (size == 1 && in->j == 1 && v->kind == IRO_IMM && bitok) {
		avr_bit(A, (v->imm & 1) ? AVR_SBI : AVR_CBI, addr, (int)in->k);
		return;
	}
	if (size > 2)
		size = 2;
	uint32_t c = 0;
	if (v->kind == IRO_IMM) {
		c = (uint32_t)(((uint64_t)v->imm << in->k) & in->mask);
	} else {
		struct ov vv = ov_vreg(g, v->reg);
		for (uint32_t i = 0; i < size; i++)
			mov(A, R_ZL + (int)i, rd(g, &vv, i, R_ZL + (int)i));
		for (uint32_t s = 0; s < in->k; s++) {
			avr_op(A, AVR_ADD, R_ZL, R_ZL, 0);
			if (size > 1)
				avr_op(A, AVR_ADC, R_ZH, R_ZH, 0);
		}
		for (uint32_t i = 0; i < size; i++)
			avr_op(A, AVR_ANDI, R_ZL + (int)i, 0, (int)((in->mask >> (8 * i)) & 0xFF));
	}
	/* Reserved bits read as 0, so keeping them writes back 0: when every
	 * bit is kept, written or reserved, the read needs no mask but the
	 * field's own bits (docs/avr.md §6.2). */
	uint32_t resv = 0;
	if (r && r->decl && r->decl->reg && r->decl->reg->n && in->keep) {
		uint32_t def = 0;
		const struct reg_info *ri = r->decl->reg;
		for (uint32_t k = 0; k < ri->n; k++) {
			uint32_t fm = (uint32_t)(((1ull << ri->f[k].width) - 1) << ri->f[k].lsb);
			def |= fm;
			if (!strcmp(ri->f[k].name, "_"))
				resv |= fm;
		}
		resv |= ~def & ((1u << (8 * size)) - 1);
	}
	for (uint32_t i = 0; i < size; i++) {  /* read low byte first */
		int x = R_XL + (int)i;
		int cb = (int)((c >> (8 * i)) & 0xFF);
		if (in->keep) {
			int kb = (int)((in->keep >> (8 * i)) & 0xFF), mb = (int)((in->mask >> (8 * i)) & 0xFF);
			int all = ((kb | mb | (int)((resv >> (8 * i)) & 0xFF)) & 0xFF) == 0xFF;
			avr_in(A, x, (uint16_t)(addr + i));
			if (!all)
				avr_op(A, AVR_ANDI, x, 0, kb);
			else if (v->kind != IRO_IMM || (cb & mb) != mb)
				avr_op(A, AVR_ANDI, x, 0, ~mb & 0xFF);
			if (v->kind != IRO_IMM)
				avr_op(A, AVR_OR, x, R_ZL + (int)i, 0);
			else if (cb)
				avr_op(A, AVR_ORI, x, 0, cb);
		} else if (v->kind != IRO_IMM) {
			mov(A, x, R_ZL + (int)i);
		} else {
			ldi(A, x, cb);
		}
	}
	for (uint32_t i = size; i-- > 0;)  /* write high byte first */
		avr_out(A, (uint16_t)(addr + i), R_XL + (int)i);
}

/* ---- intrinsics -------------------------------------------------------------------- */

/* The range of integer type named by name (fits.U): bits and signedness. */
static void int_range(const char *name, uint32_t *bits, int *sgn)
{
	const char *u = name ? strrchr(name, '.') : NULL;
	u = u ? u + 1 : name ? name : "u8";
	*sgn = u[0] == 'i';
	*bits = !strcmp(u, "usize") ? TARGET_USIZE_BITS : (uint32_t)atoi(u + 1);
	if (!*bits)
		*bits = 8;
}

static void gen_fits(struct cg *g, const struct ir_insn *in)
{
	struct avr *A = g->A;
	struct ov d = dst_ov(g, in);
	struct type *xt = opnd_type(g, &in->a[0], NULL);
	uint32_t ub;
	int us;
	int_range(in->name, &ub, &us);
	uint32_t n = xt ? avr_scalar_size(xt) : 8;
	uint32_t tb = 8 * n;
	int ts = is_signed(xt);
	/* Bounds of U in T's terms; has_lo/has_hi when they cut T's range. */
	int has_lo = ts && (!us || ub < tb), has_hi;
	uint64_t lo = 0, hi;
	if (us)
		hi = ub - 1 < 64 ? (1ull << (ub - 1)) - 1 : ~0ull >> 1;
	else
		hi = ub < 64 ? (1ull << ub) - 1 : ~0ull;
	uint64_t tmax = ts ? type_mask(n) >> 1 : type_mask(n);
	has_hi = hi < tmax;
	if (has_lo && us)
		lo = (uint64_t)0 - (1ull << (ub - 1));  /* MIN of U, as T's bits */
	if (in->a[0].kind == IRO_IMM) {
		int64_t x = in->a[0].imm;
		int ok = (!has_lo || (us ? x >= (int64_t)lo : x >= 0)) &&
			 (!has_hi || (ts ? x <= (int64_t)hi : (uint64_t)x <= hi));
		struct ov k = ov_imm((uint64_t)ok, 1);
		copy_ov(g, &d, &k);
		return;
	}
	struct ov x = ov_of(g, &in->a[0], n);
	int r = d.kind == OV_REG && d.reg >= 16 ? d.reg : R_ZL;
	uint32_t end = avr_label(A);
	ldi(A, r, 0);
	if (has_lo) {
		struct ov k = ov_imm(lo & type_mask(n), n);
		struct cc c = compare(g, IR_LT, xt, x, k);
		avr_br(A, c.bit, c.set, end);
	}
	if (has_hi) {
		struct ov k = ov_imm(hi, n);
		struct cc c = compare(g, IR_GT, xt, x, k);
		avr_br(A, c.bit, c.set, end);
	}
	ldi(A, r, 1);
	avr_place(A, end);
	wdone(g, &d, 0, r);
}

/* Byte i of the atomic at Z, or at the static address abs (+1), into
 * register r / from register r. */
static void atom_ld(struct cg *g, uint32_t abs, int r, uint32_t i)
{
	if (abs)
		avr_in(g->A, r, (uint16_t)(abs - 1 + i));
	else
		avr_ldd(g->A, r, R_ZL, (int)i);
}

static void atom_st(struct cg *g, uint32_t abs, int r, uint32_t i)
{
	if (abs)
		avr_out(g->A, (uint16_t)(abs - 1 + i), r);
	else
		avr_std(g->A, R_ZL, (int)i, r);
}

/* docs/avr.md §6.5: a one-byte load or store is one instruction; the
 * others run with interrupts off and SREG restored, except in an ISR,
 * where they are off already (AVR has one interrupt level). A static's
 * bytes are addressed with lds/sts, others through Z. */
static void gen_atomic(struct cg *g, const struct ir_insn *in)
{
	struct avr *A = g->A;
	struct type *t = pointee(g, &in->a[0]);
	struct type *vt = t && t->kind == TY_OPAQUE && t->n ? t->list[0] : t;
	uint32_t n = avr_scalar_size(vt);
	uint32_t abs = in->a[0].kind == IRO_REG ? g->abs_addr[in->a[0].reg] : 0;
	int one = n == 1 && (in->aux == IRI_ATOMIC_LOAD || in->aux == IRI_ATOMIC_STORE);
	if (!abs) {
		struct ov p = ov_of(g, &in->a[0], 2);
		to_ptr(g, R_ZL, &p);
	}
	int guard = !one && !g->isr;
	if (guard) {
		avr_in(A, R_XH, 0x5F);
		avr_sreg(A, AVR_BCLR, SR_I);
	}
	if (in->aux == IRI_ATOMIC_LOAD || in->aux == IRI_ATOMIC_SWAP) {
		struct ov d = dst_ov(g, in), v;
		if (in->aux == IRI_ATOMIC_SWAP)
			v = ov_of(g, &in->a[1], n);
		for (uint32_t i = 0; i < n; i++) {
			int r = wd(&d, i, R_XL);
			atom_ld(g, abs, r, i);
			if (in->aux == IRI_ATOMIC_SWAP)
				atom_st(g, abs, rd(g, &v, i, R_TMP), i);
			wdone(g, &d, i, r);
		}
	} else if (in->aux == IRI_ATOMIC_STORE) {
		struct ov v = ov_of(g, &in->a[1], n);
		for (uint32_t i = 0; i < n; i++)
			atom_st(g, abs, rd(g, &v, i, R_XL), i);
	} else if (in->aux == IRI_ATOMIC_OR || in->aux == IRI_ATOMIC_AND) {
		/* or, and (docs/exec.md §12): byte by byte; a constant byte that
		 * changes nothing (0 for or, 0xFF for and) is left alone. */
		struct ov v = ov_of(g, &in->a[1], n);
		int orr = in->aux == IRI_ATOMIC_OR;
		for (uint32_t i = 0; i < n; i++) {
			int k = v.kind == OV_IMM ? (int)((v.imm >> (8 * i)) & 0xFF) : -1;
			if (k == (orr ? 0 : 0xFF))
				continue;
			atom_ld(g, abs, R_XL, i);
			if (k >= 0)
				avr_op(A, orr ? AVR_ORI : AVR_ANDI, R_XL, 0, k);
			else
				avr_op(A, orr ? AVR_OR : AVR_AND, R_XL, rd(g, &v, i, R_TMP), 0);
			atom_st(g, abs, R_XL, i);
		}
	} else {
		struct ov v = ov_of(g, &in->a[1], n);
		int add = in->aux == IRI_ATOMIC_ADD;
		uint64_t k = v.kind == OV_IMM ? (add ? (uint64_t)0 - v.imm : v.imm) : 0;
		for (uint32_t i = 0; i < n; i++) {
			atom_ld(g, abs, R_XL, i);
			if (v.kind == OV_IMM) {
				avr_op(A, i ? AVR_SBCI : AVR_SUBI, R_XL, 0, (int)((k >> (8 * i)) & 0xFF));
			} else {
				int rb = rd(g, &v, i, R_TMP);
				avr_op(A, add ? (i ? AVR_ADC : AVR_ADD) : (i ? AVR_SBC : AVR_SUB), R_XL, rb, 0);
			}
			atom_st(g, abs, R_XL, i);
		}
	}
	if (guard)
		avr_out(A, 0x5F, R_XH);
}

/* uart_tx(mask, byte, baud): a call of the transmitter for the bit time
 * the clock and the baud give (docs/avr.md §6.9), which must be within
 * 2 % of the baud and at least the transmitter's 9 cycles. */
static void gen_uart_tx(struct cg *g, const struct ir_insn *in)
{
	struct avr *A = g->A;
	uint64_t baud = (uint64_t)in->a[2].imm, c;
	char err[300];
	if (fmt_uart_cycles(A->m->clock_hz, baud, A->m->name, &c, err, sizeof err) != 0) {
		error_at(g->sp, "%s", err);
		A->errors++;
		return;
	}
	uint32_t sym = avr_uart_helper(A, (uint32_t)c);
	if (sym == UINT32_MAX) {
		error_at(g->sp, "the image sends on soft UARTs of more than AVR_MAX_UARTS = %d bit "
			 "times", AVR_MAX_UARTS);
		A->errors++;
		return;
	}
	int pin = -1;
	if (in->a[0].kind == IRO_IMM) {
		uint64_t m = (uint64_t)in->a[0].imm & 0xFF;
		for (int b = 0; b < 8; b++)
			if (m == 1u << b)
				pin = b;
	}
	struct avr_image *img = A->img;
	uint32_t k = 0;
	while (k < img->nuarts && (img->uarts[k].pin != pin || img->uarts[k].baud != baud))
		k++;
	if (k == img->nuarts && k < AVR_MAX_UARTS)
		img->uarts[img->nuarts++] = (struct avr_uart){pin, (uint32_t)baud, (uint32_t)c};
	struct ov byte = ov_of(g, &in->a[1], 1), mask = ov_of(g, &in->a[0], 1);
	struct pm m[4];
	int nm = pm_add(m, 0, &byte, 1, UART_BYTE_REG);
	nm = pm_add(m, nm, &mask, 1, UART_MASK_REG);
	pmove(A, m, nm);
	avr_rcall(A, sym);
	g->has_call = 1;
}

static void gen_intrinsic(struct cg *g, const struct ir_insn *in)
{
	struct avr *A = g->A;
	switch (in->aux) {
	case IRI_ATOMIC_LOAD: case IRI_ATOMIC_STORE: case IRI_ATOMIC_ADD: case IRI_ATOMIC_SUB:
	case IRI_ATOMIC_SWAP: case IRI_ATOMIC_OR: case IRI_ATOMIC_AND:
		gen_atomic(g, in);
		return;
	case IRI_SEV: case IRI_WFE: case IRI_FENCE:   /* one core: nothing to signal or order (docs/cores.md §5) */
		return;
	case IRI_CLI: case IRI_SEI:   /* the executor's (docs/exec.md §2) */
		avr_sreg(A, in->aux == IRI_CLI ? AVR_BCLR : AVR_BSET, SR_I);
		return;
	case IRI_MASK: case IRI_MASK_TO: {   /* SREG, then cli (docs/exec.md §14.7): AVR has one
					      * interrupt level, so mask_to masks all (§15.4) */
		struct ov d = dst_ov(g, in);
		int r = wd(&d, 0, R_XL);
		avr_in(A, r, 0x5F);
		wdone(g, &d, 0, r);
		avr_sreg(A, AVR_BCLR, SR_I);
		return;
	}
	case IRI_UNMASK: case IRI_UNMASK_TO: {   /* SREG back */
		struct ov v = ov_of(g, &in->a[0], 1);
		avr_out(A, 0x5F, rd(g, &v, 0, R_XL));
		return;
	}
	case IRI_RESTART:   /* hal.cpu.restart (docs/hw.md §5) */
		if (A->p->micronucleus) {
			avr_rjmp_sym(A, avr_reboot_sym(A));
		} else if (A->wdtcr) {
			/* The watchdog in reset mode, its shortest timeout, by the
			 * timed sequence; the caller then waits for it. */
			int wde = 0, wdce = 0;
			manifest_field(A->m->sys.watchdog, "wde", &wde);
			manifest_field(A->m->sys.watchdog, "wdce", &wdce);
			avr_op(A, AVR_LDI, R_XL, 0, (1 << wdce) | (1 << wde));
			avr_out(A, A->wdtcr, R_XL);
			avr_op(A, AVR_LDI, R_XL, 0, 1 << wde);
			avr_out(A, A->wdtcr, R_XL);
		}
		return;
	case IRI_SLEEP:   /* sei first when asked: `sei ; sleep` cannot be split */
		if (in->a[0].imm)
			avr_sreg(A, AVR_BSET, SR_I);
		avr_op(A, AVR_SLEEP, 0, 0, 0);
		return;
	case IRI_BOOT: {   /* the boot record (docs/avr.md §7) */
		struct ov d = dst_ov(g, in);
		A->boot_record = 1;
		for (uint32_t i = 0; i < d.n; i++) {
			int r = wd(&d, i, R_XL);
			avr_in(A, r, (uint16_t)(A->ramend - 1 + i));
			wdone(g, &d, i, r);
		}
		return;
	}
	case IRI_TEST_CASE: case IRI_TEST_CASE_WIDE: case IRI_TEST_VERDICT: {   /* std.test (docs/tools.md §2.2) */
		if (!A->img->test_case) {
			error_at(in->sp, "%s reaches the test block, which only an image gyr test builds "
				 "has", ir_intrinsic_name(in->aux));
			A->errors++;
			return;
		}
		if (in->aux == IRI_TEST_VERDICT) {
			struct ov v = ov_of(g, &in->a[0], 1);
			avr_out(A, (uint16_t)A->img->test_verdict, rd(g, &v, 0, R_XL));
			return;
		}
		struct ov d = dst_ov(g, in);
		for (uint32_t i = 0; i < d.n; i++) {
			int r = wd(&d, i, R_XL);
			if (A->img->test_case + i < A->img->test_verdict)
				avr_in(A, r, (uint16_t)(A->img->test_case + i));
			else
				avr_op(A, AVR_EOR, r, r, 0);
			wdone(g, &d, i, r);
		}
		return;
	}
	case IRI_FITS:
		gen_fits(g, in);
		return;
	case IRI_AS_STR: {
		struct ov d = dst_ov(g, in), s = ov_of(g, &in->a[0], 4);
		copy_ov(g, &d, &s);
		return;
	}
	case IRI_UART_TX:
		gen_uart_tx(g, in);
		return;
	case IRI_RUN_CODE: {   /* the cpu engine's routine (docs/avr.md §6.10) */
		struct ov ops[2] = {ov_of(g, &in->a[0], 2), ov_of(g, &in->a[1], 2)}, d = dst_ov(g, in);
		uint32_t sizes[2] = {2, 2};
		uint8_t base[2];
		avr_arg_regs(sizes, 2, base);
		struct pm m[8];
		int k = pm_add(m, 0, &ops[0], 2, base[0]);
		k = pm_add(m, k, &ops[1], 2, base[1]);
		pmove(A, m, k);
		/* Z: the routine's word address (its flash byte address halved) */
		avr_op(A, AVR_MOVW, R_ZL, base[1], 0);
		avr_op(A, AVR_LSR, R_ZH, 0, 0);
		avr_op(A, AVR_ROR, R_ZL, 0, 0);
		avr_op(A, AVR_ICALL, 0, 0, 0);
		g->has_call = 1;
		from_regs(g, &d, avr_ret_reg(1));
		return;
	}
	case IRI_UNIT: {
		struct ov d = dst_ov(g, in);
		struct type *xt = opnd_type(g, &in->a[0], NULL);
		struct ov x = ov_of(g, &in->a[0], xt ? avr_scalar_size(xt) : d.n);
		cast_ov(g, &d, &x, xt, avr_rty(g->f, in->dst));
		int64_t s = ir_unit_scale(in->name);
		int k = log2_exact((uint64_t)s);
		if (k == 0)
			return;
		if (k > 0) {
			shift_imm(g, 1, 0, &d, &d, (uint64_t)k);
			return;
		}
		struct ov ops[2] = {d, ov_imm((uint64_t)s, d.n)};
		if (A->avr5 && (d.n == 1 || d.n == 2)) {
			mul_avr5(g, &d, &ops[0], &ops[1], d.n);
			return;
		}
		call_helper(g, avr_helper(A, H_MUL, d.n), ops, 2, d.n, &d);
		return;
	}
	case IRI_SPIN: {
		if (in->a[0].kind == IRO_IMM) {
			uint64_t ns = (uint64_t)in->a[0].imm, hz = A->m->clock_hz;
			uint64_t whole = ns / 1000000000u, part = ns % 1000000000u;
			if (whole && hz > UINT64_MAX / whole) {
				unsupported(g, "a delay this long");
				return;
			}
			uint64_t c = whole * hz + (part * hz + 999999999u) / 1000000000u;
			if (avr_emit_delay(A, c) != 0)
				unsupported(g, "a delay of more than 6 x 2^32 cycles");
			return;
		}
		struct ov d = ov_of(g, &in->a[0], 8);
		call_helper(g, avr_helper(A, H_SPIN, 8), &d, 1, 8, NULL);
		return;
	}
	case IRI_ROM_U16: case IRI_ROM_CALL:   /* hal.cpu's boot ROM (docs/thumb.md §6.14) */
		unsupported(g, "a boot ROM built-in (hal.cpu's rom_u16 or rom_call: a Cortex-M part's)");
		return;
	default:
		unsupported(g, "this intrinsic");
		return;
	}
}

/* ---- instructions -------------------------------------------------------------------- */

static void gen_muldiv(struct cg *g, const struct ir_insn *in)
{
	struct ov d = dst_ov(g, in);
	int k, swap;
	if (arith_inline(g->f, in, &k, &swap)) {
		struct ov a = ov_of(g, &in->a[swap ? 1 : 0], d.n);
		if (in->op == IR_REM) {
			struct ov m = ov_imm((1ull << k) - 1, d.n);
			binop(g, IR_AND, &d, &a, &m);
		} else {
			shift_imm(g, in->op == IR_MUL, 0, &d, &a, (uint64_t)k);
		}
		return;
	}
	if (g->A->avr5 && in->op == IR_MUL && (d.n == 1 || d.n == 2)) {
		struct ov a = ov_of(g, &in->a[0], d.n), b = ov_of(g, &in->a[1], d.n);
		mul_avr5(g, &d, &a, &b, d.n);
		return;
	}
	uint32_t w;
	int h = helper_of(g->A, g->f, in, &w);
	struct ov ops[2] = {ov_of(g, &in->a[0], w), ov_of(g, &in->a[1], w)};
	call_helper(g, avr_helper(g->A, h, w), ops, 2, w, &d);
}

static int is_cmp(int op)
{
	return op >= IR_EQ && op <= IR_GE;
}

/* Branches to t when c holds, else to f; next is the block that follows. */
static void branch2(struct cg *g, struct cc c, uint32_t t, uint32_t f, uint32_t next)
{
	struct avr *A = g->A;
	if (t == f) {
		if (t != next)
			avr_rjmp(A, t);
	} else if (f == next) {
		avr_br(A, c.bit, c.set, t);
	} else if (t == next) {
		avr_br(A, c.bit, !c.set, f);
	} else {
		avr_br(A, c.bit, c.set, t);
		avr_rjmp(A, f);
	}
}

static void gen_bit_branch(struct cg *g, const struct bt *x, uint32_t t, uint32_t fb,
			   uint32_t next);

static int same_opnd(const struct ir_opnd *x, const struct ir_opnd *y)
{
	return x->kind == y->kind && (x->kind == IRO_REG ? x->reg == y->reg : x->imm == y->imm);
}

/* `check_add a, k` right before `%d = add a, k` (and check_sub before sub)
 * with k an immediate (docs/avr.md §6.4): the operation is emitted first
 * and its own flags decide the check, so `x = x + 50` is `subi ; brcs ;
 * rcall`, not the sum computed twice. The operation's last flag-setting
 * instruction must cover the whole width: add/adc, sub/sbc, subi/sbci
 * (the immediate negated for an add: no carry out means the sum
 * overflowed), adiw/sbiw, or for signed operands inc/dec. Anything else
 * (inc for an unsigned add) is undone and the check made as usual. */
static int fuse_check(struct cg *g, uint32_t b, uint32_t i)
{
	struct avr *A = g->A;
	const struct ir_block *bl = &g->f->blocks[b];
	const struct ir_insn *c = &bl->ins[i], *x = i + 1 < bl->n ? &bl->ins[i + 1] : NULL;
	if ((c->op != IR_CHECK_ADD && c->op != IR_CHECK_SUB) || !x ||
	    x->op != (c->op == IR_CHECK_ADD ? IR_ADD : IR_SUB) || x->dst == IR_NONE ||
	    (g->absorbed[b] && g->absorbed[b][i + 1]) || x->a[1].kind != IRO_IMM ||
	    x->a[0].kind != IRO_REG ||
	    !same_opnd(&c->a[0], &x->a[0]) || !same_opnd(&c->a[1], &x->a[1]) || !c->ty ||
	    avr_scalar_size(c->ty) != avr_scalar_size(avr_rty(g->f, x->dst)))
		return 0;
	int sgn = is_signed(c->ty);
	uint32_t n = avr_scalar_size(c->ty);
	uint64_t m1 = type_mask(n), k = (uint64_t)x->a[1].imm & m1;
	if (!k)
		return 0;
	struct avr_fn *fn = A->cur;
	uint32_t from = fn->nmi;
	struct ov d = dst_ov(g, x), a = ov_of(g, &x->a[0], d.n), v = ov_of(g, &x->a[1], d.n);
	binop(g, x->op, &d, &a, &v);
	/* The last instruction that sets the flags, and what it computed. */
	int last = -1, ok = fn->nmi > from;
	for (uint32_t m = from; m < fn->nmi && ok; m++) {
		const struct avr_mi *mi = &fn->mi[m];
		if (mi->kind != MI_OP) {
			ok = 0;
			break;
		}
		switch (mi->op) {
		case AVR_MOV: case AVR_MOVW: case AVR_LDI: case AVR_LDD: case AVR_STD:
			break;
		default:
			last = (int)m;
		}
	}
	int bit = sgn ? SR_V : SR_C, trap_set = 1;
	if (ok && last >= 0) {
		int op = fn->mi[last].op, addlike = 0;
		switch (op) {
		case AVR_ADD: case AVR_ADC: case AVR_ADIW: addlike = 1; break;
		case AVR_SUB: case AVR_SBC: case AVR_SUBI: case AVR_SBCI: case AVR_SBIW: addlike = 0; break;
		case AVR_INC: case AVR_DEC: ok = sgn; addlike = op == AVR_INC; break;
		default: ok = 0;
		}
		int negated = addlike != (x->op == IR_ADD);   /* a − (−k) for a + k, or the reverse */
		if (negated && sgn && k == (m1 >> 1) + 1)
			ok = 0;   /* −MIN is MIN: the overflow differs */
		if (negated && !sgn)
			trap_set = 0;   /* no borrow (carry) out of the negated operation: overflow */
	} else {
		ok = 0;
	}
	if (!ok) {
		fn->nmi = from;
		return 0;
	}
	struct cc pass = {(uint8_t)bit, (uint8_t)!trap_set};
	trap_unless(g, pass, c->aux);
	if (!g->absorbed[b])
		g->absorbed[b] = arena_alloc(A->a, bl->n);
	g->absorbed[b][i + 1] = 1;
	return 1;
}

static void gen_insn(struct cg *g, uint32_t b, uint32_t i)
{
	struct avr *A = g->A;
	const struct ir_block *bl = &g->f->blocks[b];
	const struct ir_insn *in = &bl->ins[i];
	uint32_t next = b + 1;
	g->sp = in->sp;
	g->cur_block = b;
	A->src_file = in->sp.file + 1;
	A->src_pos = in->sp.start + 1;
	uint32_t zh = g->z_holds;
	g->z_holds = 0;
	g->z_prev = g->z_base;
	g->z_base = 0;
	/* The flags of the last compare survive into the cbr after it, and
	 * into the first instruction of a block whose only predecessor ended
	 * in that cbr; anything else forgets them. */
	if (i == 0 && is_cmp(in->op) && g->npred[b] == 1 && g->pred1[b] != b &&
	    g->end_reg[g->pred1[b]]) {
		g->flags_block = g->pred1[b];
		g->flags_reg = g->end_reg[g->pred1[b]];
		g->flags_imm = g->end_imm[g->pred1[b]];
	} else if (in->op != IR_CBR || !g->fused || g->bt[b].on) {
		g->flags_block = UINT32_MAX;
	} else if (g->flags_block == b) {   /* the fused cbr: the flags leave the block */
		g->end_reg[b] = g->flags_reg;
		g->end_imm[b] = g->flags_imm;
	}
	uint32_t am;
	if (in->op == IR_SET_LEN || in->op == IR_MEMCPY || in->op == IR_FILL ||
	    store_hits_mark(g, in) ||
	    (ir_op_flags(in->op) & IR_TERM) || avr_calllike(A, g->f, in, &am))
		close_mark(g);
	struct type *dt = in->dst != IR_NONE ? avr_rty(g->f, in->dst) : NULL;
	switch (in->op) {
	case IR_COPY: {
		struct ov d = dst_ov(g, in), s = ov_of(g, &in->a[0], d.n);
		copy_ov(g, &d, &s);
		break;
	}
	case X_EXTRACT: {
		struct ov d = dst_ov(g, in), s = sub_ov(ov_vreg(g, in->a[0].reg), in->k, d.n);
		copy_ov(g, &d, &s);
		break;
	}
	case X_INSERT: {
		struct ov d = ov_vreg(g, in->dst);
		if (d.kind == OV_IMM)   /* never read */
			break;
		d = sub_ov(d, in->k, in->j);
		struct ov v = ov_of(g, &in->a[in->n - 1], in->j);
		copy_ov(g, &d, &v);
		break;
	}
	case IR_ADD: case IR_SUB: case IR_AND: case IR_OR: case IR_XOR: {
		struct ov d = dst_ov(g, in);
		struct ov a = ov_of(g, &in->a[0], d.n), c = ov_of(g, &in->a[1], d.n);
		/* An immediate on the left of a commutative operation goes right. */
		if (a.kind == OV_IMM && in->op != IR_SUB) {
			struct ov t = a;
			a = c;
			c = t;
		}
		binop(g, in->op, &d, &a, &c);
		break;
	}
	case IR_MUL: case IR_DIV: case IR_REM:
		gen_muldiv(g, in);
		break;
	case IR_SHL: case IR_SHR: {
		struct ov d = dst_ov(g, in), a = ov_of(g, &in->a[0], d.n);
		int left = in->op == IR_SHL, arith = !left && is_signed(dt);
		if (in->a[1].kind == IRO_IMM) {
			shift_imm(g, left, arith, &d, &a, (uint64_t)in->a[1].imm);
		} else {
			struct type *nt = opnd_type(g, &in->a[1], NULL);
			struct ov c = ov_of(g, &in->a[1], avr_scalar_size(nt));
			shift_var(g, left, arith, &d, &a, &c);
		}
		break;
	}
	case IR_NEG: {
		struct ov d = dst_ov(g, in), a = ov_of(g, &in->a[0], d.n);
		for (uint32_t k = 0; k < d.n; k++) {
			int ra = rd(g, &a, k, R_XL);
			mov(A, R_TMP, R_ZERO);
			avr_op(A, k ? AVR_SBC : AVR_SUB, R_TMP, ra, 0);
			wdone(g, &d, k, R_TMP);
		}
		break;
	}
	case IR_NOT: {
		struct ov d = dst_ov(g, in), a = ov_of(g, &in->a[0], d.n);
		if (dt->kind == TY_BOOL) {
			int ra = rd(g, &a, 0, R_XL);
			int r = wd(&d, 0, R_XL);
			ldi(A, R_XH, 1);
			mov(A, r, ra);
			avr_op(A, AVR_EOR, r, R_XH, 0);
			wdone(g, &d, 0, r);
			break;
		}
		for (uint32_t k = 0; k < d.n; k++) {
			int r = wd(&d, k, R_XL);
			mov(A, r, rd(g, &a, k, R_XL));
			avr_op(A, AVR_COM, r, 0, 0);
			wdone(g, &d, k, r);
		}
		break;
	}
	case IR_EQ: case IR_NE: case IR_LT: case IR_LE: case IR_GT: case IR_GE: {
		struct type *t = opnd_type(g, &in->a[0], opnd_type(g, &in->a[1], NULL));
		uint32_t n = t ? avr_scalar_size(t) : 1;
		struct ov a = ov_of(g, &in->a[0], n), c = ov_of(g, &in->a[1], n);
		struct cc cc = compare(g, in->op, t, a, c);
		const struct ir_insn *nx = i + 1 < bl->n ? &bl->ins[i + 1] : NULL;
		if (nx && nx->op == IR_CBR && nx->a[0].kind == IRO_REG && nx->a[0].reg == in->dst &&
		    g->uses[in->dst] == 1) {
			g->fused = 1;
			g->fbit = cc.bit;
			g->fset = cc.set;
			break;
		}
		struct ov d = dst_ov(g, in);
		set_bool(g, &d, cc);
		break;
	}
	case IR_CAST: {
		struct ov d = dst_ov(g, in);
		struct type *ft = opnd_type(g, &in->a[0], dt);
		struct ov a = ov_of(g, &in->a[0], avr_scalar_size(ft));
		cast_ov(g, &d, &a, ft, dt);
		break;
	}
	case IR_OVF_ADD: case IR_OVF_SUB: {
		struct type *t = opnd_type(g, &in->a[0], opnd_type(g, &in->a[1], NULL));
		uint32_t n = avr_scalar_size(t);
		struct ov a = ov_of(g, &in->a[0], n), c = ov_of(g, &in->a[1], n), d = dst_ov(g, in);
		arith_flags(g, in->op == IR_OVF_ADD ? IR_ADD : IR_SUB, &a, &c, n);
		struct cc cc = {is_signed(t) ? SR_V : SR_C, 1};
		set_bool(g, &d, cc);
		break;
	}
	case IR_OVF_MUL: {
		struct type *t = opnd_type(g, &in->a[0], opnd_type(g, &in->a[1], NULL));
		uint32_t n = t ? avr_scalar_size(t) : 1;
		struct ov d = dst_ov(g, in);
		if (A->avr5 && t && n == 1) {
			struct ov a = ov_of(g, &in->a[0], 1), c = ov_of(g, &in->a[1], 1);
			mul_ovf1_avr5(g, &a, &c, is_signed(t));
			struct cc cc = {SR_Z, 0};
			set_bool(g, &d, cc);
			break;
		}
		uint32_t w;
		int h = helper_of(A, g->f, in, &w);
		struct ov ops[2] = {ov_of(g, &in->a[0], w), ov_of(g, &in->a[1], w)};
		call_helper(g, avr_helper(A, h, w), ops, 2, w, NULL);
		int r = wd(&d, 0, R_XL);
		mov(A, r, R_ZERO);
		avr_rbit(A, AVR_BLD, r, 0);
		wdone(g, &d, 0, r);
		break;
	}
	case IR_ADDR: {
		struct ov d = dst_ov(g, in);
		uint32_t off = g->slot_off[in->k];
		if (d.kind == OV_REG && d.reg >= 16) {
			struct ov y = {OV_REG, 2, R_YL, 0, 0};
			addr_plus(g, &d, &y, off);
		} else {
			avr_op(A, AVR_MOVW, R_XL, R_YL, 0);
			ptr_add(A, R_XL, off);
			from_ptr(g, &d, R_XL);
		}
		break;
	}
	case IR_GLOBAL: {
		struct ov d = dst_ov(g, in);
		uint32_t si = in->glob && in->glob->id < A->nids ? A->static_of_id[in->glob->id]
			: UINT32_MAX;
		if (si == UINT32_MAX)  /* refused at the static (layout_statics) */
			break;
		int r = d.kind == OV_REG && d.reg >= 16 ? d.reg : R_XL;
		avr_ldi_sym(A, r, A->static_sym[si], 0, 0);
		avr_ldi_sym(A, r + 1, A->static_sym[si], 1, 0);
		if (r == R_XL)
			from_ptr(g, &d, R_XL);
		break;
	}
	case IR_FIELD: case IR_PAYLOAD: {
		struct ov d = dst_ov(g, in), p = ov_of(g, &in->a[0], 2);
		struct type *t = pointee(g, &in->a[0]);
		addr_plus(g, &d, &p, t ? field_off(t, in) : 0);
		break;
	}
	case IR_ELEM: {
		struct ov d = dst_ov(g, in);
		const struct ir_insn *nx = i + 1 < bl->n ? &bl->ins[i + 1] : NULL;
		struct type *at = pointee(g, &in->a[0]);
		uint32_t es = at && type_layout(at->a) == 0 ? align_up(at->a->size, at->a->align) : 3;
		if (nx && nx->op == IR_LOAD && nx->space != IRS_IO && nx->a[0].kind == IRO_REG &&
		    nx->a[0].reg == in->dst && g->uses[in->dst] == 1 && log2_exact(es) >= 0) {
			/* The load that follows reads through Z. */
			elem_addr(g, &in->a[0], &in->a[1], R_ZL);
			g->z_holds = in->dst + 1;
			break;
		}
		if (in->a[1].kind == IRO_IMM && at && at->kind == TY_ARRAY && at->sub == ARR_FIXED) {
			/* A constant element of a fixed array: the base plus a constant,
			 * in place when the base dies here (docs/avr.md §5). */
			struct ov p = ov_of(g, &in->a[0], 2);
			addr_plus(g, &d, &p, (uint32_t)((uint64_t)in->a[1].imm * es));
			break;
		}
		elem_addr(g, &in->a[0], &in->a[1], R_XL);
		from_ptr(g, &d, R_XL);
		break;
	}
	case IR_MKSLICE: {
		struct ov d = dst_ov(g, in);
		elem_addr(g, &in->a[0], &in->a[1], R_XL);
		from_ptr(g, &d, R_XL);
		struct ov hi = d, l = ov_of(g, &in->a[1], 2), h = ov_of(g, &in->a[2], 2);
		hi.n = 2;
		if (hi.kind == OV_REG)
			hi.reg += 2;
		else
			hi.off += 2;
		binop(g, IR_SUB, &hi, &h, &l);
		break;
	}
	case IR_LOAD:
		gen_load(g, in, zh && in->a[0].kind == IRO_REG && zh == in->a[0].reg + 1);
		break;
	case IR_STORE:
		gen_store(g, in);
		break;
	case IR_MEMCPY:
		gen_memcpy(g, in);
		break;
	case IR_FILL:
		gen_fill(g, in);
		break;
	case IR_LEN:
		gen_len(g, in);
		break;
	case IR_SET_LEN:
		gen_set_len(g, in);
		break;
	case IR_GET_TAG:
		gen_get_tag(g, in);
		break;
	case IR_SET_TAG:
		gen_set_tag(g, in);
		break;
	case IR_CALL:
		gen_call(g, in);
		break;
	case IR_INTRINSIC:
		gen_intrinsic(g, in);
		break;
	case IR_CHECK_ADD: case IR_CHECK_SUB: case IR_CHECK_MUL: case IR_CHECK_DIV:
	case IR_CHECK_NEG: case IR_CHECK_SHIFT: case IR_CHECK_LT: case IR_CHECK_LE:
		if (!fuse_check(g, b, i))
			gen_check(g, in);
		break;
	case IR_FIELD_RMW:
		gen_field_rmw(g, in);
		break;
	case IR_ISR_ENTER:
		break;
	case IR_BR:
		if (in->succ[0] != next)
			avr_rjmp(A, in->succ[0]);
		break;
	case IR_CBR: {
		struct cc c = {SR_Z, 0};
		if (g->bt[b].on) {
			gen_bit_branch(g, &g->bt[b], in->succ[0], in->succ[1], next);
			break;
		}
		if (g->fused) {
			c.bit = g->fbit;
			c.set = g->fset;
			g->fused = 0;
		} else if (in->a[0].kind == IRO_IMM) {
			uint32_t t = in->succ[in->a[0].imm ? 0 : 1];
			if (t != next)
				avr_rjmp(A, t);
			break;
		} else {
			struct ov cv = ov_of(g, &in->a[0], 1);
			int r = rd(g, &cv, 0, R_XL);
			avr_op(A, AVR_AND, r, r, 0);
		}
		branch2(g, c, in->succ[0], in->succ[1], next);
		break;
	}
	case IR_RET: {
		uint32_t n = A->abi[g->f->mark].ret;
		if (in->n && n) {
			struct pm m[8];
			struct ov v = ov_of(g, &in->a[0], n);
			int k = pm_add(m, 0, &v, n, avr_ret_reg(n));
			pmove(A, m, k);
		}
		if (g->is_main)
			avr_op(A, AVR_RET, 0, 0, 0);
		else
			avr_mi(A, MI_EPI);
		break;
	}
	case IR_ISR_EXIT:
		avr_mi(A, MI_EPI);
		break;
	case IR_TRAP: {
		const struct ir_insn *pv = i ? &bl->ins[i - 1] : NULL;
		if (in->aux == IRT_UNREACHABLE && pv && pv->op == IR_CALL && pv->callee->ret &&
		    pv->callee->ret->kind == TY_NEVER)
			break;
		trap_call(g, in->aux);
		break;
	}
	default: {
		char buf[128];
		snprintf(buf, sizeof buf, "the IR instruction '%s'", ir_op_name(in->op));
		unsupported(g, buf);
		break;
	}
	}
}

/* ---- functions: frames, prologues, epilogues ------------------------------------------ */

/* The registers an instruction writes (for what an ISR saves and a
 * function pushes). */
static uint32_t mi_writes(const struct avr_mi *m)
{
	if (m->kind == MI_LDI_SYM)
		return REGBIT(m->d);
	if (m->kind != MI_OP)
		return 0;
	uint32_t w = 0;
	switch (m->op) {
	case AVR_ADD: case AVR_ADC: case AVR_SUB: case AVR_SBC: case AVR_AND: case AVR_OR:
	case AVR_EOR: case AVR_MOV: case AVR_LDI: case AVR_SUBI: case AVR_SBCI: case AVR_ANDI:
	case AVR_ORI: case AVR_COM: case AVR_NEG: case AVR_SWAP: case AVR_INC: case AVR_DEC:
	case AVR_ASR: case AVR_LSR: case AVR_ROR: case AVR_LDD: case AVR_LDS: case AVR_IN:
	case AVR_POP: case AVR_BLD:
		w = REGBIT(m->d);
		break;
	case AVR_MOVW: case AVR_ADIW: case AVR_SBIW:
		w = REGBIT(m->d) | REGBIT(m->d + 1);
		break;
	case AVR_LD: case AVR_LPMZ:
		w = REGBIT(m->d);
		break;
	case AVR_MUL: case AVR_MULS:
		w = REGBIT(R_TMP) | REGBIT(R_ZERO);
		break;
	default:
		break;
	}
	if ((m->op == AVR_LD || m->op == AVR_ST) && m->mode)
		w |= REGBIT(m->ptr) | REGBIT(m->ptr + 1);
	if (m->op == AVR_LPMZ && m->mode)
		w |= REGBIT(R_ZL) | REGBIT(R_ZH);
	return w;
}

#define IO_SPL 0x5D
#define IO_SPH 0x5E
#define IO_SREG 0x5F

/* Does the instruction change SREG (for what an ISR must save)? */
static int mi_flags(const struct avr_mi *m)
{
	if (m->kind == MI_RCALL)
		return 1;
	if (m->kind != MI_OP)
		return 0;
	switch (m->op) {
	case AVR_CPC: case AVR_SBC: case AVR_ADD: case AVR_CP: case AVR_SUB: case AVR_ADC:
	case AVR_AND: case AVR_EOR: case AVR_OR: case AVR_CPI: case AVR_SBCI: case AVR_SUBI:
	case AVR_ORI: case AVR_ANDI: case AVR_COM: case AVR_NEG: case AVR_INC: case AVR_ASR:
	case AVR_LSR: case AVR_ROR: case AVR_DEC: case AVR_ADIW: case AVR_SBIW: case AVR_BSET:
	case AVR_BCLR: case AVR_BST: case AVR_MUL: case AVR_MULS: case AVR_MULSU:
	case AVR_FMUL: case AVR_FMULS: case AVR_FMULSU:
		return 1;
	default:
		return 0;
	}
}

/* Does the instruction read r1, the register that holds zero? */
static int mi_reads_zero(const struct avr_mi *m)
{
	if (m->kind == MI_RCALL)
		return 1;
	if (m->kind != MI_OP)
		return 0;
	switch (m->op) {
	case AVR_CPC: case AVR_SBC: case AVR_ADD: case AVR_CPSE: case AVR_CP: case AVR_SUB:
	case AVR_ADC: case AVR_AND: case AVR_OR: case AVR_MOV: case AVR_MOVW:
		return m->r == R_ZERO || (m->op != AVR_MOV && m->op != AVR_MOVW && m->d == R_ZERO);
	case AVR_EOR:
		return m->r == R_ZERO && m->d != R_ZERO;
	case AVR_LDI: case AVR_LDS: case AVR_LDD: case AVR_LD: case AVR_IN: case AVR_POP:
	case AVR_LPMZ: case AVR_MULS:
		return 0;
	case AVR_MUL:
		return m->d == R_ZERO || m->r == R_ZERO;
	default:
		return m->d == R_ZERO;
	}
}

/* Y -= c (sub) or Y += c. */
static void y_adjust(struct avr *A, uint32_t c, int sub)
{
	if (c <= 63) {
		avr_op(A, sub ? AVR_SBIW : AVR_ADIW, R_YL, 0, (int)c);
		return;
	}
	uint32_t v = sub ? c : (0x10000 - c) & 0xFFFF;
	avr_op(A, AVR_SUBI, R_YL, 0, (int)(v & 0xFF));
	avr_op(A, AVR_SBCI, R_YH, 0, (int)(v >> 8));
}

/* SP <- Y; in an ISR interrupts are already off. */
static void sp_from_y(struct avr *A, int isr)
{
	if (isr) {
		avr_out(A, IO_SPH, R_YH);
		avr_out(A, IO_SPL, R_YL);
		return;
	}
	avr_in(A, R_TMP, IO_SREG);
	avr_sreg(A, AVR_BCLR, SR_I);
	avr_out(A, IO_SPH, R_YH);
	avr_out(A, IO_SREG, R_TMP);
	avr_out(A, IO_SPL, R_YL);
}

/* Prepends the prologue to the body in g->fn and expands each MI_EPI. */
static void finish_func(struct cg *g)
{
	struct avr *A = g->A;
	struct avr_fn *fn = g->fn;
	A->src_file = g->f->sp.file + 1;   /* the epilogue is its function's */
	A->src_pos = g->f->sp.start + 1;
	uint32_t written = 0;
	for (uint32_t i = 0; i < fn->nmi; i++)
		written |= mi_writes(&fn->mi[i]);
	fn->locals = g->frame;
	fn->spill = g->ra.spill;
	if (g->is_main) {
		fn->pushed = 0;
		fn->ret_addr = A->main_never ? 0 : 2;
		return;
	}
	uint32_t save;
	int frame = g->frame > 0 || g->stack_params;
	/* An ISR saves what its body uses and nothing more (docs/avr.md §5):
	 * the registers it writes (every call-used one when it calls), SREG
	 * when something in it changes a flag, and r1, cleared, when it reads
	 * r1 as zero (an interrupt can land in a copy loop that uses r1). The
	 * register that carries SREG to the stack is one it saves anyway, else
	 * r0. */
	int isr_sreg = 0, isr_zero = 0, sreg_reg = R_TMP;
	if (g->isr) {
		for (uint32_t i = 0; i < fn->nmi; i++) {
			isr_sreg |= mi_flags(&fn->mi[i]);
			isr_zero |= mi_reads_zero(&fn->mi[i]);
		}
		isr_sreg |= g->has_call || frame || isr_zero;
		isr_zero |= g->has_call;
		save = (written | (g->has_call ? MASK_CALL_USED : 0)) &
		       ~(REGBIT(R_ZERO) | REGBIT(R_YL) | REGBIT(R_YH));
		if (isr_sreg) {
			int r = 2;
			while (r < 32 && !(save & REGBIT(r)))
				r++;
			sreg_reg = r < 32 ? r : R_TMP;
			save |= REGBIT(sreg_reg);
		}
	} else {
		save = written & MASK_CALL_SAVED & ~(REGBIT(R_YL) | REGBIT(R_YH));
	}
	struct avr_mi *body = fn->mi;
	uint32_t nbody = fn->nmi;
	fn->mi = NULL;
	fn->nmi = fn->capmi = 0;
	uint32_t pushed = 0;
	if (g->isr && isr_zero) {
		avr_op(A, AVR_PUSH, R_ZERO, 0, 0);
		pushed++;
	}
	for (int r = 0; r < 32; r++)
		if (save & REGBIT(r)) {
			avr_op(A, AVR_PUSH, r, 0, 0);
			pushed++;
			if (g->isr && isr_sreg && r == sreg_reg) {
				avr_in(A, sreg_reg, IO_SREG);
				avr_op(A, AVR_PUSH, sreg_reg, 0, 0);
				pushed++;
			}
		}
	if (g->isr && isr_zero)
		avr_op(A, AVR_EOR, R_ZERO, R_ZERO, 0);
	if (frame) {
		avr_op(A, AVR_PUSH, R_YL, 0, 0);
		avr_op(A, AVR_PUSH, R_YH, 0, 0);
		pushed += 2;
		avr_in(A, R_YL, IO_SPL);
		avr_in(A, R_YH, IO_SPH);
		if (g->frame) {
			y_adjust(A, g->frame, 1);
			sp_from_y(A, g->isr);
		}
	}
	fn->pushed = pushed;
	for (uint32_t i = 0; i < fn->nmi; i++)
		fn->mi[i].pro = 1;   /* the prologue (docs/debug.md §4) */
	uint32_t argoff = (0x10000 - (g->frame + pushed + 3)) & 0xFFFF;
	for (uint32_t i = 0; i < nbody; i++) {
		/* an epilogue is at its return's position, when that is its function's file */
		A->src_pos = body[i].file == A->src_file ? body[i].pos : g->f->sp.start + 1;
		if (body[i].kind != MI_EPI) {
			struct avr_mi *mi = avr_mi(A, body[i].kind);
			*mi = body[i];
			if (mi->argfix)
				mi->k = (uint16_t)(mi->argfix == 1 ? argoff & 0xFF : argoff >> 8);
			continue;
		}
		if (frame) {
			if (g->frame) {
				y_adjust(A, g->frame, 0);
				sp_from_y(A, g->isr);
			}
			avr_op(A, AVR_POP, R_YH, 0, 0);
			avr_op(A, AVR_POP, R_YL, 0, 0);
		}
		for (int r = 32; r-- > 0;)
			if (save & REGBIT(r)) {
				if (g->isr && isr_sreg && r == sreg_reg) {
					avr_op(A, AVR_POP, sreg_reg, 0, 0);
					avr_out(A, IO_SREG, sreg_reg);
				}
				avr_op(A, AVR_POP, r, 0, 0);
			}
		if (g->isr) {
			if (isr_zero)
				avr_op(A, AVR_POP, R_ZERO, 0, 0);
			avr_op(A, AVR_RETI, 0, 0, 0);
		} else {
			avr_op(A, AVR_RET, 0, 0, 0);
		}
	}
}

/* ---- IR loops and their trip counts (docs/avr.md §8) ------------------------------------ */

/* How often the body of the loop with header block h and latch block l
 * runs (how often the header's test passes), when its counter starts at
 * a constant, moves by a constant once a pass (in the header or the
 * latch) and is compared with a constant in the header; else -1. */
static int64_t trip_count(const struct ir_func *f, uint32_t h, uint32_t l)
{
	const struct ir_block *hb = &f->blocks[h];
	const struct ir_insn *t = &hb->ins[hb->n - 1];
	if (t->op != IR_CBR || t->a[0].kind != IRO_REG || t->nsucc != 2)
		return -1;
	const struct ir_insn *c = NULL;
	for (uint32_t i = 0; i + 1 < hb->n; i++)
		if (hb->ins[i].dst == t->a[0].reg)
			c = &hb->ins[i];
	if (!c || !is_cmp(c->op) || c->a[0].kind != IRO_REG || c->a[1].kind != IRO_IMM)
		return -1;
	uint32_t iv = c->a[0].reg;
	struct type *it = avr_rty(f, iv);
	if (!it || it->kind != TY_INT || avr_scalar_size(it) > 4)
		return -1;
	int in_true = t->succ[0] >= h && t->succ[0] <= l;
	int in_false = t->succ[1] >= h && t->succ[1] <= l;
	if (in_true == in_false)
		return -1;
	int64_t start = 0, step = 0;
	int starts = 0, steps = 0, before = 0;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *x = &f->blocks[b].ins[i];
			if (x->dst != iv)
				continue;
			int inside = b >= h && b <= l;
			/* The step must run once on every pass: in the header or the
			 * latch, which every pass goes through. */
			if (inside && x->op == IR_COPY && x->a[0].kind == IRO_REG && i > 0) {
				/* iv = copy t, t = add iv, k just before it: a step. */
				const struct ir_insn *y = &f->blocks[b].ins[i - 1];
				if (y->dst == x->a[0].reg)
					x = y;
			}
			if (!inside && x->op == IR_COPY && x->a[0].kind == IRO_IMM) {
				start = x->a[0].imm;
				starts++;
			} else if ((b == h || b == l) && (x->op == IR_ADD || x->op == IR_SUB) &&
				   x->a[0].kind == IRO_REG && x->a[0].reg == iv && x->a[1].kind == IRO_IMM &&
				   x->a[1].imm) {
				step = x->op == IR_ADD ? x->a[1].imm : -x->a[1].imm;
				steps++;
				before = b == h && x < c;   /* the test sees the stepped value */
			} else {
				return -1;
			}
		}
	if (starts != 1 || steps != 1)
		return -1;
	if (before)
		start += step;
	int64_t k = c->a[1].imm;
	int op = c->op;
	if (!in_true)  /* the loop runs while the comparison is false */
		op = op == IR_LT ? IR_GE : op == IR_GE ? IR_LT : op == IR_LE ? IR_GT
		   : op == IR_GT ? IR_LE : op == IR_EQ ? IR_NE : IR_EQ;
	if (!is_signed(it)) {  /* compare as the unsigned values */
		uint64_t m = type_mask(avr_scalar_size(it));
		start = (int64_t)((uint64_t)start & m);
		k = (int64_t)((uint64_t)k & m);
	}
	int64_t d = k - start;
	switch (op) {
	case IR_LT: return step > 0 ? (d <= 0 ? 0 : (d + step - 1) / step) : -1;
	case IR_LE: return step > 0 ? (d < 0 ? 0 : d / step + 1) : -1;
	case IR_GT: return step < 0 ? (d >= 0 ? 0 : (-d + -step - 1) / -step) : -1;
	case IR_GE: return step < 0 ? (d > 0 ? 0 : -d / -step + 1) : -1;
	case IR_NE: return d % step == 0 && d / step >= 0 ? d / step : -1;
	default: return -1;
	}
}

static void ir_loops(struct cg *g, arena *a)
{
	struct ir_func *f = g->f;
	struct avr_fn *fn = g->fn;
	uint32_t n = 0;
	for (uint32_t b = 0; b < f->nblocks; b++) {
		const struct ir_insn *t = &f->blocks[b].ins[f->blocks[b].n - 1];
		for (uint32_t s = 0; s < t->nsucc; s++)
			n += t->succ[s] <= b;
	}
	if (!n)
		return;
	fn->loops = arena_alloc(a, n * sizeof *fn->loops);
	for (uint32_t b = 0; b < f->nblocks; b++) {
		const struct ir_insn *t = &f->blocks[b].ins[f->blocks[b].n - 1];
		for (uint32_t s = 0; s < t->nsucc; s++) {
			if (t->succ[s] > b)
				continue;
			struct avr_loop *l = &fn->loops[fn->nloops++];
			l->start = t->succ[s];  /* block numbers until avr_link */
			l->end = b;
			l->ir_head = t->succ[s];
			l->trips = trip_count(f, t->succ[s], b);
		}
	}
}

/* Does any instruction of block bl in (from, to) write register r? */
static int written_between(const struct ir_block *bl, uint32_t from, uint32_t to, uint32_t r)
{
	for (uint32_t k = from + 1; k < to; k++)
		if (bl->ins[k].dst == r)
			return 1;
	return 0;
}

static int has_effect(const struct ir_insn *in)
{
	switch (in->op) {
	case IR_STORE: case IR_MEMCPY: case IR_FILL: case IR_SET_LEN: case IR_SET_TAG:
	case IR_CALL: case IR_INTRINSIC: case IR_FIELD_RMW: case IR_LOAD:
		return 1;
	default:
		return (ir_op_flags(in->op) & (IR_CHECK | IR_TERM)) != 0;
	}
}

static int def_in_block(const struct ir_block *bl, uint32_t before, uint32_t r)
{
	for (uint32_t k = before; k-- > 0;)
		if (bl->ins[k].dst == r)
			return (int)k;
	return -1;
}

/* Is in a load or store of a scalar of at most two bytes through its
 * first operand, in RAM? */
static int small_ram_access(struct cg *g, const struct ir_insn *in)
{
	if (in->op == IR_INTRINSIC && in->a[0].kind == IRO_REG &&
	    (in->aux == IRI_ATOMIC_LOAD || in->aux == IRI_ATOMIC_STORE || in->aux == IRI_ATOMIC_ADD ||
	     in->aux == IRI_ATOMIC_SUB || in->aux == IRI_ATOMIC_SWAP || in->aux == IRI_ATOMIC_OR ||
	     in->aux == IRI_ATOMIC_AND))
		return 1;   /* an atomic on a static: lds/sts (docs/avr.md §6.5) */
	if ((in->op != IR_LOAD && in->op != IR_STORE) || in->space != IRS_RAM ||
	    in->a[0].kind != IRO_REG)
		return 0;
	struct type *t = in->k && in->ty ? in->ty : pointee(g, &in->a[0]);   /* displaced: its scalar */
	uint32_t n = t ? avr_scalar_size(t) : 0;
	return n >= 1 && n <= 2;
}

/* Addresses of RAM statics (docs/avr.md §6.2): a register written once,
 * by `global` of a RAM static or `field` of such an address, read only
 * by loads and stores of at most two bytes and by such fields, holds a
 * constant address: those accesses are lds/sts, and the global and
 * field emit nothing. */
static uint64_t in_imm(struct ir_opnd o)
{
	return (uint64_t)o.imm;
}

static void find_abs(struct cg *g, arena *tmp)
{
	struct ir_func *f = g->f;
	struct avr *A = g->A;
	uint32_t nr = f->nregs;
	g->abs_addr = arena_alloc(tmp, (nr ? nr : 1) * sizeof *g->abs_addr);
	if (!nr)
		return;
	uint32_t *defs = arena_alloc(tmp, nr * sizeof *defs);
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++)
			if (f->blocks[b].ins[i].dst < nr)
				defs[f->blocks[b].ins[i].dst]++;
	for (int pass = 0; pass < 2; pass++)
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *x = &f->blocks[b].ins[i];
				if (x->dst >= nr || defs[x->dst] != 1 || g->abs_addr[x->dst])
					continue;
				if (x->op == IR_GLOBAL && x->glob && x->glob->id < A->nids &&
				    A->static_of_id[x->glob->id] != UINT32_MAX) {
					const struct avr_static *st =
						&A->img->statics[A->static_of_id[x->glob->id]];
					if (st->space == IRS_RAM)
						g->abs_addr[x->dst] = st->addr + 1;
				} else if (x->op == IR_FIELD && x->a[0].kind == IRO_REG &&
					   g->abs_addr[x->a[0].reg]) {
					struct type *t = pointee(g, &x->a[0]);
					if (t)
						g->abs_addr[x->dst] = g->abs_addr[x->a[0].reg] + field_off(t, x);
				} else if (x->op == IR_ELEM && x->a[0].kind == IRO_REG &&
					   x->a[1].kind == IRO_IMM && g->abs_addr[x->a[0].reg]) {
					struct type *t = pointee(g, &x->a[0]);   /* a task's slot, @G.slots[k] */
					if (t && t->kind == TY_ARRAY && t->sub == ARR_FIXED &&
					    type_layout(t->a) == 0)
						g->abs_addr[x->dst] = g->abs_addr[x->a[0].reg] +
							(uint32_t)in_imm(x->a[1]) * align_up(t->a->size, t->a->align);
				}
			}
	/* Every use must be such an access, or a field that is one. */
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *x = &f->blocks[b].ins[i];
				if (x->sret != IR_NONE && x->sret < nr && g->abs_addr[x->sret]) {
					g->abs_addr[x->sret] = 0;
					changed = 1;
				}
				for (uint32_t k = 0; k < x->n; k++) {
					if (x->a[k].kind != IRO_REG || !g->abs_addr[x->a[k].reg])
						continue;
					int ok = k == 0 && (small_ram_access(g, x) ||
							    ((x->op == IR_FIELD || x->op == IR_ELEM) &&
							     g->abs_addr[x->dst]));
					if (!ok) {
						g->abs_addr[x->a[k].reg] = 0;
						changed = 1;
					}
				}
			}
	}
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *x = &f->blocks[b].ins[i];
			if ((x->op == IR_GLOBAL || x->op == IR_FIELD || x->op == IR_ELEM) && x->dst < nr &&
			    g->abs_addr[x->dst]) {
				if (!g->absorbed[b])
					g->absorbed[b] = arena_alloc(tmp, f->blocks[b].n);
				g->absorbed[b][i] = 1;
			}
		}
}

/* Finds the bit tests of docs/avr.md §6.1: a cbr on `eq|ne (and x, 1 <<
 * b), 0` (x possibly `shr y, k` of an unsigned y, or `load.io R` of a
 * register sbic reaches), each value read once, in one block. */
static void find_bit_tests(struct cg *g, arena *tmp)
{
	struct ir_func *f = g->f;
	g->bt = arena_alloc(tmp, (f->nblocks ? f->nblocks : 1) * sizeof *g->bt);
	g->absorbed = arena_alloc(tmp, (f->nblocks ? f->nblocks : 1) * sizeof *g->absorbed);
	g->cast_src = arena_alloc(tmp, (f->nregs ? f->nregs : 1) * sizeof *g->cast_src);
	for (uint32_t b = 0; b < f->nblocks; b++) {
		const struct ir_block *bl = &f->blocks[b];
		/* A cast of a byte to the index of the elem right after it. */
		for (uint32_t i = 0; i + 1 < bl->n; i++) {
			const struct ir_insn *c = &bl->ins[i], *e = &bl->ins[i + 1];
			if (c->op != IR_CAST || c->a[0].kind != IRO_REG || e->op != IR_ELEM ||
			    e->a[1].kind != IRO_REG || e->a[1].reg != c->dst || g->uses[c->dst] != 1 ||
			    (e->a[0].kind == IRO_REG && e->a[0].reg == c->dst))
				continue;
			struct type *ft = avr_rty(f, c->a[0].reg);
			if (!ft || ft->kind != TY_INT || is_signed(ft) || avr_scalar_size(ft) != 1)
				continue;
			if (!g->absorbed[b])
				g->absorbed[b] = arena_alloc(tmp, bl->n);
			g->absorbed[b][i] = 1;
			g->cast_src[c->dst] = c->a[0].reg + 1;
		}
	}
	find_abs(g, tmp);
	for (uint32_t b = 0; b < f->nblocks; b++) {
		const struct ir_block *bl = &f->blocks[b];
		uint32_t n = bl->n;
		if (n < 3)
			continue;
		const struct ir_insn *t = &bl->ins[n - 1], *c = &bl->ins[n - 2];
		if (t->op != IR_CBR || t->a[0].kind != IRO_REG || c->dst != t->a[0].reg ||
		    (c->op != IR_EQ && c->op != IR_NE) || g->uses[c->dst] != 1)
			continue;
		int zi = c->a[1].kind == IRO_IMM ? 1 : 0;
		if (c->a[zi].kind != IRO_IMM || c->a[1 - zi].kind != IRO_REG)
			continue;
		uint64_t cimm = (uint64_t)c->a[zi].imm;   /* 0, or the mask: `R.f == 1` */
		uint32_t tr = c->a[1 - zi].reg;
		int ja = def_in_block(bl, n - 2, tr);
		if (ja < 0 || g->uses[tr] != 1)
			continue;
		const struct ir_insn *an = &bl->ins[ja];
		if (an->op != IR_AND)
			continue;
		int mi = an->a[1].kind == IRO_IMM ? 1 : 0;
		if (an->a[mi].kind != IRO_IMM || an->a[1 - mi].kind != IRO_REG)
			continue;
		uint32_t w = avr_scalar_size(avr_rty(f, tr));
		uint64_t mval = (uint64_t)an->a[mi].imm & type_mask(w);
		int bit = log2_exact(mval);
		uint32_t src = an->a[1 - mi].reg;
		if (bit < 0 || written_between(bl, (uint32_t)ja, n - 2, src) ||
		    (cimm != 0 && (cimm & type_mask(w)) != mval))
			continue;
		uint8_t *ab = g->absorbed[b] ? g->absorbed[b] : arena_alloc(tmp, n);
		ab[n - 2] = ab[ja] = 1;
		int js = def_in_block(bl, (uint32_t)ja, src);
		if (js >= 0 && g->uses[src] == 1 && bl->ins[js].op == IR_SHR &&
		    bl->ins[js].a[1].kind == IRO_IMM && bl->ins[js].a[0].kind == IRO_REG &&
		    !is_signed(avr_rty(f, src)) &&
		    (uint64_t)bit + (uint64_t)bl->ins[js].a[1].imm < 8 * w &&
		    !written_between(bl, (uint32_t)js, n - 2, bl->ins[js].a[0].reg)) {
			bit += (int)bl->ins[js].a[1].imm;
			src = bl->ins[js].a[0].reg;
			ab[js] = 1;
		} else {
			js = ja;
		}
		struct bt *x = &g->bt[b];
		x->bit = (uint8_t)(bit % 8);
		x->val = cimm ? c->op == IR_EQ : c->op == IR_NE;
		x->vreg = src;
		x->byte = (uint32_t)bit / 8;
		x->on = 2;
		int jl = def_in_block(bl, (uint32_t)js, src);
		if (jl >= 0 && g->uses[src] == 1 && bl->ins[jl].op == IR_LOAD &&
		    bl->ins[jl].space == IRS_IO && bl->ins[jl].a[0].kind == IRO_IMM) {
			uint32_t io = (uint32_t)bl->ins[jl].a[0].imm + x->byte;
			int clean = io >= g->A->m->io_base && io < g->A->m->io_bit_end;
			for (uint32_t k = (uint32_t)jl + 1; clean && k < n - 1; k++)
				clean = ab[k] || !has_effect(&bl->ins[k]);
			if (clean) {
				x->on = 1;
				x->io = (uint16_t)io;
				ab[jl] = 1;
			}
		}
		g->absorbed[b] = ab;
	}
}

/* Slots after their last use (docs/avr.md §9): per slot whose address
 * stays in registers (never stored, so every access goes through a
 * register derived from `addr` by copy, field, elem, payload, mkslice or a
 * call that takes one and returns a reference), the instruction of each
 * block from which no access is reachable any more (n: none, 0: the whole
 * block), or NULL for a slot it cannot say this of. */
static uint32_t **dead_slots(struct cg *g, arena *tmp)
{
	struct ir_func *f = g->f;
	uint32_t ns = f->nslots, nb = f->nblocks, nr = f->nregs;
	if (!ns || !nb)
		return NULL;
	uint32_t **dead = arena_alloc(tmp, ns * sizeof *dead);
	uint8_t *der = arena_alloc(tmp, nr ? nr : 1);
	uint8_t *live = arena_alloc(tmp, nb);
	uint32_t *last = arena_alloc(tmp, nb * sizeof *last);
	for (uint32_t s = 0; s < ns; s++) {
		memset(der, 0, nr);
		int escapes = 0;
		for (int changed = 1; changed && !escapes;) {
			changed = 0;
			for (uint32_t b = 0; b < nb; b++)
				for (uint32_t i = 0; i < f->blocks[b].n; i++) {
					const struct ir_insn *x = &f->blocks[b].ins[i];
					int from = x->op == IR_ADDR && x->k == s;
					for (uint32_t k = 0; k < x->n && !from; k++) {
						if (x->a[k].kind != IRO_REG || !der[x->a[k].reg])
							continue;
						switch (x->op) {
						case IR_COPY: case IR_FIELD: case IR_ELEM: case IR_PAYLOAD:
						case IR_MKSLICE:
							from = k == 0;
							break;
						case IR_CALL: {
							struct type *rt = x->dst != IR_NONE ? avr_rty(f, x->dst) : NULL;
							from = rt && rt->kind == TY_REF;
							/* an aggregate result in registers may hold it */
							escapes |= rt && !ir_is_scalar(rt);
							break;
						}
						case IR_STORE:
							escapes |= k == 1;
							break;
						case X_INSERT:   /* into an aggregate held in registers */
							escapes |= k == x->n - 1;
							break;
						default:
							break;
						}
					}
					if (from && x->dst != IR_NONE && !der[x->dst]) {
						der[x->dst] = 1;
						changed = 1;
					}
				}
		}
		if (escapes)
			continue;
		/* The blocks with an access, and the last one in each. */
		for (uint32_t b = 0; b < nb; b++) {
			last[b] = UINT32_MAX;
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *x = &f->blocks[b].ins[i];
				int use = x->op == IR_ADDR && x->k == s;
				for (uint32_t k = 0; k < x->n && !use; k++)
					use = x->a[k].kind == IRO_REG && der[x->a[k].reg];
				use |= x->sret != IR_NONE && der[x->sret];
				if (use)
					last[b] = i;
			}
			live[b] = last[b] != UINT32_MAX;
		}
		/* live[b]: an access is reachable from b's start (backwards). */
		for (int changed = 1; changed;) {
			changed = 0;
			for (uint32_t b = nb; b-- > 0;) {
				if (live[b])
					continue;
				const struct ir_insn *t = &f->blocks[b].ins[f->blocks[b].n - 1];
				for (uint32_t k = 0; k < t->nsucc && !live[b]; k++)
					live[b] = live[t->succ[k]];
				changed |= live[b];
			}
		}
		dead[s] = arena_alloc(tmp, nb * sizeof **dead);
		for (uint32_t b = 0; b < nb; b++) {
			const struct ir_insn *t = &f->blocks[b].ins[f->blocks[b].n - 1];
			int after = 0;
			for (uint32_t k = 0; k < t->nsucc; k++)
				after |= live[t->succ[k]];
			if (after)
				dead[s][b] = f->blocks[b].n;
			else
				dead[s][b] = last[b] == UINT32_MAX ? 0 : last[b] + 1;
		}
	}
	return dead;
}

/* The cbr of a bit test: a skip instruction and rjmp (docs/avr.md §6.1). */
static void gen_bit_branch(struct cg *g, const struct bt *x, uint32_t t, uint32_t fb, uint32_t next)
{
	struct avr *A = g->A;
	/* "skip if the bit is s; rjmp J": J runs when the bit is not s. */
	uint32_t j = t == next ? fb : t;
	int s = t == next ? x->val : !x->val;
	if (x->on == 1) {
		avr_bit(A, s ? AVR_SBIS : AVR_SBIC, x->io, x->bit);
	} else {
		struct ov v = ov_vreg(g, x->vreg);
		int r = rd(g, &v, x->byte, R_XL);
		avr_rbit(A, s ? AVR_SBRS : AVR_SBRC, r, x->bit);
	}
	avr_rjmp(A, j);
	if (t != next && fb != next)
		avr_rjmp(A, fb);
}

/* Fields reached with a displacement (docs/avr.md §6.2): `field p, k`
 * whose result is read only as the address of RAM loads and stores of
 * scalars within ldd/std's reach (k + size <= 64), with p written once:
 * those accesses read p with displacement k (`ldd r, Z+k`), and the field
 * goes. The rewrite is made on a copy of f's blocks (the IR stays as the
 * passes left it); a load or store keeps 1 + its displacement in k. */
static struct ir_func *disp_fields(struct cg *g, struct ir_func *f, arena *tmp)
{
	uint32_t nr = f->nregs;
	if (!nr)
		return f;
	uint32_t *defs = arena_alloc(tmp, nr * sizeof *defs);
	uint32_t *base = arena_alloc(tmp, nr * sizeof *base);   /* 1 + p */
	uint32_t *off = arena_alloc(tmp, nr * sizeof *off);
	uint8_t *glob = arena_alloc(tmp, nr);   /* written by global: lds/sts reach it */
	for (uint32_t r = 0; r < f->nparams; r++)
		defs[r]++;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++)
			if (f->blocks[b].ins[i].dst < nr) {
				defs[f->blocks[b].ins[i].dst]++;
				glob[f->blocks[b].ins[i].dst] |= f->blocks[b].ins[i].op == IR_GLOBAL;
			}
	int any = 0;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *x = &f->blocks[b].ins[i];
			if (x->op != IR_FIELD || x->dst >= nr || defs[x->dst] != 1 ||
			    x->a[0].kind != IRO_REG || defs[x->a[0].reg] != 1 || glob[x->a[0].reg])
				continue;
			struct type *rt = avr_rty(f, x->a[0].reg);
			struct type *t = pointee(g, &x->a[0]);
			if (!rt || rt->kind != TY_REF || !t || ref_space(rt) != IRS_RAM)
				continue;
			base[x->dst] = x->a[0].reg + 1;
			off[x->dst] = field_off(t, x);
			any = 1;
		}
	if (!any)
		return f;
	/* Every use: the address of a RAM load or store in reach. */
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *x = &f->blocks[b].ins[i];
			if (x->sret != IR_NONE && x->sret < nr)
				base[x->sret] = 0;
			for (uint32_t k = 0; k < x->n; k++) {
				uint32_t r = x->a[k].kind == IRO_REG ? x->a[k].reg : IR_NONE;
				if (r >= nr || !base[r])
					continue;
				uint32_t n = 0;
				if (k == 0 && (x->op == IR_LOAD || x->op == IR_STORE) && x->space == IRS_RAM) {
					struct type *pt = pointee(g, &x->a[0]);
					n = pt ? avr_scalar_size(pt) : 0;
				}
				if (!n || n > 8 || off[r] + n > 64)
					base[r] = 0;
			}
		}
	struct ir_func *c = arena_alloc(tmp, sizeof *c);
	*c = *f;
	c->blocks = arena_alloc(tmp, (f->nblocks ? f->nblocks : 1) * sizeof *c->blocks);
	for (uint32_t b = 0; b < f->nblocks; b++) {
		const struct ir_block *src = &f->blocks[b];
		struct ir_block *dst = &c->blocks[b];
		dst->ins = arena_alloc(tmp, (src->n ? src->n : 1) * sizeof *dst->ins);
		dst->n = dst->cap = 0;
		for (uint32_t i = 0; i < src->n; i++) {
			struct ir_insn x = src->ins[i];
			if (x.op == IR_FIELD && x.dst < nr && base[x.dst])
				continue;
			if ((x.op == IR_LOAD || x.op == IR_STORE) && x.a[0].kind == IRO_REG &&
			    x.a[0].reg < nr && base[x.a[0].reg]) {
				struct ir_opnd *o = arena_alloc(tmp, x.n * sizeof *o);
				memcpy(o, x.a, x.n * sizeof *o);
				x.k = off[o[0].reg] + 1;
				x.ty = pointee(g, &o[0]);   /* the scalar's type, for an immediate's size */
				o[0].reg = base[o[0].reg] - 1;
				x.a = o;
			}
			dst->ins[dst->n++] = x;
		}
	}
	return c;
}

/* ---- aggregates by value (docs/avr.md §5) ------------------------------------------------ */

/* An aggregate the function holds whole: its result when that comes back
 * in registers, a parameter passed by value in registers, or a slot of
 * at most 8 bytes. Promoted, it lives in one register run (`blob`) and
 * its fields are bytes of it; otherwise it lives in memory: the result
 * and a parameter get a slot of their own (`mem`), a slot stays one. */
enum { HM_SRET, HM_PARAM, HM_SLOT };
struct home {
	struct type *t;
	uint32_t size;
	uint8_t kind, bad, promote, used;
	uint32_t idx;          /* the parameter or the slot */
	uint32_t blob;         /* promoted: its register */
	uint32_t mem;          /* in memory, result or parameter: its new slot */
	uint32_t ptr;          /* a parameter in memory: the register of its address */
};

/* The copy being built. */
struct xb {
	arena *a;
	struct ir_func *c;
	struct ir_block *bl;
};

static uint32_t x_reg(struct xb *x, struct type *t)
{
	struct ir_func *c = x->c;
	if (c->nregs == c->capregs) {
		uint32_t cap = c->capregs ? c->capregs * 2 : 16;
		struct ir_reg *n = arena_alloc(x->a, cap * sizeof *n);
		memcpy(n, c->regs, c->nregs * sizeof *n);
		c->regs = n;
		c->capregs = cap;
	}
	c->regs[c->nregs].ty = t;
	c->regs[c->nregs].name = NULL;
	return c->nregs++;
}

static void x_emit(struct xb *x, const struct ir_insn *in)
{
	struct ir_block *b = x->bl;
	if (b->n == b->cap) {
		uint32_t cap = b->cap ? b->cap * 2 : 8;
		struct ir_insn *n = arena_alloc(x->a, cap * sizeof *n);
		if (b->n)
			memcpy(n, b->ins, b->n * sizeof *n);
		b->ins = n;
		b->cap = cap;
	}
	b->ins[b->n++] = *in;
}

static struct ir_opnd *x_ops(struct xb *x, uint32_t n)
{
	return arena_alloc(x->a, (n ? n : 1) * sizeof(struct ir_opnd));
}

static struct ir_opnd x_r(uint32_t r)
{
	struct ir_opnd o = {IRO_REG, r, 0};
	return o;
}

/* %d = (a whole value of d's type) loaded from p, or stored to p. */
static void x_load(struct xb *x, uint32_t d, uint32_t p, span sp)
{
	struct ir_insn in;
	memset(&in, 0, sizeof in);
	in.op = IR_LOAD;
	in.space = (uint8_t)ref_space(x->c->regs[p].ty);
	in.dst = d;
	in.a = x_ops(x, 1);
	in.a[0] = x_r(p);
	in.n = 1;
	in.sret = IR_NONE;
	in.sp = sp;
	x_emit(x, &in);
}

static void x_store(struct xb *x, uint32_t p, uint32_t v, span sp)
{
	struct ir_insn in;
	memset(&in, 0, sizeof in);
	in.op = IR_STORE;
	in.space = IRS_RAM;
	in.dst = IR_NONE;
	in.a = x_ops(x, 2);
	in.a[0] = x_r(p);
	in.a[1] = x_r(v);
	in.n = 2;
	in.sret = IR_NONE;
	in.sp = sp;
	x_emit(x, &in);
}

/* %d = bytes k.. of blob; bytes k..k+n of blob <- v (reading the other
 * bytes only when the blob may hold a value already). */
static void x_extract(struct xb *x, uint32_t d, uint32_t blob, uint32_t k, span sp)
{
	struct ir_insn in;
	memset(&in, 0, sizeof in);
	in.op = X_EXTRACT;
	in.dst = d;
	in.a = x_ops(x, 1);
	in.a[0] = x_r(blob);
	in.n = 1;
	in.k = k;
	in.sret = IR_NONE;
	in.sp = sp;
	x_emit(x, &in);
}

static void x_insert(struct xb *x, uint32_t blob, int live, uint32_t k, uint32_t n,
		     struct ir_opnd v, struct type *vt, span sp)
{
	struct ir_insn in;
	memset(&in, 0, sizeof in);
	in.op = X_INSERT;
	in.dst = blob;
	in.n = live ? 2 : 1;
	in.a = x_ops(x, in.n);
	if (live)
		in.a[0] = x_r(blob);
	in.a[in.n - 1] = v;
	in.k = k;
	in.j = n;
	in.ty = vt;
	in.sret = IR_NONE;
	in.sp = sp;
	x_emit(x, &in);
}

/* Does x write (part of) home h, given each register's home? */
static int writes_home(const struct ir_insn *x, const uint32_t *hom, uint32_t nr, uint32_t h)
{
	uint32_t r = IR_NONE;
	if ((x->op == IR_STORE || x->op == IR_SET_TAG || x->op == IR_MEMCPY) && x->n &&
	    x->a[0].kind == IRO_REG)
		r = x->a[0].reg;
	else if (x->op == IR_CALL)
		r = x->sret;
	return r < nr && hom[r] == h + 1;
}

/* The convention for aggregates (docs/avr.md §5), made explicit on a
 * copy of f before register allocation: results of 1..8 bytes come back
 * in registers, aggregate arguments go by value. The IR passes both by
 * address (docs/ir.md §2); here a call's in-place destination becomes
 * the call's result, stored to memory after it unless it is promoted; a
 * byval argument is loaded whole before the call unless it is promoted;
 * the callee keeps a parameter or its result in registers when it only
 * reads and writes fields of it (promoted), else in a slot of its own
 * that the entry fills or the return reads. Slots of at most 8 bytes that
 * are only accessed that way are promoted too, so `let r = f()` followed
 * by `r.is_err()` never touches memory. */
static struct ir_func *agg_regs(struct cg *g, struct ir_func *f, arena *tmp)
{
	struct avr *A = g->A;
	const struct avr_abi *ab = &A->abi[f->mark];
	uint32_t nr = f->nregs, nb = f->nblocks;
	if (!nb)
		return f;
	int need = ab->retagg;
	for (uint32_t j = 0; j < ab->np && !need; j++)
		need = f->byval && f->byval[j] && ab->size[j] && ab->base[j] && !(f->sret && j == 0);
	uint32_t *defs = arena_alloc(tmp, (nr + 1) * sizeof *defs);
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *x = &f->blocks[b].ins[i];
			if (x->dst < nr)
				defs[x->dst]++;
			if (x->op == IR_CALL) {
				const struct avr_abi *ca = &A->abi[x->callee->mark];
				need |= ca->retagg;
				for (uint32_t k = 0, o = x->callee->sret ? 1 : 0; k < x->n && k + o < ca->np; k++)
					need |= x->callee->byval && x->callee->byval[k + o] && ca->base[k + o] &&
						ca->size[k + o];
			}
			if (x->op == IR_ADDR)
				need = 1;
		}
	if (!need)
		return f;

	/* The homes and their roots. */
	struct home *H = arena_alloc(tmp, (f->nparams + f->nslots + 1) * sizeof *H);
	uint32_t nh = 0;
	uint32_t *hom = arena_alloc(tmp, (nr + 1) * sizeof *hom);    /* 1 + home */
	uint32_t *hoff = arena_alloc(tmp, (nr + 1) * sizeof *hoff);
	uint32_t *slot_home = arena_alloc(tmp, (f->nslots + 1) * sizeof *slot_home);
	if (ab->retagg && f->nparams) {
		H[nh] = (struct home){f->regs[0].ty->a, ab->ret, HM_SRET, defs[0] != 0, 0, 0, 0, 0, 0, 0};
		hom[0] = ++nh;
	}
	for (uint32_t j = 0; j < ab->np; j++) {
		struct type *rt = f->regs[j].ty;
		if (!f->byval || !f->byval[j] || (f->sret && j == 0) || !ab->size[j] || !ab->base[j] ||
		    !rt || rt->kind != TY_REF)
			continue;
		H[nh] = (struct home){rt->a, ab->size[j], HM_PARAM, defs[j] != 0, 0, 0, j, 0, 0, 0};
		hom[j] = ++nh;
	}
	for (uint32_t s = 0; s < f->nslots; s++) {
		struct type *t = f->slots[s].ty;
		if (type_layout(t) != 0 || t->size < 1 || t->size > 8)
			continue;
		H[nh] = (struct home){t, t->size, HM_SLOT, 0, 0, 0, s, 0, 0, 0};
		slot_home[s] = ++nh;
	}
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *x = &f->blocks[b].ins[i];
			if (x->op != IR_ADDR || x->dst >= nr || !slot_home[x->k])
				continue;
			if (defs[x->dst] != 1 || hom[x->dst])
				H[slot_home[x->k] - 1].bad = 1;
			else
				hom[x->dst] = slot_home[x->k];
		}
	/* Addresses derived with constant offsets. */
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t b = 0; b < nb; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *x = &f->blocks[b].ins[i];
				if ((x->op != IR_FIELD && x->op != IR_PAYLOAD && x->op != IR_COPY) ||
				    x->a[0].kind != IRO_REG || x->a[0].reg >= nr || !hom[x->a[0].reg] ||
				    x->dst >= nr || hom[x->dst])
					continue;
				uint32_t r = x->a[0].reg;
				struct type *pt = f->regs[r].ty, *dt = f->regs[x->dst].ty;
				if (defs[x->dst] != 1 || !pt || pt->kind != TY_REF || !dt || dt->kind != TY_REF) {
					H[hom[r] - 1].bad = 1;
					continue;
				}
				hom[x->dst] = hom[r];
				hoff[x->dst] = hoff[r] + (x->op == IR_COPY ? 0 : field_off(pt->a, x));
				changed = 1;
			}
	}
	/* Every use of an address of a home must be one the promotion can
	 * rewrite (docs/avr.md §5), else the home stays in memory. */
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *x = &f->blocks[b].ins[i];
			for (uint32_t k = 0; k <= x->n; k++) {
				uint32_t r = k < x->n ? (x->a[k].kind == IRO_REG ? x->a[k].reg : IR_NONE) : x->sret;
				if (r >= nr || !hom[r])
					continue;
				struct home *h = &H[hom[r] - 1];
				h->used = 1;
				uint32_t o = hoff[r];
				struct type *pt = f->regs[r].ty, *t = pt && pt->kind == TY_REF ? pt->a : NULL;
				int ok = 0;
				if (k == x->n) {   /* the in-place destination of a call */
					const struct avr_abi *ca = x->op == IR_CALL ? &A->abi[x->callee->mark] : NULL;
					ok = ca && ca->retagg && o == 0 && ca->ret == h->size;
				} else if (!t) {
					ok = 0;
				} else {
					switch (x->op) {
					case IR_FIELD: case IR_PAYLOAD: case IR_COPY:
						ok = k == 0 && x->dst < nr && hom[x->dst] == hom[r];
						break;
					case IR_LOAD: case IR_STORE: {
						uint32_t n = avr_scalar_size(t);
						ok = k == 0 && x->space == IRS_RAM && n >= 1 && o + n <= h->size &&
						     (x->op == IR_STORE || (x->dst < nr &&
						      avr_scalar_size(avr_rty(f, x->dst)) == n));
						break;
					}
					case IR_GET_TAG: case IR_SET_TAG: {
						int tagged = t->kind == TY_ENUM || t->kind == TY_OPTION ||
							     t->kind == TY_RESULT;
						uint32_t n = tagged && !is_niche(t) ? tag_size(t) : 0;
						ok = k == 0 && n && o + n <= h->size &&
						     (x->op == IR_SET_TAG || (x->dst < nr &&
						      avr_scalar_size(avr_rty(f, x->dst)) == n));
						break;
					}
					case IR_CALL: {
						const struct avr_abi *ca = &A->abi[x->callee->mark];
						uint32_t pi = k + (x->callee->sret ? 1 : 0);
						ok = pi < ca->np && x->callee->byval && x->callee->byval[pi] &&
						     ca->base[pi] && ca->size[pi] == h->size && o == 0;
						break;
					}
					case IR_MEMCPY: {
						uint32_t m = x->ty && type_layout(x->ty) == 0 ? x->ty->size : 0;
						ok = m >= 1 && o + m <= h->size && (k == 0 || x->space == IRS_RAM);
						break;
					}
					default:
						break;
					}
				}
				if (!ok)
					h->bad = 1;
			}
		}
	int any = 0;
	for (uint32_t h = 0; h < nh; h++) {
		H[h].promote = !H[h].bad && H[h].size >= 1 && H[h].size <= 8 &&
			       (H[h].kind != HM_SLOT || H[h].used);
		any |= H[h].promote || H[h].kind != HM_SLOT;
	}
	int calls = 0;
	for (uint32_t b = 0; b < nb && !calls; b++)
		for (uint32_t i = 0; i < f->blocks[b].n && !calls; i++) {
			const struct ir_insn *x = &f->blocks[b].ins[i];
			if (x->op != IR_CALL)
				continue;
			const struct avr_abi *ca = &A->abi[x->callee->mark];
			calls = ca->retagg;
			for (uint32_t k = 0, o = x->callee->sret ? 1 : 0; k < x->n && k + o < ca->np; k++)
				calls |= x->callee->byval && x->callee->byval[k + o] && ca->base[k + o] &&
					 ca->size[k + o];
		}
	if (!any && !calls)
		return f;

	/* Where a promoted home may hold a value already (a forward "maybe
	 * written" over the blocks): a write before that is the value's
	 * first, and need not keep the other bytes. */
	uint8_t *mdi = arena_alloc(tmp, (size_t)(nh + 1) * nb), *mdo = arena_alloc(tmp, (size_t)(nh + 1) * nb);
	for (uint32_t h = 0; h < nh; h++)
		if (H[h].promote && H[h].kind == HM_PARAM)
			mdi[(size_t)h * nb] = 1;
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t b = 0; b < nb; b++) {
			const struct ir_block *bl = &f->blocks[b];
			const struct ir_insn *t = bl->n ? &bl->ins[bl->n - 1] : NULL;
			for (uint32_t h = 0; h < nh; h++) {
				if (!H[h].promote)
					continue;
				uint8_t cur = mdi[(size_t)h * nb + b];
				for (uint32_t i = 0; i < bl->n && !cur; i++)
					cur = (uint8_t)writes_home(&bl->ins[i], hom, nr, h);
				if (cur != mdo[(size_t)h * nb + b]) {
					mdo[(size_t)h * nb + b] = cur;
					changed = 1;
				}
				for (uint32_t k = 0; t && cur && k < t->nsucc; k++)
					if (!mdi[(size_t)h * nb + t->succ[k]]) {
						mdi[(size_t)h * nb + t->succ[k]] = 1;
						changed = 1;
					}
			}
		}
	}

	/* The copy. */
	struct xb x = {tmp, arena_alloc(tmp, sizeof *x.c), NULL};
	struct ir_func *c = x.c;
	*c = *f;
	c->capregs = nr + 16;
	c->regs = arena_alloc(tmp, c->capregs * sizeof *c->regs);
	if (nr)
		memcpy(c->regs, f->regs, nr * sizeof *c->regs);
	uint32_t *slot_map = arena_alloc(tmp, (f->nslots + 1) * sizeof *slot_map);
	c->slots = arena_alloc(tmp, (f->nslots + nh + 1) * sizeof *c->slots);
	c->nslots = 0;
	for (uint32_t s = 0; s < f->nslots; s++) {
		slot_map[s] = UINT32_MAX;
		if (slot_home[s] && H[slot_home[s] - 1].promote)
			continue;
		slot_map[s] = c->nslots;
		c->slots[c->nslots++] = f->slots[s];
	}
	c->capslots = c->nslots + nh + 1;
	uint32_t *rename = arena_alloc(tmp, (nr + 1) * sizeof *rename);   /* 1 + new register */
	for (uint32_t h = 0; h < nh; h++) {
		struct home *hm = &H[h];
		if (hm->kind == HM_SLOT) {
			if (hm->promote)
				hm->blob = x_reg(&x, hm->t);
			continue;
		}
		if (hm->kind == HM_PARAM) {
			struct type *rt = f->regs[hm->idx].ty;
			c->regs[hm->idx].ty = hm->t;   /* the parameter's register holds its bytes */
			if (hm->promote) {
				hm->blob = hm->idx;
				continue;
			}
			hm->ptr = x_reg(&x, rt);
			rename[hm->idx] = hm->ptr + 1;
		} else if (hm->promote) {
			hm->blob = x_reg(&x, hm->t);
			continue;
		}
		hm->mem = c->nslots;
		struct ir_slot sl;
		memset(&sl, 0, sizeof sl);
		sl.ty = hm->t;
		sl.name = f->regs[hm->idx].name;
		c->slots[c->nslots++] = sl;
	}
	c->blocks = arena_alloc(tmp, nb * sizeof *c->blocks);
	c->capblocks = nb;
	uint8_t *cur = arena_alloc(tmp, nh + 1);
	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_block *src = &f->blocks[b];
		x.bl = &c->blocks[b];
		memset(x.bl, 0, sizeof *x.bl);
		for (uint32_t h = 0; h < nh; h++)
			cur[h] = mdi[(size_t)h * nb + b];
		span sp0 = src->n ? src->ins[0].sp : f->sp;
		if (b == 0)
			for (uint32_t h = 0; h < nh; h++) {
				struct home *hm = &H[h];
				if (hm->promote || hm->kind == HM_SLOT)
					continue;
				uint32_t p = hm->kind == HM_SRET ? 0 : hm->ptr;
				struct ir_insn in;
				memset(&in, 0, sizeof in);
				in.op = IR_ADDR;
				in.dst = p;
				in.k = hm->mem;
				in.sret = IR_NONE;
				in.sp = sp0;
				x_emit(&x, &in);
				if (hm->kind == HM_PARAM && A->pused[f->mark][hm->idx])
					x_store(&x, p, hm->idx, sp0);
			}
		for (uint32_t i = 0; i < src->n; i++) {
			struct ir_insn in = src->ins[i];
			/* Renamed parameter addresses. */
			int ren = in.sret < nr && rename[in.sret];
			for (uint32_t k = 0; k < in.n; k++)
				ren |= in.a[k].kind == IRO_REG && in.a[k].reg < nr && rename[in.a[k].reg];
			if (ren || in.op == IR_CALL) {
				struct ir_opnd *o = x_ops(&x, in.n);
				if (in.n)
					memcpy(o, in.a, in.n * sizeof *o);
				for (uint32_t k = 0; k < in.n; k++)
					if (o[k].kind == IRO_REG && o[k].reg < nr && rename[o[k].reg])
						o[k].reg = rename[o[k].reg] - 1;
				in.a = o;
				if (in.sret < nr && rename[in.sret])
					in.sret = rename[in.sret] - 1;
			}
			if (in.dst < nr && rename[in.dst])
				in.dst = rename[in.dst] - 1;
			/* Home addresses (the original registers: a renamed one is no
			 * promoted home's). */
			const struct ir_insn *o = &src->ins[i];
			uint32_t r0 = o->n && o->a[0].kind == IRO_REG && o->a[0].reg < nr ? o->a[0].reg : IR_NONE;
			struct home *h0 = r0 != IR_NONE && hom[r0] && H[hom[r0] - 1].promote ? &H[hom[r0] - 1] : NULL;
			uint32_t hi0 = h0 ? hom[r0] - 1 : 0;
			switch (in.op) {
			case IR_ADDR:
				if (in.dst < nr && hom[o->dst] && H[hom[o->dst] - 1].promote)
					continue;
				in.k = slot_map[in.k];
				break;
			case IR_FIELD: case IR_PAYLOAD: case IR_COPY:
				if (h0)
					continue;
				break;
			case IR_LOAD: case IR_GET_TAG:
				if (h0) {
					x_extract(&x, in.dst, h0->blob, hoff[r0], in.sp);
					continue;
				}
				break;
			case IR_STORE: case IR_SET_TAG:
				if (h0) {
					struct type *t = f->regs[r0].ty->a;
					struct ir_opnd v = in.op == IR_STORE ? in.a[1] : (struct ir_opnd){IRO_IMM, 0, in.k};
					uint32_t n = in.op == IR_STORE ? avr_scalar_size(t) : tag_size(t);
					x_insert(&x, h0->blob, cur[hi0], hoff[r0], n, v, in.op == IR_STORE ? t : NULL, in.sp);
					cur[hi0] = 1;
					continue;
				}
				break;
			case IR_MEMCPY: {
				uint32_t r1 = o->a[1].kind == IRO_REG && o->a[1].reg < nr ? o->a[1].reg : IR_NONE;
				struct home *h1 = r1 != IR_NONE && hom[r1] && H[hom[r1] - 1].promote ? &H[hom[r1] - 1] : NULL;
				if (!h0 && !h1)
					break;
				uint32_t t = x_reg(&x, in.ty);
				if (h1) {
					x_extract(&x, t, h1->blob, hoff[r1], in.sp);
				} else {
					struct ir_insn ld;
					memset(&ld, 0, sizeof ld);
					ld.op = IR_LOAD;
					ld.space = in.space;
					ld.dst = t;
					ld.a = x_ops(&x, 1);
					ld.a[0] = in.a[1];
					ld.n = 1;
					ld.sret = IR_NONE;
					ld.sp = in.sp;
					x_emit(&x, &ld);
				}
				if (h0) {
					x_insert(&x, h0->blob, cur[hi0], hoff[r0], in.ty->size, x_r(t), NULL, in.sp);
					cur[hi0] = 1;
				} else {
					x_store(&x, in.a[0].reg, t, in.sp);
				}
				continue;
			}
			case IR_CALL: {
				struct ir_func *ce = in.callee;
				const struct avr_abi *ca = &A->abi[ce->mark];
				uint32_t po = ce->sret ? 1 : 0;
				for (uint32_t k = 0; k < in.n && k + po < ca->np; k++) {
					uint32_t pi = k + po;
					if (!ce->byval || !ce->byval[pi] || !ca->size[pi] || !ca->base[pi] ||
					    in.a[k].kind != IRO_REG)
						continue;
					uint32_t r = o->a[k].reg;
					if (r < nr && hom[r] && H[hom[r] - 1].promote) {
						in.a[k] = x_r(H[hom[r] - 1].blob);
					} else if (A->pused[ce->mark][pi]) {
						uint32_t t = x_reg(&x, ce->regs[pi].ty->a);
						x_load(&x, t, in.a[k].reg, in.sp);
						in.a[k] = x_r(t);
					}
				}
				if (ca->retagg && in.sret != IR_NONE) {
					uint32_t s = o->sret;
					if (s < nr && hom[s] && H[hom[s] - 1].promote) {
						in.dst = H[hom[s] - 1].blob;
						cur[hom[s] - 1] = 1;
						in.sret = IR_NONE;
						break;
					}
					uint32_t t = x_reg(&x, ce->ret), p = in.sret;
					in.dst = t;
					in.sret = IR_NONE;
					x_emit(&x, &in);
					x_store(&x, p, t, in.sp);
					continue;
				}
				break;
			}
			case IR_RET:
				if (ab->retagg && f->nparams) {
					struct home *hs = &H[hom[0] - 1];
					uint32_t v = hs->blob;
					if (!hs->promote) {
						v = x_reg(&x, hs->t);
						x_load(&x, v, 0, in.sp);
					}
					in.a = x_ops(&x, 1);
					in.a[0] = x_r(v);
					in.n = 1;
				}
				break;
			default:
				break;
			}
			x_emit(&x, &in);
		}
	}
	return c;
}

/* Is the I/O register at addr one whose value at reset is 0 and which
 * only the program changes: a port's DDRx or PORTx (docs/avr.md §6.2)? */
static int port_reg(struct avr *A, uint16_t addr)
{
	const struct manifest *m = A->m;
	for (uint32_t i = 0; i < m->nregs; i++) {
		const struct mf_reg *r = &m->regs[i];
		if (r->addr != addr || r->size != 1 || !r->name)
			continue;
		const char *n = r->name;
		char port = !strncmp(n, "DDR", 3) ? n[3] : !strncmp(n, "PORT", 4) ? n[4] : 0;
		if (!port || n[(n[0] == 'D' ? 4 : 5)])
			return 0;
		for (uint32_t p = 0; p < m->npins; p++)
			if (m->pins[p].port == (uint8_t)port)
				return 1;
		return 0;
	}
	return 0;
}

/* Port writes in main's first straight-line code that store what the
 * register holds already (docs/avr.md §6.2): main's entry block runs
 * once, right after the startup, so a port register no other function
 * writes still holds its reset value 0 until main changes it. Each write
 * to it with constant bits is followed; one that changes no bit emits
 * nothing (`gpio.pin(PB0).output()`'s `cbi PORTB, 0`). The walk stops at
 * the first instruction that is not a write to an I/O register. */
static void reset_values(struct cg *g, arena *tmp)
{
	struct ir_func *f = g->f;
	struct avr *A = g->A;
	if (!g->is_main || !f->nblocks || g->npred[0] || !A->io_elsewhere)
		return;
	uint32_t end = A->m->io_end;
	uint8_t *val = arena_alloc(tmp, end + 1), *kn = arena_alloc(tmp, end + 1);
	memset(kn, 0xFF, end + 1);   /* every bit known: the reset's 0 */
	const struct ir_block *bl = &f->blocks[0];
	for (uint32_t i = 0; i < bl->n; i++) {
		const struct ir_insn *x = &bl->ins[i];
		if ((x->op != IR_FIELD_RMW && x->op != IR_STORE) || x->space != IRS_IO ||
		    x->a[0].kind != IRO_IMM)
			break;
		uint64_t addr = (uint64_t)x->a[0].imm;
		if (addr >= end || !port_reg(A, (uint16_t)addr) || A->io_elsewhere[addr])
			continue;
		uint32_t keep = x->op == IR_FIELD_RMW ? x->keep & 0xFF : 0;
		uint32_t mask = x->op == IR_FIELD_RMW ? x->mask & 0xFF : 0xFF;
		if (x->a[1].kind != IRO_IMM) {
			kn[addr] = (uint8_t)(kn[addr] & keep);
			continue;
		}
		uint32_t v = x->op == IR_FIELD_RMW ? (uint32_t)(((uint64_t)x->a[1].imm << x->k) & mask)
						   : (uint32_t)x->a[1].imm & 0xFF;
		uint32_t nv = (val[addr] & keep) | v;
		if (!(~keep & 0xFF & ~kn[addr]) && !((nv ^ val[addr]) & ~keep & 0xFF)) {
			if (!g->absorbed[0])
				g->absorbed[0] = arena_alloc(tmp, bl->n);
			g->absorbed[0][i] = 1;
		}
		val[addr] = (uint8_t)nv;
		kn[addr] = (uint8_t)(kn[addr] | (~keep & 0xFF));
	}
}

static void gen_func(struct avr *A, struct ir_func *f, struct avr_fn *fn, arena *tmp)
{
	struct cg g;
	memset(&g, 0, sizeof g);
	g.A = A;
	g.fn = fn;
	g.f = f;
	g.isr = (f->flags & IRF_ISR) != 0;
	g.is_main = (f->flags & (IRF_MAIN | IRF_START)) != 0;
	A->cur = fn;
	A->src_file = f->sp.file + 1;
	A->src_pos = f->sp.start + 1;
	f = agg_regs(&g, f, tmp);
	g.f = f;
	f = disp_fields(&g, f, tmp);
	g.f = f;
	if (avr_ra_run(A, f, tmp, &g.ra) != 0) {
		A->errors++;
		return;
	}
	g.slot_off = arena_alloc(tmp, (f->nslots + 1) * sizeof *g.slot_off);
	uint32_t off = 1 + g.ra.spill;
	for (uint32_t s = 0; s < f->nslots; s++) {
		g.slot_off[s] = off;
		type_layout(f->slots[s].ty);
		off += f->slots[s].ty->size;
	}
	g.frame = off - 1;
	if (g.frame > AVR_MAX_FRAME) {
		error_at(f->sp, "the frame of fn %s has %u bytes, more than AVR_MAX_FRAME (%d)", f->name,
			 g.frame, AVR_MAX_FRAME);
		A->errors++;
		return;
	}
	if (g.is_main)
		A->main_frame = g.frame;
	{
		const struct avr_abi *ab = &A->abi[f->mark];
		for (uint32_t j = 0; j < ab->np; j++)
			if (ab->size[j] && !ab->base[j] && g.ra.loc[j].kind != LOC_NONE)
				g.stack_params = 1;
	}
	g.uses = arena_alloc(tmp, (f->nregs + 1) * sizeof *g.uses);
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *x = &f->blocks[b].ins[i];
			for (uint32_t k = 0; k < x->n; k++)
				if (x->a[k].kind == IRO_REG && x->a[k].reg < f->nregs)
					g.uses[x->a[k].reg]++;
			if (x->sret != IR_NONE && x->sret < f->nregs)
				g.uses[x->sret]++;
		}
	fn->nlabels = f->nblocks;
	g.flags_block = UINT32_MAX;
	g.npred = arena_alloc(tmp, (f->nblocks + 1) * sizeof *g.npred);
	g.pred1 = arena_alloc(tmp, (f->nblocks + 1) * sizeof *g.pred1);
	g.end_reg = arena_alloc(tmp, (f->nblocks + 1) * sizeof *g.end_reg);
	g.end_imm = arena_alloc(tmp, (f->nblocks + 1) * sizeof *g.end_imm);
	for (uint32_t b = 0; b < f->nblocks; b++) {
		const struct ir_insn *t = &f->blocks[b].ins[f->blocks[b].n - 1];
		for (uint32_t k = 0; k < t->nsucc; k++) {
			g.npred[t->succ[k]]++;
			g.pred1[t->succ[k]] = b;
		}
	}
	find_bit_tests(&g, tmp);
	reset_values(&g, tmp);
	uint32_t **dead = dead_slots(&g, tmp);
	uint32_t *open = arena_alloc(tmp, (f->nslots + 1) * sizeof *open);   /* 1 + mark */
	gen_entry(&g);
	for (uint32_t b = 0; b < f->nblocks; b++) {
		avr_mi(A, MI_BLOCK)->target = b;
		avr_place(A, b);
		for (uint32_t i = 0; i <= f->blocks[b].n; i++) {
			/* Side-table ranges of slots past their last use. */
			for (uint32_t s = 0; dead && s < f->nslots; s++) {
				if (!dead[s])
					continue;
				int is_dead = i >= dead[s][b];
				if (is_dead && !open[s] && i < f->blocks[b].n) {
					type_layout(f->slots[s].ty);
					if (!f->slots[s].ty->size)
						continue;
					struct avr_mark *mk = new_mark(A);
					mk->fn = avr_part_index(A, fn);
					mk->sym = UINT32_MAX;
					mk->frame = 1;
					mk->lo = g.slot_off[s];
					mk->hi = g.slot_off[s] + f->slots[s].ty->size;
					char buf[200];
					snprintf(buf, sizeof buf, "%s of %s after its last use",
						 f->slots[s].name ? f->slots[s].name : "a slot", f->name);
					mk->name = arena_strndup(A->a, buf, strlen(buf));
					avr_mi(A, MI_MARK)->target = 2 * (A->nmarks - 1);
					open[s] = A->nmarks;
				} else if (!is_dead && open[s]) {
					avr_mi(A, MI_MARK)->target = 2 * (open[s] - 1) + 1;
					open[s] = 0;
				}
			}
			if (i < f->blocks[b].n && (!g.absorbed[b] || !g.absorbed[b][i]))
				gen_insn(&g, b, i);
		}
	}
	for (uint32_t s = 0; s < f->nslots; s++)
		if (open[s])
			avr_mi(A, MI_MARK)->target = 2 * (open[s] - 1) + 1;
	finish_func(&g);
	ir_loops(&g, A->a);
}

/* ---- statics (docs/avr.md §2) ----------------------------------------------------------- */

static struct cval *cderef(struct cval *v)
{
	while (v && v->kind == CV_REF)
		v = v->u.ref;
	return v;
}

static void put_int(uint8_t *b, uint64_t v, uint32_t n, int be)
{
	for (uint32_t i = 0; i < n; i++)
		b[be ? n - 1 - i : i] = (uint8_t)(v >> (8 * i));
}

/* Writes v (of type t) in t's layout at b. Returns 0, -1 for a value the
 * backend cannot lay out, -2 for one that holds a reference. */
static int lay(struct cval *v, struct type *t, uint8_t *b)
{
	struct type *ft[256];
	uint32_t offs[256];
	v = cderef(v);
	if (!v || type_layout(t) != 0)
		return -1;
	switch (t->kind) {
	case TY_BOOL:
		b[0] = v->u.i != 0;
		return 0;
	case TY_INT: case TY_UNITQ: case TY_BITS:
		if (v->kind != CV_INT && v->kind != CV_QTY && v->kind != CV_BOOL)
			return -1;
		put_int(b, (uint64_t)v->u.i, t->size, is_be(t));
		return 0;
	case TY_FLOAT:
		if (v->kind != CV_FLOAT)
			return -1;
		put_int(b, (uint64_t)v->u.i, t->size, 0);
		return 0;
	case TY_ARRAY: {
		uint32_t es = align_up(t->a->size, t->a->align), off = 0;
		if (v->kind != CV_ARRAY)
			return -1;
		if (t->sub == ARR_CAP) {
			uint32_t pre;
			off = cap_prefix(t, &pre);
			put_int(b, v->u.agg.n, pre, 0);
		}
		for (uint32_t i = 0; i < v->u.agg.n; i++) {
			int rc = lay(&v->u.agg.e[i], t->a, b + off + i * es);
			if (rc)
				return rc;
		}
		return 0;
	}
	case TY_TUPLE: case TY_STRUCT: {
		uint32_t n = type_fields(t, ft, offs, 256);
		if ((v->kind != CV_TUPLE && v->kind != CV_STRUCT) || n != v->u.agg.n)
			return -1;
		for (uint32_t i = 0; i < n; i++) {
			int rc = offs[i] == UINT32_MAX ? -1 : lay(&v->u.agg.e[i], ft[i], b + offs[i]);
			if (rc)
				return rc;
		}
		return 0;
	}
	case TY_ENUM: {
		int64_t tag;
		uint32_t ts, po;
		if (v->kind != CV_ENUM)
			return -1;
		uint32_t n = type_variant(t, v->tag, &tag, &ts, &po, ft, offs, 256);
		put_int(b, (uint64_t)tag, ts, 0);
		for (uint32_t i = 0; i < n && i < v->u.agg.n; i++) {
			int rc = lay(&v->u.agg.e[i], ft[i], b + po + offs[i]);
			if (rc)
				return rc;
		}
		return 0;
	}
	case TY_OPTION: case TY_RESULT: {
		if (t->a->kind == TY_REF)
			return v->tag ? -2 : 0;
		b[0] = (uint8_t)v->tag;
		if (!v->u.agg.n)
			return 0;
		struct type *pt = t->kind == TY_OPTION || v->tag == 0 ? t->a : t->b;
		return lay(&v->u.agg.e[0], pt, b + align_up(1, t->align));
	}
	case TY_OPAQUE:
		if (t->n)
			return lay(v, t->list[0], b);
		return -2;  /* Str */
	case TY_REF:
		return -2;
	case TY_UNIT:
		return 0;
	default:
		return -1;
	}
}

static int all_zero(const uint8_t *b, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++)
		if (b[i])
			return 0;
	return 1;
}

/* RAM statics get their addresses here (.data, then .bss); flash statics
 * get theirs in avr_link, after the code. */
static void layout_statics(struct avr *A)
{
	struct ir_program *ir = A->ir;
	struct avr_image *img = A->img;
	img->statics = arena_alloc(A->a, (ir->nstatics + 1) * sizeof *img->statics);
	A->static_sym = arena_alloc(A->a, (ir->nstatics + 1) * sizeof *A->static_sym);
	A->nids = ir->nstatic_ids;
	A->static_of_id = arena_alloc(A->a, (A->nids + 1) * sizeof *A->static_of_id);
	for (uint32_t i = 0; i <= A->nids; i++)
		A->static_of_id[i] = UINT32_MAX;
	for (uint32_t i = 0; i < ir->nstatics; i++) {
		struct ir_static *s = ir->statics[i];
		if (s->space == IRS_EEPROM || s->space == IRS_MAPPED) {
			error_at(s->sp, "a static in %s memory is not supported by the AVR backend",
				 ir_space_name(s->space));
			A->errors++;
			A->space_refused = 1;
			continue;
		}
		if (type_layout(s->ty) != 0 || s->ty->varsize) {
			error_at(s->sp, "static %s has no fixed layout, which the AVR backend needs", s->name);
			A->errors++;
			continue;
		}
		struct avr_static *as = &img->statics[img->nstatics];
		as->ir = s;
		as->name = s->name;
		as->space = s->space == IRS_FLASH ? IRS_FLASH : IRS_RAM;
		as->size = s->ty->size;
		if (s->init) {
			as->init = arena_alloc(A->a, as->size + 1);
			int rc = lay(s->init, s->ty, as->init);
			if (rc) {
				error_at(s->sp, rc == -2 ? "the initial value of static %s holds a reference, "
					 "which is not supported by the AVR backend"
					 : "the initial value of static %s cannot be laid out by the AVR backend",
					 s->name);
				A->errors++;
			}
			if (as->space == IRS_RAM && all_zero(as->init, as->size))
				as->init = NULL;  /* zero: .bss */
		}
		if (s->id < A->nids)
			A->static_of_id[s->id] = img->nstatics;
		A->static_sym[img->nstatics] = avr_sym(A, SYM_STATIC, img->nstatics);
		img->nstatics++;
	}
	uint32_t addr = A->m->sram.start;
	img->data_start = addr;
	for (int pass = 0; pass < 2; pass++) {
		for (uint32_t i = 0; i < img->nstatics; i++) {
			struct avr_static *as = &img->statics[i];
			if (as->space != IRS_RAM || (pass == 0) != (as->init != NULL))
				continue;
			as->addr = addr;
			addr += as->size;
		}
		if (pass == 0) {
			img->data_size = addr - img->data_start;
			img->bss_start = addr;
		}
	}
	img->bss_size = addr - img->bss_start;
}

/* Which parameters each function reads (an unread one is not set up by
 * its callers, docs/avr.md §5). */
static void params_used(struct avr *A)
{
	struct ir_program *ir = A->ir;
	A->pused = arena_alloc(A->a, (ir->nfuncs + 1) * sizeof *A->pused);
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		uint8_t *u = arena_alloc(A->a, f->nparams + 1);
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t k = 0; k < f->blocks[b].n; k++) {
				const struct ir_insn *x = &f->blocks[b].ins[k];
				for (uint32_t o = 0; o < x->n; o++)
					if (x->a[o].kind == IRO_REG && x->a[o].reg < f->nparams)
						u[x->a[o].reg] = 1;
				if (x->sret != IR_NONE && x->sret < f->nparams)
					u[x->sret] = 1;
			}
		if (!(f->flags & IRF_LOWERED))  /* only a signature: assume all */
			memset(u, 1, f->nparams);
		A->pused[i] = u;
	}
}

/* ---- interrupt enables (docs/avr.md §4) ---------------------------------------------------- */

/* Every store of the program to a register that holds the enable field
 * of a vector it does not bind (the manifest's ENABLES, docs/manifest.md
 * §12): one that may set that field is an error naming the vector; a
 * whole-register store of a value computed at run time cannot be decided,
 * and keeps the full vector table. Sets A->vec_trunc when the table may
 * end at the last bound vector. */
/* The blocks of f a path from the entry reaches, a cbr on a constant
 * taking one way: a register written once, by a copy of a constant (or
 * of such a register), is that constant (exec.micro.run's `if tick`). */
static uint8_t *live_blocks(const struct ir_func *f, arena *a)
{
	uint32_t nr = f->nregs, nb = f->nblocks;
	uint8_t *live = arena_alloc(a, nb + 1), *kn = arena_alloc(a, nr + 1);
	uint32_t *defs = arena_alloc(a, (nr + 1) * sizeof *defs);
	int64_t *val = arena_alloc(a, (nr + 1) * sizeof *val);
	for (uint32_t r = 0; r < f->nparams && r < nr; r++)
		defs[r] = 2;
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t k = 0; k < f->blocks[b].n; k++)
			if (f->blocks[b].ins[k].dst < nr)
				defs[f->blocks[b].ins[k].dst]++;
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t b = 0; b < nb; b++)
			for (uint32_t k = 0; k < f->blocks[b].n; k++) {
				const struct ir_insn *x = &f->blocks[b].ins[k];
				if (x->op != IR_COPY || x->dst >= nr || defs[x->dst] != 1 || kn[x->dst])
					continue;
				if (x->a[0].kind == IRO_IMM) {
					val[x->dst] = x->a[0].imm;
				} else if (x->a[0].reg < nr && kn[x->a[0].reg]) {
					val[x->dst] = val[x->a[0].reg];
				} else {
					continue;
				}
				kn[x->dst] = 1;
				changed = 1;
			}
	}
	if (nb)
		live[0] = 1;
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t b = 0; b < nb; b++) {
			const struct ir_block *bl = &f->blocks[b];
			if (!live[b] || !bl->n)
				continue;
			const struct ir_insn *t = &bl->ins[bl->n - 1];
			int only = -1;
			if (t->op == IR_CBR && t->nsucc == 2) {
				const struct ir_opnd *c = &t->a[0];
				if (c->kind == IRO_IMM)
					only = c->imm ? 0 : 1;
				else if (c->reg < nr && kn[c->reg])
					only = val[c->reg] ? 0 : 1;
			}
			for (uint32_t k = 0; k < t->nsucc; k++)
				if ((only < 0 || (uint32_t)only == k) && !live[t->succ[k]]) {
					live[t->succ[k]] = 1;
					changed = 1;
				}
		}
	}
	return live;
}

struct enable_seen { uint32_t file, start, vec; };

static void vector_enables(struct avr *A)
{
	struct ir_program *ir = A->ir;
	const struct manifest *m = A->m;
	uint8_t bound[256] = {0};
	for (uint32_t k = 0; k < ir->nvectors; k++)
		if (ir->vectors[k].fn && ir->vectors[k].number >= 0 && ir->vectors[k].number < 256)
			bound[ir->vectors[k].number] = 1;
	int provable = 1;
	struct enable_seen seen[64];
	uint32_t nseen = 0;
	arena tmp = {0};
	/* The functions that can run: the entries, and what their live
	 * blocks call, to a fixpoint. A function only a dead block calls (the
	 * executor's exec_tick when nothing waits for time, kept as a call
	 * with opt = "debug") cannot store anything. */
	uint8_t *runs = arena_alloc(&tmp, ir->nfuncs + 1);
	uint8_t **lives = arena_alloc(&tmp, (ir->nfuncs + 1) * sizeof *lives);
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		const struct ir_func *f = ir->funcs[i];
		lives[i] = live_blocks(f, &tmp);
		runs[i] = (f->flags & (IRF_MAIN | IRF_START | IRF_ISR | IRF_TRAP)) != 0;
	}
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t i = 0; i < ir->nfuncs; i++) {
			const struct ir_func *f = ir->funcs[i];
			for (uint32_t b = 0; runs[i] && b < f->nblocks; b++)
				for (uint32_t k = 0; lives[i][b] && k < f->blocks[b].n; k++) {
					const struct ir_func *c = f->blocks[b].ins[k].callee;
					if (c && c->mark < ir->nfuncs && ir->funcs[c->mark] == c && !runs[c->mark])
						runs[c->mark] = changed = 1;
				}
		}
	}
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		const struct ir_func *f = ir->funcs[i];
		if (!runs[i])
			continue;
		uint8_t *live = lives[i];
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t k = 0; live[b] && k < f->blocks[b].n; k++) {
				const struct ir_insn *x = &f->blocks[b].ins[k];
				if ((x->op != IR_STORE && x->op != IR_FIELD_RMW) || x->n < 2 ||
				    x->a[0].kind != IRO_IMM || x->space == IRS_FLASH)
					continue;
				uint32_t addr = (uint32_t)x->a[0].imm;
				const struct mf_reg *r = x->name ? manifest_reg(m, x->name) : NULL;
				uint32_t size = r ? r->size : 1, may;   /* the bits that may become 1 */
				int known = x->a[1].kind == IRO_IMM;
				if (x->op == IR_FIELD_RMW)
					may = known ? (uint32_t)(((uint64_t)x->a[1].imm << x->k) & x->mask) : x->mask;
				else
					may = known ? (uint32_t)x->a[1].imm : 0xFFFFu;
				for (uint32_t e = 0; e < m->nenables; e++) {
					const struct mf_enable *en = &m->enables[e];
					if (bound[en->vector] || en->addr < addr || en->addr >= addr + size)
						continue;
					uint32_t bits = (uint32_t)en->mask << (8 * (en->addr - addr));
					if (!(may & bits))
						continue;
					if (x->op == IR_STORE && !known) {
						if (provable)
							snprintf(A->vec_why, sizeof A->vec_why, "unused ones at reset: "
								 "fn %s writes %s with a value computed at run time, "
								 "which may enable %s", f->name, en->reg,
								 m->vectors[en->vector]);
						provable = 0;
						continue;
					}
					int dup = 0;
					for (uint32_t s = 0; s < nseen && !dup; s++)
						dup = seen[s].file == x->sp.file && seen[s].start == x->sp.start &&
						      seen[s].vec == en->vector;
					if (dup)
						continue;
					if (nseen < 64)
						seen[nseen++] = (struct enable_seen){x->sp.file, x->sp.start, en->vector};
					error_at(x->sp, "this write may enable the %s interrupt (%s.%s), but the program "
						 "binds no #[isr(%s)], so it would run into vector %u, which has no "
						 "handler; bind one with #[isr(%s)] fn …, or leave %s.%s 0",
						 m->vectors[en->vector], en->reg, en->field, m->vectors[en->vector],
						 en->vector, m->vectors[en->vector], en->reg, en->field);
					A->errors++;
				}
			}
	}
	arena_free(&tmp);
	if (A->img->opt != AVR_OPT_SIZE)
		snprintf(A->vec_why, sizeof A->vec_why, "unused ones at __bad_interrupt (opt = %s)",
			 A->img->opt == AVR_OPT_SPEED ? "\"speed\"" : "\"debug\"");
	else if (!m->enables_complete)
		snprintf(A->vec_why, sizeof A->vec_why, "unused ones at reset: the manifest of %s does "
			 "not say what enables each vector (ENABLES)", m->name);
	A->vec_trunc = A->img->opt == AVR_OPT_SIZE && m->enables_complete && provable;
}

/* ---- the driver -------------------------------------------------------------------------- */

static int is_instance(const struct ir_func *f)
{
	if (f->ntargs)
		return 1;
	for (uint32_t i = 0; i < f->nspaces; i++)
		if (f->spaces[i] != IRS_RAM)
			return 1;
	return 0;
}

struct avr_image *avr_build(struct ir_program *ir, int opt)
{
	struct program *p = ir->p;
	const struct manifest *m = p->manifest;
	if (!m) {
		error_plain("the program names no device: give --target NAME (the AVR backend needs a "
			    "device manifest)");
		return NULL;
	}
	/* Avr25 parts of at most 8 KiB, where rjmp and rcall reach every word
	 * (the PC wraps), and Avr5 parts of at most 64 KiB, where lpm reaches
	 * every byte and a return address is two bytes (docs/avr.md §1). */
	int avr5 = m->arch && !strcmp(m->arch, "Avr5");
	if (!m->arch || (strcmp(m->arch, "Avr25") && !avr5) || m->flash.size > (avr5 ? 65536u : 8192u)) {
		error_plain("the AVR backend generates code for avr25 parts with at most 8 KiB of flash "
			    "and avr5 parts with at most 64 KiB; %s is %s with %u bytes", m->name,
			    m->arch ? m->arch : "of no known arch", m->flash.size);
		return NULL;
	}
	/* fn main, or for async fn main the micro executor's run (docs/exec.md
	 * §1), which the reset starts the same way. */
	struct ir_func *mainf = NULL;
	for (uint32_t i = 0; i < ir->nfuncs; i++)
		if (ir->funcs[i]->flags & (IRF_MAIN | IRF_START))
			mainf = ir->funcs[i];
	if (!mainf) {
		int async_main = 0;
		for (uint32_t t = 0; t < ir->ntasks; t++)
			async_main |= ir->tasks[t].main;
		if (async_main)
			error_plain("async fn main runs on the micro executor, std's exec.micro, which "
				    "was not loaded (the program needs a device and the standard library)");
		else
			error_plain("the program has no fn main, so there is nothing to build");
		return NULL;
	}

	arena a = {0};
	struct avr_image *img = arena_alloc(&a, sizeof *img);
	img->a = a;
	img->m = m;
	struct avr A;
	memset(&A, 0, sizeof A);
	A.img = img;
	A.ir = ir;
	A.p = p;
	A.m = m;
	A.a = &img->a;
	A.ramend = m->sram.start + m->sram.size - 1;
	img->opt = opt >= 0 ? (enum avr_opt)opt : m->sram.size > (1u << 20) ? AVR_OPT_SPEED : AVR_OPT_SIZE;
	if (img->opt != AVR_OPT_DEBUG)
		opt_size_run(ir);
	img->sram_end = A.ramend + 1;
	img->reserved = m->reserved;
	img->micronucleus = (uint8_t)(p->micronucleus != 0);
	img->bootloader = (uint8_t)(p->bootloader != 0);
	img->stack_top = A.ramend - m->reserved;
	/* Keep the one-byte verdict above the selected test index. */
	if (p->test_image) {
		img->reserved = m->reserved + 1 + p->test_image;
		img->stack_top = A.ramend - img->reserved;
		img->test_verdict = A.ramend - m->reserved;
		img->test_case = img->test_verdict - p->test_image;
	}
	/* The watchdog and the reset flags, as the manifest's SYSTEM names them
	 * (docs/manifest.md §14). */
	A.wdtcr = m->sys.watchdog ? m->sys.watchdog->addr : 0;
	A.mcusr = m->sys.reset_flags ? m->sys.reset_flags->addr : 0;
	/* Above 8 KiB the PC does not wrap and rjmp/rcall reach 4 KiB: calls
	 * and jumps from part to part start as call and jmp (relaxed to
	 * rcall/rjmp when within reach in avr_link). */
	A.long_jumps = m->flash.size > 8192;
	A.avr5 = avr5;
	A.sym_bad = A.trap_main = A.on_trap = A.reboot_sym = UINT32_MAX;
	for (int i = 0; i < IRT__COUNT; i++)
		A.trap_sym[i] = UINT32_MAX;
	for (size_t i = 0; i < sizeof A.helper_sym / sizeof *A.helper_sym; i++)
		A.helper_sym[i] = UINT32_MAX;
	A.nparts_max = ir->nfuncs + 16 + 4 * H__KINDS + IRT__COUNT;
	img->fns = arena_alloc(A.a, A.nparts_max * sizeof *img->fns);
	A.main_never = mainf->ret && mainf->ret->kind == TY_NEVER;

	layout_statics(&A);
	params_used(&A);
	struct avr_fn *vec = avr_part(&A, "(vectors)", AVRF_VECTORS);
	vec->ret_addr = 0;
	struct avr_fn *init = avr_part(&A, "__init", AVRF_INIT);
	init->ret_addr = 0;
	A.init_sym = avr_sym(&A, SYM_FN, avr_part_index(&A, init));
	/* Parts for the functions, main first; symbols before any code. */
	A.fn_sym = arena_alloc(A.a, (ir->nfuncs + 1) * sizeof *A.fn_sym);
	struct avr_fn **part = arena_alloc(A.a, (ir->nfuncs + 1) * sizeof *part);
	for (int pass = 0; pass < 2; pass++)
		for (uint32_t i = 0; i < ir->nfuncs; i++) {
			struct ir_func *f = ir->funcs[i];
			f->mark = i;
			if ((pass == 0) != (f == mainf))
				continue;
			struct avr_fn *fn = avr_part(&A, f->name, (f->flags & IRF_ISR) ? AVRF_ISR : AVRF_FUNC);
			fn->ir = f;
			if (f->flags & IRF_ISR)
				for (uint32_t v = 0; v < ir->nvectors; v++)
					if (ir->vectors[v].fn == f)
						fn->vector = ir->vectors[v].number;
			part[i] = fn;
			A.fn_sym[i] = avr_sym(&A, SYM_FN, avr_part_index(&A, fn));
			if (f->flags & IRF_TRAP)
				A.on_trap = A.fn_sym[i];
			if (f == mainf)
				A.main_fn = avr_part_index(&A, fn);
		}
	A.abi = arena_alloc(A.a, (ir->nfuncs + 1) * sizeof *A.abi);
	for (uint32_t i = 0; i < ir->nfuncs; i++)
		abi_of(ir->funcs[i], &A.abi[i]);
	/* The I/O registers a function other than main (or the executor's
	 * run) writes: reset_values() leaves them alone. */
	A.io_elsewhere = arena_alloc(A.a, (uint32_t)m->io_end + 1);
	A.io_written = arena_alloc(A.a, (uint32_t)m->io_end + 1);
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		const struct ir_func *f = ir->funcs[i];
		int elsewhere = !(f->flags & (IRF_MAIN | IRF_START));
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t k = 0; k < f->blocks[b].n; k++) {
				const struct ir_insn *x = &f->blocks[b].ins[k];
				if ((x->op == IR_FIELD_RMW || x->op == IR_STORE) && x->a[0].kind == IRO_IMM &&
				    (uint64_t)x->a[0].imm < m->io_end) {
					A.io_written[x->a[0].imm] = 1;
					if (elsewhere)
						A.io_elsewhere[x->a[0].imm] = 1;
				}
			}
	}
	vector_enables(&A);
	/* doc.pdf's #[ram] places code in SRAM; an AVR core fetches
	 * instructions from flash only, so the attribute has nothing to do
	 * here: a warning, once per function (docs/avr.md §1). */
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		const struct node *fnode = ir->funcs[i]->fn;
		uint32_t j = 0;
		while (j < i && ir->funcs[j]->fn != fnode)
			j++;
		for (uint32_t k = 0; j == i && fnode && fnode->attrs && k < fnode->attrs->n; k++)
			if (fnode->attrs->list[k]->op == ATTR_RAM + 1)
				warning_at(fnode->attrs->list[k]->nsp, "#[ram] has no effect on the %s: an AVR "
					   "core executes only from flash, so fn %s stays there (where its "
					   "cycle counts are exact already)", m->name, fnode->name);
	}
	arena tmp = {0};
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		gen_func(&A, ir->funcs[i], part[i], &tmp);
		arena_reset(&tmp);
	}
	arena_free(&tmp);
	if (!A.errors && img->bss_start + img->bss_size + A.main_frame > img->stack_top) {
		error_plain("the statics (%u bytes) and main's frame (%u bytes) do not fit the %u bytes "
			    "of SRAM below the reserved bytes", img->data_size + img->bss_size,
			    A.main_frame, m->sram.size - img->reserved);
		A.errors++;
	}
	/* The reserved bytes hold the trap reason (§7): without a trap handler
	 * or a reader of the boot record they are unused, and the stack starts
	 * at RAMEND, where the reset leaves SP (§3). */
	if (!A.errors && A.trap_main == UINT32_MAX && !A.boot_record && !p->micronucleus &&
	    !p->test_image) {
		img->stack_top = A.ramend;
		img->reserved = 0;
	}
	if (!A.errors) {
		img->sp0 = img->stack_top - A.main_frame;
		A.src_file = 0;   /* the vectors, the startup and the runtime are no source's */
		A.src_pos = 0;
		A.cur = vec;
		avr_emit_vectors(&A, vec);
		A.cur = init;
		avr_emit_init(&A, init);
		avr_emit_runtime(&A);
	}
	if (!A.errors)
		avr_link(&A);
	/* The trap sites at their addresses (docs/avr.md §7). */
	img->traps = arena_alloc(A.a, (A.nsites + 1) * sizeof *img->traps);
	for (uint32_t i = 0; !A.errors && i < img->nfns; i++)
		for (uint32_t k = 0; k < img->fns[i].nmi; k++) {
			const struct avr_mi *mi = &img->fns[i].mi[k];
			if (mi->kind != MI_RCALL || !mi->site)
				continue;
			img->traps[img->ntraps] = A.sites[mi->site - 1];
			img->traps[img->ntraps++].at = img->fns[i].addr + mi->addr;
		}
	if (A.errors || diag_error_count()) {
		avr_free(img);
		return NULL;
	}
	/* Sizes in bytes, and the monomorphisation budget (docs/passes.md §3). */
	uint64_t budget = p->mono_budget ? p->mono_budget : OPT_MONO_BUDGET;
	uint32_t shown = 0;
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		f->size = part[i]->size;
		if (ir->log && is_instance(f))
			fprintf(ir->log, "%s%s %u", shown++ ? ", " : "avr: sizes (bytes): ", f->name, f->size);
	}
	if (ir->log && shown)
		fputc('\n', ir->log);
	if (ir->log) {
		uint32_t last = 0;
		for (uint32_t k = 0; k < ir->nvectors; k++)
			if (ir->vectors[k].fn && ir->vectors[k].number > (int)last)
				last = (uint32_t)ir->vectors[k].number;
		if (A.vec_trunc && last < 2 && p->micronucleus)
			fprintf(ir->log, "avr: vector table: ends at vector 2, %s, which micronucleus moves "
				"below itself with vector 0; no unbound vector's interrupt can be enabled\n",
				m->vectors[2]);
		else if (A.vec_trunc && last)
			fprintf(ir->log, "avr: vector table: ends at vector %u, %s, the last one bound: no "
				"unbound vector's interrupt can be enabled\n", last, m->vectors[last]);
		else if (A.vec_trunc)
			fprintf(ir->log, "avr: vector table: none, no vector is bound and none can be "
				"enabled\n");
		else
			fprintf(ir->log, "avr: vector table: all %u vectors, %s\n", m->nvectors, A.vec_why);
	}
	if (ir->log)
		for (uint32_t i = 0; i < ir->nfuncs; i++) {
			struct avr_fn *fn = part[i];
			fprintf(ir->log, "avr: %s: %u bytes at 0x%04x, frame %u (%u pushed, %u locals, %u "
				"spilled)\n", fn->name, fn->size, fn->addr, fn->pushed + fn->locals + fn->ret_addr,
				fn->pushed, fn->locals, fn->spill);
		}
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		if (is_instance(f) && f->size > budget)
			warning_at(f->sp, "the instance '%s' has %u bytes, more than the monomorphisation budget "
				   "of %llu ([build] mono_budget in gyr.toml)", f->name, f->size,
				   (unsigned long long)budget);
	}
	return img;
}

void avr_free(struct avr_image *img)
{
	if (!img)
		return;
	arena a = img->a;
	arena_free(&a);
}

uint32_t avr_bytes_of_files(const struct avr_image *img, const uint8_t *files, uint32_t nfiles)
{
	uint32_t n = 0;
	for (uint32_t i = 0; i < img->nfns; i++) {
		const struct avr_fn *fn = &img->fns[i];
		for (uint32_t k = 0; k < fn->nmi; k++) {
			uint32_t f = fn->mi[k].file;
			if (f && f - 1 < nfiles && files[f - 1])
				n += 2u * fn->mi[k].words;
		}
	}
	for (uint32_t i = 0; i < img->nstatics; i++) {
		const struct avr_static *st = &img->statics[i];
		if (st->space == IRS_FLASH && st->ir && st->ir->sp.file < nfiles && files[st->ir->sp.file])
			n += st->size;
	}
	return n;
}

const struct avr_fn *avr_fn_at(const struct avr_image *img, uint32_t pc)
{
	for (uint32_t i = 0; i < img->nfns; i++)
		if (pc >= img->fns[i].addr && pc < img->fns[i].addr + img->fns[i].size)
			return &img->fns[i];
	return NULL;
}
