#ifndef GYR_AVR_IMPL_H
#define GYR_AVR_IMPL_H

/* Internals shared by avr.c (instruction selection, runtime, layout,
 * encoding) and avr_ra.c (liveness and register allocation). Not for
 * other passes; the interface is avr.h. The specification is
 * docs/avr.md. */

#include "avr.h"
#include "manifest.h"
#include "sim_avr.h"
#include "types.h"

/* Registers with a role (docs/avr.md §5). */
enum {
	R_TMP = 0,          /* r0: temporary */
	R_ZERO = 1,         /* r1: always zero at calls and returns */
	R_XL = 26, R_XH = 27,
	R_YL = 28, R_YH = 29,
	R_ZL = 30, R_ZH = 31,
};

#define REGBIT(r) (1u << (r))
#define MASK_CALL_SAVED 0x3003fffcu   /* r2..r17, r28, r29 */
#define MASK_CALL_USED 0xcffc0001u    /* r0, r18..r27, r30, r31 */
#define MASK_ALLOC 0x03fffffcu        /* r2..r25 */

/* SREG bits, for brbs/brbc/bset/bclr. */
enum { SR_C, SR_Z, SR_N, SR_V, SR_S, SR_H, SR_T, SR_I };

/* A machine instruction before layout. */
enum {
	MI_OP,        /* an instruction: op, d, r, b, ptr, mode, k */
	MI_LABEL,     /* defines label `target` */
	MI_BR,        /* brbs (set) / brbc (!set) on SREG bit b to label `target` */
	MI_RJMP,      /* rjmp to label `target`, or to symbol `target` if sym */
	MI_RCALL,     /* rcall to symbol `target` */
	MI_LDI_SYM,   /* ldi d, lo8/hi8 (b = 0/1) of symbol `target` + addend */
	MI_BLOCK,     /* IR block `target` starts here */
	MI_LOOP,      /* a loop of the backend: from label `target` to here, `trips` (at most, with b) */
	MI_MARK,      /* a side-table mark (docs/avr.md §9): index `target` */
	MI_EPI,       /* the epilogue of the function, expanded after its body */
};

struct avr_mi {
	uint8_t kind;
	uint8_t op;         /* enum avr_op */
	uint8_t d, r, b;
	uint8_t ptr, mode;
	uint8_t set;        /* MI_BR: brbs */
	uint8_t sym;        /* MI_RJMP: target is a symbol */
	uint8_t lng;        /* MI_RJMP/MI_RCALL to a symbol: jmp/call (two words) */
	uint16_t k;
	uint32_t target;
	int32_t addend;
	int64_t trips;      /* MI_LOOP */
	uint8_t argfix;     /* 1/2: k becomes lo8/hi8 of -(F + pushed + 3), the
			     * offset of the stack arguments from Y (finish_func) */
	uint32_t site;      /* MI_RCALL of a trap stub: 1 + its index in avr.sites */
	uint32_t file;      /* 1 + the source file of the IR instruction it was selected
			     * for (a prologue's: its function's); 0 in the runtime */
	uint32_t pos;       /* 1 + the byte offset of that IR instruction's span in its file
			     * (a prologue's: its function's); 0: none (docs/debug.md §4) */
	uint8_t pro;        /* part of the prologue (docs/debug.md §4) */
	/* Filled by relaxation. */
	uint32_t addr;      /* byte offset in the part */
	uint8_t words;
};

/* Global symbols that MI_RCALL, MI_RJMP and MI_LDI_SYM name. */
enum { SYM_FN, SYM_STATIC, SYM_ABS, SYM_DATALOAD };
struct avr_sym {
	uint8_t kind;
	uint32_t idx;       /* avr_image.fns or .statics index; SYM_ABS: the value */
};

/* Where a virtual register lives. */
enum { LOC_NONE, LOC_REG, LOC_FRAME };
struct avr_loc {
	uint8_t kind;
	uint8_t reg;        /* LOC_REG: first register */
	uint8_t size;       /* bytes */
	uint16_t off;       /* LOC_FRAME: Y + off */
};

struct avr_ra {
	struct avr_loc *loc;    /* per IR register */
	uint32_t spill;         /* bytes of spills */
	uint32_t saved;         /* call-saved registers assigned (bit mask) */
};

/* The calling convention of one IR function (docs/avr.md §5), indexed
 * by its mark: what each parameter passes (an aggregate by value), where,
 * and how the result comes back. */
struct avr_abi {
	uint32_t np;                     /* parameters described (≤ IR_MAX_ARGS + 1) */
	uint32_t size[IR_MAX_ARGS + 1];  /* bytes passed (0: nothing, as for the sret of a
					  * result in registers) */
	uint8_t base[IR_MAX_ARGS + 1];   /* first register, or 0: on the stack */
	uint32_t off[IR_MAX_ARGS + 1];   /* a stack parameter's offset */
	uint32_t stack;                  /* bytes of stack parameters */
	uint32_t mask;                   /* the argument registers */
	uint32_t ret;                    /* bytes of the result in r18..r25 (0: none, or sret) */
	uint8_t retagg;                  /* an aggregate result of 1..8 bytes, in registers */
};

/* The builder's state, shared by the two files. */
struct avr {
	struct avr_image *img;
	struct ir_program *ir;
	struct program *p;
	const struct manifest *m;
	arena *a;               /* the image's arena */
	int errors;
	int space_refused;      /* an eeprom or mapped static was reported */
	struct avr_sym *syms;
	uint32_t nsyms, capsyms;
	uint32_t sym_bad;       /* symbol of __bad_interrupt, or UINT32_MAX */
	uint32_t trap_sym[IRT__COUNT];   /* trap stubs, UINT32_MAX until used */
	uint32_t trap_main;     /* __trap */
	int long_jumps;         /* the part is larger than rjmp's reach: jmp/call between parts */
	int avr5;               /* Avr5 core: has hardware mul/muls */
	uint32_t reboot_sym;    /* __reboot (docs/hw.md §5), UINT32_MAX until used */
	uint8_t *io_written;    /* per data address below io_end: some IR function
				 * stores to it (what __reboot puts back) */
	uint32_t helper_sym[64];         /* helpers by id, UINT32_MAX until used */
	uint32_t uart_cycles[AVR_MAX_UARTS];  /* the bit time of each uart helper */
	uint32_t nuart_helpers;
	uint32_t init_sym;
	uint32_t *fn_sym;       /* per IR function index: its symbol */
	uint16_t wdtcr, mcusr;  /* data addresses, 0 if the device has none */
	uint32_t ramend;
	struct avr_fn *cur;     /* the part being emitted */
	uint32_t src_file;      /* avr_mi.file of what is emitted now */
	uint32_t src_pos;       /* and its avr_mi.pos */
	uint32_t nparts_max;    /* capacity of img->fns (fixed: pointers stay valid) */
	uint8_t **pused;        /* per IR function index: which parameters it reads */
	uint32_t main_frame;    /* bytes of main's frame */
	int main_never;         /* main is -> never */
	uint32_t main_fn;       /* main's index in img->fns */
	int boot_record;        /* power.wake_cause reads the boot record (§7) */
	uint32_t on_trap;       /* the #[trap] function's symbol, or UINT32_MAX */
	uint32_t *static_of_id; /* ir_static.id -> img->statics index, or UINT32_MAX */
	uint32_t nids;
	uint32_t *static_sym;   /* img->statics index -> its symbol */
	struct avr_abi *abi;    /* per IR function index (its mark) */
	int vec_trunc;          /* the vector table may end at the last bound vector (§4) */
	char vec_why[200];      /* why it may not, for -v */
	uint8_t *io_elsewhere;  /* per data address below io_end: a function other than
				 * main (or the executor) writes that register (§6.2) */
	/* Side-table marks (docs/avr.md §9): set_len of a constant length at
	 * a static address, resolved to PC ranges after layout. */
	struct avr_mark *marks;
	uint32_t nmarks, capmarks;
	/* The trap sites (docs/avr.md §7): reason and span per trap call, its
	 * address found after layout by the MI that names it. */
	struct avr_trap_site *sites;
	uint32_t nsites, capsites;
};

struct avr_mark {
	uint32_t fn;            /* img->fns index */
	uint32_t mi_from, mi_to;    /* MI_MARK indices: the range */
	uint32_t lo, hi;        /* data range; lo/hi are addends to sym when sym != NONE */
	uint32_t sym;           /* static symbol, or UINT32_MAX for absolute (main's frame) */
	const char *name;
	uint8_t tail;           /* a tail: lo is the first element, len at len_off */
	uint8_t len_bytes;
	uint32_t len_off, esize;
	uint8_t frame;          /* lo, hi (and len_off) are offsets from fn's Y */
};

/* ---- emission (avr.c), into A->cur ---------------------------------------- */

struct avr_mi *avr_mi(struct avr *A, int kind);
void avr_op(struct avr *A, int op, int d, int r, int k);
void avr_ldd(struct avr *A, int d, int ptr, int q);
void avr_std(struct avr *A, int ptr, int q, int r);
void avr_ld(struct avr *A, int d, int ptr, int mode);
void avr_st(struct avr *A, int ptr, int mode, int r);
void avr_in(struct avr *A, int d, uint16_t data_addr);
void avr_out(struct avr *A, uint16_t data_addr, int r);
void avr_bit(struct avr *A, int op, uint16_t data_addr, int bit);  /* sbi cbi sbic sbis */
void avr_sreg(struct avr *A, int op, int bit);                     /* bset bclr */
void avr_rbit(struct avr *A, int op, int r, int bit);              /* bld bst sbrc sbrs */
uint32_t avr_label(struct avr *A);
void avr_place(struct avr *A, uint32_t label);
void avr_br(struct avr *A, int bit, int set, uint32_t label);
void avr_rjmp(struct avr *A, uint32_t label);
void avr_rjmp_sym(struct avr *A, uint32_t sym);
void avr_rcall(struct avr *A, uint32_t sym);
void avr_ldi_sym(struct avr *A, int d, uint32_t sym, int hi, int32_t addend);
void avr_loop_mark(struct avr *A, uint32_t head_label, int64_t trips);
/* The same for a loop that runs at most trips times. */
void avr_loop_mark_max(struct avr *A, uint32_t head_label, int64_t trips);

/* Parts and symbols. */
struct avr_fn *avr_part(struct avr *A, const char *name, int kind);
uint32_t avr_sym(struct avr *A, int kind, uint32_t idx);
uint32_t avr_part_index(struct avr *A, const struct avr_fn *fn);

/* ---- avr_rt.c: the runtime (docs/avr.md §3, §4, §6.6, §6.8, §7) ------------- */

/* Helpers, by id: kind | width index. */
enum { H_MUL, H_SMUL, H_UDIV, H_UREM, H_DIV, H_REM, H_SPIN, H_UART, H_RUN, H__KINDS };
/* The symbol of helper kind for operands of w bytes (1, 2, 4, 8), made on
 * first use. */
uint32_t avr_helper(struct avr *A, int kind, uint32_t w);
/* The symbol of the trap stub for reason, made on first use. */
uint32_t avr_trap_stub(struct avr *A, int reason);
/* The symbol of __reboot, the restart behind a micronucleus bootloader
 * (docs/hw.md §5), made on first use. */
#define AVR_REBOOT_PART (-100)
uint32_t avr_reboot_sym(struct avr *A);
/* Emits the vector table and the startup, after the functions. */
void avr_emit_vectors(struct avr *A, struct avr_fn *vec);
void avr_emit_init(struct avr *A, struct avr_fn *init);
/* Emits the bodies of the runtime parts made on demand. */
void avr_emit_runtime(struct avr *A);
/* The symbol of the soft UART transmitter for bits of `cycles` cycles
 * (docs/avr.md §6.9), made on first use; UINT32_MAX after reporting
 * that more than AVR_MAX_UARTS bit times are used. */
uint32_t avr_uart_helper(struct avr *A, uint32_t cycles);
/* The exact-cycle delay of docs/avr.md §6.8, inline into A->cur. Returns
 * 0, or -1 when c is beyond the longest delay. */
int avr_emit_delay(struct avr *A, uint64_t c);

/* ---- avr_out.c: layout, encoding, records and writers ------------------------- */

/* Relaxes the branches of every part, lays the image out, resolves the
 * symbols, encodes and checks every word against avr_decode, and fills
 * the records. Returns 0, or -1 after an error. */
int avr_link(struct avr *A);

/* Size in bytes of a scalar of type t (docs/ir.md §1). */
uint32_t avr_scalar_size(struct type *t);

/* The argument registers of a call (or of a helper call) with n operands
 * of the given sizes (docs/avr.md §5): base[i] is operand i's first
 * register, or 0 when it would need the stack. Returns the mask of the
 * registers used. */
uint32_t avr_arg_regs(const uint32_t *sizes, uint32_t n, uint8_t *base);

/* The stack arguments of a call with n operands of the given sizes
 * (docs/avr.md §5): off[i] is operand i's byte offset from the first
 * stack argument (for those whose base is 0). Returns their total bytes. */
uint32_t avr_stack_args(const uint32_t *sizes, uint32_t n, const uint8_t *base, uint32_t *off);

/* The register a result of size n is returned in (docs/avr.md §5). */
uint8_t avr_ret_reg(uint32_t n);

/* Does in call a function or a helper (so the call-used registers do not
 * survive it)? Sets *args to the mask of argument registers it uses. */
int avr_calllike(struct avr *A, const struct ir_func *f, const struct ir_insn *in, uint32_t *args);

/* The registers a call-like instruction (avr_calllike) may change: the
 * call-used ones, or for the soft UART's transmitter its own few
 * (docs/avr.md §6.9). */
uint32_t avr_clobbers(struct avr *A, const struct ir_func *f, const struct ir_insn *in);

/* The soft UART's transmitter (docs/avr.md §6.9): the byte in r24, the
 * pin's mask in r25, which it keeps; it changes r0, r18, r19, r24 and X
 * (and r20, Z for slow bauds: avr_uart_clobbers). */
#define UART_BYTE_REG 24
#define UART_MASK_REG 25
uint32_t avr_uart_clobbers(uint32_t cycles);

/* Register allocation of f (avr_ra.c). Temporaries in tmp; the result in
 * the image's arena. Returns 0, or -1 after an error. */
int avr_ra_run(struct avr *A, struct ir_func *f, arena *tmp, struct avr_ra *out);

/* The type of IR register r of f. */
static inline struct type *avr_rty(const struct ir_func *f, uint32_t r)
{
	return f->regs[r].ty;
}

#endif
