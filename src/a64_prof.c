/* mote prof's runtime in an AArch64 profiling image (Phase 4, task 84;
 * docs/prof.md §2, §3): HOST_OPT_PROF.
 *
 *  - __mote_prof_start (from _start, before main): the sample buffer, the
 *    SIGPROF handler on the alternate stack, the source armed (the timer:
 *    setitimer(ITIMER_PROF); the perf source: perf_event_open for this
 *    thread, its overflow a signal), SIGTERM's handler;
 *  - __mote_prof_sig: the handler, which fills one record;
 *  - __mote_prof_dump: the samples written to fd 2 as docs/prof.md §3's
 *    lines (from _start when main returns, __mote_exit, __mote_trap and
 *    __mote_prof_term);
 *  - __mote_prof_thread (from __mote_thread_entry): SIGPROF let through on
 *    a new thread, and its own counter for the perf source;
 *  - __mote_prof_term: SIGTERM's handler, the dump, then status 143;
 *  - __mote_prof_put, __mote_prof_text: the dump's hex numbers and text
 *    into its 4 KiB buffer (x20 its base, x21 its length).
 *
 * The handler runs as the kernel calls it, (sig, info, ucontext), and
 * touches only x0-x17: macOS's _sigtramp keeps what it needs in the
 * callee-saved registers. */

#include "a64_impl.h"
#include "prof.h"

#include <string.h>

#define LX_SYS_FCNTL        25u
#define LX_SYS_SETITIMER    103u
#define LX_SYS_GETRUSAGE    165u
#define LX_SYS_GETPID       172u
#define LX_SYS_GETTID       178u
#define LX_SYS_PERF_OPEN    241u

#define SIG_TERM            15u
#define SIG_PROF            27u   /* the same number on Linux and Darwin */
#define ITIMER_PROF         2u
#define LX_SA_SIGINFO       0x4u
#define LX_SA_ONSTACK       0x08000000u
#define LX_SA_RESTART       0x10000000u
#define LX_SA_RESTORER      0x04000000u
#define DW_SA_ONSTACK       0x1u
#define DW_SA_RESTART       0x2u
#define DW_SA_SIGINFO       0x40u
#define LX_SIG_UNBLOCK      1u
#define DW_SIG_UNBLOCK      2u
#define F_SETFL_            4u
#define F_SETSIG_           10u
#define F_SETOWN_EX_        15u
#define O_ASYNC_            0x2000u
#define PERF_FLAG_HV_FREQ   ((1u << 6) | (1u << 10))   /* exclude_hv, freq */
#define PERF_EXCLUDE_KERNEL (1u << 5)

static void emit(struct a64_ctx *C, struct a64_fn *fn, uint32_t w)
{
	a64_emit(C, fn, w);
}

static void os_call(struct a64_ctx *C, struct a64_fn *fn, uint32_t linux_nr, const char *darwin_name)
{
	if (C->is_macos) {
		a64_emit_call_import(C, fn, darwin_name, NULL);
	} else {
		a64_emit_mov_imm(C, fn, 1, A64_X8, linux_nr);
		emit(C, fn, a64_svc(0));
	}
}

static struct a64_fn *prof_fn(struct a64_ctx *C, enum a64_helper h, const char *name)
{
	uint32_t idx = 0;
	struct a64_fn *fn = a64_new_fn(C, name, NULL, &idx);
	fn->is_helper = 1;
	C->syms[C->helper_sym[h]].idx = idx;
	return fn;
}

static uint32_t cb_sym(struct a64_ctx *C)
{
	if (C->bss_prof_sym == UINT32_MAX)
		C->bss_prof_sym = a64_add_bss(C, PROF_CB_SIZE, 16u);
	return C->bss_prof_sym;
}

static int perf(const struct a64_ctx *C)
{
	return !C->is_macos && C->ir->p && C->ir->p->prof_source == PROF_SRC_PERF;
}

static uint32_t rate(const struct a64_ctx *C)
{
	uint32_t r = C->ir->p ? C->ir->p->prof_rate : 0;
	return r ? r : PROF_RATE_DEFAULT;
}

static int binds(const struct a64_ctx *C, uint32_t sig)
{
	return (C->sigmask >> (sig - 1)) & 1u;
}

/* The task pointer's symbol (docs/prof.md §5), or UINT32_MAX. */
static uint32_t task_sym(const struct a64_ctx *C)
{
	const struct ir_static *s = C->ir->prof_task;
	if (!s || s->id >= C->nstatic_ids || C->static_of_id[s->id] == UINT32_MAX)
		return UINT32_MAX;
	return C->static_sym[C->static_of_id[s->id]];
}

/* sigaction(sig, {handler, flags}, NULL) with the struct at [sp + off]. */
static void emit_sigaction(struct a64_ctx *C, struct a64_fn *fn, uint32_t sig, uint32_t handler,
			   uint32_t off)
{
	a64_emit_adrp_add(C, fn, A64_X9, handler, 0);
	emit(C, fn, a64_str_uimm(1, A64_X9, A64_SP, off));
	if (C->is_macos) {   /* handler, u32 sa_mask, i32 sa_flags */
		a64_emit_mov_imm(C, fn, 1, A64_X10,
				 (uint64_t)(DW_SA_ONSTACK | DW_SA_RESTART | DW_SA_SIGINFO) << 32);
		emit(C, fn, a64_str_uimm(1, A64_X10, A64_SP, off + 8u));
	} else {             /* handler, flags, restorer, mask */
		a64_emit_mov_imm(C, fn, 1, A64_X10,
				 LX_SA_SIGINFO | LX_SA_ONSTACK | LX_SA_RESTART | LX_SA_RESTORER);
		emit(C, fn, a64_str_uimm(1, A64_X10, A64_SP, off + 8u));
		a64_emit_adrp_add(C, fn, A64_X10, a64_need_helper(C, A64H_SIGRETURN), 0);
		emit(C, fn, a64_str_uimm(1, A64_X10, A64_SP, off + 16u));
		emit(C, fn, a64_str_uimm(1, A64_XZR, A64_SP, off + 24u));
	}
	a64_emit_mov_imm(C, fn, 0, A64_X0, sig);
	emit(C, fn, a64_add_imm(1, A64_X1, A64_SP, off, 0));
	emit(C, fn, a64_movz(1, A64_X2, 0, 0));
	emit(C, fn, a64_movz(1, A64_X3, 8, 0)); /* Linux: sizeof(sigset_t) */
	os_call(C, fn, A64_LINUX_SYS_RT_SIGACTION, "sigaction");
}

/* setitimer(ITIMER_PROF, {us, us} or zeros, NULL), the itimerval at
 * [sp + off] (Darwin's timeval: a long and an int, padded: the same 16
 * bytes as Linux's for a value under a second). */
static void emit_setitimer(struct a64_ctx *C, struct a64_fn *fn, uint32_t us, uint32_t off)
{
	a64_emit_mov_imm(C, fn, 1, A64_X10, us);
	emit(C, fn, a64_str_uimm(1, A64_XZR, A64_SP, off));
	emit(C, fn, a64_str_uimm(1, A64_X10, A64_SP, off + 8u));
	emit(C, fn, a64_str_uimm(1, A64_XZR, A64_SP, off + 16u));
	emit(C, fn, a64_str_uimm(1, A64_X10, A64_SP, off + 24u));
	a64_emit_mov_imm(C, fn, 0, A64_X0, ITIMER_PROF);
	emit(C, fn, a64_add_imm(1, A64_X1, A64_SP, off, 0));
	emit(C, fn, a64_movz(1, A64_X2, 0, 0));
	os_call(C, fn, LX_SYS_SETITIMER, "setitimer");
}

/* The perf source for the calling thread (docs/prof.md §2.3): events x21
 * up to x22 tried in turn, each perf_event_open(attr at [sp + 64], 0, -1,
 * -1, 0) until one opens; then the counter's overflow made SIGPROF to this
 * thread. x0 = the descriptor, or -errno of the last refusal, and x21 the
 * event that opened. Uses [sp + 32 .. 128). */
static void emit_perf_open(struct a64_ctx *C, struct a64_fn *fn)
{
	uint32_t again = a64_label_new(C, fn), opened = a64_label_new(C, fn), done = a64_label_new(C, fn);
	a64_label_place(fn, again);
	for (uint32_t o = 64; o < 128; o += 16)
		emit(C, fn, a64_stp(1, A64_XZR, A64_XZR, A64_SP, (int32_t)o));
	/* type: event >> 1 is 0 (hardware) or 1 (software); size 64 (VER0) */
	emit(C, fn, a64_lsr_imm(1, A64_X9, A64_X21, 1));
	a64_emit_mov_imm(C, fn, 1, A64_X10, 64);
	emit(C, fn, a64_orr_reg(1, A64_X9, A64_X9, A64_X10, A64_LSL, 32));
	emit(C, fn, a64_str_uimm(1, A64_X9, A64_SP, 64));
	a64_emit_mov_imm(C, fn, 1, A64_X9, rate(C));             /* sample_freq */
	emit(C, fn, a64_str_uimm(1, A64_X9, A64_SP, 64 + 16));
	/* flags: exclude_hv, freq, and exclude_kernel for an odd event */
	emit(C, fn, a64_ubfx(1, A64_X9, A64_X21, 0, 1));
	emit(C, fn, a64_lsl_imm(1, A64_X9, A64_X9, 5));
	a64_emit_mov_imm(C, fn, 1, A64_X10, PERF_FLAG_HV_FREQ);
	emit(C, fn, a64_orr_reg(1, A64_X9, A64_X9, A64_X10, A64_LSL, 0));
	emit(C, fn, a64_str_uimm(1, A64_X9, A64_SP, 64 + 40));
	a64_emit_mov_imm(C, fn, 1, A64_X9, 1);                    /* wakeup_events */
	emit(C, fn, a64_str_uimm(0, A64_X9, A64_SP, 64 + 48));
	emit(C, fn, a64_add_imm(1, A64_X0, A64_SP, 64, 0));
	emit(C, fn, a64_movz(1, A64_X1, 0, 0));
	emit(C, fn, a64_movn(1, A64_X2, 0, 0));
	emit(C, fn, a64_movn(1, A64_X3, 0, 0));
	emit(C, fn, a64_movz(1, A64_X4, 0, 0));
	a64_emit_mov_imm(C, fn, 1, A64_X8, LX_SYS_PERF_OPEN);
	emit(C, fn, a64_svc(0));
	emit(C, fn, a64_cmp_imm(1, A64_X0, 0, 0));
	a64_emit_bcond_lbl(C, fn, A64_GE, opened);
	emit(C, fn, a64_add_imm(1, A64_X21, A64_X21, 1, 0));
	emit(C, fn, a64_cmp_reg(1, A64_X21, A64_X22, A64_LSL, 0));
	a64_emit_bcond_lbl(C, fn, A64_LS, again);
	a64_emit_b_lbl(C, fn, done);

	a64_label_place(fn, opened);
	emit(C, fn, a64_mov_reg(1, A64_X19, A64_X0));
	/* fcntl(fd, F_SETFL, O_ASYNC); fcntl(fd, F_SETSIG, SIGPROF) */
	a64_emit_mov_imm(C, fn, 0, A64_X1, F_SETFL_);
	a64_emit_mov_imm(C, fn, 1, A64_X2, O_ASYNC_);
	a64_emit_mov_imm(C, fn, 1, A64_X8, LX_SYS_FCNTL);
	emit(C, fn, a64_svc(0));
	emit(C, fn, a64_mov_reg(1, A64_X0, A64_X19));
	a64_emit_mov_imm(C, fn, 0, A64_X1, F_SETSIG_);
	a64_emit_mov_imm(C, fn, 1, A64_X2, SIG_PROF);
	emit(C, fn, a64_svc(0));
	/* fcntl(fd, F_SETOWN_EX, {F_OWNER_TID, gettid()}) at [sp + 32] */
	a64_emit_mov_imm(C, fn, 1, A64_X8, LX_SYS_GETTID);
	emit(C, fn, a64_svc(0));
	emit(C, fn, a64_lsl_imm(1, A64_X0, A64_X0, 32));          /* type 0, then pid */
	emit(C, fn, a64_str_uimm(1, A64_X0, A64_SP, 32));
	emit(C, fn, a64_mov_reg(1, A64_X0, A64_X19));
	a64_emit_mov_imm(C, fn, 0, A64_X1, F_SETOWN_EX_);
	emit(C, fn, a64_add_imm(1, A64_X2, A64_SP, 32, 0));
	a64_emit_mov_imm(C, fn, 1, A64_X8, LX_SYS_FCNTL);
	emit(C, fn, a64_svc(0));
	emit(C, fn, a64_mov_reg(1, A64_X0, A64_X19));
	a64_label_place(fn, done);
}

/* An ordinary function's frame of 128 bytes: fp, lr, x19-x22. */
static void enter128(struct a64_ctx *C, struct a64_fn *fn)
{
	fn->stack_frame = 128u;
	emit(C, fn, a64_stp_pre(1, A64_FP, A64_LR, A64_SP, -128));
	emit(C, fn, a64_mov_sp(1, A64_FP, A64_SP));
	emit(C, fn, a64_stp(1, A64_X19, A64_X20, A64_SP, 16));
	emit(C, fn, a64_stp(1, A64_X21, A64_X22, A64_SP, 48));
}

static void leave128(struct a64_ctx *C, struct a64_fn *fn)
{
	emit(C, fn, a64_ldp(1, A64_X19, A64_X20, A64_SP, 16));
	emit(C, fn, a64_ldp(1, A64_X21, A64_X22, A64_SP, 48));
	emit(C, fn, a64_ldp_post(1, A64_FP, A64_LR, A64_SP, 128));
	emit(C, fn, a64_ret(A64_LR));
}

/* "mote: prof refused ERRNO\n" (x0 = -errno) and status 125. */
static void emit_refused(struct a64_ctx *C, struct a64_fn *fn)
{
	static const char t[] = "\nmote: prof refused ";
	emit(C, fn, a64_neg_reg(1, A64_X22, A64_X0, A64_LSL, 0));
	if (C->bss_prof_out_sym == UINT32_MAX)
		C->bss_prof_out_sym = a64_add_bss(C, PROF_OUT_SIZE, 16u);
	a64_emit_adrp_add(C, fn, A64_X20, C->bss_prof_out_sym, 0);
	emit(C, fn, a64_movz(1, A64_X21, 0, 0));
	uint32_t s = a64_add_rodata(C, t, (uint32_t)(sizeof t - 1u), 1u);
	a64_emit_adrp_add(C, fn, A64_X0, s, 0);
	a64_emit_mov_imm(C, fn, 1, A64_X1, sizeof t - 1u);
	a64_emit_bl_sym(C, fn, a64_need_helper(C, A64H_PROF_TEXT));
	emit(C, fn, a64_mov_reg(1, A64_X0, A64_X22));
	a64_emit_mov_imm(C, fn, 1, A64_X1, '\n');
	a64_emit_bl_sym(C, fn, a64_need_helper(C, A64H_PROF_PUT));
	a64_emit_mov_imm(C, fn, 0, A64_X0, 2);
	emit(C, fn, a64_mov_reg(1, A64_X1, A64_X20));
	emit(C, fn, a64_mov_reg(1, A64_X2, A64_X21));
	os_call(C, fn, A64_LINUX_SYS_WRITE, "write");
	a64_emit_mov_imm(C, fn, 0, A64_X0, PROF_EXIT_REFUSED);
	os_call(C, fn, A64_LINUX_SYS_EXIT_GROUP, "_exit");
	emit(C, fn, a64_brk(1));
}

/* __mote_prof_start (docs/prof.md §2). */
static void emit_start(struct a64_ctx *C)
{
	uint32_t cb = cb_sym(C);
	uint32_t sig = a64_need_helper(C, A64H_PROF_SIG);
	struct a64_fn *fn = prof_fn(C, A64H_PROF_START, "__mote_prof_start");
	if (binds(C, SIG_PROF)) {   /* the profiler's signal is not the program's */
		error_plain("prof: the program handles SIGPROF (an #[isr(SIGPROF)] fn), the signal the "
			    "profiler samples with (docs/prof.md §2)");
		C->errors++;
	}
	enter128(C, fn);

	/* the buffer: PROF_SAMPLES records, committed as they are written */
	uint32_t mapped = a64_label_new(C, fn);
	emit(C, fn, a64_movz(1, A64_X0, 0, 0));
	a64_emit_mov_imm(C, fn, 1, A64_X1, (uint64_t)PROF_SAMPLES * PROF_RECORD);
	a64_emit_mov_imm(C, fn, 0, A64_X2, 3);   /* PROT_READ | PROT_WRITE */
	a64_emit_mov_imm(C, fn, 0, A64_X3, C->is_macos ? 0x1002u | 0x40u : 0x22u | 0x4000u);
	emit(C, fn, a64_movn(1, A64_X4, 0, 0));
	emit(C, fn, a64_movz(1, A64_X5, 0, 0));
	os_call(C, fn, A64_LINUX_SYS_MMAP, "mmap");
	emit(C, fn, a64_cmp_imm(1, A64_X0, 0, 0));
	a64_emit_bcond_lbl(C, fn, A64_GE, mapped);
	a64_emit_mov_imm(C, fn, 1, A64_X0, (uint64_t)-12);   /* ENOMEM */
	emit_refused(C, fn);
	a64_label_place(fn, mapped);
	a64_emit_adrp_add(C, fn, A64_X19, cb, 0);
	emit(C, fn, a64_str_uimm(1, A64_X0, A64_X19, PROF_CB_BUF));
	a64_emit_mov_imm(C, fn, 1, A64_X9, PROF_SAMPLES);
	emit(C, fn, a64_str_uimm(1, A64_X9, A64_X19, PROF_CB_CAP));
	/* main's thread: Linux's pid (its tid), Darwin's TSD base */
	if (C->is_macos) {
		emit(C, fn, a64_mrs(A64_X9, A64_SYS_TPIDRRO_EL0));
	} else {
		a64_emit_mov_imm(C, fn, 1, A64_X8, LX_SYS_GETPID);
		emit(C, fn, a64_svc(0));
		emit(C, fn, a64_mov_reg(1, A64_X9, A64_X0));
	}
	emit(C, fn, a64_str_uimm(1, A64_X9, A64_X19, PROF_CB_MAIN));
	a64_emit_mov_imm(C, fn, 1, A64_X9, perf(C) ? 0 : PROF_GOT_ITIMER);
	emit(C, fn, a64_str_uimm(1, A64_X9, A64_X19, PROF_CB_EVENT));

	emit_sigaction(C, fn, SIG_PROF, sig, 32);
	if (!binds(C, SIG_TERM))
		emit_sigaction(C, fn, SIG_TERM, a64_need_helper(C, A64H_PROF_TERM), 32);

	if (perf(C)) {
		uint8_t ev = C->ir->p->prof_event;
		a64_emit_mov_imm(C, fn, 1, A64_X21, ev == PROF_EV_CLOCK ? PROF_GOT_CLOCK : PROF_GOT_CYCLES);
		a64_emit_mov_imm(C, fn, 1, A64_X22,
				 ev == PROF_EV_CYCLES ? PROF_GOT_CYCLES_USER : PROF_GOT_CLOCK_USER);
		emit_perf_open(C, fn);
		uint32_t ok = a64_label_new(C, fn);
		emit(C, fn, a64_cmp_imm(1, A64_X0, 0, 0));
		a64_emit_bcond_lbl(C, fn, A64_GE, ok);
		emit_refused(C, fn);
		a64_label_place(fn, ok);
		a64_emit_adrp_add(C, fn, A64_X19, cb, 0);
		emit(C, fn, a64_str_uimm(1, A64_X21, A64_X19, PROF_CB_EVENT));
	} else {
		emit_setitimer(C, fn, 1000000u / rate(C), 32);
	}
	leave128(C, fn);
}

/* __mote_prof_thread (docs/prof.md §2): SIGPROF let through on this
 * thread, and for the perf source its own counter, the event main's got. */
static void emit_thread(struct a64_ctx *C)
{
	uint32_t cb = cb_sym(C);
	struct a64_fn *fn = prof_fn(C, A64H_PROF_THREAD, "__mote_prof_thread");
	enter128(C, fn);
	a64_emit_mov_imm(C, fn, 1, A64_X9, 1u << (SIG_PROF - 1));
	emit(C, fn, a64_str_uimm(1, A64_X9, A64_SP, 32));
	a64_emit_mov_imm(C, fn, 0, A64_X0, C->is_macos ? DW_SIG_UNBLOCK : LX_SIG_UNBLOCK);
	emit(C, fn, a64_add_imm(1, A64_X1, A64_SP, 32, 0));
	emit(C, fn, a64_movz(1, A64_X2, 0, 0));
	emit(C, fn, a64_movz(1, A64_X3, 8, 0));
	os_call(C, fn, A64_LINUX_SYS_RT_SIGPROCMASK, "pthread_sigmask");
	if (perf(C)) {
		a64_emit_adrp_add(C, fn, A64_X9, cb, 0);
		emit(C, fn, a64_ldr_uimm(1, A64_X21, A64_X9, PROF_CB_EVENT));
		emit(C, fn, a64_mov_reg(1, A64_X22, A64_X21));
		emit_perf_open(C, fn);   /* a refusal leaves the thread unsampled */
	}
	leave128(C, fn);
}

/* __mote_prof_sig(sig, info, ucontext): one record (docs/prof.md §2.4). */
static void emit_sig(struct a64_ctx *C)
{
	uint32_t cb = cb_sym(C), ts = task_sym(C);
	struct a64_fn *fn = prof_fn(C, A64H_PROF_SIG, "__mote_prof_sig");
	uint32_t out = a64_label_new(C, fn), take = a64_label_new(C, fn);
	uint32_t walk = a64_label_new(C, fn), done = a64_label_new(C, fn), notag = a64_label_new(C, fn);
	uint32_t low3 = 0;
	a64_encode_bitmask(7, 1, &low3);

	a64_emit_adrp_add(C, fn, A64_X9, cb, 0);
	emit(C, fn, a64_ldr_uimm(1, A64_X10, A64_X9, PROF_CB_STOP));
	a64_emit_cbnz_lbl(C, fn, 1, A64_X10, out);
	emit(C, fn, a64_add_imm(1, A64_X11, A64_X9, PROF_CB_NEXT, 0));
	a64_label_place(fn, take);
	emit(C, fn, a64_ldaxr(1, A64_X12, A64_X11));
	emit(C, fn, a64_add_imm(1, A64_X13, A64_X12, 1, 0));
	emit(C, fn, a64_stlxr(0, A64_X14, A64_X13, A64_X11));
	a64_emit_cbnz_lbl(C, fn, 0, A64_X14, take);
	emit(C, fn, a64_ldr_uimm(1, A64_X13, A64_X9, PROF_CB_CAP));
	emit(C, fn, a64_cmp_reg(1, A64_X12, A64_X13, A64_LSL, 0));
	a64_emit_bcond_lbl(C, fn, A64_HS, out);
	emit(C, fn, a64_ldr_uimm(1, A64_X10, A64_X9, PROF_CB_BUF));
	emit(C, fn, a64_add_reg(1, A64_X10, A64_X10, A64_X12, A64_LSL, 8));   /* × PROF_RECORD */

	if (C->is_macos) {   /* the mcontext's pointer, then fp, lr, pc */
		emit(C, fn, a64_ldr_uimm(1, A64_X11, A64_X2, 48));
		emit(C, fn, a64_ldr_uimm(1, A64_X3, A64_X11, 272));
		emit(C, fn, a64_ldr_uimm(1, A64_X4, A64_X11, 256));
		emit(C, fn, a64_ldr_uimm(1, A64_X5, A64_X11, 248));
	} else {             /* uc_mcontext at 176: regs[29], regs[30], sp, pc */
		emit(C, fn, a64_ldr_uimm(1, A64_X3, A64_X2, 440));
		emit(C, fn, a64_ldr_uimm(1, A64_X4, A64_X2, 424));
		emit(C, fn, a64_ldr_uimm(1, A64_X5, A64_X2, 416));
	}
	emit(C, fn, a64_stp(1, A64_X3, A64_X4, A64_X10, PROF_R_PC));
	if (C->is_macos) {
		emit(C, fn, a64_mrs(A64_X6, A64_SYS_TPIDRRO_EL0));
	} else {
		a64_emit_mov_imm(C, fn, 1, A64_X8, LX_SYS_GETTID);
		emit(C, fn, a64_svc(0));
		emit(C, fn, a64_mov_reg(1, A64_X6, A64_X0));
	}
	emit(C, fn, a64_str_uimm(1, A64_X6, A64_X10, PROF_R_TID));
	emit(C, fn, a64_movz(1, A64_X12, 0, 0));
	if (ts != UINT32_MAX) {
		a64_emit_adrp_add(C, fn, A64_X11, ts, 0);
		emit(C, fn, a64_ldr_uimm(1, A64_X11, A64_X11, 0));
		emit(C, fn, a64_str_uimm(1, A64_X11, A64_X10, PROF_R_TASK));
		a64_emit_cbz_lbl(C, fn, 1, A64_X11, notag);
		emit(C, fn, a64_ldrb_uimm(A64_X12, A64_X11, 0));
	} else {
		emit(C, fn, a64_str_uimm(1, A64_XZR, A64_X10, PROF_R_TASK));
	}
	a64_label_place(fn, notag);

	/* the frame-pointer chain: (saved fp, return address) records */
	emit(C, fn, a64_movz(1, A64_X6, 0, 0));
	emit(C, fn, a64_add_imm(1, A64_X7, A64_X10, PROF_R_FRAMES, 0));
	a64_label_place(fn, walk);
	a64_emit_cbz_lbl(C, fn, 1, A64_X5, done);
	emit(C, fn, a64_tst_imm(1, A64_X5, low3));
	a64_emit_bcond_lbl(C, fn, A64_NE, done);
	emit(C, fn, a64_cmp_imm(1, A64_X6, PROF_DEPTH, 0));
	a64_emit_bcond_lbl(C, fn, A64_HS, done);
	emit(C, fn, a64_ldp(1, A64_X13, A64_X14, A64_X5, 0));
	emit(C, fn, a64_str_reg(1, A64_X14, A64_X7, A64_X6, A64_UXTX, 1));
	emit(C, fn, a64_add_imm(1, A64_X6, A64_X6, 1, 0));
	emit(C, fn, a64_cmp_reg(1, A64_X13, A64_X5, A64_LSL, 0));
	a64_emit_bcond_lbl(C, fn, A64_LS, done);
	emit(C, fn, a64_sub_reg(1, A64_X15, A64_X13, A64_X5, A64_LSL, 0));
	a64_emit_mov_imm(C, fn, 1, A64_X16, PROF_FRAME_GAP);
	emit(C, fn, a64_cmp_reg(1, A64_X15, A64_X16, A64_LSL, 0));
	a64_emit_bcond_lbl(C, fn, A64_HS, done);
	emit(C, fn, a64_mov_reg(1, A64_X5, A64_X13));
	a64_emit_b_lbl(C, fn, walk);
	a64_label_place(fn, done);
	emit(C, fn, a64_orr_reg(1, A64_X12, A64_X12, A64_X6, A64_LSL, 8));
	emit(C, fn, a64_str_uimm(1, A64_X12, A64_X10, PROF_R_TAG));
	a64_label_place(fn, out);
	emit(C, fn, a64_ret(A64_LR));
}

/* __mote_prof_put (x0 a number, x1 the byte after it): its hex digits
 * without leading zeros and that byte at x20 + x21, after writing the
 * buffer out when it is nearly full. Clobbers x0-x17. */
static void emit_put(struct a64_ctx *C)
{
	struct a64_fn *fn = prof_fn(C, A64H_PROF_PUT, "__mote_prof_put");
	uint32_t room = a64_label_new(C, fn), digit = a64_label_new(C, fn);
	fn->stack_frame = 32u;
	emit(C, fn, a64_stp_pre(1, A64_FP, A64_LR, A64_SP, -32));
	emit(C, fn, a64_mov_sp(1, A64_FP, A64_SP));
	emit(C, fn, a64_cmp_imm(1, A64_X21, PROF_OUT_FLUSH, 0));
	a64_emit_bcond_lbl(C, fn, A64_LO, room);
	emit(C, fn, a64_stp(1, A64_X0, A64_X1, A64_SP, 16));
	a64_emit_mov_imm(C, fn, 0, A64_X0, 2);
	emit(C, fn, a64_mov_reg(1, A64_X1, A64_X20));
	emit(C, fn, a64_mov_reg(1, A64_X2, A64_X21));
	os_call(C, fn, A64_LINUX_SYS_WRITE, "write");
	emit(C, fn, a64_movz(1, A64_X21, 0, 0));
	emit(C, fn, a64_ldp(1, A64_X0, A64_X1, A64_SP, 16));
	a64_label_place(fn, room);
	/* n = (67 - clz(x0)) / 4 digits, 1 for 0 */
	emit(C, fn, a64_clz(1, A64_X9, A64_X0));
	a64_emit_mov_imm(C, fn, 1, A64_X10, 67);
	emit(C, fn, a64_sub_reg(1, A64_X10, A64_X10, A64_X9, A64_LSL, 0));
	emit(C, fn, a64_lsr_imm(1, A64_X10, A64_X10, 2));
	emit(C, fn, a64_cmp_imm(1, A64_X10, 0, 0));
	emit(C, fn, a64_csinc(1, A64_X10, A64_X10, A64_XZR, A64_NE));
	emit(C, fn, a64_add_reg(1, A64_X11, A64_X20, A64_X21, A64_LSL, 0));   /* first */
	emit(C, fn, a64_add_reg(1, A64_X12, A64_X11, A64_X10, A64_LSL, 0));   /* past the last */
	emit(C, fn, a64_add_reg(1, A64_X21, A64_X21, A64_X10, A64_LSL, 0));
	a64_label_place(fn, digit);
	emit(C, fn, a64_ubfx(1, A64_X13, A64_X0, 0, 4));
	emit(C, fn, a64_add_imm(1, A64_X14, A64_X13, '0', 0));
	emit(C, fn, a64_add_imm(1, A64_X15, A64_X13, 'a' - 10, 0));
	emit(C, fn, a64_cmp_imm(1, A64_X13, 10, 0));
	emit(C, fn, a64_csel(1, A64_X13, A64_X14, A64_X15, A64_LO));
	emit(C, fn, a64_sub_imm(1, A64_X12, A64_X12, 1, 0));
	emit(C, fn, a64_strb_uimm(A64_X13, A64_X12, 0));
	emit(C, fn, a64_lsr_imm(1, A64_X0, A64_X0, 4));
	emit(C, fn, a64_cmp_reg(1, A64_X12, A64_X11, A64_LSL, 0));
	a64_emit_bcond_lbl(C, fn, A64_HI, digit);
	emit(C, fn, a64_strb_reg(A64_X1, A64_X20, A64_X21, A64_UXTX, 0));
	emit(C, fn, a64_add_imm(1, A64_X21, A64_X21, 1, 0));
	emit(C, fn, a64_ldp_post(1, A64_FP, A64_LR, A64_SP, 32));
	emit(C, fn, a64_ret(A64_LR));
}

/* __mote_prof_text (x0 the text, x1 its length, under 64): as put's. */
static void emit_text(struct a64_ctx *C)
{
	struct a64_fn *fn = prof_fn(C, A64H_PROF_TEXT, "__mote_prof_text");
	uint32_t room = a64_label_new(C, fn), copy = a64_label_new(C, fn), end = a64_label_new(C, fn);
	fn->stack_frame = 32u;
	emit(C, fn, a64_stp_pre(1, A64_FP, A64_LR, A64_SP, -32));
	emit(C, fn, a64_mov_sp(1, A64_FP, A64_SP));
	emit(C, fn, a64_cmp_imm(1, A64_X21, PROF_OUT_FLUSH, 0));
	a64_emit_bcond_lbl(C, fn, A64_LO, room);
	emit(C, fn, a64_stp(1, A64_X0, A64_X1, A64_SP, 16));
	a64_emit_mov_imm(C, fn, 0, A64_X0, 2);
	emit(C, fn, a64_mov_reg(1, A64_X1, A64_X20));
	emit(C, fn, a64_mov_reg(1, A64_X2, A64_X21));
	os_call(C, fn, A64_LINUX_SYS_WRITE, "write");
	emit(C, fn, a64_movz(1, A64_X21, 0, 0));
	emit(C, fn, a64_ldp(1, A64_X0, A64_X1, A64_SP, 16));
	a64_label_place(fn, room);
	a64_label_place(fn, copy);
	a64_emit_cbz_lbl(C, fn, 1, A64_X1, end);
	emit(C, fn, a64_ldrb_uimm(A64_X9, A64_X0, 0));
	emit(C, fn, a64_strb_reg(A64_X9, A64_X20, A64_X21, A64_UXTX, 0));
	emit(C, fn, a64_add_imm(1, A64_X21, A64_X21, 1, 0));
	emit(C, fn, a64_add_imm(1, A64_X0, A64_X0, 1, 0));
	emit(C, fn, a64_sub_imm(1, A64_X1, A64_X1, 1, 0));
	a64_emit_b_lbl(C, fn, copy);
	a64_label_place(fn, end);
	emit(C, fn, a64_ldp_post(1, A64_FP, A64_LR, A64_SP, 32));
	emit(C, fn, a64_ret(A64_LR));
}

static void put_text(struct a64_ctx *C, struct a64_fn *fn, const char *t)
{
	uint32_t len = (uint32_t)strlen(t);
	uint32_t s = a64_add_rodata(C, t, len, 1u);
	a64_emit_adrp_add(C, fn, A64_X0, s, 0);
	a64_emit_mov_imm(C, fn, 1, A64_X1, len);
	a64_emit_bl_sym(C, fn, a64_need_helper(C, A64H_PROF_TEXT));
}

/* put(x0 already set, then c) */
static void put_x0(struct a64_ctx *C, struct a64_fn *fn, char c)
{
	a64_emit_mov_imm(C, fn, 1, A64_X1, (uint8_t)c);
	a64_emit_bl_sym(C, fn, a64_need_helper(C, A64H_PROF_PUT));
}

/* __mote_prof_dump (docs/prof.md §3): once; an ordinary function, x19-x28
 * saved. Frame: fp, lr, x19-x28 at [sp, #16..96), the rusage (or the
 * zero itimerval) at [sp, #96..240). */
static void emit_dump(struct a64_ctx *C)
{
	uint32_t cb = cb_sym(C);
	if (C->bss_prof_out_sym == UINT32_MAX)
		C->bss_prof_out_sym = a64_add_bss(C, PROF_OUT_SIZE, 16u);
	struct a64_fn *fn = prof_fn(C, A64H_PROF_DUMP, "__mote_prof_dump");
	uint32_t out = a64_label_new(C, fn), rec = a64_label_new(C, fn), end = a64_label_new(C, fn);
	uint32_t frame = a64_label_new(C, fn), last = a64_label_new(C, fn), nolr = a64_label_new(C, fn);
	uint32_t recdone = a64_label_new(C, fn);
	fn->stack_frame = 240u;
	emit(C, fn, a64_stp_pre(1, A64_FP, A64_LR, A64_SP, -240));
	emit(C, fn, a64_mov_sp(1, A64_FP, A64_SP));
	for (int r = 0; r < 10; r += 2)
		emit(C, fn, a64_stp(1, A64_X19 + r, A64_X20 + r, A64_SP, 16 + 8 * r));
	a64_emit_adrp_add(C, fn, A64_X19, cb, 0);
	emit(C, fn, a64_ldr_uimm(1, A64_X9, A64_X19, PROF_CB_DUMPED));
	a64_emit_cbnz_lbl(C, fn, 1, A64_X9, out);
	a64_emit_mov_imm(C, fn, 1, A64_X9, 1);
	emit(C, fn, a64_str_uimm(1, A64_X9, A64_X19, PROF_CB_DUMPED));
	emit(C, fn, a64_str_uimm(1, A64_X9, A64_X19, PROF_CB_STOP));
	if (!perf(C))
		emit_setitimer(C, fn, 0, 96);

	a64_emit_adrp_add(C, fn, A64_X20, C->bss_prof_out_sym, 0);
	emit(C, fn, a64_movz(1, A64_X21, 0, 0));
	put_text(C, fn, "\nmote: prof begin 1 ");
	a64_emit_mov_imm(C, fn, 1, A64_X0, perf(C) ? PROF_SRC_PERF : PROF_SRC_TIMER);
	put_x0(C, fn, ' ');
	emit(C, fn, a64_ldr_uimm(1, A64_X0, A64_X19, PROF_CB_EVENT));
	put_x0(C, fn, ' ');
	a64_emit_mov_imm(C, fn, 1, A64_X0, rate(C));
	put_x0(C, fn, ' ');
	a64_emit_adrp_add(C, fn, A64_X0, a64_add_sym(C, A64SYM_MARK, A64M_TEXT), 0);
	put_x0(C, fn, ' ');
	emit(C, fn, a64_ldr_uimm(1, A64_X0, A64_X19, PROF_CB_MAIN));
	put_x0(C, fn, ' ');
	if (C->bss_ds_base_sym != UINT32_MAX) {
		a64_emit_adrp_add(C, fn, A64_X9, C->bss_ds_base_sym, 0);
		emit(C, fn, a64_ldr_uimm(1, A64_X0, A64_X9, 0));
	} else {
		emit(C, fn, a64_movz(1, A64_X0, 0, 0));
	}
	put_x0(C, fn, '\n');

	/* x22 taken, x23 the records, x24 the one being written, x25 its
	 * address, x26 its frames, x27 the frame */
	emit(C, fn, a64_ldr_uimm(1, A64_X22, A64_X19, PROF_CB_NEXT));
	emit(C, fn, a64_ldr_uimm(1, A64_X23, A64_X19, PROF_CB_CAP));
	emit(C, fn, a64_cmp_reg(1, A64_X22, A64_X23, A64_LSL, 0));
	emit(C, fn, a64_csel(1, A64_X23, A64_X22, A64_X23, A64_LO));
	emit(C, fn, a64_movz(1, A64_X24, 0, 0));
	emit(C, fn, a64_ldr_uimm(1, A64_X25, A64_X19, PROF_CB_BUF));
	a64_label_place(fn, rec);
	emit(C, fn, a64_cmp_reg(1, A64_X24, A64_X23, A64_LSL, 0));
	a64_emit_bcond_lbl(C, fn, A64_HS, end);
	put_text(C, fn, "mote: prof s ");
	emit(C, fn, a64_ldr_uimm(1, A64_X0, A64_X25, PROF_R_TID));
	put_x0(C, fn, ' ');
	emit(C, fn, a64_ldr_uimm(1, A64_X0, A64_X25, PROF_R_TASK));
	put_x0(C, fn, ' ');
	emit(C, fn, a64_ldrb_uimm(A64_X0, A64_X25, PROF_R_TAG));
	put_x0(C, fn, ' ');
	emit(C, fn, a64_ldr_uimm(1, A64_X0, A64_X25, PROF_R_PC));
	put_x0(C, fn, ' ');
	emit(C, fn, a64_ldrb_uimm(A64_X26, A64_X25, PROF_R_TAG + 1));
	emit(C, fn, a64_ldr_uimm(1, A64_X0, A64_X25, PROF_R_LR));
	a64_emit_cbz_lbl(C, fn, 1, A64_X26, nolr);
	put_x0(C, fn, ' ');
	emit(C, fn, a64_movz(1, A64_X27, 0, 0));
	a64_label_place(fn, frame);
	emit(C, fn, a64_add_imm(1, A64_X9, A64_X25, PROF_R_FRAMES, 0));
	emit(C, fn, a64_ldr_reg(1, A64_X0, A64_X9, A64_X27, A64_UXTX, 1));
	emit(C, fn, a64_add_imm(1, A64_X27, A64_X27, 1, 0));
	emit(C, fn, a64_cmp_reg(1, A64_X27, A64_X26, A64_LSL, 0));
	a64_emit_bcond_lbl(C, fn, A64_HS, last);
	put_x0(C, fn, ' ');
	a64_emit_b_lbl(C, fn, frame);
	a64_label_place(fn, last);
	a64_label_place(fn, nolr);
	put_x0(C, fn, '\n');
	a64_label_place(fn, recdone);
	emit(C, fn, a64_add_imm(1, A64_X24, A64_X24, 1, 0));
	emit(C, fn, a64_add_imm(1, A64_X25, A64_X25, PROF_RECORD, 0));
	a64_emit_b_lbl(C, fn, rec);

	a64_label_place(fn, end);
	put_text(C, fn, "mote: prof end ");
	emit(C, fn, a64_mov_reg(1, A64_X0, A64_X23));
	put_x0(C, fn, ' ');
	emit(C, fn, a64_sub_reg(1, A64_X0, A64_X22, A64_X23, A64_LSL, 0));
	put_x0(C, fn, ' ');
	/* getrusage(RUSAGE_SELF): user and system time in us */
	emit(C, fn, a64_movz(1, A64_X0, 0, 0));
	emit(C, fn, a64_add_imm(1, A64_X1, A64_SP, 96, 0));
	os_call(C, fn, LX_SYS_GETRUSAGE, "getrusage");
	a64_emit_mov_imm(C, fn, 1, A64_X12, 1000000);
	emit(C, fn, a64_ldr_uimm(1, A64_X9, A64_SP, 96));
	emit(C, fn, a64_ldr_uimm(1, A64_X10, A64_SP, 96 + 16));
	emit(C, fn, a64_add_reg(1, A64_X9, A64_X9, A64_X10, A64_LSL, 0));
	emit(C, fn, a64_mul(1, A64_X9, A64_X9, A64_X12));
	emit(C, fn, a64_ldr_uimm(0, A64_X10, A64_SP, 96 + 8));     /* usec: 32 bits on both */
	emit(C, fn, a64_add_reg(1, A64_X9, A64_X9, A64_X10, A64_LSL, 0));
	emit(C, fn, a64_ldr_uimm(0, A64_X10, A64_SP, 96 + 24));
	emit(C, fn, a64_add_reg(1, A64_X0, A64_X9, A64_X10, A64_LSL, 0));
	put_x0(C, fn, '\n');
	a64_emit_mov_imm(C, fn, 0, A64_X0, 2);
	emit(C, fn, a64_mov_reg(1, A64_X1, A64_X20));
	emit(C, fn, a64_mov_reg(1, A64_X2, A64_X21));
	os_call(C, fn, A64_LINUX_SYS_WRITE, "write");

	a64_label_place(fn, out);
	for (int r = 0; r < 10; r += 2)
		emit(C, fn, a64_ldp(1, A64_X19 + r, A64_X20 + r, A64_SP, 16 + 8 * r));
	emit(C, fn, a64_ldp_post(1, A64_FP, A64_LR, A64_SP, 240));
	emit(C, fn, a64_ret(A64_LR));
}

/* __mote_prof_term: SIGTERM's handler when the program binds none: the
 * dump, then the status a SIGTERM gives (128 + 15). */
static void emit_term(struct a64_ctx *C)
{
	struct a64_fn *fn = prof_fn(C, A64H_PROF_TERM, "__mote_prof_term");
	fn->stack_frame = 16u;
	emit(C, fn, a64_stp_pre(1, A64_FP, A64_LR, A64_SP, -16));
	emit(C, fn, a64_mov_sp(1, A64_FP, A64_SP));
	a64_emit_bl_sym(C, fn, a64_need_helper(C, A64H_PROF_DUMP));
	a64_emit_mov_imm(C, fn, 0, A64_X0, 128u + SIG_TERM);
	os_call(C, fn, A64_LINUX_SYS_EXIT_GROUP, "_exit");
	emit(C, fn, a64_brk(1));
}

void a64_prof_helper(struct a64_ctx *C, enum a64_helper h)
{
	switch (h) {
	case A64H_PROF_START:
		emit_start(C);
		break;
	case A64H_PROF_SIG:
		emit_sig(C);
		break;
	case A64H_PROF_DUMP:
		emit_dump(C);
		break;
	case A64H_PROF_THREAD:
		emit_thread(C);
		break;
	case A64H_PROF_TERM:
		emit_term(C);
		break;
	case A64H_PROF_PUT:
		emit_put(C);
		break;
	case A64H_PROF_TEXT:
		emit_text(C);
		break;
	default:
		break;
	}
}
