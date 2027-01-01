/* AArch64 startup (_start) and the runtime helpers emitted on demand
 * (Phase 4, tasks 70, 72, 79, 81).
 *
 * The AArch64 hosts share runtime helpers. Their OS boundaries differ:
 *  - linux-aarch64: raw `svc #0` system calls (asm-generic numbers), and
 *    `_start` is the ELF entry point: it never returns, it ends in
 *    exit_group with main's status.
 *  - Darwin: libSystem functions through GOT slots. iOS links the object
 *    into UIKit's program. On macOS, `_start` is the
 *    LC_MAIN entry, which dyld calls like main(argc, argv, envp, apple): it
 *    returns the status and dyld calls exit().
 *
 * What `_start` does, each step only when the program needs it:
 *  - test images (HOST_OPT_TEST): argv[1], in decimal, is the selected test
 *    (test_case()); the status is the verdict byte (docs/tools.md §2.2);
 *  - bench images (HOST_OPT_BENCH): cntvct_el0 read just before main and
 *    again after it, and "gyr: bench TICKS HZ" written (docs/tools.md §2.9);
 *  - data stacks (ir->nds > 0): maps their reservations (MAP_NORESERVE),
 *    with a PROT_NONE guard above each stack, and records the mapping's
 *    base and size in __gyr_ds (docs/host.md §13.1);
 *  - data stacks or --check-roots (docs/host.md §13.1, §13.2): installs a
 *    SIGSEGV/SIGBUS handler on an alternate signal stack that turns a
 *    guard-page hit into a trap report naming the stack; --check-roots
 *    also moves main onto a stack of its own, sized from the frames and
 *    the C calls' bounds, with a guard below it;
 *  - profiling images (HOST_OPT_PROF): the guard handler's alternate stack
 *    always, then __gyr_prof_start, and __gyr_prof_dump after main
 *    (src/a64_prof.c, docs/prof.md §2);
 *  - calls main; a main returning an integer gives the exit status; a test
 *    image with data stacks then writes its stacks line (__gyr_stacks).
 *
 * Helpers (a64_need_helper): __gyr_trap (x0 = reason: writes
 * "gyr: trap: REASON at text+0xOFF" to fd 2, OFF its bl from .text, and
 * exits with 128 + reason), __gyr_memcpy,
 * __gyr_memset, __gyr_memcmp (x0, x1, x2 as C's; they touch only x0-x2,
 * x16 and x17), __gyr_root_check and __gyr_root_where (--check-roots'
 * stores, docs/host.md §13.3), __gyr_sigsegv, __gyr_statics and
 * __gyr_stacks. */

#include "a64_impl.h"
#include "simd.h"
#include "cabi.h"
#include "stacks.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

/* Linux AArch64 constants (asm-generic). */
#define LINUX_PROT_RW        3u          /* PROT_READ | PROT_WRITE */
#define LINUX_MAP_PRIV_ANON  0x22u       /* MAP_PRIVATE | MAP_ANONYMOUS */
#define LINUX_MAP_NORESERVE  0x4000u
#define LINUX_SA_ONSTACK     0x08000000u
#define LINUX_SA_SIGINFO     0x4u
#define LINUX_SIGBUS         7u
#define LINUX_SIGSEGV        11u

/* Darwin constants (<sys/mman.h>, <sys/signal.h>). */
#define DARWIN_PROT_RW       3u
#define DARWIN_MAP_PRIV_ANON 0x1002u     /* MAP_PRIVATE | MAP_ANON */
#define DARWIN_MAP_NORESERVE 0x40u
#define DARWIN_SA_ONSTACK    0x1u
#define DARWIN_SA_SIGINFO    0x40u
#define DARWIN_SIGBUS        10u
#define DARWIN_SIGSEGV       11u

#define TRAP_TAB_MAX         1024u       /* bytes of the trap message table */

static uint64_t page_of(const struct a64_ctx *C);
static void emit_write_text(struct a64_ctx *C, struct a64_fn *fn, const char *t);
static void emit_worker_base(struct a64_ctx *C, struct a64_fn *fn, int rd, int tmp);

static void emit(struct a64_ctx *C, struct a64_fn *fn, uint32_t w)
{
	a64_emit(C, fn, w);
}

/* A system call on Linux, a libSystem call on Darwin; arguments in x0-x5. */
static void emit_os_call(struct a64_ctx *C, struct a64_fn *fn, uint32_t linux_nr,
			 const char *darwin_name)
{
	if (C->is_darwin) {
		a64_emit_call_import(C, fn, darwin_name, NULL);
	} else {
		a64_emit_mov_imm(C, fn, 1, A64_X8, linux_nr);
		emit(C, fn, a64_svc(0));
	}
}

/* write(2, x1, x2) */
static void emit_write_stderr(struct a64_ctx *C, struct a64_fn *fn)
{
	a64_emit_mov_imm(C, fn, 0, A64_X0, 2);
	if (C->hm->os == HOST_OS_ANDROID && !C->ir->p->lib)
		a64_emit_call_import(C, fn, "gyr_android_trap", NULL);
	else
		emit_os_call(C, fn, A64_LINUX_SYS_WRITE, "write");
}

/* Ends the process with status x0; never returns. */
static void emit_exit(struct a64_ctx *C, struct a64_fn *fn)
{
	/* libSystem's _exit (the Mach-O symbol __exit): no atexit handlers, as
	 * exit_group on Linux. */
	emit_os_call(C, fn, A64_LINUX_SYS_EXIT_GROUP, "_exit");
	emit(C, fn, a64_brk(1));
}

/* Binds helper h's reserved symbol to a new function and returns it. The
 * pointer is valid until the next a64_new_fn. */
static struct a64_fn *helper_fn(struct a64_ctx *C, enum a64_helper h, const char *name)
{
	uint32_t idx = 0;
	struct a64_fn *fn = a64_new_fn(C, name, NULL, &idx);
	fn->is_helper = 1;
	C->syms[C->helper_sym[h]].idx = idx;
	return fn;
}

/* ---- __gyr_trap ---------------------------------------------------------- */

/* The rodata the trap reads: IRT__COUNT + 1 entries of (u32 offset from the
 * table, u32 length), the last for an unknown reason, then the messages. */
static uint32_t trap_table(struct a64_ctx *C)
{
	if (C->trap_tab_sym != UINT32_MAX)
		return C->trap_tab_sym;
	uint8_t buf[TRAP_TAB_MAX];
	uint32_t n = IRT__COUNT + 1u;
	uint32_t pos = n * 8u;
	assert(pos < sizeof buf);
	for (uint32_t r = 0; r < n; r++) {
		char msg[64];
		int len = snprintf(msg, sizeof msg, "gyr: trap: %s",
				   ir_trap_name(r < IRT__COUNT ? (int)r : -1));
		assert(len > 0 && (size_t)len < sizeof msg && pos + (uint32_t)len <= sizeof buf);
		uint32_t ent[2] = {pos, (uint32_t)len};
		for (int k = 0; k < 2; k++) {
			for (int b = 0; b < 4; b++)
				buf[r * 8u + (uint32_t)k * 4u + (uint32_t)b] = (uint8_t)(ent[k] >> (8 * b));
		}
		memcpy(buf + pos, msg, (size_t)len);
		pos += (uint32_t)len;
	}
	C->trap_tab_sym = a64_add_rodata(C, buf, pos, 8u);
	return C->trap_tab_sym;
}

/* The low n hex digits of x (a callee-saved register, consumed) into
 * [sp + off, sp + off + n), most significant first; uses x10-x14. */
static void emit_hex(struct a64_ctx *C, struct a64_fn *fn, int x, uint32_t off, uint32_t n)
{
	uint32_t loop = a64_label_new(C, fn);
	a64_emit_mov_imm(C, fn, 1, A64_X10, n);
	emit(C, fn, a64_add_imm(1, A64_X14, A64_SP, off, 0));
	a64_label_place(fn, loop);
	emit(C, fn, a64_ubfx(1, A64_X11, x, 0, 4));
	emit(C, fn, a64_add_imm(1, A64_X12, A64_X11, '0', 0));
	emit(C, fn, a64_add_imm(1, A64_X13, A64_X11, 'a' - 10, 0));
	emit(C, fn, a64_cmp_imm(1, A64_X11, 10, 0));
	emit(C, fn, a64_csel(1, A64_X11, A64_X12, A64_X13, A64_LO));
	emit(C, fn, a64_sub_imm(1, A64_X10, A64_X10, 1, 0));
	emit(C, fn, a64_strb_reg(A64_X11, A64_X14, A64_X10, A64_UXTX, 0));
	emit(C, fn, a64_lsr_imm(1, x, x, 4));
	a64_emit_cbnz_lbl(C, fn, 1, A64_X10, loop);
}

/* A test image's trap also says what gyr test needs (docs/tools.md
 * §2.8): "gyr: test trap VV OOOOOOOOOOOOOOOO\n", the verdict byte and the
 * offset of the trap's bl from .text (ASLR moves the image, not the
 * offset), in hex. x24 holds lr, the bl's address + 4; x19 the reason. */
static void emit_test_trap_line(struct a64_ctx *C, struct a64_fn *fn)
{
	static const char prefix[] = "gyr: test trap ";
	if (C->test_msg_sym == UINT32_MAX)
		C->test_msg_sym = a64_add_rodata(C, prefix, (uint32_t)(sizeof prefix - 1u), 1u);
	if (C->bss_test_verdict_sym == UINT32_MAX)
		C->bss_test_verdict_sym = a64_add_bss(C, 8u, 8u);
	uint32_t text = a64_add_sym(C, A64SYM_MARK, A64M_TEXT);

	emit(C, fn, a64_sub_imm(1, A64_X22, A64_X24, 4, 0));
	a64_emit_adrp_add(C, fn, A64_X9, text, 0);
	emit(C, fn, a64_sub_reg(1, A64_X22, A64_X22, A64_X9, A64_LSL, 0));
	a64_emit_adrp_add(C, fn, A64_X9, C->bss_test_verdict_sym, 0);
	emit(C, fn, a64_ldrb_uimm(A64_X23, A64_X9, 0));

	a64_emit_adrp_add(C, fn, A64_X1, C->test_msg_sym, 0);
	a64_emit_mov_imm(C, fn, 1, A64_X2, sizeof prefix - 1u);
	emit_write_stderr(C, fn);

	/* [sp] = "VV OOOOOOOOOOOOOOOO\n", 20 bytes */
	emit(C, fn, a64_sub_imm(1, A64_SP, A64_SP, 32, 0));
	emit_hex(C, fn, A64_X23, 0, 2);
	a64_emit_mov_imm(C, fn, 0, A64_X9, ' ');
	emit(C, fn, a64_strb_uimm(A64_X9, A64_SP, 2));
	emit_hex(C, fn, A64_X22, 3, 16);
	a64_emit_mov_imm(C, fn, 0, A64_X9, '\n');
	emit(C, fn, a64_strb_uimm(A64_X9, A64_SP, 19));
	emit(C, fn, a64_mov_sp(1, A64_X1, A64_SP));
	a64_emit_mov_imm(C, fn, 1, A64_X2, 20);
	emit_write_stderr(C, fn);
}

/* The end of the trap's line: " at text+0xOFF\n", OFF the offset of the
 * trap's bl from .text in hex without leading zeros (ASLR moves the image,
 * not the offset), which gyr run turns into the trap's file:line:col
 * (docs/toolchain.md, Trap locations). x24 holds the site's address + back:
 * lr, the bl's address + 4, for __gyr_trap; the faulting instruction's
 * address for __gyr_sigsegv (back 0). Uses x22 and 32 bytes below sp for
 * the digits. */
static void emit_trap_site(struct a64_ctx *C, struct a64_fn *fn, uint32_t back)
{
	uint32_t text = a64_add_sym(C, A64SYM_MARK, A64M_TEXT);
	uint32_t loop = a64_label_new(C, fn);
	emit_write_text(C, fn, " at text+0x");
	emit(C, fn, a64_sub_imm(1, A64_X22, A64_X24, back, 0));
	a64_emit_adrp_add(C, fn, A64_X9, text, 0);
	emit(C, fn, a64_sub_reg(1, A64_X22, A64_X22, A64_X9, A64_LSL, 0));
	/* the digits backward from [sp + 31] = '\n', the lowest first */
	emit(C, fn, a64_sub_imm(1, A64_SP, A64_SP, 32, 0));
	emit(C, fn, a64_add_imm(1, A64_X1, A64_SP, 31, 0));
	a64_emit_mov_imm(C, fn, 0, A64_X9, '\n');
	emit(C, fn, a64_strb_uimm(A64_X9, A64_X1, 0));
	a64_label_place(fn, loop);
	emit(C, fn, a64_ubfx(1, A64_X11, A64_X22, 0, 4));
	emit(C, fn, a64_add_imm(1, A64_X12, A64_X11, '0', 0));
	emit(C, fn, a64_add_imm(1, A64_X13, A64_X11, 'a' - 10, 0));
	emit(C, fn, a64_cmp_imm(1, A64_X11, 10, 0));
	emit(C, fn, a64_csel(1, A64_X11, A64_X12, A64_X13, A64_LO));
	emit(C, fn, a64_sub_imm(1, A64_X1, A64_X1, 1, 0));
	emit(C, fn, a64_strb_uimm(A64_X11, A64_X1, 0));
	emit(C, fn, a64_lsr_imm(1, A64_X22, A64_X22, 4));
	a64_emit_cbnz_lbl(C, fn, 1, A64_X22, loop);
	emit(C, fn, a64_add_imm(1, A64_X2, A64_SP, 32, 0));
	emit(C, fn, a64_sub_reg(1, A64_X2, A64_X2, A64_X1, A64_LSL, 0));
	emit_write_stderr(C, fn);
}

static void emit_trap_helper(struct a64_ctx *C)
{
	uint32_t tab = trap_table(C);
	struct a64_fn *fn = helper_fn(C, A64H_TRAP, "__gyr_trap");
	/* the site's digits, and the test line's */
	fn->stack_frame = (C->flags & HOST_OPT_TEST) ? 64u : 32u;

	/* It never returns, so callee-saved registers are free to hold the
	 * reason across the libSystem call on Darwin. */
	emit(C, fn, a64_mov_reg(0, A64_X19, A64_X0));
	emit(C, fn, a64_mov_reg(1, A64_X24, A64_LR));   /* the first call clobbers lr */
	if (C->nthreads)   /* a contained thread's trap ends the thread (docs/threads.md §7) */
		a64_emit_bl_sym(C, fn, a64_need_helper(C, A64H_THREAD_TRAPPED));
	a64_emit_mov_imm(C, fn, 1, A64_X9, IRT__COUNT);
	emit(C, fn, a64_cmp_reg(1, A64_X19, A64_X9, A64_LSL, 0));
	emit(C, fn, a64_csel(1, A64_X20, A64_X19, A64_X9, A64_LO));
	a64_emit_adrp_add(C, fn, A64_X21, tab, 0);
	emit(C, fn, a64_ldr_reg(1, A64_X9, A64_X21, A64_X20, A64_UXTX, 1));
	emit(C, fn, a64_mov_reg(0, A64_X10, A64_X9));       /* offset */
	emit(C, fn, a64_lsr_imm(1, A64_X2, A64_X9, 32));     /* length */
	emit(C, fn, a64_add_reg(1, A64_X1, A64_X21, A64_X10, A64_LSL, 0));
	emit_write_stderr(C, fn);
	emit_trap_site(C, fn, 4);
	if (C->flags & HOST_OPT_TEST)
		emit_test_trap_line(C, fn);
	if (C->flags & HOST_OPT_STATICS)
		a64_emit_bl_sym(C, fn, a64_need_helper(C, A64H_STATICS));
	if (C->flags & HOST_OPT_PROF)   /* the samples (docs/prof.md §3) */
		a64_emit_bl_sym(C, fn, a64_need_helper(C, A64H_PROF_DUMP));
	emit(C, fn, a64_add_imm(0, A64_X0, A64_X19, A64_TRAP_EXIT_BASE, 0));
	emit_exit(C, fn);
}

/* ---- __gyr_exit (docs/host.md §9.1) --------------------------------------- */

/* The intrinsic exit(status): the process ends with status w0 as when
 * main returns (a --statics image writes its statics first), from any
 * depth. It never returns, so x19 holds the status across the dump. */
static void emit_exit_helper(struct a64_ctx *C)
{
	struct a64_fn *fn = helper_fn(C, A64H_EXIT, "__gyr_exit");
	emit(C, fn, a64_mov_reg(0, A64_X19, A64_X0));
	if (C->flags & HOST_OPT_PROF)   /* the samples (docs/prof.md §3) */
		a64_emit_bl_sym(C, fn, a64_need_helper(C, A64H_PROF_DUMP));
	if (C->flags & HOST_OPT_STATICS)
		a64_emit_bl_sym(C, fn, a64_need_helper(C, A64H_STATICS));
	emit(C, fn, a64_mov_reg(0, A64_X0, A64_X19));
	emit_exit(C, fn);
}

/* ---- signals (docs/host.md §16) -------------------------------------------- */

/* __gyr_sigmask(x0): x0 = 0 blocks the signals the program handles and
 * gives 1 when they were blocked already, else 0; x0 = 1 lets them
 * through. What cli, sei, mask and unmask are on a host whose program
 * handles signals: an interrupt is a signal there. An ordinary function
 * (what a call clobbers clobbered). */
static void emit_sigmask_helper(struct a64_ctx *C)
{
	struct a64_fn *fn = helper_fn(C, A64H_SIGMASK, "__gyr_sigmask");
	fn->stack_frame = 32u;
	emit(C, fn, a64_stp_pre(1, A64_FP, A64_LR, A64_SP, -32));
	emit(C, fn, a64_mov_sp(1, A64_FP, A64_SP));
	a64_emit_mov_imm(C, fn, 1, A64_X10, C->sigmask);
	emit(C, fn, a64_str_uimm(1, A64_X10, A64_SP, 16));
	emit(C, fn, a64_str_uimm(1, A64_XZR, A64_SP, 24));
	if (C->is_darwin)   /* SIG_BLOCK 1, SIG_UNBLOCK 2; a sigset_t of 32 bits */
		emit(C, fn, a64_add_imm(0, A64_X0, A64_X0, 1, 0));
	emit(C, fn, a64_add_imm(1, A64_X1, A64_SP, 16, 0));
	emit(C, fn, a64_add_imm(1, A64_X2, A64_SP, 24, 0));
	emit(C, fn, a64_movz(1, A64_X3, 8, 0));   /* Linux: sizeof(sigset_t) */
	emit_os_call(C, fn, A64_LINUX_SYS_RT_SIGPROCMASK, "sigprocmask");
	emit(C, fn, a64_ldr_uimm(1, A64_X9, A64_SP, 24));
	if (C->is_darwin)
		emit(C, fn, a64_mov_reg(0, A64_X9, A64_X9));   /* the 32 bits Darwin wrote */
	a64_emit_mov_imm(C, fn, 1, A64_X10, C->sigmask);
	emit(C, fn, a64_and_reg(1, A64_X9, A64_X9, A64_X10, A64_LSL, 0));
	emit(C, fn, a64_cmp_imm(1, A64_X9, 0, 0));
	emit(C, fn, a64_cset(1, A64_X0, A64_NE));
	emit(C, fn, a64_ldp_post(1, A64_FP, A64_LR, A64_SP, 32));
	emit(C, fn, a64_ret(A64_LR));
}

/* __gyr_sigreturn: where a Linux handler returns (SA_RESTORER), as libc's
 * restorer is: rt_sigreturn, which puts back what the signal interrupted. */
static void emit_sigreturn_helper(struct a64_ctx *C)
{
	struct a64_fn *fn = helper_fn(C, A64H_SIGRETURN, "__gyr_sigreturn");
	a64_emit_mov_imm(C, fn, 1, A64_X8, A64_LINUX_SYS_RT_SIGRETURN);
	emit(C, fn, a64_svc(0));
	emit(C, fn, a64_brk(1));
}

/* ---- __gyr_cpu (docs/simd.md §9.2) ---------------------------------------- */

/* The AArch64 feature bits of docs/simd.md §5.1 beyond neon (bit 0), with
 * Linux's AT_HWCAP bit and macOS's sysctl name for each. */
static const struct {
	unsigned bit, hwcap;
	const char *sysctl;
} cpu_features[] = {
	{SIMD_F_DOTPROD, 20, "hw.optional.arm.FEAT_DotProd"},
	{SIMD_F_CRC32, 7, "hw.optional.armv8_crc32"},
	{SIMD_F_AES, 3, "hw.optional.arm.FEAT_AES"},
	{SIMD_F_SHA2, 6, "hw.optional.arm.FEAT_SHA256"},
};

/* x0 = the CPU's feature bits. Linux: from the AT_HWCAP _start kept; macOS:
 * sysctlbyname(name, &v, &len, NULL, 0) for each, set when it gives a
 * non-zero v. An ordinary function. */
static void emit_cpu_helper(struct a64_ctx *C)
{
	uint32_t names[sizeof cpu_features / sizeof *cpu_features];
	if (C->is_darwin)
		for (size_t i = 0; i < sizeof cpu_features / sizeof *cpu_features; i++)
			names[i] = a64_add_rodata(C, cpu_features[i].sysctl,
						  (uint32_t)strlen(cpu_features[i].sysctl) + 1u, 1u);
	struct a64_fn *fn = helper_fn(C, A64H_CPU, "__gyr_cpu");
	if (!C->is_darwin) {
		if (C->bss_cpu_sym == UINT32_MAX)
			C->bss_cpu_sym = a64_add_bss(C, 8u, 8u);
		a64_emit_adrp_add(C, fn, A64_X9, C->bss_cpu_sym, 0);
		emit(C, fn, a64_ldr_uimm(1, A64_X9, A64_X9, 0));
		emit(C, fn, a64_movz(1, A64_X0, 1, 0));
		for (size_t i = 0; i < sizeof cpu_features / sizeof *cpu_features; i++) {
			emit(C, fn, a64_ubfx(1, A64_X10, A64_X9, cpu_features[i].hwcap, 1));
			emit(C, fn, a64_orr_reg(1, A64_X0, A64_X0, A64_X10, A64_LSL, cpu_features[i].bit));
		}
		emit(C, fn, a64_ret(A64_LR));
		return;
	}
	fn->stack_frame = 48u;   /* fp, lr, x19, v, len */
	emit(C, fn, a64_stp_pre(1, A64_FP, A64_LR, A64_SP, -48));
	emit(C, fn, a64_mov_sp(1, A64_FP, A64_SP));
	emit(C, fn, a64_str_uimm(1, A64_X19, A64_SP, 16));
	emit(C, fn, a64_movz(1, A64_X19, 1, 0));
	for (size_t i = 0; i < sizeof cpu_features / sizeof *cpu_features; i++) {
		uint32_t skip = a64_label_new(C, fn);
		emit(C, fn, a64_str_uimm(1, A64_XZR, A64_SP, 24));          /* v = 0 */
		emit(C, fn, a64_movz(1, A64_X9, 4, 0));
		emit(C, fn, a64_str_uimm(1, A64_X9, A64_SP, 32));           /* len = 4 */
		a64_emit_adrp_add(C, fn, A64_X0, names[i], 0);
		emit(C, fn, a64_add_imm(1, A64_X1, A64_SP, 24, 0));
		emit(C, fn, a64_add_imm(1, A64_X2, A64_SP, 32, 0));
		emit(C, fn, a64_movz(1, A64_X3, 0, 0));
		emit(C, fn, a64_movz(1, A64_X4, 0, 0));
		a64_emit_call_import(C, fn, "sysctlbyname", NULL);
		a64_emit_cbnz_lbl(C, fn, 0, A64_X0, skip);
		emit(C, fn, a64_ldr_uimm(0, A64_X9, A64_SP, 24));
		a64_emit_cbz_lbl(C, fn, 0, A64_X9, skip);
		emit(C, fn, a64_orr_imm(1, A64_X19, A64_X19,   /* one bit: N=1, immr, imms 0 */
					(1u << 12) | (((64u - cpu_features[i].bit) % 64u) << 6)));
		a64_label_place(fn, skip);
	}
	emit(C, fn, a64_mov_reg(1, A64_X0, A64_X19));
	emit(C, fn, a64_ldr_uimm(1, A64_X19, A64_SP, 16));
	emit(C, fn, a64_ldp_post(1, A64_FP, A64_LR, A64_SP, 48));
	emit(C, fn, a64_ret(A64_LR));
}

/* _start on Linux: AT_HWCAP from the auxiliary vector past envp's NULL into
 * bss_cpu_sym (x9-x14 free). */
static void emit_find_hwcap(struct a64_ctx *C, struct a64_fn *fn)
{
	if (C->bss_cpu_sym == UINT32_MAX)
		C->bss_cpu_sym = a64_add_bss(C, 8u, 8u);
	uint32_t envp = a64_label_new(C, fn), aux = a64_label_new(C, fn), done = a64_label_new(C, fn);
	emit(C, fn, a64_ldr_uimm(1, A64_X10, A64_SP, 0));
	emit(C, fn, a64_add_imm(1, A64_X12, A64_SP, 16, 0));
	emit(C, fn, a64_add_reg(1, A64_X12, A64_X12, A64_X10, A64_LSL, 3));   /* envp */
	a64_label_place(fn, envp);
	emit(C, fn, a64_ldr_post(1, A64_X13, A64_X12, 8));
	a64_emit_cbnz_lbl(C, fn, 1, A64_X13, envp);
	a64_label_place(fn, aux);
	emit(C, fn, a64_ldp_post(1, A64_X13, A64_X14, A64_X12, 16));
	a64_emit_cbz_lbl(C, fn, 1, A64_X13, done);
	emit(C, fn, a64_cmp_imm(1, A64_X13, 16, 0));   /* AT_HWCAP */
	a64_emit_bcond_lbl(C, fn, A64_NE, aux);
	a64_emit_adrp_add(C, fn, A64_X9, C->bss_cpu_sym, 0);
	emit(C, fn, a64_str_uimm(1, A64_X14, A64_X9, 0));
	a64_label_place(fn, done);
}

/* _start of a build that assumes features (cpu.require, docs/simd.md §9):
 * __gyr_cpu, and when one is missing the message and status 126. */
static void emit_cpu_require(struct a64_ctx *C, struct a64_fn *fn, uint32_t req)
{
	char msg[256];
	size_t n = (size_t)snprintf(msg, sizeof msg, "gyr: this program needs the CPU feature%s",
				    (req & (req - 1u)) ? "s" : "");
	for (int b = 1; b < SIMD_MAX_FEATURES; b++)
		if (req & (1u << b))
			n += (size_t)snprintf(msg + n, sizeof msg - n, " %s",
					      simd_feature_name(SIMD_ARCH_AARCH64, b));
	n += (size_t)snprintf(msg + n, sizeof msg - n, " (cpu.require), which this machine lacks\n");
	uint32_t sym = a64_add_rodata(C, msg, (uint32_t)n, 1u);
	uint32_t ok = a64_label_new(C, fn);
	a64_emit_bl_sym(C, fn, a64_need_helper(C, A64H_CPU));
	a64_emit_mov_imm(C, fn, 1, A64_X9, req);
	emit(C, fn, a64_and_reg(1, A64_X10, A64_X0, A64_X9, A64_LSL, 0));
	emit(C, fn, a64_cmp_reg(1, A64_X10, A64_X9, A64_LSL, 0));
	a64_emit_bcond_lbl(C, fn, A64_EQ, ok);
	a64_emit_adrp_add(C, fn, A64_X1, sym, 0);
	a64_emit_mov_imm(C, fn, 1, A64_X2, n);
	emit_write_stderr(C, fn);
	a64_emit_mov_imm(C, fn, 0, A64_X0, 126);
	emit_exit(C, fn);
	a64_label_place(fn, ok);
}

/* ---- __gyr_bench (docs/tools.md §2.9) ------------------------------------ */

/* The counter, read after an isb so that nothing before it is still in
 * flight, into x. */
static void emit_counter(struct a64_ctx *C, struct a64_fn *fn, int x)
{
	emit(C, fn, a64_isb(15));
	emit(C, fn, a64_mrs(x, A64_SYS_CNTVCT_EL0));
}

/* Called when main returns in a bench image: reads the counter, and writes
 * "gyr: bench TTTTTTTTTTTTTTTT FFFFFFFFFFFFFFFF\n" to fd 2, the ticks
 * since the read before main (kept in .bss) and cntfrq_el0, in hex. An
 * ordinary function: x19-x22 saved. */
static void emit_bench_helper(struct a64_ctx *C)
{
	static const char prefix[] = "gyr: bench ";
	uint32_t pre = a64_add_rodata(C, prefix, (uint32_t)(sizeof prefix - 1u), 1u);
	struct a64_fn *fn = helper_fn(C, A64H_BENCH, "__gyr_bench");
	fn->stack_frame = 48u + 48u;   /* its frame and the digits below it */

	emit_counter(C, fn, A64_X9);
	emit(C, fn, a64_stp_pre(1, A64_FP, A64_LR, A64_SP, -48));
	emit(C, fn, a64_mov_sp(1, A64_FP, A64_SP));
	emit(C, fn, a64_stp(1, A64_X19, A64_X20, A64_SP, 16));
	emit(C, fn, a64_stp(1, A64_X21, A64_X22, A64_SP, 32));
	a64_emit_adrp_add(C, fn, A64_X10, C->bss_bench_sym, 0);
	emit(C, fn, a64_ldr_uimm(1, A64_X10, A64_X10, 0));
	emit(C, fn, a64_sub_reg(1, A64_X19, A64_X9, A64_X10, A64_LSL, 0));
	emit(C, fn, a64_mrs(A64_X20, A64_SYS_CNTFRQ_EL0));
	a64_emit_adrp_add(C, fn, A64_X1, pre, 0);
	a64_emit_mov_imm(C, fn, 1, A64_X2, sizeof prefix - 1u);
	emit_write_stderr(C, fn);

	/* [sp] = "TTTTTTTTTTTTTTTT FFFFFFFFFFFFFFFF\n", 34 bytes */
	emit(C, fn, a64_sub_imm(1, A64_SP, A64_SP, 48, 0));
	emit_hex(C, fn, A64_X19, 0, 16);
	a64_emit_mov_imm(C, fn, 0, A64_X9, ' ');
	emit(C, fn, a64_strb_uimm(A64_X9, A64_SP, 16));
	emit_hex(C, fn, A64_X20, 17, 16);
	a64_emit_mov_imm(C, fn, 0, A64_X9, '\n');
	emit(C, fn, a64_strb_uimm(A64_X9, A64_SP, 33));
	emit(C, fn, a64_mov_sp(1, A64_X1, A64_SP));
	a64_emit_mov_imm(C, fn, 1, A64_X2, 34);
	emit_write_stderr(C, fn);
	emit(C, fn, a64_add_imm(1, A64_SP, A64_SP, 48, 0));
	emit(C, fn, a64_ldp(1, A64_X19, A64_X20, A64_SP, 16));
	emit(C, fn, a64_ldp(1, A64_X21, A64_X22, A64_SP, 32));
	emit(C, fn, a64_ldp_post(1, A64_FP, A64_LR, A64_SP, 48));
	emit(C, fn, a64_ret(A64_LR));
}

/* ---- __gyr_memcpy, __gyr_memset, __gyr_memcmp -------------------------- */

/* x0 = dst, x1 = src, x2 = n; x0-x2, x16 and x17 clobbered. Upward, so
 * that a copy past the end of a data stack's reservation stores into its
 * guard before it stores beyond it (docs/stacks.md §8.1): 16 bytes at a
 * time by ldp/stp while more than 16 are left, then the last 16 (they
 * overlap what is copied); under 16, the first and the last 8, 4, 2 or 1
 * the same way. */
static void emit_memcpy_helper(struct a64_ctx *C)
{
	struct a64_fn *fn = helper_fn(C, A64H_MEMCPY, "__gyr_memcpy");
	uint32_t loop = a64_label_new(C, fn), tail = a64_label_new(C, fn);
	uint32_t lt16 = a64_label_new(C, fn), lt8 = a64_label_new(C, fn);
	uint32_t lt4 = a64_label_new(C, fn), lt2 = a64_label_new(C, fn);
	uint32_t done = a64_label_new(C, fn);

	emit(C, fn, a64_cmp_imm(1, A64_X2, 16, 0));
	a64_emit_bcond_lbl(C, fn, A64_LO, lt16);
	emit(C, fn, a64_sub_imm(1, A64_X2, A64_X2, 16, 0));      /* the bytes after the next 16 */
	a64_label_place(fn, loop);
	emit(C, fn, a64_ldp_post(1, A64_X16, A64_X17, A64_X1, 16));
	emit(C, fn, a64_stp_post(1, A64_X16, A64_X17, A64_X0, 16));
	emit(C, fn, a64_cmp_imm(1, A64_X2, 16, 0));
	a64_emit_bcond_lbl(C, fn, A64_LS, tail);
	emit(C, fn, a64_sub_imm(1, A64_X2, A64_X2, 16, 0));
	a64_emit_b_lbl(C, fn, loop);
	a64_label_place(fn, tail);
	/* the last 16, which end where the copy does (x2 - 16 from here) */
	emit(C, fn, a64_sub_imm(1, A64_X2, A64_X2, 16, 0));
	emit(C, fn, a64_add_reg(1, A64_X1, A64_X1, A64_X2, A64_LSL, 0));
	emit(C, fn, a64_add_reg(1, A64_X0, A64_X0, A64_X2, A64_LSL, 0));
	emit(C, fn, a64_ldp(1, A64_X16, A64_X17, A64_X1, 0));
	emit(C, fn, a64_stp(1, A64_X16, A64_X17, A64_X0, 0));
	emit(C, fn, a64_ret(A64_LR));

	struct { uint32_t at, next; int w; } small[4] = {
		{lt16, lt8, 8}, {lt8, lt4, 4}, {lt4, lt2, 2}, {lt2, done, 1},
	};
	for (int k = 0; k < 4; k++) {
		int w = small[k].w;
		a64_label_place(fn, small[k].at);
		emit(C, fn, a64_cmp_imm(1, A64_X2, (uint32_t)w, 0));
		a64_emit_bcond_lbl(C, fn, A64_LO, small[k].next);
		emit(C, fn, a64_sub_imm(1, A64_X2, A64_X2, (uint32_t)w, 0));
		if (w == 8) {
			emit(C, fn, a64_ldr_uimm(1, A64_X16, A64_X1, 0));
			emit(C, fn, a64_ldr_reg(1, A64_X17, A64_X1, A64_X2, A64_UXTX, 0));
			emit(C, fn, a64_str_uimm(1, A64_X16, A64_X0, 0));
			emit(C, fn, a64_str_reg(1, A64_X17, A64_X0, A64_X2, A64_UXTX, 0));
		} else if (w == 4) {
			emit(C, fn, a64_ldr_uimm(0, A64_X16, A64_X1, 0));
			emit(C, fn, a64_ldr_reg(0, A64_X17, A64_X1, A64_X2, A64_UXTX, 0));
			emit(C, fn, a64_str_uimm(0, A64_X16, A64_X0, 0));
			emit(C, fn, a64_str_reg(0, A64_X17, A64_X0, A64_X2, A64_UXTX, 0));
		} else if (w == 2) {
			emit(C, fn, a64_ldrh_uimm(A64_X16, A64_X1, 0));
			emit(C, fn, a64_ldrh_reg(A64_X17, A64_X1, A64_X2, A64_UXTX, 0));
			emit(C, fn, a64_strh_uimm(A64_X16, A64_X0, 0));
			emit(C, fn, a64_strh_reg(A64_X17, A64_X0, A64_X2, A64_UXTX, 0));
		} else {
			emit(C, fn, a64_ldrb_uimm(A64_X16, A64_X1, 0));
			emit(C, fn, a64_strb_uimm(A64_X16, A64_X0, 0));
		}
		emit(C, fn, a64_ret(A64_LR));
	}
	a64_label_place(fn, done);
	emit(C, fn, a64_ret(A64_LR));
}

static void emit_memset_helper(struct a64_ctx *C)
{
	struct a64_fn *fn = helper_fn(C, A64H_MEMSET, "__gyr_memset");
	uint32_t l8 = a64_label_new(C, fn), l1 = a64_label_new(C, fn), done = a64_label_new(C, fn);

	/* x16 = the byte in every lane */
	emit(C, fn, a64_uxtb(A64_X16, A64_X1));
	emit(C, fn, a64_orr_reg(1, A64_X16, A64_X16, A64_X16, A64_LSL, 8));
	emit(C, fn, a64_orr_reg(1, A64_X16, A64_X16, A64_X16, A64_LSL, 16));
	emit(C, fn, a64_orr_reg(1, A64_X16, A64_X16, A64_X16, A64_LSL, 32));
	emit(C, fn, a64_movz(1, A64_X17, 0, 0));
	a64_label_place(fn, l8);
	emit(C, fn, a64_sub_reg(1, A64_X1, A64_X2, A64_X17, A64_LSL, 0));
	emit(C, fn, a64_cmp_imm(1, A64_X1, 8, 0));
	a64_emit_bcond_lbl(C, fn, A64_LO, l1);
	emit(C, fn, a64_str_reg(1, A64_X16, A64_X0, A64_X17, A64_UXTX, 0));
	emit(C, fn, a64_add_imm(1, A64_X17, A64_X17, 8, 0));
	a64_emit_b_lbl(C, fn, l8);
	a64_label_place(fn, l1);
	emit(C, fn, a64_cmp_reg(1, A64_X17, A64_X2, A64_LSL, 0));
	a64_emit_bcond_lbl(C, fn, A64_HS, done);
	emit(C, fn, a64_strb_reg(A64_X16, A64_X0, A64_X17, A64_UXTX, 0));
	emit(C, fn, a64_add_imm(1, A64_X17, A64_X17, 1, 0));
	a64_emit_b_lbl(C, fn, l1);
	a64_label_place(fn, done);
	emit(C, fn, a64_ret(A64_LR));
}

static void emit_memcmp_helper(struct a64_ctx *C)
{
	struct a64_fn *fn = helper_fn(C, A64H_MEMCMP, "__gyr_memcmp");
	uint32_t loop = a64_label_new(C, fn), eq = a64_label_new(C, fn);

	a64_label_place(fn, loop);
	a64_emit_cbz_lbl(C, fn, 1, A64_X2, eq);
	emit(C, fn, a64_ldrb_uimm(A64_X16, A64_X0, 0));
	emit(C, fn, a64_ldrb_uimm(A64_X17, A64_X1, 0));
	emit(C, fn, a64_add_imm(1, A64_X0, A64_X0, 1, 0));
	emit(C, fn, a64_add_imm(1, A64_X1, A64_X1, 1, 0));
	emit(C, fn, a64_sub_imm(1, A64_X2, A64_X2, 1, 0));
	emit(C, fn, a64_cmp_reg(0, A64_X16, A64_X17, A64_LSL, 0));
	a64_emit_bcond_lbl(C, fn, A64_EQ, loop);
	emit(C, fn, a64_sub_reg(0, A64_X0, A64_X16, A64_X17, A64_LSL, 0));
	emit(C, fn, a64_ret(A64_LR));
	a64_label_place(fn, eq);
	emit(C, fn, a64_movz(0, A64_X0, 0, 0));
	emit(C, fn, a64_ret(A64_LR));
}

/* ---- --check-roots: __gyr_root_check, __gyr_root_where ------------------ */

/* A text in rodata: its symbol, its length in *len. */
static uint32_t ro_text(struct a64_ctx *C, const char *t, uint32_t *len)
{
	*len = (uint32_t)strlen(t);
	return a64_add_rodata(C, t, *len ? *len : 1u, 1u);
}

/* write(2, text) for a text known now (x0-x17 clobbered on Darwin). */
static void emit_write_text(struct a64_ctx *C, struct a64_fn *fn, const char *t)
{
	uint32_t len, sym = ro_text(C, t, &len);
	a64_emit_adrp_add(C, fn, A64_X1, sym, 0);
	a64_emit_mov_imm(C, fn, 1, A64_X2, len);
	emit_write_stderr(C, fn);
}

/* The end of a trap that wrote its own line: the statics (gyr run
 * --statics), then exit 128 + reason. Never returns. */
static void emit_trap_end(struct a64_ctx *C, struct a64_fn *fn, int reason)
{
	if (C->nthreads) {   /* a contained thread's ends the thread (docs/threads.md §7) */
		a64_emit_mov_imm(C, fn, 0, A64_X0, (uint64_t)reason);
		a64_emit_bl_sym(C, fn, a64_need_helper(C, A64H_THREAD_TRAPPED));
	}
	if (C->flags & HOST_OPT_STATICS)
		a64_emit_bl_sym(C, fn, a64_need_helper(C, A64H_STATICS));
	a64_emit_mov_imm(C, fn, 0, A64_X0, A64_TRAP_EXIT_BASE + (uint32_t)reason);
	emit_exit(C, fn);
}

uint32_t a64_root_desc(struct a64_ctx *C, span sp, const char *roots)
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
	return a64_add_rodata(C, buf, 8u + sl + rl, 4u);
}

/* x16 = the text t, x17 = its length, x15 = dead; then ret. */
static void emit_where_answer(struct a64_ctx *C, struct a64_fn *fn, const char *t, int dead)
{
	uint32_t len, sym = ro_text(C, t, &len);
	a64_emit_adrp_add(C, fn, A64_X16, sym, 0);
	a64_emit_mov_imm(C, fn, 1, A64_X17, len);
	a64_emit_mov_imm(C, fn, 1, A64_X15, (uint64_t)dead);
	emit(C, fn, a64_ret(A64_LR));
}

/* __gyr_root_where (x14 = an address): what it is, as the write hook's
 * regions see memory (docs/host.md §13.3): x15 = 1 when no store may reach
 * it now (a data stack above its top, the stack below sp, the main stack's
 * guard), else 0; x16, x17 = its name. Clobbers x4-x11; no frame, so sp is
 * its caller's caller's. */
static void emit_root_where_helper(struct a64_ctx *C)
{
	struct ir_program *ir = C->ir;
	const struct ds_info *ds = ir->p ? ir->p->stacks : NULL;
	struct a64_fn *fn = helper_fn(C, A64H_ROOT_WHERE, "__gyr_root_where");
	char t[160];
	uint32_t main_part = a64_label_new(C, fn), statics_part = a64_label_new(C, fn);

	/* on a thread (docs/threads.md §7): its data stacks, [B + 8] and its
	 * program's tops in its block, and its stack, from its block */
	if (C->nthreads) {
		emit_worker_base(C, fn, A64_X8, A64_X9);
		a64_emit_cbz_lbl(C, fn, 1, A64_X8, main_part);
		for (uint32_t pk = 1; pk <= C->nthreads && ds; pk++) {
			if (!ir->tds_region[pk])
				continue;
			uint32_t nextp = a64_label_new(C, fn);
			emit(C, fn, a64_ldr_uimm(1, A64_X10, A64_X8, A64_TB_PROG));
			emit(C, fn, a64_cmp_imm(1, A64_X10, pk, 0));
			a64_emit_bcond_lbl(C, fn, A64_NE, nextp);
			emit(C, fn, a64_ldr_uimm(1, A64_X4, A64_X8, A64_TB_DS));
			a64_emit_cbz_lbl(C, fn, 1, A64_X4, nextp);
			for (uint32_t k = 0; k < IR_MAX_DS && k < ds->ns; k++) {
				const struct ir_static *top = ir->tds_top[pk][k];
				if (!top || top->id >= C->nstatic_ids || C->tls_off_of_id[top->id] == UINT32_MAX)
					continue;
				uint32_t next = a64_label_new(C, fn), dead = a64_label_new(C, fn);
				a64_emit_add_imm(C, fn, A64_X5, A64_X4, (int64_t)ds->s[k].base, A64_X7);
				a64_emit_add_imm(C, fn, A64_X6, A64_X5, (int64_t)ds->s[k].share, A64_X7);
				emit(C, fn, a64_cmp_reg(1, A64_X14, A64_X5, A64_LSL, 0));
				a64_emit_bcond_lbl(C, fn, A64_LO, next);
				emit(C, fn, a64_cmp_reg(1, A64_X14, A64_X6, A64_LSL, 0));
				a64_emit_bcond_lbl(C, fn, A64_HS, next);
				a64_emit_add_imm(C, fn, A64_X7, A64_X8, (int64_t)C->tls_off_of_id[top->id], A64_X9);
				emit(C, fn, a64_ldr_uimm(1, A64_X7, A64_X7, 0));
				emit(C, fn, a64_add_reg(1, A64_X7, A64_X4, A64_X7, A64_LSL, 0));
				emit(C, fn, a64_cmp_reg(1, A64_X14, A64_X7, A64_LSL, 0));
				a64_emit_bcond_lbl(C, fn, A64_HS, dead);
				snprintf(t, sizeof t, "data stack %u of the thread", k);
				emit_where_answer(C, fn, t, 0);
				a64_label_place(fn, dead);
				snprintf(t, sizeof t, "data stack %u of the thread above its top (freed or not yet pushed)", k);
				emit_where_answer(C, fn, t, 1);
				a64_label_place(fn, next);
			}
			a64_label_place(fn, nextp);
		}
		uint32_t next = a64_label_new(C, fn), guard = a64_label_new(C, fn);
		uint32_t below = a64_label_new(C, fn);
		emit(C, fn, a64_ldr_uimm(1, A64_X5, A64_X8, A64_TB_GUARD));
		emit(C, fn, a64_ldr_uimm(1, A64_X6, A64_X8, A64_TB_LOW));
		emit(C, fn, a64_ldr_uimm(1, A64_X7, A64_X8, A64_TB_TOP));
		emit(C, fn, a64_cmp_reg(1, A64_X14, A64_X5, A64_LSL, 0));
		a64_emit_bcond_lbl(C, fn, A64_LO, next);
		emit(C, fn, a64_cmp_reg(1, A64_X14, A64_X7, A64_LSL, 0));
		a64_emit_bcond_lbl(C, fn, A64_HS, next);
		emit(C, fn, a64_cmp_reg(1, A64_X14, A64_X6, A64_LSL, 0));
		a64_emit_bcond_lbl(C, fn, A64_LO, guard);
		emit(C, fn, a64_mov_sp(1, A64_X10, A64_SP));
		emit(C, fn, a64_cmp_reg(1, A64_X14, A64_X10, A64_LSL, 0));
		a64_emit_bcond_lbl(C, fn, A64_LO, below);
		emit_where_answer(C, fn, "the thread's stack (a live frame)", 0);
		a64_label_place(fn, below);
		emit_where_answer(C, fn, "the thread's stack below sp (a frame that returned)", 1);
		a64_label_place(fn, guard);
		emit_where_answer(C, fn, "the thread's stack's guard page", 1);
		a64_label_place(fn, next);
		a64_emit_b_lbl(C, fn, statics_part);
	}
	a64_label_place(fn, main_part);

	/* the data stacks: [base + base_k, + share_k), live below the top */
	if (C->bss_ds_base_sym != UINT32_MAX && ds) {
		a64_emit_adrp_add(C, fn, A64_X4, C->bss_ds_base_sym, 0);
		emit(C, fn, a64_ldr_uimm(1, A64_X4, A64_X4, 0));
		for (uint32_t k = 0; k < ir->nds && k < ds->ns; k++) {
			if (!ir->ds_top[k] || ir->ds_top[k]->id >= C->nstatic_ids ||
			    C->static_of_id[ir->ds_top[k]->id] == UINT32_MAX)
				continue;
			uint32_t next = a64_label_new(C, fn), dead = a64_label_new(C, fn);
			a64_emit_add_imm(C, fn, A64_X5, A64_X4, (int64_t)ds->s[k].base, A64_X7);
			a64_emit_add_imm(C, fn, A64_X6, A64_X5, (int64_t)ds->s[k].share, A64_X7);
			emit(C, fn, a64_cmp_reg(1, A64_X14, A64_X5, A64_LSL, 0));
			a64_emit_bcond_lbl(C, fn, A64_LO, next);
			emit(C, fn, a64_cmp_reg(1, A64_X14, A64_X6, A64_LSL, 0));
			a64_emit_bcond_lbl(C, fn, A64_HS, next);
			a64_emit_adrp_add(C, fn, A64_X7, C->static_sym[C->static_of_id[ir->ds_top[k]->id]], 0);
			emit(C, fn, a64_ldr_uimm(1, A64_X7, A64_X7, 0));
			emit(C, fn, a64_add_reg(1, A64_X7, A64_X4, A64_X7, A64_LSL, 0));
			emit(C, fn, a64_cmp_reg(1, A64_X14, A64_X7, A64_LSL, 0));
			a64_emit_bcond_lbl(C, fn, A64_HS, dead);
			snprintf(t, sizeof t, "data stack %u", k);
			emit_where_answer(C, fn, t, 0);
			a64_label_place(fn, dead);
			snprintf(t, sizeof t, "data stack %u above its top (freed or not yet pushed)", k);
			emit_where_answer(C, fn, t, 1);
			a64_label_place(fn, next);
		}
	}

	/* the main stack: its guard, below sp, a live frame */
	if (C->bss_stack_sym != UINT32_MAX) {
		uint32_t next = a64_label_new(C, fn), guard = a64_label_new(C, fn);
		uint32_t below = a64_label_new(C, fn);
		a64_emit_adrp_add(C, fn, A64_X4, C->bss_stack_sym, 0);
		emit(C, fn, a64_ldr_uimm(1, A64_X5, A64_X4, 0));
		emit(C, fn, a64_ldr_uimm(1, A64_X6, A64_X4, 8));
		emit(C, fn, a64_ldr_uimm(1, A64_X7, A64_X4, 16));
		a64_emit_cbz_lbl(C, fn, 1, A64_X5, next);
		emit(C, fn, a64_cmp_reg(1, A64_X14, A64_X5, A64_LSL, 0));
		a64_emit_bcond_lbl(C, fn, A64_LO, next);
		emit(C, fn, a64_cmp_reg(1, A64_X14, A64_X7, A64_LSL, 0));
		a64_emit_bcond_lbl(C, fn, A64_HS, next);
		emit(C, fn, a64_cmp_reg(1, A64_X14, A64_X6, A64_LSL, 0));
		a64_emit_bcond_lbl(C, fn, A64_LO, guard);
		emit(C, fn, a64_mov_sp(1, A64_X8, A64_SP));
		emit(C, fn, a64_cmp_reg(1, A64_X14, A64_X8, A64_LSL, 0));
		a64_emit_bcond_lbl(C, fn, A64_LO, below);
		emit_where_answer(C, fn, "the stack (a live frame)", 0);
		a64_label_place(fn, below);
		emit_where_answer(C, fn, "the stack below sp (a frame that returned)", 1);
		a64_label_place(fn, guard);
		emit_where_answer(C, fn, "the main stack's guard page", 1);
		a64_label_place(fn, next);
	}

	/* the statics, by name */
	a64_label_place(fn, statics_part);
	for (uint32_t i = 0; i < C->nstatics; i++) {
		const struct a64_static *st = &C->statics[i];
		if (st->sect == HOST_SECT_RODATA || !st->size)
			continue;
		uint32_t next = a64_label_new(C, fn);
		a64_emit_adrp_add(C, fn, A64_X5, C->static_sym[i], 0);
		emit(C, fn, a64_cmp_reg(1, A64_X14, A64_X5, A64_LSL, 0));
		a64_emit_bcond_lbl(C, fn, A64_LO, next);
		a64_emit_add_imm(C, fn, A64_X6, A64_X5, (int64_t)st->size, A64_X7);
		emit(C, fn, a64_cmp_reg(1, A64_X14, A64_X6, A64_LSL, 0));
		a64_emit_bcond_lbl(C, fn, A64_HS, next);
		snprintf(t, sizeof t, "static '%s'", st->name);
		emit_where_answer(C, fn, t, 0);
		a64_label_place(fn, next);
	}
	emit_where_answer(C, fn, "memory outside the program's statics and stacks", 0);
}

/* __gyr_root_check (docs/host.md §13.3): x0 = the address of a store, x1
 * its bytes, x2 the place's descriptor (a64_root_desc), x3 the number of
 * extents its roots have here (0-4), x4..x11 those extents, [lo, hi) each.
 * The bytes must lie in one of the extents, and neither the first nor the
 * last may be memory no store may reach now (__gyr_root_where); else the
 * trap's line names the place, the roots and what the store hits, and the
 * program exits 128 + bounds. Clobbers x0-x17 (the allocator counts the
 * call as one). */
static void emit_root_check_helper(struct a64_ctx *C)
{
	uint32_t where = a64_need_helper(C, A64H_ROOT_WHERE);
	struct a64_fn *fn = helper_fn(C, A64H_ROOT_CHECK, "__gyr_root_check");
	uint32_t live = a64_label_new(C, fn), outside = a64_label_new(C, fn);
	uint32_t report = a64_label_new(C, fn), noroots = a64_label_new(C, fn);
	uint32_t in_msg = a64_label_new(C, fn), msg = a64_label_new(C, fn);

	emit(C, fn, a64_mov_reg(1, A64_X13, A64_LR));
	emit(C, fn, a64_add_reg(1, A64_X12, A64_X0, A64_X1, A64_LSL, 0));   /* end */
	a64_emit_cbz_lbl(C, fn, 1, A64_X3, live);
	for (int k = 0; k < 4; k++) {
		uint32_t next = a64_label_new(C, fn);
		if (k) {
			emit(C, fn, a64_cmp_imm(1, A64_X3, (uint32_t)k + 1u, 0));
			a64_emit_bcond_lbl(C, fn, A64_LO, outside);
		}
		emit(C, fn, a64_cmp_reg(1, A64_X0, A64_X4 + 2 * k, A64_LSL, 0));
		a64_emit_bcond_lbl(C, fn, A64_LO, next);
		emit(C, fn, a64_cmp_reg(1, A64_X12, A64_X5 + 2 * k, A64_LSL, 0));
		a64_emit_bcond_lbl(C, fn, A64_LS, live);
		a64_label_place(fn, next);
	}
	a64_label_place(fn, outside);
	emit(C, fn, a64_mov_reg(1, A64_X14, A64_X0));
	a64_emit_bl_sym(C, fn, where);
	a64_emit_mov_imm(C, fn, 1, A64_X15, 2);
	a64_emit_b_lbl(C, fn, report);

	a64_label_place(fn, live);
	emit(C, fn, a64_mov_reg(1, A64_X14, A64_X0));
	a64_emit_bl_sym(C, fn, where);
	a64_emit_cbnz_lbl(C, fn, 1, A64_X15, report);
	emit(C, fn, a64_sub_imm(1, A64_X14, A64_X12, 1, 0));
	a64_emit_bl_sym(C, fn, where);
	a64_emit_cbnz_lbl(C, fn, 1, A64_X15, report);
	emit(C, fn, a64_ret(A64_X13));

	/* "gyr: trap: root: store at SITE[ through a reference rooted at
	 * ROOTS] lands (in|outside that root, in) WHAT\n"; it never returns,
	 * so callee-saved registers hold what the writes must keep */
	a64_label_place(fn, report);
	emit(C, fn, a64_mov_reg(1, A64_X19, A64_X15));
	emit(C, fn, a64_mov_reg(1, A64_X20, A64_X16));
	emit(C, fn, a64_mov_reg(1, A64_X21, A64_X17));
	emit(C, fn, a64_mov_reg(1, A64_X22, A64_X2));
	emit_write_text(C, fn, "gyr: trap: root: store at ");
	emit(C, fn, a64_ldr_uimm(0, A64_X23, A64_X22, 0));
	emit(C, fn, a64_ldr_uimm(0, A64_X24, A64_X22, 4));
	emit(C, fn, a64_add_imm(1, A64_X1, A64_X22, 8, 0));
	emit(C, fn, a64_mov_reg(1, A64_X2, A64_X23));
	emit_write_stderr(C, fn);
	a64_emit_cbz_lbl(C, fn, 1, A64_X24, noroots);
	emit_write_text(C, fn, " through a reference rooted at ");
	emit(C, fn, a64_add_imm(1, A64_X1, A64_X22, 8, 0));
	emit(C, fn, a64_add_reg(1, A64_X1, A64_X1, A64_X23, A64_LSL, 0));
	emit(C, fn, a64_mov_reg(1, A64_X2, A64_X24));
	emit_write_stderr(C, fn);
	a64_label_place(fn, noroots);
	emit(C, fn, a64_cmp_imm(1, A64_X19, 2, 0));
	a64_emit_bcond_lbl(C, fn, A64_NE, in_msg);
	emit_write_text(C, fn, " lands outside that root, in ");
	a64_emit_b_lbl(C, fn, msg);
	a64_label_place(fn, in_msg);
	emit_write_text(C, fn, " lands in ");
	a64_label_place(fn, msg);
	emit(C, fn, a64_mov_reg(1, A64_X1, A64_X20));
	emit(C, fn, a64_mov_reg(1, A64_X2, A64_X21));
	emit_write_stderr(C, fn);
	emit_write_text(C, fn, "\n");
	emit_trap_end(C, fn, IRT_BOUNDS);
}

/* ---- __gyr_sigsegv -------------------------------------------------------- */

/* x1, x2 = the text t (without its '\n'), then on to the guard trap's
 * line end at trap */
static void guard_text(struct a64_ctx *C, struct a64_fn *fn, const char *t, uint32_t trap)
{
	uint32_t len, sym = ro_text(C, t, &len);
	a64_emit_adrp_add(C, fn, A64_X1, sym, 0);
	a64_emit_mov_imm(C, fn, 1, A64_X2, len);
	a64_emit_b_lbl(C, fn, trap);
}

/* The SIGSEGV/SIGBUS handler of --check-roots builds (docs/host.md §13.2):
 * a fault in a guard page is the trap of reason stack, "gyr: trap: stack:
 * … ran into its guard page at text+0xOFF", OFF the faulting instruction's
 * offset from .text (the ucontext's pc), which gyr run names by the line
 * table (docs/toolchain.md, Trap locations), or "… in code outside the
 * image" for a fault in C; any other fault puts the
 * signal's default action back and returns, so the instruction faults
 * again and the process ends by the signal, as without the handler. */
static void emit_sigsegv_helper(struct a64_ctx *C)
{
	struct ir_program *ir = C->ir;
	const struct ds_info *ds = ir->p ? ir->p->stacks : NULL;
	struct a64_fn *fn = helper_fn(C, A64H_SIGSEGV, "__gyr_sigsegv");
	char t[160];

	emit(C, fn, a64_ldr_uimm(1, A64_X9, A64_X1, C->is_darwin ? 24 : 16));   /* si_addr */
	/* x15 = the faulting pc: Darwin's uc_mcontext->__ss.__pc, Linux's
	 * uc_mcontext.pc */
	if (C->is_darwin) {
		emit(C, fn, a64_ldr_uimm(1, A64_X15, A64_X2, 48));
		emit(C, fn, a64_ldr_uimm(1, A64_X15, A64_X15, 272));
	} else {
		emit(C, fn, a64_ldr_uimm(1, A64_X15, A64_X2, 440));
	}
	/* on a thread (docs/threads.md §7): its stack's guard and its data
	 * stacks', from its block; then the default action */
	uint32_t main_part = a64_label_new(C, fn), dflt = a64_label_new(C, fn);
	uint32_t trap = a64_label_new(C, fn);
	if (C->nthreads) {
		uint64_t tguard = a64_align_up64(A64_STACK_GUARD, page_of(C));
		uint32_t not_stack = a64_label_new(C, fn);
		emit_worker_base(C, fn, A64_X10, A64_X11);
		a64_emit_cbz_lbl(C, fn, 1, A64_X10, main_part);
		emit(C, fn, a64_ldr_uimm(1, A64_X11, A64_X10, A64_TB_GUARD));
		a64_emit_add_imm(C, fn, A64_X12, A64_X11, (int64_t)tguard, A64_X14);
		emit(C, fn, a64_cmp_reg(1, A64_X9, A64_X11, A64_LSL, 0));
		a64_emit_bcond_lbl(C, fn, A64_LO, not_stack);
		emit(C, fn, a64_cmp_reg(1, A64_X9, A64_X12, A64_LSL, 0));
		a64_emit_bcond_lbl(C, fn, A64_HS, not_stack);
		emit(C, fn, a64_ldr_uimm(1, A64_X13, A64_X10, A64_TB_PROG));
		for (uint32_t pk = 1; pk <= C->nthreads; pk++) {
			uint32_t nk = a64_label_new(C, fn);
			emit(C, fn, a64_cmp_imm(1, A64_X13, pk, 0));
			a64_emit_bcond_lbl(C, fn, A64_NE, nk);
			snprintf(t, sizeof t, "gyr: trap: stack: the stack of thread %s ran into its guard page",
				 C->img->threads[pk - 1].name ? C->img->threads[pk - 1].name : "?");
			guard_text(C, fn, t, trap);
			a64_label_place(fn, nk);
		}
		guard_text(C, fn, "gyr: trap: stack: a thread's stack ran into its guard page", trap);
		a64_label_place(fn, not_stack);
		if (ds && ds->guard) {
			emit(C, fn, a64_ldr_uimm(1, A64_X11, A64_X10, A64_TB_DS));
			a64_emit_cbz_lbl(C, fn, 1, A64_X11, dflt);
			for (uint32_t k = 0; k < ds->ns; k++) {
				uint32_t next = a64_label_new(C, fn);
				a64_emit_add_imm(C, fn, A64_X12, A64_X11, (int64_t)ds->s[k].guard_at, A64_X14);
				a64_emit_add_imm(C, fn, A64_X13, A64_X12, (int64_t)ds->guard, A64_X14);
				emit(C, fn, a64_cmp_reg(1, A64_X9, A64_X12, A64_LSL, 0));
				a64_emit_bcond_lbl(C, fn, A64_LO, next);
				emit(C, fn, a64_cmp_reg(1, A64_X9, A64_X13, A64_LSL, 0));
				a64_emit_bcond_lbl(C, fn, A64_HS, next);
				snprintf(t, sizeof t, "gyr: trap: stack: data stack %u of a thread ran into its guard page", k);
				guard_text(C, fn, t, trap);
				a64_label_place(fn, next);
			}
		}
		a64_emit_b_lbl(C, fn, dflt);
	}
	a64_label_place(fn, main_part);
	if (C->bss_stack_sym != UINT32_MAX) {
		uint32_t next = a64_label_new(C, fn);
		a64_emit_adrp_add(C, fn, A64_X10, C->bss_stack_sym, 0);
		emit(C, fn, a64_ldr_uimm(1, A64_X11, A64_X10, 0));
		emit(C, fn, a64_ldr_uimm(1, A64_X12, A64_X10, 8));
		a64_emit_cbz_lbl(C, fn, 1, A64_X11, next);
		emit(C, fn, a64_cmp_reg(1, A64_X9, A64_X11, A64_LSL, 0));
		a64_emit_bcond_lbl(C, fn, A64_LO, next);
		emit(C, fn, a64_cmp_reg(1, A64_X9, A64_X12, A64_LSL, 0));
		a64_emit_bcond_lbl(C, fn, A64_HS, next);
		guard_text(C, fn, "gyr: trap: stack: the main stack ran into its guard page", trap);
		a64_label_place(fn, next);
	}
	if (C->bss_ds_base_sym != UINT32_MAX && ds && ds->guard) {
		uint32_t none = a64_label_new(C, fn);
		a64_emit_adrp_add(C, fn, A64_X10, C->bss_ds_base_sym, 0);
		emit(C, fn, a64_ldr_uimm(1, A64_X11, A64_X10, 0));
		a64_emit_cbz_lbl(C, fn, 1, A64_X11, none);
		for (uint32_t k = 0; k < ds->ns; k++) {
			uint32_t next = a64_label_new(C, fn);
			a64_emit_add_imm(C, fn, A64_X12, A64_X11, (int64_t)ds->s[k].guard_at, A64_X14);
			a64_emit_add_imm(C, fn, A64_X13, A64_X12, (int64_t)ds->guard, A64_X14);
			emit(C, fn, a64_cmp_reg(1, A64_X9, A64_X12, A64_LSL, 0));
			a64_emit_bcond_lbl(C, fn, A64_LO, next);
			emit(C, fn, a64_cmp_reg(1, A64_X9, A64_X13, A64_LSL, 0));
			a64_emit_bcond_lbl(C, fn, A64_HS, next);
			snprintf(t, sizeof t, "gyr: trap: stack: data stack %u ran into its guard page", k);
			guard_text(C, fn, t, trap);
			a64_label_place(fn, next);
		}
		a64_label_place(fn, none);
	}
	/* sigaction(sig, {SIG_DFL}, NULL), then return into the fault */
	a64_label_place(fn, dflt);
	emit(C, fn, a64_stp_pre(1, A64_FP, A64_LR, A64_SP, -48));
	emit(C, fn, a64_mov_sp(1, A64_FP, A64_SP));
	emit(C, fn, a64_str_uimm(1, A64_XZR, A64_SP, 16));
	emit(C, fn, a64_str_uimm(1, A64_XZR, A64_SP, 24));
	emit(C, fn, a64_str_uimm(1, A64_XZR, A64_SP, 32));
	emit(C, fn, a64_str_uimm(1, A64_XZR, A64_SP, 40));
	emit(C, fn, a64_add_imm(1, A64_X1, A64_SP, 16, 0));
	emit(C, fn, a64_movz(1, A64_X2, 0, 0));
	emit(C, fn, a64_movz(1, A64_X3, 8, 0));   /* Linux: sizeof(sigset_t) */
	emit_os_call(C, fn, A64_LINUX_SYS_RT_SIGACTION, "sigaction");
	emit(C, fn, a64_ldp_post(1, A64_FP, A64_LR, A64_SP, 48));
	emit(C, fn, a64_ret(A64_LR));

	/* the guard's trap: the line x1, x2 began, its site, the end; x24 (it
	 * never returns) keeps the pc across the writes. An image that calls C
	 * may fault in it, outside .text: no offset then. */
	a64_label_place(fn, trap);
	emit(C, fn, a64_mov_reg(1, A64_X24, A64_X15));
	emit_write_stderr(C, fn);
	uint32_t end = a64_label_new(C, fn);
	if (C->is_darwin || C->is_dynamic) {
		uint32_t in = a64_label_new(C, fn), out = a64_label_new(C, fn);
		a64_emit_adrp_add(C, fn, A64_X9, a64_add_sym(C, A64SYM_MARK, A64M_TEXT), 0);
		a64_emit_adrp_add(C, fn, A64_X10, a64_add_sym(C, A64SYM_MARK, A64M_RW_START), 0);
		emit(C, fn, a64_cmp_reg(1, A64_X24, A64_X9, A64_LSL, 0));
		a64_emit_bcond_lbl(C, fn, A64_LO, out);
		emit(C, fn, a64_cmp_reg(1, A64_X24, A64_X10, A64_LSL, 0));
		a64_emit_bcond_lbl(C, fn, A64_LO, in);
		a64_label_place(fn, out);
		emit_write_text(C, fn, " in code outside the image\n");
		a64_emit_b_lbl(C, fn, end);
		a64_label_place(fn, in);
	}
	emit_trap_site(C, fn, 0);
	a64_label_place(fn, end);
	emit_trap_end(C, fn, IRT_STACK);
}

/* ---- __gyr_stacks --------------------------------------------------------- */

static uint64_t page_of(const struct a64_ctx *C);

/* Called when main returns in a test image with data stacks (docs/host.md
 * §13.1): writes "gyr: stacks HHHHHHHHHHHHHHHH …\n" to fd 2, for each
 * stack the bytes of its pages that are resident, mincore over the pages
 * from the one holding its base to its guard, A64_MINCORE_PAGES at a time,
 * in hex. An ordinary function: x19-x24 saved. */
static void emit_stacks_helper(struct a64_ctx *C)
{
	static const char prefix[] = "gyr: stacks";
	const struct ds_info *ds = C->ir->p ? C->ir->p->stacks : NULL;
	uint32_t pre = a64_add_rodata(C, prefix, (uint32_t)(sizeof prefix - 1u), 1u);
	struct a64_fn *fn = helper_fn(C, A64H_STACKS, "__gyr_stacks");
	uint64_t page = page_of(C);
	if (C->bss_mincore_sym == UINT32_MAX)
		C->bss_mincore_sym = a64_add_bss(C, A64_MINCORE_PAGES, 16u);
	fn->stack_frame = 64u + 32u;   /* its frame and the digits below it */

	emit(C, fn, a64_stp_pre(1, A64_FP, A64_LR, A64_SP, -64));
	emit(C, fn, a64_mov_sp(1, A64_FP, A64_SP));
	emit(C, fn, a64_stp(1, A64_X19, A64_X20, A64_SP, 16));
	emit(C, fn, a64_stp(1, A64_X21, A64_X22, A64_SP, 32));
	emit(C, fn, a64_stp(1, A64_X23, A64_X24, A64_SP, 48));
	emit(C, fn, a64_sub_imm(1, A64_SP, A64_SP, 32, 0));
	a64_emit_adrp_add(C, fn, A64_X1, pre, 0);
	a64_emit_mov_imm(C, fn, 1, A64_X2, sizeof prefix - 1u);
	emit_write_stderr(C, fn);
	for (uint32_t k = 0; ds && k < ds->ns && k < C->ir->nds; k++) {
		uint64_t first = ds->s[k].base / page * page;
		uint64_t npages = (ds->s[k].guard_at - first + page - 1) / page;
		uint32_t loop = a64_label_new(C, fn), done = a64_label_new(C, fn);
		uint32_t count = a64_label_new(C, fn);
		a64_emit_adrp_add(C, fn, A64_X19, C->bss_ds_base_sym, 0);
		emit(C, fn, a64_ldr_uimm(1, A64_X19, A64_X19, 0));
		a64_emit_add_imm(C, fn, A64_X19, A64_X19, (int64_t)first, A64_X9);  /* the next page */
		a64_emit_mov_imm(C, fn, 1, A64_X20, npages);                        /* pages left */
		emit(C, fn, a64_movz(1, A64_X21, 0, 0));                            /* resident */
		a64_label_place(fn, loop);
		a64_emit_cbz_lbl(C, fn, 1, A64_X20, done);
		a64_emit_mov_imm(C, fn, 1, A64_X9, A64_MINCORE_PAGES);
		emit(C, fn, a64_cmp_reg(1, A64_X20, A64_X9, A64_LSL, 0));
		emit(C, fn, a64_csel(1, A64_X22, A64_X20, A64_X9, A64_LO));        /* pages now */
		a64_emit_mov_imm(C, fn, 1, A64_X9, page);
		emit(C, fn, a64_madd(1, A64_X23, A64_X22, A64_X9, A64_XZR));       /* their bytes */
		emit(C, fn, a64_mov_reg(1, A64_X0, A64_X19));
		emit(C, fn, a64_mov_reg(1, A64_X1, A64_X23));
		a64_emit_adrp_add(C, fn, A64_X2, C->bss_mincore_sym, 0);
		emit_os_call(C, fn, A64_LINUX_SYS_MINCORE, "mincore");
		a64_emit_cbnz_lbl(C, fn, 1, A64_X0, done);   /* refused: what was counted */
		a64_emit_adrp_add(C, fn, A64_X10, C->bss_mincore_sym, 0);
		emit(C, fn, a64_movz(1, A64_X11, 0, 0));
		a64_label_place(fn, count);
		emit(C, fn, a64_ldrb_reg(A64_X12, A64_X10, A64_X11, A64_UXTX, 0));
		emit(C, fn, a64_ubfx(1, A64_X12, A64_X12, 0, 1));
		emit(C, fn, a64_add_reg(1, A64_X21, A64_X21, A64_X12, A64_LSL, 0));
		emit(C, fn, a64_add_imm(1, A64_X11, A64_X11, 1, 0));
		emit(C, fn, a64_cmp_reg(1, A64_X11, A64_X22, A64_LSL, 0));
		a64_emit_bcond_lbl(C, fn, A64_LO, count);
		emit(C, fn, a64_add_reg(1, A64_X19, A64_X19, A64_X23, A64_LSL, 0));
		emit(C, fn, a64_sub_reg(1, A64_X20, A64_X20, A64_X22, A64_LSL, 0));
		a64_emit_b_lbl(C, fn, loop);
		a64_label_place(fn, done);
		/* [sp] = " HHHHHHHHHHHHHHHH", 17 bytes */
		a64_emit_mov_imm(C, fn, 1, A64_X9, page);
		emit(C, fn, a64_madd(1, A64_X21, A64_X21, A64_X9, A64_XZR));
		a64_emit_mov_imm(C, fn, 0, A64_X9, ' ');
		emit(C, fn, a64_strb_uimm(A64_X9, A64_SP, 0));
		emit_hex(C, fn, A64_X21, 1, 16);
		emit(C, fn, a64_mov_sp(1, A64_X1, A64_SP));
		a64_emit_mov_imm(C, fn, 1, A64_X2, 17);
		emit_write_stderr(C, fn);
	}
	a64_emit_mov_imm(C, fn, 0, A64_X9, '\n');
	emit(C, fn, a64_strb_uimm(A64_X9, A64_SP, 0));
	emit(C, fn, a64_mov_sp(1, A64_X1, A64_SP));
	a64_emit_mov_imm(C, fn, 1, A64_X2, 1);
	emit_write_stderr(C, fn);
	emit(C, fn, a64_add_imm(1, A64_SP, A64_SP, 32, 0));
	emit(C, fn, a64_ldp(1, A64_X19, A64_X20, A64_SP, 16));
	emit(C, fn, a64_ldp(1, A64_X21, A64_X22, A64_SP, 32));
	emit(C, fn, a64_ldp(1, A64_X23, A64_X24, A64_SP, 48));
	emit(C, fn, a64_ldp_post(1, A64_FP, A64_LR, A64_SP, 64));
	emit(C, fn, a64_ret(A64_LR));
}

/* ---- __gyr_statics -------------------------------------------------------- */

/* One hex digit of the nibble in x9's bits [lsb, lsb + 4) into w10. */
static void emit_nibble(struct a64_ctx *C, struct a64_fn *fn, unsigned lsb)
{
	emit(C, fn, a64_ubfx(1, A64_X10, A64_X9, lsb, 4));
	emit(C, fn, a64_add_imm(1, A64_X11, A64_X10, '0', 0));
	emit(C, fn, a64_add_imm(1, A64_X12, A64_X10, 'a' - 10, 0));
	emit(C, fn, a64_cmp_imm(1, A64_X10, 10, 0));
	emit(C, fn, a64_csel(1, A64_X10, A64_X11, A64_X12, A64_LO));
}

/* gyr run --statics (docs/host.md §10): "gyr: statics HEX\n" on fd 2,
 * the bytes of .data and .bss, which gyr run names static by static.
 * Called when main returns and by the trap; an ordinary function. */
static void emit_statics_helper(struct a64_ctx *C)
{
	static const char prefix[] = "gyr: statics ";
	uint32_t pre = a64_add_rodata(C, prefix, (uint32_t)(sizeof prefix - 1u), 1u);
	uint32_t rw_lo = a64_add_sym(C, A64SYM_MARK, A64M_RW_START);
	uint32_t rw_hi = a64_add_sym(C, A64SYM_MARK, A64M_RW_END);
	struct a64_fn *fn = helper_fn(C, A64H_STATICS, "__gyr_statics");
	fn->stack_frame = 48u + 64u;   /* its frame and the digits below it */
	uint32_t outer = a64_label_new(C, fn), inner = a64_label_new(C, fn);
	uint32_t flush = a64_label_new(C, fn), done = a64_label_new(C, fn);

	emit(C, fn, a64_stp_pre(1, A64_FP, A64_LR, A64_SP, -48));
	emit(C, fn, a64_mov_sp(1, A64_FP, A64_SP));
	emit(C, fn, a64_stp(1, A64_X19, A64_X20, A64_SP, 16));
	emit(C, fn, a64_stp(1, A64_X21, A64_X22, A64_SP, 32));
	a64_emit_adrp_add(C, fn, A64_X1, pre, 0);
	a64_emit_mov_imm(C, fn, 1, A64_X2, sizeof prefix - 1u);
	emit_write_stderr(C, fn);
	a64_emit_adrp_add(C, fn, A64_X19, rw_lo, 0);
	a64_emit_adrp_add(C, fn, A64_X20, rw_hi, 0);
	emit(C, fn, a64_sub_imm(1, A64_SP, A64_SP, 64, 0));   /* 64 digits a write */

	a64_label_place(fn, outer);
	emit(C, fn, a64_cmp_reg(1, A64_X19, A64_X20, A64_LSL, 0));
	a64_emit_bcond_lbl(C, fn, A64_HS, done);
	emit(C, fn, a64_movz(1, A64_X21, 0, 0));
	a64_label_place(fn, inner);
	emit(C, fn, a64_cmp_reg(1, A64_X19, A64_X20, A64_LSL, 0));
	a64_emit_bcond_lbl(C, fn, A64_HS, flush);
	emit(C, fn, a64_cmp_imm(1, A64_X21, 64, 0));
	a64_emit_bcond_lbl(C, fn, A64_HS, flush);
	emit(C, fn, a64_ldrb_uimm(A64_X9, A64_X19, 0));
	emit(C, fn, a64_add_imm(1, A64_X19, A64_X19, 1, 0));
	emit_nibble(C, fn, 4);
	emit(C, fn, a64_strb_reg(A64_X10, A64_SP, A64_X21, A64_UXTX, 0));
	emit(C, fn, a64_add_imm(1, A64_X21, A64_X21, 1, 0));
	emit_nibble(C, fn, 0);
	emit(C, fn, a64_strb_reg(A64_X10, A64_SP, A64_X21, A64_UXTX, 0));
	emit(C, fn, a64_add_imm(1, A64_X21, A64_X21, 1, 0));
	a64_emit_b_lbl(C, fn, inner);
	a64_label_place(fn, flush);
	emit(C, fn, a64_mov_sp(1, A64_X1, A64_SP));
	emit(C, fn, a64_mov_reg(1, A64_X2, A64_X21));
	emit_write_stderr(C, fn);
	a64_emit_b_lbl(C, fn, outer);

	a64_label_place(fn, done);
	a64_emit_mov_imm(C, fn, 0, A64_X9, '\n');
	emit(C, fn, a64_strb_uimm(A64_X9, A64_SP, 0));
	emit(C, fn, a64_mov_sp(1, A64_X1, A64_SP));
	a64_emit_mov_imm(C, fn, 1, A64_X2, 1);
	emit_write_stderr(C, fn);
	emit(C, fn, a64_add_imm(1, A64_SP, A64_SP, 64, 0));
	emit(C, fn, a64_ldp(1, A64_X19, A64_X20, A64_SP, 16));
	emit(C, fn, a64_ldp(1, A64_X21, A64_X22, A64_SP, 32));
	emit(C, fn, a64_ldp_post(1, A64_FP, A64_LR, A64_SP, 48));
	emit(C, fn, a64_ret(A64_LR));
}

/* ---- threads (docs/threads.md §4, §7) -------------------------------------- */

#define LINUX_SIG_SETMASK    2u
#define DARWIN_SIG_SETMASK   3u
/* every signal but the synchronous ones (SIGILL, SIGTRAP, SIGBUS, SIGFPE,
 * SIGSEGV), bit n - 1 for signal n: what a new thread starts with blocked */
#define LINUX_THREAD_MASK    (~((UINT64_C(1) << 3) | (UINT64_C(1) << 4) | (UINT64_C(1) << 6) | \
				(UINT64_C(1) << 7) | (UINT64_C(1) << 10)))
#define DARWIN_THREAD_MASK   (0xFFFFFFFFu & ~((1u << 3) | (1u << 4) | (1u << 7) | (1u << 9) | (1u << 10)))
/* CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD |
 * CLONE_SYSVSEM | CLONE_SETTLS | CLONE_PARENT_SETTID | CLONE_CHILD_CLEARTID */
#define LINUX_CLONE_THREAD_FLAGS 0x3D0F00u
#define LINUX_ENOMEM         12u

/* AArch64 local-exec TLS starts after the two-word TCB. The executable's
 * sole, 8-aligned PT_TLS word is zero on main and on non-Gyr threads. */
#define LINUX_TLS_BLOCK 16u

void a64_emit_tls_base(struct a64_ctx *C, struct a64_fn *fn, int rd, int tmp)
{
	if (!C->is_darwin) {
		emit(C, fn, a64_mrs(rd, A64_SYS_TPIDR_EL0));
		if (C->linux_pthreads)
			emit(C, fn, a64_ldr_uimm(1, rd, rd, LINUX_TLS_BLOCK));
		return;
	}
	if (C->bss_tkey_sym == UINT32_MAX)
		C->bss_tkey_sym = a64_add_bss(C, 8u, 8u);
	emit(C, fn, a64_mrs(rd, A64_SYS_TPIDRRO_EL0));
	emit(C, fn, a64_and_imm(1, rd, rd, (1u << 12) | (61u << 6) | 60u));   /* & ~7 */
	a64_emit_adrp_add(C, fn, tmp, C->bss_tkey_sym, 0);
	emit(C, fn, a64_ldr_uimm(1, tmp, tmp, 0));
	emit(C, fn, a64_ldr_reg(1, rd, rd, tmp, A64_UXTX, 1));
}

/* rd = this thread's block, 0 on main's thread or before _start made the
 * key (macOS): what the trap, the guard handler and the root check ask. */
static void emit_worker_base(struct a64_ctx *C, struct a64_fn *fn, int rd, int tmp)
{
	if (!C->is_darwin) {
		a64_emit_tls_base(C, fn, rd, tmp);
		return;
	}
	uint32_t none = a64_label_new(C, fn), done = a64_label_new(C, fn);
	if (C->bss_tkey_sym == UINT32_MAX)
		C->bss_tkey_sym = a64_add_bss(C, 8u, 8u);
	a64_emit_adrp_add(C, fn, tmp, C->bss_tkey_sym, 0);
	emit(C, fn, a64_ldr_uimm(1, tmp, tmp, 0));
	a64_emit_cbz_lbl(C, fn, 1, tmp, none);
	emit(C, fn, a64_mrs(rd, A64_SYS_TPIDRRO_EL0));
	emit(C, fn, a64_and_imm(1, rd, rd, (1u << 12) | (61u << 6) | 60u));
	emit(C, fn, a64_ldr_reg(1, rd, rd, tmp, A64_UXTX, 1));
	a64_emit_b_lbl(C, fn, done);
	a64_label_place(fn, none);
	emit(C, fn, a64_movz(1, rd, 0, 0));
	a64_label_place(fn, done);
}

/* The descriptor of each thread program (rodata): +0 its stack (patched by
 * a64_finish_stack), +8 its block's bytes, a page multiple, +16 its
 * template's length, +24 its data stacks' mapping (0: none), +32 its number,
 * then the template: its statics' initial bytes up to the last that is not
 * zero (the rest of a fresh mapping is zero). */
void a64_thread_descs(struct a64_ctx *C)
{
	const struct ds_info *ds = C->ir->p ? C->ir->p->stacks : NULL;
	uint64_t page = page_of(C);
	for (uint32_t k = 1; k <= C->nthreads; k++) {
		uint32_t statics = C->tls_size[k] - A64_THREAD_HEADER, init = statics;
		while (init && (!C->tls_tmpl[k] || !C->tls_tmpl[k][init - 1]))
			init--;
		uint8_t *d = arena_alloc(C->a, 48u + init);
		memset(d, 0, 48u + init);
		uint64_t w[5] = {0, a64_align_up64(C->tls_size[k], page), init,
				 C->ir->tds_region[k] && ds ? a64_align_up64(ds->region ? ds->region : 1u, page) : 0,
				 k};
		for (int i = 0; i < 5; i++)
			for (int b = 0; b < 8; b++)
				d[i * 8 + b] = (uint8_t)(w[i] >> (8 * b));
		if (init)
			memcpy(d + 48, C->tls_tmpl[k], init);
		C->tdesc_sym[k] = a64_add_rodata(C, d, 48u + init, 8u);
		struct a64_thread_rec *t = &C->img->threads[k - 1];
		const struct node *x = C->ir->p && k <= C->ir->p->nthreads ? C->ir->p->threads[k - 1] : NULL;
		t->name = x && x->name ? x->name : "?";
		t->block = (uint32_t)w[1];
		t->statics = statics;
		t->init = init;
	}
	C->img->nthreads = C->nthreads;
}

/* x0 = mmap(NULL, x1, read and write, private and anonymous [, noreserve],
 * -1, 0); a failure branches to fail with x0 negative. */
static void emit_mmap_or(struct a64_ctx *C, struct a64_fn *fn, int noreserve, uint32_t fail)
{
	emit(C, fn, a64_movz(1, A64_X0, 0, 0));
	a64_emit_mov_imm(C, fn, 0, A64_X2, C->is_darwin ? DARWIN_PROT_RW : LINUX_PROT_RW);
	a64_emit_mov_imm(C, fn, 0, A64_X3, C->is_darwin
			 ? DARWIN_MAP_PRIV_ANON | (noreserve ? DARWIN_MAP_NORESERVE : 0u)
			 : LINUX_MAP_PRIV_ANON | (noreserve ? LINUX_MAP_NORESERVE : 0u));
	emit(C, fn, a64_movn(1, A64_X4, 0, 0));
	emit(C, fn, a64_movz(1, A64_X5, 0, 0));
	emit_os_call(C, fn, A64_LINUX_SYS_MMAP, "mmap");
	emit(C, fn, a64_cmp_imm(1, A64_X0, 0, 0));
	a64_emit_bcond_lbl(C, fn, A64_LT, fail);
}

/* sigprocmask(SIG_SETMASK, [sp + set], [sp + old]) in this thread. */
static void emit_setmask(struct a64_ctx *C, struct a64_fn *fn, uint32_t set, uint32_t old)
{
	a64_emit_mov_imm(C, fn, 0, A64_X0, C->is_darwin ? DARWIN_SIG_SETMASK : LINUX_SIG_SETMASK);
	emit(C, fn, a64_add_imm(1, A64_X1, A64_SP, set, 0));
	if (old == UINT32_MAX)
		emit(C, fn, a64_movz(1, A64_X2, 0, 0));
	else
		emit(C, fn, a64_add_imm(1, A64_X2, A64_SP, old, 0));
	emit(C, fn, a64_movz(1, A64_X3, 8, 0));   /* Linux: sizeof(sigset_t) */
	emit_os_call(C, fn, A64_LINUX_SYS_RT_SIGPROCMASK, "pthread_sigmask");
}

/* __gyr_thread_spawn (x0 the program's number, x1 the slot): the thread's
 * mapping [altstack][guard][stack][block], its block from the template and
 * the header, its data stacks, the signals blocked around the creation, and
 * the thread (clone3, or pthread_create); x0 = 0, or -errno with the
 * mappings unmapped. An ordinary function: x19-x26 saved. Frame: fp, lr,
 * x19-x26 at [sp, #16..80), the masks at 80 and 88, the clone_args or the
 * pthread attribute at [sp, #96..208). */
#define SP_FRAME 208u
static void emit_thread_spawn_helper(struct a64_ctx *C)
{
	const struct ds_info *ds = C->ir->p ? C->ir->p->stacks : NULL;
	uint32_t entry = a64_need_helper(C, A64H_THREAD_ENTRY);
	uint32_t memcpy_h = a64_need_helper(C, A64H_MEMCPY);
	struct a64_fn *fn = helper_fn(C, A64H_THREAD_SPAWN, "__gyr_thread_spawn");
	uint64_t page = page_of(C), guard = a64_align_up64(A64_STACK_GUARD, page);
	uint64_t alt = a64_align_up64(A64_ALTSTACK_SIZE, page);
	uint32_t found = a64_label_new(C, fn), out = a64_label_new(C, fn);
	uint32_t nomem = a64_label_new(C, fn), unmap = a64_label_new(C, fn);
	uint32_t no_ds = a64_label_new(C, fn), made = a64_label_new(C, fn);
	fn->stack_frame = SP_FRAME;

	emit(C, fn, a64_stp_pre(1, A64_FP, A64_LR, A64_SP, -(int32_t)SP_FRAME));
	emit(C, fn, a64_mov_sp(1, A64_FP, A64_SP));
	emit(C, fn, a64_stp(1, A64_X19, A64_X20, A64_SP, 16));
	emit(C, fn, a64_stp(1, A64_X21, A64_X22, A64_SP, 32));
	emit(C, fn, a64_stp(1, A64_X23, A64_X24, A64_SP, 48));
	emit(C, fn, a64_stp(1, A64_X25, A64_X26, A64_SP, 64));
	emit(C, fn, a64_mov_reg(1, A64_X20, A64_X1));
	/* x19 = the descriptor, x25 = the entry, by the program's number */
	for (uint32_t k = 1; k <= C->nthreads; k++) {
		const struct ir_func *e = C->ir->thread_entry[k];
		if (!e || e->mark >= C->ir->nfuncs || C->fn_sym[e->mark] == UINT32_MAX)
			continue;
		uint32_t next = a64_label_new(C, fn);
		emit(C, fn, a64_cmp_imm(1, A64_X0, k, 0));
		a64_emit_bcond_lbl(C, fn, A64_NE, next);
		a64_emit_adrp_add(C, fn, A64_X19, C->tdesc_sym[k], 0);
		a64_emit_adrp_add(C, fn, A64_X25, C->fn_sym[e->mark], 0);
		a64_emit_b_lbl(C, fn, found);
		a64_label_place(fn, next);
	}
	emit(C, fn, a64_movn(1, A64_X0, 21, 0));   /* -EINVAL: no such program */
	a64_emit_b_lbl(C, fn, out);

	a64_label_place(fn, found);
	emit(C, fn, a64_movz(1, A64_X24, 0, 0));          /* no data stacks yet */
	/* x22 = the mapping's length: altstack, guard, stack, block */
	emit(C, fn, a64_ldr_uimm(1, A64_X9, A64_X19, 0));
	emit(C, fn, a64_ldr_uimm(1, A64_X10, A64_X19, 8));
	emit(C, fn, a64_add_reg(1, A64_X22, A64_X9, A64_X10, A64_LSL, 0));
	a64_emit_add_imm(C, fn, A64_X22, A64_X22, (int64_t)(alt + guard), A64_X11);
	emit(C, fn, a64_mov_reg(1, A64_X1, A64_X22));
	emit_mmap_or(C, fn, 0, nomem);
	emit(C, fn, a64_mov_reg(1, A64_X21, A64_X0));
	/* the guard */
	a64_emit_add_imm(C, fn, A64_X0, A64_X21, (int64_t)alt, A64_X11);
	a64_emit_mov_imm(C, fn, 1, A64_X1, guard);
	emit(C, fn, a64_movz(1, A64_X2, 0, 0));
	emit_os_call(C, fn, A64_LINUX_SYS_MPROTECT, "mprotect");
	/* x23 = B, above the stack; the template after its header */
	emit(C, fn, a64_ldr_uimm(1, A64_X9, A64_X19, 0));
	a64_emit_add_imm(C, fn, A64_X23, A64_X21, (int64_t)(alt + guard), A64_X11);
	emit(C, fn, a64_add_reg(1, A64_X23, A64_X23, A64_X9, A64_LSL, 0));
	emit(C, fn, a64_add_imm(1, A64_X0, A64_X23, A64_THREAD_HEADER, 0));
	emit(C, fn, a64_add_imm(1, A64_X1, A64_X19, 48, 0));
	emit(C, fn, a64_ldr_uimm(1, A64_X2, A64_X19, 16));
	a64_emit_bl_sym(C, fn, memcpy_h);
	emit(C, fn, a64_str_uimm(1, A64_X20, A64_X23, A64_TB_SLOT));
	a64_emit_add_imm(C, fn, A64_X9, A64_X21, (int64_t)alt, A64_X11);
	emit(C, fn, a64_str_uimm(1, A64_X9, A64_X23, A64_TB_GUARD));
	a64_emit_add_imm(C, fn, A64_X9, A64_X9, (int64_t)guard, A64_X11);
	emit(C, fn, a64_str_uimm(1, A64_X9, A64_X23, A64_TB_LOW));
	emit(C, fn, a64_str_uimm(1, A64_X23, A64_X23, A64_TB_TOP));
	emit(C, fn, a64_str_uimm(1, A64_X25, A64_X23, A64_TB_ENTRY));
	emit(C, fn, a64_ldr_uimm(1, A64_X9, A64_X19, 32));
	emit(C, fn, a64_str_uimm(1, A64_X9, A64_X23, A64_TB_PROG));
	emit(C, fn, a64_str_uimm(1, A64_X21, A64_X20, A64_SLOT_MAP));
	emit(C, fn, a64_str_uimm(1, A64_X22, A64_X20, A64_SLOT_MAP_LEN));
	emit(C, fn, a64_str_uimm(1, A64_XZR, A64_X20, A64_SLOT_DS));
	emit(C, fn, a64_str_uimm(1, A64_XZR, A64_X20, A64_SLOT_DS_LEN));
	/* its data stacks, their guards as _start makes main's */
	emit(C, fn, a64_ldr_uimm(1, A64_X1, A64_X19, 24));
	a64_emit_cbz_lbl(C, fn, 1, A64_X1, no_ds);
	emit_mmap_or(C, fn, 1, unmap);
	emit(C, fn, a64_mov_reg(1, A64_X24, A64_X0));
	emit(C, fn, a64_ldr_uimm(1, A64_X9, A64_X19, 24));
	emit(C, fn, a64_str_uimm(1, A64_X24, A64_X23, A64_TB_DS));
	emit(C, fn, a64_str_uimm(1, A64_X9, A64_X23, A64_TB_DS_LEN));
	emit(C, fn, a64_str_uimm(1, A64_X24, A64_X20, A64_SLOT_DS));
	emit(C, fn, a64_str_uimm(1, A64_X9, A64_X20, A64_SLOT_DS_LEN));
	for (uint32_t k = 0; ds && ds->guard && k < ds->ns; k++) {
		a64_emit_add_imm(C, fn, A64_X0, A64_X24, (int64_t)ds->s[k].guard_at, A64_X9);
		a64_emit_mov_imm(C, fn, 1, A64_X1, ds->guard);
		emit(C, fn, a64_movz(1, A64_X2, 0, 0));
		emit_os_call(C, fn, A64_LINUX_SYS_MPROTECT, "mprotect");
	}
	a64_label_place(fn, no_ds);
	/* every signal but the synchronous ones blocked while the thread is
	 * made: it starts, and stays, with them blocked (docs/threads.md §7) */
	a64_emit_mov_imm(C, fn, 1, A64_X9, C->is_darwin ? DARWIN_THREAD_MASK : LINUX_THREAD_MASK);
	emit(C, fn, a64_str_uimm(1, A64_X9, A64_SP, 80));
	emit(C, fn, a64_str_uimm(1, A64_XZR, A64_SP, 88));
	emit_setmask(C, fn, 80, 88);
	if (!C->is_darwin && !C->linux_pthreads) {
		/* clone3: struct clone_args at [sp, #96], 88 bytes */
		for (uint32_t o = 96; o < 96 + 88; o += 8)
			emit(C, fn, a64_str_uimm(1, A64_XZR, A64_SP, o));
		a64_emit_mov_imm(C, fn, 1, A64_X9, LINUX_CLONE_THREAD_FLAGS);
		emit(C, fn, a64_str_uimm(1, A64_X9, A64_SP, 96 + 0));
		emit(C, fn, a64_add_imm(1, A64_X9, A64_X20, A64_SLOT_TID, 0));
		emit(C, fn, a64_str_uimm(1, A64_X9, A64_SP, 96 + 16));     /* child_tid */
		emit(C, fn, a64_str_uimm(1, A64_X9, A64_SP, 96 + 24));     /* parent_tid */
		a64_emit_add_imm(C, fn, A64_X9, A64_X21, (int64_t)(alt + guard), A64_X11);
		emit(C, fn, a64_str_uimm(1, A64_X9, A64_SP, 96 + 40));     /* stack */
		emit(C, fn, a64_ldr_uimm(1, A64_X9, A64_X19, 0));
		emit(C, fn, a64_str_uimm(1, A64_X9, A64_SP, 96 + 48));     /* stack_size */
		emit(C, fn, a64_str_uimm(1, A64_X23, A64_SP, 96 + 56));    /* tls */
		emit(C, fn, a64_add_imm(1, A64_X0, A64_SP, 96, 0));
		emit(C, fn, a64_movz(1, A64_X1, 88, 0));
		a64_emit_mov_imm(C, fn, 1, A64_X8, A64_LINUX_SYS_CLONE3);
		emit(C, fn, a64_svc(0));
		a64_emit_cbnz_lbl(C, fn, 1, A64_X0, made);
		/* the new thread, on its stack (sp = B), its registers the
		 * parent's: the outermost frame, then its entry */
		emit(C, fn, a64_movz(1, A64_FP, 0, 0));
		emit(C, fn, a64_movz(1, A64_LR, 0, 0));
		emit(C, fn, a64_mov_reg(1, A64_X0, A64_X23));
		a64_emit_b_sym(C, fn, entry);
		a64_label_place(fn, made);
		emit(C, fn, a64_mov_reg(1, A64_X26, A64_X0));          /* tid, or -errno */
	} else {
		if (C->linux_pthreads) {
			/* Publish the completion futex before a fast worker can clear it. */
			emit(C, fn, a64_movz(0, A64_X9, 1, 0));
			emit(C, fn, a64_str_uimm(0, A64_X9, A64_X20, A64_SLOT_TID));
		} else {
			emit(C, fn, a64_add_imm(1, A64_X0, A64_SP, 96, 0));
			a64_emit_call_import(C, fn, "pthread_attr_init", NULL);
			emit(C, fn, a64_add_imm(1, A64_X0, A64_SP, 96, 0));
			a64_emit_add_imm(C, fn, A64_X1, A64_X21, (int64_t)(alt + guard), A64_X11);
			emit(C, fn, a64_ldr_uimm(1, A64_X2, A64_X19, 0));
			a64_emit_call_import(C, fn, "pthread_attr_setstack", NULL);
		}
		emit(C, fn, a64_add_imm(1, A64_X0, A64_X20, A64_SLOT_HANDLE, 0));
		if (C->linux_pthreads)
			emit(C, fn, a64_movz(1, A64_X1, 0, 0));   /* native pthread stack */
		else
			emit(C, fn, a64_add_imm(1, A64_X1, A64_SP, 96, 0));
		a64_emit_adrp_add(C, fn, A64_X2, entry, 0);
		emit(C, fn, a64_mov_reg(1, A64_X3, A64_X23));
		a64_emit_call_import(C, fn, "pthread_create", NULL);
		emit(C, fn, a64_neg_reg(0, A64_X26, A64_X0, A64_LSL, 0));
		emit(C, fn, a64_sxtw(A64_X26, A64_X26));             /* -errno, or 0 */
		if (C->is_darwin) {
			uint32_t failed = a64_label_new(C, fn);
			a64_emit_cbnz_lbl(C, fn, 1, A64_X26, failed);
			emit(C, fn, a64_movz(0, A64_X9, 1, 0));
			emit(C, fn, a64_str_uimm(0, A64_X9, A64_X20, A64_SLOT_TID));   /* joinable */
			a64_label_place(fn, failed);
			emit(C, fn, a64_add_imm(1, A64_X0, A64_SP, 96, 0));
			a64_emit_call_import(C, fn, "pthread_attr_destroy", NULL);
		}
	}
	/* the mask as it was */
	emit_setmask(C, fn, 88, UINT32_MAX);
	emit(C, fn, a64_cmp_imm(1, A64_X26, 0, 0));
	emit(C, fn, a64_csel(1, A64_X0, A64_X26, A64_XZR, A64_LT));
	a64_emit_bcond_lbl(C, fn, A64_GE, out);
	/* refused: what was mapped unmapped */
	{
		uint32_t keep_ds = a64_label_new(C, fn);
		a64_emit_cbz_lbl(C, fn, 1, A64_X24, keep_ds);
		emit(C, fn, a64_mov_reg(1, A64_X0, A64_X24));
		emit(C, fn, a64_ldr_uimm(1, A64_X1, A64_X19, 24));
		emit_os_call(C, fn, A64_LINUX_SYS_MUNMAP, "munmap");
		a64_label_place(fn, keep_ds);
		emit(C, fn, a64_mov_reg(1, A64_X0, A64_X21));
		emit(C, fn, a64_mov_reg(1, A64_X1, A64_X22));
		emit_os_call(C, fn, A64_LINUX_SYS_MUNMAP, "munmap");
		emit(C, fn, a64_mov_reg(1, A64_X0, A64_X26));
		a64_emit_b_lbl(C, fn, out);
	}
	a64_label_place(fn, unmap);   /* the data stacks' mmap failed */
	emit(C, fn, a64_mov_reg(1, A64_X0, A64_X21));
	emit(C, fn, a64_mov_reg(1, A64_X1, A64_X22));
	emit_os_call(C, fn, A64_LINUX_SYS_MUNMAP, "munmap");
	a64_label_place(fn, nomem);
	emit(C, fn, a64_movn(1, A64_X0, LINUX_ENOMEM - 1, 0));   /* -ENOMEM */
	a64_label_place(fn, out);
	emit(C, fn, a64_ldp(1, A64_X19, A64_X20, A64_SP, 16));
	emit(C, fn, a64_ldp(1, A64_X21, A64_X22, A64_SP, 32));
	emit(C, fn, a64_ldp(1, A64_X23, A64_X24, A64_SP, 48));
	emit(C, fn, a64_ldp(1, A64_X25, A64_X26, A64_SP, 64));
	emit(C, fn, a64_ldp_post(1, A64_FP, A64_LR, A64_SP, (int32_t)SP_FRAME));
	emit(C, fn, a64_ret(A64_LR));
}

/* A contained trap can bypass every worker frame, even from the alternate
 * signal stack. Keep the AAPCS64 nonvolatile registers on the pthread stack
 * and its saved sp in the last word of the 64-byte entry frame (B - 8). */
static void emit_pthread_enter(struct a64_ctx *C, struct a64_fn *fn)
{
	emit(C, fn, a64_sub_imm(1, A64_SP, A64_SP, 160, 0));
	for (int r = A64_X19; r <= A64_FP; r += 2)
		emit(C, fn, a64_stp(1, r, r + 1, A64_SP, 8 * (r - A64_X19)));
	for (int r = 8; r < 16; r += 2)
		emit(C, fn, a64_stp_fp(A64_FP_D, r, r + 1, A64_SP, 96 + 8 * (r - 8)));
	emit(C, fn, a64_mov_sp(1, A64_X9, A64_SP));
	emit(C, fn, a64_stur(1, A64_X9, A64_X0, -8));
	emit(C, fn, a64_mrs(A64_X9, A64_SYS_TPIDR_EL0));
	emit(C, fn, a64_str_uimm(1, A64_X0, A64_X9, LINUX_TLS_BLOCK));
	emit(C, fn, a64_mov_sp(1, A64_SP, A64_X0));
	emit(C, fn, a64_movz(1, A64_FP, 0, 0));
	emit(C, fn, a64_movz(1, A64_LR, 0, 0));
}

/* x21 = B, x22 = slot. Mirror CLONE_CHILD_CLEARTID for std.thread.ended,
 * then return directly to the pthread caller, including on a trap. */
static void emit_pthread_return(struct a64_ctx *C, struct a64_fn *fn)
{
	emit(C, fn, a64_add_imm(1, A64_X0, A64_X22, A64_SLOT_TID, 0));
	emit(C, fn, a64_stlr(0, A64_XZR, A64_X0));
	emit(C, fn, a64_movz(1, A64_X1, 1, 0));   /* FUTEX_WAKE */
	emit(C, fn, a64_movz(1, A64_X2, 1, 0));
	emit_os_call(C, fn, A64_LINUX_SYS_FUTEX, NULL);
	emit(C, fn, a64_ldur(1, A64_X9, A64_X21, -8));
	emit(C, fn, a64_mov_sp(1, A64_SP, A64_X9));
	emit(C, fn, a64_mrs(A64_X9, A64_SYS_TPIDR_EL0));
	emit(C, fn, a64_str_uimm(1, A64_XZR, A64_X9, LINUX_TLS_BLOCK));
	for (int r = 8; r < 16; r += 2)
		emit(C, fn, a64_ldp_fp(A64_FP_D, r, r + 1, A64_SP, 96 + 8 * (r - 8)));
	for (int r = A64_X19; r <= A64_FP; r += 2)
		emit(C, fn, a64_ldp(1, r, r + 1, A64_SP, 8 * (r - A64_X19)));
	emit(C, fn, a64_add_imm(1, A64_SP, A64_SP, 160, 0));
	emit(C, fn, a64_movz(1, A64_X0, 0, 0));
	emit(C, fn, a64_ret(A64_LR));
}

/* __gyr_thread_entry (x0 = B): establish the worker's stack and block,
 * install its alternate signal stack, then run its entry to state 2. */
static void emit_thread_entry_helper(struct a64_ctx *C)
{
	uint32_t ex = a64_need_helper(C, A64H_THREAD_EXIT);
	struct a64_fn *fn = helper_fn(C, A64H_THREAD_ENTRY, "__gyr_thread_entry");
	uint64_t alt = a64_align_up64(A64_ALTSTACK_SIZE, page_of(C));
	if (C->linux_pthreads)
		emit_pthread_enter(C, fn);
	fn->stack_frame = 64u;
	emit(C, fn, a64_stp_pre(1, A64_FP, A64_LR, A64_SP, -64));
	emit(C, fn, a64_mov_sp(1, A64_FP, A64_SP));
	emit(C, fn, a64_str_uimm(1, A64_X19, A64_SP, 16));
	emit(C, fn, a64_mov_reg(1, A64_X19, A64_X0));
	if (C->is_darwin) {
		if (C->bss_tkey_sym == UINT32_MAX)
			C->bss_tkey_sym = a64_add_bss(C, 8u, 8u);
		a64_emit_adrp_add(C, fn, A64_X9, C->bss_tkey_sym, 0);
		emit(C, fn, a64_ldr_uimm(1, A64_X0, A64_X9, 0));
		emit(C, fn, a64_mov_reg(1, A64_X1, A64_X19));
		a64_emit_call_import(C, fn, "pthread_setspecific", NULL);
	}
	/* sigaltstack: stack_t at [sp, #24] */
	emit(C, fn, a64_ldr_uimm(1, A64_X9, A64_X19, A64_TB_GUARD));
	a64_emit_add_imm(C, fn, A64_X9, A64_X9, -(int64_t)alt, A64_X11);
	a64_emit_mov_imm(C, fn, 1, A64_X10, alt);
	emit(C, fn, a64_str_uimm(1, A64_X9, A64_SP, 24));
	if (C->is_darwin) {   /* ss_sp, ss_size, ss_flags */
		emit(C, fn, a64_str_uimm(1, A64_X10, A64_SP, 32));
		emit(C, fn, a64_str_uimm(1, A64_XZR, A64_SP, 40));
	} else {             /* ss_sp, ss_flags, ss_size */
		emit(C, fn, a64_str_uimm(1, A64_XZR, A64_SP, 32));
		emit(C, fn, a64_str_uimm(1, A64_X10, A64_SP, 40));
	}
	emit(C, fn, a64_add_imm(1, A64_X0, A64_SP, 24, 0));
	emit(C, fn, a64_movz(1, A64_X1, 0, 0));
	emit_os_call(C, fn, A64_LINUX_SYS_SIGALTSTACK, "sigaltstack");
	if (C->flags & HOST_OPT_PROF)   /* the thread sampled (docs/prof.md §2) */
		a64_emit_bl_sym(C, fn, a64_need_helper(C, A64H_PROF_THREAD));
	emit(C, fn, a64_ldr_uimm(1, A64_X9, A64_X19, A64_TB_ENTRY));
	emit(C, fn, a64_blr(A64_X9));
	emit(C, fn, a64_mov_reg(1, A64_X1, A64_X0));
	emit(C, fn, a64_movz(1, A64_X0, 2, 0));
	a64_emit_bl_sym(C, fn, ex);
	emit(C, fn, a64_brk(1));
}

/* __gyr_thread_exit (x0 the state, x1 the result): the thread ends. The
 * result and the state into its slot (the state last, with release), one
 * byte to the slot's notify descriptor, then end the native thread. */
static void emit_thread_exit_helper(struct a64_ctx *C)
{
	struct a64_fn *fn = helper_fn(C, A64H_THREAD_EXIT, "__gyr_thread_exit");
	uint32_t main_thread = a64_label_new(C, fn), quiet = a64_label_new(C, fn);
	emit(C, fn, a64_mov_reg(1, A64_X19, A64_X0));
	emit(C, fn, a64_mov_reg(1, A64_X20, A64_X1));
	emit_worker_base(C, fn, A64_X21, A64_X9);
	a64_emit_cbz_lbl(C, fn, 1, A64_X21, main_thread);
	emit(C, fn, a64_ldr_uimm(1, A64_X22, A64_X21, A64_TB_SLOT));
	emit(C, fn, a64_str_uimm(1, A64_X20, A64_X22, A64_SLOT_RESULT));
	emit(C, fn, a64_ldr_uimm(0, A64_X23, A64_X22, A64_SLOT_NOTIFY));
	emit(C, fn, a64_stlr(0, A64_X19, A64_X22));   /* state, at offset 0 */
	a64_emit_cbz_lbl(C, fn, 0, A64_X23, quiet);
	emit(C, fn, a64_sub_imm(1, A64_SP, A64_SP, 16, 0));
	emit(C, fn, a64_strb_uimm(A64_XZR, A64_SP, 0));
	emit(C, fn, a64_sub_imm(0, A64_X0, A64_X23, 1, 0));
	emit(C, fn, a64_mov_sp(1, A64_X1, A64_SP));
	emit(C, fn, a64_movz(1, A64_X2, 1, 0));
	emit_os_call(C, fn, A64_LINUX_SYS_WRITE, "write");
	a64_label_place(fn, quiet);
	if (C->linux_pthreads) {
		emit_pthread_return(C, fn);
	} else {
		emit(C, fn, a64_movz(1, A64_X0, 0, 0));
		if (C->is_darwin)
			a64_emit_call_import(C, fn, "pthread_exit", NULL);
		else
			emit_os_call(C, fn, A64_LINUX_SYS_EXIT, NULL);
		emit(C, fn, a64_brk(1));
	}
	/* on main's thread: the process ends, as main's return does */
	a64_label_place(fn, main_thread);
	emit(C, fn, a64_movz(1, A64_X0, 0, 0));
	emit_exit(C, fn);
}

/* __gyr_thread_trapped (x0 the reason): on a contained thread the reason
 * into its slot and the thread ends with state 3; anywhere else it returns
 * (touching x9-x11 alone), and the trap is the process's. */
static void emit_thread_trapped_helper(struct a64_ctx *C)
{
	uint32_t ex = a64_need_helper(C, A64H_THREAD_EXIT);
	struct a64_fn *fn = helper_fn(C, A64H_THREAD_TRAPPED, "__gyr_thread_trapped");
	uint32_t no = a64_label_new(C, fn);
	emit_worker_base(C, fn, A64_X9, A64_X10);
	a64_emit_cbz_lbl(C, fn, 1, A64_X9, no);
	emit(C, fn, a64_ldr_uimm(1, A64_X10, A64_X9, A64_TB_SLOT));
	emit(C, fn, a64_ldr_uimm(0, A64_X11, A64_X10, A64_SLOT_FLAGS));
	emit(C, fn, a64_and_imm(0, A64_X11, A64_X11, 0));   /* w11 & 1: contained */
	a64_emit_cbz_lbl(C, fn, 0, A64_X11, no);
	emit(C, fn, a64_str_uimm(0, A64_X0, A64_X10, A64_SLOT_REASON));
	emit(C, fn, a64_movz(1, A64_X1, 0, 0));
	emit(C, fn, a64_movz(1, A64_X0, 3, 0));
	a64_emit_b_sym(C, fn, ex);
	a64_label_place(fn, no);
	emit(C, fn, a64_ret(A64_LR));
}

/* __gyr_thread_reap (x0 the slot): an ended thread's mappings unmapped.
 * An ordinary function. */
static void emit_thread_reap_helper(struct a64_ctx *C)
{
	struct a64_fn *fn = helper_fn(C, A64H_THREAD_REAP, "__gyr_thread_reap");
	fn->stack_frame = 32u;
	emit(C, fn, a64_stp_pre(1, A64_FP, A64_LR, A64_SP, -32));
	emit(C, fn, a64_mov_sp(1, A64_FP, A64_SP));
	emit(C, fn, a64_str_uimm(1, A64_X19, A64_SP, 16));
	emit(C, fn, a64_mov_reg(1, A64_X19, A64_X0));
	if (C->linux_pthreads) {
		/* The wake precedes the pthread's return. Join before unmapping. */
		uint32_t joined = a64_label_new(C, fn);
		emit(C, fn, a64_ldr_uimm(1, A64_X0, A64_X19, A64_SLOT_HANDLE));
		emit(C, fn, a64_movz(1, A64_X1, 0, 0));
		a64_emit_call_import(C, fn, "pthread_join", NULL);
		a64_emit_cbz_lbl(C, fn, 0, A64_X0, joined);
		emit(C, fn, a64_brk(1));
		a64_label_place(fn, joined);
	}
	for (int m = 0; m < 2; m++) {
		uint32_t skip = a64_label_new(C, fn);
		uint32_t at = m ? A64_SLOT_DS : A64_SLOT_MAP, len = m ? A64_SLOT_DS_LEN : A64_SLOT_MAP_LEN;
		emit(C, fn, a64_ldr_uimm(1, A64_X0, A64_X19, at));
		emit(C, fn, a64_ldr_uimm(1, A64_X1, A64_X19, len));
		a64_emit_cbz_lbl(C, fn, 1, A64_X0, skip);
		emit_os_call(C, fn, A64_LINUX_SYS_MUNMAP, "munmap");
		emit(C, fn, a64_str_uimm(1, A64_XZR, A64_X19, at));
		emit(C, fn, a64_str_uimm(1, A64_XZR, A64_X19, len));
		a64_label_place(fn, skip);
	}
	emit(C, fn, a64_ldr_uimm(1, A64_X19, A64_SP, 16));
	emit(C, fn, a64_ldp_post(1, A64_FP, A64_LR, A64_SP, 32));
	emit(C, fn, a64_ret(A64_LR));
}

static void emit_ds_map(struct a64_ctx *C, struct a64_fn *fn);

/* __gyr_lib_start (docs/export.md §11.3): a library has no _start, so
 * the first call of an export reserves the data stacks as _start would
 * (emit_ds_map); the export's arguments, x0-x8 and d0-d7, kept across it. */
static void emit_lib_start_helper(struct a64_ctx *C)
{
	struct a64_fn *fn = helper_fn(C, A64H_LIB_START, "__gyr_lib_start");
	emit(C, fn, a64_stp_pre(1, A64_FP, A64_LR, A64_SP, -160));
	emit(C, fn, a64_mov_sp(1, A64_FP, A64_SP));
	for (int r = 0; r < 8; r += 2)
		emit(C, fn, a64_stp(1, r, r + 1, A64_SP, 16 + 8 * r));
	emit(C, fn, a64_str_uimm(1, A64_X8, A64_SP, 80));
	for (int r = 0; r < 8; r += 2)
		emit(C, fn, a64_stp_fp(A64_FP_D, r, r + 1, A64_SP, 96 + 8 * r));
	emit_ds_map(C, fn);
	for (int r = 0; r < 8; r += 2)
		emit(C, fn, a64_ldp_fp(A64_FP_D, r, r + 1, A64_SP, 96 + 8 * r));
	emit(C, fn, a64_ldr_uimm(1, A64_X8, A64_SP, 80));
	for (int r = 0; r < 8; r += 2)
		emit(C, fn, a64_ldp(1, r, r + 1, A64_SP, 16 + 8 * r));
	emit(C, fn, a64_ldp_post(1, A64_FP, A64_LR, A64_SP, 160));
	emit(C, fn, a64_ret(A64_LR));
}

void a64_emit_helpers(struct a64_ctx *C)
{
	/* A helper may ask for another (the handler for the trap), so go round
	 * until every helper asked for has its function. */
	uint8_t done[A64H__COUNT];
	memset(done, 0, sizeof done);
	for (;;) {
		int any = 0;
		for (int h = 0; h < A64H__COUNT; h++) {
			if (!C->helper_used[h] || done[h])
				continue;
			done[h] = 1;
			any = 1;
			switch ((enum a64_helper)h) {
			case A64H_TRAP:
				emit_trap_helper(C);
				break;
			case A64H_MEMCPY:
				emit_memcpy_helper(C);
				break;
			case A64H_MEMSET:
				emit_memset_helper(C);
				break;
			case A64H_MEMCMP:
				emit_memcmp_helper(C);
				break;
			case A64H_ROOT_CHECK:
				emit_root_check_helper(C);
				break;
			case A64H_ROOT_WHERE:
				emit_root_where_helper(C);
				break;
			case A64H_SIGSEGV:
				emit_sigsegv_helper(C);
				break;
			case A64H_STATICS:
				emit_statics_helper(C);
				break;
			case A64H_EXIT:
				emit_exit_helper(C);
				break;
			case A64H_BENCH:
				emit_bench_helper(C);
				break;
			case A64H_STACKS:
				emit_stacks_helper(C);
				break;
			case A64H_SIGMASK:
				emit_sigmask_helper(C);
				break;
			case A64H_SIGRETURN:
				emit_sigreturn_helper(C);
				break;
			case A64H_CPU:
				emit_cpu_helper(C);
				break;
			case A64H_THREAD_SPAWN:
				emit_thread_spawn_helper(C);
				break;
			case A64H_THREAD_ENTRY:
				emit_thread_entry_helper(C);
				break;
			case A64H_THREAD_EXIT:
				emit_thread_exit_helper(C);
				break;
			case A64H_THREAD_TRAPPED:
				emit_thread_trapped_helper(C);
				break;
			case A64H_THREAD_REAP:
				emit_thread_reap_helper(C);
				break;
			case A64H_LIB_START:
				emit_lib_start_helper(C);
				break;
			case A64H_PROF_START: case A64H_PROF_SIG: case A64H_PROF_DUMP:
			case A64H_PROF_THREAD: case A64H_PROF_TERM: case A64H_PROF_PUT:
			case A64H_PROF_TEXT:
				a64_prof_helper(C, (enum a64_helper)h);   /* docs/prof.md §2 */
				break;
			case A64H__COUNT:
				break;
			}
		}
		if (!any)
			break;
	}
}

/* ---- _start ---------------------------------------------------------------- */

/* Parses the decimal string at x10 into the selected test index. */
static void emit_parse_test_case(struct a64_ctx *C, struct a64_fn *fn)
{
	uint32_t loop = a64_label_new(C, fn), end = a64_label_new(C, fn);
	emit(C, fn, a64_movz(1, A64_X11, 0, 0));
	a64_emit_mov_imm(C, fn, 1, A64_X13, 10);
	a64_label_place(fn, loop);
	emit(C, fn, a64_ldrb_uimm(A64_X12, A64_X10, 0));
	emit(C, fn, a64_add_imm(1, A64_X10, A64_X10, 1, 0));
	emit(C, fn, a64_sub_imm(0, A64_X12, A64_X12, '0', 0));
	emit(C, fn, a64_cmp_imm(0, A64_X12, 9, 0));
	a64_emit_bcond_lbl(C, fn, A64_HI, end);
	emit(C, fn, a64_madd(1, A64_X11, A64_X11, A64_X13, A64_X12));
	a64_emit_b_lbl(C, fn, loop);
	a64_label_place(fn, end);
	a64_emit_adrp_add(C, fn, A64_X9, C->bss_test_case_sym, 0);
	emit(C, fn, a64_str_uimm(0, A64_X11, A64_X9, 0));
}

static uint64_t page_of(const struct a64_ctx *C)
{
	return C->hm->page_size ? C->hm->page_size : (C->is_darwin ? 16384u : 4096u);
}

/* x0 = mmap(NULL, x1, read and write, private and anonymous, -1, 0), and
 * MAP_NORESERVE with noreserve; a failure is the trap of reason stack. */
static void emit_mmap_x1(struct a64_ctx *C, struct a64_fn *fn, int noreserve)
{
	uint32_t ok = a64_label_new(C, fn);
	emit(C, fn, a64_movz(1, A64_X0, 0, 0));
	a64_emit_mov_imm(C, fn, 0, A64_X2, C->is_darwin ? DARWIN_PROT_RW : LINUX_PROT_RW);
	a64_emit_mov_imm(C, fn, 0, A64_X3, C->is_darwin
			 ? DARWIN_MAP_PRIV_ANON | (noreserve ? DARWIN_MAP_NORESERVE : 0u)
			 : LINUX_MAP_PRIV_ANON | (noreserve ? LINUX_MAP_NORESERVE : 0u));
	emit(C, fn, a64_movn(1, A64_X4, 0, 0)); /* fd -1 */
	emit(C, fn, a64_movz(1, A64_X5, 0, 0));
	emit_os_call(C, fn, A64_LINUX_SYS_MMAP, "mmap");
	/* Linux returns -errno, Darwin MAP_FAILED (-1): negative either way. */
	emit(C, fn, a64_cmp_imm(1, A64_X0, 0, 0));
	a64_emit_bcond_lbl(C, fn, A64_GE, ok);
	a64_emit_mov_imm(C, fn, 0, A64_X0, IRT_STACK);
	a64_emit_bl_sym(C, fn, a64_need_helper(C, A64H_TRAP));
	a64_label_place(fn, ok);
}

/* The data stacks' reservations (docs/host.md §13.1): one mapping, its
 * pages committed as they are touched (MAP_NORESERVE), its base and size in
 * __gyr_ds, and the guard above each stack the front end laid out
 * (docs/stacks.md §5) made PROT_NONE. */
static void emit_ds_map(struct a64_ctx *C, struct a64_fn *fn)
{
	const struct ds_info *ds = C->ir->p ? C->ir->p->stacks : NULL;
	uint64_t page = page_of(C);
	uint64_t len = ds ? ds->region : 0;   /* not the static's type: it may pass 4 GiB */
	len = a64_align_up64(len ? len : 1u, page);

	C->img->ds_region = len;
	C->img->ds_guard = ds && ds->guard ? ds->guard : 0;
	C->img->ds_guards = ds && ds->guard ? ds->ns : 0;
	a64_emit_mov_imm(C, fn, 1, A64_X1, len);
	emit_mmap_x1(C, fn, 1);
	a64_emit_adrp_add(C, fn, A64_X9, C->bss_ds_base_sym, 0);
	emit(C, fn, a64_str_uimm(1, A64_X0, A64_X9, 0));
	a64_emit_mov_imm(C, fn, 1, A64_X10, len);
	emit(C, fn, a64_str_uimm(1, A64_X10, A64_X9, 8));
	for (uint32_t k = 0; ds && ds->guard && k < ds->ns; k++) {
		a64_emit_adrp_add(C, fn, A64_X9, C->bss_ds_base_sym, 0);
		emit(C, fn, a64_ldr_uimm(1, A64_X0, A64_X9, 0));
		a64_emit_add_imm(C, fn, A64_X0, A64_X0, (int64_t)ds->s[k].guard_at, A64_X9);
		a64_emit_mov_imm(C, fn, 1, A64_X1, ds->guard);
		emit(C, fn, a64_movz(1, A64_X2, 0, 0)); /* PROT_NONE */
		emit_os_call(C, fn, A64_LINUX_SYS_MPROTECT, "mprotect");
	}
}

/* --check-roots (docs/host.md §13.2): a stack of main's own, its mapping
 * length and its top's offset in it read from the two words a64_finish_stack
 * patches; __gyr_stack = {guard, its lowest byte, its top}; the guard
 * PROT_NONE; x19 = the stack _start was given, sp = the new top. */
static void emit_main_stack(struct a64_ctx *C, struct a64_fn *fn)
{
	uint8_t zero[16] = {0};
	C->stack_need_sym = a64_add_rodata(C, zero, sizeof zero, 8u);
	if (C->bss_stack_sym == UINT32_MAX)
		C->bss_stack_sym = a64_add_bss(C, 24u, 8u);
	uint64_t guard = a64_align_up64(A64_STACK_GUARD, page_of(C));

	a64_emit_adrp_add(C, fn, A64_X9, C->stack_need_sym, 0);
	emit(C, fn, a64_ldr_uimm(1, A64_X1, A64_X9, 0));
	emit_mmap_x1(C, fn, 0);
	a64_emit_adrp_add(C, fn, A64_X9, C->bss_stack_sym, 0);
	emit(C, fn, a64_str_uimm(1, A64_X0, A64_X9, 0));
	a64_emit_add_imm(C, fn, A64_X10, A64_X0, (int64_t)guard, A64_X11);
	emit(C, fn, a64_str_uimm(1, A64_X10, A64_X9, 8));
	a64_emit_adrp_add(C, fn, A64_X11, C->stack_need_sym, 0);
	emit(C, fn, a64_ldr_uimm(1, A64_X11, A64_X11, 8));
	emit(C, fn, a64_add_reg(1, A64_X11, A64_X0, A64_X11, A64_LSL, 0));
	emit(C, fn, a64_str_uimm(1, A64_X11, A64_X9, 16));
	a64_emit_mov_imm(C, fn, 1, A64_X1, guard);
	emit(C, fn, a64_movz(1, A64_X2, 0, 0)); /* PROT_NONE */
	emit_os_call(C, fn, A64_LINUX_SYS_MPROTECT, "mprotect");
	emit(C, fn, a64_mov_sp(1, A64_X19, A64_SP));
	a64_emit_adrp_add(C, fn, A64_X9, C->bss_stack_sym, 0);
	emit(C, fn, a64_ldr_uimm(1, A64_X10, A64_X9, 16));
	emit(C, fn, a64_add_imm(1, A64_SP, A64_X10, 0, 0));
}

/* ---- the main stack's bound (docs/host.md §13.2) ---------------------------- */

#define STACK_INF UINT64_MAX

/* The bound of a C call through import sym: an extern "C" function's
 * #[stack_bound] (or [c] stack_bound, else 64 KB) and the deepest
 * #[c_callback] below it; a manifest's import 64 KB; the runtime's own
 * system-call stubs A64_RT_IMPORT_STACK. */
static uint64_t import_bound(struct a64_ctx *C, const struct a64_fn *caller, uint32_t sym,
			     uint64_t callbacks)
{
	/* Linux helpers only import pthread_create and pthread_join. They
	 * need the full C call allowance even if only workers call user C. */
	if (C->linux_pthreads && caller->is_helper)
		return CABI_STACK_HOST;
	for (uint32_t i = 0; i < C->ir->nfuncs; i++) {
		struct ir_func *f = C->ir->funcs[i];
		if ((f->flags & IRF_EXTERN) && C->fn_sym[i] == sym)
			return (uint64_t)cabi_stack_bound(C->ir->p, f) +
			       ((f->flags & IRF_CLEAF) ? 0 : callbacks);
	}
	if (caller->is_helper || caller->is_start)
		return A64_RT_IMPORT_STACK;
	return CABI_STACK_HOST;
}

/* The deepest stack below function fi's entry, its frame included;
 * STACK_INF for a cycle or a call through a function value. state: 0 not
 * seen, 1 on the path, 2 done (depth[fi]). */
static uint64_t fn_depth(struct a64_ctx *C, uint32_t fi, uint8_t *state, uint64_t *depth,
			 uint64_t callbacks, int level)
{
	if (state[fi] == 2)
		return depth[fi];
	if (state[fi] == 1 || level > 4096)
		return STACK_INF;
	state[fi] = 1;
	const struct a64_fn *fn = &C->fns[fi];
	uint64_t below = 0;
	int inf = fn->indirect;
	for (uint32_t i = 0; i < fn->nfixups && !inf; i++) {
		const struct a64_fixup *fx = &fn->fixups[i];
		uint64_t d = 0;
		if ((fx->kind == A64FX_BL26_SYM || fx->kind == A64FX_B26_SYM) && fx->target < C->nsyms &&
		    C->syms[fx->target].kind == A64SYM_FUNC && C->syms[fx->target].idx < C->nfns) {
			d = fn_depth(C, C->syms[fx->target].idx, state, depth, callbacks, level + 1);
		} else if (fx->kind == A64FX_ADRP_LDR_GOT && fx->target < C->nsyms &&
			   C->syms[fx->target].kind == A64SYM_GOT) {
			d = import_bound(C, fn, fx->target, callbacks);
		} else {
			continue;
		}
		if (d == STACK_INF)
			inf = 1;
		else if (d > below)
			below = d;
	}
	state[fi] = 2;
	depth[fi] = inf ? STACK_INF : fn->stack_frame + below;
	return depth[fi];
}

uint64_t a64_stack_bound(struct a64_ctx *C)
{
	if (C->start_fn_idx == UINT32_MAX)
		return 0;
	uint8_t *state = arena_alloc(C->a, C->nfns + 1u);
	uint64_t *depth = arena_alloc(C->a, (C->nfns + 1u) * sizeof *depth);
	memset(state, 0, C->nfns + 1u);
	/* the #[c_callback] functions C may call on top of its bound */
	uint64_t callbacks = 0;
	for (uint32_t i = 0; i < C->ir->nfuncs; i++)
		if ((C->ir->funcs[i]->flags & IRF_CCALLBACK) && C->fn_idx[i] != UINT32_MAX) {
			uint64_t d = fn_depth(C, C->fn_idx[i], state, depth, 0, 0);
			if (d == STACK_INF)
				return 0;
			if (d > callbacks)
				callbacks = d;
		}
	memset(state, 0, C->nfns + 1u);
	/* a signal's handler on top of anything, with the kernel's frame
	 * (docs/host.md §16): the deepest one, since they do not nest */
	uint64_t sigs = 0;
	for (uint32_t k = 0; k < C->ir->nvectors; k++) {
		const struct ir_vector *v = &C->ir->vectors[k];
		if (!C->sigmask || !v->fn || v->fn->mark >= C->ir->nfuncs ||
		    C->fn_idx[v->fn->mark] == UINT32_MAX)
			continue;
		uint64_t d = fn_depth(C, C->fn_idx[v->fn->mark], state, depth, callbacks, 0);
		if (d == STACK_INF)
			return 0;
		if (d + A64_SIGFRAME_STACK > sigs)
			sigs = d + A64_SIGFRAME_STACK;
	}
	/* what _start calls on main's stack: main, and the statics after it */
	uint64_t need = 0;
	const struct a64_fn *sf = &C->fns[C->start_fn_idx];
	for (uint32_t i = 0; i < sf->nfixups; i++) {
		const struct a64_fixup *fx = &sf->fixups[i];
		if (fx->kind != A64FX_BL26_SYM || fx->target >= C->nsyms ||
		    C->syms[fx->target].kind != A64SYM_FUNC || C->syms[fx->target].idx >= C->nfns)
			continue;
		uint32_t fi = C->syms[fx->target].idx;
		if (C->helper_used[A64H_TRAP] && fi == C->syms[C->helper_sym[A64H_TRAP]].idx)
			continue;   /* a failed mmap's trap, on the stack _start was given */
		uint64_t d = fn_depth(C, fi, state, depth, callbacks, 0);
		if (d == STACK_INF)
			return 0;
		if (d > need)
			need = d;
	}
	return need + sigs;
}

void a64_export_depths(struct a64_ctx *C)
{
	uint8_t *state = arena_alloc(C->a, C->nfns + 1u);
	uint64_t *depth = arena_alloc(C->a, (C->nfns + 1u) * sizeof *depth);
	memset(state, 0, C->nfns + 1u);
	for (uint32_t i = 0; i < C->nfns; i++)
		if (C->fns[i].is_export)
			C->fns[i].depth = fn_depth(C, i, state, depth, 0, 0);
}

/* Each thread program's stack into its descriptor's first word: the bound
 * of what its entry calls, A64_STACK_MARGIN and what the runtime keeps
 * below the entry, a page multiple; A64_STACK_DEFAULT when unbounded
 * (docs/threads.md §7). */
static void finish_threads(struct a64_ctx *C)
{
	uint64_t page = page_of(C), guard = a64_align_up64(A64_STACK_GUARD, page);
	for (uint32_t k = 1; k <= C->nthreads; k++) {
		const struct ir_func *e = C->ir->thread_entry[k];
		uint64_t d = STACK_INF;
		if (e && e->mark < C->ir->nfuncs && C->fn_idx[e->mark] != UINT32_MAX) {
			uint8_t *state = arena_alloc(C->a, C->nfns + 1u);
			uint64_t *depth = arena_alloc(C->a, (C->nfns + 1u) * sizeof *depth);
			memset(state, 0, C->nfns + 1u);
			d = fn_depth(C, C->fn_idx[e->mark], state, depth, 0, 0);
		}
		uint64_t bound = d == STACK_INF ? 0 : d;
		uint64_t need = bound ? bound + A64_STACK_MARGIN + A64_THREAD_RT_STACK : A64_STACK_DEFAULT;
		uint64_t s = a64_align_up64(need, page);
		if (C->tdesc_sym[k] != UINT32_MAX) {
			uint8_t *at = C->extra_ro + C->syms[C->tdesc_sym[k]].idx;
			for (int b = 0; b < 8; b++)
				at[b] = (uint8_t)(s >> (8 * b));
		}
		C->img->threads[k - 1].bound = bound;
		C->img->threads[k - 1].stack = s;
		C->img->threads[k - 1].guard = guard;
	}
}

void a64_finish_stack(struct a64_ctx *C)
{
	finish_threads(C);
	if (C->stack_need_sym == UINT32_MAX)
		return;
	uint64_t page = page_of(C), guard = a64_align_up64(A64_STACK_GUARD, page);
	uint64_t need = a64_stack_bound(C);
	need = need ? a64_align_up64(need + A64_STACK_MARGIN, 16u) : A64_STACK_DEFAULT;
	uint64_t words[2] = {guard + a64_align_up64(need, page), guard + need};
	C->img->stack_bound = a64_stack_bound(C);
	C->img->stack_size = need;
	C->img->stack_guard = guard;
	uint8_t *at = C->extra_ro + C->syms[C->stack_need_sym].idx;
	for (int w = 0; w < 2; w++)
		for (int b = 0; b < 8; b++)
			at[w * 8 + b] = (uint8_t)(words[w] >> (8 * b));
}

/* sigaltstack + sigaction(SIGSEGV), sigaction(SIGBUS) to __gyr_sigsegv.
 * A 64-byte frame: stack_t at [sp], struct sigaction at [sp, #32]. */
static void emit_guard_handler(struct a64_ctx *C, struct a64_fn *fn)
{
	uint32_t handler = a64_need_helper(C, A64H_SIGSEGV);
	if (C->bss_altstack_sym == UINT32_MAX)
		C->bss_altstack_sym = a64_add_bss(C, A64_ALTSTACK_SIZE, 16u);

	emit(C, fn, a64_sub_imm(1, A64_SP, A64_SP, 64, 0));
	a64_emit_adrp_add(C, fn, A64_X9, C->bss_altstack_sym, 0);
	a64_emit_mov_imm(C, fn, 1, A64_X10, A64_ALTSTACK_SIZE);
	emit(C, fn, a64_str_uimm(1, A64_X9, A64_SP, 0));
	if (C->is_darwin) {
		/* Darwin stack_t: ss_sp, ss_size, ss_flags */
		emit(C, fn, a64_str_uimm(1, A64_X10, A64_SP, 8));
		emit(C, fn, a64_str_uimm(1, A64_XZR, A64_SP, 16));
	} else {
		/* Linux stack_t: ss_sp, ss_flags, ss_size */
		emit(C, fn, a64_str_uimm(1, A64_XZR, A64_SP, 8));
		emit(C, fn, a64_str_uimm(1, A64_X10, A64_SP, 16));
	}
	emit(C, fn, a64_mov_sp(1, A64_X0, A64_SP));
	emit(C, fn, a64_movz(1, A64_X1, 0, 0));
	emit_os_call(C, fn, A64_LINUX_SYS_SIGALTSTACK, "sigaltstack");

	a64_emit_adrp_add(C, fn, A64_X9, handler, 0);
	emit(C, fn, a64_str_uimm(1, A64_X9, A64_SP, 32));
	if (C->is_darwin) {
		/* Darwin struct sigaction: handler, u32 sa_mask, i32 sa_flags */
		a64_emit_mov_imm(C, fn, 1, A64_X10,
				 (uint64_t)(DARWIN_SA_ONSTACK | DARWIN_SA_SIGINFO) << 32);
		emit(C, fn, a64_str_uimm(1, A64_X10, A64_SP, 40));
	} else {
		/* Linux struct sigaction: handler, flags, restorer, mask */
		a64_emit_mov_imm(C, fn, 1, A64_X10, LINUX_SA_ONSTACK | LINUX_SA_SIGINFO);
		emit(C, fn, a64_str_uimm(1, A64_X10, A64_SP, 40));
		emit(C, fn, a64_str_uimm(1, A64_XZR, A64_SP, 48));
		emit(C, fn, a64_str_uimm(1, A64_XZR, A64_SP, 56));
	}
	uint32_t sigs[2] = {C->is_darwin ? DARWIN_SIGSEGV : LINUX_SIGSEGV,
			    C->is_darwin ? DARWIN_SIGBUS : LINUX_SIGBUS};
	for (int k = 0; k < 2; k++) {
		a64_emit_mov_imm(C, fn, 0, A64_X0, sigs[k]);
		emit(C, fn, a64_add_imm(1, A64_X1, A64_SP, 32, 0));
		emit(C, fn, a64_movz(1, A64_X2, 0, 0));
		emit(C, fn, a64_movz(1, A64_X3, 8, 0)); /* Linux: sizeof(sigset_t) */
		emit_os_call(C, fn, A64_LINUX_SYS_RT_SIGACTION, "sigaction");
	}
	emit(C, fn, a64_add_imm(1, A64_SP, A64_SP, 64, 0));
}

/* Each #[isr(SIG)] fn the program binds installed as SIG's handler
 * (docs/host.md §16): rt_sigaction on Linux (SA_RESTORER, its return
 * __gyr_sigreturn), sigaction on macOS (whose _sigtramp returns for it);
 * the handled signals blocked while one runs, so that handlers do not nest,
 * as an MCU's ISRs do not. hal.host.HANDLED gets their set when the program
 * reads it. A 32-byte frame: the struct sigaction at [sp]. */
#define LINUX_SA_RESTORER 0x04000000u

static void emit_signal_handlers(struct a64_ctx *C, struct a64_fn *fn)
{
	if (!C->sigmask)
		return;
	emit(C, fn, a64_sub_imm(1, A64_SP, A64_SP, 32, 0));
	for (uint32_t k = 0; k < C->ir->nvectors; k++) {
		const struct ir_vector *v = &C->ir->vectors[k];
		if (!v->fn || v->number <= 0 || v->number > 64 || v->fn->mark >= C->ir->nfuncs ||
		    C->fn_sym[v->fn->mark] == UINT32_MAX)
			continue;
		a64_emit_adrp_add(C, fn, A64_X9, C->fn_sym[v->fn->mark], 0);
		emit(C, fn, a64_str_uimm(1, A64_X9, A64_SP, 0));
		if (C->is_darwin) {
			/* Darwin struct sigaction: handler, u32 sa_mask, i32 sa_flags */
			a64_emit_mov_imm(C, fn, 1, A64_X10, C->sigmask & 0xFFFFFFFFu);
			emit(C, fn, a64_str_uimm(1, A64_X10, A64_SP, 8));
		} else {
			/* Linux struct sigaction: handler, flags, restorer, mask */
			a64_emit_mov_imm(C, fn, 1, A64_X10, LINUX_SA_RESTORER);
			emit(C, fn, a64_str_uimm(1, A64_X10, A64_SP, 8));
			a64_emit_adrp_add(C, fn, A64_X10, a64_need_helper(C, A64H_SIGRETURN), 0);
			emit(C, fn, a64_str_uimm(1, A64_X10, A64_SP, 16));
			a64_emit_mov_imm(C, fn, 1, A64_X10, C->sigmask);
			emit(C, fn, a64_str_uimm(1, A64_X10, A64_SP, 24));
		}
		a64_emit_mov_imm(C, fn, 0, A64_X0, (uint64_t)v->number);
		emit(C, fn, a64_mov_sp(1, A64_X1, A64_SP));
		emit(C, fn, a64_movz(1, A64_X2, 0, 0));
		emit(C, fn, a64_movz(1, A64_X3, 8, 0)); /* Linux: sizeof(sigset_t) */
		emit_os_call(C, fn, A64_LINUX_SYS_RT_SIGACTION, "sigaction");
	}
	emit(C, fn, a64_add_imm(1, A64_SP, A64_SP, 32, 0));
	if (C->handled_sym != UINT32_MAX) {
		a64_emit_adrp_add(C, fn, A64_X9, C->handled_sym, 0);
		a64_emit_mov_imm(C, fn, 1, A64_X10, C->sigmask);
		emit(C, fn, a64_str_uimm(1, A64_X10, A64_X9, 0));
	}
}

static int main_returns_int(const struct a64_ctx *C)
{
	if (C->main_sym == UINT32_MAX)
		return 0;
	const struct a64_sym *s = &C->syms[C->main_sym];
	if (s->kind != A64SYM_FUNC || s->idx >= C->nfns)
		return 0;
	const struct ir_func *f = C->fns[s->idx].ir;
	if (!f || f->sret || !f->ret)
		return 0;
	const struct type *t = f->ret;
	if (t->kind == TY_BITS)
		t = t->a;
	return t && (t->kind == TY_INT || t->kind == TY_BOOL);
}

void a64_emit_start(struct a64_ctx *C)
{
	if (C->start_fn_idx == UINT32_MAX)
		return;
	int test = (C->flags & HOST_OPT_TEST) != 0;
	int ds = C->ir->nds > 0 && C->bss_ds_base_sym != UINT32_MAX;

	if (test) {
		if (C->bss_test_case_sym == UINT32_MAX)
			C->bss_test_case_sym = a64_add_bss(C, 8u, 8u);
		if (C->bss_test_verdict_sym == UINT32_MAX)
			C->bss_test_verdict_sym = a64_add_bss(C, 8u, 8u);
	}
	if (C->check_roots && C->bss_stack_sym == UINT32_MAX)
		C->bss_stack_sym = a64_add_bss(C, 24u, 8u);

	struct a64_fn *fn = &C->fns[C->start_fn_idx];

	if (C->is_darwin) {
		/* Called by dyld: a frame of its own (x19, which holds dyld's
		 * stack while main runs on its own, saved), x0 = argc, x1 = argv. */
		emit(C, fn, a64_stp_pre(1, A64_FP, A64_LR, A64_SP, C->check_roots ? -32 : -16));
		emit(C, fn, a64_mov_sp(1, A64_FP, A64_SP));
		if (C->check_roots)
			emit(C, fn, a64_stp(1, A64_X19, A64_X20, A64_SP, 16));
		/* argc, argv, envp as dyld calls main, for a program that reads
		 * hal.host.ARGS (docs/host.md §10.1) */
		if (C->args_sym != UINT32_MAX) {
			a64_emit_adrp_add(C, fn, A64_X9, C->args_sym, 0);
			emit(C, fn, a64_stp(1, A64_X0, A64_X1, A64_X9, 0));
			emit(C, fn, a64_str_uimm(1, A64_X2, A64_X9, 16));
		}
		if (test) {
			uint32_t noarg = a64_label_new(C, fn);
			emit(C, fn, a64_cmp_imm(1, A64_X0, 2, 0));
			a64_emit_bcond_lbl(C, fn, A64_LT, noarg);
			emit(C, fn, a64_ldr_uimm(1, A64_X10, A64_X1, 8));
			emit_parse_test_case(C, fn);
			a64_label_place(fn, noarg);
		}
	} else {
		/* The ELF entry: [sp] = argc, [sp, #8] = argv[0], ...; the
		 * outermost frame has fp = lr = 0. */
		emit(C, fn, a64_movz(1, A64_FP, 0, 0));
		emit(C, fn, a64_movz(1, A64_LR, 0, 0));
		/* argc at [sp], argv after it, envp after argv's NULL, for a
		 * program that reads hal.host.ARGS (docs/host.md §10.1) */
		if (C->args_sym != UINT32_MAX) {
			a64_emit_adrp_add(C, fn, A64_X9, C->args_sym, 0);
			emit(C, fn, a64_ldr_uimm(1, A64_X10, A64_SP, 0));
			emit(C, fn, a64_add_imm(1, A64_X11, A64_SP, 8, 0));
			emit(C, fn, a64_add_reg(1, A64_X12, A64_X11, A64_X10, A64_LSL, 3));
			emit(C, fn, a64_add_imm(1, A64_X12, A64_X12, 8, 0));
			emit(C, fn, a64_stp(1, A64_X10, A64_X11, A64_X9, 0));
			emit(C, fn, a64_str_uimm(1, A64_X12, A64_X9, 16));
		}
		if (test) {
			uint32_t noarg = a64_label_new(C, fn);
			emit(C, fn, a64_ldr_uimm(1, A64_X9, A64_SP, 0));
			emit(C, fn, a64_cmp_imm(1, A64_X9, 2, 0));
			a64_emit_bcond_lbl(C, fn, A64_LT, noarg);
			emit(C, fn, a64_ldr_uimm(1, A64_X10, A64_SP, 16));
			emit_parse_test_case(C, fn);
			a64_label_place(fn, noarg);
		}
	}

	/* the CPU's features (docs/simd.md §9): Linux's AT_HWCAP first, then
	 * the check of cpu.require's */
	uint32_t req = simd_baseline(C->ir->p) & ~1u;
	if (!C->is_darwin && (req || C->helper_sym[A64H_CPU] != UINT32_MAX))
		emit_find_hwcap(C, fn);
	if (req)
		emit_cpu_require(C, fn, req);

	if (ds)
		emit_ds_map(C, fn);
	if (C->is_darwin && C->nthreads) {   /* the threads' key (docs/threads.md §4) */
		if (C->bss_tkey_sym == UINT32_MAX)
			C->bss_tkey_sym = a64_add_bss(C, 8u, 8u);
		a64_emit_adrp_add(C, fn, A64_X0, C->bss_tkey_sym, 0);
		emit(C, fn, a64_movz(1, A64_X1, 0, 0));
		a64_emit_call_import(C, fn, "pthread_key_create", NULL);
	}
	/* a guard hit names its stack (docs/host.md §13.1, docs/threads.md §7) */
	if (ds || C->check_roots || C->nthreads || (C->flags & HOST_OPT_PROF))
		emit_guard_handler(C, fn);
	if (C->check_roots)
		emit_main_stack(C, fn);
	emit_signal_handlers(C, fn);
	if (C->flags & HOST_OPT_PROF)   /* the sampler (docs/prof.md §2) */
		a64_emit_bl_sym(C, fn, a64_need_helper(C, A64H_PROF_START));

	int bench = (C->flags & HOST_OPT_BENCH) && C->main_sym != UINT32_MAX;
	if (bench) {   /* the counter just before main (docs/tools.md §2.9) */
		if (C->bss_bench_sym == UINT32_MAX)
			C->bss_bench_sym = a64_add_bss(C, 8u, 8u);
		emit_counter(C, fn, A64_X9);
		a64_emit_adrp_add(C, fn, A64_X10, C->bss_bench_sym, 0);
		emit(C, fn, a64_str_uimm(1, A64_X9, A64_X10, 0));
	}
	if (C->main_sym != UINT32_MAX)
		a64_emit_bl_sym(C, fn, C->main_sym);
	if (C->flags & HOST_OPT_PROF) {   /* the samples, main's status kept */
		emit(C, fn, a64_str_pre(1, A64_X0, A64_SP, -16));
		a64_emit_bl_sym(C, fn, a64_need_helper(C, A64H_PROF_DUMP));
		emit(C, fn, a64_ldr_post(1, A64_X0, A64_SP, 16));
	}
	if (bench) {   /* and after it: the line, main's status kept */
		emit(C, fn, a64_str_pre(1, A64_X0, A64_SP, -16));
		a64_emit_bl_sym(C, fn, a64_need_helper(C, A64H_BENCH));
		emit(C, fn, a64_ldr_post(1, A64_X0, A64_SP, 16));
	}
	if (C->flags & HOST_OPT_STATICS) {
		/* main's status kept across the dump */
		emit(C, fn, a64_str_pre(1, A64_X0, A64_SP, -16));
		a64_emit_bl_sym(C, fn, a64_need_helper(C, A64H_STATICS));
		emit(C, fn, a64_ldr_post(1, A64_X0, A64_SP, 16));
	}

	if (test && ds)   /* the stacks line (docs/host.md §13.1) */
		a64_emit_bl_sym(C, fn, a64_need_helper(C, A64H_STACKS));

	/* The status: the verdict of a test image, main's integer, else 0. */
	if (test) {
		a64_emit_adrp_add(C, fn, A64_X9, C->bss_test_verdict_sym, 0);
		emit(C, fn, a64_ldrb_uimm(A64_X0, A64_X9, 0));
	} else if (!main_returns_int(C)) {
		emit(C, fn, a64_movz(0, A64_X0, 0, 0));
	}

	if (C->is_darwin) {
		if (C->check_roots) {
			emit(C, fn, a64_add_imm(1, A64_SP, A64_X19, 0, 0));   /* dyld's stack */
			emit(C, fn, a64_ldp(1, A64_X19, A64_X20, A64_SP, 16));
		}
		emit(C, fn, a64_ldp_post(1, A64_FP, A64_LR, A64_SP, C->check_roots ? 32 : 16));
		emit(C, fn, a64_ret(A64_LR));
	} else {
		emit_exit(C, fn);
	}
}
