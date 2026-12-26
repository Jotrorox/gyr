/* The worst-case stack and cycle analysis behind gyr stack and gyr
 * timing. The specification is docs/stack.md.
 *
 * A backend's records are first copied into the neutral stack_image
 * (stack_analyse for AVR, stack_analyse_thumb for Thumb, at the end of
 * this file's driver section); everything else reads that alone. The
 * parts of the image are the nodes of a call graph (calls from the
 * records, tail transfers from the decoded code), split into strongly
 * connected components by an iterative Tarjan walk; both analyses go
 * through the components callees first. The timing of one part works on
 * its decoded instructions: natural loops from a depth-first walk,
 * summarised innermost first by a longest and a shortest path over the
 * loop body, then the same over the whole part. Every walk uses explicit
 * stacks or queues (AGENTS.md: no recursion deeper than the AST); every
 * table lives in the image's arena or in a scratch arena freed at the
 * end. */

#include "stack.h"
#include "guard.h"

#include "ast.h"
#include "diag.h"
#include "ir.h"
#include "manifest.h"
#include "resolve.h"
#include "sim_avr.h"
#include "sim_cm.h"
#include "sim_rv32.h"
#include "types_impl.h"

#include <assert.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define TN_RET UINT32_MAX         /* the successor "leaves the part by a return" */

/* ---- saturating cycle arithmetic ------------------------------------------- */

static uint64_t sat_add(uint64_t a, uint64_t b)
{
	if (a == STACK_INF || b == STACK_INF || a > STACK_INF - b)
		return STACK_INF;
	return a + b;
}

static uint64_t sat_mul(uint64_t n, uint64_t x)
{
	if (n == 0)
		return 0;
	if (x == STACK_INF || x > STACK_INF / n)
		return STACK_INF;
	return n * x;
}

/* ---- the decoded parts ----------------------------------------------------- */

/* A decoded instruction, as the analysis sees it: how control leaves it
 * and what each way costs (the simulator's cycle table). */
enum {
	TI_SEQ,           /* falls through (cyc) */
	TI_BRANCH,        /* the next one (cyc), or target when taken (cyc2) */
	TI_SKIP,          /* the next one (cyc), or target, past the next one (cyc2) */
	TI_JUMP,          /* to target (cyc) */
	TI_CALL,          /* calls target (cyc and the callee's), then the next one */
	TI_RET,           /* leaves the part by a return (cyc) */
	TI_STOP,          /* ends the path: break, bkpt, udf */
	TI_OPAQUE,        /* goes where the analysis cannot follow (opaque: what it is) */
	TI_WORD,          /* a word of a vector table: target is a handler */
};

struct tins {
	uint32_t addr;
	uint8_t len, kind;
	uint32_t target;
	uint32_t cyc, cyc2;
	uint32_t lo1, hi1;        /* hi1 set: a data-dependent or conditional one, lo1..hi1 (a
				     branch's or a return's way out: RV32's predictor and fetch) */
	uint32_t lo2, hi2;        /* hi2 set: a branch's taken way, lo2..hi2 (RV32) */
	uint8_t itn;              /* IT: the instructions it makes conditional */
	const char *opaque;
	uint32_t pushes;          /* bytes it pushes beyond the frame while what it calls runs (icall),
				   * or that the C function it calls may use (docs/stack.md §13) */
	uint8_t n;                /* successors */
	uint32_t to[2];           /* instruction index, or TN_RET */
	uint64_t lo[2], hi[2];    /* the cycles of that way through it */
};

struct tpart {
	struct tins *ins;
	uint32_t n;
	uint32_t *at;             /* (addr - fn->addr) / 2 -> index, UINT32_MAX inside one or in data */
};

struct ctx {
	const struct stack_image *img;
	struct stack_info *si;
	arena *a;                 /* the image's arena: results */
	arena *t;                 /* scratch */
	struct tpart *tp;
	uint32_t *part_at;        /* (addr - base) / 2 -> the part starting there, UINT32_MAX */
	uint32_t *part_at_ram;    /* the same for .ramtext: (addr - ram_base) / 2 */
	uint32_t *comp_start;     /* component k: members comp_list[comp_start[k] .. comp_start[k+1]) */
	uint32_t *comp_list;
	uint32_t ncomp;
};

/* A part on a 32-bit bus: Thumb or RV32 (docs/stack.md §10, §11). */
static int bus_isa(const struct stack_image *img)
{
	return img->isa != STACK_AVR;
}

/* The width of an address in the reports: 4 hex digits on AVR, 8 on Thumb and RV32. */
static int aw(const struct stack_image *img)
{
	return bus_isa(img) ? 8 : 4;
}

static const struct stack_part *P(const struct ctx *c, uint32_t i)
{
	return &c->si->p[i];
}

static uint32_t part_starting(const struct ctx *c, uint32_t addr)
{
	const struct stack_image *img = c->img;
	if (!(addr & 1) && img->ram_size && addr >= img->ram_base && addr - img->ram_base < img->ram_size)
		return c->part_at_ram[(addr - img->ram_base) / 2];   /* .ramtext (§10.2) */
	if (addr & 1 || addr < c->img->base || addr - c->img->base >= c->img->size)
		return UINT32_MAX;
	return c->part_at[(addr - c->img->base) / 2];
}

/* The bytes at run address a: the image's, or .ramtext's (§10.2). */
static const uint8_t *bytes_at(const struct stack_image *img, uint32_t a, uint32_t n)
{
	if (img->ram_size && a >= img->ram_base && a - img->ram_base + n <= img->ram_size)
		return img->ram_bytes + (a - img->ram_base);
	if (a < img->base || a - img->base + n > img->size)
		return NULL;
	return img->bytes + (a - img->base);
}

static uint16_t half(const struct stack_image *img, uint32_t a)
{
	const uint8_t *b = bytes_at(img, a, 2);
	if (!b)
		return 0;
	return (uint16_t)(b[0] | b[1] << 8);
}

/* One AVR instruction at a, its successors' kinds and cycles; end: the
 * part's end (a skip past it skips one word). */
static void decode_avr(const struct stack_image *img, uint32_t a, uint32_t end, struct tins *t)
{
	struct avr_insn in;
	avr_decode(half(img, a), half(img, a + 2), &in);
	t->len = (uint8_t)(2u * in.words);
	t->cyc = avr_cycles(&in, 0, 0);
	uint32_t next = a + t->len;
	switch (in.op) {
	case AVR_BRBS: case AVR_BRBC: {
		int32_t w = (int32_t)(a / 2) + 1 + in.rel;
		uint32_t words = img->m->flash.size / 2;
		t->kind = TI_BRANCH;
		t->target = 2u * ((uint32_t)(w + (int32_t)words) % words);
		t->cyc2 = avr_cycles(&in, 1, 0);
		break;
	}
	case AVR_SBRC: case AVR_SBRS: case AVR_SBIC: case AVR_SBIS: case AVR_CPSE: {
		unsigned w = 1;
		if (next < end) {
			struct avr_insn nx;
			avr_decode(half(img, next), half(img, next + 2), &nx);
			w = nx.words;
		}
		t->kind = TI_SKIP;
		t->target = next + 2u * w;
		t->cyc2 = avr_cycles(&in, 0, w);
		break;
	}
	case AVR_RJMP: case AVR_JMP: case AVR_RCALL: case AVR_CALL: {
		uint32_t to;
		if (in.op == AVR_JMP || in.op == AVR_CALL) {
			to = 2u * in.k;
		} else {
			int32_t w = (int32_t)(a / 2) + 1 + in.rel;
			uint32_t words = img->m->flash.size / 2;
			to = 2u * ((uint32_t)(w + (int32_t)words) % words);
		}
		t->kind = in.op == AVR_RJMP || in.op == AVR_JMP ? TI_JUMP : TI_CALL;
		t->target = to;
		break;
	}
	case AVR_RET: case AVR_RETI:
		t->kind = TI_RET;
		break;
	case AVR_BREAK:
		t->kind = TI_STOP;
		break;
	case AVR_IJMP: case AVR_ICALL: case AVR_EIJMP: case AVR_EICALL: case AVR_UNDEF:
		t->kind = TI_OPAQUE;
		t->opaque = in.op == AVR_UNDEF ? "an undefined word" : avr_op_name(in.op);
		if (in.op == AVR_ICALL)   /* the cpu engine's routine: its return address and what it pushes (docs/stack.md §3) */
			t->pushes = 22;   /* 2 + the 20 its prologue may push (r2..r17, Y) */
		break;
	default:
		t->kind = TI_SEQ;
		break;
	}
}

/* Is the load or store at a one the backend made that may be unaligned,
 * one cycle more then (docs/stack.md §10, docs/sim_cm.md §3.2)? */
static int unaligned(const struct stack_fn *fn, uint32_t a)
{
	uint32_t lo = 0, hi = fn->nunal;
	while (lo < hi) {
		uint32_t mid = lo + (hi - lo) / 2;
		if (fn->unal[mid] < a)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo < fn->nunal && fn->unal[lo] == a;
}

/* One Thumb instruction at a of part fn (docs/stack.md §10). A bl whose
 * target is inside its own part is a far jump (docs/thumb.md §2). */
static void decode_thumb(const struct stack_image *img, const struct stack_fn *fn, uint32_t a,
			 struct tins *t)
{
	struct cm_insn in;
	cm_decode(half(img, a), half(img, a + 2), &in);
	t->len = in.size;
	t->cyc = cm_cycles(&in, 0);
	uint32_t to = a + 4 + (uint32_t)in.imm;
	switch (in.op) {
	case CM_BCOND: case CM_BCOND_W: case CM_CBZ: case CM_CBNZ:
		t->kind = TI_BRANCH;
		t->target = to;
		t->cyc2 = cm_cycles(&in, 1);
		break;
	case CM_B: case CM_B_W:
		t->kind = TI_JUMP;
		t->target = to;
		break;
	case CM_SDIV: case CM_UDIV:   /* 2..11 cycles by the operands (docs/sim_cm.md §3.2) */
		t->kind = TI_SEQ;
		t->lo1 = t->cyc;
		t->hi1 = cm_cycles_max(&in);
		break;
	case CM_IT:
		t->kind = TI_SEQ;
		t->itn = (uint8_t)(in.imm & 15 ? 4 - __builtin_ctz((unsigned)in.imm & 15) : 0);
		break;
	case CM_TBB: case CM_TBH:
		t->kind = TI_OPAQUE;
		t->opaque = cm_op_name(in.op);
		break;
	case CM_LDM_W: case CM_LDR_W:
		t->kind = TI_SEQ;
		if (unaligned(fn, a))
			t->lo1 = t->cyc, t->hi1 = t->cyc + 1;
		if (in.op == CM_LDM_W && (in.list & 0x8000)) {
			if (in.rn == 13 && (in.flags & CMF_W) && !(in.flags & CMF_DB)) {
				t->kind = TI_RET;
			} else {
				t->kind = TI_OPAQUE;
				t->opaque = "a load of pc";
			}
		} else if (in.op == CM_LDR_W && in.rd == 15) {
			t->kind = TI_OPAQUE;
			t->opaque = "a load of pc";
		}
		break;
	case CM_BL:
		t->kind = to >= fn->addr && to < fn->addr + fn->size ? TI_JUMP : TI_CALL;
		t->target = to;
		break;
	case CM_BX:
		if (in.rm == 14) {
			t->kind = TI_RET;
		} else {
			t->kind = TI_OPAQUE;
			t->opaque = "bx";
			/* a far jump from .ramtext to flash (docs/thumb.md §15): ldr rN,
			 * =target+1 ; bx rN */
			struct cm_insn ld;
			cm_decode(half(img, a - 2), 0, &ld);
			const uint8_t *w = a - 2 >= fn->addr && ld.op == CM_LDR_LIT && ld.rd == in.rm
				? bytes_at(img, ((a + 2) & ~3u) + (uint32_t)ld.imm, 4) : NULL;
			uint32_t v = w ? (uint32_t)(w[0] | w[1] << 8 | w[2] << 16 | (uint32_t)w[3] << 24) : 0;
			if (v & 1) {
				t->kind = TI_JUMP;
				t->target = v & ~1u;
			}
		}
		break;
	case CM_POP:
		t->kind = in.list & 0x8000 ? TI_RET : TI_SEQ;
		break;
	case CM_BKPT: case CM_UDF: case CM_UDF_W:
		t->kind = TI_STOP;
		break;
	case CM_MOV_HI: case CM_ADD_HI:
		t->kind = in.rd == 15 ? TI_OPAQUE : TI_SEQ;
		t->opaque = in.op == CM_MOV_HI ? "mov pc" : "add pc";
		break;
	case CM_BLX: case CM_SVC: case CM_UNDEF:
		t->kind = TI_OPAQUE;
		t->opaque = in.op == CM_UNDEF ? "an undefined halfword" : cm_op_name(in.op);
		if (in.op == CM_BLX)   /* the cpu engine's routine: r4..r11 and lr (docs/stack.md §10) */
			t->pushes = 36;
		if (in.op == CM_BLX && fn->kind == STK_CCALL) {
			/* a C function: the stack its declaration bounds (docs/stack.md §13);
			 * its cycles are not known */
			t->pushes = fn->c_bound;
			t->opaque = "a C function";
			break;
		}
		/* a far call between flash and .ramtext is a recorded call
		 * (docs/thumb.md §15) */
		for (uint32_t k = 0; in.op == CM_BLX && k < fn->ncalls; k++)
			if (fn->calls[k].at == a) {
				t->kind = TI_CALL;
				t->target = img->fns[fn->calls[k].fn].addr;
				t->pushes = 0;
			}
		break;
	default:
		t->kind = TI_SEQ;
		if (unaligned(fn, a))
			t->lo1 = t->cyc, t->hi1 = t->cyc + 1;
		break;
	}
}

/* RV32 (docs/stack.md §11): the cycles of a jump to target on Hazard3, one
 * more when the instruction there is a 32-bit one at 4n + 2 (docs/sim_rv32.md
 * §3.3). */
static uint32_t rv_jump_extra(const struct stack_image *img, uint32_t target)
{
	if (img->rv_timing != RV_TIMING_HAZARD3 || !(target & 2) || !bytes_at(img, target, 2))
		return 0;
	return (half(img, target) & 3) == 3 ? RV_UNALIGNED_JUMP_CYCLES : 0;
}

static void rv_decode_at(const struct stack_image *img, uint32_t a, struct rv_insn *in)
{
	rv_decode((uint32_t)half(img, a) | (uint32_t)half(img, a + 2) << 16, in);
	if (in->size != 2 && in->size != 4)
		in->size = 2;
}

/* One RV32 instruction at a of part fn (docs/stack.md §11). A jal ra
 * whose target is inside its own part is a far jump, as Thumb's bl. */
static void decode_rv32(const struct stack_image *img, const struct stack_fn *fn, uint32_t a, struct tins *t)
{
	struct rv_insn in;
	rv_decode_at(img, a, &in);
	int tm = img->rv_timing, hz = tm == RV_TIMING_HAZARD3;
	t->len = in.size;
	t->cyc = rv_cycles(&in, tm);
	uint32_t to = a + (uint32_t)in.imm;
	switch (in.op) {
	case RV_BEQ: case RV_BNE: case RV_BLT: case RV_BGE: case RV_BLTU: case RV_BGEU:
		t->kind = TI_BRANCH;
		t->target = to;
		if (!hz) {   /* the C3's: no predictor, a taken branch 2 more */
			t->cyc2 = t->cyc + 2;
			break;
		}
		/* Hazard3's predictor: only the last taken backward branch is
		 * predicted taken, so a forward branch costs 1 not taken and 2
		 * taken; a backward one may be either way predicted */
		t->cyc2 = t->cyc + 1 + rv_jump_extra(img, to);
		if (in.imm < 0) {
			t->lo1 = t->cyc, t->hi1 = t->cyc + 1;
			t->lo2 = t->cyc, t->hi2 = t->cyc2;
		}
		break;
	case RV_JAL:
		t->cyc += rv_jump_extra(img, to);
		t->target = to;
		t->kind = in.rd == 0 || (to >= fn->addr && to < fn->addr + fn->size) ? TI_JUMP : TI_CALL;
		break;
	case RV_JALR:
		if (in.rd == 0 && in.rs1 == 1 && in.imm == 0) {
			/* a return: one more to a 32-bit instruction at 4n + 2 */
			t->kind = TI_RET;
			if (hz)
				t->lo1 = t->cyc, t->hi1 = t->cyc + RV_UNALIGNED_JUMP_CYCLES;
			break;
		}
		t->kind = TI_OPAQUE;
		t->opaque = in.rd ? "an indirect call (jalr)" : "an indirect jump (jalr)";
		if (!in.rd && fn->kind == STK_CCALL) {
			/* the call stub's tail jump into a C function: the stack its
			 * declaration bounds, its cycles not known (docs/stack.md §13) */
			t->pushes = fn->c_bound;
			t->opaque = "a C function";
			break;
		}
		if (!in.rd && a >= fn->addr + 8) {
			/* auipc rX ; addi rX, rX, lo ; jalr zero, 0(rX): a tail jump to
			 * an address of the image (a library's __trap_hook, docs/rv32.md
			 * §15), which the analysis follows as a jump */
			struct rv_insn hi, lo;
			rv_decode_at(img, a - 8, &hi);
			rv_decode_at(img, a - 4, &lo);
			if (hi.op == RV_AUIPC && hi.size == 4 && lo.op == RV_ADDI && lo.size == 4 &&
			    lo.rd == hi.rd && lo.rs1 == hi.rd && in.rs1 == hi.rd && in.imm == 0) {
				t->kind = TI_JUMP;
				t->target = a - 8 + ((uint32_t)hi.imm << 12) + (uint32_t)lo.imm;
				t->cyc += rv_jump_extra(img, t->target);
				break;
			}
		}
		/* a far call between flash and SRAM is a recorded call (docs/rv32.md §6.3) */
		for (uint32_t k = 0; in.rd && k < fn->ncalls; k++)
			if (fn->calls[k].at == a || fn->calls[k].at + 4 == a) {
				t->kind = TI_CALL;
				t->target = img->fns[fn->calls[k].fn].addr;
				t->cyc += rv_jump_extra(img, t->target);
			}
		break;
	case RV_MRET:
		t->kind = TI_RET;
		if (hz)
			t->lo1 = t->cyc, t->hi1 = t->cyc + RV_UNALIGNED_JUMP_CYCLES;
		break;
	case RV_EBREAK: case RV_ECALL: case RV_UNDEF:
		t->kind = TI_STOP;
		break;
	case RV_DIV: case RV_DIVU: case RV_REM: case RV_REMU:
		t->kind = TI_SEQ;
		t->lo1 = t->cyc;
		t->hi1 = rv_cycles_max(&in, tm);
		if (t->hi1 == t->lo1)
			t->hi1 = 0;
		break;
	default:
		t->kind = TI_SEQ;
		break;
	}
}

/* Hazard3's bubbles (docs/sim_rv32.md §3.3) are the way from one
 * instruction to the next: after a load whose register the next one uses
 * early, and between two exclusive accesses. They cost on the load's way
 * on, which only the next instruction in the part follows. */
static int rv_is_load(int op)
{
	return (op >= RV_LB && op <= RV_LHU) || op == RV_LR_W || op == RV_SC_W;
}

static int rv_is_excl(int op)
{
	return op == RV_LR_W || op == RV_SC_W || (op >= RV_AMOSWAP && op <= RV_AMOMAXU);
}

static void rv_bubbles(const struct stack_image *img, struct tpart *tp)
{
	if (img->rv_timing != RV_TIMING_HAZARD3)
		return;
	for (uint32_t k = 0; k + 1 < tp->n; k++) {
		struct tins *t = &tp->ins[k];
		if (t->kind != TI_SEQ || tp->ins[k + 1].addr != t->addr + t->len)
			continue;
		struct rv_insn a, b;
		rv_decode_at(img, t->addr, &a);
		rv_decode_at(img, t->addr + t->len, &b);
		if ((rv_is_load(a.op) && a.rd && rv_uses_early(&b, a.rd)) ||
		    ((a.op == RV_LR_W || a.op == RV_SC_W) && rv_is_excl(b.op))) {
			t->cyc += RV_LOAD_USE_CYCLES;
			if (t->hi1)
				t->lo1 += RV_LOAD_USE_CYCLES, t->hi1 += RV_LOAD_USE_CYCLES;
		}
	}
}

static void decode_part(struct ctx *c, uint32_t f)
{
	const struct stack_image *img = c->img;
	const struct stack_fn *fn = &img->fns[f];
	struct tpart *tp = &c->tp[f];
	uint32_t halves = fn->size / 2;
	tp->ins = arena_alloc(c->t, (halves + 1) * sizeof *tp->ins);
	tp->at = arena_alloc(c->t, (halves + 1) * sizeof *tp->at);
	for (uint32_t k = 0; k <= halves; k++)
		tp->at[k] = UINT32_MAX;
	uint32_t end = fn->addr + fn->size, np = 0;
	unsigned itn = 0;
	for (uint32_t a = fn->addr; a < end;) {
		if (np < fn->npools && a >= fn->pools[np].start) {
			a = fn->pools[np++].end;
			continue;
		}
		struct tins *t = &tp->ins[tp->n];
		memset(t, 0, sizeof *t);
		t->addr = a;
		if (fn->kind == STK_VECTORS && img->isa == STACK_THUMB) {
			const uint8_t *b = img->bytes + (a - img->base);
			t->len = 4;
			t->kind = TI_WORD;
			t->target = (uint32_t)(b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24) & ~1u;
		} else if (img->isa == STACK_RV32) {
			decode_rv32(img, fn, a, t);
		} else if (img->isa == STACK_THUMB) {
			decode_thumb(img, fn, a, t);
			if (itn) {
				/* inside an IT block: 1 cycle when its condition fails, so a
				 * branch there is a conditional one (docs/stack.md §10) */
				itn--;
				if (t->kind == TI_JUMP) {
					t->kind = TI_BRANCH;
					t->cyc2 = t->cyc;
					t->cyc = 1;
				} else if (t->kind == TI_SEQ) {
					t->hi1 = t->hi1 ? t->hi1 : t->cyc;
					t->lo1 = 1;
				}
			}
			itn = t->itn ? t->itn : itn;
		} else {
			decode_avr(img, a, end, t);
		}
		tp->at[(a - fn->addr) / 2] = tp->n++;
		a += t->len;
	}
	if (img->isa == STACK_RV32)
		rv_bubbles(img, tp);
}

/* The part a tail transfer of instruction t of part f goes to (a jump
 * out of the part, or running off its end), or UINT32_MAX. */
static uint32_t tail_of(const struct ctx *c, uint32_t f, const struct tins *t)
{
	const struct stack_fn *fn = &c->img->fns[f];
	uint32_t end = fn->addr + fn->size, next = t->addr + t->len;
	if (t->kind == TI_JUMP) {
		/* A jump to the image's start restarts the part (__reboot,
		 * docs/hw.md §5): nothing runs on this frame. */
		if (c->img->isa != STACK_THUMB && t->target == c->img->base && fn->addr != c->img->base)
			return UINT32_MAX;   /* on Thumb the start is the vector table (or a library's code) */
		return t->target >= fn->addr && t->target < end ? UINT32_MAX : part_starting(c, t->target);
	}
	if (next != end)
		return UINT32_MAX;
	switch (t->kind) {
	case TI_RET: case TI_STOP: case TI_OPAQUE: case TI_WORD:
		return UINT32_MAX;
	case TI_SEQ:
		return part_starting(c, end);
	default:
		/* On Thumb only the startup falls into the next part, main
		 * (docs/thumb.md §3); every other part ends in a transfer. */
		return bus_isa(c->img) && fn->kind != STK_INIT ? UINT32_MAX : part_starting(c, end);
	}
}

/* ---- the call graph and its components ------------------------------------- */

static void components(struct ctx *c)
{
	const struct stack_image *img = c->img;
	uint32_t n = img->nfns;
	/* Edges: calls, then tail transfers. */
	uint32_t *start = arena_alloc(c->t, (n + 1) * sizeof *start), ne = 0;
	for (uint32_t f = 0; f < n; f++) {
		start[f] = ne;
		ne += img->fns[f].ncalls;
		for (uint32_t i = 0; i < c->tp[f].n; i++)
			ne += tail_of(c, f, &c->tp[f].ins[i]) != UINT32_MAX;
	}
	start[n] = ne;
	uint32_t *adj = arena_alloc(c->t, (ne + 1) * sizeof *adj);
	for (uint32_t f = 0, k = 0; f < n; f++) {
		for (uint32_t i = 0; i < img->fns[f].ncalls; i++)
			adj[k++] = img->fns[f].calls[i].fn;
		for (uint32_t i = 0; i < c->tp[f].n; i++) {
			uint32_t g = tail_of(c, f, &c->tp[f].ins[i]);
			if (g != UINT32_MAX)
				adj[k++] = g;
		}
	}
	/* Tarjan, iteratively: components complete callees first. */
	uint32_t *idx = arena_alloc(c->t, (n + 1) * sizeof *idx);
	uint32_t *low = arena_alloc(c->t, (n + 1) * sizeof *low);
	uint32_t *pos = arena_alloc(c->t, (n + 1) * sizeof *pos);
	uint8_t *on = arena_alloc(c->t, n + 1);
	uint32_t *stk = arena_alloc(c->t, (n + 1) * sizeof *stk), nstk = 0;
	uint32_t *dfs = arena_alloc(c->t, (n + 1) * sizeof *dfs), ndfs = 0;
	uint32_t counter = 1, nlist = 0;
	c->comp_start = arena_alloc(c->t, (n + 2) * sizeof *c->comp_start);
	c->comp_list = arena_alloc(c->t, (n + 1) * sizeof *c->comp_list);
	for (uint32_t r = 0; r < n; r++) {
		if (idx[r])
			continue;
		idx[r] = low[r] = counter++;
		pos[r] = start[r];
		stk[nstk++] = r;
		on[r] = 1;
		dfs[ndfs++] = r;
		while (ndfs) {
			uint32_t v = dfs[ndfs - 1];
			if (pos[v] < start[v + 1]) {
				uint32_t w = adj[pos[v]++];
				if (!idx[w]) {
					idx[w] = low[w] = counter++;
					pos[w] = start[w];
					stk[nstk++] = w;
					on[w] = 1;
					dfs[ndfs++] = w;
				} else if (on[w] && idx[w] < low[v]) {
					low[v] = idx[w];
				}
				continue;
			}
			ndfs--;
			if (ndfs && low[v] < low[dfs[ndfs - 1]])
				low[dfs[ndfs - 1]] = low[v];
			if (low[v] != idx[v])
				continue;
			c->comp_start[c->ncomp] = nlist;
			uint32_t w;
			do {
				w = stk[--nstk];
				on[w] = 0;
				c->si->p[w].comp = c->ncomp;
				c->comp_list[nlist++] = w;
			} while (w != v);
			c->ncomp++;
		}
	}
	c->comp_start[c->ncomp] = nlist;
	/* Recursive: more than one part, or a part that reaches itself. */
	for (uint32_t k = 0; k < c->ncomp; k++) {
		uint32_t s = c->comp_start[k], e = c->comp_start[k + 1];
		int rec = e - s > 1;
		for (uint32_t i = start[c->comp_list[s]]; !rec && i < start[c->comp_list[s] + 1]; i++)
			rec = adj[i] == c->comp_list[s];
		for (uint32_t m = s; m < e; m++)
			c->si->p[c->comp_list[m]].recursive = (uint8_t)rec;
	}
}

/* ---- attributes -------------------------------------------------------------- */

static struct node *attr_of(const struct node *fn, int kind)
{
	for (uint32_t i = 0; fn && fn->attrs && i < fn->attrs->n; i++)
		if (fn->attrs->list[i]->op == kind + 1)
			return fn->attrs->list[i];
	return NULL;
}

static struct node *named_arg(const struct node *at, const char *name)
{
	for (uint32_t i = 0; at && i < at->n; i++)
		if (at->list[i]->kind == N_NAMED_ARG && !strcmp(at->list[i]->name, name))
			return at->list[i]->a;
	return NULL;
}

static struct node *unparen_(struct node *x)
{
	while (x && x->kind == N_PAREN)
		x = x->a;
	return x;
}

/* #[recursive(max_depth = N)]: N, or 0. */
static uint32_t max_depth_of(const struct stack_fn *fn)
{
	/* a C call's stub: its extern declaration's bound on a cycle through
	 * the C code and the callbacks it may call (docs/cabi.md §7) */
	const struct ir_func *f = fn->ir ? fn->ir : fn->cfn;
	if (!f || !f->fn)
		return 0;
	struct node *v = unparen_(named_arg(attr_of(f->fn, ATTR_RECURSIVE), "max_depth"));
	uint64_t n;
	if (!v || v->kind != N_INT || int_literal(v, &n) != 0)
		return 0;
	return n > UINT32_MAX ? UINT32_MAX : (uint32_t)n;
}

/* #[isr(V, budget = …)]: the budget in cycles, -1 when none, -2 when
 * the expression is not a constant number of cycles or a duration. */
static int64_t budget_of(const struct stack_image *img, const struct stack_fn *fn, span *sp)
{
	struct node *at = fn->ir ? attr_of(fn->ir->fn, ATTR_ISR) : NULL;
	struct node *v = unparen_(named_arg(at, "budget"));
	if (!v)
		return -1;
	*sp = v->sp;
	static const struct {
		const char *unit;
		uint64_t per_s;   /* units in a second; 0: cycles */
	} units[] = {{"cycles", 0}, {"ns", 1000000000ull}, {"us", 1000000ull}, {"ms", 1000ull},
		     {"s", 1}};
	struct node *m = v->kind == N_CALL && v->n == 0 ? v->a : NULL;
	struct node *num = m && m->kind == N_MEMBER ? unparen_(m->a) : NULL;
	uint64_t n;
	if (!num || num->kind != N_INT || int_literal(num, &n) != 0)
		return -2;
	for (size_t k = 0; k < sizeof units / sizeof *units; k++) {
		if (strcmp(units[k].unit, m->name))
			continue;
		if (!units[k].per_s)
			return n > INT64_MAX ? INT64_MAX : (int64_t)n;
		/* n units at clock_hz, rounded down, without overflowing. */
		uint64_t hz = img->m->clock_hz, s = n / units[k].per_s, r = n % units[k].per_s;
		uint64_t c = sat_add(sat_mul(s, hz), sat_mul(r, hz) == STACK_INF ? STACK_INF
								 : r * hz / units[k].per_s);
		return c > INT64_MAX ? INT64_MAX : (int64_t)c;
	}
	return -2;
}

/* ---- gyr stack (docs/stack.md §3) -------------------------------------------- */

/* "a calls b, which calls a": a cycle through f inside its component. */
static void cycle_text(struct ctx *c, uint32_t f, char *buf, size_t size)
{
	const struct stack_image *img = c->img;
	uint32_t n = img->nfns, comp = P(c, f)->comp;
	uint32_t *prev = arena_alloc(c->t, (n + 1) * sizeof *prev);
	uint32_t *q = arena_alloc(c->t, (n + 1) * sizeof *q), qh = 0, qt = 0;
	for (uint32_t i = 0; i < n; i++)
		prev[i] = UINT32_MAX;
	q[qt++] = f;
	uint32_t last = UINT32_MAX;
	while (qh < qt && last == UINT32_MAX) {
		uint32_t v = q[qh++];
		for (uint32_t k = 0; k < img->fns[v].ncalls; k++) {
			uint32_t w = img->fns[v].calls[k].fn;
			if (P(c, w)->comp != comp)
				continue;
			if (w == f) {
				last = v;
				break;
			}
			if (prev[w] == UINT32_MAX) {
				prev[w] = v;
				q[qt++] = w;
			}
		}
	}
	/* The path f -> … -> last -> f, collected backwards. */
	uint32_t *path = arena_alloc(c->t, (n + 2) * sizeof *path), np = 0;
	for (uint32_t v = last; v != f && v != UINT32_MAX && np < n; v = prev[v])
		path[np++] = v;
	size_t len = (size_t)snprintf(buf, size, "%s calls ", img->fns[f].name);
	for (uint32_t k = np; k-- > 0 && len < size;)
		len += (size_t)snprintf(buf + len, size - len, "%s, which calls ", img->fns[path[k]].name);
	if (len < size)
		snprintf(buf + len, size - len, "%s", img->fns[f].name);
}

static int stack_depths(struct ctx *c)
{
	const struct stack_image *img = c->img;
	int errors = 0;
	for (uint32_t k = 0; k < c->ncomp; k++) {
		uint32_t s = c->comp_start[k], e = c->comp_start[k + 1];
		uint32_t f0 = c->comp_list[s];
		if (!P(c, f0)->recursive) {
			const struct stack_fn *fn = &img->fns[f0];
			struct stack_part *p = &c->si->p[f0];
			uint64_t most = p->maxargs;
			p->deep = -1;
			for (uint32_t i = 0; i < c->tp[f0].n; i++)
				if (c->tp[f0].ins[i].pushes > most)
					most = c->tp[f0].ins[i].pushes;
			for (uint32_t i = 0; i < fn->ncalls; i++) {
				uint64_t d = sat_add(fn->calls[i].args, P(c, fn->calls[i].fn)->depth);
				if (d > most) {
					most = d;
					p->deep = (int32_t)i;
				}
			}
			p->depth = sat_add(p->frame, most);
			/* A tail transfer runs the part there on this frame (a trap
			 * stub's rjmp to __trap, which calls the #[trap] hook). */
			for (uint32_t i = 0; i < c->tp[f0].n; i++) {
				uint32_t g = tail_of(c, f0, &c->tp[f0].ins[i]);
				if (g != UINT32_MAX && g != f0 && P(c, g)->comp != k &&
				    sat_add(p->frame, P(c, g)->depth) > p->depth)
					p->depth = sat_add(p->frame, P(c, g)->depth);
			}
			continue;
		}
		uint64_t sum = 0, out = 0;
		int32_t deep = -1;
		uint32_t deep_from = f0;
		for (uint32_t m = s; m < e; m++) {
			uint32_t g = c->comp_list[m];
			const struct stack_fn *fn = &img->fns[g];
			struct stack_part *p = &c->si->p[g];
			p->max_depth = max_depth_of(fn);
			if (!p->max_depth) {
				char text[512];
				cycle_text(c, g, text, sizeof text);
				const struct ir_func *at = fn->ir ? fn->ir : fn->cfn;
				span sp = at ? at->sp : (span){0, 0, 0};
				if (at)
					error_at(sp, "recursion without a bound: %s; #[recursive(max_depth = N)] tells "
						 "gyr stack how deep it goes", text);
				else
					error_plain("recursion without a bound: %s", text);
				errors++;
			}
			sum = sat_add(sum, sat_mul(p->max_depth ? p->max_depth : 1, p->frame + p->maxargs));
			for (uint32_t i = 0; i < fn->ncalls; i++) {
				uint32_t h = fn->calls[i].fn;
				if (P(c, h)->comp == k)
					continue;
				uint64_t d = sat_add(fn->calls[i].args, P(c, h)->depth);
				if (d > out) {
					out = d;
					deep = (int32_t)i;
					deep_from = g;
				}
			}
		}
		for (uint32_t m = s; m < e; m++) {
			struct stack_part *p = &c->si->p[c->comp_list[m]];
			p->depth = sat_add(sum, out);
			p->deep = c->comp_list[m] == deep_from ? deep : -1;
		}
	}
	return errors;
}

/* The interrupt entries: the parts the vectors lead to (other than the
 * startup), when the program binds a vector and so runs with interrupts
 * enabled. On AVR slot k of the table is vector k (slot 0 the reset); on
 * Thumb word k + 1 is vector k (word 0 the initial MSP, word 1 the reset). */
static void interrupt_entries(struct ctx *c)
{
	const struct stack_image *img = c->img;
	struct stack_info *si = c->si;
	int any = 0;
	for (uint32_t f = 0; f < img->nfns; f++)
		any |= img->fns[f].kind == STK_ISR;
	si->entries = arena_alloc(c->a, 4 * (img->m->nvectors + 1) * sizeof *si->entries);
	si->entry_vector = arena_alloc(c->a, 4 * (img->m->nvectors + 1) * sizeof *si->entry_vector);
	if (any && img->isa == STACK_RV32) {
		/* RV32 has no vector table: the trap entry calls each bound
		 * handler from its jump table (docs/rv32.md §4), and they are the
		 * entries */
		for (uint32_t f = 0; f < img->nfns && si->nentries < 4 * (img->m->nvectors + 1); f++)
			if (img->fns[f].kind == STK_ISR) {
				si->entry_vector[si->nentries] = img->fns[f].vector;
				si->entries[si->nentries++] = f;
			}
		return;
	}
	if (!any || !img->nfns || img->fns[0].kind != STK_VECTORS)
		return;
	const struct tpart *vt = &c->tp[0];
	uint32_t skip = img->isa == STACK_THUMB ? 1 : 0;
	for (uint32_t i = 1 + skip; i < vt->n && i - skip < img->m->nvectors; i++) {
		const struct tins *t = &vt->ins[i];
		if (t->kind != TI_JUMP && t->kind != TI_WORD)
			continue;
		uint32_t g = part_starting(c, t->target);
		if (g == UINT32_MAX || g == 0 || img->fns[g].kind == STK_INIT)
			continue;
		/* a vector both programs bind leads to a stub that jumps on to each
		 * core's handler (docs/cores.md §2): those are the entries */
		const struct tpart *dp = img->fns[g].name && !strncmp(img->fns[g].name, "__dispatch_", 11)
			? &c->tp[g] : NULL;
		for (uint32_t j = 0; j < (dp ? dp->n : 1); j++) {
			uint32_t h = g;
			if (dp) {
				if (dp->ins[j].kind != TI_JUMP)
					continue;
				h = part_starting(c, dp->ins[j].target);
				if (h == UINT32_MAX || h == g)
					continue;
			}
			int seen = 0;
			for (uint32_t k = 0; k < si->nentries; k++)
				seen |= si->entries[k] == h;
			if (seen || si->nentries >= 4 * (img->m->nvectors + 1))
				continue;
			si->entry_vector[si->nentries] = (int)(i - skip);
			si->entries[si->nentries++] = h;
		}
	}
}

/* The deepest depth of each part's body over every way it is reached
 * (docs/stack.md §3, for the side table), callers first. */
static void body_depths(struct ctx *c)
{
	const struct stack_image *img = c->img;
	struct stack_info *si = c->si;
	uint32_t n = img->nfns;
	int64_t *at = arena_alloc(c->t, (n + 1) * sizeof *at);
	int64_t *atmin = arena_alloc(c->t, (n + 1) * sizeof *atmin);
	uint8_t *ns = arena_alloc(c->t, n + 1);
	for (uint32_t f = 0; f < n; f++) {
		at[f] = atmin[f] = -1;
		si->p[f].body = STACK_NONE;
	}
	at[si->main_fn] = atmin[si->main_fn] = 0;
	for (int k = 1; k < 4; k++)   /* each other core's entry, on its own stack */
		if (img->core_part[k])
			at[img->core_part[k]] = atmin[img->core_part[k]] = 0;
	/* Does main reach a recursive component? (Components complete
	 * callees first, so walk them backwards: callers first.) */
	uint8_t *reach = arena_alloc(c->t, n + 1);
	reach[si->main_fn] = 1;
	for (uint32_t k = c->ncomp; k-- > 0;)
		for (uint32_t m = c->comp_start[k]; m < c->comp_start[k + 1]; m++) {
			uint32_t f = c->comp_list[m];
			if (!reach[f])
				continue;
			si->cyclic |= P(c, f)->recursive;
			for (uint32_t i = 0; i < img->fns[f].ncalls; i++)
				reach[img->fns[f].calls[i].fn] = 1;
			for (uint32_t m2 = c->comp_start[k]; m2 < c->comp_start[k + 1]; m2++)
				reach[c->comp_list[m2]] = 1;
		}
	for (uint32_t k = 0; k < si->nentries; k++) {
		uint32_t g = si->entries[k];
		at[g] = atmin[g] = (int64_t)(si->main_depth == STACK_INF ? 0 : si->main_depth);
		if (si->cyclic)
			ns[g] = 1;
	}
	for (uint32_t k = c->ncomp; k-- > 0;) {
		uint32_t s = c->comp_start[k], e = c->comp_start[k + 1];
		int rec = P(c, c->comp_list[s])->recursive, any = 0;
		for (uint32_t m = s; m < e; m++)
			any |= at[c->comp_list[m]] >= 0 || ns[c->comp_list[m]];
		if (!any)
			continue;
		for (uint32_t m = s; m < e; m++) {
			uint32_t f = c->comp_list[m];
			const struct stack_fn *fn = &img->fns[f];
			si->p[f].reached = 1;
			if (rec)
				ns[f] = 1;
			if (!ns[f] && at[f] >= 0) {
				si->p[f].body = at[f] + si->p[f].frame;
				si->p[f].fixed = atmin[f] == at[f];
			}
			for (uint32_t i = 0; i < fn->ncalls; i++) {
				uint32_t g = fn->calls[i].fn;
				if (ns[f]) {
					ns[g] = 1;
					continue;
				}
				int64_t d = si->p[f].body + (int64_t)fn->calls[i].args;
				int64_t dmin = si->p[f].fixed ? d : -2;   /* not fixed: never equal */
				if (d > at[g])
					at[g] = d;
				if (atmin[g] == -1 || dmin < atmin[g])
					atmin[g] = dmin;
			}
		}
	}
}

/* ---- gyr timing (docs/stack.md §4) ---------------------------------------------- */

struct tloop {
	uint32_t h;               /* head instruction */
	uint32_t *body;           /* instructions, h first */
	uint32_t nbody;
	/* The summary: leaving through each way out. */
	uint32_t *ex_to;
	uint64_t *ex_lo, *ex_hi;
	uint32_t nex;
	/* For the report. */
	uint64_t pass_lo, pass_hi;
	int64_t passes;           /* B, or -1 */
	uint8_t kind;             /* 0 counted, 1 at most, 2 unknown */
	uint32_t ir_head;         /* the record's head block, or UINT32_MAX */
};

struct ttime {
	uint64_t best, worst;
	int returns;
	const char *why;
	uint32_t why_at;          /* address of the reason, to pick the first */
	struct tloop *loops;
	uint32_t nloops;
};

static void reason(struct ctx *c, struct ttime *r, uint32_t at, const char *fmt, ...)
	DIAG_PRINTF(4, 5);

static void reason(struct ctx *c, struct ttime *r, uint32_t at, const char *fmt, ...)
{
	if (r->why && r->why_at <= at)
		return;
	char buf[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	r->why = arena_strndup(c->a, buf, strlen(buf));
	r->why_at = at;
}

/* The edges of part f's instructions, with the callees' cycles. */
static int img_rv(const struct ctx *c)
{
	return c->img->isa == STACK_RV32;
}

static void edges(struct ctx *c, uint32_t f, struct ttime *r)
{
	const struct stack_fn *fn = &c->img->fns[f];
	struct tpart *tp = &c->tp[f];
	uint32_t end = fn->addr + fn->size;
	int w = aw(c->img);
	for (uint32_t i = 0; i < tp->n; i++) {
		struct tins *t = &tp->ins[i];
		uint32_t next = t->addr + t->len;
		uint64_t cyc = t->cyc;
		uint32_t dest[2];
		uint64_t lo[2], hi[2];
		int nd = 0, ret = 0;
		switch (t->kind) {
		case TI_BRANCH: case TI_SKIP:
			dest[0] = next, lo[0] = hi[0] = cyc;
			dest[1] = t->target, lo[1] = hi[1] = t->cyc2;
			if (t->hi1 && t->kind == TI_BRANCH && img_rv(c))
				lo[0] = t->lo1, hi[0] = t->hi1;
			if (t->hi2)
				lo[1] = t->lo2, hi[1] = t->hi2;
			nd = 2;
			break;
		case TI_JUMP:
			dest[0] = t->target, lo[0] = hi[0] = cyc;
			nd = 1;
			break;
		case TI_CALL: {
			uint32_t to = t->target, g = part_starting(c, to);
			if (g == UINT32_MAX) {
				reason(c, r, t->addr, "a call at 0x%0*" PRIx32 " to 0x%0*" PRIx32 ", which "
				       "starts no function", w, t->addr, w, to);
				dest[0] = next, lo[0] = cyc, hi[0] = STACK_INF;
				nd = 1;
			} else if (P(c, g)->comp == P(c, f)->comp) {
				reason(c, r, t->addr, "recursive");
				dest[0] = next, lo[0] = cyc, hi[0] = STACK_INF;
				nd = 1;
			} else if (P(c, g)->status != STS_NORETURN) {
				if (P(c, g)->worst == STACK_INF)
					reason(c, r, t->addr, "calls %s, which is unbounded", c->img->fns[g].name);
				dest[0] = next;
				lo[0] = sat_add(cyc, P(c, g)->best);
				hi[0] = sat_add(cyc, P(c, g)->worst);
				nd = 1;
			}
			break;
		}
		case TI_RET:
			ret = 1;
			break;
		case TI_STOP: case TI_WORD:
			break;
		case TI_OPAQUE:
			reason(c, r, t->addr, "%s at 0x%0*" PRIx32 ", which the analysis cannot follow",
			       t->opaque, w, t->addr);
			if (next >= end) {   /* the part's last: an RV32 call stub's tail jump into C */
				t->n = 1;
				t->to[0] = TN_RET, t->lo[0] = cyc, t->hi[0] = STACK_INF;
				continue;
			}
			dest[0] = next, lo[0] = cyc, hi[0] = STACK_INF;
			nd = 1;
			break;
		default:
			dest[0] = next, lo[0] = hi[0] = cyc;
			if (t->hi1)
				lo[0] = t->lo1, hi[0] = t->hi1;
			nd = 1;
			break;
		}
		t->n = 0;
		if (ret) {
			t->to[0] = TN_RET;
			t->lo[0] = t->hi[0] = cyc;
			if (t->hi1)
				t->lo[0] = t->lo1, t->hi[0] = t->hi1;
			t->n = 1;
			continue;
		}
		for (int k = 0; k < nd; k++) {
			uint32_t to = dest[k];
			if (to >= fn->addr && to < end) {
				uint32_t idx = tp->at[(to - fn->addr) / 2];
				if (idx == UINT32_MAX) {
					reason(c, r, t->addr, "a jump at 0x%0*" PRIx32 " into the middle of an "
					       "instruction", w, t->addr);
					continue;
				}
				t->to[t->n] = idx, t->lo[t->n] = lo[k], t->hi[t->n] = hi[k];
				t->n++;
				continue;
			}
			/* A tail transfer: the part there runs and returns for us. */
			uint32_t g = part_starting(c, to);
			if (g == UINT32_MAX) {
				reason(c, r, t->addr, "a jump at 0x%0*" PRIx32 " to 0x%0*" PRIx32 ", which starts "
				       "no function", w, t->addr, w, to);
				t->to[t->n] = TN_RET, t->lo[t->n] = lo[k], t->hi[t->n] = STACK_INF;
				t->n++;
			} else if (P(c, g)->comp == P(c, f)->comp) {
				reason(c, r, t->addr, "recursive");
				t->to[t->n] = TN_RET, t->lo[t->n] = lo[k], t->hi[t->n] = STACK_INF;
				t->n++;
			} else if (P(c, g)->status != STS_NORETURN) {
				if (P(c, g)->worst == STACK_INF)
					reason(c, r, t->addr, "goes on in %s, which is unbounded", c->img->fns[g].name);
				t->to[t->n] = TN_RET;
				t->lo[t->n] = sat_add(lo[k], P(c, g)->best);
				t->hi[t->n] = sat_add(hi[k], P(c, g)->worst);
				t->n++;
			}
		}
	}
}

/* How often the back edges of the loop with head address `head` are
 * taken, from the records (docs/stack.md §4): *kind 0 counted, 1 at
 * most, 2 unknown. Also returns, through test_lo and test_hi (a byte
 * range) the instructions that may leave a counted loop. */
static int64_t loop_count(const struct stack_fn *fn, const struct tpart *tp, uint32_t head,
			  uint8_t *kind, uint32_t *test_lo, uint32_t *test_hi, uint32_t *ir_head)
{
	int64_t b = -1;
	int found = 0, bounded = 0, differ = 0, unknown = 0;
	*ir_head = UINT32_MAX;
	*test_lo = *test_hi = 0;
	for (uint32_t k = 0; k < fn->nloops; k++) {
		const struct stack_lrec *l = &fn->loops[k];
		if (l->start != head)
			continue;
		if (l->trips < 0) {
			unknown = 1;
			found = 1;
			if (l->ir_head != UINT32_MAX)
				*ir_head = l->ir_head;
			continue;
		}
		int64_t bk = l->ir_head == UINT32_MAX ? (l->trips > 0 ? l->trips - 1 : 0) : l->trips;
		if (found && !unknown && bk != b)
			differ = 1;
		if (bk > b)
			b = bk;
		bounded |= l->bound;
		if (l->ir_head != UINT32_MAX) {
			*ir_head = l->ir_head;
			for (uint32_t i = 0; i < fn->nblocks; i++)
				if (fn->blocks[i].ir == l->ir_head) {
					*test_lo = fn->blocks[i].start;
					*test_hi = fn->blocks[i].end;
				}
		} else if (!found || *test_hi == 0) {
			/* the backward branch: the instruction that ends the body */
			*test_lo = l->end >= 2 ? l->end - 2 : 0;
			for (uint32_t i = 0; i < tp->n; i++)
				if (tp->ins[i].addr + tp->ins[i].len == l->end)
					*test_lo = tp->ins[i].addr;
			*test_hi = l->end;
		}
		found = 1;
	}
	if (!found || unknown) {
		*kind = 2;
		return -1;
	}
	*kind = (uint8_t)(bounded || differ);
	return b;
}

/* Longest and shortest paths over one region: a loop's body (head h) or
 * the whole part (h = UINT32_MAX, entry 0). Inner loops are items
 * through their summaries. Fills the loop's summary, or for the whole
 * part its best and worst; returns -1 when the region still has a cycle. */
struct region {
	uint32_t *nodes;
	uint32_t n;
	uint32_t h;               /* the loop head, or UINT32_MAX */
	uint32_t entry;
};

struct dp {
	uint32_t n;               /* instructions */
	int32_t *owner;           /* the outermost summarised loop holding an instruction, -1 */
	struct tloop *loops;
	uint32_t *inreg;          /* region stamp per instruction */
	uint32_t stamp;
	uint64_t *dlo, *dhi;
	uint8_t *reached;
	uint32_t *indeg;
	uint32_t *queue;
	/* Ways out of the current region, by target (n: TN_RET). */
	uint64_t *xlo, *xhi;
	uint32_t *xstamp;
	uint32_t *xlist;
	uint32_t nx;
	uint8_t x_from_test;      /* every way out leaves from the count's test */
	uint64_t it_lo, it_hi;
	int it_any;
};

static uint32_t item_of(const struct dp *d, uint32_t i)
{
	return d->owner[i] < 0 ? i : d->loops[d->owner[i]].h;
}

/* Calls fn(d, item, to, lo, hi, from) for each way out of item. */
struct way {
	uint32_t to;
	uint64_t lo, hi;
	uint32_t from;            /* the instruction it leaves from, UINT32_MAX from a summary */
};

static uint32_t ways_of(const struct dp *d, const struct tpart *tp, uint32_t item, struct way *w,
			uint32_t cap)
{
	uint32_t n = 0;
	if (d->owner[item] < 0) {
		const struct tins *t = &tp->ins[item];
		for (uint32_t k = 0; k < t->n && n < cap; k++)
			w[n++] = (struct way){t->to[k], t->lo[k], t->hi[k], item};
		return n;
	}
	const struct tloop *l = &d->loops[d->owner[item]];
	for (uint32_t k = 0; k < l->nex && n < cap; k++)
		w[n++] = (struct way){l->ex_to[k], l->ex_lo[k], l->ex_hi[k], UINT32_MAX};
	return n;
}

static int region_dp(struct dp *d, const struct tpart *tp, const struct region *rg,
		     uint32_t test_lo, uint32_t test_hi, arena *t)
{
	d->stamp++;
	for (uint32_t k = 0; k < rg->n; k++)
		d->inreg[rg->nodes[k]] = d->stamp;
	d->nx = 0;
	d->x_from_test = 1;
	d->it_any = 0;
	d->it_lo = STACK_INF;
	d->it_hi = 0;
	uint32_t cap = 2;
	for (uint32_t k = 0; k < rg->n; k++)
		if (d->owner[rg->nodes[k]] >= 0 && d->loops[d->owner[rg->nodes[k]]].nex + 2 > cap)
			cap = d->loops[d->owner[rg->nodes[k]]].nex + 2;
	struct way *w = arena_alloc(t, cap * sizeof *w);
	/* Reachable items from the entry, then in-degrees (back edges to the
	 * head left out). */
	uint32_t qh = 0, qt = 0;
	for (uint32_t k = 0; k < rg->n; k++) {
		uint32_t i = rg->nodes[k];
		d->reached[i] = 0;
		d->indeg[i] = 0;
		d->dlo[i] = STACK_INF;
		d->dhi[i] = 0;
	}
	d->reached[rg->entry] = 1;
	d->queue[qt++] = rg->entry;
	while (qh < qt) {
		uint32_t it = d->queue[qh++];
		uint32_t nw = ways_of(d, tp, it, w, cap);
		for (uint32_t k = 0; k < nw; k++) {
			if (w[k].to == TN_RET || d->inreg[w[k].to] != d->stamp)
				continue;
			uint32_t to = item_of(d, w[k].to);
			if (to == rg->h)
				continue;
			d->indeg[to]++;
			if (!d->reached[to]) {
				d->reached[to] = 1;
				d->queue[qt++] = to;
			}
		}
	}
	uint32_t nitems = qt, done = 0;
	qh = qt = 0;
	d->queue[qt++] = rg->entry;
	d->dlo[rg->entry] = d->dhi[rg->entry] = 0;
	while (qh < qt) {
		uint32_t it = d->queue[qh++];
		done++;
		uint32_t nw = ways_of(d, tp, it, w, cap);
		for (uint32_t k = 0; k < nw; k++) {
			uint64_t lo = sat_add(d->dlo[it], w[k].lo), hi = sat_add(d->dhi[it], w[k].hi);
			uint32_t to = w[k].to;
			if (to != TN_RET && d->inreg[to] == d->stamp) {
				uint32_t ti = item_of(d, to);
				if (ti == rg->h) {           /* a back edge */
					d->it_any = 1;
					if (lo < d->it_lo)
						d->it_lo = lo;
					if (hi > d->it_hi)
						d->it_hi = hi;
					continue;
				}
				if (lo < d->dlo[ti])
					d->dlo[ti] = lo;
				if (hi > d->dhi[ti])
					d->dhi[ti] = hi;
				if (--d->indeg[ti] == 0)
					d->queue[qt++] = ti;
				continue;
			}
			/* A way out of the region. */
			uint32_t key = to == TN_RET ? d->n : to;
			if (w[k].from == UINT32_MAX || tp->ins[w[k].from].addr < test_lo ||
			    tp->ins[w[k].from].addr >= test_hi)
				d->x_from_test = 0;
			if (d->xstamp[key] != d->stamp) {
				d->xstamp[key] = d->stamp;
				d->xlo[key] = lo;
				d->xhi[key] = hi;
				d->xlist[d->nx++] = key;
			} else {
				if (lo < d->xlo[key])
					d->xlo[key] = lo;
				if (hi > d->xhi[key])
					d->xhi[key] = hi;
			}
		}
	}
	return done == nitems ? 0 : -1;
}

/* The cycles of part f (its callees done): best, worst, whether it
 * returns, why it is unbounded, and its loops for the report. */
static void time_part(struct ctx *c, uint32_t f, struct ttime *r)
{
	const struct stack_fn *fn = &c->img->fns[f];
	struct tpart *tp = &c->tp[f];
	arena *t = c->t;
	int aw_ = aw(c->img);
	memset(r, 0, sizeof *r);
	edges(c, f, r);
	uint32_t n = tp->n;
	if (!n) {
		r->returns = 0;
		return;
	}
	/* Depth-first from the entry: back edges and their heads. */
	uint8_t *color = arena_alloc(t, n + 1);
	uint32_t *stk = arena_alloc(t, (n + 1) * sizeof *stk), *pos = arena_alloc(t, (n + 1) * sizeof *pos);
	uint8_t *is_head = arena_alloc(t, n + 1);
	uint32_t *backsrc = arena_alloc(t, (2 * n + 1) * sizeof *backsrc), *backdst =
		arena_alloc(t, (2 * n + 1) * sizeof *backdst), nback = 0;
	uint32_t ns = 0;
	stk[ns++] = 0;
	color[0] = 1;
	pos[0] = 0;
	while (ns) {
		uint32_t v = stk[ns - 1];
		const struct tins *x = &tp->ins[v];
		if (pos[v] < x->n) {
			uint32_t w = x->to[pos[v]++];
			if (w == TN_RET)
				continue;
			if (color[w] == 1) {
				backsrc[nback] = v;
				backdst[nback++] = w;
				is_head[w] = 1;
			} else if (!color[w]) {
				color[w] = 1;
				pos[w] = 0;
				stk[ns++] = w;
			}
			continue;
		}
		color[v] = 2;
		ns--;
	}
	/* Predecessors among reached instructions (CSR). */
	uint32_t *pstart = arena_alloc(t, (n + 2) * sizeof *pstart);
	for (uint32_t i = 0; i < n; i++)
		if (color[i])
			for (uint32_t k = 0; k < tp->ins[i].n; k++)
				if (tp->ins[i].to[k] != TN_RET)
					pstart[tp->ins[i].to[k] + 1]++;
	for (uint32_t i = 0; i < n; i++)
		pstart[i + 1] += pstart[i];
	uint32_t *pfill = arena_alloc(t, (n + 1) * sizeof *pfill);
	uint32_t *pred = arena_alloc(t, (pstart[n] + 1) * sizeof *pred);
	for (uint32_t i = 0; i < n; i++)
		if (color[i])
			for (uint32_t k = 0; k < tp->ins[i].n; k++) {
				uint32_t w = tp->ins[i].to[k];
				if (w != TN_RET)
					pred[pstart[w] + pfill[w]++] = i;
			}
	/* Natural loops, one per head. */
	uint32_t nheads = 0;
	for (uint32_t i = 0; i < n; i++)
		nheads += is_head[i];
	struct tloop *loops = arena_alloc(t, (nheads + 1) * sizeof *loops);
	uint32_t nl = 0;
	uint32_t *mark = arena_alloc(t, (n + 1) * sizeof *mark), *q = arena_alloc(t, (n + 1) * sizeof *q);
	for (uint32_t h = 0; h < n; h++) {
		if (!is_head[h])
			continue;
		struct tloop *l = &loops[nl++];
		l->h = h;
		uint32_t qt = 0, stampv = nl;
		mark[h] = stampv;
		for (uint32_t k = 0; k < nback; k++)
			if (backdst[k] == h && mark[backsrc[k]] != stampv) {
				mark[backsrc[k]] = stampv;
				q[qt++] = backsrc[k];
			}
		for (uint32_t qh = 0; qh < qt; qh++)
			for (uint32_t k = pstart[q[qh]]; k < pstart[q[qh] + 1]; k++)
				if (mark[pred[k]] != stampv) {
					mark[pred[k]] = stampv;
					q[qt++] = pred[k];
				}
		l->body = arena_alloc(t, (qt + 1) * sizeof *l->body);
		l->body[l->nbody++] = h;
		for (uint32_t k = 0; k < qt; k++)
			l->body[l->nbody++] = q[k];
	}
	/* Innermost first: by body size (nested bodies are smaller). */
	for (uint32_t i = 1; i < nl; i++)
		for (uint32_t j = i; j > 0 && loops[j - 1].nbody > loops[j].nbody; j--) {
			struct tloop x = loops[j];
			loops[j] = loops[j - 1];
			loops[j - 1] = x;
		}
	struct dp d;
	memset(&d, 0, sizeof d);
	d.n = n;
	d.loops = loops;
	d.owner = arena_alloc(t, (n + 1) * sizeof *d.owner);
	for (uint32_t i = 0; i < n; i++)
		d.owner[i] = -1;
	d.inreg = arena_alloc(t, (n + 1) * sizeof *d.inreg);
	d.dlo = arena_alloc(t, (n + 1) * sizeof *d.dlo);
	d.dhi = arena_alloc(t, (n + 1) * sizeof *d.dhi);
	d.reached = arena_alloc(t, n + 1);
	d.indeg = arena_alloc(t, (n + 1) * sizeof *d.indeg);
	d.queue = arena_alloc(t, (n + 1) * sizeof *d.queue);
	d.xlo = arena_alloc(t, (n + 2) * sizeof *d.xlo);
	d.xhi = arena_alloc(t, (n + 2) * sizeof *d.xhi);
	d.xstamp = arena_alloc(t, (n + 2) * sizeof *d.xstamp);
	d.xlist = arena_alloc(t, (n + 2) * sizeof *d.xlist);
	int broken = 0;
	for (uint32_t li = 0; li < nl && !broken; li++) {
		struct tloop *l = &loops[li];
		/* Every way into the body goes through the head (reducible): the
		 * part's entry is no way in when the body holds it, so a body
		 * that holds the entry under another head (a loop entered in its
		 * middle, as a task's poll resumes into one) is no loop. */
		d.stamp++;
		for (uint32_t k = 0; k < l->nbody; k++) {
			d.inreg[l->body[k]] = d.stamp;
			if (l->body[k] == 0 && l->h != 0)
				broken = 1;
		}
		for (uint32_t k = 1; k < l->nbody && !broken; k++)
			for (uint32_t p = pstart[l->body[k]]; p < pstart[l->body[k] + 1]; p++)
				if (d.inreg[pred[p]] != d.stamp)
					broken = 1;
		if (broken)
			break;
		uint32_t head = tp->ins[l->h].addr, tlo, thi;
		l->passes = loop_count(fn, tp, head, &l->kind, &tlo, &thi, &l->ir_head);
		struct region rg = {l->body, l->nbody, l->h, l->h};
		if (region_dp(&d, tp, &rg, tlo, thi, t) != 0) {
			broken = 1;
			break;
		}
		if (l->kind == 0 && !d.x_from_test)
			l->kind = 1;
		l->pass_lo = d.it_any ? d.it_lo : 0;
		l->pass_hi = d.it_any ? d.it_hi : 0;
		uint64_t b = l->passes < 0 ? 0 : (uint64_t)l->passes;
		l->ex_to = arena_alloc(t, (d.nx + 1) * sizeof *l->ex_to);
		l->ex_lo = arena_alloc(t, (d.nx + 1) * sizeof *l->ex_lo);
		l->ex_hi = arena_alloc(t, (d.nx + 1) * sizeof *l->ex_hi);
		for (uint32_t k = 0; k < d.nx; k++) {
			uint32_t key = d.xlist[k];
			l->ex_to[k] = key == n ? TN_RET : key;
			if (l->kind == 0) {
				l->ex_lo[k] = sat_add(sat_mul(b, l->pass_lo), d.xlo[key]);
				l->ex_hi[k] = sat_add(sat_mul(b, l->pass_hi), d.xhi[key]);
			} else {
				l->ex_lo[k] = d.xlo[key];
				l->ex_hi[k] = l->kind == 1 ? sat_add(sat_mul(b, l->pass_hi), d.xhi[key])
					: STACK_INF;
			}
		}
		l->nex = d.nx;
		if (l->kind == 2 && d.nx) {
			if (l->ir_head != UINT32_MAX)
				reason(c, r, head, "the loop at 0x%0*" PRIx32 " (bb%" PRIu32 ") has no constant "
				       "trip count", aw_, head, l->ir_head);
			else
				reason(c, r, head, "the loop at 0x%0*" PRIx32 " has no constant trip count", aw_,
				       head);
		}
		for (uint32_t k = 0; k < l->nbody; k++)
			d.owner[l->body[k]] = (int32_t)li;
	}
	r->loops = loops;
	r->nloops = nl;
	if (!broken) {
		uint32_t *all = arena_alloc(t, (n + 1) * sizeof *all), na = 0;
		for (uint32_t i = 0; i < n; i++)
			if (color[i])
				all[na++] = i;
		struct region rg = {all, na, UINT32_MAX, 0};
		if (region_dp(&d, tp, &rg, 0, 0, t) != 0)
			broken = 1;
	}
	if (broken) {
		reason(c, r, 0, "its control flow has a cycle that is not a loop");
		r->returns = 1;
		r->best = 0;
		r->worst = STACK_INF;
		return;
	}
	if (d.xstamp[n] != d.stamp) {
		r->returns = 0;
		return;
	}
	r->returns = 1;
	r->best = d.xlo[n];
	r->worst = d.xhi[n];
}

static void timing(struct ctx *c)
{
	const struct stack_image *img = c->img;
	for (uint32_t k = 0; k < c->ncomp; k++)
		for (uint32_t m = c->comp_start[k]; m < c->comp_start[k + 1]; m++) {
			uint32_t f = c->comp_list[m];
			struct stack_part *p = &c->si->p[f];
			if (img->fns[f].kind == STK_VECTORS) {
				p->status = STS_NORETURN;
				continue;
			}
			struct ttime r;
			time_part(c, f, &r);
			p->best = r.best;
			p->worst = r.worst;
			p->loops = arena_alloc(c->a, (r.nloops + 1) * sizeof *p->loops);
			for (uint32_t j = 0; j < r.nloops; j++) {
				const struct tloop *l = &r.loops[j];
				struct stack_loop *o = &p->loops[p->nloops++];
				o->head = c->tp[f].ins[l->h].addr;
				o->passes = l->passes;
				o->kind = l->kind;
				o->pass_lo = l->pass_lo;
				o->pass_hi = l->pass_hi;
			}
			if (!r.returns) {
				p->status = STS_NORETURN;
				p->best = p->worst = 0;
			} else if (r.worst == STACK_INF) {
				p->status = STS_UNBOUNDED;
				p->why = r.why ? r.why : "unbounded";
			} else {
				p->status = r.best == r.worst ? STS_EXACT : STS_DATA;
			}
		}
}

/* The XIP lines each part and everything it calls or goes on in span
 * (docs/stack.md §10), with the lines of the flash constants their
 * literal pools name (§10.2): the misses it can take, since the model's
 * cache never drops a line. Parts in different components are summed (a
 * shared callee counts once per caller: an upper bound). A part whose sum
 * is 0 runs wholly from SRAM: resident, exact as computed. */
static void xip_lines(struct ctx *c)
{
	const struct stack_image *img = c->img;
	if (!img->xip_miss)
		return;
	uint32_t n = img->nfns;
	uint8_t *seen = arena_alloc(c->t, n + 1);
	uint32_t *stk = arena_alloc(c->t, (n + 1) * sizeof *stk);
	for (uint32_t f = 0; f < n; f++) {
		memset(seen, 0, n + 1);
		uint32_t ns = 0;
		uint64_t sum = 0;
		stk[ns++] = f;
		seen[f] = 1;
		while (ns) {
			uint32_t g = stk[--ns];
			sum += img->fns[g].lines + img->fns[g].data_lines;
			/* a part that does not return ends the path: none of its
			 * cycles, and so none of its misses, count (§4) */
			for (uint32_t i = 0; i < img->fns[g].ncalls; i++)
				if (!seen[img->fns[g].calls[i].fn] &&
				    c->si->p[img->fns[g].calls[i].fn].status != STS_NORETURN) {
					seen[img->fns[g].calls[i].fn] = 1;
					stk[ns++] = img->fns[g].calls[i].fn;
				}
			for (uint32_t i = 0; i < c->tp[g].n; i++) {
				uint32_t h = tail_of(c, g, &c->tp[g].ins[i]);
				if (h != UINT32_MAX && !seen[h] && c->si->p[h].status != STS_NORETURN) {
					seen[h] = 1;
					stk[ns++] = h;
				}
			}
		}
		c->si->p[f].lines = sum;
		c->si->p[f].resident = sum == 0;
		c->si->p[f].xip = sat_mul(sum, img->xip_miss);
	}
	/* why a part in SRAM is not resident: a flash constant, or the first
	 * call or tail transfer to a part that is not */
	for (uint32_t f = 0; f < n; f++) {
		const struct stack_fn *fn = &img->fns[f];
		struct stack_part *p = &c->si->p[f];
		if (p->resident || fn->lines)
			continue;
		char buf[256];
		buf[0] = 0;
		if (fn->data_lines)
			snprintf(buf, sizeof buf, "it reads the flash constant %s", fn->data_name);
		for (uint32_t i = 0; !buf[0] && i < fn->ncalls; i++) {
			uint32_t g = fn->calls[i].fn;
			if (!c->si->p[g].resident && c->si->p[g].status != STS_NORETURN)
				snprintf(buf, sizeof buf, "it calls %s, which %s", img->fns[g].name,
					 img->fns[g].lines ? "runs from XIP flash" : "is bounded");
		}
		for (uint32_t i = 0; !buf[0] && i < c->tp[f].n; i++) {
			uint32_t h = tail_of(c, f, &c->tp[f].ins[i]);
			if (h != UINT32_MAX && !c->si->p[h].resident && c->si->p[h].status != STS_NORETURN)
				snprintf(buf, sizeof buf, "it goes on in %s, which %s", img->fns[h].name,
					 img->fns[h].lines ? "runs from XIP flash" : "is bounded");
		}
		p->xip_why = arena_strndup(c->a, buf, strlen(buf));
	}
}

/* ---- the checks (docs/stack.md §3, §5) --------------------------------------------- */

static const char *vector_name(const struct stack_image *img, int v)
{
	return v >= 0 && (uint32_t)v < img->m->nvectors && img->m->vectors[v] ? img->m->vectors[v] : "?";
}

static int checks(struct ctx *c, int strict)
{
	const struct stack_image *img = c->img;
	struct stack_info *si = c->si;
	int errors = 0;
	/* With core blocks each core's stack ends at the next core's top
	 * (docs/cores.md §8). */
	for (int k = 0; k < 4; k++) {
		uint32_t top = k ? img->core_top[k] : img->stack_top;
		uint64_t d = k ? si->core_depth[k] : si->bound;
		if ((k && !img->core_part[k]) || !si->core_floor[k] || d == STACK_INF ||
		    si->core_floor[k] == img->statics_end || (uint64_t)top - si->core_floor[k] >= d)
			continue;
		error_plain("the worst-case stack of core %d (%" PRIu64 " bytes, gyr stack) does not fit "
			    "its %u bytes from 0x%08x down to %s at 0x%08x", k, d,
			    top - si->core_floor[k], top, img->limit[k] ? "its guard" : "the next core's stack",
			    si->core_floor[k]);
		errors++;
	}
	for (int k = 1; k < 4; k++)
		if (img->core_part[k] && si->core_floor[k] == img->statics_end &&
		    si->core_depth[k] != STACK_INF && img->statics_end + si->core_depth[k] > img->core_top[k]) {
			error_plain("the worst-case stack of core %d (%" PRIu64 " bytes, gyr stack) does "
				    "not fit above the statics, which end at 0x%08x", k, si->core_depth[k],
				    img->statics_end);
			errors++;
		}
	if (img->limit[0] && si->bound != STACK_INF && img->limit[0] + si->bound > img->stack_top) {
		error_plain("the worst-case stack (%" PRIu64 " bytes, gyr stack) does not fit the %u bytes "
			    "from 0x%08x down to its guard at 0x%08x", si->bound, img->stack_top - img->limit[0],
			    img->stack_top, img->limit[0]);
		errors++;
	} else if (si->bound != STACK_INF && img->statics_end + si->bound > img->stack_top) {
		error_plain("the worst-case stack (%" PRIu64 " bytes, gyr stack) and the statics (%u bytes) "
			    "do not fit the %u bytes of SRAM below the reserved bytes", si->bound, img->statics,
			    img->m->sram.size - img->reserved);
		errors++;
	}
	for (uint32_t f = 0; f < img->nfns; f++) {
		const struct stack_fn *fn = &img->fns[f];
		struct stack_part *p = &si->p[f];
		p->budget = -1;
		if (fn->kind != STK_ISR || !fn->ir)
			continue;
		span sp = fn->ir->sp;
		int64_t b = budget_of(img, fn, &sp);
		if (b == -2) {
			error_at(sp, "the budget of an #[isr] is a constant number of cycles, as in budget = "
				 "40.cycles()");
			errors++;
			continue;
		}
		p->budget = b;
		if (b < 0)
			continue;
		void (*report)(span, const char *, ...) = strict ? error_at : warning_at;
		const char *v = fn->ir->vector ? fn->ir->vector : vector_name(img, fn->vector);
		/* from XIP flash the worst case adds the misses (§10.2) */
		int bounded = img->xip_miss && !p->resident;
		uint64_t worst = bounded ? sat_add(p->worst, p->xip) : p->worst;
		if (p->status == STS_UNBOUNDED) {
			report(fn->ir->sp, "the isr %s (%s) has no bound on its cycles (%s), so its budget of "
			       "%" PRId64 " cycles cannot be checked", fn->name, v, p->why, b);
		} else if (bounded && strict && p->status != STS_NORETURN) {
			error_at(fn->ir->sp, "the isr %s (%s) has a budget of %" PRId64 " cycles, but %s, so "
				 "its cycles are only bounded (up to %" PRIu64 " with the misses of XIP flash); %s",
				 fn->name, v, b, p->xip_why ? p->xip_why : "it runs from XIP flash", worst,
				 fn->lines ? "mark it #[ram] to place it in SRAM, where its cycles are exact"
				 : "with --strict-timing what it runs must be in SRAM, as #[ram] places it");
		} else if (p->status != STS_NORETURN && worst > (uint64_t)b) {
			report(fn->ir->sp, "the isr %s (%s) takes %s%" PRIu64 " cycles%s, over its budget of "
			       "%" PRId64 " cycles", fn->name, v, p->status == STS_DATA || bounded ? "up to " : "",
			       worst, bounded ? " with the misses of XIP flash" : "", b);
		} else {
			continue;
		}
		if (strict)
			errors++;
	}
	return errors;
}

/* ---- the driver --------------------------------------------------------------------- */

/* The analysis of a neutral image: fills *si (in arena a). */
/* The interrupt entries ent[0..n)'s depth on top of a core's code: the
 * deepest one (one level), the deepest of each NVIC level with
 * priorities set (docs/stack.md §10), or the deepest of each priority the
 * analysis knows (§10.3). */
static uint64_t isr_sum(struct ctx *c, const uint32_t *ent, uint32_t n, uint32_t *deep,
			uint32_t *nlevels, struct stack_level **levels, uint32_t *nprio)
{
	const struct stack_image *img = c->img;
	struct stack_info *si = c->si;
	uint64_t depth = 0;
	*deep = UINT32_MAX;
	*levels = NULL;
	*nprio = 0;
	for (uint32_t k = 0; k < n; k++)
		if (*deep == UINT32_MAX || si->p[ent[k]].depth > depth) {
			depth = si->p[ent[k]].depth;
			*deep = ent[k];
		}
	*nlevels = n ? 1 : 0;
	if (img->nested && n > 1) {
		/* Priorities set: at most one handler per level is active, so
		 * the deepest entries of as many levels as the NVIC has
		 * (docs/stack.md §10). */
		uint32_t lim = 1u << img->m->cortex.prio_bits, used = 0;
		uint8_t *taken = arena_alloc(c->t, n + 1);
		memset(taken, 0, n + 1);
		uint64_t sum = 0;
		while (used < lim && used < n) {
			uint32_t best = UINT32_MAX;
			for (uint32_t k = 0; k < n; k++)
				if (!taken[k] && (best == UINT32_MAX ||
						  si->p[ent[k]].depth > si->p[ent[best]].depth))
					best = k;
			taken[best] = 1;
			sum = sat_add(sum, si->p[ent[best]].depth);
			used++;
		}
		depth = sum;
		*nlevels = used;
	}
	int prio = 0;
	for (uint32_t k = 0; k < n && bus_isa(img) && !img->nested; k++)
		prio |= img->fns[ent[k]].prio != 0;
	if (prio) {
		/* NVIC priorities the analysis knows (docs/stack.md §10.3): the
		 * device interrupts at 0, each priority executor at the
		 * manifest's. Entries of one priority do not preempt each other,
		 * and each priority preempts only the ones below it, so the worst
		 * case adds the deepest entry of each priority to main's. */
		struct stack_level *lv = arena_alloc(c->a, n * sizeof *lv);
		uint32_t np = 0;
		for (uint32_t k = 0; k < n; k++) {
			uint32_t g = ent[k];
			uint16_t pr = img->fns[g].prio;
			uint32_t at = 0;
			while (at < np && lv[at].prio < pr)
				at++;
			if (at < np && lv[at].prio == pr) {
				if (si->p[g].depth > lv[at].depth)
					lv[at] = (struct stack_level){pr, g, si->p[g].depth};
				continue;
			}
			memmove(lv + at + 1, lv + at, (np - at) * sizeof *lv);
			lv[at] = (struct stack_level){pr, g, si->p[g].depth};
			np++;
		}
		uint64_t sum = 0;
		for (uint32_t k = 0; k < np; k++)
			sum = sat_add(sum, lv[k].depth);
		depth = sum;
		*nlevels = np;
		*levels = lv;
		*nprio = np;
	}
	return depth;
}

static int analyse(const struct stack_image *img, struct stack_info *si, arena *a, uint32_t main_fn,
		   int strict)
{
	arena scratch = {0};
	struct ctx c;
	memset(&c, 0, sizeof c);
	c.img = img;
	c.a = a;
	c.t = &scratch;
	c.si = si;
	memset(si, 0, sizeof *si);
	si->img = img;
	uint32_t n = img->nfns;
	si->p = arena_alloc(c.a, (n + 1) * sizeof *si->p);
	si->main_fn = main_fn;
	si->isr_deep = UINT32_MAX;
	c.tp = arena_alloc(c.t, (n + 1) * sizeof *c.tp);
	c.part_at = arena_alloc(c.t, (img->size / 2 + 1) * sizeof *c.part_at);
	for (uint32_t w = 0; w <= img->size / 2; w++)
		c.part_at[w] = UINT32_MAX;
	c.part_at_ram = arena_alloc(c.t, (img->ram_size / 2 + 1) * sizeof *c.part_at_ram);
	for (uint32_t w = 0; w <= img->ram_size / 2; w++)
		c.part_at_ram[w] = UINT32_MAX;
	for (uint32_t f = 0; f < n; f++) {
		const struct stack_fn *fn = &img->fns[f];
		uint32_t off = fn->addr - img->base;
		if (fn->ram && fn->size && fn->addr - img->ram_base < img->ram_size)
			c.part_at_ram[(fn->addr - img->ram_base) / 2] = f;
		else if (fn->size && fn->addr >= img->base && off / 2 < img->size / 2 + 1 &&
			 c.part_at[off / 2] == UINT32_MAX)
			c.part_at[off / 2] = f;
		struct stack_part *p = &si->p[f];
		p->frame = fn->entry + fn->pushed + fn->locals;
		for (uint32_t i = 0; i < fn->ncalls; i++)
			if (fn->calls[i].args > p->maxargs)
				p->maxargs = fn->calls[i].args;
		p->budget = -1;
		decode_part(&c, f);
	}
	components(&c);
	int errors = stack_depths(&c);
	interrupt_entries(&c);
	/* micronucleus 1.x reaches the PCINT0 handler (vector 2) through its
	 * own, which pushes r28 and SREG beside the return address and pops
	 * them before it jumps on (docs/hw.md §3): at least 4 bytes. */
	si->forwarded = UINT32_MAX;
	for (uint32_t k = 0; k < si->nentries && img->micronucleus; k++) {
		uint32_t g = si->entries[k];
		if (img->fns[g].kind == STK_ISR && img->fns[g].vector == 2) {
			si->forwarded = g;
			if (si->p[g].depth < 4)
				si->p[g].depth = 4;
		}
	}
	si->main_depth = si->p[main_fn].depth;
	/* the other cores (docs/cores.md §8): each on its own stack, whose floor
	 * is the next top below it */
	for (int k = 0; k < 4; k++) {
		uint32_t top = k ? img->core_top[k] : img->stack_top, floor = img->statics_end;
		if (k && !img->core_part[k])
			continue;
		if (k)
			si->core_depth[k] = si->p[img->core_part[k]].depth;
		for (int j = 1; j < 4; j++)
			if (j != k && img->core_part[j] && img->core_top[j] < top && img->core_top[j] > floor)
				floor = img->core_top[j];
		if (img->limit[k])   /* the guard under the stack (docs/security.md §5) */
			floor = img->limit[k];
		si->core_floor[k] = floor;
	}
	/* each core's interrupt entries on its own stack (docs/cores.md §8):
	 * a handler is its program's; a part of no program (__bad_interrupt)
	 * is core 0's, and another core's when it takes interrupts of its own */
	uint32_t *ent = arena_alloc(c.t, (si->nentries + 1) * sizeof *ent);
	for (int k = 0; k < 4; k++) {
		uint32_t ne = 0, own = 0;
		for (uint32_t e = 0; e < si->nentries; e++) {
			const struct ir_func *f = img->fns[si->entries[e]].ir;
			own += f && f->core == k;
		}
		if (k && (!img->core_part[k] || !own))
			continue;
		for (uint32_t e = 0; e < si->nentries; e++) {
			const struct ir_func *f = img->fns[si->entries[e]].ir;
			if (f ? f->core == k : 1)
				ent[ne++] = si->entries[e];
		}
		if (k == 0) {
			si->isr_depth = isr_sum(&c, ent, ne, &si->isr_deep, &si->nlevels, &si->levels,
						 &si->nprio);
		} else {
			uint32_t deep, nl, np;
			struct stack_level *lv;
			si->core_isr[k] = isr_sum(&c, ent, ne, &deep, &nl, &lv, &np);
			si->core_isr_levels[k] = nl;
			si->core_depth[k] = sat_add(si->core_depth[k], si->core_isr[k]);
		}
	}
	si->bound = sat_add(si->main_depth, si->isr_depth);
	body_depths(&c);
	timing(&c);
	xip_lines(&c);
	if (!errors)
		errors += checks(&c, strict);
	arena_free(&scratch);
	return errors;
}

int stack_analyse(struct avr_image *img, uint32_t main_fn, int strict)
{
	arena *a = &img->a;
	struct stack_image *si_img = arena_alloc(a, sizeof *si_img);
	memset(si_img, 0, sizeof *si_img);
	si_img->isa = STACK_AVR;
	si_img->m = img->m;
	si_img->bytes = img->flash;
	si_img->base = 0;
	si_img->size = img->flash_size;
	si_img->stack_top = img->stack_top;
	si_img->statics_end = img->bss_start + img->bss_size;
	si_img->statics = img->data_size + img->bss_size;
	si_img->reserved = img->reserved;
	si_img->micronucleus = (uint8_t)img->micronucleus;
	struct stack_fn *fns = arena_alloc(a, (img->nfns + 1) * sizeof *fns);
	for (uint32_t f = 0; f < img->nfns; f++) {
		const struct avr_fn *s = &img->fns[f];
		struct stack_fn *d = &fns[f];
		d->name = s->name;
		d->ir = s->ir;
		d->kind = s->kind;
		d->vector = s->vector;
		d->addr = s->addr;
		d->size = s->size;
		d->entry = s->ret_addr;
		d->pushed = s->pushed;
		d->locals = s->locals;
		struct stack_call *cl = arena_alloc(a, (s->ncalls + 1) * sizeof *cl);
		for (uint32_t i = 0; i < s->ncalls; i++)
			cl[i] = (struct stack_call){s->calls[i].at, s->calls[i].fn, s->calls[i].args};
		d->calls = cl;
		d->ncalls = s->ncalls;
		struct stack_block *bl = arena_alloc(a, (s->nblocks + 1) * sizeof *bl);
		for (uint32_t i = 0; i < s->nblocks; i++)
			bl[i] = (struct stack_block){s->blocks[i].ir, s->blocks[i].start, s->blocks[i].end};
		d->blocks = bl;
		d->nblocks = s->nblocks;
		struct stack_lrec *lr = arena_alloc(a, (s->nloops + 1) * sizeof *lr);
		for (uint32_t i = 0; i < s->nloops; i++)
			lr[i] = (struct stack_lrec){s->loops[i].start, s->loops[i].end, s->loops[i].ir_head,
						    s->loops[i].trips, s->loops[i].bound};
		d->loops = lr;
		d->nloops = s->nloops;
	}
	si_img->fns = fns;
	si_img->nfns = img->nfns;
	struct stack_info *si = arena_alloc(a, sizeof *si);
	img->stack = si;
	int errors = analyse(si_img, si, a, main_fn, strict);
	/* The startup sets SP exactly when something beyond main's frame can
	 * be on the stack (docs/stack.md §3). */
	if (!errors && !si->cyclic)
		assert(img->sets_sp == (si->bound > img->fns[si->main_fn].locals &&
					(img->sp0 != img->sram_end - 1 || img->bootloader)));
	return errors;
}

/* The priority words the startup writes for the priority executors
 * (docs/exec.md §15.2): SHPR3 for PendSV, NVIC_IPRn for an interrupt,
 * each executor the program has; *n of them into w (addresses, values). */
static void executor_words(const struct thumb_image *img, uint32_t w[][2], uint32_t *n)
{
	const struct manifest *m = img->m;
	*n = 0;
	for (uint32_t f = 0; f < img->nfns; f++) {
		const struct ir_func *fn = img->fns[f].ir;
		if (!fn || !fn->exec || fn->exec > m->nexecutors)
			continue;
		const struct mf_executor *x = &m->executors[fn->exec - 1];
		uint32_t q = x->vector - 15;
		uint32_t at = x->vector == 13 ? 0xE000ED20u : 0xE000E400u + 4 * (q / 4);
		uint32_t v = x->vector == 13 ? (uint32_t)x->priority << 16
			: (uint32_t)x->priority << (8 * (q % 4));
		uint32_t k = 0;
		while (k < *n && w[k][0] != at)
			k++;
		if (k == *n) {
			if (*n == 2 * MF_MAX_EXECUTORS)
				continue;
			w[(*n)++][0] = at;
			w[k][1] = 0;
		}
		w[k][1] |= v;
	}
}

/* Does the program write an interrupt priority (NVIC_IPRn, SHPR2, SHPR3:
 * ARMv6-M's System Control Space, docs/stack.md §10)? Then interrupts may
 * nest, in an order the analysis does not know. The words the startup
 * writes for the priority executors are not such writes: the analysis
 * knows those priorities (§10.3). */
static int sets_priority(const struct thumb_image *img)
{
	uint32_t ew[2 * MF_MAX_EXECUTORS][2], nw = 0;
	executor_words(img, ew, &nw);
	for (uint32_t f = 0; f < img->nfns; f++) {
		const struct ir_func *fn = img->fns[f].ir;
		for (uint32_t b = 0; fn && b < fn->nblocks; b++)
			for (uint32_t i = 0; i < fn->blocks[b].n; i++) {
				const struct ir_insn *in = &fn->blocks[b].ins[i];
				if (!(in->op == IR_FIELD_RMW || (in->op == IR_STORE && in->space == IRS_IO)) ||
				    in->a[0].kind != IRO_IMM)
					continue;
				uint64_t a = (uint64_t)in->a[0].imm;
				int known = 0;
				for (uint32_t k = 0; k < nw && in->op == IR_STORE && in->a[1].kind == IRO_IMM; k++)
					known |= a == ew[k][0] && (uint64_t)in->a[1].imm == ew[k][1];
				if (!known && ((a >= 0xE000E400u && a < 0xE000E5F0u) ||
					       (a >= 0xE000ED1Cu && a < 0xE000ED24u)))
					return 1;
			}
	}
	return 0;
}

/* The XIP lines of the flash data part s's literal pools name (docs/stack.md
 * §10.2): each flash static an address in them falls in, once, and the
 * .data and .ramtext images the startup copies; the first static's name
 * for the reason. A read through a reference passed in is the caller's,
 * whose pool names the constant. */
/* A flash constant (or the load image of .data) the word v points into:
 * its lines, once (docs/stack.md §10.2). */
static void data_ref(const struct thumb_image *img, uint32_t v, uint8_t *seen, uint32_t line, struct stack_fn *d)
{
	uint32_t lo = 0, n = 0, idx = UINT32_MAX;
	for (uint32_t i = 0; i < img->nstatics && !n; i++) {
		const struct thumb_static *st = &img->statics[i];
		if (st->space == IRS_FLASH && st->size && v >= st->addr && v - st->addr < st->size)
			lo = st->addr, n = st->size, idx = i;
	}
	uint32_t imgs = img->data_size + img->ramtext_size;
	if (!n && imgs && v >= img->data_load && v - img->data_load < imgs)
		lo = img->data_load, n = imgs, idx = img->nstatics;
	if (!n || seen[idx])
		return;
	seen[idx] = 1;
	d->data_lines += (lo + n - 1) / line - lo / line + 1;
	if (!d->data_name)
		d->data_name = idx < img->nstatics ? img->statics[idx].name : ".data";
}

static void data_lines(const struct thumb_image *img, const struct thumb_fn *s, uint32_t line,
		       struct stack_fn *d)
{
	arena t = {0};
	uint8_t *seen = arena_alloc(&t, img->nstatics + 2);
	memset(seen, 0, img->nstatics + 2);
	for (uint32_t k = 0; k < s->npools; k++)
		for (uint32_t a = (s->pools[k].start + 3) & ~3u; a + 4 <= s->pools[k].end; a += 4) {
			const uint8_t *b = thumb_bytes_at(img, a);
			uint32_t v = b ? (uint32_t)(b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24) : 0;
			data_ref(img, v, seen, line, d);
		}
	/* RV32 (docs/rv32.md §6.2): an address is auipc and the addi or load
	 * after it */
	for (uint32_t a = s->addr; img->rv && a + 4 <= s->addr + s->size;) {
		const uint8_t *b = thumb_bytes_at(img, a), *c = thumb_bytes_at(img, a + 4);
		struct rv_insn x, y;
		rv_decode(b ? (uint32_t)(b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24) : 0, &x);
		if (x.size != 2 && x.size != 4)
			x.size = 2;
		if (x.op == RV_AUIPC && x.size == 4 && c) {
			rv_decode((uint32_t)(c[0] | c[1] << 8 | (a + 6 < s->addr + s->size ? c[2] << 16 |
				  (uint32_t)c[3] << 24 : 0)), &y);
			if (y.rs1 == x.rd && (y.op == RV_ADDI || (y.op >= RV_LB && y.op <= RV_LHU)))
				data_ref(img, a + ((uint32_t)x.imm << 12) + (uint32_t)y.imm, seen, line, d);
		}
		a += x.size;
	}
	/* an instance with a reference into flash (`f[flash]`, or one that
	 * absorbed such an instance on a part that reads flash and RAM
	 * alike, docs/passes.md §3) may read any flash constant: all their
	 * lines */
	int flash_ref = s->ir && (s->ir->flags & IRF_FLASHREF);
	for (uint32_t k = 0; s->ir && k < s->ir->nspaces; k++)
		flash_ref |= s->ir->spaces[k] == IRS_FLASH;
	for (uint32_t i = 0; flash_ref && i < img->nstatics; i++) {
		const struct thumb_static *st = &img->statics[i];
		if (st->space != IRS_FLASH || !st->size || seen[i])
			continue;
		seen[i] = 1;
		d->data_lines += (st->addr + st->size - 1) / line - st->addr / line + 1;
		if (!d->data_name)
			d->data_name = st->name;
	}
	arena_free(&t);
}

/* Is part g a function C may call on top of a C call (docs/stack.md §12):
 * a #[c_callback] fn, or an export in an image; a library's exports are
 * C's entry points, which its C calls back beyond the bound
 * (docs/export.md §2). */
static int on_c_call(const struct thumb_image *img, uint32_t g)
{
	const struct ir_func *f = img->fns[g].ir;
	return f && (f->flags & IRF_CCALLBACK) && !(img->lib && (f->flags & IRF_EXPORT));
}

int stack_analyse_thumb(struct thumb_image *img, uint32_t root, int strict)
{
	arena *a = &img->a;
	struct stack_image *si_img = arena_alloc(a, sizeof *si_img);
	memset(si_img, 0, sizeof *si_img);
	const struct manifest *m = img->m;
	si_img->isa = img->rv ? STACK_RV32 : STACK_THUMB;
	si_img->rv_timing = img->rv_timing;
	si_img->m = m;
	si_img->bytes = img->bytes;
	si_img->base = img->base;
	si_img->size = img->size;
	si_img->stack_top = img->stack_top;
	si_img->statics_end = img->bss_start + img->bss_size;
	/* the code in SRAM lies above the statics (docs/thumb.md §15) */
	si_img->ram_bytes = img->ramtext_size ? img->bytes + thumb_image_off(img, img->ramtext_load) : NULL;
	si_img->ram_base = thumb_ramtext_exec(img);
	si_img->ram_size = img->ramtext_size;
	si_img->statics = img->data_size + img->bss_size;
	if (img->ramtext_size) {
		si_img->statics_end = img->ramtext_start + img->ramtext_size;
		si_img->statics += img->ramtext_size;
	}
	si_img->reserved = img->reserved;
	si_img->nested = (uint8_t)sets_priority(img);
	si_img->v8m = img->v8m;
	si_img->fp = img->uses_fp;
	si_img->core_line = (const char (*)[224])img->core_line;
	for (int k = 0; k < 4; k++) {
		si_img->core_part[k] = img->core_part[k];
		si_img->core_top[k] = img->core_top[k];
		si_img->limit[k] = img->guard ? img->guard->limit[k] : 0;
	}
	/* The cache of the region the code runs from (docs/sim_cm.md §6). */
	const struct mf_region *xip = NULL;
	for (uint32_t r = 0; r < m->nregions; r++)
		if (img->base >= m->regions[r].start && img->base - m->regions[r].start < m->regions[r].size)
			xip = &m->regions[r];
	if (xip && xip->miss && xip->line) {
		si_img->xip_miss = (uint16_t)xip->miss;
		si_img->xip_line = (uint16_t)xip->line;
	}
	struct stack_fn *fns = arena_alloc(a, (img->nfns + 1) * sizeof *fns);
	for (uint32_t f = 0; f < img->nfns; f++) {
		const struct thumb_fn *s = &img->fns[f];
		struct stack_fn *d = &fns[f];
		d->name = s->name;
		d->ir = s->ir;
		d->cfn = s->cfn;
		d->kind = s->kind;
		d->vector = s->vector;
		d->addr = s->addr;
		d->size = s->size;
		/* An ISR's exception frame, and the 4 bytes the core may leave
		 * below it to realign it (docs/sim_cm.md §4). */
		d->entry = s->exc_frame ? s->exc_frame + (img->rv ? 0 : 4) : 0;
		/* its priority: a priority executor's from the manifest, a device
		 * interrupt's the reset's 0 (docs/stack.md §10.3) */
		if (s->ir && s->ir->exec && s->ir->exec <= m->nexecutors)
			d->prio = m->executors[s->ir->exec - 1].priority;
		d->pushed = s->pushed;
		d->locals = s->locals;
		d->c_bound = s->c_bound;
		d->ram = s->ram;
		if (si_img->xip_line && s->size && !s->ram)
			d->lines = (s->addr + s->size - 1) / si_img->xip_line - s->addr / si_img->xip_line + 1;
		if (si_img->xip_line)
			data_lines(img, s, si_img->xip_line, d);
		/* the call of a C function may call every #[c_callback] fn on top
		 * of the C code's own stack (docs/stack.md §13): a call of each;
		 * none for a #[c_leaf] function */
		uint32_t ncb = 0;
		int leaf = s->cfn && (s->cfn->flags & IRF_CLEAF);
		for (uint32_t g = 0; s->kind == THF_CCALL && !leaf && g < img->nfns; g++)
			ncb += on_c_call(img, g);
		struct stack_call *cl = arena_alloc(a, (s->ncalls + ncb + 1) * sizeof *cl);
		for (uint32_t i = 0; i < s->ncalls; i++)
			cl[i] = (struct stack_call){s->calls[i].at, s->calls[i].fn, 0};
		d->ncalls = s->ncalls;
		for (uint32_t g = 0; ncb && g < img->nfns; g++)
			if (on_c_call(img, g))
				cl[d->ncalls++] = (struct stack_call){s->addr, g, s->c_bound};
		d->calls = cl;
		struct stack_block *bl = arena_alloc(a, (s->nblocks + 1) * sizeof *bl);
		for (uint32_t i = 0; i < s->nblocks; i++)
			bl[i] = (struct stack_block){s->blocks[i].ir, s->blocks[i].start, s->blocks[i].end};
		d->blocks = bl;
		d->nblocks = s->nblocks;
		struct stack_lrec *lr = arena_alloc(a, (s->nloops + 1) * sizeof *lr);
		for (uint32_t i = 0; i < s->nloops; i++)
			lr[i] = (struct stack_lrec){s->loops[i].start, s->loops[i].end, s->loops[i].ir_head,
						    s->loops[i].trips, s->loops[i].bound};
		d->loops = lr;
		d->nloops = s->nloops;
		struct stack_range *pr = arena_alloc(a, (s->npools + 1) * sizeof *pr);
		for (uint32_t i = 0; i < s->npools; i++)
			pr[i] = (struct stack_range){s->pools[i].start, s->pools[i].end};
		d->pools = pr;
		d->npools = s->npools;
		d->unal = s->unal;
		d->nunal = s->nunal;
	}
	/* Every other part a vector word leads to (__bad_interrupt) is entered
	 * by an exception too. */
	for (uint32_t w = 2; img->nfns && img->fns[0].kind == THF_VECTORS && w < img->vec_words; w++) {
		const uint8_t *b = img->bytes + 4 * w;
		uint32_t to = (uint32_t)(b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24) & ~1u;
		for (uint32_t f = 1; f < img->nfns; f++)
			if (fns[f].addr == to && fns[f].kind != STK_INIT && !fns[f].entry)
				fns[f].entry = img->uses_fp ? 108 : 36;   /* the extended frame in an FP image */
	}
	si_img->fns = fns;
	si_img->nfns = img->nfns;
	struct stack_info *si = arena_alloc(a, sizeof *si);
	img->stack = si;
	int errors = analyse(si_img, si, a, root, strict);
	img->stack_bound = si->bound == STACK_INF ? 0 : si->bound;
	for (int k = 0; k < 4; k++)
		img->core_bound[k] = si->core_depth[k] == STACK_INF ? 0 : si->core_depth[k];
	return errors;
}

/* ---- the reports ------------------------------------------------------------------- */

static void frame_text(const struct stack_image *img, const struct stack_fn *fn, uint32_t args,
		       int isr, char *buf, size_t size)
{
	size_t len = 0;
	buf[0] = 0;
	if (args)
		len += (size_t)snprintf(buf + len, size - len, "%u stack argument%s", args,
					args == 1 ? "" : "s");
	if (fn->entry && len < size) {
		if (img->isa == STACK_RV32)
			len += (size_t)snprintf(buf + len, size - len, "%s%u trap entry frame", len ? ", " : "",
						fn->entry);
		else if (img->isa == STACK_THUMB)
			len += (size_t)snprintf(buf + len, size - len, "%s%u exception frame (4 of them "
						"realignment)", len ? ", " : "", fn->entry);
		else
			len += (size_t)snprintf(buf + len, size - len, "%s%u %sreturn address",
						len ? ", " : "", fn->entry, isr ? "interrupt " : "");
	}
	if (fn->pushed && len < size)
		len += (size_t)snprintf(buf + len, size - len, "%s%u pushed", len ? ", " : "", fn->pushed);
	if (fn->locals && len < size)
		len += (size_t)snprintf(buf + len, size - len, "%s%u locals", len ? ", " : "", fn->locals);
	if (!len)
		snprintf(buf, size, "no frame");
}

/* A recursive component, one line: each member × its max_depth (docs/
 * stack.md §3). Returns its bytes; *next and *nargs: the call out of it
 * the deepest path takes (UINT32_MAX: none). */
static uint64_t print_comp(const struct stack_info *si, uint32_t comp, uint32_t args,
			   uint32_t *next, uint32_t *nargs, FILE *out)
{
	const struct stack_image *img = si->img;
	uint64_t sum = 0;
	size_t len = 0, tl = 0;
	char names[256], terms[256];
	names[0] = terms[0] = 0;
	*next = UINT32_MAX;
	*nargs = 0;
	for (uint32_t g = 0; g < img->nfns; g++) {
		const struct stack_part *q = &si->p[g];
		if (q->comp != comp)
			continue;
		uint32_t md = q->max_depth ? q->max_depth : 1;
		sum += (uint64_t)md * (q->frame + q->maxargs);
		if (len < sizeof names)
			len += (size_t)snprintf(names + len, sizeof names - len, "%s%s ×%u", len ? ", " : "",
						img->fns[g].name, md);
		if (tl < sizeof terms)
			tl += (size_t)snprintf(terms + tl, sizeof terms - tl, "%s%u × %u", tl ? " + " : "",
					       md, q->frame + q->maxargs);
		if (q->deep >= 0) {
			*next = img->fns[g].calls[q->deep].fn;
			*nargs = img->fns[g].calls[q->deep].args;
		}
	}
	char pre[48] = "";
	if (args)
		snprintf(pre, sizeof pre, "%u stack argument%s, ", args, args == 1 ? "" : "s");
	fprintf(out, "  %5" PRIu64 "  %-15s %srecursive: %s bytes (each activation's frame and the "
		"stack arguments it pushes)\n", sum + args, names, pre, terms);
	return sum;
}

/* The path from root that reaches its depth; marks the recursive
 * components it shows. */
static void print_path(const struct stack_info *si, uint32_t root, int isr, uint8_t *shown, FILE *out)
{
	const struct stack_image *img = si->img;
	uint32_t f = root, args = 0;
	for (uint32_t steps = 0; steps <= img->nfns; steps++) {
		const struct stack_part *p = &si->p[f];
		char text[160];
		if (p->recursive) {
			uint32_t next, nargs;
			print_comp(si, p->comp, args, &next, &nargs, out);
			shown[p->comp] = 1;
			if (next == UINT32_MAX)
				return;
			f = next;
			args = nargs;
			continue;
		}
		frame_text(img, &img->fns[f], args, isr && f == root, text, sizeof text);
		uint64_t own = p->frame + args;
		if (p->deep < 0 && p->maxargs && img->fns[f].kind != STK_CCALL) {   /* (C) below */
			own += p->maxargs;
			snprintf(text + strlen(text), sizeof text - strlen(text),
				 ", %u bytes of stack arguments for a call", p->maxargs);
		}
		fprintf(out, "  %5" PRIu64 "  %-15s %s\n", own, img->fns[f].name, text);
		if (img->fns[f].kind == STK_CCALL) {
			/* the C code: the bound its declaration or [c] gives (docs/stack.md §13) */
			fprintf(out, "  %5" PRIu32 "  %-15s the C function's stack bound (#[stack_bound] or "
				"[c] stack_bound)\n", img->fns[f].c_bound, "(C)");
			if (p->deep < 0)
				return;
			f = img->fns[f].calls[p->deep].fn;   /* a callback C calls on top of it */
			args = 0;
			continue;
		}
		/* The deepest way on: a call, or on Thumb a tail transfer (the
		 * startup falling into main). */
		if (p->deep >= 0) {
			args = img->fns[f].calls[p->deep].args;
			f = img->fns[f].calls[p->deep].fn;
			continue;
		}
		uint32_t g = UINT32_MAX;
		for (uint32_t k = 0; bus_isa(img) && k < img->nfns; k++) {
			const struct stack_fn *h = &img->fns[k];
			if (h->addr == img->fns[f].addr + img->fns[f].size && img->fns[f].kind == STK_INIT &&
			    si->p[k].depth + p->frame == p->depth && p->depth > p->frame)
				g = k;
		}
		if (g == UINT32_MAX)
			return;
		args = 0;
		f = g;
	}
}

/* An interrupt entry by what enters it: "isr V", "executor high (PENDSV)",
 * or the part's name (__bad_interrupt). */
static void entry_text(const struct stack_image *img, uint32_t g, char *buf, size_t n)
{
	const struct stack_fn *fn = &img->fns[g];
	const char *v = fn->ir && fn->ir->vector ? fn->ir->vector : vector_name(img, fn->vector);
	if (fn->kind == STK_ISR && fn->ir && fn->ir->exec)
		snprintf(buf, n, "executor %s (%s)", fn->ir->exec == 1 ? "high" : "mid", v);
	else if (fn->kind == STK_ISR)
		snprintf(buf, n, "isr %s", v);
	else
		snprintf(buf, n, "%s", fn->name);
}

void stack_print_cores(const struct manifest *m, const uint32_t core_part[4], const char (*lines)[224], FILE *out)
{
	if (!m || m->ncores < 2)
		return;
	for (int k = 1; k < 4; k++)
		if (core_part[k])
			return;   /* core blocks: their own lines */
	for (uint32_t k = 0; k < m->ncores; k++) {
		const struct mf_core *c = &m->cores[k];
		const struct mf_region *r = &m->regions[c->ram];
		if (!k) {
			fprintf(out, "core %-4s the image above: starts at reset, %" PRIu64 " Hz, ram %s\n", c->name,
				c->clock_hz, r->name);
			continue;
		}
		if (lines && k < 4 && lines[k][0]) {   /* its image (docs/cores.md §11) */
			fprintf(out, "%s\n", lines[k]);
			continue;
		}
		fprintf(out, "core %-4s no program (no core %s { } block): ", c->name, c->name);
		if (c->loaded_by >= 0)
			fprintf(out, "loaded by %s via %s into %s, ", m->cores[c->loaded_by].name, c->via, r->name);
		fprintf(out, "%u bytes, %" PRIu64 " Hz, tier %u, the %s executor\n", r->size, c->clock_hz, c->tier,
			c->exec_full ? "full" : "micro");
	}
}

void stack_print(const struct stack_info *si, FILE *out)
{
	const struct stack_image *img = si->img;
	arena a = {0};
	uint8_t *shown = arena_alloc(&a, img->nfns + 1);
	int w = aw(img);
	fprintf(out, "stack of main: %" PRIu64 " bytes\n", si->main_depth);
	print_path(si, si->main_fn, 0, shown, out);
	for (uint32_t k = 0; k < si->nentries; k++) {
		uint32_t g = si->entries[k];
		const struct stack_fn *fn = &img->fns[g];
		char on[16] = "";   /* another core's handler (docs/cores.md §8) */
		if (fn->ir && fn->ir->core)
			snprintf(on, sizeof on, ", core %u", fn->ir->core);
		if (fn->kind == STK_ISR && fn->ir && fn->ir->exec)   /* docs/stack.md §10.3 */
			fprintf(out, "stack of executor %s (%s, vector %d%s): %" PRIu64 " bytes\n",
				fn->ir->exec == 1 ? "high" : "mid", fn->ir->vector, fn->vector, on,
				si->p[g].depth);
		else if (fn->kind == STK_ISR)
			fprintf(out, "stack of isr %s (vector %d%s): %" PRIu64 " bytes\n",
				fn->ir && fn->ir->vector ? fn->ir->vector : vector_name(img, fn->vector),
				fn->vector, on, si->p[g].depth);
		else
			fprintf(out, "stack of %s (unused vectors): %" PRIu64 " bytes\n", fn->name,
				si->p[g].depth);
		if (g == si->forwarded)
			fprintf(out, "%7u  micronucleus's PCINT0 forwarder: return address, r28 and SREG\n", 4u);
		print_path(si, g, 1, shown, out);
	}
	/* The other recursive components, off the deepest paths. */
	for (uint32_t f = 0; f < img->nfns; f++) {
		const struct stack_part *p = &si->p[f];
		if (!p->recursive || !p->reached || shown[p->comp])
			continue;
		uint32_t next, nargs;
		fprintf(out, "recursion off the deepest paths: %" PRIu64 " bytes with what it calls\n",
			p->depth);
		print_comp(si, p->comp, 0, &next, &nargs, out);
		shown[p->comp] = 1;
	}
	if (si->nprio) {
		/* docs/stack.md §10.3: each priority, the most urgent first, with
		 * its deepest entry and what it can have on top of it */
		fprintf(out, "priorities (NVIC), the most urgent first: an entry is preempted only by "
			"those above it\n");
		uint64_t above = 0;
		for (uint32_t k = 0; k < si->nprio; k++) {
			const struct stack_level *L = &si->levels[k];
			char what[96];
			entry_text(img, L->entry, what, sizeof what);
			above = sat_add(above, L->depth);
			fprintf(out, "  0x%02x    %-34s %4" PRIu64 " bytes, %4" PRIu64 " with those above\n",
				L->prio, what, L->depth, above);
		}
		fprintf(out, "  thread  %-34s %4" PRIu64 " bytes, %4" PRIu64 " with those above\n", "main",
			si->main_depth, si->bound);
		fprintf(out, "worst case %" PRIu64 " bytes: main %" PRIu64, si->bound, si->main_depth);
		for (uint32_t k = si->nprio; k-- > 0;) {
			char what[96];
			entry_text(img, si->levels[k].entry, what, sizeof what);
			fprintf(out, " + %s %" PRIu64, what, si->levels[k].depth);
		}
		fprintf(out, " (%u priorities nested)\n", si->nprio);
	} else if (si->isr_deep == UINT32_MAX) {
		fprintf(out, "worst case %" PRIu64 " bytes: main (no interrupts)\n", si->bound);
	} else if (si->nlevels > 1) {
		fprintf(out, "worst case %" PRIu64 " bytes: main %" PRIu64 " + the %u deepest interrupt "
			"entries %" PRIu64 " (the program sets priorities: up to %u nested levels)\n", si->bound,
			si->main_depth, si->nlevels, si->isr_depth, 1u << img->m->cortex.prio_bits);
	} else {
		const struct stack_fn *fn = &img->fns[si->isr_deep];
		char what[96];
		if (fn->kind == STK_ISR)
			snprintf(what, sizeof what, "isr %s",
				 fn->ir && fn->ir->vector ? fn->ir->vector : vector_name(img, fn->vector));
		else
			snprintf(what, sizeof what, "%s", fn->name);
		fprintf(out, "worst case %" PRIu64 " bytes: main %" PRIu64 " + %s %" PRIu64 " (one interrupt "
			"level)\n", si->bound, si->main_depth, what, si->isr_depth);
	}
	uint32_t end = img->statics_end;
	int cores = 0;
	for (int k = 1; k < 4; k++)
		cores |= img->core_part[k] != 0;
	if (!cores) {
		if (img->limit[0])
			end = img->limit[0];
		fprintf(out, "stack from 0x%0*x down to 0x%0*" PRIx64 "; %s 0x%0*x, %" PRId64
			" bytes spare\n", w, img->stack_top, w, (uint64_t)img->stack_top - si->bound,
			img->limit[0] ? "its guard ends at" : "statics end at", w, end,
			(int64_t)img->stack_top - (int64_t)si->bound - (int64_t)end);
		stack_print_cores(img->m, img->core_part, img->core_line, out);
		arena_free(&a);
		return;
	}
	/* docs/cores.md §8: each other core's deepest path, then one line per
	 * core against its own stack */
	for (int k = 1; k < 4; k++) {
		if (!img->core_part[k])
			continue;
		uint64_t own = si->core_depth[k] == STACK_INF ? STACK_INF : si->core_depth[k] - si->core_isr[k];
		fprintf(out, "stack of core %d: %" PRIu64 " bytes\n", k, own);
		print_path(si, img->core_part[k], 0, shown, out);
		if (si->core_isr_levels[k])   /* its own interrupts (docs/cores.md §8) */
			fprintf(out, "worst case of core %d %" PRIu64 " bytes: core %d %" PRIu64 " + its "
				"interrupt entries %" PRIu64 " (%u level%s)\n", k, si->core_depth[k], k, own,
				si->core_isr[k], si->core_isr_levels[k], si->core_isr_levels[k] == 1 ? "" : "s");
	}
	for (int k = 0; k < 4; k++) {
		if (k && !img->core_part[k])
			continue;
		uint32_t top = k ? img->core_top[k] : img->stack_top, floor = si->core_floor[k];
		uint64_t d = k ? si->core_depth[k] : si->bound;
		fprintf(out, "core %d: %" PRIu64 " bytes, stack from 0x%0*x down to 0x%0*" PRIx64 "; %s "
			"0x%0*x, %" PRId64 " bytes spare\n", k, d, w, top, w, (uint64_t)top - d,
			img->limit[k] ? "its guard ends at" : floor == end ? "statics end at"
			: "the next core's stack at", w, floor,
			(int64_t)top - (int64_t)d - (int64_t)floor);
	}
	arena_free(&a);
}

/* Is part p only bounded from XIP flash (docs/stack.md §10.2)? */
static int xip_bounded(const struct stack_info *si, const struct stack_part *p)
{
	return si && si->img->xip_miss && !p->resident && (p->status == STS_EXACT || p->status == STS_DATA);
}

static void cycles_text(const struct stack_info *si, const struct stack_part *p, char *best,
			char *worst, size_t size)
{
	if (p->status == STS_NORETURN) {
		snprintf(best, size, "-");
		snprintf(worst, size, "-");
		return;
	}
	snprintf(best, size, "%" PRIu64, p->best);
	if (p->worst == STACK_INF)
		snprintf(worst, size, "-");
	else
		snprintf(worst, size, "%" PRIu64, xip_bounded(si, p) ? sat_add(p->worst, p->xip) : p->worst);
}

/* "bounded (XIP miss cost N: L lines[; why])" (docs/stack.md §10.2). */
static void bounded_text(const struct stack_info *si, const struct stack_part *p, char *buf, size_t size)
{
	snprintf(buf, size, "bounded (XIP miss cost %" PRIu64 ": %" PRIu64 " line%s%s%s)", p->xip, p->lines,
		 p->lines == 1 ? "" : "s", p->xip_why ? "; " : "", p->xip_why ? p->xip_why : "");
	(void)si;
}

static void timing_line(const struct stack_info *si, uint32_t f, FILE *out)
{
	const struct stack_part *p = &si->p[f];
	char b[24], w[24], bt[320];
	cycles_text(si, p, b, w, sizeof b);
	static const char *const st[] = {"exact", "data-dependent", "unbounded", "does not return"};
	const char *s = st[p->status];
	if (xip_bounded(si, p)) {
		bounded_text(si, p, bt, sizeof bt);
		s = bt;
	}
	fprintf(out, "  %7s %7s  %-20s %s%s%s\n", b, w, si->img->fns[f].name, s,
		p->status == STS_UNBOUNDED ? ": " : "", p->status == STS_UNBOUNDED ? p->why : "");
}

static void isr_lines(const struct stack_info *si, FILE *out)
{
	const struct stack_image *img = si->img;
	for (uint32_t f = 0; f < img->nfns; f++) {
		const struct stack_fn *fn = &img->fns[f];
		const struct stack_part *p = &si->p[f];
		if (fn->kind != STK_ISR)
			continue;
		fprintf(out, "isr %s %s: ", fn->ir && fn->ir->vector ? fn->ir->vector
			: vector_name(img, fn->vector), fn->name);
		uint64_t worst = p->worst;
		if (p->status == STS_UNBOUNDED) {
			fprintf(out, "unbounded");
		} else if (xip_bounded(si, p)) {
			char bt[320];
			bounded_text(si, p, bt, sizeof bt);
			worst = sat_add(p->worst, p->xip);
			fprintf(out, "up to %" PRIu64 " cycles, %s", worst, bt);
		} else if (p->status == STS_EXACT) {
			fprintf(out, "%" PRIu64 " cycles, exact", p->worst);
		} else {
			fprintf(out, "%" PRIu64 "..%" PRIu64 " cycles", p->best, p->worst);
		}
		if (p->budget >= 0)
			fprintf(out, "; budget %" PRId64 " cycles%s", p->budget,
				p->status != STS_UNBOUNDED && worst <= (uint64_t)p->budget ? ", met" : ", not met");
		if (img->isa == STACK_RV32)
			fprintf(out, " (trap entry: %u more)\n", rv_trap_cycles(img->rv_timing));
		else if (img->isa == STACK_THUMB)
			fprintf(out, " (exception entry and return: %u more%s)\n",
				cm_exc_cycles(img->v8m ? CM_V8M_MAIN : CM_V6M, 0) +
				cm_exc_cycles(img->v8m ? CM_V8M_MAIN : CM_V6M, 1),
				img->fp ? "; the lazy save of an FP context: 17 more" : "");
		else
			fprintf(out, " (interrupt response and vector jump: 6 more%s)\n",
				img->micronucleus && fn->vector == 2 ? "; micronucleus's forwarder: 21 more" : "");
	}
}

/* The base cycles of the instructions in [lo, hi) of part fn (data left out). */
static uint64_t range_cycles(const struct stack_image *img, const struct stack_fn *fn, uint32_t lo,
			     uint32_t hi)
{
	uint64_t sum = 0;
	for (uint32_t a = lo; a < hi;) {
		int pool = 0;
		for (uint32_t k = 0; k < fn->npools && !pool; k++)
			if (a >= fn->pools[k].start && a < fn->pools[k].end) {
				a = fn->pools[k].end;
				pool = 1;
			}
		if (pool)
			continue;
		struct tins t;
		memset(&t, 0, sizeof t);
		if (img->isa == STACK_RV32)
			decode_rv32(img, fn, a, &t);
		else if (img->isa == STACK_THUMB)
			decode_thumb(img, fn, a, &t);
		else
			decode_avr(img, a, fn->addr + fn->size, &t);
		sum += t.cyc;
		a += t.len;
	}
	return sum;
}

/* The details of one part: blocks, loops, calls (docs/stack.md §4). */
static void timing_detail(const struct stack_info *si, uint32_t f, FILE *out)
{
	const struct stack_image *img = si->img;
	const struct stack_fn *fn = &img->fns[f];
	const struct stack_part *p = &si->p[f];
	int w = aw(img);
	uint32_t first = fn->nblocks ? fn->blocks[0].start : fn->addr + fn->size;
	if (first > fn->addr)
		fprintf(out, "  %-6s 0x%0*" PRIx32 "..0x%0*" PRIx32 "  %" PRIu64 " cycles\n",
			fn->nblocks ? "entry" : "code", w, fn->addr, w, first,
			range_cycles(img, fn, fn->addr, first));
	for (uint32_t k = 0; k < fn->nblocks; k++) {
		const struct stack_block *bl = &fn->blocks[k];
		fprintf(out, "  bb%-4" PRIu32 " 0x%0*" PRIx32 "..0x%0*" PRIx32 "  %" PRIu64 " cycles\n",
			bl->ir, w, bl->start, w, bl->end, range_cycles(img, fn, bl->start, bl->end));
	}
	for (uint32_t k = 0; k < fn->nloops; k++) {
		const struct stack_lrec *l = &fn->loops[k];
		fprintf(out, "  loop  0x%0*" PRIx32 "..0x%0*" PRIx32, w, l->start, w, l->end);
		if (l->ir_head != UINT32_MAX)
			fprintf(out, " (bb%" PRIu32 ")", l->ir_head);
		if (l->trips < 0)
			fprintf(out, ": trips unknown");
		else
			fprintf(out, ": %s%" PRId64 " trips", l->bound ? "at most " : "", l->trips);
		for (uint32_t i = 0; i < p->nloops; i++) {
			const struct stack_loop *sl = &p->loops[i];
			if (sl->head != l->start)
				continue;
			static const char *const kinds[] = {"counted", "at most", "unknown"};
			fprintf(out, ", ");
			if (sl->pass_lo == sl->pass_hi)
				fprintf(out, "%" PRIu64, sl->pass_hi);
			else
				fprintf(out, "%" PRIu64 "..%" PRIu64, sl->pass_lo, sl->pass_hi);
			fprintf(out, " cycles a pass (%s)", kinds[sl->kind]);
		}
		fputc('\n', out);
	}
	for (uint32_t k = 0; k < fn->ncalls; k++) {
		const struct stack_call *cl = &fn->calls[k];
		const struct stack_part *q = &si->p[cl->fn];
		char bs[24], ws[24];
		cycles_text(NULL, q, bs, ws, sizeof bs);
		/* a far call (docs/thumb.md §15): blx ip, after the 7 cycles that
		 * load ip */
		struct cm_insn in;
		cm_decode(img->isa == STACK_THUMB ? half(img, cl->at) : 0, 0, &in);
		if (img->isa == STACK_RV32) {
			struct tins t;
			memset(&t, 0, sizeof t);
			decode_rv32(img, &img->fns[f], cl->at, &t);
			fprintf(out, "  call  0x%0*" PRIx32 " %s: %u + ", w, cl->at, img->fns[cl->fn].name,
				t.cyc);
		} else if (img->isa == STACK_THUMB && in.op == CM_BLX)
			fprintf(out, "  call  0x%0*" PRIx32 " %s: far, %u + ", w, cl->at, img->fns[cl->fn].name,
				cm_cycles(&in, 0));
		else
			fprintf(out, "  call  0x%0*" PRIx32 " %s: 3 + ", w, cl->at, img->fns[cl->fn].name);
		if (q->status == STS_NORETURN)
			fprintf(out, "does not return\n");
		else if (q->status == STS_EXACT)
			fprintf(out, "%s cycles\n", ws);
		else
			fprintf(out, "%s..%s cycles\n", bs, ws);
	}
	if (img->xip_miss && p->resident)
		fprintf(out, "  sram  it and all it calls run from SRAM and read no flash constant: exact as "
			"computed, no XIP misses\n");
	else if (img->xip_miss)
		fprintf(out, "  xip   %" PRIu64 " line%s of %u bytes with what it calls%s: up to %" PRIu64
			" more cycles from XIP flash, a miss of %u each%s%s\n", p->lines, p->lines == 1 ? "" : "s",
			img->xip_line, fn->data_lines ? " and the flash constants it reads" : "", p->xip, img->xip_miss,
			p->xip_why ? "; " : "", p->xip_why ? p->xip_why : "");
}

int timing_print(const struct stack_info *si, const char *fn, FILE *out)
{
	const struct stack_image *img = si->img;
	uint32_t only = UINT32_MAX;
	if (fn) {
		for (uint32_t f = 0; f < img->nfns && only == UINT32_MAX; f++)
			if (!strcmp(img->fns[f].name, fn) && img->fns[f].kind != STK_VECTORS)
				only = f;
		if (only == UINT32_MAX)
			return -1;
	}
	fprintf(out, "cycles on the %s at %" PRIu64 " Hz, from a function's first instruction to its return\n",
		img->m->name, img->m->clock_hz);
	stack_print_cores(img->m, img->core_part, img->core_line, out);
	if (img->xip_miss)
		fprintf(out, "code in SRAM (#[ram]) takes these cycles; from XIP flash each %u-byte line it "
			"reads costs a miss of %u cycles the first time, so its worst case is bounded "
			"(gyr timing FN: how many lines)\n", img->xip_line, img->xip_miss);
	fprintf(out, "     best   worst  function\n");
	for (uint32_t f = 0; f < img->nfns; f++)
		if (img->fns[f].kind != STK_VECTORS && (only == UINT32_MAX || only == f))
			timing_line(si, f, out);
	if (only == UINT32_MAX)
		isr_lines(si, out);
	else
		timing_detail(si, only, out);
	return 0;
}

/* ---- the cpu engine's contract (docs/program.md §17.3) ---------------------- */

/* A delay loop of the cpu engine at halfword i: `ldi rX, k ; dec rX ;
 * brne .-4` (AVR) or `movs rX, #k ; subs rX, #1 ; bne .-2` (Thumb), 3k
 * cycles: its cycles, or 0 when the code there is not one. */
static uint64_t delay_loop(int isa, const uint16_t *code, uint32_t n, uint32_t i)
{
	if (i + 2 >= n)
		return 0;
	if (isa == STACK_AVR) {
		struct avr_insn a, b, c;
		avr_decode(code[i], code[i + 1], &a);
		avr_decode(code[i + 1], code[i + 2], &b);
		avr_decode(code[i + 2], 0, &c);
		if (a.op == AVR_LDI && b.op == AVR_DEC && b.d == a.d && c.op == AVR_BRBC && c.b == 1 &&
		    c.rel == -2)
			return 3u * (a.k ? a.k : 256u);
		return 0;
	}
	struct cm_insn a, b, c;
	cm_decode(code[i], code[i + 1], &a);
	cm_decode(code[i + 1], code[i + 2], &b);
	cm_decode(code[i + 2], 0, &c);
	if (a.op == CM_MOV_I && b.op == CM_SUB_I8 && b.rd == a.rd && b.imm == 1 && c.op == CM_BCOND &&
	    c.cond == 1 && c.imm == -6 && a.imm)
		return 3u * (uint64_t)a.imm;
	return 0;
}

int stack_code_path(int isa, int v8m, const uint16_t *code, uint32_t n, const uint16_t *path, uint32_t npairs,
		    int taken_last, uint32_t sio_cost, uint64_t *cycles, char *why, size_t whysz)
{
	uint64_t sum = 0;
	for (uint32_t r = 0; r < npairs; r++) {
		uint32_t s = path[2 * r], e = path[2 * r + 1];
		int taken = r + 1 < npairs ? path[2 * r + 2] != e : taken_last;
		if (s >= e || e > n) {
			snprintf(why, whysz, "a range %u..%u outside the routine's %u halfwords", s, e, n);
			return -1;
		}
		uint32_t i = s;
		while (i < e) {
			uint64_t dl = delay_loop(isa, code, n, i);
			if (dl && i + 3 <= e) {
				sum += dl;
				i += 3;
				continue;
			}
			uint32_t len;
			int last;
			if (isa == STACK_AVR) {
				struct avr_insn a;
				avr_decode(code[i], i + 1 < n ? code[i + 1] : 0, &a);
				len = a.words;
				last = i + len >= e;
				sum += avr_cycles(&a, last && taken, 0);
			} else {
				struct cm_insn a;
				cm_decode(code[i], i + 1 < n ? code[i + 1] : 0, &a);
				if (a.op == CM_UNDEF || (a.arch != CM_V6M && !v8m)) {
					snprintf(why, whysz, "halfword %u is not an instruction of the %s", i,
						 v8m ? "Cortex-M33 (ARMv8-M Main) or Cortex-M4F (ARMv7E-M)" : "Cortex-M0+ (ARMv6-M)");
					return -1;
				}
				len = a.size / 2;
				last = i + len >= e;
				unsigned c = cm_cycles(&a, last && taken);
				if (a.rn == 1 && a.op >= CM_STR_I && a.op <= CM_LDRH_I)
					c = c - 2 + sio_cost;   /* the SIO, through r1 */
				sum += c;
			}
			i += len ? len : 1;
		}
	}
	*cycles = sum;
	return 0;
}
