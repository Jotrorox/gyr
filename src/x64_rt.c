/* The x86-64 backend's startup (_start) and runtime helpers, emitted on
 * demand (Phase 4, task 69; docs/x64.md §6), as a64_rt.c's on Linux:
 * raw `syscall`s with syscall_64.tbl's numbers, _start the ELF entry,
 * which never returns (it ends in exit_group with main's status).
 *
 * What _start does, each step only when the program needs it: keeps argc,
 * argv and envp for hal.host.ARGS (docs/host.md §10.1); a test image's
 * selected test from argv[1] (docs/tools.md §2.8); cpu.require's check
 * (docs/simd.md §9); the data stacks' reservations with a guard above
 * each (docs/host.md §13.1); main's thread's block for the TLS base
 * (docs/threads.md §4); the SIGSEGV/SIGBUS handler on an alternate stack
 * that names a guard page's stack; --check-roots' main stack (§13.2); the
 * #[isr(SIG)] handlers (§16); a profiling image's sampler (src/x64_prof.c,
 * docs/prof.md §2); then main, the samples, the statics (--statics), a
 * test image's stacks line, and exit_group.
 *
 * The helpers' conventions (x64_sel.c calls them): __gyr_trap (edi the
 * reason; never returns), __gyr_exit (edi the status), __gyr_sigmask
 * (edi 0 blocks, 1 lets through; eax whether they were blocked),
 * __gyr_cpu (eax the feature bits), __gyr_root_check (rdi, rsi, rdx,
 * rcx and the extents at the caller's [rsp]), and the ordinary functions
 * __gyr_statics, __gyr_stacks, __gyr_bench; each keeps rbx, rbp and
 * r12-r15 as System V does. */

#include "x64_impl.h"
#include "diag.h"
#include "simd.h"
#include "stacks.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define LINUX_PROT_RW        3u
#define LINUX_MAP_PRIV_ANON  0x22u
#define LINUX_MAP_NORESERVE  0x4000u
#define LINUX_SA_SIGINFO     0x4u
#define LINUX_SA_ONSTACK     0x08000000u
#define LINUX_SA_RESTORER    0x04000000u
#define LINUX_SIGBUS         7u
#define LINUX_SIGSEGV        11u
#define LINUX_SIG_BLOCK      0u
#define LINUX_SIG_UNBLOCK    1u
#define LINUX_CLOCK_MONOTONIC 1u
#define SYS_CLOCK_GETTIME    228u
#define TRAP_TAB_MAX         1024u

static struct x64_mem AT(uint8_t base, int32_t off)
{
	return x64_mem_disp(base, off);
}

static uint64_t page_of(const struct x64_ctx *C)
{
	return C->hm->page_size ? C->hm->page_size : 4096u;
}

/* Binds helper h's symbol to a new function, which becomes the current one. */
static void emit_ds_map(struct x64_ctx *C);

static struct x64_fn *helper_fn(struct x64_ctx *C, enum x64_helper h, const char *name)
{
	uint32_t idx = 0;
	struct x64_fn *fn = x64_new_fn(C, name, NULL, &idx);
	fn->is_helper = 1;
	C->syms[C->helper_sym[h]].idx = idx;
	C->cur = fn;
	return fn;
}

/* write(2, rsi, rdx) */
static void write_stderr(struct x64_ctx *C)
{
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, 2);
	if (C->hm->os == HOST_OS_ANDROID && !C->ir->p->lib)
		x64_em_call_got(C, x64_add_import(C, "gyr_android_trap", NULL));
	else
		x64_em_syscall(C, X64_SYS_WRITE);
}

static void exit_group(struct x64_ctx *C)
{
	x64_em_syscall(C, X64_SYS_EXIT_GROUP);
	x64_emit(C, XM_UD2);
}

static uint32_t ro_text(struct x64_ctx *C, const char *t, uint32_t *len)
{
	*len = (uint32_t)strlen(t);
	return x64_add_rodata(C, t, *len ? *len : 1u, 1u);
}

static void write_text(struct x64_ctx *C, const char *t)
{
	uint32_t len, sym = ro_text(C, t, &len);
	x64_em_lea_sym(C, X64_RSI, sym, 0);
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, len);
	write_stderr(C);
}

/* The low n hex digits of x (rbx or r12-r15, consumed) into [rsp + off,
 * rsp + off + n), the most significant first; rax, rcx, rdx and r11
 * clobbered. */
static void emit_hex(struct x64_ctx *C, uint8_t x, uint32_t off, uint32_t n)
{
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
	x64_em_store(C, 1, x64_mem_sib(X64_RSP, X64_RCX, 1, (int32_t)off - 1), X64_RDX);
	x64_em_shift_ri(C, X64_SH_SHR, X64_SZ64, x, 4);
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ32, X64_RCX, 1);
	x64_em_jcc(C, X64_CC_NE, loop);
}

static void store_byte(struct x64_ctx *C, uint32_t off, char c)
{
	struct x64_mi *m = x64_emit(C, XM_MOV_MI);
	m->sz = X64_SZ8;
	m->mem = AT(X64_RSP, (int32_t)off);
	m->imm = (uint8_t)c;
}

/* ---- __gyr_trap ----------------------------------------------------------- */

static uint32_t trap_table(struct x64_ctx *C)
{
	if (C->trap_tab_sym != UINT32_MAX)
		return C->trap_tab_sym;
	uint8_t buf[TRAP_TAB_MAX];
	uint32_t n = IRT__COUNT + 1u, pos = n * 8u;
	for (uint32_t r = 0; r < n; r++) {
		char msg[64];
		int len = snprintf(msg, sizeof msg, "gyr: trap: %s", ir_trap_name(r < IRT__COUNT ? (int)r : -1));
		assert(len > 0 && pos + (uint32_t)len <= sizeof buf);
		uint32_t ent[2] = {pos, (uint32_t)len};
		for (int k = 0; k < 2; k++)
			for (int b = 0; b < 4; b++)
				buf[r * 8u + (uint32_t)k * 4u + (uint32_t)b] = (uint8_t)(ent[k] >> (8 * b));
		memcpy(buf + pos, msg, (size_t)len);
		pos += (uint32_t)len;
	}
	C->trap_tab_sym = x64_add_rodata(C, buf, pos, 8u);
	return C->trap_tab_sym;
}

/* The end of a trap that wrote its line: a contained thread's ends the
 * thread, the statics (--statics), then exit 128 + reason. */
static void trap_end(struct x64_ctx *C, int reason)
{
	if (C->nthreads) {
		x64_em_mov_ri(C, X64_SZ32, X64_RDI, (uint32_t)reason);
		x64_em_call_sym(C, x64_need_helper(C, X64H_THREAD_TRAPPED));
	}
	if (C->flags & HOST_OPT_STATICS)
		x64_em_call_sym(C, x64_need_helper(C, X64H_STATICS));
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, X64_TRAP_EXIT_BASE + (uint32_t)reason);
	exit_group(C);
}

/* A test image's trap also says "gyr: test trap VV OOOOOOOOOOOOOOOO\n"
 * (docs/tools.md §2.8): the verdict byte and the offset of the trap's
 * call from .text, in hex; r12 holds the return address. */
static void emit_test_trap_line(struct x64_ctx *C)
{
	static const char prefix[] = "gyr: test trap ";
	if (C->test_msg_sym == UINT32_MAX)
		C->test_msg_sym = x64_add_rodata(C, prefix, (uint32_t)(sizeof prefix - 1u), 1u);
	uint32_t text = x64_add_sym(C, X64SYM_MARK, X64M_TEXT);
	x64_em_lea_sym(C, X64_R11, text, 0);
	x64_em_alu_rr(C, X64_ALU_SUB, X64_SZ64, X64_R12, X64_R11);
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_R12, 5);   /* call rel32 */
	x64_em_lea_sym(C, X64_R11, C->bss_test_verdict_sym, 0);
	x64_em_load(C, 1, 0, X64_R13, AT(X64_R11, 0));
	x64_em_lea_sym(C, X64_RSI, C->test_msg_sym, 0);
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, sizeof prefix - 1u);
	write_stderr(C);
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 32);
	emit_hex(C, X64_R13, 0, 2);
	store_byte(C, 2, ' ');
	emit_hex(C, X64_R12, 3, 16);
	store_byte(C, 19, '\n');
	x64_em_mov_rr(C, X64_SZ64, X64_RSI, X64_RSP);
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, 20);
	write_stderr(C);
}

/* The end of the trap's line: " at text+0xOFF\n", OFF the offset of the
 * trap's call from .text in hex without leading zeros, which gyr run turns
 * into the trap's file:line:col (docs/toolchain.md, Trap locations); r12
 * holds the site's address + back (kept): the return address, the call's
 * + 5, for __gyr_trap; the faulting instruction's address for
 * __gyr_sigsegv (back 0). Uses r13 and 32 bytes below rsp. */
static void emit_trap_site(struct x64_ctx *C, int32_t back)
{
	uint32_t text = x64_add_sym(C, X64SYM_MARK, X64M_TEXT);
	uint32_t loop = x64_new_label(C);
	write_text(C, " at text+0x");
	x64_em_lea_sym(C, X64_R11, text, 0);
	x64_em_mov_rr(C, X64_SZ64, X64_R13, X64_R12);
	x64_em_alu_rr(C, X64_ALU_SUB, X64_SZ64, X64_R13, X64_R11);
	if (back)
		x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_R13, back);
	/* the digits backward from [rsp + 31] = '\n', the lowest first */
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 32);
	store_byte(C, 31, '\n');
	x64_em_lea(C, X64_RSI, AT(X64_RSP, 31));
	x64_place_label(C, loop);
	x64_em_mov_rr(C, X64_SZ32, X64_RAX, X64_R13);
	x64_em_alu_ri(C, X64_ALU_AND, X64_SZ32, X64_RAX, 15);
	x64_em_lea(C, X64_RDX, AT(X64_RAX, '0'));
	x64_em_lea(C, X64_R11, AT(X64_RAX, 'a' - 10));
	x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ32, X64_RAX, 10);
	struct x64_mi *m = x64_emit(C, XM_CMOVCC);
	m->cc = X64_CC_AE;
	m->sz = X64_SZ32;
	m->rd = X64_RDX;
	m->rs = X64_R11;
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSI, 1);
	x64_em_store(C, 1, AT(X64_RSI, 0), X64_RDX);
	x64_em_shift_ri(C, X64_SH_SHR, X64_SZ64, X64_R13, 4);
	x64_em_test_rr(C, X64_SZ64, X64_R13, X64_R13);
	x64_em_jcc(C, X64_CC_NE, loop);
	x64_em_lea(C, X64_RDX, AT(X64_RSP, 32));
	x64_em_alu_rr(C, X64_ALU_SUB, X64_SZ64, X64_RDX, X64_RSI);
	write_stderr(C);
}

static void emit_trap_helper(struct x64_ctx *C)
{
	uint32_t tab = trap_table(C);
	struct x64_fn *fn = helper_fn(C, X64H_TRAP, "__gyr_trap");
	/* the site's digits, and the test line's */
	fn->stack_frame = 8u + 32u + ((C->flags & HOST_OPT_TEST) ? 32u : 0u);
	/* it never returns: callee-saved registers hold what it keeps */
	x64_em_mov_rr(C, X64_SZ32, X64_RBX, X64_RDI);
	x64_em_mov_rm(C, X64_SZ64, X64_R12, AT(X64_RSP, 0));
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 8);   /* 16-byte aligned again */
	if (C->nthreads)
		x64_em_call_sym(C, x64_need_helper(C, X64H_THREAD_TRAPPED));
	x64_em_mov_ri(C, X64_SZ32, X64_R11, IRT__COUNT);
	x64_em_mov_rr(C, X64_SZ32, X64_RAX, X64_RBX);
	x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ32, X64_RAX, X64_R11);
	struct x64_mi *m = x64_emit(C, XM_CMOVCC);
	m->cc = X64_CC_AE;
	m->sz = X64_SZ32;
	m->rd = X64_RAX;
	m->rs = X64_R11;
	x64_em_lea_sym(C, X64_R11, tab, 0);
	x64_em_mov_rm(C, X64_SZ32, X64_RSI, x64_mem_sib(X64_R11, X64_RAX, 8, 0));   /* offset */
	x64_em_mov_rm(C, X64_SZ32, X64_RDX, x64_mem_sib(X64_R11, X64_RAX, 8, 4));   /* length */
	x64_em_lea(C, X64_RSI, x64_mem_sib(X64_R11, X64_RSI, 1, 0));
	write_stderr(C);
	emit_trap_site(C, 5);   /* call rel32 */
	if (C->flags & HOST_OPT_TEST)
		emit_test_trap_line(C);
	if (C->flags & HOST_OPT_STATICS)
		x64_em_call_sym(C, x64_need_helper(C, X64H_STATICS));
	if (C->flags & HOST_OPT_PROF)   /* the samples (docs/prof.md §3) */
		x64_em_call_sym(C, x64_need_helper(C, X64H_PROF_DUMP));
	x64_em_lea(C, X64_RDI, AT(X64_RBX, X64_TRAP_EXIT_BASE));
	exit_group(C);
}

/* __gyr_exit: the process ends with status edi as when main returns
 * (a --statics image writes its statics first). */
static void emit_exit_helper(struct x64_ctx *C)
{
	struct x64_fn *fn = helper_fn(C, X64H_EXIT, "__gyr_exit");
	fn->stack_frame = 16u;
	x64_em_mov_rr(C, X64_SZ32, X64_RBX, X64_RDI);
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 8);
	if (C->flags & HOST_OPT_PROF)   /* the samples (docs/prof.md §3) */
		x64_em_call_sym(C, x64_need_helper(C, X64H_PROF_DUMP));
	if (C->flags & HOST_OPT_STATICS)
		x64_em_call_sym(C, x64_need_helper(C, X64H_STATICS));
	x64_em_mov_rr(C, X64_SZ32, X64_RDI, X64_RBX);
	exit_group(C);
}

/* ---- __gyr_statics, __gyr_stacks, __gyr_bench ------------------------------ */

static void save_callee(struct x64_ctx *C, int n)
{
	static const uint8_t r[4] = {X64_RBX, X64_R12, X64_R13, X64_R14};
	x64_em_push(C, X64_RBP);
	x64_em_mov_rr(C, X64_SZ64, X64_RBP, X64_RSP);
	for (int k = 0; k < n; k++)
		x64_em_push(C, r[k]);
}

static void restore_callee(struct x64_ctx *C, int n)
{
	static const uint8_t r[4] = {X64_RBX, X64_R12, X64_R13, X64_R14};
	x64_em_lea(C, X64_RSP, AT(X64_RBP, -8 * n));
	for (int k = n; k-- > 0;)
		x64_em_pop(C, r[k]);
	x64_em_pop(C, X64_RBP);
	x64_emit(C, XM_RET);
}

/* "gyr: statics HEX\n" on fd 2: the bytes of .data and .bss, which gyr
 * run names static by static (docs/host.md §10). */
static void emit_statics_helper(struct x64_ctx *C)
{
	static const char prefix[] = "gyr: statics ";
	uint32_t pre = x64_add_rodata(C, prefix, (uint32_t)(sizeof prefix - 1u), 1u);
	uint32_t lo = x64_add_sym(C, X64SYM_MARK, X64M_RW_START);
	uint32_t hi = x64_add_sym(C, X64SYM_MARK, X64M_RW_END);
	struct x64_fn *fn = helper_fn(C, X64H_STATICS, "__gyr_statics");
	fn->stack_frame = 8u + 32u + 64u;
	uint32_t outer = x64_new_label(C), inner = x64_new_label(C);
	uint32_t flush = x64_new_label(C), done = x64_new_label(C);
	save_callee(C, 3);
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 72);   /* 64 digits a write, aligned */
	x64_em_lea_sym(C, X64_RSI, pre, 0);
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, sizeof prefix - 1u);
	write_stderr(C);
	x64_em_lea_sym(C, X64_RBX, lo, 0);
	x64_em_lea_sym(C, X64_R12, hi, 0);
	x64_place_label(C, outer);
	x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ64, X64_RBX, X64_R12);
	x64_em_jcc(C, X64_CC_AE, done);
	x64_em_mov_ri(C, X64_SZ32, X64_R13, 0);
	x64_place_label(C, inner);
	x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ64, X64_RBX, X64_R12);
	x64_em_jcc(C, X64_CC_AE, flush);
	x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ32, X64_R13, 64);
	x64_em_jcc(C, X64_CC_AE, flush);
	for (int nib = 1; nib >= 0; nib--) {
		x64_em_load(C, 1, 0, X64_RAX, AT(X64_RBX, 0));
		if (nib)
			x64_em_shift_ri(C, X64_SH_SHR, X64_SZ32, X64_RAX, 4);
		x64_em_alu_ri(C, X64_ALU_AND, X64_SZ32, X64_RAX, 15);
		x64_em_lea(C, X64_RDX, AT(X64_RAX, '0'));
		x64_em_lea(C, X64_R11, AT(X64_RAX, 'a' - 10));
		x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ32, X64_RAX, 10);
		struct x64_mi *m = x64_emit(C, XM_CMOVCC);
		m->cc = X64_CC_AE;
		m->sz = X64_SZ32;
		m->rd = X64_RDX;
		m->rs = X64_R11;
		x64_em_store(C, 1, x64_mem_sib(X64_RSP, X64_R13, 1, 0), X64_RDX);
		x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ32, X64_R13, 1);
	}
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_RBX, 1);
	x64_em_jmp(C, inner);
	x64_place_label(C, flush);
	x64_em_mov_rr(C, X64_SZ64, X64_RSI, X64_RSP);
	x64_em_mov_rr(C, X64_SZ64, X64_RDX, X64_R13);
	write_stderr(C);
	x64_em_jmp(C, outer);
	x64_place_label(C, done);
	store_byte(C, 0, '\n');
	x64_em_mov_rr(C, X64_SZ64, X64_RSI, X64_RSP);
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, 1);
	write_stderr(C);
	restore_callee(C, 3);
}

/* Called when main returns in a test image with data stacks (docs/host.md
 * §13.1): "gyr: stacks HHHHHHHHHHHHHHHH …\n", for each stack the bytes of
 * its pages that are resident (mincore). */
static void emit_stacks_helper(struct x64_ctx *C)
{
	static const char prefix[] = "gyr: stacks";
	const struct ds_info *ds = C->ir->p ? C->ir->p->stacks : NULL;
	uint32_t pre = x64_add_rodata(C, prefix, (uint32_t)(sizeof prefix - 1u), 1u);
	if (C->bss_mincore_sym == UINT32_MAX)
		C->bss_mincore_sym = x64_add_bss(C, X64_MINCORE_PAGES, 16u);
	struct x64_fn *fn = helper_fn(C, X64H_STACKS, "__gyr_stacks");
	uint64_t page = page_of(C);
	fn->stack_frame = 8u + 40u + 32u;
	save_callee(C, 4);
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 32);
	x64_em_lea_sym(C, X64_RSI, pre, 0);
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, sizeof prefix - 1u);
	write_stderr(C);
	for (uint32_t k = 0; ds && k < ds->ns && k < C->ir->nds; k++) {
		uint64_t first = ds->s[k].base / page * page;
		uint64_t npages = (ds->s[k].guard_at - first + page - 1) / page;
		uint32_t loop = x64_new_label(C), done = x64_new_label(C), count = x64_new_label(C);
		x64_em_load_sym(C, X64_SZ64, X64_RBX, C->bss_ds_base_sym, 0);
		x64_em_add_imm(C, X64_RBX, X64_RBX, (int64_t)first);   /* the next page */
		x64_em_mov_ri(C, X64_SZ64, X64_R12, (int64_t)npages);   /* pages left */
		x64_em_mov_ri(C, X64_SZ32, X64_R13, 0);                 /* resident */
		x64_place_label(C, loop);
		x64_em_test_rr(C, X64_SZ64, X64_R12, X64_R12);
		x64_em_jcc(C, X64_CC_E, done);
		x64_em_mov_ri(C, X64_SZ32, X64_R14, X64_MINCORE_PAGES);
		x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ64, X64_R12, X64_R14);
		struct x64_mi *m = x64_emit(C, XM_CMOVCC);
		m->cc = X64_CC_B;
		m->sz = X64_SZ64;
		m->rd = X64_R14;
		m->rs = X64_R12;                                      /* pages now */
		x64_em_mov_rr(C, X64_SZ64, X64_RDI, X64_RBX);
		x64_em_mov_rr(C, X64_SZ64, X64_RSI, X64_R14);
		x64_em_shift_ri(C, X64_SH_SHL, X64_SZ64, X64_RSI, (uint8_t)__builtin_ctzll(page));
		x64_em_lea_sym(C, X64_RDX, C->bss_mincore_sym, 0);
		x64_em_syscall(C, X64_SYS_MINCORE);
		x64_em_test_rr(C, X64_SZ64, X64_RAX, X64_RAX);
		x64_em_jcc(C, X64_CC_NE, done);
		x64_em_lea_sym(C, X64_R11, C->bss_mincore_sym, 0);
		x64_em_mov_ri(C, X64_SZ32, X64_RCX, 0);
		x64_place_label(C, count);
		x64_em_load(C, 1, 0, X64_RAX, x64_mem_sib(X64_R11, X64_RCX, 1, 0));
		x64_em_alu_ri(C, X64_ALU_AND, X64_SZ32, X64_RAX, 1);
		x64_em_alu_rr(C, X64_ALU_ADD, X64_SZ64, X64_R13, X64_RAX);
		x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_RCX, 1);
		x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ64, X64_RCX, X64_R14);
		x64_em_jcc(C, X64_CC_B, count);
		x64_em_mov_rr(C, X64_SZ64, X64_RAX, X64_R14);
		x64_em_shift_ri(C, X64_SH_SHL, X64_SZ64, X64_RAX, (uint8_t)__builtin_ctzll(page));
		x64_em_alu_rr(C, X64_ALU_ADD, X64_SZ64, X64_RBX, X64_RAX);
		x64_em_alu_rr(C, X64_ALU_SUB, X64_SZ64, X64_R12, X64_R14);
		x64_em_jmp(C, loop);
		x64_place_label(C, done);
		x64_em_shift_ri(C, X64_SH_SHL, X64_SZ64, X64_R13, (uint8_t)__builtin_ctzll(page));
		store_byte(C, 0, ' ');
		emit_hex(C, X64_R13, 1, 16);
		x64_em_mov_rr(C, X64_SZ64, X64_RSI, X64_RSP);
		x64_em_mov_ri(C, X64_SZ32, X64_RDX, 17);
		write_stderr(C);
	}
	store_byte(C, 0, '\n');
	x64_em_mov_rr(C, X64_SZ64, X64_RSI, X64_RSP);
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, 1);
	write_stderr(C);
	restore_callee(C, 4);
}

/* CLOCK_MONOTONIC in ns into rax (clock_gettime; the bench's counter,
 * HZ 10^9, docs/tools.md §2.9). [rsp, rsp + 16) is the timespec. */
static void emit_counter(struct x64_ctx *C)
{
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, LINUX_CLOCK_MONOTONIC);
	x64_em_mov_rr(C, X64_SZ64, X64_RSI, X64_RSP);
	x64_em_syscall(C, SYS_CLOCK_GETTIME);
	x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RSP, 0));
	struct x64_mi *m = x64_emit(C, XM_IMUL_RRI);
	m->sz = X64_SZ64;
	m->rd = X64_RAX;
	m->rs = X64_RAX;
	m->imm = 1000000000;
	x64_em_alu_rm(C, X64_ALU_ADD, X64_SZ64, X64_RAX, AT(X64_RSP, 8));
}

/* "gyr: bench TTTTTTTTTTTTTTTT FFFFFFFFFFFFFFFF\n": the ticks since the
 * read before main and their frequency, in hex. */
static void emit_bench_helper(struct x64_ctx *C)
{
	static const char prefix[] = "gyr: bench ";
	uint32_t pre = x64_add_rodata(C, prefix, (uint32_t)(sizeof prefix - 1u), 1u);
	struct x64_fn *fn = helper_fn(C, X64H_BENCH, "__gyr_bench");
	fn->stack_frame = 8u + 16u + 48u;
	save_callee(C, 2);
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 48);
	emit_counter(C);
	x64_em_load_sym(C, X64_SZ64, X64_RBX, C->bss_bench_sym, 0);
	x64_em_alu_rr(C, X64_ALU_SUB, X64_SZ64, X64_RAX, X64_RBX);
	x64_em_mov_rr(C, X64_SZ64, X64_RBX, X64_RAX);
	x64_em_mov_ri(C, X64_SZ32, X64_R12, 1000000000);
	x64_em_lea_sym(C, X64_RSI, pre, 0);
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, sizeof prefix - 1u);
	write_stderr(C);
	emit_hex(C, X64_RBX, 0, 16);
	store_byte(C, 16, ' ');
	emit_hex(C, X64_R12, 17, 16);
	store_byte(C, 33, '\n');
	x64_em_mov_rr(C, X64_SZ64, X64_RSI, X64_RSP);
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, 34);
	write_stderr(C);
	restore_callee(C, 2);
}

/* ---- signals (docs/host.md §16) ------------------------------------------------ */

/* __gyr_sigmask(edi): 0 blocks the handled signals and gives 1 when they
 * were blocked already; 1 lets them through. */
static void emit_sigmask_helper(struct x64_ctx *C)
{
	struct x64_fn *fn = helper_fn(C, X64H_SIGMASK, "__gyr_sigmask");
	fn->stack_frame = 8u + 24u;
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 24);
	x64_em_mov_ri(C, X64_SZ64, X64_RAX, (int64_t)C->sigmask);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 0), X64_RAX);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, 0);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 8), X64_RAX);
	/* how: SIG_BLOCK 0, SIG_UNBLOCK 1 (edi as it came) */
	x64_em_mov_rr(C, X64_SZ64, X64_RSI, X64_RSP);
	x64_em_lea(C, X64_RDX, AT(X64_RSP, 8));
	x64_em_mov_ri(C, X64_SZ32, X64_R10, 8);
	x64_em_syscall(C, X64_SYS_RT_SIGPROCMASK);
	x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RSP, 8));
	x64_em_mov_ri(C, X64_SZ64, X64_R11, (int64_t)C->sigmask);
	x64_em_test_rr(C, X64_SZ64, X64_RAX, X64_R11);
	x64_em_setcc(C, X64_CC_NE, X64_RAX);
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_RSP, 24);
	x64_emit(C, XM_RET);
}

/* __gyr_sigreturn: a handler's return (SA_RESTORER), which x86-64's
 * kernel requires: rt_sigreturn. */
static void emit_sigreturn_helper(struct x64_ctx *C)
{
	helper_fn(C, X64H_SIGRETURN, "__gyr_sigreturn");
	x64_em_syscall(C, X64_SYS_RT_SIGRETURN);
	x64_emit(C, XM_UD2);
}

/* [rsp + off] = struct sigaction {handler, flags, restorer, mask} */
static void put_sigaction(struct x64_ctx *C, uint32_t off, uint32_t handler, uint64_t flags, uint64_t mask)
{
	x64_em_lea_sym(C, X64_RAX, handler, 0);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, (int32_t)off), X64_RAX);
	x64_em_mov_ri(C, X64_SZ64, X64_RAX, (int64_t)(flags | LINUX_SA_RESTORER));
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, (int32_t)off + 8), X64_RAX);
	x64_em_lea_sym(C, X64_RAX, x64_need_helper(C, X64H_SIGRETURN), 0);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, (int32_t)off + 16), X64_RAX);
	x64_em_mov_ri(C, X64_SZ64, X64_RAX, (int64_t)mask);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, (int32_t)off + 24), X64_RAX);
}

/* rt_sigaction(sig, [rsp + off], NULL, 8) */
static void sigaction_call(struct x64_ctx *C, uint32_t sig, uint32_t off)
{
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, sig);
	x64_em_lea(C, X64_RSI, AT(X64_RSP, (int32_t)off));
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, 0);
	x64_em_mov_ri(C, X64_SZ32, X64_R10, 8);
	x64_em_syscall(C, X64_SYS_RT_SIGACTION);
}

/* ---- __gyr_cpu (docs/simd.md §9.2) ---------------------------------------------- */

/* eax = the feature bits of docs/simd.md §5.1: sse2 always; aesni from
 * cpuid 1 ecx bit 25 independently of AVX and SSE4.2; sse42 when
 * cpuid 1 gives SSSE3, SSE4.1 and SSE4.2 (ecx bits 9, 19, 20); avx2 when
 * the OS saves the YMM state (ecx bit 27 and xgetbv 0's bits 1 and 2) and
 * cpuid 7 gives AVX2 (ebx bit 5). rbx kept. */
static void emit_cpu_helper(struct x64_ctx *C)
{
	struct x64_fn *fn = helper_fn(C, X64H_CPU, "__gyr_cpu");
	fn->stack_frame = 16u;
	uint8_t b[16];
	uint32_t no_aes = x64_new_label(C), no42 = x64_new_label(C), done = x64_new_label(C);
	x64_em_push(C, X64_RBX);
	x64_em_mov_ri(C, X64_SZ32, X64_R8, 1);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, 1);
	x64_em_mov_ri(C, X64_SZ32, X64_RCX, 0);
	x64_em_raw(C, b, x64_cpuid(b));
	struct x64_mi *aes = x64_emit(C, XM_TEST_RI);
	aes->sz = X64_SZ32;
	aes->rd = X64_RCX;
	aes->imm = 1 << 25;
	x64_em_jcc(C, X64_CC_E, no_aes);
	x64_em_alu_ri(C, X64_ALU_OR, X64_SZ32, X64_R8, 1 << SIMD_F_AESNI);
	x64_place_label(C, no_aes);
	x64_em_mov_rr(C, X64_SZ32, X64_R9, X64_RCX);
	x64_em_mov_rr(C, X64_SZ32, X64_RAX, X64_RCX);
	x64_em_alu_ri(C, X64_ALU_AND, X64_SZ32, X64_RAX, (1 << 9) | (1 << 19) | (1 << 20) | (1 << 23));
	x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ32, X64_RAX, (1 << 9) | (1 << 19) | (1 << 20) | (1 << 23));
	x64_em_jcc(C, X64_CC_NE, no42);
	x64_em_alu_ri(C, X64_ALU_OR, X64_SZ32, X64_R8, 2);
	x64_place_label(C, no42);
	struct x64_mi *t = x64_emit(C, XM_TEST_RI);
	t->sz = X64_SZ32;
	t->rd = X64_R9;
	t->imm = 1 << 27;
	x64_em_jcc(C, X64_CC_E, done);
	x64_em_mov_ri(C, X64_SZ32, X64_RCX, 0);
	x64_em_raw(C, b, x64_xgetbv(b));
	x64_em_alu_ri(C, X64_ALU_AND, X64_SZ32, X64_RAX, 6);
	x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ32, X64_RAX, 6);
	x64_em_jcc(C, X64_CC_NE, done);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, 7);
	x64_em_mov_ri(C, X64_SZ32, X64_RCX, 0);
	x64_em_raw(C, b, x64_cpuid(b));
	t = x64_emit(C, XM_TEST_RI);
	t->sz = X64_SZ32;
	t->rd = X64_RBX;
	t->imm = 1 << 5;
	x64_em_jcc(C, X64_CC_E, done);
	x64_em_alu_ri(C, X64_ALU_OR, X64_SZ32, X64_R8, 4);
	x64_place_label(C, done);
	x64_em_mov_rr(C, X64_SZ32, X64_RAX, X64_R8);
	x64_em_pop(C, X64_RBX);
	x64_emit(C, XM_RET);
}

static void emit_cpu_require(struct x64_ctx *C, uint32_t req)
{
	char msg[256];
	size_t n = (size_t)snprintf(msg, sizeof msg, "gyr: this program needs the CPU feature%s",
				    (req & (req - 1u)) ? "s" : "");
	for (int b = 1; b < SIMD_MAX_FEATURES; b++)
		if (req & (1u << b))
			n += (size_t)snprintf(msg + n, sizeof msg - n, " %s",
					      simd_feature_name(SIMD_ARCH_X86_64, b));
	n += (size_t)snprintf(msg + n, sizeof msg - n, " (cpu.require), which this machine lacks\n");
	uint32_t sym = x64_add_rodata(C, msg, (uint32_t)n, 1u);
	uint32_t ok = x64_new_label(C);
	x64_em_call_sym(C, x64_need_helper(C, X64H_CPU));
	x64_em_alu_ri(C, X64_ALU_AND, X64_SZ32, X64_RAX, (int32_t)req);
	x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ32, X64_RAX, (int32_t)req);
	x64_em_jcc(C, X64_CC_E, ok);
	x64_em_lea_sym(C, X64_RSI, sym, 0);
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, n);
	write_stderr(C);
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, 126);
	exit_group(C);
	x64_place_label(C, ok);
}

/* ---- --check-roots: __gyr_root_check, __gyr_root_where -------------------------- */

uint32_t x64_root_desc(struct x64_ctx *C, span sp, const char *roots)
{
	char site[512];
	const struct source_file *sf = sp.file != UINT32_MAX && sp.file < diag_file_count()
		? diag_file(sp.file) : NULL;
	if (sf) {
		uint32_t line, col;
		diag_line_col(sp.file, sp.start, &line, &col);
		snprintf(site, sizeof site, "%s:%u:%u", sf->name, line, col);
	} else {
		snprintf(site, sizeof site, "?");
	}
	uint32_t sl = (uint32_t)strlen(site), rl = roots ? (uint32_t)strlen(roots) : 0;
	uint8_t *buf = arena_alloc(C->a, 8u + sl + rl);
	for (int b = 0; b < 4; b++) {
		buf[b] = (uint8_t)(sl >> (8 * b));
		buf[4 + b] = (uint8_t)(rl >> (8 * b));
	}
	memcpy(buf + 8, site, sl);
	if (rl)
		memcpy(buf + 8 + sl, roots, rl);
	return x64_add_rodata(C, buf, 8u + sl + rl, 4u);
}

/* where's answer: r11 the text, rax its length, r10 dead; ret */
static void where_answer(struct x64_ctx *C, const char *t, int dead)
{
	uint32_t len, sym = ro_text(C, t, &len);
	x64_em_lea_sym(C, X64_R11, sym, 0);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, len);
	x64_em_mov_ri(C, X64_SZ32, X64_R10, (uint32_t)dead);
	x64_emit(C, XM_RET);
}

/* rd = this thread's block, 0 in main's thread (docs/threads.md §4) */
void x64_emit_tls_base(struct x64_ctx *C, uint8_t rd)
{
	if (x64_win(C)) {   /* a TLS slot of the TEB (docs/windows.md §4.6) */
		x64_win_tls_base(C, rd);
		return;
	}
	/* A static executable owns FS. In a dynamic executable the loader
	 * owns FS and allocates our PT_TLS word immediately below it. */
	uint8_t b[16];
	size_t n = 0;
	b[n++] = 0x64;
	int32_t off = C->pthreads ? X64_TLS_BLOCK : (int32_t)X64_TB_SELF;
	n += x64_mov_rm(b + n, X64_SZ64, rd, x64_mem_disp(X64_NO_REG, off));
	x64_em_raw(C, b, n);
}

/* r8 = cmp r9 against [lo, hi) of base+a, base+b: jumps to next when
 * outside; base in rcx, the bounds through rsi and r10 */
static void range_check(struct x64_ctx *C, uint8_t base, int64_t a, int64_t len, uint32_t next)
{
	x64_em_add_imm(C, X64_RSI, base, a);
	x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ64, X64_R9, X64_RSI);
	x64_em_jcc(C, X64_CC_B, next);
	x64_em_add_imm(C, X64_RSI, X64_RSI, len);
	x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ64, X64_R9, X64_RSI);
	x64_em_jcc(C, X64_CC_AE, next);
}

/* __gyr_root_where (r9 = an address): r10 = 1 when no store may reach it
 * now (a data stack above its top, the stack below sp, a guard), else 0;
 * r11, rax = its name. Clobbers rcx, rsi, r10, r11, rax. */
static void emit_root_where_helper(struct x64_ctx *C)
{
	struct ir_program *ir = C->ir;
	const struct ds_info *ds = ir->p ? ir->p->stacks : NULL;
	helper_fn(C, X64H_ROOT_WHERE, "__gyr_root_where");
	char t[160];
	uint32_t main_part = x64_new_label(C), statics_part = x64_new_label(C);
	if (C->nthreads) {
		x64_emit_tls_base(C, X64_RCX);
		x64_em_test_rr(C, X64_SZ64, X64_RCX, X64_RCX);
		x64_em_jcc(C, X64_CC_E, main_part);
		for (uint32_t pk = 1; pk <= C->nthreads && ds; pk++) {
			if (!ir->tds_region[pk])
				continue;
			uint32_t nextp = x64_new_label(C);
			x64_em_alu_mi(C, X64_ALU_CMP, X64_SZ64, AT(X64_RCX, X64_TB_PROG), (int32_t)pk);
			x64_em_jcc(C, X64_CC_NE, nextp);
			for (uint32_t k = 0; k < IR_MAX_DS && k < ds->ns; k++) {
				const struct ir_static *top = ir->tds_top[pk][k];
				if (!top || top->id >= C->nstatic_ids || C->tls_off_of_id[top->id] == UINT32_MAX)
					continue;
				uint32_t next = x64_new_label(C), dead = x64_new_label(C);
				x64_em_mov_rm(C, X64_SZ64, X64_R11, AT(X64_RCX, X64_TB_DS));
				x64_em_test_rr(C, X64_SZ64, X64_R11, X64_R11);
				x64_em_jcc(C, X64_CC_E, nextp);
				range_check(C, X64_R11, (int64_t)ds->s[k].base, (int64_t)ds->s[k].share, next);
				x64_em_mov_rm(C, X64_SZ64, X64_RSI, AT(X64_RCX, (int32_t)C->tls_off_of_id[top->id]));
				x64_em_alu_rr(C, X64_ALU_ADD, X64_SZ64, X64_RSI, X64_R11);
				x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ64, X64_R9, X64_RSI);
				x64_em_jcc(C, X64_CC_AE, dead);
				snprintf(t, sizeof t, "data stack %u of the thread", k);
				where_answer(C, t, 0);
				x64_place_label(C, dead);
				snprintf(t, sizeof t, "data stack %u of the thread above its top (freed or not yet pushed)", k);
				where_answer(C, t, 1);
				x64_place_label(C, next);
			}
			x64_place_label(C, nextp);
		}
		uint32_t next = x64_new_label(C), guard = x64_new_label(C), below = x64_new_label(C);
		x64_em_alu_rm(C, X64_ALU_CMP, X64_SZ64, X64_R9, AT(X64_RCX, X64_TB_GUARD));
		x64_em_jcc(C, X64_CC_B, next);
		x64_em_alu_rm(C, X64_ALU_CMP, X64_SZ64, X64_R9, AT(X64_RCX, X64_TB_TOP));
		x64_em_jcc(C, X64_CC_AE, next);
		x64_em_alu_rm(C, X64_ALU_CMP, X64_SZ64, X64_R9, AT(X64_RCX, X64_TB_LOW));
		x64_em_jcc(C, X64_CC_B, guard);
		x64_em_lea(C, X64_RSI, AT(X64_RSP, 16));
		x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ64, X64_R9, X64_RSI);
		x64_em_jcc(C, X64_CC_B, below);
		where_answer(C, "the thread's stack (a live frame)", 0);
		x64_place_label(C, below);
		where_answer(C, "the thread's stack below sp (a frame that returned)", 1);
		x64_place_label(C, guard);
		where_answer(C, "the thread's stack's guard page", 1);
		x64_place_label(C, next);
		x64_em_jmp(C, statics_part);
	}
	x64_place_label(C, main_part);
	if (C->bss_ds_base_sym != UINT32_MAX && ds) {
		x64_em_load_sym(C, X64_SZ64, X64_RCX, C->bss_ds_base_sym, 0);
		for (uint32_t k = 0; k < ir->nds && k < ds->ns; k++) {
			if (!ir->ds_top[k] || ir->ds_top[k]->id >= C->nstatic_ids ||
			    C->static_of_id[ir->ds_top[k]->id] == UINT32_MAX)
				continue;
			uint32_t next = x64_new_label(C), dead = x64_new_label(C);
			range_check(C, X64_RCX, (int64_t)ds->s[k].base, (int64_t)ds->s[k].share, next);
			x64_em_load_sym(C, X64_SZ64, X64_RSI, C->static_sym[C->static_of_id[ir->ds_top[k]->id]], 0);
			x64_em_alu_rr(C, X64_ALU_ADD, X64_SZ64, X64_RSI, X64_RCX);
			x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ64, X64_R9, X64_RSI);
			x64_em_jcc(C, X64_CC_AE, dead);
			snprintf(t, sizeof t, "data stack %u", k);
			where_answer(C, t, 0);
			x64_place_label(C, dead);
			snprintf(t, sizeof t, "data stack %u above its top (freed or not yet pushed)", k);
			where_answer(C, t, 1);
			x64_place_label(C, next);
		}
	}
	if (C->bss_stack_sym != UINT32_MAX) {
		uint32_t next = x64_new_label(C), guard = x64_new_label(C), below = x64_new_label(C);
		x64_em_lea_sym(C, X64_RCX, C->bss_stack_sym, 0);
		x64_em_mov_rm(C, X64_SZ64, X64_RSI, AT(X64_RCX, 0));
		x64_em_test_rr(C, X64_SZ64, X64_RSI, X64_RSI);
		x64_em_jcc(C, X64_CC_E, next);
		x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ64, X64_R9, X64_RSI);
		x64_em_jcc(C, X64_CC_B, next);
		x64_em_alu_rm(C, X64_ALU_CMP, X64_SZ64, X64_R9, AT(X64_RCX, 16));
		x64_em_jcc(C, X64_CC_AE, next);
		x64_em_alu_rm(C, X64_ALU_CMP, X64_SZ64, X64_R9, AT(X64_RCX, 8));
		x64_em_jcc(C, X64_CC_B, guard);
		x64_em_lea(C, X64_RSI, AT(X64_RSP, 16));   /* the store's sp: two returns above */
		x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ64, X64_R9, X64_RSI);
		x64_em_jcc(C, X64_CC_B, below);
		where_answer(C, "the stack (a live frame)", 0);
		x64_place_label(C, below);
		where_answer(C, "the stack below sp (a frame that returned)", 1);
		x64_place_label(C, guard);
		where_answer(C, "the main stack's guard page", 1);
		x64_place_label(C, next);
	}
	x64_place_label(C, statics_part);
	for (uint32_t i = 0; i < C->nstatics; i++) {
		const struct x64_static *st = &C->statics[i];
		if (st->sect == HOST_SECT_RODATA || !st->size)
			continue;
		uint32_t next = x64_new_label(C);
		x64_em_lea_sym(C, X64_RCX, C->static_sym[i], 0);
		range_check(C, X64_RCX, 0, st->size, next);
		snprintf(t, sizeof t, "static '%s'", st->name);
		where_answer(C, t, 0);
		x64_place_label(C, next);
	}
	where_answer(C, "memory outside the program's statics and stacks", 0);
}

/* __gyr_root_check: rdi the address of a store, rsi its bytes, rdx the
 * place's descriptor, rcx the extents (0-4) at the caller's [rsp], [lo,
 * hi) each. The bytes must lie in one, and neither the first nor the last
 * may be memory no store may reach now; else the trap's line and exit
 * 128 + bounds. */
static void emit_root_check_helper(struct x64_ctx *C)
{
	uint32_t where = x64_need_helper(C, X64H_ROOT_WHERE);
	struct x64_fn *fn = helper_fn(C, X64H_ROOT_CHECK, "__gyr_root_check");
	fn->stack_frame = 8u + 8u;
	uint32_t live = x64_new_label(C), outside = x64_new_label(C), report = x64_new_label(C);
	uint32_t noroots = x64_new_label(C), in_msg = x64_new_label(C), msg = x64_new_label(C);
	x64_em_lea(C, X64_R8, x64_mem_sib(X64_RDI, X64_RSI, 1, 0));   /* end */
	x64_em_test_rr(C, X64_SZ32, X64_RCX, X64_RCX);
	x64_em_jcc(C, X64_CC_E, live);
	for (int k = 0; k < 4; k++) {
		uint32_t next = x64_new_label(C);
		if (k) {
			x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ32, X64_RCX, k + 1);
			x64_em_jcc(C, X64_CC_B, outside);
		}
		x64_em_alu_rm(C, X64_ALU_CMP, X64_SZ64, X64_RDI, AT(X64_RSP, 8 + 16 * k));
		x64_em_jcc(C, X64_CC_B, next);
		x64_em_alu_rm(C, X64_ALU_CMP, X64_SZ64, X64_R8, AT(X64_RSP, 16 + 16 * k));
		x64_em_jcc(C, X64_CC_BE, live);
		x64_place_label(C, next);
	}
	x64_place_label(C, outside);
	x64_em_mov_rr(C, X64_SZ64, X64_R9, X64_RDI);
	x64_em_call_sym(C, where);
	x64_em_mov_ri(C, X64_SZ32, X64_R10, 2);
	x64_em_jmp(C, report);
	x64_place_label(C, live);
	x64_em_mov_rr(C, X64_SZ64, X64_R9, X64_RDI);
	x64_em_call_sym(C, where);
	x64_em_test_rr(C, X64_SZ32, X64_R10, X64_R10);
	x64_em_jcc(C, X64_CC_NE, report);
	x64_em_lea(C, X64_R9, AT(X64_R8, -1));
	x64_em_call_sym(C, where);
	x64_em_test_rr(C, X64_SZ32, X64_R10, X64_R10);
	x64_em_jcc(C, X64_CC_NE, report);
	x64_emit(C, XM_RET);

	/* "gyr: trap: root: store at SITE[ through a reference rooted at
	 * ROOTS] lands (in|outside that root, in) WHAT\n"; it never returns */
	x64_place_label(C, report);
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 8);
	x64_em_mov_rr(C, X64_SZ64, X64_RBX, X64_R10);
	x64_em_mov_rr(C, X64_SZ64, X64_R12, X64_R11);
	x64_em_mov_rr(C, X64_SZ64, X64_R13, X64_RAX);
	x64_em_mov_rr(C, X64_SZ64, X64_R14, X64_RDX);
	write_text(C, "gyr: trap: root: store at ");
	x64_em_mov_rm(C, X64_SZ32, X64_R15, AT(X64_R14, 0));
	x64_em_lea(C, X64_RSI, AT(X64_R14, 8));
	x64_em_mov_rr(C, X64_SZ64, X64_RDX, X64_R15);
	write_stderr(C);
	x64_em_mov_rm(C, X64_SZ32, X64_RAX, AT(X64_R14, 4));
	x64_em_test_rr(C, X64_SZ32, X64_RAX, X64_RAX);
	x64_em_jcc(C, X64_CC_E, noroots);
	write_text(C, " through a reference rooted at ");
	x64_em_lea(C, X64_RSI, x64_mem_sib(X64_R14, X64_R15, 1, 8));
	x64_em_mov_rm(C, X64_SZ32, X64_RDX, AT(X64_R14, 4));
	write_stderr(C);
	x64_place_label(C, noroots);
	x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ32, X64_RBX, 2);
	x64_em_jcc(C, X64_CC_NE, in_msg);
	write_text(C, " lands outside that root, in ");
	x64_em_jmp(C, msg);
	x64_place_label(C, in_msg);
	write_text(C, " lands in ");
	x64_place_label(C, msg);
	x64_em_mov_rr(C, X64_SZ64, X64_RSI, X64_R12);
	x64_em_mov_rr(C, X64_SZ64, X64_RDX, X64_R13);
	write_stderr(C);
	write_text(C, "\n");
	trap_end(C, IRT_BOUNDS);
}

/* ---- __gyr_sigsegv ---------------------------------------------------------------- */

/* rsi, rdx = the text t (without its '\n'), then on to the guard trap's
 * line end at trap */
static void guard_text(struct x64_ctx *C, const char *t, uint32_t trap)
{
	uint32_t len, sym = ro_text(C, t, &len);
	x64_em_lea_sym(C, X64_RSI, sym, 0);
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, len);
	x64_em_jmp(C, trap);
}

/* The SIGSEGV/SIGBUS handler: a fault in a guard page is the trap of
 * reason stack naming the stack, its line ended " at text+0xOFF", OFF the
 * faulting instruction's offset from .text, which gyr run names by the
 * line table (docs/toolchain.md, Trap locations), or "… in code outside
 * the image" for a fault in C or a DLL; any other fault puts the
 * default action back and returns, so the instruction faults again and the
 * process ends by the signal. rsi = the siginfo (si_addr at 16), rdx the
 * ucontext (uc_mcontext.gregs[REG_RIP] at 168).
 *
 * On Windows (docs/windows.md §4.3) the same code is the vectored
 * exception handler, a Win64 callback (rcx the EXCEPTION_POINTERS; the
 * faulting instruction, the record's ExceptionAddress): an access
 * violation's address (ExceptionInformation[1]) is looked up as
 * si_addr is, a stack overflow (the OS's guard page of a thread's stack,
 * or of main's in a --check-roots image) names that stack, and anything
 * else is EXCEPTION_CONTINUE_SEARCH, so that the frames' handlers and at
 * the end the unhandled-exception filter (__gyr_fault) see it. */
#define WIN_AV        0xC0000005u   /* STATUS_ACCESS_VIOLATION */
#define WIN_OVERFLOW  0xC00000FDu   /* STATUS_STACK_OVERFLOW */
static void emit_sigsegv_helper(struct x64_ctx *C)
{
	struct ir_program *ir = C->ir;
	const struct ds_info *ds = ir->p ? ir->p->stacks : NULL;
	int win = x64_win(C);
	struct x64_fn *fn = helper_fn(C, X64H_SIGSEGV, win ? "__gyr_veh" : "__gyr_sigsegv");
	fn->stack_frame = (win ? 8u + 32u + 48u : 8u + 40u) + 32u;   /* and the site's digits */
	char t[160];
	uint32_t main_part = x64_new_label(C), dflt = x64_new_label(C), trap = x64_new_label(C);
	/* r8 = the faulting instruction's address, kept to trap */
	if (win) {
		uint32_t go = x64_new_label(C);
		x64_em_push(C, X64_RBP);
		x64_em_mov_rr(C, X64_SZ64, X64_RBP, X64_RSP);
		x64_em_push(C, X64_RBX);
		x64_em_push(C, X64_RSI);
		x64_em_push(C, X64_RDI);
		x64_em_alu_ri(C, X64_ALU_AND, X64_SZ64, X64_RSP, -16);
		x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 32);
		x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RCX, 0));    /* ExceptionRecord */
		x64_em_mov_rm(C, X64_SZ32, X64_RBX, AT(X64_RAX, 0));    /* ExceptionCode */
		x64_em_mov_rm(C, X64_SZ64, X64_R9, AT(X64_RAX, 0x28));  /* ExceptionInformation[1] */
		x64_em_mov_rm(C, X64_SZ64, X64_R8, AT(X64_RAX, 0x10));  /* ExceptionAddress */
		x64_em_mov_ri(C, X64_SZ32, X64_RAX, WIN_AV);
		x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ32, X64_RBX, X64_RAX);
		x64_em_jcc(C, X64_CC_E, go);
		x64_em_mov_ri(C, X64_SZ32, X64_RAX, WIN_OVERFLOW);
		x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ32, X64_RBX, X64_RAX);
		x64_em_jcc(C, X64_CC_NE, dflt);
		x64_place_label(C, go);
	} else {
		x64_em_mov_rr(C, X64_SZ32, X64_RBX, X64_RDI);           /* the signal */
		x64_em_mov_rm(C, X64_SZ64, X64_R9, AT(X64_RSI, 16));    /* si_addr */
		x64_em_mov_rm(C, X64_SZ64, X64_R8, AT(X64_RDX, 168));   /* REG_RIP */
		x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 40);   /* aligned; a sigaction at [rsp + 8] */
	}
	if (C->nthreads) {
		uint64_t tguard = x64_align_up64(X64_STACK_GUARD, page_of(C));
		uint32_t not_stack = x64_new_label(C);
		x64_emit_tls_base(C, X64_RCX);
		x64_em_test_rr(C, X64_SZ64, X64_RCX, X64_RCX);
		x64_em_jcc(C, X64_CC_E, main_part);
		if (win) {   /* the OS's guard of the thread's stack */
			x64_em_mov_ri(C, X64_SZ32, X64_RAX, WIN_OVERFLOW);
			x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ32, X64_RBX, X64_RAX);
			x64_em_jcc(C, X64_CC_NE, not_stack);
		} else {
			x64_em_mov_rm(C, X64_SZ64, X64_RSI, AT(X64_RCX, X64_TB_GUARD));
			x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ64, X64_R9, X64_RSI);
			x64_em_jcc(C, X64_CC_B, not_stack);
			x64_em_add_imm(C, X64_RSI, X64_RSI, (int64_t)tguard);
			x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ64, X64_R9, X64_RSI);
			x64_em_jcc(C, X64_CC_AE, not_stack);
		}
		for (uint32_t pk = 1; pk <= C->nthreads; pk++) {
			uint32_t nk = x64_new_label(C);
			x64_em_alu_mi(C, X64_ALU_CMP, X64_SZ64, AT(X64_RCX, X64_TB_PROG), (int32_t)pk);
			x64_em_jcc(C, X64_CC_NE, nk);
			snprintf(t, sizeof t, "gyr: trap: stack: the stack of thread %s ran into its guard page",
				 C->img->threads[pk - 1].name ? C->img->threads[pk - 1].name : "?");
			guard_text(C, t, trap);
			x64_place_label(C, nk);
		}
		guard_text(C, "gyr: trap: stack: a thread's stack ran into its guard page", trap);
		x64_place_label(C, not_stack);
		if (ds && ds->guard) {
			x64_em_mov_rm(C, X64_SZ64, X64_R11, AT(X64_RCX, X64_TB_DS));
			x64_em_test_rr(C, X64_SZ64, X64_R11, X64_R11);
			x64_em_jcc(C, X64_CC_E, dflt);
			for (uint32_t k = 0; k < ds->ns; k++) {
				uint32_t next = x64_new_label(C);
				range_check(C, X64_R11, (int64_t)ds->s[k].guard_at, ds->guard, next);
				snprintf(t, sizeof t, "gyr: trap: stack: data stack %u of a thread ran into its guard page", k);
				guard_text(C, t, trap);
				x64_place_label(C, next);
			}
		}
		x64_em_jmp(C, dflt);
	}
	x64_place_label(C, main_part);
	if (C->bss_stack_sym != UINT32_MAX && win) {   /* main's stack is the OS's */
		uint32_t next = x64_new_label(C);
		x64_em_mov_ri(C, X64_SZ32, X64_RAX, WIN_OVERFLOW);
		x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ32, X64_RBX, X64_RAX);
		x64_em_jcc(C, X64_CC_NE, next);
		guard_text(C, "gyr: trap: stack: the main stack ran into its guard page", trap);
		x64_place_label(C, next);
	} else if (C->bss_stack_sym != UINT32_MAX) {
		uint32_t next = x64_new_label(C);
		x64_em_lea_sym(C, X64_RCX, C->bss_stack_sym, 0);
		x64_em_mov_rm(C, X64_SZ64, X64_RSI, AT(X64_RCX, 0));
		x64_em_test_rr(C, X64_SZ64, X64_RSI, X64_RSI);
		x64_em_jcc(C, X64_CC_E, next);
		x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ64, X64_R9, X64_RSI);
		x64_em_jcc(C, X64_CC_B, next);
		x64_em_alu_rm(C, X64_ALU_CMP, X64_SZ64, X64_R9, AT(X64_RCX, 8));
		x64_em_jcc(C, X64_CC_AE, next);
		guard_text(C, "gyr: trap: stack: the main stack ran into its guard page", trap);
		x64_place_label(C, next);
	}
	if (C->bss_ds_base_sym != UINT32_MAX && ds && ds->guard) {
		uint32_t none = x64_new_label(C);
		x64_em_load_sym(C, X64_SZ64, X64_R11, C->bss_ds_base_sym, 0);
		x64_em_test_rr(C, X64_SZ64, X64_R11, X64_R11);
		x64_em_jcc(C, X64_CC_E, none);
		for (uint32_t k = 0; k < ds->ns; k++) {
			uint32_t next = x64_new_label(C);
			range_check(C, X64_R11, (int64_t)ds->s[k].guard_at, ds->guard, next);
			snprintf(t, sizeof t, "gyr: trap: stack: data stack %u ran into its guard page", k);
			guard_text(C, t, trap);
			x64_place_label(C, next);
		}
		x64_place_label(C, none);
	}
	x64_place_label(C, dflt);
	if (win) {   /* EXCEPTION_CONTINUE_SEARCH */
		x64_em_mov_ri(C, X64_SZ32, X64_RAX, 0);
		x64_em_lea(C, X64_RSP, AT(X64_RBP, -24));
		x64_em_pop(C, X64_RDI);
		x64_em_pop(C, X64_RSI);
		x64_em_pop(C, X64_RBX);
		x64_em_pop(C, X64_RBP);
		x64_emit(C, XM_RET);
	} else {
		/* rt_sigaction(sig, {SIG_DFL}, NULL, 8), then back into the fault */
		x64_em_mov_ri(C, X64_SZ32, X64_RAX, 0);
		for (int k = 0; k < 4; k++)
			x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 8 + 8 * k), X64_RAX);
		x64_em_mov_rr(C, X64_SZ32, X64_RDI, X64_RBX);
		x64_em_lea(C, X64_RSI, AT(X64_RSP, 8));
		x64_em_mov_ri(C, X64_SZ32, X64_RDX, 0);
		x64_em_mov_ri(C, X64_SZ32, X64_R10, 8);
		x64_em_syscall(C, X64_SYS_RT_SIGACTION);
		x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_RSP, 40);
		x64_emit(C, XM_RET);
	}
	/* the guard's trap: the line rsi, rdx began, its site, the end; r12
	 * (it never returns) keeps the address across the writes */
	x64_place_label(C, trap);
	x64_em_mov_rr(C, X64_SZ64, X64_R12, X64_R8);
	write_stderr(C);
	uint32_t end = x64_new_label(C);
	if (win || C->nimports) {   /* a fault in a DLL's or C's code, outside .text: no offset */
		uint32_t in = x64_new_label(C), out = x64_new_label(C);
		x64_em_lea_sym(C, X64_R11, x64_add_sym(C, X64SYM_MARK, X64M_TEXT), 0);
		x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ64, X64_R12, X64_R11);
		x64_em_jcc(C, X64_CC_B, out);
		x64_em_lea_sym(C, X64_R11, x64_add_sym(C, X64SYM_MARK, X64M_RW_START), 0);
		x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ64, X64_R12, X64_R11);
		x64_em_jcc(C, X64_CC_B, in);
		x64_place_label(C, out);
		write_text(C, " in code outside the image\n");
		x64_em_jmp(C, end);
		x64_place_label(C, in);
	}
	emit_trap_site(C, 0);
	x64_place_label(C, end);
	trap_end(C, IRT_STACK);
}

/* ---- the helpers ------------------------------------------------------------------ */

void x64_emit_helpers(struct x64_ctx *C)
{
	uint8_t done[X64H__COUNT];
	memset(done, 0, sizeof done);
	for (;;) {
		int any = 0;
		for (int h = 0; h < X64H__COUNT; h++) {
			if (!C->helper_used[h] || done[h])
				continue;
			done[h] = 1;
			any = 1;
			switch ((enum x64_helper)h) {
			case X64H_TRAP: emit_trap_helper(C); break;
			case X64H_ROOT_CHECK: emit_root_check_helper(C); break;
			case X64H_ROOT_WHERE: emit_root_where_helper(C); break;
			case X64H_SIGSEGV: emit_sigsegv_helper(C); break;
			case X64H_STATICS: emit_statics_helper(C); break;
			case X64H_EXIT: emit_exit_helper(C); break;
			case X64H_BENCH: emit_bench_helper(C); break;
			case X64H_STACKS: emit_stacks_helper(C); break;
			case X64H_LIB_START:   /* docs/export.md §11.3 */
				helper_fn(C, X64H_LIB_START, "__gyr_lib_start");
				emit_ds_map(C);
				x64_emit(C, XM_RET);
				break;
			case X64H_SIGMASK:
				if (x64_win(C))
					x64_win_sigmask_helper(C);
				else
					emit_sigmask_helper(C);
				break;
			case X64H_SIGRETURN: emit_sigreturn_helper(C); break;
			case X64H_CPU: emit_cpu_helper(C); break;
			case X64H_THREAD_SPAWN:
			case X64H_THREAD_ENTRY:
			case X64H_THREAD_EXIT:
			case X64H_THREAD_TRAPPED:
			case X64H_THREAD_REAP:
				if (x64_win(C) && h != X64H_THREAD_TRAPPED)   /* CreateThread (docs/windows.md §4.6) */
					x64_win_thread_helpers(C, (enum x64_helper)h);
				else
					x64_emit_thread_helpers(C, (enum x64_helper)h);
				break;
			case X64H_W_WRITE: case X64H_W_EXIT: case X64H_W_EXIT_THREAD: case X64H_W_MMAP:
			case X64H_W_DS_RESERVE: case X64H_W_DS_GROW:
			case X64H_W_MPROTECT: case X64H_W_MUNMAP: case X64H_W_RESIDENT: case X64H_W_CLOCK:
			case X64H_W_FAULT: case X64H_W_CTRL:
				x64_win_helper(C, (enum x64_helper)h);
				break;
			case X64H_PROF_START: case X64H_PROF_SIG: case X64H_PROF_DUMP:
			case X64H_PROF_THREAD: case X64H_PROF_TERM: case X64H_PROF_PUT:
			case X64H_PROF_TEXT:
				x64_prof_helper(C, (enum x64_helper)h);   /* docs/prof.md §2 */
				break;
			case X64H__COUNT: break;
			}
		}
		if (!any)
			break;
	}
}

/* ---- _start ------------------------------------------------------------------------- */

/* rax = mmap(NULL, rsi, read and write, private and anonymous [, noreserve],
 * -1, 0); a failure is the trap of reason stack. */
static void emit_mmap_rsi(struct x64_ctx *C, int noreserve)
{
	uint32_t ok = x64_new_label(C);
	if (noreserve && x64_win(C)) {
		x64_em_call_sym(C, x64_need_helper(C, X64H_W_DS_RESERVE));
	} else {
		x64_em_mov_ri(C, X64_SZ32, X64_RDI, 0);
		x64_em_mov_ri(C, X64_SZ32, X64_RDX, LINUX_PROT_RW);
		x64_em_mov_ri(C, X64_SZ32, X64_R10, LINUX_MAP_PRIV_ANON | (noreserve ? LINUX_MAP_NORESERVE : 0u));
		x64_em_mov_ri(C, X64_SZ64, X64_R8, -1);
		x64_em_mov_ri(C, X64_SZ32, X64_R9, 0);
		x64_em_syscall(C, X64_SYS_MMAP);
	}
	x64_em_test_rr(C, X64_SZ64, X64_RAX, X64_RAX);
	x64_em_jcc(C, X64_CC_NS, ok);
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, IRT_STACK);
	x64_em_call_sym(C, x64_need_helper(C, X64H_TRAP));
	x64_place_label(C, ok);
}

/* The data stacks' reservations (docs/host.md §13.1): one mapping
 * (MAP_NORESERVE), its base and size in __gyr_ds, a guard above each
 * stack. */
static void emit_ds_map(struct x64_ctx *C)
{
	const struct ds_info *ds = C->ir->p ? C->ir->p->stacks : NULL;
	uint64_t page = page_of(C), len = ds ? ds->region : 0;
	len = x64_align_up64(len ? len : 1u, page);
	C->img->ds_region = len;
	C->img->ds_guard = ds && ds->guard ? ds->guard : 0;
	C->img->ds_guards = ds && ds->guard ? ds->ns : 0;
	x64_em_mov_ri(C, X64_SZ64, X64_RSI, (int64_t)len);
	emit_mmap_rsi(C, 1);
	x64_em_store_sym(C, X64_SZ64, C->bss_ds_base_sym, 0, X64_RAX);
	x64_em_mov_ri(C, X64_SZ64, X64_RAX, (int64_t)len);
	x64_em_store_sym(C, X64_SZ64, C->bss_ds_base_sym, 8, X64_RAX);
	if (x64_win(C))
		return;   /* the guards stay reserved throughout */
	for (uint32_t k = 0; ds && ds->guard && k < ds->ns; k++) {
		x64_em_load_sym(C, X64_SZ64, X64_RDI, C->bss_ds_base_sym, 0);
		x64_em_add_imm(C, X64_RDI, X64_RDI, (int64_t)ds->s[k].guard_at);
		x64_em_mov_ri(C, X64_SZ64, X64_RSI, ds->guard);
		x64_em_mov_ri(C, X64_SZ32, X64_RDX, 0);
		x64_em_syscall(C, X64_SYS_MPROTECT);
	}
}

/* --check-roots (docs/host.md §13.2): main's own stack: its mapping length
 * and its top's offset from the words x64_finish_stack patches;
 * __gyr_stack = {guard, its lowest byte, its top}; the guard PROT_NONE;
 * rsp = the new top (_start never returns, so the old one is not kept). */
static void emit_main_stack(struct x64_ctx *C)
{
	uint8_t zero[16] = {0};
	C->stack_need_sym = x64_add_rodata(C, zero, sizeof zero, 8u);
	if (C->bss_stack_sym == UINT32_MAX)
		C->bss_stack_sym = x64_add_bss(C, 24u, 8u);
	uint64_t guard = x64_align_up64(X64_STACK_GUARD, page_of(C));
	x64_em_load_sym(C, X64_SZ64, X64_RSI, C->stack_need_sym, 0);
	emit_mmap_rsi(C, 0);
	x64_em_store_sym(C, X64_SZ64, C->bss_stack_sym, 0, X64_RAX);
	x64_em_add_imm(C, X64_RCX, X64_RAX, (int64_t)guard);
	x64_em_store_sym(C, X64_SZ64, C->bss_stack_sym, 8, X64_RCX);
	x64_em_load_sym(C, X64_SZ64, X64_RCX, C->stack_need_sym, 8);
	x64_em_alu_rr(C, X64_ALU_ADD, X64_SZ64, X64_RCX, X64_RAX);
	x64_em_store_sym(C, X64_SZ64, C->bss_stack_sym, 16, X64_RCX);
	x64_em_mov_rr(C, X64_SZ64, X64_RDI, X64_RAX);
	x64_em_mov_ri(C, X64_SZ64, X64_RSI, (int64_t)guard);
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, 0);
	x64_em_syscall(C, X64_SYS_MPROTECT);
	x64_em_load_sym(C, X64_SZ64, X64_RSP, C->bss_stack_sym, 16);
}

/* sigaltstack and the SIGSEGV/SIGBUS handler (docs/host.md §13.1) */
static void emit_guard_handler(struct x64_ctx *C)
{
	uint32_t handler = x64_need_helper(C, X64H_SIGSEGV);
	if (C->bss_altstack_sym == UINT32_MAX)
		C->bss_altstack_sym = x64_add_bss(C, X64_ALTSTACK_SIZE, 16u);
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 64);
	/* stack_t: ss_sp, ss_flags, ss_size */
	x64_em_lea_sym(C, X64_RAX, C->bss_altstack_sym, 0);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 0), X64_RAX);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, 0);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 8), X64_RAX);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, X64_ALTSTACK_SIZE);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 16), X64_RAX);
	x64_em_mov_rr(C, X64_SZ64, X64_RDI, X64_RSP);
	x64_em_mov_ri(C, X64_SZ32, X64_RSI, 0);
	x64_em_syscall(C, X64_SYS_SIGALTSTACK);
	put_sigaction(C, 32, handler, LINUX_SA_ONSTACK | LINUX_SA_SIGINFO, 0);
	sigaction_call(C, LINUX_SIGSEGV, 32);
	sigaction_call(C, LINUX_SIGBUS, 32);
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_RSP, 64);
}

/* each #[isr(SIG)] fn as SIG's handler (docs/host.md §16), the handled
 * signals blocked while one runs */
static void emit_signal_handlers(struct x64_ctx *C)
{
	if (!C->sigmask)
		return;
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 32);
	for (uint32_t k = 0; k < C->ir->nvectors; k++) {
		const struct ir_vector *v = &C->ir->vectors[k];
		if (!v->fn || v->number <= 0 || v->number > 64 || v->fn->mark >= C->ir->nfuncs ||
		    C->fn_sym[v->fn->mark] == UINT32_MAX)
			continue;
		put_sigaction(C, 0, C->fn_sym[v->fn->mark], 0, C->sigmask);
		sigaction_call(C, (uint32_t)v->number, 0);
	}
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_RSP, 32);
	if (C->handled_sym != UINT32_MAX) {
		x64_em_mov_ri(C, X64_SZ64, X64_RAX, (int64_t)C->sigmask);
		x64_em_store_sym(C, X64_SZ64, C->handled_sym, 0, X64_RAX);
	}
}

static int main_returns_int(const struct x64_ctx *C)
{
	if (C->main_sym == UINT32_MAX)
		return 0;
	const struct x64_sym *s = &C->syms[C->main_sym];
	if (s->kind != X64SYM_FUNC || s->idx >= C->nfns)
		return 0;
	const struct ir_func *f = C->fns[s->idx].ir;
	if (!f || f->sret || !f->ret)
		return 0;
	const struct type *t = f->ret->kind == TY_BITS ? f->ret->a : f->ret;
	return t && (t->kind == TY_INT || t->kind == TY_BOOL);
}

void x64_emit_start(struct x64_ctx *C)
{
	int test = (C->flags & HOST_OPT_TEST) != 0;
	int ds = C->ir->nds > 0 && C->bss_ds_base_sym != UINT32_MAX;
	if (test) {
		if (C->bss_test_case_sym == UINT32_MAX)
			C->bss_test_case_sym = x64_add_bss(C, 8u, 8u);
		if (C->bss_test_verdict_sym == UINT32_MAX)
			C->bss_test_verdict_sym = x64_add_bss(C, 8u, 8u);
	}
	if (C->check_roots && C->bss_stack_sym == UINT32_MAX)
		C->bss_stack_sym = x64_add_bss(C, 24u, 8u);
	C->cur = &C->fns[C->start_fn_idx];
	int win = x64_win(C);
	if (win)   /* the PE entry (docs/windows.md §4.2) */
		x64_win_start_entry(C);

	/* the ELF entry: [rsp] = argc, argv after it, envp after argv's NULL;
	 * rsp is 16-byte aligned, the outermost frame has rbp = 0 (Windows:
	 * os.env reads the command line itself, docs/windows.md §5.6) */
	x64_em_mov_ri(C, X64_SZ32, X64_RBP, 0);
	if (C->args_sym != UINT32_MAX && !win) {
		x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RSP, 0));
		x64_em_store_sym(C, X64_SZ64, C->args_sym, 0, X64_RAX);
		x64_em_lea(C, X64_RCX, AT(X64_RSP, 8));
		x64_em_store_sym(C, X64_SZ64, C->args_sym, 8, X64_RCX);
		x64_em_lea(C, X64_RCX, x64_mem_sib(X64_RCX, X64_RAX, 8, 8));
		x64_em_store_sym(C, X64_SZ64, C->args_sym, 16, X64_RCX);
	}
	if (test && win) {
		x64_win_test_arg(C);
	} else if (test) {   /* argv[1] in decimal: the selected test */
		uint32_t noarg = x64_new_label(C), loop = x64_new_label(C), end = x64_new_label(C);
		x64_em_mov_ri(C, X64_SZ32, X64_RAX, 0);
		x64_em_alu_mi(C, X64_ALU_CMP, X64_SZ64, AT(X64_RSP, 0), 2);
		x64_em_jcc(C, X64_CC_L, noarg);
		x64_em_mov_rm(C, X64_SZ64, X64_RCX, AT(X64_RSP, 16));
		x64_place_label(C, loop);
		x64_em_load(C, 1, 0, X64_RDX, AT(X64_RCX, 0));
		x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ32, X64_RDX, '0');
		x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ32, X64_RDX, 9);
		x64_em_jcc(C, X64_CC_A, end);
		struct x64_mi *m = x64_emit(C, XM_IMUL_RRI);
		m->sz = X64_SZ32;
		m->rd = X64_RAX;
		m->rs = X64_RAX;
		m->imm = 10;
		x64_em_alu_rr(C, X64_ALU_ADD, X64_SZ32, X64_RAX, X64_RDX);
		x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_RCX, 1);
		x64_em_jmp(C, loop);
		x64_place_label(C, end);
		x64_place_label(C, noarg);
		x64_em_store_sym(C, X64_SZ32, C->bss_test_case_sym, 0, X64_RAX);
	}
	uint32_t req = simd_baseline(C->ir->p) & ~1u;
	if (req)
		emit_cpu_require(C, req);
	if (ds)
		emit_ds_map(C);
	if (C->nthreads)
		(win ? x64_win_thread_start : x64_emit_thread_start)(C);
	if (win) {   /* the vectored exception handler, the console's handler */
		if (ds || C->check_roots || C->nthreads)
			x64_win_guard_handler(C);
		if (C->check_roots)
			x64_win_main_stack(C);
		x64_win_signal_handlers(C);
	} else {
		if (ds || C->check_roots || C->nthreads || (C->flags & HOST_OPT_PROF))
			emit_guard_handler(C);
		if (C->check_roots)
			emit_main_stack(C);
		emit_signal_handlers(C);
	}
	if (C->flags & HOST_OPT_PROF)   /* the sampler (docs/prof.md §2) */
		x64_em_call_sym(C, x64_need_helper(C, X64H_PROF_START));

	int bench = (C->flags & HOST_OPT_BENCH) && C->main_sym != UINT32_MAX;
	if (bench) {
		if (C->bss_bench_sym == UINT32_MAX)
			C->bss_bench_sym = x64_add_bss(C, 8u, 8u);
		x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 16);
		emit_counter(C);
		x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_RSP, 16);
		x64_em_store_sym(C, X64_SZ64, C->bss_bench_sym, 0, X64_RAX);
	}
	if (C->main_sym != UINT32_MAX) {
		/* a main that takes arguments gets zeros, whatever the steps
		 * before left in the registers */
		const struct x64_sym *ms = &C->syms[C->main_sym];
		const struct ir_func *mf = ms->idx < C->nfns ? C->fns[ms->idx].ir : NULL;
		static const uint8_t args[6] = {X64_RDI, X64_RSI, X64_RDX, X64_RCX, X64_R8, X64_R9};
		for (uint32_t k = 0; mf && k < mf->nparams && k < 6; k++)
			x64_em_mov_ri(C, X64_SZ32, args[k], 0);
		x64_em_call_sym(C, C->main_sym);
	}
	x64_em_mov_rr(C, X64_SZ32, X64_RBX, X64_RAX);   /* main's status, kept */
	if (C->flags & HOST_OPT_PROF)   /* the samples (docs/prof.md §3) */
		x64_em_call_sym(C, x64_need_helper(C, X64H_PROF_DUMP));
	if (bench)
		x64_em_call_sym(C, x64_need_helper(C, X64H_BENCH));
	if (C->flags & HOST_OPT_STATICS)
		x64_em_call_sym(C, x64_need_helper(C, X64H_STATICS));
	if (test && ds)
		x64_em_call_sym(C, x64_need_helper(C, X64H_STACKS));
	if (test)
		x64_em_load_sym(C, X64_SZ8, X64_RDI, C->bss_test_verdict_sym, 0);
	else if (main_returns_int(C))
		x64_em_mov_rr(C, X64_SZ32, X64_RDI, X64_RBX);
	else
		x64_em_mov_ri(C, X64_SZ32, X64_RDI, 0);
	if (test)
		x64_em_movzx(C, X64_SZ32, X64_SZ8, X64_RDI, X64_RDI);
	exit_group(C);
}

/* ---- the main stack's bound (docs/host.md §13.2) ------------------------------------ */

#define STACK_INF UINT64_MAX

static uint64_t fn_depth(struct x64_ctx *C, uint32_t fi, uint8_t *state, uint64_t *depth)
{
	if (state[fi] == 2)
		return depth[fi];
	if (state[fi] == 1)
		return STACK_INF;   /* recursion */
	state[fi] = 1;
	struct x64_fn *fn = &C->fns[fi];
	uint64_t worst = 0;
	if (fn->indirect)
		worst = STACK_INF;
	for (uint32_t k = 0; k < fn->nmi && worst != STACK_INF; k++) {
		const struct x64_mi *m = &fn->mi[k];
		uint64_t d = 0;
		if (m->kind == XM_CALL_SYM) {
			const struct x64_sym *s = &C->syms[m->target];
			if (s->kind != X64SYM_FUNC || s->idx >= C->nfns)
				continue;
			d = fn_depth(C, s->idx, state, depth);
		} else if (m->kind == XM_CALL_GOT) {
			d = 64u << 10;   /* a C function: [c] stack_bound's default */
		} else if (m->kind == XM_SYSCALL) {
			d = 0;
		} else if (m->kind == XM_CALL_R) {
			d = STACK_INF;
		} else {
			continue;
		}
		if (d == STACK_INF)
			worst = STACK_INF;
		else if (d > worst)
			worst = d;
	}
	uint64_t r = worst == STACK_INF ? STACK_INF : worst + fn->stack_frame;
	state[fi] = 2;
	depth[fi] = r;
	return r;
}

uint64_t x64_fn_bound(struct x64_ctx *C, uint32_t fi)
{
	uint8_t *state = arena_alloc(C->a, C->nfns + 1u);
	uint64_t *depth = arena_alloc(C->a, (C->nfns + 1u) * sizeof *depth);
	memset(state, 0, C->nfns + 1u);
	uint64_t d = fn_depth(C, fi, state, depth);
	return d == STACK_INF ? 0 : d;
}

uint64_t x64_stack_bound(struct x64_ctx *C)
{
	if (C->main_sym == UINT32_MAX)
		return 0;
	uint8_t *state = arena_alloc(C->a, C->nfns + 1u);
	uint64_t *depth = arena_alloc(C->a, (C->nfns + 1u) * sizeof *depth);
	memset(state, 0, C->nfns + 1u);
	uint64_t d = fn_depth(C, C->syms[C->main_sym].idx, state, depth);
	/* the deepest handler on top of it (docs/host.md §16) */
	uint64_t h = 0;
	for (uint32_t k = 0; k < C->ir->nvectors && d != STACK_INF; k++) {
		const struct ir_vector *v = &C->ir->vectors[k];
		if (!v->fn || v->fn->mark >= C->ir->nfuncs || C->fn_idx[v->fn->mark] == UINT32_MAX)
			continue;
		uint64_t hd = fn_depth(C, C->fn_idx[v->fn->mark], state, depth);
		if (hd == STACK_INF)
			d = STACK_INF;
		else if (hd + X64_SIGFRAME_STACK > h)
			h = hd + X64_SIGFRAME_STACK;
	}
	return d == STACK_INF ? 0 : d + h + X64_RT_IMPORT_STACK;
}

/* Each export's worst-case stack (docs/export.md §10.1), its thunk's frame
 * not counted: what C's caller must have room for below its call. */
void x64_export_depths(struct x64_ctx *C)
{
	uint8_t *state = arena_alloc(C->a, C->nfns + 1u);
	uint64_t *depth = arena_alloc(C->a, (C->nfns + 1u) * sizeof *depth);
	memset(state, 0, C->nfns + 1u);
	for (uint32_t i = 0; i < C->nfns; i++)
		if (C->fns[i].is_export)
			C->fns[i].depth = fn_depth(C, i, state, depth);
}

void x64_finish_stack(struct x64_ctx *C)
{
	x64_finish_threads(C);
	if (C->stack_need_sym == UINT32_MAX)
		return;
	uint64_t page = page_of(C), guard = x64_align_up64(X64_STACK_GUARD, page);
	uint64_t bound = x64_stack_bound(C);
	uint64_t need = bound ? x64_align_up64(bound + X64_STACK_MARGIN, 16u) : X64_STACK_DEFAULT;
	uint64_t words[2] = {guard + x64_align_up64(need, page), guard + need};
	C->img->stack_bound = bound;
	C->img->stack_size = need;
	C->img->stack_guard = guard;
	uint8_t *at = C->extra_ro + C->syms[C->stack_need_sym].idx;
	for (int w = 0; w < 2; w++)
		for (int b = 0; b < 8; b++)
			at[w * 8 + b] = (uint8_t)(words[w] >> (8 * b));
}
