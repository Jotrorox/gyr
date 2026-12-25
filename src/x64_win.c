/* The x86-64 backend on Windows (Phase 4, task 92; docs/windows.md): the
 * Win64 convention at the boundary, the runtime's OS primitives over
 * kernel32, _start's Windows steps, the console control handler, the
 * unhandled-exception filter, the thread runtime over CreateThread and a
 * TLS slot, and the PE32+ image through src/pe.c.
 *
 * Gyr calls Gyr with the backend's own convention (System V's registers,
 * docs/x64.md §3) on Windows too: nothing outside the image sees those
 * calls, so they need not be Win64's, and keeping them keeps one
 * allocator, one selection and one set of runtime helpers for both x86-64
 * hosts. What Windows calls or is called by follows Win64 (docs/windows.md
 * §2): an import is called with its first four words in rcx, rdx, r8, r9,
 * the rest from [rsp + 32] above the 32 bytes of shadow space the caller
 * reserves, rsp 16-aligned (x64_sel.c's gen_host_call, x64_win_outgoing);
 * a callback Windows calls (the exception handler and filter, the console
 * handler, a thread's entry) saves what Win64 has its callee keep (rbx,
 * rbp, rdi, rsi, r12-r15 and xmm6-xmm15) before it runs Gyr code. Since
 * Win64's callee-saved set holds System V's (rbx, rbp, r12-r15), a Gyr
 * function's values survive an import's call wherever they survive a Gyr
 * call; the allocator needs no change.
 *
 * The runtime's helpers (x64_rt.c, x64_threads.c) are written against a
 * few system calls (write, exit_group, exit, mmap, mprotect, munmap,
 * mincore, clock_gettime). On Windows x64_em_syscall emits a call of a
 * primitive standing for each (__gyr_w_*), which keeps the system call's
 * contract — arguments in rdi, rsi, rdx, r10, r8, r9, the result (or
 * -error) in rax, every general register but rax, rcx and r11 kept — and
 * makes the kernel32 calls, so those helpers are one
 * source for both hosts (docs/windows.md §4.1). */

#include "x64_impl.h"
#include "diag.h"
#include "host_dbg.h"
#include "pe.h"
#include "prof.h"
#include "stacks.h"

#include <stdio.h>
#include <string.h>

#define K32  "kernel32.dll"
#define TEB_STACK_BASE     0x08u
#define TEB_THREAD_ID      0x48u
#define TEB_DEALLOC_STACK  0x1478u
#define TEB_TLS_SLOTS      0x1480u
#define TLS_SLOTS          64u
#define W_MEM_COMMIT       0x1000u
#define W_MEM_RESERVE      0x2000u
#define W_MEM_DECOMMIT     0x4000u
#define W_MEM_RELEASE      0x8000u
#define W_PAGE_READWRITE   0x04u
#define W_SEM_FLAGS        0x8003u   /* SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX */
#define W_STACK_GUARANTEE  (32u << 10)
#define W_STACK_RESERVE    (8u << 20)
#define W_STACK_COMMIT     (64u << 10)
#define W_OS_GUARD         4096u     /* a stack's lowest page, which the OS never commits */
#define W_RESIDENT_BATCH   64u       /* pages a K32QueryWorkingSetEx call asks about */
#define SYS_CLOCK_GETTIME  228u

#define SLOT_STATE    0
#define SLOT_TID      4
#define SLOT_FLAGS    12
#define SLOT_NOTIFY   16
#define SLOT_RESULT   24
#define SLOT_MAP      32
#define SLOT_MAP_LEN  40
#define SLOT_DS       48
#define SLOT_DS_LEN   56
#define SLOT_HANDLE   64

const uint8_t x64_win_args[4] = {X64_RCX, X64_RDX, X64_R8, X64_R9};

int x64_win(const struct x64_ctx *C)
{
	return C && C->hm && C->hm->os == HOST_OS_WINDOWS;
}

uint32_t x64_win_outgoing(uint32_t nargs)
{
	return x64_align_up(32u + 8u * (nargs > 4u ? nargs - 4u : 0u), 16u);
}

static struct x64_mem AT(uint8_t base, int32_t off)
{
	return x64_mem_disp(base, off);
}

/* ---- the Win64 convention of a C function (docs/windows.md §2.1) ------------------ */

/* An aggregate Win64 passes or returns in a register: 1, 2, 4 or 8 bytes. */
static int win_in_reg(uint32_t sz)
{
	return sz == 1u || sz == 2u || sz == 4u || sz == 8u;
}

/* f's convention as Win64 has it, in x64_abi's terms: each argument word
 * takes the next slot, the first four in rcx, rdx, r8, r9 (or xmm0-xmm3
 * for a float, by position), the fifth on at [rsp + 32 + 8 × (slot - 4)]
 * above the shadow space; an aggregate of 1, 2, 4 or 8 bytes by value in
 * its slot, any other as the address of the caller's copy; a slice two
 * slots, which may straddle r9 and the stack (split); a result aggregate
 * of 1, 2, 4 or 8 bytes in rax, any other through the address in the
 * first slot, which the callee returns in rax. stack_args counts the
 * shadow space. */
void x64_win_compute_abi(const struct ir_func *f, struct x64_abi *a)
{
	memset(a, 0, sizeof *a);
	a->np = f->nparams;
	for (uint32_t i = 0; i < IR_MAX_ARGS + 1; i++)
		a->reg[i] = -1;
	uint32_t slot = 0;
#define SLOT_OFF(s) (32u + 8u * ((s) - 4u))
	if (f->sret) {
		struct type *rt = f->ret;
		uint32_t rsz = rt && type_layout(rt) == 0 ? rt->size : 0;
		a->ret_size = rsz;
		if (rsz <= 8u && (win_in_reg(rsz) || !rsz)) {
			a->ret_agg = 1;
			a->ret_cls = rsz ? X64C_GPR : X64C_NONE;
		} else {
			a->ret_mem = 1;
			a->ret_cls = X64C_NONE;
		}
		if (a->np > 0) {
			a->cls[0] = X64C_GPR;
			a->nwords[0] = a->ret_mem;
			if (a->ret_mem)
				a->reg[0] = (int8_t)x64_win_args[slot++];
		}
	} else {
		a->ret_cls = (uint8_t)x64_reg_class(f->ret);
	}
	for (uint32_t j = f->sret ? 1u : 0u; j < a->np && j <= IR_MAX_ARGS; j++) {
		struct type *pt = j < f->nregs ? f->regs[j].ty : NULL;
		if (f->byval && f->byval[j]) {
			struct type *agg = pt && pt->kind == TY_REF ? pt->a : pt;
			uint32_t sz = agg && type_layout(agg) == 0 ? agg->size : 8u;
			a->byval[j] = 1;
			a->size[j] = sz;
			a->cls[j] = X64C_GPR;
			if (sz == 0)
				continue;
			a->nwords[j] = 1;
			a->byref[j] = !win_in_reg(sz);
		} else {
			enum x64_rclass cls = x64_reg_class(pt);
			a->cls[j] = (uint8_t)cls;
			if (cls == X64C_NONE)
				continue;
			a->nwords[j] = cls == X64C_PAIR ? 2u : 1u;
		}
		int fp = a->cls[j] == X64C_F32 || a->cls[j] == X64C_F64;
		if (a->nwords[j] == 2u && slot == 3u) {   /* the pointer in r9, the length on the stack */
			a->reg[j] = (int8_t)X64_R9;
			a->split[j] = 1;
			a->stk_off[j] = SLOT_OFF(4u);
			slot = 5u;
			continue;
		}
		if (slot < 4u) {
			a->reg[j] = (int8_t)(fp ? slot : x64_win_args[slot]);
			if (a->nwords[j] == 2u)
				a->reg2[j] = x64_win_args[slot + 1u];
		} else {
			a->stk_off[j] = SLOT_OFF(slot);
		}
		slot += a->nwords[j];
	}
#undef SLOT_OFF
	a->stack_args = x64_win_outgoing(slot);
}

static struct x64_fn *helper_fn(struct x64_ctx *C, enum x64_helper h, const char *name)
{
	uint32_t idx = 0;
	struct x64_fn *fn = x64_new_fn(C, name, NULL, &idx);
	fn->is_helper = 1;
	C->syms[C->helper_sym[h]].idx = idx;
	C->cur = fn;
	return fn;
}

/* call [rip + IAT slot of NAME]: rsp 16-aligned, the shadow space at [rsp] */
static void wcall(struct x64_ctx *C, const char *name)
{
	x64_em_call_got(C, x64_add_import(C, name, K32));
}

static void store_imm(struct x64_ctx *C, uint8_t sz, struct x64_mem m, int32_t v)
{
	struct x64_mi *mi = x64_emit(C, XM_MOV_MI);
	mi->sz = sz;
	mi->mem = m;
	mi->imm = v;
}

/* rd = gs:[off] (the TEB) */
static void teb_load(struct x64_ctx *C, uint8_t sz, uint8_t rd, uint32_t off)
{
	uint8_t b[16];
	size_t n = 0;
	b[n++] = 0x65;
	n += x64_mov_rm(b + n, sz, rd, x64_mem_disp(X64_NO_REG, (int32_t)off));
	x64_em_raw(C, b, n);
}

static uint32_t ctrl_lock(struct x64_ctx *C)
{
	if (C->bss_ctrl_lock_sym == UINT32_MAX)   /* [0] the SRW lock, [8] its owner's thread id */
		C->bss_ctrl_lock_sym = x64_add_bss(C, 16u, 8u);
	return C->bss_ctrl_lock_sym;
}

/* ---- the OS primitives (docs/windows.md §4.1) ------------------------------------ */

#define SHIM_SAVED  48    /* rdi, rsi, rdx, r8, r9, r10 below rbp */
#define SHIM_FRAME  64    /* the shadow space, then the fifth argument on and locals */

/* A primitive's frame: rbp, the System V argument registers a Win64 call
 * may clobber, rsp aligned, then [rsp, rsp + 32) the shadow space and
 * [rsp + 32, rsp + 64) the fifth and later arguments and locals. rdi,
 * rsi, rdx, r10, r8, r9 are [rbp - 8], [rbp - 16], [rbp - 24], [rbp - 48],
 * [rbp - 32], [rbp - 40]. The XMM registers are not kept: no value lives
 * in one across a helper's call (the allocator spills every float and
 * vector across a call or helper, docs/x64.md §4), and the runtime's own
 * code keeps none in them. */
static void shim_begin(struct x64_ctx *C, enum x64_helper h, const char *name)
{
	static const uint8_t saved[6] = {X64_RDI, X64_RSI, X64_RDX, X64_R8, X64_R9, X64_R10};
	struct x64_fn *fn = helper_fn(C, h, name);
	fn->stack_frame = 8u + 8u + SHIM_SAVED + 8u + SHIM_FRAME;
	x64_em_push(C, X64_RBP);
	x64_em_mov_rr(C, X64_SZ64, X64_RBP, X64_RSP);
	for (int k = 0; k < 6; k++)
		x64_em_push(C, saved[k]);
	x64_em_alu_ri(C, X64_ALU_AND, X64_SZ64, X64_RSP, -16);
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, SHIM_FRAME);
}

static void shim_end(struct x64_ctx *C)
{
	static const uint8_t saved[6] = {X64_RDI, X64_RSI, X64_RDX, X64_R8, X64_R9, X64_R10};
	x64_em_lea(C, X64_RSP, AT(X64_RBP, -SHIM_SAVED));
	for (int k = 6; k-- > 0;)
		x64_em_pop(C, saved[k]);
	x64_em_pop(C, X64_RBP);
	x64_emit(C, XM_RET);
}

/* rax = -GetLastError() */
static void last_error(struct x64_ctx *C)
{
	wcall(C, "GetLastError");
	x64_em_mov_rr(C, X64_SZ32, X64_RAX, X64_RAX);
	x64_em_unary(C, X64_UN_NEG, X64_SZ64, X64_RAX);
}

/* rax = BOOL in eax ? 0 : -GetLastError() */
static void bool_result(struct x64_ctx *C)
{
	uint32_t ok = x64_new_label(C), done = x64_new_label(C);
	x64_em_test_rr(C, X64_SZ32, X64_RAX, X64_RAX);
	x64_em_jcc(C, X64_CC_NE, ok);
	last_error(C);
	x64_em_jmp(C, done);
	x64_place_label(C, ok);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, 0);
	x64_place_label(C, done);
}

/* write(fd = rdi, buf = rsi, len = rdx): 0, 1 and 2 are GetStdHandle's
 * (docs/windows.md §3.1), anything else a handle; WriteFile */
static void emit_w_write(struct x64_ctx *C)
{
	shim_begin(C, X64H_W_WRITE, "__gyr_w_write");
	uint32_t handle = x64_new_label(C), have = x64_new_label(C), fail = x64_new_label(C);
	uint32_t done = x64_new_label(C);
	x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ64, X64_RDI, 2);
	x64_em_jcc(C, X64_CC_A, handle);
	x64_em_mov_ri(C, X64_SZ32, X64_RCX, (int64_t)(uint32_t)-10);
	x64_em_alu_rr(C, X64_ALU_SUB, X64_SZ32, X64_RCX, X64_RDI);
	wcall(C, "GetStdHandle");
	x64_em_mov_rr(C, X64_SZ64, X64_RCX, X64_RAX);
	x64_em_jmp(C, have);
	x64_place_label(C, handle);
	x64_em_mov_rr(C, X64_SZ64, X64_RCX, X64_RDI);
	x64_place_label(C, have);
	x64_em_mov_rr(C, X64_SZ64, X64_RDX, X64_RSI);
	x64_em_mov_rm(C, X64_SZ32, X64_R8, AT(X64_RBP, -24));
	x64_em_lea(C, X64_R9, AT(X64_RSP, 40));
	store_imm(C, X64_SZ64, AT(X64_RSP, 32), 0);
	store_imm(C, X64_SZ64, AT(X64_RSP, 40), 0);
	wcall(C, "WriteFile");
	x64_em_test_rr(C, X64_SZ32, X64_RAX, X64_RAX);
	x64_em_jcc(C, X64_CC_E, fail);
	x64_em_mov_rm(C, X64_SZ32, X64_RAX, AT(X64_RSP, 40));
	x64_em_jmp(C, done);
	x64_place_label(C, fail);
	last_error(C);
	x64_place_label(C, done);
	shim_end(C);
}

/* exit_group(edi) and exit(edi): ExitProcess, ExitThread */
static void emit_w_exit(struct x64_ctx *C, enum x64_helper h)
{
	int thread = h == X64H_W_EXIT_THREAD;
	struct x64_fn *fn = helper_fn(C, h, thread ? "__gyr_w_exit_thread" : "__gyr_w_exit");
	fn->stack_frame = 8u + 15u + 32u;
	/* it never returns: nothing to keep, the stack aligned for the call */
	x64_em_alu_ri(C, X64_ALU_AND, X64_SZ64, X64_RSP, -16);
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 32);
	x64_em_mov_rr(C, X64_SZ32, X64_RCX, X64_RDI);
	wcall(C, thread ? "ExitThread" : "ExitProcess");
	x64_emit(C, XM_UD2);
}

/* Only data stacks can grow into a reservation. Other mappings (including
 * the thread block) must be writable as soon as the call returns. */
static void emit_w_mmap(struct x64_ctx *C, enum x64_helper h)
{
	int reserve = h == X64H_W_DS_RESERVE;
	shim_begin(C, h, reserve ? "__gyr_w_ds_reserve" : "__gyr_w_mmap");
	uint32_t done = x64_new_label(C);
	x64_em_mov_ri(C, X64_SZ32, X64_RCX, 0);
	x64_em_mov_rr(C, X64_SZ64, X64_RDX, X64_RSI);
	x64_em_mov_ri(C, X64_SZ32, X64_R8, W_MEM_RESERVE | (reserve ? 0 : W_MEM_COMMIT));
	x64_em_mov_ri(C, X64_SZ32, X64_R9, W_PAGE_READWRITE);
	wcall(C, "VirtualAlloc");
	x64_em_test_rr(C, X64_SZ64, X64_RAX, X64_RAX);
	x64_em_jcc(C, X64_CC_NE, done);
	x64_em_mov_ri(C, X64_SZ64, X64_RAX, -12);   /* -ENOMEM */
	x64_place_label(C, done);
	shim_end(C);
}

/* One zero-initialized end offset per stack. Main uses the space after
 * __gyr_ds, each worker the tail of its own block. */
uint32_t x64_win_ds_table(const struct x64_ctx *C, uint32_t thread)
{
	return thread ? x64_align_up(C->tls_size[thread], 8u) : 16u;
}

void x64_win_ds_grow(struct x64_ctx *C, uint32_t thread, uint32_t k, uint8_t top)
{
	const struct ds_stack *s = &C->ir->p->stacks->s[k];
	int32_t off = (int32_t)(x64_win_ds_table(C, thread) + 8u * k);
	uint32_t done = x64_new_label(C);
	x64_em_mov_rr(C, X64_SZ64, X64_RAX, top);
	if (thread)
		x64_win_tls_base(C, X64_RCX);
	else
		x64_em_lea_sym(C, X64_RCX, C->bss_ds_base_sym, 0);
	x64_em_alu_rm(C, X64_ALU_CMP, X64_SZ64, X64_RAX, AT(X64_RCX, off));
	x64_em_jcc(C, X64_CC_BE, done);
	x64_em_mov_rm(C, X64_SZ64, X64_RDX, AT(X64_RCX, thread ? X64_TB_DS : 0));
	x64_em_lea(C, X64_RCX, AT(X64_RCX, off));
	x64_em_mov_ri(C, X64_SZ64, X64_R8, (int64_t)s->base);
	x64_em_mov_ri(C, X64_SZ64, X64_R9, (int64_t)s->guard_at);
	x64_em_call_sym(C, x64_need_helper(C, X64H_W_DS_GROW));
	x64_place_label(C, done);
}

/* rax = requested top, rcx = &committed, rdx = region, [r8, r9) =
 * stack offsets. Round up in 64 KiB steps, capped at the guard even
 * when a bulk extend will overrun it. The original store still faults
 * at its own source location. The first commit can start mid-page. */
static void emit_w_ds_grow(struct x64_ctx *C)
{
	shim_begin(C, X64H_W_DS_GROW, "__gyr_w_ds_grow");
	uint32_t fits = x64_new_label(C), first = x64_new_label(C);
	uint32_t ok = x64_new_label(C), done = x64_new_label(C);
	x64_em_mov_rr(C, X64_SZ64, X64_RDI, X64_RCX);
	x64_em_add_imm(C, X64_RSI, X64_RAX, 65535);
	x64_em_alu_ri(C, X64_ALU_AND, X64_SZ64, X64_RSI, -65536);
	x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ64, X64_RSI, X64_R9);
	x64_em_jcc(C, X64_CC_BE, fits);
	x64_em_mov_rr(C, X64_SZ64, X64_RSI, X64_R9);
	x64_place_label(C, fits);
	x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RDI, 0));
	x64_em_test_rr(C, X64_SZ64, X64_RAX, X64_RAX);
	x64_em_jcc(C, X64_CC_E, first);
	x64_em_mov_rr(C, X64_SZ64, X64_R8, X64_RAX);
	x64_place_label(C, first);
	x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ64, X64_RSI, X64_R8);
	x64_em_jcc(C, X64_CC_BE, done);
	/* A compiler-generated allocation must preserve the application's
	 * last error, even between a failed import and GetLastError. */
	x64_em_alu_rr(C, X64_ALU_ADD, X64_SZ64, X64_RDX, X64_R8);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 40), X64_RDX);
	x64_em_mov_rr(C, X64_SZ64, X64_RDX, X64_RSI);
	x64_em_alu_rr(C, X64_ALU_SUB, X64_SZ64, X64_RDX, X64_R8);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 48), X64_RDX);
	wcall(C, "GetLastError");
	x64_em_mov_mr(C, X64_SZ32, AT(X64_RSP, 32), X64_RAX);
	x64_em_mov_rm(C, X64_SZ64, X64_RCX, AT(X64_RSP, 40));
	x64_em_mov_rm(C, X64_SZ64, X64_RDX, AT(X64_RSP, 48));
	x64_em_mov_ri(C, X64_SZ32, X64_R8, W_MEM_COMMIT);
	x64_em_mov_ri(C, X64_SZ32, X64_R9, W_PAGE_READWRITE);
	wcall(C, "VirtualAlloc");
	x64_em_test_rr(C, X64_SZ64, X64_RAX, X64_RAX);
	x64_em_jcc(C, X64_CC_NE, ok);
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, IRT_STACK);
	x64_em_call_sym(C, x64_need_helper(C, X64H_TRAP));
	x64_place_label(C, ok);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RDI, 0), X64_RSI);
	x64_em_mov_rm(C, X64_SZ32, X64_RCX, AT(X64_RSP, 32));
	wcall(C, "SetLastError");
	x64_place_label(C, done);
	shim_end(C);
}

/* mprotect(addr = rdi, len = rsi, prot = rdx): PROT_NONE (a guard) is the
 * pages decommitted, reserved still, so that a touch is an access
 * violation; any other protection read-write */
static void emit_w_mprotect(struct x64_ctx *C)
{
	shim_begin(C, X64H_W_MPROTECT, "__gyr_w_mprotect");
	uint32_t rw = x64_new_label(C), done = x64_new_label(C);
	x64_em_mov_rr(C, X64_SZ64, X64_RCX, X64_RDI);
	x64_em_test_rr(C, X64_SZ32, X64_RDX, X64_RDX);
	x64_em_mov_rr(C, X64_SZ64, X64_RDX, X64_RSI);
	x64_em_jcc(C, X64_CC_NE, rw);
	x64_em_mov_ri(C, X64_SZ32, X64_R8, W_MEM_DECOMMIT);
	wcall(C, "VirtualFree");
	x64_em_jmp(C, done);
	x64_place_label(C, rw);
	x64_em_mov_ri(C, X64_SZ32, X64_R8, W_PAGE_READWRITE);
	x64_em_lea(C, X64_R9, AT(X64_RSP, 40));
	wcall(C, "VirtualProtect");
	x64_place_label(C, done);
	bool_result(C);
	shim_end(C);
}

/* munmap(addr = rdi, …): the whole allocation released */
static void emit_w_munmap(struct x64_ctx *C)
{
	shim_begin(C, X64H_W_MUNMAP, "__gyr_w_munmap");
	x64_em_mov_rr(C, X64_SZ64, X64_RCX, X64_RDI);
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, 0);
	x64_em_mov_ri(C, X64_SZ32, X64_R8, W_MEM_RELEASE);
	wcall(C, "VirtualFree");
	bool_result(C);
	shim_end(C);
}

/* mincore(addr = rdi, len = rsi, vec = rdx): each page's byte 1 when it is
 * in the process's working set (K32QueryWorkingSetEx's Valid bit), 64
 * pages a call through a buffer in .bss */
static void emit_w_resident(struct x64_ctx *C)
{
	uint32_t buf = x64_add_bss(C, W_RESIDENT_BATCH * 16u, 16u);
	shim_begin(C, X64H_W_RESIDENT, "__gyr_w_resident");
	uint32_t loop = x64_new_label(C), fill = x64_new_label(C), copy = x64_new_label(C);
	uint32_t ok = x64_new_label(C), fail = x64_new_label(C), done = x64_new_label(C);
	x64_em_shift_ri(C, X64_SH_SHR, X64_SZ64, X64_RSI, 12);   /* pages left; rdi the next */
	x64_place_label(C, loop);
	x64_em_test_rr(C, X64_SZ64, X64_RSI, X64_RSI);
	x64_em_jcc(C, X64_CC_E, ok);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, W_RESIDENT_BATCH);
	x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ64, X64_RSI, X64_RAX);
	struct x64_mi *m = x64_emit(C, XM_CMOVCC);
	m->cc = X64_CC_B;
	m->sz = X64_SZ64;
	m->rd = X64_RAX;
	m->rs = X64_RSI;
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 40), X64_RAX);   /* this batch */
	x64_em_lea_sym(C, X64_R11, buf, 0);
	x64_em_mov_ri(C, X64_SZ32, X64_RCX, 0);
	x64_place_label(C, fill);
	x64_em_mov_rr(C, X64_SZ64, X64_RDX, X64_RCX);
	x64_em_shift_ri(C, X64_SH_SHL, X64_SZ64, X64_RDX, 12);
	x64_em_alu_rr(C, X64_ALU_ADD, X64_SZ64, X64_RDX, X64_RDI);
	x64_em_mov_rr(C, X64_SZ64, X64_R8, X64_RCX);
	x64_em_shift_ri(C, X64_SH_SHL, X64_SZ64, X64_R8, 4);
	x64_em_mov_mr(C, X64_SZ64, x64_mem_sib(X64_R11, X64_R8, 1, 0), X64_RDX);
	store_imm(C, X64_SZ64, x64_mem_sib(X64_R11, X64_R8, 1, 8), 0);
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_RCX, 1);
	x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ64, X64_RCX, X64_RAX);
	x64_em_jcc(C, X64_CC_B, fill);
	x64_em_mov_ri(C, X64_SZ64, X64_RCX, -1);   /* GetCurrentProcess() */
	x64_em_mov_rr(C, X64_SZ64, X64_RDX, X64_R11);
	x64_em_mov_rr(C, X64_SZ64, X64_R8, X64_RAX);
	x64_em_shift_ri(C, X64_SH_SHL, X64_SZ64, X64_R8, 4);
	wcall(C, "K32QueryWorkingSetEx");
	x64_em_test_rr(C, X64_SZ32, X64_RAX, X64_RAX);
	x64_em_jcc(C, X64_CC_E, fail);
	x64_em_lea_sym(C, X64_R11, buf, 0);
	x64_em_mov_rm(C, X64_SZ64, X64_RDX, AT(X64_RBP, -24));   /* vec */
	x64_em_mov_rm(C, X64_SZ64, X64_R8, AT(X64_RSP, 40));
	x64_em_mov_ri(C, X64_SZ32, X64_RCX, 0);
	x64_place_label(C, copy);
	x64_em_mov_rr(C, X64_SZ64, X64_R9, X64_RCX);
	x64_em_shift_ri(C, X64_SH_SHL, X64_SZ64, X64_R9, 4);
	x64_em_mov_rm(C, X64_SZ64, X64_RAX, x64_mem_sib(X64_R11, X64_R9, 1, 8));
	x64_em_alu_ri(C, X64_ALU_AND, X64_SZ32, X64_RAX, 1);
	x64_em_store(C, 1, x64_mem_sib(X64_RDX, X64_RCX, 1, 0), X64_RAX);
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_RCX, 1);
	x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ64, X64_RCX, X64_R8);
	x64_em_jcc(C, X64_CC_B, copy);
	x64_em_alu_rr(C, X64_ALU_ADD, X64_SZ64, X64_RDX, X64_R8);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RBP, -24), X64_RDX);
	x64_em_alu_rr(C, X64_ALU_SUB, X64_SZ64, X64_RSI, X64_R8);
	x64_em_shift_ri(C, X64_SH_SHL, X64_SZ64, X64_R8, 12);
	x64_em_alu_rr(C, X64_ALU_ADD, X64_SZ64, X64_RDI, X64_R8);
	x64_em_jmp(C, loop);
	x64_place_label(C, ok);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, 0);
	x64_em_jmp(C, done);
	x64_place_label(C, fail);
	last_error(C);
	x64_place_label(C, done);
	shim_end(C);
}

/* clock_gettime(CLOCK_MONOTONIC, ts = rsi): QueryPerformanceCounter over
 * its frequency, as seconds and nanoseconds */
static void emit_w_clock(struct x64_ctx *C)
{
	shim_begin(C, X64H_W_CLOCK, "__gyr_w_clock");
	x64_em_lea(C, X64_RCX, AT(X64_RSP, 32));
	wcall(C, "QueryPerformanceCounter");
	x64_em_lea(C, X64_RCX, AT(X64_RSP, 40));
	wcall(C, "QueryPerformanceFrequency");
	x64_em_mov_rm(C, X64_SZ64, X64_RCX, AT(X64_RSP, 40));
	x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RSP, 32));
	x64_emit(C, XM_CQO)->sz = X64_SZ64;
	x64_em_unary(C, X64_UN_IDIV, X64_SZ64, X64_RCX);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSI, 0), X64_RAX);
	struct x64_mi *m = x64_emit(C, XM_IMUL_RRI);
	m->sz = X64_SZ64;
	m->rd = X64_RAX;
	m->rs = X64_RDX;
	m->imm = 1000000000;
	x64_emit(C, XM_CQO)->sz = X64_SZ64;
	x64_em_unary(C, X64_UN_IDIV, X64_SZ64, X64_RCX);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSI, 8), X64_RAX);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, 0);
	shim_end(C);
}

void x64_win_os_call(struct x64_ctx *C, uint32_t nr)
{
	enum x64_helper h;
	switch (nr) {
	case X64_SYS_WRITE: h = X64H_W_WRITE; break;
	case X64_SYS_EXIT_GROUP: h = X64H_W_EXIT; break;
	case X64_SYS_EXIT: h = X64H_W_EXIT_THREAD; break;
	case X64_SYS_MMAP: h = X64H_W_MMAP; break;
	case X64_SYS_MPROTECT: h = X64H_W_MPROTECT; break;
	case X64_SYS_MUNMAP: h = X64H_W_MUNMAP; break;
	case X64_SYS_MINCORE: h = X64H_W_RESIDENT; break;
	case SYS_CLOCK_GETTIME: h = X64H_W_CLOCK; break;
	default:
		error_plain("x86-64: the Windows runtime has no primitive for Linux system call %u "
			    "(docs/targets.md)", nr);
		C->errors++;
		return;
	}
	x64_em_call_sym(C, x64_need_helper(C, h));
}

/* ---- the unhandled-exception filter (docs/windows.md §4.3) ------------------------ */

/* A fault no handler took: one line naming the exception and its address,
 * then the statics (--statics) and the process's end with status 128 +
 * the POSIX signal it stands for, as a fault ends a program on the other
 * hosts (gyr run and the corpus read a fault so). rcx = the
 * EXCEPTION_POINTERS; it never returns. */
static void emit_w_fault(struct x64_ctx *C)
{
	static const struct { uint32_t code; uint8_t sig; } map[] = {
		{0xC0000005u, 11}, {0xC00000FDu, 11}, {0xC000001Du, 4}, {0xC0000096u, 4},
		{0xC0000094u, 8}, {0xC0000095u, 8}, {0x80000003u, 5}, {0x80000002u, 7},
	};
	static const char pre[] = "gyr: fault: exception 0x";
	static const char mid[] = " at 0x";
	uint32_t ps = x64_add_rodata(C, pre, (uint32_t)(sizeof pre - 1u), 1u);
	uint32_t ms = x64_add_rodata(C, mid, (uint32_t)(sizeof mid - 1u), 1u);
	struct x64_fn *fn = helper_fn(C, X64H_W_FAULT, "__gyr_fault");
	fn->stack_frame = 8u + 8u + 24u + 64u;
	uint32_t found = x64_new_label(C);
	x64_em_push(C, X64_RBP);
	x64_em_mov_rr(C, X64_SZ64, X64_RBP, X64_RSP);
	x64_em_alu_ri(C, X64_ALU_AND, X64_SZ64, X64_RSP, -16);
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 64);
	x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RCX, 0));    /* ExceptionRecord */
	x64_em_mov_rm(C, X64_SZ32, X64_R12, AT(X64_RAX, 0));    /* ExceptionCode */
	x64_em_mov_rm(C, X64_SZ64, X64_R13, AT(X64_RAX, 16));   /* ExceptionAddress */
	x64_em_mov_ri(C, X64_SZ32, X64_RBX, 128u + 6u);         /* SIGABRT for the rest */
	for (size_t k = 0; k < sizeof map / sizeof map[0]; k++) {
		uint32_t next = x64_new_label(C);
		x64_em_mov_ri(C, X64_SZ32, X64_RAX, map[k].code);
		x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ32, X64_R12, X64_RAX);
		x64_em_jcc(C, X64_CC_NE, next);
		x64_em_mov_ri(C, X64_SZ32, X64_RBX, 128u + map[k].sig);
		x64_em_jmp(C, found);
		x64_place_label(C, next);
	}
	x64_place_label(C, found);
	x64_em_lea_sym(C, X64_RSI, ps, 0);
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, sizeof pre - 1u);
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, 2);
	x64_em_call_sym(C, x64_need_helper(C, X64H_W_WRITE));
	/* the code's eight hex digits, " at 0x", the address's sixteen, "\n" */
	for (int part = 0; part < 2; part++) {
		uint8_t x = part ? X64_R13 : X64_R12;
		uint32_t n = part ? 16u : 8u;
		uint32_t loop = x64_new_label(C);
		x64_em_mov_ri(C, X64_SZ32, X64_RCX, n);
		x64_place_label(C, loop);
		x64_em_mov_rr(C, X64_SZ32, X64_RAX, x);
		x64_em_alu_ri(C, X64_ALU_AND, X64_SZ32, X64_RAX, 15);
		x64_em_lea(C, X64_RDX, AT(X64_RAX, '0'));
		x64_em_lea(C, X64_R11, AT(X64_RAX, 'a' - 10));
		x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ32, X64_RAX, 10);
		struct x64_mi *m = x64_emit(C, XM_CMOVCC);
		m->cc = X64_CC_AE;
		m->sz = X64_SZ32;
		m->rd = X64_RDX;
		m->rs = X64_R11;
		x64_em_store(C, 1, x64_mem_sib(X64_RSP, X64_RCX, 1, 31), X64_RDX);
		x64_em_shift_ri(C, X64_SH_SHR, X64_SZ64, x, 4);
		x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ32, X64_RCX, 1);
		x64_em_jcc(C, X64_CC_NE, loop);
		if (part) {
			store_imm(C, X64_SZ8, AT(X64_RSP, 32 + 16), '\n');
			n++;
		}
		x64_em_lea(C, X64_RSI, AT(X64_RSP, 32));
		x64_em_mov_ri(C, X64_SZ32, X64_RDX, n);
		x64_em_mov_ri(C, X64_SZ32, X64_RDI, 2);
		x64_em_call_sym(C, x64_need_helper(C, X64H_W_WRITE));
		if (!part) {
			x64_em_lea_sym(C, X64_RSI, ms, 0);
			x64_em_mov_ri(C, X64_SZ32, X64_RDX, sizeof mid - 1u);
			x64_em_mov_ri(C, X64_SZ32, X64_RDI, 2);
			x64_em_call_sym(C, x64_need_helper(C, X64H_W_WRITE));
		}
	}
	if (C->flags & HOST_OPT_STATICS)
		x64_em_call_sym(C, x64_need_helper(C, X64H_STATICS));
	/* TerminateProcess(GetCurrentProcess(), status): no DLL's detach code
	 * runs on what may be an exhausted stack, as ExitProcess's would */
	x64_em_mov_ri(C, X64_SZ64, X64_RCX, -1);
	x64_em_mov_rr(C, X64_SZ32, X64_RDX, X64_RBX);
	wcall(C, "TerminateProcess");
	x64_emit(C, XM_UD2);
}

/* ---- the console control handler (docs/windows.md §4.4) --------------------------- */

/* BOOL handler(DWORD event), on a thread Windows makes for the event: the
 * #[isr(SIG)] fn of the signal the event stands for runs with the
 * handlers' lock held (what __gyr_sigmask blocks with), so that it runs
 * as an interrupt runs, between a masked section's ends; then the
 * completion port in hal.host.WAKE_PORT, if the executor made one, gets a
 * completion that ends its sleep. TRUE when the program handles the event
 * (Ctrl+C and Ctrl+Break then end nothing), else FALSE: Windows's own
 * handler ends the process. */
static void emit_w_ctrl(struct x64_ctx *C)
{
	static const uint8_t keep[7] = {X64_RBX, X64_RSI, X64_RDI, X64_R12, X64_R13, X64_R14, X64_R15};
	static const struct { uint32_t event; uint32_t sig; } ev[] = {
		{0, 2}, {1, 21}, {2, 15}, {5, 15}, {6, 15},
	};
	uint32_t lock = ctrl_lock(C);
	struct x64_fn *fn = helper_fn(C, X64H_W_CTRL, "__gyr_ctrl");
	fn->stack_frame = 8u + 8u + 56u + 8u + 32u + 160u;
	uint32_t none = x64_new_label(C), out = x64_new_label(C), sig = x64_new_label(C);
	x64_em_push(C, X64_RBP);
	x64_em_mov_rr(C, X64_SZ64, X64_RBP, X64_RSP);
	for (int k = 0; k < 7; k++)
		x64_em_push(C, keep[k]);
	x64_em_alu_ri(C, X64_ALU_AND, X64_SZ64, X64_RSP, -16);
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 32 + 160);
	for (int k = 0; k < 10; k++)   /* xmm6-xmm15, which Win64 has the callee keep */
		x64_xmov_mr(C, 2, AT(X64_RSP, 32 + 16 * k), (uint8_t)(X64_XMM0 + 6 + k));
	/* r12 = the signal the event stands for */
	x64_em_mov_ri(C, X64_SZ32, X64_R12, 0);
	for (size_t k = 0; k < sizeof ev / sizeof ev[0]; k++) {
		uint32_t next = x64_new_label(C);
		x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ32, X64_RCX, (int32_t)ev[k].event);
		x64_em_jcc(C, X64_CC_NE, next);
		x64_em_mov_ri(C, X64_SZ32, X64_R12, ev[k].sig);
		x64_em_jmp(C, sig);
		x64_place_label(C, next);
	}
	x64_place_label(C, sig);
	/* r13 = its handler, or none */
	x64_em_mov_ri(C, X64_SZ32, X64_R13, 0);
	for (uint32_t k = 0; k < C->ir->nvectors; k++) {
		const struct ir_vector *v = &C->ir->vectors[k];
		if (!v->fn || v->number <= 0 || v->fn->mark >= C->ir->nfuncs || C->fn_sym[v->fn->mark] == UINT32_MAX)
			continue;
		uint32_t next = x64_new_label(C);
		x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ32, X64_R12, v->number);
		x64_em_jcc(C, X64_CC_NE, next);
		x64_em_lea_sym(C, X64_R13, C->fn_sym[v->fn->mark], 0);
		x64_place_label(C, next);
	}
	x64_em_test_rr(C, X64_SZ64, X64_R13, X64_R13);
	x64_em_jcc(C, X64_CC_E, none);
	x64_em_lea_sym(C, X64_RCX, lock, 0);
	wcall(C, "AcquireSRWLockExclusive");
	teb_load(C, X64_SZ32, X64_RAX, TEB_THREAD_ID);
	x64_em_store_sym(C, X64_SZ32, lock, 8, X64_RAX);
	x64_emit(C, XM_CALL_R)->rd = X64_R13;
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, 0);
	x64_em_store_sym(C, X64_SZ32, lock, 8, X64_RAX);
	x64_em_lea_sym(C, X64_RCX, lock, 0);
	wcall(C, "ReleaseSRWLockExclusive");
	if (C->wake_port_sym != UINT32_MAX) {
		uint32_t no = x64_new_label(C);
		x64_em_load_sym(C, X64_SZ64, X64_RCX, C->wake_port_sym, 0);
		x64_em_test_rr(C, X64_SZ64, X64_RCX, X64_RCX);
		x64_em_jcc(C, X64_CC_E, no);
		x64_em_mov_ri(C, X64_SZ32, X64_RDX, 0);
		x64_em_mov_ri(C, X64_SZ32, X64_R8, 0);
		x64_em_mov_ri(C, X64_SZ32, X64_R9, 0);
		wcall(C, "PostQueuedCompletionStatus");
		x64_place_label(C, no);
	}
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, 1);
	x64_em_jmp(C, out);
	x64_place_label(C, none);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, 0);
	x64_place_label(C, out);
	for (int k = 0; k < 10; k++)
		x64_xmov_rm(C, 2, (uint8_t)(X64_XMM0 + 6 + k), AT(X64_RSP, 32 + 16 * k));
	x64_em_lea(C, X64_RSP, AT(X64_RBP, -56));
	for (int k = 7; k-- > 0;)
		x64_em_pop(C, keep[k]);
	x64_em_pop(C, X64_RBP);
	x64_emit(C, XM_RET);
}

/* __gyr_sigmask (edi 0 blocks, 1 lets through; eax whether they were
 * blocked already): the handlers' lock, held by this thread or not, its
 * owner's thread id beside it (docs/windows.md §4.4) */
void x64_win_sigmask_helper(struct x64_ctx *C)
{
	uint32_t lock = ctrl_lock(C);
	struct x64_fn *fn = helper_fn(C, X64H_SIGMASK, "__gyr_sigmask");
	fn->stack_frame = 8u + 8u + 8u + 32u;
	uint32_t unblock = x64_new_label(C), already = x64_new_label(C), zero = x64_new_label(C);
	uint32_t out = x64_new_label(C);
	x64_em_push(C, X64_RBP);
	x64_em_mov_rr(C, X64_SZ64, X64_RBP, X64_RSP);
	x64_em_alu_ri(C, X64_ALU_AND, X64_SZ64, X64_RSP, -16);
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 32);
	teb_load(C, X64_SZ32, X64_RAX, TEB_THREAD_ID);
	x64_em_test_rr(C, X64_SZ32, X64_RDI, X64_RDI);
	x64_em_jcc(C, X64_CC_NE, unblock);
	x64_em_lea_sym(C, X64_R11, lock, 0);
	x64_em_alu_rm(C, X64_ALU_CMP, X64_SZ32, X64_RAX, AT(X64_R11, 8));
	x64_em_jcc(C, X64_CC_E, already);
	x64_em_lea_sym(C, X64_RCX, lock, 0);
	wcall(C, "AcquireSRWLockExclusive");
	teb_load(C, X64_SZ32, X64_RAX, TEB_THREAD_ID);
	x64_em_store_sym(C, X64_SZ32, lock, 8, X64_RAX);
	x64_em_jmp(C, zero);
	x64_place_label(C, already);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, 1);
	x64_em_jmp(C, out);
	x64_place_label(C, unblock);
	x64_em_lea_sym(C, X64_R11, lock, 0);
	x64_em_alu_rm(C, X64_ALU_CMP, X64_SZ32, X64_RAX, AT(X64_R11, 8));
	x64_em_jcc(C, X64_CC_NE, zero);
	store_imm(C, X64_SZ32, AT(X64_R11, 8), 0);
	x64_em_lea_sym(C, X64_RCX, lock, 0);
	wcall(C, "ReleaseSRWLockExclusive");
	x64_place_label(C, zero);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, 0);
	x64_place_label(C, out);
	x64_em_mov_rr(C, X64_SZ64, X64_RSP, X64_RBP);
	x64_em_pop(C, X64_RBP);
	x64_emit(C, XM_RET);
}

/* ---- _start's steps (docs/windows.md §4.2) ----------------------------------------- */

/* The PE entry: called by the loader with rsp 8 past a multiple of 16; no
 * error boxes (a fault ends the process rather than wait for a click);
 * the unhandled-exception filter. */
void x64_win_start_entry(struct x64_ctx *C)
{
	x64_em_alu_ri(C, X64_ALU_AND, X64_SZ64, X64_RSP, -16);
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 48);
	x64_em_mov_ri(C, X64_SZ32, X64_RCX, W_SEM_FLAGS);
	wcall(C, "SetErrorMode");
	x64_em_lea_sym(C, X64_RCX, x64_need_helper(C, X64H_W_FAULT), 0);
	wcall(C, "SetUnhandledExceptionFilter");
	/* room on the stack for the filter or the handler when a stack
	 * overflow is what they report */
	store_imm(C, X64_SZ32, AT(X64_RSP, 32), (int32_t)W_STACK_GUARANTEE);
	x64_em_lea(C, X64_RCX, AT(X64_RSP, 32));
	wcall(C, "SetThreadStackGuarantee");
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_RSP, 48);
}

/* A test image's selected test: the second word of the command line
 * (GetCommandLineW: argument 0, quoted or not, blanks, then the decimal
 * number gyr test gave) */
void x64_win_test_arg(struct x64_ctx *C)
{
	uint32_t q = x64_new_label(C), unq = x64_new_label(C), sp = x64_new_label(C);
	uint32_t skip = x64_new_label(C), dig = x64_new_label(C), end = x64_new_label(C);
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 32);
	wcall(C, "GetCommandLineW");
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_RSP, 32);
	x64_em_mov_rr(C, X64_SZ64, X64_RCX, X64_RAX);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, 0);
	x64_em_load(C, 2, 0, X64_RDX, AT(X64_RCX, 0));
	x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ32, X64_RDX, '"');
	x64_em_jcc(C, X64_CC_NE, unq);
	x64_place_label(C, q);   /* "argument 0" */
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_RCX, 2);
	x64_em_load(C, 2, 0, X64_RDX, AT(X64_RCX, 0));
	x64_em_test_rr(C, X64_SZ32, X64_RDX, X64_RDX);
	x64_em_jcc(C, X64_CC_E, end);
	x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ32, X64_RDX, '"');
	x64_em_jcc(C, X64_CC_NE, q);
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_RCX, 2);
	x64_em_jmp(C, sp);
	x64_place_label(C, unq);   /* argument0 */
	x64_em_load(C, 2, 0, X64_RDX, AT(X64_RCX, 0));
	x64_em_test_rr(C, X64_SZ32, X64_RDX, X64_RDX);
	x64_em_jcc(C, X64_CC_E, end);
	x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ32, X64_RDX, ' ');
	x64_em_jcc(C, X64_CC_E, sp);
	x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ32, X64_RDX, '\t');
	x64_em_jcc(C, X64_CC_E, sp);
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_RCX, 2);
	x64_em_jmp(C, unq);
	x64_place_label(C, sp);   /* the blanks */
	x64_em_load(C, 2, 0, X64_RDX, AT(X64_RCX, 0));
	x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ32, X64_RDX, ' ');
	x64_em_jcc(C, X64_CC_E, skip);
	x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ32, X64_RDX, '\t');
	x64_em_jcc(C, X64_CC_NE, dig);
	x64_place_label(C, skip);
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_RCX, 2);
	x64_em_jmp(C, sp);
	x64_place_label(C, dig);   /* the number */
	x64_em_load(C, 2, 0, X64_RDX, AT(X64_RCX, 0));
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ32, X64_RDX, '0');
	x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ32, X64_RDX, 9);
	x64_em_jcc(C, X64_CC_A, end);
	struct x64_mi *m = x64_emit(C, XM_IMUL_RRI);
	m->sz = X64_SZ32;
	m->rd = X64_RAX;
	m->rs = X64_RAX;
	m->imm = 10;
	x64_em_alu_rr(C, X64_ALU_ADD, X64_SZ32, X64_RAX, X64_RDX);
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_RCX, 2);
	x64_em_jmp(C, dig);
	x64_place_label(C, end);
	x64_em_store_sym(C, X64_SZ32, C->bss_test_case_sym, 0, X64_RAX);
}

/* The vectored exception handler, first of all handlers, and room on the
 * stack for it when the OS's guard page of main's stack is hit */
void x64_win_guard_handler(struct x64_ctx *C)
{
	uint32_t veh = x64_need_helper(C, X64H_SIGSEGV);
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 32);
	x64_em_mov_ri(C, X64_SZ32, X64_RCX, 1);
	x64_em_lea_sym(C, X64_RDX, veh, 0);
	wcall(C, "AddVectoredExceptionHandler");
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_RSP, 32);
}

/* --check-roots: main runs on the stack the OS gave it, whose reservation
 * the PE header sizes from the frames' bound (x64_win_link); __gyr_stack
 * = {its lowest reserved byte, that plus the guard, its top} from the TEB,
 * for __gyr_root_where (docs/windows.md §4.5) */
void x64_win_main_stack(struct x64_ctx *C)
{
	uint8_t zero[16] = {0};
	C->stack_need_sym = x64_add_rodata(C, zero, sizeof zero, 8u);
	if (C->bss_stack_sym == UINT32_MAX)
		C->bss_stack_sym = x64_add_bss(C, 24u, 8u);
	teb_load(C, X64_SZ64, X64_RAX, TEB_DEALLOC_STACK);
	x64_em_store_sym(C, X64_SZ64, C->bss_stack_sym, 0, X64_RAX);
	x64_em_add_imm(C, X64_RAX, X64_RAX, (int64_t)W_OS_GUARD);
	x64_em_store_sym(C, X64_SZ64, C->bss_stack_sym, 8, X64_RAX);
	teb_load(C, X64_SZ64, X64_RAX, TEB_STACK_BASE);
	x64_em_store_sym(C, X64_SZ64, C->bss_stack_sym, 16, X64_RAX);
}

/* SetConsoleCtrlHandler(__gyr_ctrl, TRUE) when the program handles a
 * signal, and hal.host.HANDLED */
void x64_win_signal_handlers(struct x64_ctx *C)
{
	if (!C->sigmask)
		return;
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 32);
	if ((C->sigmask >> 1) & 1u) {
		/* a program that handles SIGINT takes Ctrl+C even when it was
		 * started ignoring it (the flag a parent's SetConsoleCtrlHandler(NULL,
		 * TRUE) leaves, inherited as SIG_IGN is across exec): the flag cleared,
		 * which its children inherit in turn */
		x64_em_mov_ri(C, X64_SZ32, X64_RCX, 0);
		x64_em_mov_ri(C, X64_SZ32, X64_RDX, 0);
		wcall(C, "SetConsoleCtrlHandler");
	}
	x64_em_lea_sym(C, X64_RCX, x64_need_helper(C, X64H_W_CTRL), 0);
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, 1);
	wcall(C, "SetConsoleCtrlHandler");
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_RSP, 32);
	/* a signal from another process (docs/windows.md §4.4): for each
	 * handled signal an auto-reset event Local\gyr-signal-PPPPPPPP-NN (the
	 * process id in 8 hex digits, the signal in 2 decimal ones), which
	 * os.sys's kill sets; a wait on it runs __gyr_ctrl with the console
	 * event the signal stands for, on a thread of the pool, as Windows runs
	 * the console handler on a thread of its own */
	static const struct { uint32_t sig, event; } sev[] = {{2, 0}, {21, 1}, {15, 2}};
	static const char prefix[] = "Local\\gyr-signal-";
	uint32_t nbuf = x64_add_bss(C, 64u, 8u), waits = x64_add_bss(C, 24u, 8u);
	x64_em_lea_sym(C, X64_R10, nbuf, 0);
	for (uint32_t k = 0; k + 1u < sizeof prefix; k++)
		store_imm(C, X64_SZ16, AT(X64_R10, (int32_t)(2u * k)), prefix[k]);
	teb_load(C, X64_SZ32, X64_RAX, 0x40u);   /* ClientId.UniqueProcess */
	for (uint32_t k = 0; k < 8u; k++) {   /* its hex digits, from the high nibble */
		uint32_t letter = x64_new_label(C), put = x64_new_label(C);
		x64_em_mov_rr(C, X64_SZ32, X64_RDX, X64_RAX);
		x64_em_shift_ri(C, X64_SH_SHR, X64_SZ32, X64_RDX, (uint8_t)(28u - 4u * k));
		x64_em_alu_ri(C, X64_ALU_AND, X64_SZ32, X64_RDX, 15);
		x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ32, X64_RDX, 10);
		x64_em_jcc(C, X64_CC_AE, letter);
		x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ32, X64_RDX, '0');
		x64_em_jmp(C, put);
		x64_place_label(C, letter);
		x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ32, X64_RDX, 'A' - 10);
		x64_place_label(C, put);
		x64_em_store(C, 2, AT(X64_R10, (int32_t)(2u * (sizeof prefix - 1u + k))), X64_RDX);
	}
	for (uint32_t k = 0; k < sizeof sev / sizeof sev[0]; k++) {
		if (!((C->sigmask >> (sev[k].sig - 1u)) & 1u))
			continue;
		int32_t at = (int32_t)(2u * (sizeof prefix - 1u + 8u));
		x64_em_lea_sym(C, X64_R10, nbuf, 0);
		store_imm(C, X64_SZ16, AT(X64_R10, at), '-');
		store_imm(C, X64_SZ16, AT(X64_R10, at + 2), (int32_t)('0' + sev[k].sig / 10u));
		store_imm(C, X64_SZ16, AT(X64_R10, at + 4), (int32_t)('0' + sev[k].sig % 10u));
		store_imm(C, X64_SZ16, AT(X64_R10, at + 6), 0);
		x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 48);
		x64_em_mov_ri(C, X64_SZ32, X64_RCX, 0);
		x64_em_mov_ri(C, X64_SZ32, X64_RDX, 0);   /* auto-reset */
		x64_em_mov_ri(C, X64_SZ32, X64_R8, 0);
		x64_em_mov_rr(C, X64_SZ64, X64_R9, X64_R10);
		wcall(C, "CreateEventW");
		x64_em_lea_sym(C, X64_RCX, waits, (int32_t)(8u * k));
		x64_em_mov_rr(C, X64_SZ64, X64_RDX, X64_RAX);
		x64_em_lea_sym(C, X64_R8, x64_need_helper(C, X64H_W_CTRL), 0);
		x64_em_mov_ri(C, X64_SZ32, X64_R9, sev[k].event);
		store_imm(C, X64_SZ64, AT(X64_RSP, 32), -1);      /* INFINITE */
		store_imm(C, X64_SZ64, AT(X64_RSP, 40), 0x10);    /* WT_EXECUTELONGFUNCTION */
		wcall(C, "RegisterWaitForSingleObject");
		x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_RSP, 48);
	}
	if (C->handled_sym != UINT32_MAX) {
		x64_em_mov_ri(C, X64_SZ64, X64_RAX, (int64_t)C->sigmask);
		x64_em_store_sym(C, X64_SZ64, C->handled_sym, 0, X64_RAX);
	}
	if (C->ctrl_handler_sym != UINT32_MAX) {   /* signal.raise's (os.sys) */
		x64_em_lea_sym(C, X64_RAX, x64_need_helper(C, X64H_W_CTRL), 0);
		x64_em_store_sym(C, X64_SZ64, C->ctrl_handler_sym, 0, X64_RAX);
	}
}

/* ---- threads (docs/windows.md §4.6) ---------------------------------------------- */

static uint32_t tls_off(struct x64_ctx *C)
{
	if (C->bss_tls_off_sym == UINT32_MAX)
		C->bss_tls_off_sym = x64_add_bss(C, 8u, 8u);
	return C->bss_tls_off_sym;
}

/* rd = gs:[TlsSlots + 8 * the slot _start allocated]: this thread's block,
 * 0 in main's thread and in any thread Windows makes (a console handler's) */
void x64_win_tls_base(struct x64_ctx *C, uint8_t rd)
{
	uint8_t b[16];
	size_t n = 0;
	x64_em_load_sym(C, X64_SZ64, rd, tls_off(C), 0);
	b[n++] = 0x65;
	n += x64_mov_rm(b + n, X64_SZ64, rd, x64_mem_disp(rd, 0));
	x64_em_raw(C, b, n);
}

/* _start: a TLS slot, its offset in the TEB kept (TlsAlloc; a slot past the
 * TEB's 64 is the trap of reason stack, which no program meets: the slots
 * are free in a process that loads no DLL of its own) */
void x64_win_thread_start(struct x64_ctx *C)
{
	uint32_t ok = x64_new_label(C);
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 32);
	wcall(C, "TlsAlloc");
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_RSP, 32);
	x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ32, X64_RAX, TLS_SLOTS);
	x64_em_jcc(C, X64_CC_B, ok);
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, IRT_STACK);
	x64_em_call_sym(C, x64_need_helper(C, X64H_TRAP));
	x64_place_label(C, ok);
	x64_em_lea(C, X64_RAX, x64_mem_sib(X64_NO_REG, X64_RAX, 8, TEB_TLS_SLOTS));
	x64_em_store_sym(C, X64_SZ64, tls_off(C), 0, X64_RAX);
}

/* __gyr_thread_spawn (rdi the program's number, rsi the slot): rax = 0,
 * or -error with what was allocated freed. The block (the program's
 * statics after the header, from the template) and the data stacks are
 * VirtualAlloc'd; the thread's stack is the OS's, a reservation of the
 * descriptor's size (STACK_SIZE_PARAM_IS_A_RESERVATION) with its guard
 * page; CreateThread's handle into the slot, which std.thread waits on. */
static void emit_spawn(struct x64_ctx *C)
{
	uint32_t entry = x64_need_helper(C, X64H_THREAD_ENTRY);
	struct x64_fn *fn = helper_fn(C, X64H_THREAD_SPAWN, "__gyr_thread_spawn");
	static const uint8_t saved[5] = {X64_RBX, X64_R12, X64_R13, X64_R14, X64_R15};
	uint32_t found = x64_new_label(C), out = x64_new_label(C), nomem = x64_new_label(C);
	uint32_t fail = x64_new_label(C);
	fn->stack_frame = 8u + 8u + 40u + 64u;
	x64_em_push(C, X64_RBP);
	x64_em_mov_rr(C, X64_SZ64, X64_RBP, X64_RSP);
	for (int k = 0; k < 5; k++)
		x64_em_push(C, saved[k]);
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 72);   /* 16-aligned, shadow + 2 args */
	x64_em_mov_rr(C, X64_SZ64, X64_R12, X64_RSI);
	for (uint32_t k = 1; k <= C->nthreads; k++) {
		const struct ir_func *e = C->ir->thread_entry[k];
		if (!e || e->mark >= C->ir->nfuncs || C->fn_sym[e->mark] == UINT32_MAX)
			continue;
		uint32_t next = x64_new_label(C);
		x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ64, X64_RDI, k);
		x64_em_jcc(C, X64_CC_NE, next);
		x64_em_lea_sym(C, X64_RBX, C->tdesc_sym[k], 0);
		x64_em_lea_sym(C, X64_R15, C->fn_sym[e->mark], 0);
		x64_em_jmp(C, found);
		x64_place_label(C, next);
	}
	x64_em_mov_ri(C, X64_SZ64, X64_RAX, -22);   /* -EINVAL */
	x64_em_jmp(C, out);

	x64_place_label(C, found);
	x64_em_mov_ri(C, X64_SZ32, X64_R14, 0);    /* no data stacks yet */
	/* r13 = the block */
	x64_em_mov_rm(C, X64_SZ64, X64_RSI, AT(X64_RBX, 8));
	x64_em_call_sym(C, x64_need_helper(C, X64H_W_MMAP));
	x64_em_test_rr(C, X64_SZ64, X64_RAX, X64_RAX);
	x64_em_jcc(C, X64_CC_S, nomem);
	x64_em_mov_rr(C, X64_SZ64, X64_R13, X64_RAX);
	{   /* the template after the header */
		uint32_t loop = x64_new_label(C), done = x64_new_label(C);
		x64_em_add_imm(C, X64_RCX, X64_R13, X64_THREAD_HEADER);
		x64_em_lea(C, X64_RDX, AT(X64_RBX, 48));
		x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RBX, 16));
		x64_place_label(C, loop);
		x64_em_test_rr(C, X64_SZ64, X64_RAX, X64_RAX);
		x64_em_jcc(C, X64_CC_E, done);
		x64_em_load(C, 1, 0, X64_R11, AT(X64_RDX, 0));
		x64_em_store(C, 1, AT(X64_RCX, 0), X64_R11);
		x64_em_add_imm(C, X64_RCX, X64_RCX, 1);
		x64_em_add_imm(C, X64_RDX, X64_RDX, 1);
		x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RAX, 1);
		x64_em_jmp(C, loop);
		x64_place_label(C, done);
	}
	x64_em_mov_mr(C, X64_SZ64, AT(X64_R13, X64_TB_SLOT), X64_R12);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_R13, X64_TB_ENTRY), X64_R15);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_R13, X64_TB_SELF), X64_R13);
	x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RBX, 32));
	x64_em_mov_mr(C, X64_SZ64, AT(X64_R13, X64_TB_PROG), X64_RAX);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_R12, SLOT_MAP), X64_R13);
	x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RBX, 8));
	x64_em_mov_mr(C, X64_SZ64, AT(X64_R12, SLOT_MAP_LEN), X64_RAX);
	store_imm(C, X64_SZ64, AT(X64_R12, SLOT_DS), 0);
	store_imm(C, X64_SZ64, AT(X64_R12, SLOT_DS_LEN), 0);
	if (C->ir->nds) {
		uint32_t no_ds = x64_new_label(C);
		/* Keep the program-wide offsets. Each worker commits its own
		 * pages as it grows into the reservation, just like main. */
		x64_em_mov_rm(C, X64_SZ64, X64_RSI, AT(X64_RBX, 24));
		x64_em_test_rr(C, X64_SZ64, X64_RSI, X64_RSI);
		x64_em_jcc(C, X64_CC_E, no_ds);
		x64_em_call_sym(C, x64_need_helper(C, X64H_W_DS_RESERVE));
		x64_em_test_rr(C, X64_SZ64, X64_RAX, X64_RAX);
		x64_em_jcc(C, X64_CC_S, fail);
		x64_em_mov_rr(C, X64_SZ64, X64_R14, X64_RAX);
		x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RBX, 24));
		x64_em_mov_mr(C, X64_SZ64, AT(X64_R13, X64_TB_DS), X64_R14);
		x64_em_mov_mr(C, X64_SZ64, AT(X64_R13, X64_TB_DS_LEN), X64_RAX);
		x64_em_mov_mr(C, X64_SZ64, AT(X64_R12, SLOT_DS), X64_R14);
		x64_em_mov_mr(C, X64_SZ64, AT(X64_R12, SLOT_DS_LEN), X64_RAX);
		x64_place_label(C, no_ds);
	}
	/* CreateThread(NULL, stack, entry, block, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL) */
	x64_em_mov_ri(C, X64_SZ32, X64_RCX, 0);
	x64_em_mov_rm(C, X64_SZ64, X64_RDX, AT(X64_RBX, 0));
	x64_em_lea_sym(C, X64_R8, entry, 0);
	x64_em_mov_rr(C, X64_SZ64, X64_R9, X64_R13);
	store_imm(C, X64_SZ64, AT(X64_RSP, 32), 0x10000);
	store_imm(C, X64_SZ64, AT(X64_RSP, 40), 0);
	wcall(C, "CreateThread");
	x64_em_test_rr(C, X64_SZ64, X64_RAX, X64_RAX);
	x64_em_jcc(C, X64_CC_E, fail);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_R12, SLOT_HANDLE), X64_RAX);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, 1);   /* joinable */
	x64_em_mov_mr(C, X64_SZ32, AT(X64_R12, SLOT_TID), X64_RAX);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, 0);
	x64_em_jmp(C, out);
	x64_place_label(C, fail);   /* refused: what was allocated freed */
	{
		uint32_t keep = x64_new_label(C);
		x64_em_test_rr(C, X64_SZ64, X64_R14, X64_R14);
		x64_em_jcc(C, X64_CC_E, keep);
		x64_em_mov_rr(C, X64_SZ64, X64_RDI, X64_R14);
		x64_em_call_sym(C, x64_need_helper(C, X64H_W_MUNMAP));
		x64_place_label(C, keep);
		x64_em_mov_rr(C, X64_SZ64, X64_RDI, X64_R13);
		x64_em_call_sym(C, x64_need_helper(C, X64H_W_MUNMAP));
	}
	x64_place_label(C, nomem);
	x64_em_mov_ri(C, X64_SZ64, X64_RAX, -12);   /* -ENOMEM */
	x64_place_label(C, out);
	x64_em_lea(C, X64_RSP, AT(X64_RBP, -40));
	for (int k = 5; k-- > 0;)
		x64_em_pop(C, saved[k]);
	x64_em_pop(C, X64_RBP);
	x64_emit(C, XM_RET);
}

/* __gyr_thread_entry, CreateThread's start routine (rcx = the block): the
 * block in the TLS slot, its stack's ends from the TEB, room on the stack
 * for the exception handler, the entry, and the thread's end with state 2
 * and the entry's result. It never returns, so it keeps nothing. */
static void emit_entry(struct x64_ctx *C)
{
	uint32_t ex = x64_need_helper(C, X64H_THREAD_EXIT);
	struct x64_fn *fn = helper_fn(C, X64H_THREAD_ENTRY, "__gyr_thread_entry");
	fn->stack_frame = 8u + 8u + 48u;
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 56);   /* 16-aligned */
	x64_em_mov_rr(C, X64_SZ64, X64_RBX, X64_RCX);
	x64_em_load_sym(C, X64_SZ64, X64_RAX, tls_off(C), 0);
	{   /* mov gs:[rax], rbx */
		uint8_t b[16];
		size_t n = 0;
		b[n++] = 0x65;
		n += x64_mov_mr(b + n, X64_SZ64, x64_mem_disp(X64_RAX, 0), X64_RBX);
		x64_em_raw(C, b, n);
	}
	teb_load(C, X64_SZ64, X64_RAX, TEB_DEALLOC_STACK);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RBX, X64_TB_GUARD), X64_RAX);
	x64_em_add_imm(C, X64_RAX, X64_RAX, (int64_t)W_OS_GUARD);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RBX, X64_TB_LOW), X64_RAX);
	teb_load(C, X64_SZ64, X64_RAX, TEB_STACK_BASE);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RBX, X64_TB_TOP), X64_RAX);
	store_imm(C, X64_SZ32, AT(X64_RSP, 32), (int32_t)W_STACK_GUARANTEE);
	x64_em_lea(C, X64_RCX, AT(X64_RSP, 32));
	wcall(C, "SetThreadStackGuarantee");
	if (C->flags & HOST_OPT_PROF)   /* the thread sampled (docs/windows.md §4.7) */
		x64_em_call_sym(C, x64_need_helper(C, X64H_PROF_THREAD));
	x64_em_mov_ri(C, X64_SZ32, X64_RBP, 0);
	x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RBX, X64_TB_ENTRY));
	x64_emit(C, XM_CALL_R)->rd = X64_RAX;
	x64_em_mov_rr(C, X64_SZ64, X64_RSI, X64_RAX);
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, 2);
	x64_em_call_sym(C, ex);
	x64_emit(C, XM_UD2);
}

/* __gyr_thread_exit (edi the state, rsi the result): the result and the
 * state into its slot, then ExitThread (the slot's handle signalled for
 * the joiner); on main's thread the process ends, as main's return does */
static void emit_exit(struct x64_ctx *C)
{
	struct x64_fn *fn = helper_fn(C, X64H_THREAD_EXIT, "__gyr_thread_exit");
	uint32_t main_thread = x64_new_label(C);
	fn->stack_frame = 8u + 8u;
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 8);
	x64_emit_tls_base(C, X64_RCX);
	x64_em_test_rr(C, X64_SZ64, X64_RCX, X64_RCX);
	x64_em_jcc(C, X64_CC_E, main_thread);
	uint32_t quiet = x64_new_label(C);
	x64_em_mov_rm(C, X64_SZ64, X64_RCX, AT(X64_RCX, X64_TB_SLOT));
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RCX, SLOT_RESULT), X64_RSI);
	x64_em_mov_rm(C, X64_SZ32, X64_RBX, AT(X64_RCX, SLOT_NOTIFY));
	struct x64_mi *m = x64_emit(C, XM_XCHG_MR);   /* the state, seq-cst */
	m->sz = X64_SZ32;
	m->rs = X64_RDI;
	m->mem = AT(X64_RCX, SLOT_STATE);
	/* a byte to the notify handle (thread.blocking's socket, + 1) */
	x64_em_test_rr(C, X64_SZ32, X64_RBX, X64_RBX);
	x64_em_jcc(C, X64_CC_E, quiet);
	store_imm(C, X64_SZ8, AT(X64_RSP, 0), 0);
	x64_em_lea(C, X64_RDI, AT(X64_RBX, -1));
	x64_em_mov_rr(C, X64_SZ64, X64_RSI, X64_RSP);
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, 1);
	x64_em_call_sym(C, x64_need_helper(C, X64H_W_WRITE));
	x64_place_label(C, quiet);
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, 0);
	x64_em_call_sym(C, x64_need_helper(C, X64H_W_EXIT_THREAD));
	x64_emit(C, XM_UD2);
	x64_place_label(C, main_thread);
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, 0);
	x64_em_call_sym(C, x64_need_helper(C, X64H_W_EXIT));
	x64_emit(C, XM_UD2);
}

/* __gyr_thread_reap (rdi the slot): an ended thread's block and data
 * stacks released (its handle std.thread closed when it joined) */
static void emit_reap(struct x64_ctx *C)
{
	struct x64_fn *fn = helper_fn(C, X64H_THREAD_REAP, "__gyr_thread_reap");
	fn->stack_frame = 8u + 16u;
	x64_em_push(C, X64_RBX);
	x64_em_mov_rr(C, X64_SZ64, X64_RBX, X64_RDI);
	for (int k = 0; k < 2; k++) {
		uint32_t skip = x64_new_label(C);
		int32_t at = k ? SLOT_DS : SLOT_MAP, len = k ? SLOT_DS_LEN : SLOT_MAP_LEN;
		x64_em_mov_rm(C, X64_SZ64, X64_RDI, AT(X64_RBX, at));
		x64_em_test_rr(C, X64_SZ64, X64_RDI, X64_RDI);
		x64_em_jcc(C, X64_CC_E, skip);
		x64_em_call_sym(C, x64_need_helper(C, X64H_W_MUNMAP));
		store_imm(C, X64_SZ64, AT(X64_RBX, at), 0);
		store_imm(C, X64_SZ64, AT(X64_RBX, len), 0);
		x64_place_label(C, skip);
	}
	x64_em_pop(C, X64_RBX);
	x64_emit(C, XM_RET);
}

void x64_win_thread_helpers(struct x64_ctx *C, enum x64_helper h)
{
	switch (h) {
	case X64H_THREAD_SPAWN: emit_spawn(C); break;
	case X64H_THREAD_ENTRY: emit_entry(C); break;
	case X64H_THREAD_EXIT: emit_exit(C); break;
	case X64H_THREAD_REAP: emit_reap(C); break;
	default: break;
	}
}

void x64_win_helper(struct x64_ctx *C, enum x64_helper h)
{
	switch (h) {
	case X64H_W_WRITE: emit_w_write(C); break;
	case X64H_W_EXIT:
	case X64H_W_EXIT_THREAD: emit_w_exit(C, h); break;
	case X64H_W_MMAP: case X64H_W_DS_RESERVE: emit_w_mmap(C, h); break;
	case X64H_W_DS_GROW: emit_w_ds_grow(C); break;
	case X64H_W_MPROTECT: emit_w_mprotect(C); break;
	case X64H_W_MUNMAP: emit_w_munmap(C); break;
	case X64H_W_RESIDENT: emit_w_resident(C); break;
	case X64H_W_CLOCK: emit_w_clock(C); break;
	case X64H_W_FAULT: emit_w_fault(C); break;
	case X64H_W_CTRL: emit_w_ctrl(C); break;
	default: break;
	}
}

/* ---- gyr prof's sampler: a timer thread (docs/windows.md §4.7) ----------------- */

#define PROF_THR_MAX     64u     /* threads the sampler samples (docs/prof.md §9's PROF_THREADS_MAX) */
#define PROF_THR_ENTRY   64u     /* [0] tid, [8] stack low, [16] stack top, [24] cycles at the last tick,
				  * [32] handle, [40] cycles run and not yet sampled */
#define PROF_CB_SAMPLER  56u     /* the control block's last word: the sampler thread's handle */
#define W_CONTEXT_SIZE   1232u
#define W_CONTEXT_FLAGS  0x30u
#define W_CONTEXT_RSP    0x98u
#define W_CONTEXT_RBP    0xA0u
#define W_CONTEXT_RIP    0xF8u
#define W_CONTEXT_CONTROL_INTEGER 0x100003u

static uint32_t prof_tab(struct x64_ctx *C)
{
	if (C->bss_prof_thr_sym == UINT32_MAX)   /* [0] the count, then an entry per thread */
		C->bss_prof_thr_sym = x64_add_bss(C, 64u + PROF_THR_MAX * PROF_THR_ENTRY, 16u);
	return C->bss_prof_thr_sym;
}

static void ext_call(struct x64_ctx *C, const char *name)
{
	x64_em_call_got(C, x64_add_import(C, name, K32));
}

/* The calling thread into the sampler's table: its id and stack's ends
 * from the TEB, a handle of its own (DuplicateHandle of the pseudo
 * handle), stored last, which the sampler reads first. rsp 16-aligned with
 * [rsp + 56] free; only the registers a Win64 call clobbers are used. */
static void prof_register(struct x64_ctx *C)
{
	uint32_t full = x64_new_label(C);
	x64_em_mov_ri(C, X64_SZ64, X64_RCX, -1);   /* GetCurrentProcess() */
	x64_em_mov_ri(C, X64_SZ64, X64_RDX, -2);   /* GetCurrentThread() */
	x64_em_mov_ri(C, X64_SZ64, X64_R8, -1);
	x64_em_lea(C, X64_R9, AT(X64_RSP, 56));
	store_imm(C, X64_SZ64, AT(X64_RSP, 32), 0);
	store_imm(C, X64_SZ64, AT(X64_RSP, 40), 0);
	store_imm(C, X64_SZ64, AT(X64_RSP, 48), 2);   /* DUPLICATE_SAME_ACCESS */
	ext_call(C, "DuplicateHandle");
	x64_em_test_rr(C, X64_SZ32, X64_RAX, X64_RAX);
	x64_em_jcc(C, X64_CC_E, full);
	x64_em_lea_sym(C, X64_R10, prof_tab(C), 0);
	x64_em_mov_ri(C, X64_SZ32, X64_RCX, 1);
	struct x64_mi *m = x64_emit(C, XM_LOCK_XADD);
	m->sz = X64_SZ64;
	m->rs = X64_RCX;
	m->mem = AT(X64_R10, 0);
	x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ64, X64_RCX, PROF_THR_MAX);
	x64_em_jcc(C, X64_CC_AE, full);
	x64_em_shift_ri(C, X64_SH_SHL, X64_SZ64, X64_RCX, 6);
	x64_em_lea(C, X64_R11, x64_mem_sib(X64_R10, X64_RCX, 1, 64));
	teb_load(C, X64_SZ32, X64_RAX, TEB_THREAD_ID);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_R11, 0), X64_RAX);
	teb_load(C, X64_SZ64, X64_RAX, TEB_DEALLOC_STACK);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_R11, 8), X64_RAX);
	teb_load(C, X64_SZ64, X64_RAX, TEB_STACK_BASE);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_R11, 16), X64_RAX);
	x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RSP, 56));
	x64_em_mov_mr(C, X64_SZ64, AT(X64_R11, 32), X64_RAX);
	x64_place_label(C, full);
}

/* __gyr_prof_start on Windows: the sample buffer (VirtualAlloc: committed,
 * as the data stacks are, §4.5; a page is backed when first written), main's
 * thread in the table, the sampler thread at the highest priority. */
static void emit_prof_start(struct x64_ctx *C)
{
	uint32_t cb = x64_prof_cb(C);
	struct x64_fn *fn = helper_fn(C, X64H_PROF_START, "__gyr_prof_start");
	uint32_t mapped = x64_new_label(C);
	fn->stack_frame = 8u + 8u + 64u;
	x64_em_push(C, X64_RBP);
	x64_em_mov_rr(C, X64_SZ64, X64_RBP, X64_RSP);
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 64);
	x64_em_mov_ri(C, X64_SZ32, X64_RCX, 0);
	x64_em_mov_ri(C, X64_SZ64, X64_RDX, (int64_t)PROF_SAMPLES * PROF_RECORD);
	x64_em_mov_ri(C, X64_SZ32, X64_R8, W_MEM_RESERVE | W_MEM_COMMIT);
	x64_em_mov_ri(C, X64_SZ32, X64_R9, W_PAGE_READWRITE);
	ext_call(C, "VirtualAlloc");
	x64_em_test_rr(C, X64_SZ64, X64_RAX, X64_RAX);
	x64_em_jcc(C, X64_CC_NE, mapped);
	{   /* "gyr: prof refused c" (ENOMEM) and status 125, as on Linux */
		static const char msg[] = "\ngyr: prof refused c\n";
		uint32_t s = x64_add_rodata(C, msg, sizeof msg - 1u, 1u);
		x64_em_mov_ri(C, X64_SZ32, X64_RDI, 2);
		x64_em_lea_sym(C, X64_RSI, s, 0);
		x64_em_mov_ri(C, X64_SZ32, X64_RDX, sizeof msg - 1u);
		x64_em_syscall(C, X64_SYS_WRITE);
		x64_em_mov_ri(C, X64_SZ32, X64_RDI, PROF_EXIT_REFUSED);
		x64_em_syscall(C, X64_SYS_EXIT_GROUP);
		x64_emit(C, XM_UD2);
	}
	x64_place_label(C, mapped);
	x64_em_store_sym(C, X64_SZ64, cb, PROF_CB_BUF, X64_RAX);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, PROF_SAMPLES);
	x64_em_store_sym(C, X64_SZ64, cb, PROF_CB_CAP, X64_RAX);
	teb_load(C, X64_SZ32, X64_RAX, TEB_THREAD_ID);
	x64_em_store_sym(C, X64_SZ64, cb, PROF_CB_MAIN, X64_RAX);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, PROF_GOT_THREAD);
	x64_em_store_sym(C, X64_SZ64, cb, PROF_CB_EVENT, X64_RAX);
	prof_register(C);
	/* CreateThread(NULL, 64 KB, the sampler, NULL, 0, NULL) */
	x64_em_mov_ri(C, X64_SZ32, X64_RCX, 0);
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, 65536);
	x64_em_lea_sym(C, X64_R8, x64_need_helper(C, X64H_PROF_SIG), 0);
	x64_em_mov_ri(C, X64_SZ32, X64_R9, 0);
	store_imm(C, X64_SZ64, AT(X64_RSP, 32), 0);
	store_imm(C, X64_SZ64, AT(X64_RSP, 40), 0);
	ext_call(C, "CreateThread");
	x64_em_store_sym(C, X64_SZ64, cb, PROF_CB_SAMPLER, X64_RAX);
	x64_em_mov_rr(C, X64_SZ64, X64_RCX, X64_RAX);
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, 15);   /* THREAD_PRIORITY_TIME_CRITICAL */
	ext_call(C, "SetThreadPriority");
	x64_em_mov_rr(C, X64_SZ64, X64_RSP, X64_RBP);
	x64_em_pop(C, X64_RBP);
	x64_emit(C, XM_RET);
}

/* __gyr_prof_thread on Windows: a new thread into the table (called by
 * __gyr_thread_entry before the thread's entry). */
static void emit_prof_thread(struct x64_ctx *C)
{
	struct x64_fn *fn = helper_fn(C, X64H_PROF_THREAD, "__gyr_prof_thread");
	fn->stack_frame = 8u + 8u + 64u;
	x64_em_push(C, X64_RBP);
	x64_em_mov_rr(C, X64_SZ64, X64_RBP, X64_RSP);
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 64);
	prof_register(C);
	x64_em_mov_rr(C, X64_SZ64, X64_RSP, X64_RBP);
	x64_em_pop(C, X64_RBP);
	x64_emit(C, XM_RET);
}

#define SAMP_FRAME 1352u   /* shadow, arguments, locals, a CONTEXT 16-aligned; ≡ 8 mod 16 */

/* The sampler thread (the start routine, Win64). It first measures how
 * many cycles QueryThreadCycleTime counts in 2 ms of running (spinning on
 * QueryPerformanceCounter itself): a period, 1/HZ of CPU time, is that
 * times 500/HZ. Then every 1/HZ, on a high-resolution
 * waitable timer, each thread of the table adds the cycles it ran since
 * the last tick to its credit; one whose credit reaches a period (a timer
 * of CPU time, as ITIMER_PROF is, docs/prof.md §2.2; at most one sample a
 * tick, the credit capped at a period) is suspended, its context read
 * (GetThreadContext: rip, rsp, rbp), a record written as the Linux handler
 * writes it, and it is resumed. Its stack is read only within the ends the
 * table holds, so no read faults: [rsp] for lr, and the frame-pointer
 * chain. rbx the control block, r12 the table, r13 the thread, r14 its
 * entry, r15 the CONTEXT; [rsp + 88] the period. */
static void emit_prof_sampler(struct x64_ctx *C)
{
	uint32_t cb = x64_prof_cb(C), ts = x64_prof_task(C), tab = prof_tab(C);
	struct x64_fn *fn = helper_fn(C, X64H_PROF_SIG, "__gyr_prof_sampler");
	static const uint8_t saved[7] = {X64_RBX, X64_RSI, X64_RDI, X64_R12, X64_R13, X64_R14, X64_R15};
	uint32_t timer_ok = x64_new_label(C), tick = x64_new_label(C), end = x64_new_label(C);
	uint32_t thr = x64_new_label(C), next = x64_new_label(C), resume = x64_new_label(C);
	uint32_t nolr = x64_new_label(C), notag = x64_new_label(C), walk = x64_new_label(C);
	uint32_t done = x64_new_label(C), spin = x64_new_label(C), credit = x64_new_label(C);
	uint32_t capped = x64_new_label(C), nonzero = x64_new_label(C);
	fn->stack_frame = 8u + 64u + SAMP_FRAME;
	x64_em_push(C, X64_RBP);
	x64_em_mov_rr(C, X64_SZ64, X64_RBP, X64_RSP);
	for (int k = 0; k < 7; k++)
		x64_em_push(C, saved[k]);
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, SAMP_FRAME);
	x64_em_lea_sym(C, X64_RBX, cb, 0);
	x64_em_lea_sym(C, X64_R12, tab, 0);
	x64_em_lea(C, X64_R15, AT(X64_RSP, 96 + 15));
	x64_em_alu_ri(C, X64_ALU_AND, X64_SZ64, X64_R15, -16);
	/* CreateWaitableTimerExW(NULL, NULL, HIGH_RESOLUTION, TIMER_ALL_ACCESS), else a plain one */
	for (int hi = 1; hi >= 0; hi--) {
		x64_em_mov_ri(C, X64_SZ32, X64_RCX, 0);
		x64_em_mov_ri(C, X64_SZ32, X64_RDX, 0);
		x64_em_mov_ri(C, X64_SZ32, X64_R8, hi ? 2 : 0);
		x64_em_mov_ri(C, X64_SZ32, X64_R9, 0x1F0003);
		ext_call(C, "CreateWaitableTimerExW");
		x64_em_test_rr(C, X64_SZ64, X64_RAX, X64_RAX);
		x64_em_jcc(C, X64_CC_NE, timer_ok);
	}
	x64_place_label(C, timer_ok);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 80), X64_RAX);
	/* the period: the cycles of 2 ms of running, spun on the counter */
	x64_em_mov_ri(C, X64_SZ64, X64_RCX, -2);   /* GetCurrentThread() */
	x64_em_lea(C, X64_RDX, AT(X64_RSP, 56));
	ext_call(C, "QueryThreadCycleTime");
	x64_em_lea(C, X64_RCX, AT(X64_RSP, 48));
	ext_call(C, "QueryPerformanceCounter");
	x64_em_lea(C, X64_RCX, AT(X64_RSP, 88));
	ext_call(C, "QueryPerformanceFrequency");
	x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RSP, 88));
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, 0);
	x64_em_mov_ri(C, X64_SZ32, X64_RCX, 500);
	x64_em_unary(C, X64_UN_DIV, X64_SZ64, X64_RCX);
	x64_em_alu_rm(C, X64_ALU_ADD, X64_SZ64, X64_RAX, AT(X64_RSP, 48));
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 88), X64_RAX);
	x64_place_label(C, spin);
	x64_em_lea(C, X64_RCX, AT(X64_RSP, 72));
	ext_call(C, "QueryPerformanceCounter");
	x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RSP, 72));
	x64_em_alu_rm(C, X64_ALU_CMP, X64_SZ64, X64_RAX, AT(X64_RSP, 88));
	x64_em_jcc(C, X64_CC_L, spin);
	x64_em_mov_ri(C, X64_SZ64, X64_RCX, -2);
	x64_em_lea(C, X64_RDX, AT(X64_RSP, 72));
	ext_call(C, "QueryThreadCycleTime");
	x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RSP, 72));
	x64_em_alu_rm(C, X64_ALU_SUB, X64_SZ64, X64_RAX, AT(X64_RSP, 56));   /* the cycles of 2 ms */
	{
		struct x64_mi *mul = x64_emit(C, XM_IMUL_RRI);
		mul->sz = X64_SZ64;
		mul->rd = X64_RAX;
		mul->rs = X64_RAX;
		mul->imm = 500;
	}
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, 0);
	x64_em_mov_ri(C, X64_SZ32, X64_RCX, x64_prof_rate(C));
	x64_em_unary(C, X64_UN_DIV, X64_SZ64, X64_RCX);
	x64_em_test_rr(C, X64_SZ64, X64_RAX, X64_RAX);
	x64_em_jcc(C, X64_CC_NE, nonzero);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, 1);
	x64_place_label(C, nonzero);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 88), X64_RAX);

	x64_place_label(C, tick);
	x64_em_alu_mi(C, X64_ALU_CMP, X64_SZ64, AT(X64_RBX, PROF_CB_STOP), 0);
	x64_em_jcc(C, X64_CC_NE, end);
	/* SetWaitableTimer(timer, -(1/HZ in 100 ns), 0, NULL, NULL, FALSE); wait */
	x64_em_mov_ri(C, X64_SZ64, X64_RAX, -(int64_t)(10000000u / x64_prof_rate(C)));
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 64), X64_RAX);
	x64_em_mov_rm(C, X64_SZ64, X64_RCX, AT(X64_RSP, 80));
	x64_em_lea(C, X64_RDX, AT(X64_RSP, 64));
	x64_em_mov_ri(C, X64_SZ32, X64_R8, 0);
	x64_em_mov_ri(C, X64_SZ32, X64_R9, 0);
	store_imm(C, X64_SZ64, AT(X64_RSP, 32), 0);
	store_imm(C, X64_SZ64, AT(X64_RSP, 40), 0);
	ext_call(C, "SetWaitableTimer");
	x64_em_mov_rm(C, X64_SZ64, X64_RCX, AT(X64_RSP, 80));
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, -1);
	ext_call(C, "WaitForSingleObject");
	x64_em_alu_mi(C, X64_ALU_CMP, X64_SZ64, AT(X64_RBX, PROF_CB_STOP), 0);
	x64_em_jcc(C, X64_CC_NE, end);
	x64_em_mov_ri(C, X64_SZ32, X64_R13, 0);

	x64_place_label(C, thr);
	x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_R12, 0));
	x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ64, X64_R13, X64_RAX);
	x64_em_jcc(C, X64_CC_AE, tick);
	x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ64, X64_R13, PROF_THR_MAX);
	x64_em_jcc(C, X64_CC_AE, tick);
	x64_em_mov_rr(C, X64_SZ64, X64_R14, X64_R13);
	x64_em_shift_ri(C, X64_SH_SHL, X64_SZ64, X64_R14, 6);
	x64_em_lea(C, X64_R14, x64_mem_sib(X64_R12, X64_R14, 1, 64));
	x64_em_mov_rm(C, X64_SZ64, X64_RCX, AT(X64_R14, 32));
	x64_em_test_rr(C, X64_SZ64, X64_RCX, X64_RCX);
	x64_em_jcc(C, X64_CC_E, next);
	x64_em_lea(C, X64_RDX, AT(X64_RSP, 72));
	ext_call(C, "QueryThreadCycleTime");
	x64_em_test_rr(C, X64_SZ32, X64_RAX, X64_RAX);
	x64_em_jcc(C, X64_CC_E, next);
	/* the credit: the cycles run since the last tick added; a period of
	 * them is a sample (the rest kept, at most a period) */
	x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RSP, 72));
	x64_em_mov_rr(C, X64_SZ64, X64_RDX, X64_RAX);
	x64_em_alu_rm(C, X64_ALU_SUB, X64_SZ64, X64_RDX, AT(X64_R14, 24));
	x64_em_mov_mr(C, X64_SZ64, AT(X64_R14, 24), X64_RAX);
	x64_em_alu_rm(C, X64_ALU_ADD, X64_SZ64, X64_RDX, AT(X64_R14, 40));
	x64_em_alu_rm(C, X64_ALU_CMP, X64_SZ64, X64_RDX, AT(X64_RSP, 88));
	x64_em_jcc(C, X64_CC_AE, credit);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_R14, 40), X64_RDX);
	x64_em_jmp(C, next);
	x64_place_label(C, credit);
	x64_em_alu_rm(C, X64_ALU_SUB, X64_SZ64, X64_RDX, AT(X64_RSP, 88));
	x64_em_alu_rm(C, X64_ALU_CMP, X64_SZ64, X64_RDX, AT(X64_RSP, 88));
	x64_em_jcc(C, X64_CC_BE, capped);
	x64_em_mov_rm(C, X64_SZ64, X64_RDX, AT(X64_RSP, 88));
	x64_place_label(C, capped);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_R14, 40), X64_RDX);
	x64_em_mov_rm(C, X64_SZ64, X64_RCX, AT(X64_R14, 32));
	ext_call(C, "SuspendThread");
	x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ32, X64_RAX, -1);
	x64_em_jcc(C, X64_CC_E, next);
	store_imm(C, X64_SZ32, AT(X64_R15, W_CONTEXT_FLAGS), (int32_t)W_CONTEXT_CONTROL_INTEGER);
	x64_em_mov_rm(C, X64_SZ64, X64_RCX, AT(X64_R14, 32));
	x64_em_mov_rr(C, X64_SZ64, X64_RDX, X64_R15);
	ext_call(C, "GetThreadContext");
	x64_em_test_rr(C, X64_SZ32, X64_RAX, X64_RAX);
	x64_em_jcc(C, X64_CC_E, resume);
	/* a record, as __gyr_prof_sig writes it on Linux (docs/prof.md §2.4) */
	x64_em_mov_ri(C, X64_SZ32, X64_RCX, 1);
	struct x64_mi *m = x64_emit(C, XM_LOCK_XADD);
	m->sz = X64_SZ64;
	m->rs = X64_RCX;
	m->mem = AT(X64_RBX, PROF_CB_NEXT);
	x64_em_alu_rm(C, X64_ALU_CMP, X64_SZ64, X64_RCX, AT(X64_RBX, PROF_CB_CAP));
	x64_em_jcc(C, X64_CC_AE, resume);
	x64_em_shift_ri(C, X64_SH_SHL, X64_SZ64, X64_RCX, 8);   /* × PROF_RECORD */
	x64_em_alu_rm(C, X64_ALU_ADD, X64_SZ64, X64_RCX, AT(X64_RBX, PROF_CB_BUF));
	x64_em_mov_rm(C, X64_SZ64, X64_R8, AT(X64_R15, W_CONTEXT_RIP));
	x64_em_mov_rm(C, X64_SZ64, X64_R9, AT(X64_R15, W_CONTEXT_RSP));
	x64_em_mov_rm(C, X64_SZ64, X64_R10, AT(X64_R15, W_CONTEXT_RBP));
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RCX, PROF_R_PC), X64_R8);
	x64_em_mov_ri(C, X64_SZ32, X64_RSI, 0);   /* lr: the word at rsp, when rsp is in the stack */
	x64_em_alu_rm(C, X64_ALU_CMP, X64_SZ64, X64_R9, AT(X64_R14, 8));
	x64_em_jcc(C, X64_CC_B, nolr);
	x64_em_lea(C, X64_RAX, AT(X64_R9, 8));
	x64_em_alu_rm(C, X64_ALU_CMP, X64_SZ64, X64_RAX, AT(X64_R14, 16));
	x64_em_jcc(C, X64_CC_A, nolr);
	x64_em_mov_rm(C, X64_SZ64, X64_RSI, AT(X64_R9, 0));
	x64_place_label(C, nolr);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RCX, PROF_R_LR), X64_RSI);
	x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_R14, 0));
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RCX, PROF_R_TID), X64_RAX);
	x64_em_mov_ri(C, X64_SZ32, X64_R11, 0);
	if (ts != UINT32_MAX) {
		x64_em_load_sym(C, X64_SZ64, X64_R8, ts, 0);
		x64_em_mov_mr(C, X64_SZ64, AT(X64_RCX, PROF_R_TASK), X64_R8);
		x64_em_test_rr(C, X64_SZ64, X64_R8, X64_R8);
		x64_em_jcc(C, X64_CC_E, notag);
		x64_em_load(C, 1, 0, X64_R11, AT(X64_R8, 0));
	} else {
		store_imm(C, X64_SZ64, AT(X64_RCX, PROF_R_TASK), 0);
	}
	x64_place_label(C, notag);
	/* the frame-pointer chain, each record within the thread's stack */
	x64_em_mov_ri(C, X64_SZ32, X64_R9, 0);
	x64_em_lea(C, X64_RDI, AT(X64_RCX, PROF_R_FRAMES));
	x64_place_label(C, walk);
	x64_em_test_rr(C, X64_SZ64, X64_R10, X64_R10);
	x64_em_jcc(C, X64_CC_E, done);
	x64_em_mov_rr(C, X64_SZ32, X64_RDX, X64_R10);
	x64_em_alu_ri(C, X64_ALU_AND, X64_SZ32, X64_RDX, 7);
	x64_em_jcc(C, X64_CC_NE, done);
	x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ64, X64_R9, PROF_DEPTH);
	x64_em_jcc(C, X64_CC_AE, done);
	x64_em_alu_rm(C, X64_ALU_CMP, X64_SZ64, X64_R10, AT(X64_R14, 8));
	x64_em_jcc(C, X64_CC_B, done);
	x64_em_lea(C, X64_RDX, AT(X64_R10, 16));
	x64_em_alu_rm(C, X64_ALU_CMP, X64_SZ64, X64_RDX, AT(X64_R14, 16));
	x64_em_jcc(C, X64_CC_A, done);
	x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_R10, 0));
	x64_em_mov_rm(C, X64_SZ64, X64_RDX, AT(X64_R10, 8));
	x64_em_mov_mr(C, X64_SZ64, x64_mem_sib(X64_RDI, X64_R9, 8, 0), X64_RDX);
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_R9, 1);
	x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ64, X64_RAX, X64_R10);
	x64_em_jcc(C, X64_CC_BE, done);
	x64_em_mov_rr(C, X64_SZ64, X64_RDX, X64_RAX);
	x64_em_alu_rr(C, X64_ALU_SUB, X64_SZ64, X64_RDX, X64_R10);
	x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ64, X64_RDX, PROF_FRAME_GAP);
	x64_em_jcc(C, X64_CC_AE, done);
	x64_em_mov_rr(C, X64_SZ64, X64_R10, X64_RAX);
	x64_em_jmp(C, walk);
	x64_place_label(C, done);
	x64_em_shift_ri(C, X64_SH_SHL, X64_SZ64, X64_R9, 8);
	x64_em_alu_rr(C, X64_ALU_OR, X64_SZ64, X64_R11, X64_R9);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RCX, PROF_R_TAG), X64_R11);
	x64_place_label(C, resume);
	x64_em_mov_rm(C, X64_SZ64, X64_RCX, AT(X64_R14, 32));
	ext_call(C, "ResumeThread");
	x64_place_label(C, next);
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_R13, 1);
	x64_em_jmp(C, thr);

	x64_place_label(C, end);
	x64_em_mov_rm(C, X64_SZ64, X64_RCX, AT(X64_RSP, 80));
	ext_call(C, "CloseHandle");
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, 0);
	x64_em_lea(C, X64_RSP, AT(X64_RBP, -56));
	for (int k = 7; k-- > 0;)
		x64_em_pop(C, saved[k]);
	x64_em_pop(C, X64_RBP);
	x64_emit(C, XM_RET);
}

int x64_win_prof_helper(struct x64_ctx *C, enum x64_helper h)
{
	switch (h) {
	case X64H_PROF_START: emit_prof_start(C); return 1;
	case X64H_PROF_SIG: emit_prof_sampler(C); return 1;
	case X64H_PROF_THREAD: emit_prof_thread(C); return 1;
	default: return 0;
	}
}

/* in __gyr_prof_dump, after the stop flag: the sampler's tick over
 * (WaitForSingleObject on its thread, at most 2 s); rsp 16-aligned */
void x64_win_prof_stop(struct x64_ctx *C)
{
	x64_em_load_sym(C, X64_SZ64, X64_RCX, x64_prof_cb(C), PROF_CB_SAMPLER);
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, 2000);
	ext_call(C, "WaitForSingleObject");
}

/* rax = the process's user and kernel time in us (GetProcessTimes, 100 ns
 * units), with [rsp + 40 .. 72) its results; rsp 16-aligned */
void x64_win_prof_cpu(struct x64_ctx *C)
{
	x64_em_mov_ri(C, X64_SZ64, X64_RCX, -1);
	x64_em_lea(C, X64_RDX, AT(X64_RSP, 40));
	x64_em_lea(C, X64_R8, AT(X64_RSP, 48));
	x64_em_lea(C, X64_R9, AT(X64_RSP, 56));
	x64_em_lea(C, X64_RAX, AT(X64_RSP, 64));
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 32), X64_RAX);
	ext_call(C, "GetProcessTimes");
	x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RSP, 56));
	x64_em_alu_rm(C, X64_ALU_ADD, X64_SZ64, X64_RAX, AT(X64_RSP, 64));
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, 0);
	x64_em_mov_ri(C, X64_SZ32, X64_RCX, 10);
	x64_em_unary(C, X64_UN_DIV, X64_SZ64, X64_RCX);
}

/* ---- callbacks and exports: Win64 in front of Gyr (docs/windows.md §2.2) -------- */

/* The Win64 slot a parameter's first word takes in wa. */
static uint32_t win_slot(const struct x64_abi *wa, uint32_t j)
{
	if (wa->reg[j] < 0)
		return 4u + (wa->stk_off[j] - 32u) / 8u;
	if (wa->cls[j] == X64C_F32 || wa->cls[j] == X64C_F64)
		return (uint32_t)wa->reg[j];
	for (uint32_t s = 0; s < 4u; s++)
		if (x64_win_args[s] == (uint8_t)wa->reg[j])
			return s;
	return 0;
}

/* rd = the n (1..8) bytes at [base + off], zero-extended, with r11 a
 * temporary: no load reads past the aggregate. */
static void load_bytes(struct x64_ctx *C, uint8_t rd, uint8_t base, int32_t off, uint32_t n)
{
	if (n == 8u || n == 4u || n == 2u || n == 1u) {
		x64_em_load(C, n, 0, rd, AT(base, off));
		return;
	}
	uint32_t done = 0;
	while (done < n) {
		uint32_t step = n - done >= 4u ? 4u : n - done >= 2u ? 2u : 1u;
		uint8_t r = done ? X64_R11 : rd;
		x64_em_load(C, step, 0, r, AT(base, off + (int32_t)done));
		if (done) {
			x64_em_shift_ri(C, X64_SH_SHL, X64_SZ64, X64_R11, (uint8_t)(8u * done));
			x64_em_alu_rr(C, X64_ALU_OR, X64_SZ64, rd, X64_R11);
		}
		done += step;
	}
}

/* the n (1..8) low bytes of rs into [base + off], with r11 a temporary */
static void store_bytes(struct x64_ctx *C, uint8_t base, int32_t off, uint8_t rs, uint32_t n)
{
	if (n == 8u || n == 4u || n == 2u || n == 1u) {
		x64_em_store(C, n, AT(base, off), rs);
		return;
	}
	x64_em_mov_rr(C, X64_SZ64, X64_R11, rs);
	uint32_t done = 0;
	while (done < n) {
		uint32_t step = n - done >= 4u ? 4u : n - done >= 2u ? 2u : 1u;
		x64_em_store(C, step, AT(base, off + (int32_t)done), X64_R11);
		x64_em_shift_ri(C, X64_SH_SHR, X64_SZ64, X64_R11, (uint8_t)(8u * step));
		done += step;
	}
}

static void uw_add(struct x64_fn *fn, uint8_t kind, uint8_t reg, uint32_t size)
{
	if (fn->nuw >= X64_UW_MAX || !fn->nmi)
		return;
	fn->uw_kind[fn->nuw] = kind;
	fn->uw_reg[fn->nuw] = reg;
	fn->uw_size[fn->nuw] = size;
	fn->uw_mi[fn->nuw] = fn->nmi - 1u;
	fn->nuw++;
}

#define THUNK_XMM 160u    /* xmm6-xmm15, which Win64's callee keeps and Gyr's code does not */

/* The thunk `NAME.win64` in front of the Gyr function ir (a #[c_callback]
 * fn or an export): what Windows calls. It keeps what Win64 has a callee
 * keep and System V does not (rdi, rsi, xmm6-xmm15), puts the arguments
 * where Gyr's convention wants them, calls the function and gives its
 * result back as Win64 does. The register arguments go first to their
 * home in the shadow space, so that every Win64 word is in memory, at
 * [rbp + 16 + 8 × slot], and is loaded from there: no move can overwrite
 * another's source. A library's export first reserves the data stacks
 * (lib_start, docs/export.md §11.3). */
static void emit_thunk(struct x64_ctx *C, struct ir_func *f, uint32_t sym, int lib_start)
{
	const struct x64_abi *ma = &C->abi[f->mark];
	struct x64_abi wa;
	x64_win_compute_abi(f, &wa);
	size_t nl = strlen(f->name ? f->name : "fn");
	char *name = arena_alloc(C->a, nl + 7u);
	memcpy(name, f->name ? f->name : "fn", nl);
	memcpy(name + nl, ".win64", 7);
	uint32_t idx = 0;
	struct x64_fn *fn = x64_new_fn(C, name, NULL, &idx);
	fn->is_helper = 1;
	C->syms[sym].idx = idx;
	C->cur = fn;
	uint32_t out = x64_align_up(ma->stack_args, 16u);
	uint32_t frame = out + THUNK_XMM;
	fn->stack_frame = 8u + 24u + frame;

	x64_em_push(C, X64_RBP);
	uw_add(fn, PE_UNWIND_PUSH_NONVOL, X64_RBP, 0);
	x64_em_mov_rr(C, X64_SZ64, X64_RBP, X64_RSP);
	x64_em_push(C, X64_RDI);
	uw_add(fn, PE_UNWIND_PUSH_NONVOL, X64_RDI, 0);
	x64_em_push(C, X64_RSI);
	uw_add(fn, PE_UNWIND_PUSH_NONVOL, X64_RSI, 0);
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, frame);
	uw_add(fn, PE_UNWIND_ALLOC, 0, frame);
	for (uint8_t k = 0; k < 10u; k++) {
		x64_em_sse_mr(C, X64_SSE_MOVDQU, AT(X64_RSP, (int32_t)(out + 16u * k)), (uint8_t)(6u + k));
		uw_add(fn, PE_UNWIND_SAVE_XMM128, (uint8_t)(6u + k), out + 16u * k);
	}
#define HOME(s) AT(X64_RBP, (int32_t)(16u + 8u * (s)))
	/* the register arguments to their homes */
	if (wa.ret_mem)
		x64_em_mov_mr(C, X64_SZ64, HOME(0), X64_RCX);
	for (uint32_t j = f->sret ? 1u : 0u; j < wa.np && j <= IR_MAX_ARGS; j++) {
		if (!wa.nwords[j] || wa.reg[j] < 0)
			continue;
		uint32_t s = win_slot(&wa, j);
		if (wa.cls[j] == X64C_F32 || wa.cls[j] == X64C_F64) {
			x64_em_sse_mr(C, wa.cls[j] == X64C_F64 ? X64_SSE_MOVSD : X64_SSE_MOVSS, HOME(s),
				      (uint8_t)wa.reg[j]);
			continue;
		}
		x64_em_mov_mr(C, X64_SZ64, HOME(s), (uint8_t)wa.reg[j]);
		if (wa.nwords[j] == 2u && !wa.split[j])
			x64_em_mov_mr(C, X64_SZ64, HOME(s + 1u), wa.reg2[j]);
	}
	if (lib_start && C->bss_ds_base_sym != UINT32_MAX) {
		uint32_t done = x64_new_label(C);
		x64_em_load_sym(C, X64_SZ64, X64_RAX, C->bss_ds_base_sym, 0);
		x64_em_test_rr(C, X64_SZ64, X64_RAX, X64_RAX);
		x64_em_jcc(C, X64_CC_NE, done);
		x64_em_call_sym(C, x64_need_helper(C, X64H_LIB_START));
		x64_place_label(C, done);
	}
	/* each word where Gyr's convention wants it */
	if (ma->ret_mem)
		x64_em_mov_rm(C, X64_SZ64, X64_RDI, HOME(0));
	for (uint32_t j = f->sret ? 1u : 0u; j < ma->np && j <= IR_MAX_ARGS; j++) {
		if (!ma->nwords[j])
			continue;
		uint32_t s = win_slot(&wa, j);
		uint8_t w0 = ma->reg[j] >= 0 ? (uint8_t)ma->reg[j] : X64_RAX;
		if (ma->cls[j] == X64C_F32 || ma->cls[j] == X64C_F64) {
			if (ma->reg[j] >= 0) {
				x64_em_sse_rm(C, ma->cls[j] == X64C_F64 ? X64_SSE_MOVSD : X64_SSE_MOVSS, w0, HOME(s));
			} else {
				x64_em_mov_rm(C, X64_SZ64, X64_RAX, HOME(s));
				x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, (int32_t)ma->stk_off[j]), X64_RAX);
			}
			continue;
		}
		uint32_t nw = ma->nwords[j];
		for (uint32_t w = 0; w < nw; w++) {
			uint8_t rd = ma->reg[j] < 0 ? X64_RAX : w ? ma->reg2[j] : (uint8_t)ma->reg[j];
			if (ma->byval[j] && !ma->byref[j] && wa.byref[j]) {
				/* the bytes of the caller's copy, word by word */
				uint32_t n = ma->size[j] - 8u * w;
				x64_em_mov_rm(C, X64_SZ64, X64_R10, HOME(s));
				load_bytes(C, rd, X64_R10, (int32_t)(8u * w), n > 8u ? 8u : n);
			} else {
				/* a word, a pair's next slot, a copy's address, a small aggregate */
				x64_em_mov_rm(C, X64_SZ64, rd, HOME(s + w));
			}
			if (ma->reg[j] < 0)
				x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, (int32_t)(ma->stk_off[j] + 8u * w)), X64_RAX);
		}
	}
	x64_em_call_sym(C, C->fn_sym[f->mark]);
	if (ma->ret_agg && wa.ret_mem && ma->ret_size) {
		/* Gyr gave rax (and rdx); Windows wants them at the address it gave */
		x64_em_mov_rm(C, X64_SZ64, X64_R10, HOME(0));
		store_bytes(C, X64_R10, 0, X64_RAX, ma->ret_size > 8u ? 8u : ma->ret_size);
		if (ma->ret_size > 8u)
			store_bytes(C, X64_R10, 8, X64_RDX, ma->ret_size - 8u);
		x64_em_mov_rr(C, X64_SZ64, X64_RAX, X64_R10);
	}
#undef HOME
	for (uint8_t k = 0; k < 10u; k++)
		x64_em_sse_rm(C, X64_SSE_MOVDQU, (uint8_t)(6u + k), AT(X64_RSP, (int32_t)(out + 16u * k)));
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_RSP, frame);
	x64_em_pop(C, X64_RSI);
	x64_em_pop(C, X64_RDI);
	x64_em_pop(C, X64_RBP);
	x64_emit(C, XM_RET);
}

/* The symbols of the thunks, before the functions that take their
 * addresses are compiled: one per #[c_callback] fn and export. */
void x64_win_thunk_syms(struct x64_ctx *C)
{
	struct ir_program *ir = C->ir;
	C->wthunk_sym = arena_alloc(C->a, (ir->nfuncs + 1u) * sizeof *C->wthunk_sym);
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		C->wthunk_sym[i] = UINT32_MAX;
		if ((ir->funcs[i]->flags & IRF_CCALLBACK) && C->fn_idx[i] != UINT32_MAX)
			C->wthunk_sym[i] = x64_add_sym(C, X64SYM_FUNC, UINT32_MAX);
	}
}

void x64_win_thunks(struct x64_ctx *C)
{
	struct ir_program *ir = C->ir;
	for (uint32_t i = 0; C->wthunk_sym && i < ir->nfuncs; i++)
		if (C->wthunk_sym[i] != UINT32_MAX)
			emit_thunk(C, ir->funcs[i], C->wthunk_sym[i],
				   C->is_lib && (ir->funcs[i]->flags & IRF_EXPORT));
}

/* ---- the PE32+ image (docs/windows.md §3) ------------------------------------------ */

int x64_win_link(struct x64_ctx *C)
{
	struct a64_image *img = C->img;
	char err[256];
	struct pe_import *imps = arena_alloc(C->a, (C->nimports ? C->nimports : 1u) * sizeof *imps);
	for (uint32_t i = 0; i < C->nimports; i++)
		imps[i] = (struct pe_import){C->imports[i].lib, C->imports[i].name, 0, 0};
	/* an unwind record for every function with a frame */
	uint32_t nf = 0;
	for (uint32_t i = 0; i < C->nfns; i++)
		nf += C->fns[i].nuw > 0;
	struct pe_func_unwind *uw = arena_alloc(C->a, (nf ? nf : 1u) * sizeof *uw);
	struct pe_unwind_op *ops = arena_alloc(C->a, (nf ? nf : 1u) * X64_UW_MAX * sizeof *ops);
	for (uint32_t i = 0, k = 0; i < C->nfns; i++) {
		const struct x64_fn *fn = &C->fns[i];
		if (!fn->nuw)
			continue;
		struct pe_unwind_op *o = ops + k * X64_UW_MAX;
		uint32_t end = 0;
		for (uint32_t j = 0; j < fn->nuw; j++) {
			end = fn->offs[fn->uw_mi[j] + 1u];   /* the code offset: after the instruction */
			o[j] = (struct pe_unwind_op){fn->uw_kind[j], (uint8_t)end, fn->uw_reg[j], fn->uw_size[j]};
		}
		if (end > 255u)
			return error_plain("x86-64: the prologue of %s is longer than an unwind record "
					   "describes (255 bytes)", fn->name), C->errors++, -1;
		uw[k++] = (struct pe_func_unwind){fn->text_off, fn->text_off + fn->size, (uint8_t)end, 0, 0,
						  o, fn->nuw};
	}
	/* a DLL's exports (docs/windows.md §3.4): each by its C name, at its thunk */
	uint32_t nexp = 0;
	struct pe_export *exps = arena_alloc(C->a, (C->ir->nfuncs + 1u) * sizeof *exps);
	uint32_t *exp_fn = arena_alloc(C->a, (C->ir->nfuncs + 1u) * sizeof *exp_fn);
	for (uint32_t i = 0; C->is_lib && C->wthunk_sym && i < C->ir->nfuncs; i++) {
		const struct ir_func *f = C->ir->funcs[i];
		if (!(f->flags & IRF_EXPORT) || C->wthunk_sym[i] == UINT32_MAX)
			continue;
		exps[nexp].name = f->decl && f->decl->name ? f->decl->name : f->name;
		exp_fn[nexp++] = C->syms[C->wthunk_sym[i]].idx;
	}
	struct pe_input in;
	memset(&in, 0, sizeof in);
	in.kind = C->is_lib ? PE_DLL : PE_EXE;
	const struct desktop_app *app = C->ir->p ? &C->ir->p->cfg.app : NULL;
	int gui = app && app->name[0] && !C->is_lib && !(C->flags & (HOST_OPT_TEST | HOST_OPT_BENCH));
	in.subsystem = gui ? PE_SUBSYSTEM_GUI : PE_SUBSYSTEM_CUI;
	if (!C->is_lib)
		in.entry_offset = C->fns[C->start_fn_idx].text_off;
	in.dll_name = img->soname;
	in.exports = exps;
	in.nexports = nexp;
	in.text_size = img->text_size;
	in.rodata_size = img->rodata_size;
	in.data_size = img->data_size;
	in.bss_size = img->bss_size;
	in.imports = imps;
	in.nimports = C->nimports;
	in.funcs = uw;
	in.nfuncs = nf;
	/* main's stack: 8 MB, as Linux's default; a --check-roots image's the
	 * frames' bound and the margin, its guard page beside (§4.5) */
	in.stack_reserve = W_STACK_RESERVE;
	if (C->check_roots) {
		uint64_t bound = x64_stack_bound(C);
		uint64_t need = bound ? x64_align_up64(bound + X64_STACK_MARGIN + W_STACK_GUARANTEE, 16u)
				      : X64_STACK_DEFAULT;
		in.stack_reserve = x64_align_up64(need + X64_STACK_GUARD, 65536u);
		img->stack_bound = bound;
		img->stack_size = need;
		img->stack_guard = W_OS_GUARD;
	}
	in.stack_commit = W_STACK_COMMIT;
	struct pe_layout lay;
	if (pe_layout(&in, &lay, err, sizeof err) != 0)
		return error_plain("x86-64: the PE32+ writer refused the layout: %s", err), C->errors++, -1;
	uint32_t bs = x64_realign_bss(C, lay.image_base + lay.bss_rva);
	if (bs != img->bss_size) {
		img->bss_size = in.bss_size = bs;
		if (pe_layout(&in, &lay, err, sizeof err) != 0)
			return error_plain("x86-64: the PE32+ writer refused the layout: %s", err), C->errors++, -1;
	}
	uint64_t base = lay.image_base;
	img->text_vaddr = base + lay.text_rva;
	img->rodata_vaddr = base + lay.rodata_rva;
	img->data_vaddr = base + lay.data_rva;
	img->bss_vaddr = base + lay.bss_rva;
	img->is_dynamic = C->nimports > 0;
	C->pe_iat = arena_alloc(C->a, (C->nimports ? C->nimports : 1u) * sizeof *C->pe_iat);
	for (uint32_t i = 0; i < C->nimports; i++)
		C->pe_iat[i] = base + pe_import_rva(&in, &lay, i);
	for (uint32_t i = 0; i < C->nfns; i++)
		C->fns[i].vaddr = img->text_vaddr + C->fns[i].text_off;
	for (uint32_t i = 0; i < C->nstatics; i++) {
		struct x64_static *st = &C->statics[i];
		st->vaddr = (st->sect == HOST_SECT_RODATA ? img->rodata_vaddr
			     : st->sect == HOST_SECT_DATA ? img->data_vaddr : img->bss_vaddr) + st->off;
	}
	img->entry_vaddr = C->is_lib ? 0 : C->fns[C->start_fn_idx].vaddr;
	for (uint32_t k = 0; k < nexp; k++)
		exps[k].rva = (uint32_t)(C->fns[exp_fn[k]].vaddr - base);
	if (x64_put_text(C) != 0)
		return -1;
	/* the image is based where the loader puts it (DYNAMIC_BASE): a base
	 * relocation for each address in .data, which comes before .reloc,
	 * so the layout's addresses stay (docs/windows.md §3) */
	uint64_t *refs;
	uint32_t nrefs;
	if (x64_patch_refs(C, &refs, &nrefs, NULL) != 0)
		return -1;
	if (nrefs) {
		uint32_t *rvas = arena_alloc(C->a, nrefs * sizeof *rvas);
		for (uint32_t i = 0; i < nrefs; i++)
			rvas[i] = lay.data_rva + (uint32_t)refs[i];
		in.relocs = rvas;
		in.nrelocs = nrefs;
		struct pe_layout l2;
		if (pe_layout(&in, &l2, err, sizeof err) != 0)
			return error_plain("x86-64: the PE32+ writer refused the layout: %s", err), C->errors++, -1;
		if (l2.text_rva != lay.text_rva || l2.rodata_rva != lay.rodata_rva ||
		    l2.data_rva != lay.data_rva || l2.bss_rva != lay.bss_rva)
			return error_plain("x86-64: the PE32+ layout moved when its base relocations were "
					   "added"), C->errors++, -1;
	}
	for (uint32_t i = 0; i < nf; i++) {
		uw[i].begin_rva += lay.text_rva;
		uw[i].end_rva += lay.text_rva;
	}
	in.text = img->text;
	in.rodata = img->rodata;
	in.data = img->data;
	x64_fill_tables(C);
	if (C->flags & HOST_OPT_DEBUG) {
		/* the DWARF in sections of their ELF names and the COFF symbols, as
		 * MinGW's images carry them (docs/windows.md §3.5) */
		struct dwarf64_bundle db;
		if (host_dbg_build(C->a, img, C->ir, 1, &db) != 0)
			return C->errors++, -1;
		struct pe_extra_sect *xs = arena_alloc(C->a, (db.nsects ? db.nsects : 1u) * sizeof *xs);
		for (uint32_t i = 0; i < db.nsects && i < PE_MAX_EXTRA; i++)
			xs[i] = (struct pe_extra_sect){db.sects[i].elf_name, db.sects[i].bytes, db.sects[i].size};
		in.extra = xs;
		in.nextra = db.nsects < PE_MAX_EXTRA ? db.nsects : PE_MAX_EXTRA;
		struct pe_symbol *sy = arena_alloc(C->a, (C->nfns + C->nstatics + 1u) * sizeof *sy);
		uint32_t ns = 0;
		for (uint32_t i = 0; i < C->nfns; i++)
			sy[ns++] = (struct pe_symbol){C->fns[i].name, (uint32_t)(C->fns[i].vaddr - base), 1};
		for (uint32_t i = 0; i < C->nstatics; i++)
			if (C->statics[i].name && C->statics[i].name[0])
				sy[ns++] = (struct pe_symbol){C->statics[i].name, (uint32_t)(C->statics[i].vaddr - base), 0};
		in.syms = sy;
		in.nsyms = ns;
	}
	if (gui) {
		/* Resource data entries use absolute RVAs. Reserve the last section
		 * after the optional debug sections before filling its bytes. */
		if (in.nextra == PE_MAX_EXTRA)
			return error_plain("x86-64: resources exceed PE_MAX_EXTRA = %u", PE_MAX_EXTRA),
				C->errors++, -1;
		struct pe_extra_sect *xs = arena_alloc(C->a, (in.nextra + 1u) * sizeof *xs);
		if (in.nextra)
			memcpy(xs, in.extra, in.nextra * sizeof *xs);
		in.extra = xs;
		uint32_t i = in.nextra++;
		xs[i].name = ".rsrc";
		if (pe_layout(&in, &lay, err, sizeof err) != 0)
			return error_plain("x86-64: PE32+ resource layout: %s", err), C->errors++, -1;
		desktop_win_resources(C->a, app, lay.extra_rva[i], &xs[i]);
	}
	struct pe_buf out = {0};
	if (pe_write(C->a, &in, &out, NULL, err, sizeof err) != 0)
		return error_plain("x86-64: the PE32+ writer failed: %s", err), C->errors++, -1;
	img->bytes = out.bytes;
	img->size = out.size;
	img->needed = (const char **)C->needed;
	img->nneeded = C->nneeded;
	img->loader = NULL;
	return 0;
}
