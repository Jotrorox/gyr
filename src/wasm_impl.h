#ifndef GYR_WASM_IMPL_H
#define GYR_WASM_IMPL_H

#include "wasm.h"
#include "diag.h"
#include "simd.h"
#include "wasm_ops.h"

#include <assert.h>
#include <string.h>

/* Core Wasm values, also the binary value type codes. Slices travel as
 * two i32 values, data first. Aggregates use the IR's addresses and sret. */
enum w_type { W_VOID = 0x40, W_I32 = 0x7f, W_I64 = 0x7e, W_F32 = 0x7d, W_F64 = 0x7c, W_V128 = 0x7b };
#define W_MAX_PARAMS (2 * IR_MAX_ARGS + 1)
#define W_PAGE 65536u
#define W_MAX_MEMORY 0x7fff0000u
#define W_MAX_LOCALS 50000u
#define W_MAX_BODY (7u * 1024 * 1024)
#define W_MAX_RUNTIME 32u  /* extra function records, including runtime imports */
#define W_WASI "wasi_snapshot_preview1"

struct w_sig {
	uint8_t np, nr;
	uint8_t p[W_MAX_PARAMS], r[2];
};

struct w_buf {
	arena *a;
	uint8_t *p;
	size_t n, cap;
};

/* A selected instruction. op is a core opcode, 0x100 + a 0xfc
 * subopcode or 0x200 + a 0xfd subopcode. A call names a function
 * record until imports have been numbered. */
struct w_ins {
	uint16_t op;
	uint8_t align;
	uint64_t imm;
};

/* During planning, target holds block numbers. Selection resolves them
 * to relative label depths. The last entry is the default. */
struct w_table {
	uint32_t n, reg, base;
	uint32_t target[];
};

struct w_func {
	const char *name, *module, *export_as;  /* module != NULL for imports */
	struct ir_func *ir;
	uint32_t type, index, table, frame;
	uint32_t *slot, *copy;   /* frame offsets of IR slots and by-value parameters */
	uint64_t depth;
	uint32_t next;   /* deepest direct callee, or IR_NONE */
	int unknown;
	struct w_ins *ins;
	uint32_t n, cap;
	uint8_t *local;
	const char **local_name;   /* debug names in final local order */
	uint32_t nlocals, caplocals;   /* includes parameters */
};

struct w_repeat {
	uint32_t addr, stride, count;
	uint8_t byte;   /* stride 1: the fill value; otherwise an active data segment seeds the prefix */
};

struct w_data {
	uint32_t addr, size;
	const uint8_t *bytes;
};

enum w_global { W_HEAP, W_SP, W_TEST, W_VERDICT, W_COUNT_GLOBALS };

struct w_module {
	struct ir_program *ir;
	arena *a;
	arena tmp;   /* rewound between functions */
	struct a64_image *img;
	FILE *listing;
	unsigned flags;
	int running, command, optimize, debug, fixed, import_memory;
	struct w_sig *types;
	uint32_t ntypes;
	struct w_func *funcs;
	uint32_t nfuncs, maxfuncs, nimports, ntable;
	struct w_data *data;
	uint32_t ndata, capdata;
	struct w_repeat *repeat;
	uint32_t nrepeat, init_fn;
	uint32_t *addr;   /* by static id */
	uint32_t end, args, entry, hook, trap_record;
	uint32_t globals[W_COUNT_GLOBALS];
	uint32_t nglobals;
	uint32_t captraps, clock_sub;
	uint32_t statics_fn, trap_fn, write_fn, exit_fn, digits, site, reasons[IRT__COUNT];
};

struct w_gen {
	struct w_module *m;
	struct w_func *fn;
	struct ir_func *f;
	uint32_t *reg;   /* IR register -> local */
	uint32_t fp, pc;
	span sp;
};

/* wasm.c: types, functions, data layout and the module driver. */
int w_pair(const struct type *t);
int w_signed(const struct type *t);
uint32_t w_size(struct type *t);
uint8_t w_type(struct type *t);
uint32_t w_align(uint32_t n, uint32_t a);
uint32_t w_function(struct w_module *m, const char *name, const char *module, const struct w_sig *sig);
uint32_t w_import(struct w_module *m, const char *name, const char *args, uint8_t result);
uint32_t w_local(struct w_gen *g, uint8_t type);
uint32_t w_alloc(struct w_module *m, uint32_t size, uint32_t align, span sp);
void w_data(struct w_module *m, uint32_t addr, const uint8_t *init, uint32_t size);
void w_put32(uint8_t *p, uint32_t n);

/* wasm_out.c: binary / text encoding of the same selected instructions. */
void w_emit(struct w_gen *g, unsigned op, uint64_t imm);
void w_mem(struct w_gen *g, unsigned op, uint32_t offset, uint8_t align);
void w_output(struct w_module *m);
void w_finish(struct w_gen *g);

static inline void w_op(struct w_gen *g, unsigned op) { w_emit(g, op, 0); }
static inline void w_i32(struct w_gen *g, uint32_t v) { w_emit(g, W_I32_CONST, v); }
static inline void w_get(struct w_gen *g, uint32_t k) { w_emit(g, W_LOCAL_GET, k); }
static inline void w_set(struct w_gen *g, uint32_t k) { w_emit(g, W_LOCAL_SET, k); }
static inline void w_tee(struct w_gen *g, uint32_t k) { w_emit(g, W_LOCAL_TEE, k); }
static inline void w_call(struct w_gen *g, uint32_t fn) { w_emit(g, W_CALL, fn); }
static inline void w_if(struct w_gen *g) { w_emit(g, W_IF, W_VOID); }
static inline void w_end(struct w_gen *g) { w_op(g, W_END); }
static inline struct type *w_regty(struct w_gen *g, uint32_t r)
{
	return r < g->f->nregs ? g->f->regs[r].ty : NULL;
}
static inline struct type *w_ty(struct w_gen *g, struct ir_opnd a, struct type *fallback)
{
	return a.kind == IRO_REG ? w_regty(g, a.reg) : fallback;
}

/* wasm_stack.c: frame layout and maximum simultaneously live bytes. */
void w_plan_stack(struct w_module *m);
void w_frame_addr(struct w_gen *g, uint32_t off);
void w_print_stack(const struct w_module *m, FILE *out);

/* wasm_cfg.c: structure the CFG. wasm_sel.c and wasm_simd.c: selection. */
void w_compile(struct w_gen *g);
int w_fuse_check(struct w_gen *g, const struct ir_insn *check, const struct ir_insn *value);
void w_number(struct w_gen *g, const struct ir_insn *in);
void w_select(struct w_gen *g, const struct ir_insn *in);
void w_init_statics(struct w_module *m);
void w_return(struct w_gen *g);
void w_value(struct w_gen *g, struct ir_opnd a, struct type *t);
void w_const(struct w_gen *g, uint8_t type, uint64_t bits);
void w_norm(struct w_gen *g, struct type *t);
void w_simd(struct w_gen *g, const struct ir_insn *in);
void w_trap(struct w_gen *g, int reason);
void w_check(struct w_gen *g, int reason);
void w_exit(struct w_gen *g);
void w_spin(struct w_gen *g, struct ir_opnd duration);
void w_runtime(struct w_module *m);
void w_optimize(struct w_gen *g);

#endif
