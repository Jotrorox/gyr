/* The x86-64 backend on Windows (Phase 4, task 92; docs/windows.md): the
 * Win64 convention at the boundary, the runtime's OS primitives over
 * kernel32, _start's Windows steps, the console control handler, the
 * unhandled-exception filter, the thread runtime over CreateThread and a
 * TLS slot, and the PE32+ image through src/pe.c.
 *
 * Mote calls Mote with the backend's own convention (System V's registers,
 * docs/x64.md §3) on Windows too: nothing outside the image sees those
 * calls, so they need not be Win64's, and keeping them keeps one
 * allocator, one selection and one set of runtime helpers for both x86-64
 * hosts. What Windows calls or is called by follows Win64 (docs/windows.md
 * §2): an import is called with its first four words in rcx, rdx, r8, r9,
 * the rest from [rsp + 32] above the 32 bytes of shadow space the caller
 * reserves, rsp 16-aligned (x64_sel.c's gen_host_call, x64_win_outgoing);
 * a callback Windows calls (the exception handler and filter, the console
 * handler, a thread's entry) saves what Win64 has its callee keep (rbx,
 * rbp, rdi, rsi, r12-r15 and xmm6-xmm15) before it runs Mote code. Since
 * Win64's callee-saved set holds System V's (rbx, rbp, r12-r15), a Mote
 * function's values survive an import's call wherever they survive a Mote
 * call; the allocator needs no change.
 *
 * The runtime's helpers (x64_rt.c, x64_threads.c) are written against a
 * few system calls (write, exit_group, exit, mmap, mprotect, munmap,
 * mincore, clock_gettime). On Windows x64_em_syscall emits a call of a
 * primitive standing for each (__mote_w_*), which keeps the system call's
 * contract — arguments in rdi, rsi, rdx, r10, r8, r9, the result (or
 * -error) in rax, every general register but rax, rcx and r11 kept — and
 * makes the kernel32 calls, so those helpers are one
 * source for both hosts (docs/windows.md §4.1). */

#include "x64_impl.h"
#include "diag.h"
#include "pe.h"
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
	shim_begin(C, X64H_W_WRITE, "__mote_w_write");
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
	struct x64_fn *fn = helper_fn(C, h, thread ? "__mote_w_exit_thread" : "__mote_w_exit");
	fn->stack_frame = 8u + 15u + 32u;
	/* it never returns: nothing to keep, the stack aligned for the call */
	x64_em_alu_ri(C, X64_ALU_AND, X64_SZ64, X64_RSP, -16);
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 32);
	x64_em_mov_rr(C, X64_SZ32, X64_RCX, X64_RDI);
	wcall(C, thread ? "ExitThread" : "ExitProcess");
	x64_emit(C, XM_UD2);
}

/* mmap(NULL, len = rsi, …): VirtualAlloc of reserved and committed
 * read-write pages. Windows has no MAP_NORESERVE: a page the program
 * reserves is committed with it, which costs commit charge and no memory
 * until it is touched (docs/windows.md §4.5). */
static void emit_w_mmap(struct x64_ctx *C)
{
	shim_begin(C, X64H_W_MMAP, "__mote_w_mmap");
	uint32_t done = x64_new_label(C);
	x64_em_mov_ri(C, X64_SZ32, X64_RCX, 0);
	x64_em_mov_rr(C, X64_SZ64, X64_RDX, X64_RSI);
	x64_em_mov_ri(C, X64_SZ32, X64_R8, W_MEM_RESERVE | W_MEM_COMMIT);
	x64_em_mov_ri(C, X64_SZ32, X64_R9, W_PAGE_READWRITE);
	wcall(C, "VirtualAlloc");
	x64_em_test_rr(C, X64_SZ64, X64_RAX, X64_RAX);
	x64_em_jcc(C, X64_CC_NE, done);
	x64_em_mov_ri(C, X64_SZ64, X64_RAX, -12);   /* -ENOMEM */
	x64_place_label(C, done);
	shim_end(C);
}

/* mprotect(addr = rdi, len = rsi, prot = rdx): PROT_NONE (a guard) is the
 * pages decommitted, reserved still, so that a touch is an access
 * violation; any other protection read-write */
static void emit_w_mprotect(struct x64_ctx *C)
{
	shim_begin(C, X64H_W_MPROTECT, "__mote_w_mprotect");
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
	shim_begin(C, X64H_W_MUNMAP, "__mote_w_munmap");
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
	shim_begin(C, X64H_W_RESIDENT, "__mote_w_resident");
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
	shim_begin(C, X64H_W_CLOCK, "__mote_w_clock");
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
			    "(docs/windows.md §4.1)", nr);
		C->errors++;
		return;
	}
	x64_em_call_sym(C, x64_need_helper(C, h));
}

/* ---- the unhandled-exception filter (docs/windows.md §4.3) ------------------------ */

/* A fault no handler took: one line naming the exception and its address,
 * then the statics (--statics) and the process's end with status 128 +
 * the POSIX signal it stands for, as a fault ends a program on the other
 * hosts (mote run and the corpus read a fault so). rcx = the
 * EXCEPTION_POINTERS; it never returns. */
static void emit_w_fault(struct x64_ctx *C)
{
	static const struct { uint32_t code; uint8_t sig; } map[] = {
		{0xC0000005u, 11}, {0xC00000FDu, 11}, {0xC000001Du, 4}, {0xC0000096u, 4},
		{0xC0000094u, 8}, {0xC0000095u, 8}, {0x80000003u, 5}, {0x80000002u, 7},
	};
	static const char pre[] = "mote: fault: exception 0x";
	static const char mid[] = " at 0x";
	uint32_t ps = x64_add_rodata(C, pre, (uint32_t)(sizeof pre - 1u), 1u);
	uint32_t ms = x64_add_rodata(C, mid, (uint32_t)(sizeof mid - 1u), 1u);
	struct x64_fn *fn = helper_fn(C, X64H_W_FAULT, "__mote_fault");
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
 * handlers' lock held (what __mote_sigmask blocks with), so that it runs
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
	struct x64_fn *fn = helper_fn(C, X64H_W_CTRL, "__mote_ctrl");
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

/* __mote_sigmask (edi 0 blocks, 1 lets through; eax whether they were
 * blocked already): the handlers' lock, held by this thread or not, its
 * owner's thread id beside it (docs/windows.md §4.4) */
void x64_win_sigmask_helper(struct x64_ctx *C)
{
	uint32_t lock = ctrl_lock(C);
	struct x64_fn *fn = helper_fn(C, X64H_SIGMASK, "__mote_sigmask");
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
 * number mote test gave) */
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
	x64_em_store_sym(C, X64_SZ8, C->bss_test_case_sym, 0, X64_RAX);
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
 * the PE header sizes from the frames' bound (x64_win_link); __mote_stack
 * = {its lowest reserved byte, that plus the guard, its top} from the TEB,
 * for __mote_root_where (docs/windows.md §4.5) */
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

/* SetConsoleCtrlHandler(__mote_ctrl, TRUE) when the program handles a
 * signal, and hal.host.HANDLED */
void x64_win_signal_handlers(struct x64_ctx *C)
{
	if (!C->sigmask)
		return;
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 32);
	x64_em_lea_sym(C, X64_RCX, x64_need_helper(C, X64H_W_CTRL), 0);
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, 1);
	wcall(C, "SetConsoleCtrlHandler");
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_RSP, 32);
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

/* __mote_thread_spawn (rdi the program's number, rsi the slot): rax = 0,
 * or -error with what was allocated freed. The block (the program's
 * statics after the header, from the template) and the data stacks are
 * VirtualAlloc'd; the thread's stack is the OS's, a reservation of the
 * descriptor's size (STACK_SIZE_PARAM_IS_A_RESERVATION) with its guard
 * page; CreateThread's handle into the slot, which std.thread waits on. */
static void emit_spawn(struct x64_ctx *C)
{
	const struct ds_info *ds = C->ir->p ? C->ir->p->stacks : NULL;
	uint32_t entry = x64_need_helper(C, X64H_THREAD_ENTRY);
	struct x64_fn *fn = helper_fn(C, X64H_THREAD_SPAWN, "__mote_thread_spawn");
	static const uint8_t saved[5] = {X64_RBX, X64_R12, X64_R13, X64_R14, X64_R15};
	uint32_t found = x64_new_label(C), out = x64_new_label(C), nomem = x64_new_label(C);
	uint32_t no_ds = x64_new_label(C), fail = x64_new_label(C);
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
	/* its data stacks, their guards decommitted */
	x64_em_mov_rm(C, X64_SZ64, X64_RSI, AT(X64_RBX, 24));
	x64_em_test_rr(C, X64_SZ64, X64_RSI, X64_RSI);
	x64_em_jcc(C, X64_CC_E, no_ds);
	x64_em_call_sym(C, x64_need_helper(C, X64H_W_MMAP));
	x64_em_test_rr(C, X64_SZ64, X64_RAX, X64_RAX);
	x64_em_jcc(C, X64_CC_S, fail);
	x64_em_mov_rr(C, X64_SZ64, X64_R14, X64_RAX);
	x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RBX, 24));
	x64_em_mov_mr(C, X64_SZ64, AT(X64_R13, X64_TB_DS), X64_R14);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_R13, X64_TB_DS_LEN), X64_RAX);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_R12, SLOT_DS), X64_R14);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_R12, SLOT_DS_LEN), X64_RAX);
	for (uint32_t k = 0; ds && ds->guard && k < ds->ns; k++) {
		x64_em_add_imm(C, X64_RDI, X64_R14, (int64_t)ds->s[k].guard_at);
		x64_em_mov_ri(C, X64_SZ64, X64_RSI, ds->guard);
		x64_em_mov_ri(C, X64_SZ32, X64_RDX, 0);
		x64_em_call_sym(C, x64_need_helper(C, X64H_W_MPROTECT));
	}
	x64_place_label(C, no_ds);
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

/* __mote_thread_entry, CreateThread's start routine (rcx = the block): the
 * block in the TLS slot, its stack's ends from the TEB, room on the stack
 * for the exception handler, the entry, and the thread's end with state 2
 * and the entry's result. It never returns, so it keeps nothing. */
static void emit_entry(struct x64_ctx *C)
{
	uint32_t ex = x64_need_helper(C, X64H_THREAD_EXIT);
	struct x64_fn *fn = helper_fn(C, X64H_THREAD_ENTRY, "__mote_thread_entry");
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
	x64_em_mov_ri(C, X64_SZ32, X64_RBP, 0);
	x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RBX, X64_TB_ENTRY));
	x64_emit(C, XM_CALL_R)->rd = X64_RAX;
	x64_em_mov_rr(C, X64_SZ64, X64_RSI, X64_RAX);
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, 2);
	x64_em_call_sym(C, ex);
	x64_emit(C, XM_UD2);
}

/* __mote_thread_exit (edi the state, rsi the result): the result and the
 * state into its slot, then ExitThread (the slot's handle signalled for
 * the joiner); on main's thread the process ends, as main's return does */
static void emit_exit(struct x64_ctx *C)
{
	struct x64_fn *fn = helper_fn(C, X64H_THREAD_EXIT, "__mote_thread_exit");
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

/* __mote_thread_reap (rdi the slot): an ended thread's block and data
 * stacks released (its handle std.thread closed when it joined) */
static void emit_reap(struct x64_ctx *C)
{
	struct x64_fn *fn = helper_fn(C, X64H_THREAD_REAP, "__mote_thread_reap");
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
	case X64H_W_MMAP: emit_w_mmap(C); break;
	case X64H_W_MPROTECT: emit_w_mprotect(C); break;
	case X64H_W_MUNMAP: emit_w_munmap(C); break;
	case X64H_W_RESIDENT: emit_w_resident(C); break;
	case X64H_W_CLOCK: emit_w_clock(C); break;
	case X64H_W_FAULT: emit_w_fault(C); break;
	case X64H_W_CTRL: emit_w_ctrl(C); break;
	default: break;
	}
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
	struct pe_input in;
	memset(&in, 0, sizeof in);
	in.kind = PE_EXE;
	in.subsystem = PE_SUBSYSTEM_CUI;
	in.entry_offset = C->fns[C->start_fn_idx].text_off;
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
	img->entry_vaddr = C->fns[C->start_fn_idx].vaddr;
	if (x64_put_text(C) != 0)
		return -1;
	for (uint32_t i = 0; i < nf; i++) {
		uw[i].begin_rva += lay.text_rva;
		uw[i].end_rva += lay.text_rva;
	}
	in.text = img->text;
	in.rodata = img->rodata;
	in.data = img->data;
	struct pe_buf out = {0};
	if (pe_write(C->a, &in, &out, NULL, err, sizeof err) != 0)
		return error_plain("x86-64: the PE32+ writer failed: %s", err), C->errors++, -1;
	img->bytes = out.bytes;
	img->size = out.size;
	img->needed = (const char **)C->needed;
	img->nneeded = C->nneeded;
	img->loader = NULL;
	x64_fill_tables(C);
	return 0;
}
