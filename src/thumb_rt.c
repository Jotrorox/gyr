/* The Thumb backend's runtime (docs/thumb.md §3, §4, §6.6, §6.8, §7): the
 * vector table, the startup, the trap handler and its stubs, and the
 * helpers ARMv6-M has no instruction for (division, 64-bit
 * multiplication, overflow tests, 64-bit shifts by a register, the
 * run-time delay, copies and fills), each emitted once and only when
 * used. Every helper is an AAPCS function: its arguments in r0..r3, its
 * result in r0 (r1), r4..r11 kept. */

#include "thumb_impl.h"
#include "diag.h"
#include "guard.h"
#include "stacks.h"

#include <assert.h>
#include <string.h>

static const char *const helper_names[TH__COUNT] = {
	"__udiv32", "__urem32", "__div32", "__rem32",
	"__udiv64", "__urem64", "__div64", "__rem64",
	"__mul64", "__umull", "__ovf_umul32", "__ovf_smul32", "__ovf_umul64", "__ovf_smul64",
	"__shl64", "__shr64", "__sar64", "__spin", "__memcpy", "__fill",
};

/* A part's name with "_ram" after it: a runtime part's copy in .ramtext. */
static const char *ram_name(struct thumb *T, const char *name)
{
	size_t n = strlen(name);
	char *s = arena_alloc(T->a, n + 5);
	memcpy(s, name, n);
	memcpy(s + n, "_ram", 5);
	return s;
}

/* A helper for the current part: code in .ramtext calls its own copy of
 * it, so that the call stays a BL and its cycles exact (docs/thumb.md
 * §15). */
uint32_t thumb_helper(struct thumb *T, int id)
{
	int ram = T->cur && T->cur->ram;
	uint32_t *sym = ram ? &T->helper_ram_sym[id] : &T->helper_sym[id];
	if (*sym != UINT32_MAX)
		return *sym;
	struct thumb_fn *fn = thumb_part(T, ram ? ram_name(T, helper_names[id]) : helper_names[id],
					 THF_HELPER);
	fn->vector = id;   /* the helper id until its body is emitted */
	fn->ram = (uint8_t)ram;
	*sym = thumb_sym(T, TS_FN, thumb_part_index(T, fn));
	return *sym;
}

/* The codes of docs/avr.md §7, by IR reason: assert shares unreachable's
 * code and stub, a stale pool link unwrap's (docs/bytes.md §5.2), a data
 * stack's limit bounds' (docs/stacks.md §7). */
static const uint8_t trap_codes[IRT__COUNT] = {1, 2, 3, 4, 5, 6, 7, 5, 7, 4};
static const char *const trap_stub_names[IRT__COUNT] = {
	"__trap_overflow", "__trap_div_zero", "__trap_shift", "__trap_bounds",
	"__trap_unreachable", "__trap_cancelled", "__trap_unwrap", "__trap_unreachable",
	"__trap_unwrap", "__trap_bounds",
};
_Static_assert(IRT__COUNT == 10, "a stub and a code for every trap reason");

uint32_t thumb_trap_stub(struct thumb *T, int reason)
{
	if (reason == IRT_ASSERT)
		reason = IRT_UNREACHABLE;
	if (reason == IRT_STALE)
		reason = IRT_UNWRAP;
	if (reason == IRT_STACK)
		reason = IRT_BOUNDS;
	/* code in .ramtext has its own stubs, so its check stays a BL whose
	 * return address the handler reads (docs/thumb.md §15) */
	int ram = T->cur && T->cur->ram;
	uint32_t *sym = ram ? &T->trap_ram_sym[reason] : &T->trap_sym[reason];
	if (*sym != UINT32_MAX)
		return *sym;
	if (T->trap_main == UINT32_MAX) {
		struct thumb_fn *h = thumb_part(T, "__trap", THF_RUNTIME);
		h->vector = -2;
		T->trap_main = thumb_sym(T, TS_FN, thumb_part_index(T, h));
	}
	struct thumb_fn *fn = thumb_part(T, ram ? ram_name(T, trap_stub_names[reason])
					 : trap_stub_names[reason], THF_RUNTIME);
	fn->vector = -3 - reason;
	fn->ram = (uint8_t)ram;
	*sym = thumb_sym(T, TS_FN, thumb_part_index(T, fn));
	return *sym;
}

/* ---- the vector table and the startup -------------------------------------------- */

static void word(struct thumb *T, uint32_t sym, uint32_t value, int thumb)
{
	struct thumb_mi *m = thumb_mi(T, TK_WORD);
	m->target = sym;
	m->imm = (int32_t)value;
	m->rd = (uint8_t)thumb;
}

/* A vector both programs bind (docs/cores.md §2): its word leads to a stub
 * that asks which core took the interrupt (the manifest's CORE_NUMBER, SIO
 * CPUID on the RP2 parts) and goes on to that core's handler, a tail jump
 * that leaves the exception frame as it was (`ldr r1, =handler+1 ; bx r1`,
 * which reaches anywhere and which gyr stack follows):
 *
 *     ldr r0, =CORE_NUMBER ; ldr r0, [r0] ; cmp r0, #1 ; beq 1f ;
 *     ldr r1, =h0+1 ; bx r1 ; 1: ldr r1, =h1+1 ; bx r1
 *
 * by[c] is core c's handler (UINT32_MAX: none, __bad_interrupt). */
static uint32_t dispatch_stub(struct thumb *T, struct thumb_fn *vec, const char *name,
			      const uint32_t *by)
{
	char buf[96];
	snprintf(buf, sizeof buf, "__dispatch_%s", name);
	struct thumb_fn *d = thumb_part(T, arena_strndup(T->a, buf, strlen(buf)), THF_RUNTIME);
	uint32_t idx = thumb_part_index(T, d);
	if (!T->m->core_number) {
		error_plain("vector %s has a handler in two programs, and the %s's manifest gives no "
			    "CORE_NUMBER to tell the cores apart (docs/manifest.md §23)", name, T->m->name);
		T->errors++;
	}
	T->cur = d;
	thumb_lit(T, R0, T->m->core_number, UINT32_MAX);
	thumb_op(T, CM_LDR_I, R0, R0, 0, 0);
	uint32_t n = 0;
	for (uint32_t c = 1; c < 4; c++)
		n = by[c] != UINT32_MAX ? c : n;
	uint32_t *at = arena_alloc(T->a, (n + 1) * sizeof *at);
	for (uint32_t c = 1; c <= n; c++) {
		at[c] = thumb_label(T);
		thumb_op(T, CM_CMP_I, R0, R0, 0, (int32_t)c);
		thumb_b(T, C_EQ, at[c]);
	}
	for (uint32_t c = 0; c <= n; c++) {
		if (c)
			thumb_place(T, at[c]);
		if (by[c] == UINT32_MAX) {
			if (T->sym_bad == UINT32_MAX) {
				struct thumb_fn *b = thumb_part(T, "__bad_interrupt", THF_RUNTIME);
				b->vector = -100;
				T->sym_bad = thumb_sym(T, TS_FN, thumb_part_index(T, b));
			}
		}
		thumb_lit(T, R1, 1, by[c] != UINT32_MAX ? by[c] : T->sym_bad);
		thumb_op(T, CM_BX, 0, 0, R1, 0);
	}
	T->cur = vec;
	return thumb_sym(T, TS_FN, idx);
}

void thumb_emit_vectors(struct thumb *T, struct thumb_fn *vec)
{
	struct ir_program *ir = T->ir;
	const struct manifest *m = T->m;
	word(T, UINT32_MAX, T->img->stack_top, 0);
	word(T, T->reset_sym, 0, 1);
	uint32_t last = T->vec_last;
	for (uint32_t k = 1; k <= last; k++) {
		uint32_t sym = UINT32_MAX, by[4] = {UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX};
		const char *name = NULL;
		int ncores = 0;
		for (uint32_t v = 0; v < ir->nvectors; v++)
			if (ir->vectors[v].number == (int)k && ir->vectors[v].fn) {
				uint32_t c = ir->vectors[v].fn->core & 3;
				ncores += by[c] == UINT32_MAX;
				sym = by[c] = T->fn_sym[ir->vectors[v].fn->mark];
				name = ir->vectors[v].name;
			}
		if (ncores > 1)
			sym = dispatch_stub(T, vec, name, by);
		if (T->guard && k == 2) {
			/* every fault of a guard build is the guard's (docs/security.md §6) */
			if (sym != UINT32_MAX) {
				error_plain("[security] mpu = \"guard\": the guards' handler is the HardFault, "
					    "and the program binds #[isr(%s)]", m->vectors[2]);
				T->errors++;
			}
			sym = T->guard_sym;
		}
		if (sym == UINT32_MAX) {
			if (T->sym_bad == UINT32_MAX) {
				struct thumb_fn *b = thumb_part(T, "__bad_interrupt", THF_RUNTIME);
				b->vector = -100;
				T->sym_bad = thumb_sym(T, TS_FN, thumb_part_index(T, b));
			}
			sym = T->sym_bad;
		}
		word(T, sym, 0, 1);
	}
	T->img->vec_words = last + 2;
	vec->size = 4 * (last + 2);
	/* the boot ROM's metadata block right after the table (docs/thumb.md
	 * §2.1): part of the vector table's region */
	if (m->imagedef.present) {
		for (uint32_t k = 0; k < m->imagedef.nwords; k++)
			word(T, UINT32_MAX, m->imagedef.words[k], 0);
		T->img->imagedef_words = m->imagedef.nwords;
		vec->size += 4 * m->imagedef.nwords;
	}
}

/* Up to `unroll` words stored by str rt, [rb, #4k]; else a loop. */
/* The FPU on (docs/thumb.md §3): CP10 and CP11 or'ed into CPACR, full
 * access, so that the bits the boot ROM left there stay: the RP2350's
 * CP7, the redundancy coprocessor, which its functions use (the
 * manifest's SWD.rom_cpacr; pico-bootrom-rp2350 arm8_bootrom_rt0.S;
 * pico-sdk runtime_init.c ors CP10 in the same way). Then DSB, ISB. */
static void fpu_on(struct thumb *T)
{
	thumb_lit(T, R0, 0xE000ED88u, UINT32_MAX);
	thumb_op(T, CM_LDR_I, R1, R0, 0, 0);
	thumb_lit(T, R2, 0x00F00000u, UINT32_MAX);
	thumb_op(T, CM_ORR, R1, R1, R2, 0);
	thumb_op(T, CM_STR_I, R1, R0, 0, 0);
	thumb_op(T, CM_DSB, 0, 0, 0, 15);
	thumb_op(T, CM_ISB, 0, 0, 0, 15);
}

void thumb_emit_init(struct thumb *T, struct thumb_fn *init)
{
	struct thumb_image *img = T->img;
	(void)init;
	if (img->data_size) {
		uint32_t n = img->data_size / 4;
		thumb_lit(T, R0, 0, thumb_sym(T, TS_DATALOAD, 0));
		thumb_lit(T, R1, img->data_start, UINT32_MAX);
		if (n <= 4) {
			for (uint32_t k = 0; k < n; k++) {
				thumb_op(T, CM_LDR_I, R3, R0, 0, (int32_t)(4 * k));
				thumb_op(T, CM_STR_I, R3, R1, 0, (int32_t)(4 * k));
			}
		} else {
			thumb_lit(T, R2, img->data_start + img->data_size, UINT32_MAX);
			uint32_t l = thumb_label(T);
			thumb_place(T, l);
			thumb_list(T, CM_LDM, R0, TBIT(R3));
			thumb_list(T, CM_STM, R1, TBIT(R3));
			thumb_op(T, CM_CMP_R, R1, R1, R2, 0);
			thumb_b(T, C_LO, l);
			thumb_loop_mark(T, l, n, 0);
		}
	}
	if (img->bss_size) {
		uint32_t n = img->bss_size / 4;
		thumb_op(T, CM_MOV_I, R3, R3, 0, 0);
		thumb_lit(T, R1, img->bss_start, UINT32_MAX);
		if (n <= 6) {
			for (uint32_t k = 0; k < n; k++)
				thumb_op(T, CM_STR_I, R3, R1, 0, (int32_t)(4 * k));
		} else {
			thumb_lit(T, R2, img->bss_start + img->bss_size, UINT32_MAX);
			uint32_t l = thumb_label(T);
			thumb_place(T, l);
			thumb_list(T, CM_STM, R1, TBIT(R3));
			thumb_op(T, CM_CMP_R, R1, R1, R2, 0);
			thumb_b(T, C_LO, l);
			thumb_loop_mark(T, l, n, 0);
		}
	}
	if (T->has_ram) {
		/* .ramtext (docs/thumb.md §15): its bytes follow the .data image in
		 * flash, so after .data's loop r0 is already where they start; its
		 * size, and so the loop's count, is known after layout */
		if (!img->data_size || img->data_size / 4 <= 4)
			thumb_lit(T, R0, 0, thumb_sym(T, TS_RAMLOAD, 0));
		thumb_lit(T, R1, img->ramtext_start, UINT32_MAX);
		thumb_lit(T, R2, 0, thumb_sym(T, TS_RAMEND, 0));
		uint32_t l = thumb_label(T);
		thumb_place(T, l);
		thumb_list(T, CM_LDM, R0, TBIT(R3));
		thumb_list(T, CM_STM, R1, TBIT(R3));
		thumb_op(T, CM_CMP_R, R1, R1, R2, 0);
		thumb_b(T, C_LO, l);
		thumb_loop_mark(T, l, 1, 0);
		T->ram_loop = T->cur->nmi - 1;
	}
	if (T->guard) {
		/* the guards once .data, .bss and .ramtext are in place: the fills
		 * write the data stacks' guards, which are .bss (docs/security.md §5) */
		thumb_lit(T, R0, 0, thumb_sym(T, TS_GUARD, TG_LIMIT(0)));
		thumb_bl(T, T->mpu_sym);
	}
	if (T->boot_record) {
		/* the trap word: a trap of this boot's reset gets bit 15; anything
		 * else becomes 1, power-on (docs/thumb.md §7) */
		uint32_t pon = thumb_label(T), done = thumb_label(T);
		thumb_lit(T, R2, img->trap_word, UINT32_MAX);
		thumb_op(T, CM_LDR_I, R0, R2, 0, 0);
		thumb_op(T, CM_LSR_I, R1, 0, R0, 16);
		thumb_op(T, CM_UXTH, R0, 0, R0, 0);
		thumb_op(T, CM_MVN, R3, R3, R0, 0);
		thumb_op(T, CM_UXTH, R3, 0, R3, 0);
		thumb_op(T, CM_CMP_R, R1, R1, R3, 0);
		thumb_b(T, C_NE, pon);
		thumb_op(T, CM_LSR_I, R1, 0, R0, 15);
		thumb_b(T, C_NE, pon);
		thumb_op(T, CM_LSR_I, R1, 0, R0, 12);
		thumb_b(T, C_EQ, pon);
		thumb_op(T, CM_MOV_I, R1, R1, 0, 1);
		thumb_op(T, CM_LSL_I, R1, 0, R1, 15);
		thumb_op(T, CM_ORR, R0, R0, R1, 0);
		thumb_b(T, C_AL, done);
		thumb_place(T, pon);
		thumb_op(T, CM_MOV_I, R0, R0, 0, 1);
		thumb_place(T, done);
		thumb_op(T, CM_MVN, R3, R3, R0, 0);
		thumb_op(T, CM_LSL_I, R3, 0, R3, 16);
		thumb_op(T, CM_ORR, R3, R3, R0, 0);
		thumb_op(T, CM_STR_I, R3, R2, 0, 0);
	}
	if (T->uses_fp) {
		/* the FPU's coprocessors on, only when the program uses it
		 * (docs/thumb.md §3): CPACR's CP10 and CP11, full access */
		fpu_on(T);
		T->img->uses_fp = 1;
	}
	if (T->init_hook != UINT32_MAX)
		thumb_bl(T, T->init_hook);
	/* The other cores (docs/cores.md §6): every static is in place, so
	 * each core block's entry part is started by the manifest's start
	 * method with the vector table, the core's stack and its entry. */
	static const char *const core_names[4] = {"__core0", "__core1", "__core2", "__core3"};
	for (uint32_t k = 1; k < 4 && T->launch_hook != UINT32_MAX; k++) {
		if (T->core_sym[k] == UINT32_MAX || k >= T->m->cortex.nstacks)
			continue;
		struct thumb_fn *c = thumb_part(T, core_names[k], THF_CORE);
		uint32_t idx = thumb_part_index(T, c);
		img->core_part[k] = idx;
		img->core_top[k] = T->m->cortex.stacks[k];
		thumb_lit(T, R0, img->base, UINT32_MAX);
		thumb_lit(T, R1, img->core_top[k], UINT32_MAX);
		thumb_lit(T, R2, 1, thumb_sym(T, TS_FN, idx));
		thumb_bl(T, T->launch_hook);
	}
	if (!T->main_never) {
		uint32_t l = thumb_label(T);
		thumb_bl(T, T->fn_sym[T->img->fns[T->main_fn].ir->mark]);
		thumb_op(T, CM_CPS, 0, 0, 0, 2);
		T->cur->mi[T->cur->nmi - 1].cond = 1;
		thumb_place(T, l);
		thumb_op(T, CM_BKPT, 0, 0, 0, 0);
		thumb_b(T, C_AL, l);
	}
	/* fn main() -> never follows the startup, which falls into it; with a
	 * literal pool, which goes after the startup's last instruction, it
	 * branches over the pool to main (docs/thumb.md §3). */
	if (T->main_never && init->nlits) {
		struct thumb_mi *m = thumb_mi(T, TK_B);
		m->cond = C_AL;
		m->target = UINT32_MAX;   /* to main: a symbol (thumb_link) */
		m->imm = (int32_t)T->fn_sym[T->img->fns[T->main_fn].ir->mark];
	}
	/* Each core's entry: its own CPACR when the image uses the FPU (the
	 * register is the core's), its block, and asleep should the block
	 * end. */
	for (uint32_t k = 1; k < 4; k++) {
		if (!img->core_part[k])
			continue;
		T->cur = &img->fns[img->core_part[k]];
		if (T->guard) {
			thumb_lit(T, R0, 0, thumb_sym(T, TS_GUARD, TG_LIMIT(k)));
			thumb_bl(T, T->mpu_sym);
		}
		if (T->uses_fp)
			fpu_on(T);
		thumb_bl(T, T->core_sym[k]);
		uint32_t l = thumb_label(T);
		thumb_place(T, l);
		thumb_op(T, CM_WFI, 0, 0, 0, 0);
		thumb_b(T, C_AL, l);
	}
}

/* ---- the delay (docs/thumb.md §6.8) ---------------------------------------------- */

int thumb_emit_delay(struct thumb *T, uint64_t c, int r)
{
	if (c < 6) {
		for (uint64_t i = 0; i < c; i++)
			thumb_op(T, CM_NOP, 0, 0, 0, 0);
		return 0;
	}
	/* load (1 for movs, 2 for ldr), then n passes of subs ; bne: 3 each,
	 * 2 for the last */
	uint64_t load = 1, n = (c - load + 1) / 3;
	if (n > 255) {
		load = 2;
		n = (c - load + 1) / 3;
	}
	if (n > 0xffffffffull)
		return -1;
	if (n <= 255)
		thumb_op(T, CM_MOV_I, r, r, 0, (int32_t)n);
	else
		thumb_lit(T, r, (uint32_t)n, UINT32_MAX);
	uint32_t l = thumb_label(T);
	thumb_place(T, l);
	thumb_op(T, CM_SUB_I8, r, r, 0, 1);
	thumb_b(T, C_NE, l);
	thumb_loop_mark(T, l, (int64_t)n, 0);
	uint64_t used = load + 3 * n - 1;
	if (c - used == 2) {
		/* two cycles in one halfword: a B to the next instruction */
		uint32_t next = thumb_label(T);
		thumb_b(T, C_AL, next);
		thumb_place(T, next);
		return 0;
	}
	for (uint64_t i = used; i < c; i++)
		thumb_op(T, CM_NOP, 0, 0, 0, 0);
	return 0;
}

/* ---- helper bodies ----------------------------------------------------------------- */

#define OP(o, d, n, m, i) thumb_op(T, (o), (d), (n), (m), (i))
#define ALU(o, d, m) thumb_op(T, (o), (d), (d), (m), 0)
#define MOV(d, s) thumb_op(T, CM_MOV_HI, (d), (d), (s), 0)
#define PUSH(l) thumb_list(T, CM_PUSH, 0, (uint16_t)(l))
#define POP(l) thumb_list(T, CM_POP, 0, (uint16_t)(l))
#define BX_LR() thumb_op(T, CM_BX, 0, 0, RLR, 0)
#define LR_BIT 0x4000u
#define PC_BIT 0x8000u

/* r0:r1 <- -(r0:r1) */
static void neg64(struct thumb *T)
{
	uint32_t l = thumb_label(T);
	OP(CM_MVN, R1, R1, R1, 0);
	OP(CM_RSB, R0, R0, R0, 0);
	thumb_b(T, C_NE, l);
	OP(CM_ADD_I8, R1, R1, 0, 1);
	thumb_place(T, l);
}

/* r2:r3 <- -(r2:r3) */
static void neg64b(struct thumb *T)
{
	uint32_t l = thumb_label(T);
	OP(CM_MVN, R3, R3, R3, 0);
	OP(CM_RSB, R2, R2, R2, 0);
	thumb_b(T, C_NE, l);
	OP(CM_ADD_I8, R3, R3, 0, 1);
	thumb_place(T, l);
}

static void emit_udiv32(struct thumb *T, int rem)
{
	/* n in r0 (shifted out, the quotient shifted in), d in r1, the
	 * remainder in r2, the count in r3: restoring division */
	uint32_t loop = thumb_label(T), sub = thumb_label(T), skip = thumb_label(T);
	OP(CM_MOV_I, R2, R2, 0, 0);
	OP(CM_MOV_I, R3, R3, 0, 32);
	thumb_place(T, loop);
	OP(CM_LSL_I, R0, 0, R0, 1);
	ALU(CM_ADC, R2, R2);
	thumb_b(T, C_HS, sub);
	OP(CM_CMP_R, R2, R2, R1, 0);
	thumb_b(T, C_LO, skip);
	thumb_place(T, sub);
	OP(CM_SUB_R, R2, R2, R1, 0);
	OP(CM_ADD_I8, R0, R0, 0, 1);
	thumb_place(T, skip);
	OP(CM_SUB_I8, R3, R3, 0, 1);
	thumb_b(T, C_NE, loop);
	thumb_loop_mark(T, loop, 32, 0);
	if (rem)
		MOV(R0, R2);
	else
		MOV(R1, R2);
	BX_LR();
}

static void emit_sdiv32(struct thumb *T, int rem)
{
	/* r4: the quotient's sign (a ^ b), r5: the remainder's (a) */
	uint32_t l1 = thumb_label(T), l2 = thumb_label(T), l3 = thumb_label(T);
	PUSH(TBIT(R4) | TBIT(R5) | LR_BIT);
	MOV(R4, R0);
	ALU(CM_EOR, R4, R1);
	MOV(R5, R0);
	OP(CM_CMP_I, R0, R0, 0, 0);
	thumb_b(T, C_GE, l1);
	OP(CM_RSB, R0, R0, R0, 0);
	thumb_place(T, l1);
	OP(CM_CMP_I, R1, R1, 0, 0);
	thumb_b(T, C_GE, l2);
	OP(CM_RSB, R1, R1, R1, 0);
	thumb_place(T, l2);
	thumb_bl(T, thumb_helper(T, rem ? TH_UREM32 : TH_UDIV32));
	OP(CM_CMP_I, rem ? R5 : R4, rem ? R5 : R4, 0, 0);
	thumb_b(T, C_GE, l3);
	OP(CM_RSB, R0, R0, R0, 0);
	thumb_place(T, l3);
	POP(TBIT(R4) | TBIT(R5) | PC_BIT);
}

static void emit_udiv64(struct thumb *T, int rem)
{
	/* n in r1:r0 (the quotient shifted in), d in r3:r2, the remainder in
	 * r5:r4, the count in r6, r7 a temporary */
	uint32_t loop = thumb_label(T), sub = thumb_label(T), skip = thumb_label(T);
	PUSH(0xf0 | LR_BIT);
	OP(CM_MOV_I, R4, R4, 0, 0);
	OP(CM_MOV_I, R5, R5, 0, 0);
	OP(CM_MOV_I, R6, R6, 0, 64);
	thumb_place(T, loop);
	OP(CM_LSL_I, R0, 0, R0, 1);
	ALU(CM_ADC, R1, R1);
	ALU(CM_ADC, R4, R4);
	ALU(CM_ADC, R5, R5);
	thumb_b(T, C_HS, sub);
	OP(CM_CMP_R, R4, R4, R2, 0);
	MOV(R7, R5);
	ALU(CM_SBC, R7, R3);
	thumb_b(T, C_LO, skip);
	thumb_place(T, sub);
	OP(CM_SUB_R, R4, R4, R2, 0);
	ALU(CM_SBC, R5, R3);
	OP(CM_ADD_I8, R0, R0, 0, 1);
	thumb_place(T, skip);
	OP(CM_SUB_I8, R6, R6, 0, 1);
	thumb_b(T, C_NE, loop);
	thumb_loop_mark(T, loop, 64, 0);
	if (rem) {
		MOV(R0, R4);
		MOV(R1, R5);
	} else {
		MOV(R2, R4);
		MOV(R3, R5);
	}
	POP(0xf0 | PC_BIT);
}

static void emit_sdiv64(struct thumb *T, int rem)
{
	/* r4: the result's sign (bit 31): a ^ b for the quotient, a for the
	 * remainder */
	uint32_t l1 = thumb_label(T), l2 = thumb_label(T), l3 = thumb_label(T);
	PUSH(TBIT(R4) | TBIT(R5) | LR_BIT);
	MOV(R4, R1);
	if (!rem)
		ALU(CM_EOR, R4, R3);
	OP(CM_CMP_I, R1, R1, 0, 0);
	thumb_b(T, C_GE, l1);
	neg64(T);
	thumb_place(T, l1);
	OP(CM_CMP_I, R3, R3, 0, 0);
	thumb_b(T, C_GE, l2);
	neg64b(T);
	thumb_place(T, l2);
	thumb_bl(T, thumb_helper(T, rem ? TH_UREM64 : TH_UDIV64));
	OP(CM_CMP_I, R4, R4, 0, 0);
	thumb_b(T, C_GE, l3);
	neg64(T);
	thumb_place(T, l3);
	POP(TBIT(R4) | TBIT(R5) | PC_BIT);
}

/* r0:r1 <- r0 x r1, the full 64-bit unsigned product, by 16-bit halves */
static void emit_umull(struct thumb *T)
{
	uint32_t nc = thumb_label(T);
	PUSH(TBIT(R4) | TBIT(R5));
	OP(CM_UXTH, R2, 0, R0, 0);
	OP(CM_LSR_I, R3, 0, R0, 16);
	OP(CM_UXTH, R4, 0, R1, 0);
	OP(CM_LSR_I, R5, 0, R1, 16);
	MOV(R0, R2);
	ALU(CM_MUL, R0, R4);          /* lo = xl * yl */
	ALU(CM_MUL, R2, R5);          /* xl * yh */
	MOV(R1, R3);
	ALU(CM_MUL, R1, R5);          /* hi = xh * yh */
	ALU(CM_MUL, R3, R4);          /* xh * yl */
	OP(CM_ADD_R, R2, R2, R3, 0);  /* the middle, its carry worth 1 << 16 in hi */
	thumb_b(T, C_LO, nc);
	OP(CM_MOV_I, R3, R3, 0, 1);
	OP(CM_LSL_I, R3, 0, R3, 16);
	OP(CM_ADD_R, R1, R1, R3, 0);
	thumb_place(T, nc);
	OP(CM_LSL_I, R3, 0, R2, 16);
	OP(CM_LSR_I, R2, 0, R2, 16);
	OP(CM_ADD_R, R0, R0, R3, 0);
	ALU(CM_ADC, R1, R2);
	POP(TBIT(R4) | TBIT(R5));
	BX_LR();
}

static void emit_mul64(struct thumb *T)
{
	/* a r1:r0, b r3:r2: alo * blo in full, plus the cross products in the
	 * high word */
	PUSH(TBIT(R4) | TBIT(R5) | LR_BIT);
	MOV(R4, R0);
	ALU(CM_MUL, R4, R3);          /* alo * bhi */
	MOV(R5, R1);
	ALU(CM_MUL, R5, R2);          /* ahi * blo */
	OP(CM_ADD_R, R4, R4, R5, 0);
	MOV(R1, R2);
	thumb_bl(T, thumb_helper(T, TH_UMULL));
	OP(CM_ADD_R, R1, R1, R4, 0);
	POP(TBIT(R4) | TBIT(R5) | PC_BIT);
}

static void emit_ovf_umul32(struct thumb *T)
{
	uint32_t z = thumb_label(T);
	PUSH(LR_BIT);
	thumb_bl(T, thumb_helper(T, TH_UMULL));
	MOV(R0, R1);
	OP(CM_CMP_I, R0, R0, 0, 0);
	thumb_b(T, C_EQ, z);
	OP(CM_MOV_I, R0, R0, 0, 1);
	thumb_place(T, z);
	POP(PC_BIT);
}

static void emit_ovf_smul32(struct thumb *T)
{
	uint32_t l1 = thumb_label(T), l2 = thumb_label(T), ok = thumb_label(T);
	PUSH(TBIT(R4) | TBIT(R5) | LR_BIT);
	MOV(R4, R0);
	MOV(R5, R1);
	thumb_bl(T, thumb_helper(T, TH_UMULL));
	OP(CM_CMP_I, R4, R4, 0, 0);
	thumb_b(T, C_GE, l1);
	OP(CM_SUB_R, R1, R1, R5, 0);
	thumb_place(T, l1);
	OP(CM_CMP_I, R5, R5, 0, 0);
	thumb_b(T, C_GE, l2);
	OP(CM_SUB_R, R1, R1, R4, 0);
	thumb_place(T, l2);
	OP(CM_ASR_I, R2, 0, R0, 32);   /* asrs #32: the sign of the low word */
	OP(CM_MOV_I, R0, R0, 0, 0);
	OP(CM_CMP_R, R1, R1, R2, 0);
	thumb_b(T, C_EQ, ok);
	OP(CM_MOV_I, R0, R0, 0, 1);
	thumb_place(T, ok);
	POP(TBIT(R4) | TBIT(R5) | PC_BIT);
}

static void emit_ovf_umul64(struct thumb *T)
{
	uint32_t ahi0 = thumb_label(T), go = thumb_label(T), ovf = thumb_label(T);
	PUSH(0xf0 | LR_BIT);
	MOV(R4, R0);
	MOV(R5, R1);
	MOV(R6, R2);
	MOV(R7, R3);
	OP(CM_CMP_I, R5, R5, 0, 0);
	thumb_b(T, C_EQ, ahi0);
	OP(CM_CMP_I, R7, R7, 0, 0);
	thumb_b(T, C_NE, ovf);
	MOV(R0, R5);                   /* ahi * blo */
	MOV(R1, R6);
	thumb_b(T, C_AL, go);
	thumb_place(T, ahi0);
	MOV(R0, R7);                   /* bhi * alo */
	MOV(R1, R4);
	thumb_place(T, go);
	thumb_bl(T, thumb_helper(T, TH_UMULL));
	OP(CM_CMP_I, R1, R1, 0, 0);
	thumb_b(T, C_NE, ovf);
	MOV(R5, R0);
	MOV(R0, R4);
	MOV(R1, R6);
	thumb_bl(T, thumb_helper(T, TH_UMULL));
	OP(CM_ADD_R, R1, R1, R5, 0);
	thumb_b(T, C_HS, ovf);
	OP(CM_MOV_I, R0, R0, 0, 0);
	POP(0xf0 | PC_BIT);
	thumb_place(T, ovf);
	OP(CM_MOV_I, R0, R0, 0, 1);
	POP(0xf0 | PC_BIT);
}

static void emit_ovf_smul64(struct thumb *T)
{
	uint32_t l1 = thumb_label(T), l2 = thumb_label(T), neg = thumb_label(T), o = thumb_label(T);
	uint32_t ok = thumb_label(T), popo = thumb_label(T);
	PUSH(TBIT(R4) | LR_BIT);
	MOV(R4, R1);
	ALU(CM_EOR, R4, R3);           /* the product's sign in bit 31 */
	OP(CM_CMP_I, R1, R1, 0, 0);
	thumb_b(T, C_GE, l1);
	neg64(T);
	thumb_place(T, l1);
	OP(CM_CMP_I, R3, R3, 0, 0);
	thumb_b(T, C_GE, l2);
	neg64b(T);
	thumb_place(T, l2);
	PUSH(0x0f);
	thumb_bl(T, thumb_helper(T, TH_OVF_UMUL64));
	OP(CM_CMP_I, R0, R0, 0, 0);
	thumb_b(T, C_NE, popo);
	POP(0x0f);
	thumb_bl(T, thumb_helper(T, TH_MUL64));
	OP(CM_CMP_I, R4, R4, 0, 0);
	thumb_b(T, C_LT, neg);
	OP(CM_LSR_I, R0, 0, R1, 31);   /* positive: bit 63 set overflows */
	POP(TBIT(R4) | PC_BIT);
	thumb_place(T, neg);           /* negative: more than 2^63 overflows */
	OP(CM_MOV_I, R2, R2, 0, 1);
	OP(CM_LSL_I, R2, 0, R2, 31);
	OP(CM_CMP_R, R1, R1, R2, 0);
	thumb_b(T, C_HI, o);
	thumb_b(T, C_NE, ok);
	OP(CM_CMP_I, R0, R0, 0, 0);
	thumb_b(T, C_NE, o);
	thumb_place(T, ok);
	OP(CM_MOV_I, R0, R0, 0, 0);
	POP(TBIT(R4) | PC_BIT);
	thumb_place(T, popo);
	OP(CM_ADD_SP, 0, RSP, 0, 16);
	thumb_place(T, o);
	OP(CM_MOV_I, R0, R0, 0, 1);
	POP(TBIT(R4) | PC_BIT);
}

/* r1:r0 shifted by r2 (below 64): left, right, or right arithmetic */
static void emit_shift64(struct thumb *T, int kind)
{
	uint32_t big = thumb_label(T);
	PUSH(TBIT(R4));
	OP(CM_SUB_I3, R3, R2, 0, 0);
	OP(CM_SUB_I8, R3, R3, 0, 32);  /* r3 = n - 32 */
	thumb_b(T, C_PL, big);
	OP(CM_RSB, R3, R3, R3, 0);     /* 32 - n */
	if (kind == 0) {
		MOV(R4, R0);
		ALU(CM_LSR_R, R4, R3);
		ALU(CM_LSL_R, R1, R2);
		ALU(CM_ORR, R1, R4);
		ALU(CM_LSL_R, R0, R2);
	} else {
		MOV(R4, R1);
		ALU(CM_LSL_R, R4, R3);
		ALU(CM_LSR_R, R0, R2);
		ALU(CM_ORR, R0, R4);
		ALU(kind == 2 ? CM_ASR_R : CM_LSR_R, R1, R2);
	}
	POP(TBIT(R4));
	BX_LR();
	thumb_place(T, big);
	if (kind == 0) {
		MOV(R1, R0);
		ALU(CM_LSL_R, R1, R3);
		OP(CM_MOV_I, R0, R0, 0, 0);
	} else {
		MOV(R0, R1);
		ALU(kind == 2 ? CM_ASR_R : CM_LSR_R, R0, R3);
		if (kind == 2)
			OP(CM_ASR_I, R1, 0, R1, 32);
		else
			OP(CM_MOV_I, R1, R1, 0, 0);
	}
	POP(TBIT(R4));
	BX_LR();
}

static void emit_spin(struct thumb *T)
{
	/* d (ns) in r1:r0 less the nanoseconds of one 4-cycle pass until it
	 * borrows */
	uint64_t hz = T->m->clock_hz ? T->m->clock_hz : 1;
	uint32_t ns = (uint32_t)((4000000000ull + hz - 1) / hz);
	uint32_t l = thumb_label(T);
	thumb_lit(T, R2, ns, UINT32_MAX);
	OP(CM_MOV_I, R3, R3, 0, 0);
	thumb_place(T, l);
	OP(CM_SUB_R, R0, R0, R2, 0);
	ALU(CM_SBC, R1, R3);
	thumb_b(T, C_HS, l);
	thumb_loop_mark(T, l, -1, 0);
	BX_LR();
}

static void emit_memcpy(struct thumb *T)
{
	/* dst r0, src r1, n r2 (> 0): words when all three are word-aligned */
	uint32_t bytes = thumb_label(T), wl = thumb_label(T), bl = thumb_label(T);
	MOV(R3, R0);
	ALU(CM_ORR, R3, R1);
	ALU(CM_ORR, R3, R2);
	OP(CM_LSL_I, R3, 0, R3, 30);
	thumb_b(T, C_NE, bytes);
	thumb_place(T, wl);
	OP(CM_SUB_I8, R2, R2, 0, 4);
	OP(CM_LDR_R, R3, R1, R2, 0);
	OP(CM_STR_R, R3, R0, R2, 0);
	thumb_b(T, C_NE, wl);
	thumb_loop_mark(T, wl, -1, 0);
	BX_LR();
	thumb_place(T, bytes);
	thumb_place(T, bl);
	OP(CM_SUB_I8, R2, R2, 0, 1);
	OP(CM_LDRB_R, R3, R1, R2, 0);
	OP(CM_STRB_R, R3, R0, R2, 0);
	thumb_b(T, C_NE, bl);
	thumb_loop_mark(T, bl, -1, 0);
	BX_LR();
}

static void emit_fill(struct thumb *T)
{
	/* dst r0, the element at r1 of r2 bytes, r3 elements (all > 0) */
	uint32_t outer = thumb_label(T), inner = thumb_label(T);
	PUSH(TBIT(R4) | TBIT(R5));
	thumb_place(T, outer);
	OP(CM_MOV_I, R4, R4, 0, 0);
	thumb_place(T, inner);
	OP(CM_LDRB_R, R5, R1, R4, 0);
	OP(CM_STRB_R, R5, R0, R4, 0);
	OP(CM_ADD_I8, R4, R4, 0, 1);
	OP(CM_CMP_R, R4, R4, R2, 0);
	thumb_b(T, C_NE, inner);
	OP(CM_ADD_R, R0, R0, R2, 0);
	OP(CM_SUB_I8, R3, R3, 0, 1);
	thumb_b(T, C_NE, outer);
	POP(TBIT(R4) | TBIT(R5));
	BX_LR();
}

static void emit_helper(struct thumb *T, int id)
{
	switch (id) {
	case TH_UDIV32: emit_udiv32(T, 0); break;
	case TH_UREM32: emit_udiv32(T, 1); break;
	case TH_DIV32: emit_sdiv32(T, 0); break;
	case TH_REM32: emit_sdiv32(T, 1); break;
	case TH_UDIV64: emit_udiv64(T, 0); break;
	case TH_UREM64: emit_udiv64(T, 1); break;
	case TH_DIV64: emit_sdiv64(T, 0); break;
	case TH_REM64: emit_sdiv64(T, 1); break;
	case TH_MUL64: emit_mul64(T); break;
	case TH_UMULL: emit_umull(T); break;
	case TH_OVF_UMUL32: emit_ovf_umul32(T); break;
	case TH_OVF_SMUL32: emit_ovf_smul32(T); break;
	case TH_OVF_UMUL64: emit_ovf_umul64(T); break;
	case TH_OVF_SMUL64: emit_ovf_smul64(T); break;
	case TH_SHL64: emit_shift64(T, 0); break;
	case TH_SHR64: emit_shift64(T, 1); break;
	case TH_SAR64: emit_shift64(T, 2); break;
	case TH_SPIN: emit_spin(T); break;
	case TH_MEMCPY: emit_memcpy(T); break;
	case TH_MEMSET: emit_fill(T); break;
	default: assert(!"thumb: unknown helper"); break;
	}
}

/* ---- the trap handler (docs/thumb.md §7) ---------------------------------------------- */

/* The reset at a trap's end (§7): the manifest's fn system_reset() when it
 * has one (the RP2350's, whose AIRCR resets only the core: docs/manifest.md
 * §20.4), which does not return; else AIRCR.SYSRESETREQ. */
static void emit_reset(struct thumb *T)
{
	uint32_t hook = thumb_reset_hook(T);
	if (hook != UINT32_MAX) {
		thumb_bl(T, hook);
		return;
	}
	thumb_lit(T, R2, 0xE000ED0Cu, UINT32_MAX);
	thumb_lit(T, R3, 0x05FA0004u, UINT32_MAX);
	OP(CM_DSB, 0, 0, 0, 15);
	OP(CM_STR_I, R3, R2, 0, 0);    /* AIRCR.SYSRESETREQ */
	OP(CM_DSB, 0, 0, 0, 15);
}

static void emit_trap(struct thumb *T)
{
	struct thumb_image *img = T->img;
	uint32_t hang = thumb_label(T);
	OP(CM_CPS, 0, 0, 0, 2);
	T->cur->mi[T->cur->nmi - 1].cond = 1;
	MOV(R1, RLR);
	OP(CM_SUB_I8, R1, R1, 0, 5);   /* the BL that called the stub */
	thumb_lit(T, R2, img->trap_word - 4, UINT32_MAX);
	OP(CM_STR_I, R1, R2, 0, 0);    /* its address, whole */
	/* the word: the reason in bits 12-14, the halfword offset from the
	 * image's start in bits 0-11, its complement in the high half */
	thumb_lit(T, R3, img->base, UINT32_MAX);
	OP(CM_SUB_R, R3, R1, R3, 0);
	OP(CM_LSL_I, R3, 0, R3, 19);
	OP(CM_LSR_I, R3, 0, R3, 20);
	OP(CM_LSL_I, R0, 0, R0, 12);
	ALU(CM_ORR, R0, R3);
	OP(CM_MVN, R3, R3, R0, 0);
	OP(CM_LSL_I, R3, 0, R3, 16);
	ALU(CM_ORR, R3, R0);
	OP(CM_STR_I, R3, R2, 0, 4);
	if (T->on_trap != UINT32_MAX)
		thumb_bl(T, T->on_trap);       /* the Trap in r0, by value */
	emit_reset(T);
	thumb_place(T, hang);
	thumb_b(T, C_AL, hang);
}

/* ---- the guards (docs/security.md §5, §6) ------------------------------------------- */

#define SCB_CFSR 0xE000ED28u
#define MPU_CTRL 0xE000ED94u
#define SYSM_MSP 8
#define SYSM_MSPLIM 10

/* The image's region table and its MPU encoding (thumb_impl.h). */
int thumb_guard_table(struct thumb *T)
{
	struct thumb_image *img = T->img;
	const struct manifest *m = T->m;
	struct guard_layout l;
	memset(&l, 0, sizeof l);
	l.part = m->name;
	l.granule = T->guard;
	l.flash_start = m->flash.start;
	l.flash_size = m->flash.size;
	l.rom_start = m->protect.rom_start;
	l.rom_size = m->protect.rom_size;
	l.ram_start = m->sram.start;
	l.ram_size = m->sram.size;
	/* the private peripheral bus always has the default map (§4) */
	l.io_start = m->io_base;
	l.io_end = m->io_end > 0xE0000000u ? 0xE0000000u : m->io_end;
	l.statics_end = img->bss_start + img->bss_size;
	if (T->has_ram) {
		/* before layout the code in SRAM counts as one granule */
		l.ramtext_start = img->ramtext_start;
		l.ramtext_size = img->ramtext_size ? img->ramtext_size : T->guard;
		l.statics_end = l.ramtext_start + l.ramtext_size;
	}
	for (uint32_t k = 0; k < 4 && k < m->cortex.nstacks; k++)
		if (k == 0 || T->core_sym[k] != UINT32_MAX) {
			l.cores[l.ncores].core = (uint8_t)k;
			l.cores[l.ncores++].top = m->cortex.stacks[k];
		}
	if (!m->cortex.nstacks) {
		l.cores[0].top = img->ram_end;
		l.ncores = 1;
	}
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
		img->guard_mpu = arena_alloc(T->a, sizeof *img->guard_mpu);
	}
	struct guard_table *t = img->guard;
	struct guard_pmsav8 *e = img->guard_mpu;
	if (guard_build(&l, t) || guard_encode_pmsav8(t, m->protect.regions, e))
		return 1;
	if (T->guard_rows && (t->n != T->guard_rows || e->n > T->guard_regions)) {
		/* the code was emitted for the table before layout */
		error_plain("[security] mpu = \"guard\": the region table changed with the layout (%u rows, "
			    "%u regions; the code has %u and %u)", t->n, e->n, T->guard_rows, T->guard_regions);
		return 1;
	}
	memset(T->guard_word, 0, sizeof T->guard_word);
	for (uint32_t k = 0; k < e->n; k++) {
		T->guard_word[TG_RBAR(k)] = e->rbar[k];
		T->guard_word[TG_RLAR(k)] = e->rlar[k];
	}
	for (uint32_t c = 0; c < GUARD_MAX_CORES; c++)
		T->guard_word[TG_LIMIT(c)] = t->limit[c];
	for (uint32_t k = 0; k < t->n; k++) {
		T->guard_word[TG_ROW_START(k)] = t->rows[k].start;
		T->guard_word[TG_ROW_END(k)] = t->rows[k].end;
	}
	return 0;
}

/* __mpu (§5): r0 the core's stack limit. MSPLIM, the MPU off, MAIR0, every
 * region of the unit (those the table does not use disabled), the MPU on
 * without PRIVDEFENA and without HFNMIENA. */
static void emit_mpu(struct thumb *T)
{
	OP(CM_MSR, 0, R0, 0, SYSM_MSPLIM);
	thumb_lit(T, R0, MPU_CTRL, UINT32_MAX);
	OP(CM_MOV_I, R1, R1, 0, 0);
	OP(CM_STR_I, R1, R0, 0, 0);
	thumb_lit(T, R2, T->img->guard_mpu->mair0, UINT32_MAX);
	OP(CM_STR_I, R2, R0, 0, 0x2C);   /* MPU_MAIR0, 0xE000EDC0 */
	for (uint32_t k = 0; k < T->m->protect.regions; k++) {
		int32_t off = (int32_t)(8 + 8 * (k % 4));   /* MPU_RBAR, or its alias k % 4 */
		if (k % 4 == 0) {
			if (k)
				OP(CM_MOV_I, R2, R2, 0, (int32_t)k);
			OP(CM_STR_I, k ? R2 : R1, R0, 0, 4);   /* MPU_RNR */
		}
		if (k < T->guard_regions) {
			thumb_lit(T, R2, 0, thumb_sym(T, TS_GUARD, TG_RBAR(k)));
			OP(CM_STR_I, R2, R0, 0, off);
			thumb_lit(T, R2, 0, thumb_sym(T, TS_GUARD, TG_RLAR(k)));
			OP(CM_STR_I, R2, R0, 0, off + 4);
		} else {
			OP(CM_STR_I, R1, R0, 0, off + 4);   /* RLAR 0: disabled */
		}
	}
	OP(CM_MOV_I, R1, R1, 0, 1);
	OP(CM_STR_I, R1, R0, 0, 0);   /* MPU_CTRL: ENABLE */
	OP(CM_DSB, 0, 0, 0, 15);
	OP(CM_ISB, 0, 0, 0, 15);
	OP(CM_BX, 0, 0, RLR, 0);
}

/* __guard (§6): the HardFault of a guard build, at execution priority -1
 * with the MPU off, using no stack. The fault's kind and address from
 * CFSR (a stack overflow: the core's limit; a data access: MMFAR; else
 * the stacked pc), the row of the table that holds the address, the trap
 * word (code 4, the kind in bits 8-11, the row in bits 0-7) and ~address
 * beside it, the #[trap] hook on the core's whole stack, the reset. */
static void emit_guard(struct thumb *T)
{
	struct thumb_image *img = T->img;
	const struct guard_table *t = img->guard;
	uint32_t l_addr = thumb_label(T), l_pc = thumb_label(T), l_kind = thumb_label(T);
	uint32_t l_row = thumb_label(T), hang = thumb_label(T);
	thumb_lit(T, R3, SCB_CFSR, UINT32_MAX);
	OP(CM_LDR_I, R2, R3, 0, 0);
	thumb_lit(T, R1, 0x00100010u, UINT32_MAX);   /* UFSR.STKOF, MMFSR.MSTKERR */
	ALU(CM_TST, R2, R1);
	thumb_b(T, C_EQ, l_addr);
	OP(CM_MOV_I, R0, R0, 0, GUARD_TRAP_STACK);
	OP(CM_MRS, R1, 0, 0, SYSM_MSPLIM);
	OP(CM_SUB_I8, R1, R1, 0, 1);
	thumb_b(T, C_AL, l_kind);
	thumb_place(T, l_addr);
	OP(CM_LSL_I, R1, 0, R2, 24);   /* MMFSR.MMARVALID */
	thumb_b(T, C_PL, l_pc);
	OP(CM_MOV_I, R0, R0, 0, GUARD_TRAP_DATA);
	OP(CM_LDR_I, R1, R3, 0, 12);   /* MMFAR, 0xE000ED34 */
	thumb_b(T, C_AL, l_kind);
	thumb_place(T, l_pc);
	OP(CM_MRS, R1, 0, 0, SYSM_MSP);
	OP(CM_LDR_I, R1, R1, 0, 24);   /* the stacked pc */
	OP(CM_MOV_I, R0, R0, 0, GUARD_TRAP_EXEC);
	OP(CM_LSL_I, R2, 0, R2, 31);   /* MMFSR.IACCVIOL */
	thumb_b(T, C_NE, l_kind);
	OP(CM_MOV_I, R0, R0, 0, GUARD_TRAP_OTHER);
	thumb_place(T, l_kind);
	for (uint32_t k = 0; k < t->n; k++) {
		uint32_t next = thumb_label(T);
		OP(CM_MOV_I, R3, R3, 0, (int32_t)k);
		thumb_lit(T, R4, 0, thumb_sym(T, TS_GUARD, TG_ROW_START(k)));
		OP(CM_CMP_R, R1, R1, R4, 0);
		thumb_b(T, C_LO, next);
		thumb_lit(T, R4, 0, thumb_sym(T, TS_GUARD, TG_ROW_END(k)));
		OP(CM_CMP_R, R1, R1, R4, 0);
		thumb_b(T, C_LO, l_row);
		thumb_place(T, next);
	}
	OP(CM_MOV_I, R3, R3, 0, (int32_t)t->n);
	thumb_place(T, l_row);
	OP(CM_LSL_I, R0, 0, R0, 8);
	ALU(CM_ORR, R0, R3);
	OP(CM_MOV_I, R3, R3, 0, 1);
	OP(CM_LSL_I, R3, 0, R3, 14);   /* code 4 */
	ALU(CM_ORR, R0, R3);
	OP(CM_MVN, R1, R1, R1, 0);
	thumb_lit(T, R2, img->trap_word - 4, UINT32_MAX);
	OP(CM_STR_I, R1, R2, 0, 0);
	OP(CM_MVN, R3, R3, R0, 0);
	OP(CM_LSL_I, R3, 0, R3, 16);
	ALU(CM_ORR, R3, R0);
	OP(CM_STR_I, R3, R2, 0, 4);
	if (T->on_trap != UINT32_MAX) {
		/* the hook on the core's whole stack: the faulting one may be full */
		uint32_t ncores = 0, done = thumb_label(T);
		for (uint32_t k = 1; k < 4; k++)
			ncores += T->core_sym[k] != UINT32_MAX && k < T->m->cortex.nstacks;
		if (ncores) {
			thumb_lit(T, R2, T->m->core_number, UINT32_MAX);
			OP(CM_LDR_I, R2, R2, 0, 0);
			for (uint32_t k = 1; k < 4; k++) {
				if (T->core_sym[k] == UINT32_MAX || k >= T->m->cortex.nstacks)
					continue;
				uint32_t other = thumb_label(T);
				OP(CM_CMP_I, R2, R2, 0, (int32_t)k);
				thumb_b(T, C_NE, other);
				thumb_lit(T, R1, T->m->cortex.stacks[k], UINT32_MAX);
				thumb_b(T, C_AL, done);
				thumb_place(T, other);
			}
		}
		thumb_lit(T, R1, img->stack_top, UINT32_MAX);
		thumb_place(T, done);
		OP(CM_MSR, 0, R1, 0, SYSM_MSP);
		thumb_bl(T, T->on_trap);   /* the Trap in r0, by value */
	}
	emit_reset(T);
	thumb_place(T, hang);
	thumb_b(T, C_AL, hang);
}

/* A library's __trap (docs/export.md §5, docs/thumb.md §18): the code in
 * r0, the faulting bl's address in r1, a call of gyr_trap through
 * __trap_hook (ldr r2, =gyr_trap ; bx r2: the literal is relocated
 * against the global symbol, so a C definition wins), then the reset.
 * gyr_trap's own definition, weak in the object, returns. */
static void emit_trap_lib(struct thumb *T)
{
	struct thumb_fn *self = T->cur;
	struct thumb_fn *hook = thumb_part(T, "gyr_trap", THF_RUNTIME);
	uint32_t hi = thumb_part_index(T, hook);
	struct thumb_fn *ven = thumb_part(T, "__trap_hook", THF_RUNTIME);
	uint32_t vsym = thumb_sym(T, TS_FN, thumb_part_index(T, ven));
	T->img->trap_hook = hi;
	hook->vector = ven->vector = -1;
	T->cur = self;
	uint32_t hang = thumb_label(T);
	MOV(R1, RLR);
	OP(CM_SUB_I8, R1, R1, 0, 5);   /* the BL that called the stub */
	thumb_bl(T, vsym);
	thumb_lit(T, R2, 0xE000ED0Cu, UINT32_MAX);
	thumb_lit(T, R3, 0x05FA0004u, UINT32_MAX);
	OP(CM_DSB, 0, 0, 0, 15);
	OP(CM_STR_I, R3, R2, 0, 0);    /* AIRCR.SYSRESETREQ */
	OP(CM_DSB, 0, 0, 0, 15);
	thumb_place(T, hang);
	thumb_b(T, C_AL, hang);
	T->cur = ven;
	thumb_lit(T, R2, 0, thumb_sym(T, TS_HOOK, hi));
	OP(CM_BX, 0, 0, R2, 0);
	T->cur = hook;
	OP(CM_BX, 0, 0, RLR, 0);
	T->cur = self;
}

void thumb_emit_runtime(struct thumb *T)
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
			if (fn->kind == THF_HELPER) {
				emit_helper(T, fn->vector);
				fn->vector = -1;
			} else if (fn->vector == -100) {
				uint32_t l = thumb_label(T);
				thumb_place(T, l);
				thumb_b(T, C_AL, l);
			} else if (fn->vector == -2) {
				if (T->img->lib)
					emit_trap_lib(T);
				else
					emit_trap(T);
			} else if (fn->vector == -101) {
				emit_mpu(T);
			} else if (fn->vector == -102) {
				emit_guard(T);
			} else if (fn->vector <= -3) {
				int reason = -3 - fn->vector;
				OP(CM_MOV_I, R0, R0, 0, trap_codes[reason]);
				if (fn->ram) {
					/* to __trap in flash: out of a B's reach (docs/thumb.md §15) */
					thumb_lit(T, R1, 1, T->trap_main);
					OP(CM_BX, 0, 0, R1, 0);
					fn->vector = -1;
					more = 1;
					continue;
				}
				struct thumb_mi *m = thumb_mi(T, TK_B);
				m->cond = C_AL;
				m->target = UINT32_MAX;   /* to __trap: a symbol (thumb_link) */
				m->imm = (int32_t)T->trap_main;
			}
			fn->vector = -1;
			more = 1;
		}
	}
}
