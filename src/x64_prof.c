/* mote prof's runtime in a linux-x86_64 profiling image (Phase 4, task 84;
 * docs/prof.md §2, §3), as src/a64_prof.c's on AArch64: __mote_prof_start,
 * __mote_prof_sig, __mote_prof_dump, __mote_prof_thread, __mote_prof_term,
 * and the dump's __mote_prof_put (rdi a number, sil the byte after it) and
 * __mote_prof_text (rdi the text, rsi its length) into its buffer, r12 its
 * base and r13 its length. The handler touches only the registers a call
 * clobbers. */

#include "x64_impl.h"
#include "prof.h"

#include <string.h>

#define SYS_GETPID      39u
#define SYS_SETITIMER   38u
#define SYS_FCNTL       72u
#define SYS_GETRUSAGE   98u
#define SYS_GETTID      186u
#define SYS_PERF_OPEN   298u

#define SIG_TERM        15u
#define SIG_PROF        27u
#define ITIMER_PROF     2u
#define SA_SIGINFO_     0x4u
#define SA_ONSTACK_     0x08000000u
#define SA_RESTART_     0x10000000u
#define SA_RESTORER_    0x04000000u
#define SIG_UNBLOCK_    1u
#define F_SETFL_        4u
#define F_SETSIG_       10u
#define F_SETOWN_EX_    15u
#define O_ASYNC_        0x2000u
#define PERF_FLAG_HV_FREQ ((1u << 6) | (1u << 10))

static struct x64_mem AT(uint8_t base, int32_t off)
{
	return x64_mem_disp(base, off);
}

static struct x64_fn *prof_fn(struct x64_ctx *C, enum x64_helper h, const char *name)
{
	uint32_t idx = 0;
	struct x64_fn *fn = x64_new_fn(C, name, NULL, &idx);
	fn->is_helper = 1;
	C->syms[C->helper_sym[h]].idx = idx;
	C->cur = fn;
	return fn;
}

static uint32_t cb_sym(struct x64_ctx *C)
{
	if (C->bss_prof_sym == UINT32_MAX)
		C->bss_prof_sym = x64_add_bss(C, PROF_CB_SIZE, 16u);
	return C->bss_prof_sym;
}

static uint32_t out_sym(struct x64_ctx *C)
{
	if (C->bss_prof_out_sym == UINT32_MAX)
		C->bss_prof_out_sym = x64_add_bss(C, PROF_OUT_SIZE, 16u);
	return C->bss_prof_out_sym;
}

uint32_t x64_prof_cb(struct x64_ctx *C)
{
	return cb_sym(C);
}

static int perf(const struct x64_ctx *C)
{
	return C->ir->p && C->ir->p->prof_source == PROF_SRC_PERF;
}

static uint32_t rate(const struct x64_ctx *C)
{
	uint32_t r = C->ir->p ? C->ir->p->prof_rate : 0;
	return r ? r : PROF_RATE_DEFAULT;
}

static uint32_t task_sym(const struct x64_ctx *C)
{
	const struct ir_static *s = C->ir->prof_task;
	if (!s || s->id >= C->nstatic_ids || C->static_of_id[s->id] == UINT32_MAX)
		return UINT32_MAX;
	return C->static_sym[C->static_of_id[s->id]];
}

uint32_t x64_prof_rate(const struct x64_ctx *C)
{
	return rate(C);
}

uint32_t x64_prof_task(const struct x64_ctx *C)
{
	return task_sym(C);
}

static void store0(struct x64_ctx *C, struct x64_mem m)
{
	struct x64_mi *mi = x64_emit(C, XM_MOV_MI);
	mi->sz = X64_SZ64;
	mi->mem = m;
	mi->imm = 0;
}

/* rt_sigaction(sig, {handler, SA_SIGINFO | SA_ONSTACK | SA_RESTART}, NULL)
 * with the struct at [rsp + off]. */
static void sigaction_to(struct x64_ctx *C, uint32_t sig, uint32_t handler, int32_t off)
{
	x64_em_lea_sym(C, X64_RAX, handler, 0);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, off), X64_RAX);
	x64_em_mov_ri(C, X64_SZ64, X64_RAX, SA_SIGINFO_ | SA_ONSTACK_ | SA_RESTART_ | SA_RESTORER_);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, off + 8), X64_RAX);
	x64_em_lea_sym(C, X64_RAX, x64_need_helper(C, X64H_SIGRETURN), 0);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, off + 16), X64_RAX);
	store0(C, AT(X64_RSP, off + 24));
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, sig);
	x64_em_lea(C, X64_RSI, AT(X64_RSP, off));
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, 0);
	x64_em_mov_ri(C, X64_SZ32, X64_R10, 8);
	x64_em_syscall(C, X64_SYS_RT_SIGACTION);
}

/* setitimer(ITIMER_PROF, {us, us}, NULL), the itimerval at [rsp + off] */
static void setitimer_us(struct x64_ctx *C, uint32_t us, int32_t off)
{
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, us);
	store0(C, AT(X64_RSP, off));
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, off + 8), X64_RAX);
	store0(C, AT(X64_RSP, off + 16));
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, off + 24), X64_RAX);
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, ITIMER_PROF);
	x64_em_lea(C, X64_RSI, AT(X64_RSP, off));
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, 0);
	x64_em_syscall(C, SYS_SETITIMER);
}

/* The perf source for the calling thread (docs/prof.md §2.3): events r14
 * to r15 tried in turn, perf_event_open(attr at [rsp + 64], 0, -1, -1, 0);
 * the one that opened made SIGPROF to this thread. rax = the descriptor or
 * -errno, r14 the event that opened, rbx the descriptor. Uses [rsp + 32 ..
 * 128). */
static void perf_open(struct x64_ctx *C)
{
	uint32_t again = x64_new_label(C), opened = x64_new_label(C), done = x64_new_label(C);
	x64_place_label(C, again);
	for (int32_t o = 64; o < 128; o += 8)
		store0(C, AT(X64_RSP, o));
	x64_em_mov_rr(C, X64_SZ64, X64_RAX, X64_R14);
	x64_em_shift_ri(C, X64_SH_SHR, X64_SZ32, X64_RAX, 1);   /* type: 0 hardware, 1 software */
	x64_em_mov_mr(C, X64_SZ32, AT(X64_RSP, 64), X64_RAX);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, 64);                /* size: VER0 */
	x64_em_mov_mr(C, X64_SZ32, AT(X64_RSP, 68), X64_RAX);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, rate(C));           /* sample_freq */
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 64 + 16), X64_RAX);
	x64_em_mov_rr(C, X64_SZ64, X64_RAX, X64_R14);           /* exclude_kernel for an odd event */
	x64_em_alu_ri(C, X64_ALU_AND, X64_SZ32, X64_RAX, 1);
	x64_em_shift_ri(C, X64_SH_SHL, X64_SZ32, X64_RAX, 5);
	x64_em_alu_ri(C, X64_ALU_OR, X64_SZ32, X64_RAX, PERF_FLAG_HV_FREQ);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 64 + 40), X64_RAX);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, 1);                 /* wakeup_events */
	x64_em_mov_mr(C, X64_SZ32, AT(X64_RSP, 64 + 48), X64_RAX);
	x64_em_lea(C, X64_RDI, AT(X64_RSP, 64));
	x64_em_mov_ri(C, X64_SZ32, X64_RSI, 0);
	x64_em_mov_ri(C, X64_SZ64, X64_RDX, -1);
	x64_em_mov_ri(C, X64_SZ64, X64_R10, -1);
	x64_em_mov_ri(C, X64_SZ32, X64_R8, 0);
	x64_em_syscall(C, SYS_PERF_OPEN);
	x64_em_test_rr(C, X64_SZ64, X64_RAX, X64_RAX);
	x64_em_jcc(C, X64_CC_GE, opened);
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_R14, 1);
	x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ64, X64_R14, X64_R15);
	x64_em_jcc(C, X64_CC_BE, again);
	x64_em_jmp(C, done);

	x64_place_label(C, opened);
	x64_em_mov_rr(C, X64_SZ64, X64_RBX, X64_RAX);
	x64_em_mov_rr(C, X64_SZ64, X64_RDI, X64_RBX);
	x64_em_mov_ri(C, X64_SZ32, X64_RSI, F_SETFL_);
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, O_ASYNC_);
	x64_em_syscall(C, SYS_FCNTL);
	x64_em_mov_rr(C, X64_SZ64, X64_RDI, X64_RBX);
	x64_em_mov_ri(C, X64_SZ32, X64_RSI, F_SETSIG_);
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, SIG_PROF);
	x64_em_syscall(C, SYS_FCNTL);
	x64_em_syscall(C, SYS_GETTID);                          /* {F_OWNER_TID, tid} at [rsp + 32] */
	x64_em_shift_ri(C, X64_SH_SHL, X64_SZ64, X64_RAX, 32);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 32), X64_RAX);
	x64_em_mov_rr(C, X64_SZ64, X64_RDI, X64_RBX);
	x64_em_mov_ri(C, X64_SZ32, X64_RSI, F_SETOWN_EX_);
	x64_em_lea(C, X64_RDX, AT(X64_RSP, 32));
	x64_em_syscall(C, SYS_FCNTL);
	x64_em_mov_rr(C, X64_SZ64, X64_RAX, X64_RBX);
	x64_place_label(C, done);
}

/* An ordinary function's frame: rbp, rbx, r12-r15 pushed, then 136 bytes
 * (the return address and six pushes: rsp 16-byte aligned again). */
#define FRAME 136
static void enter(struct x64_ctx *C, struct x64_fn *fn)
{
	static const uint8_t r[5] = {X64_RBX, X64_R12, X64_R13, X64_R14, X64_R15};
	fn->stack_frame = 8u + 48u + FRAME;
	x64_em_push(C, X64_RBP);
	x64_em_mov_rr(C, X64_SZ64, X64_RBP, X64_RSP);
	for (int k = 0; k < 5; k++)
		x64_em_push(C, r[k]);
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, FRAME);
}

static void leave(struct x64_ctx *C)
{
	static const uint8_t r[5] = {X64_RBX, X64_R12, X64_R13, X64_R14, X64_R15};
	x64_em_lea(C, X64_RSP, AT(X64_RBP, -40));
	for (int k = 5; k-- > 0;)
		x64_em_pop(C, r[k]);
	x64_em_pop(C, X64_RBP);
	x64_emit(C, XM_RET);
}

static void put_text(struct x64_ctx *C, const char *t)
{
	uint32_t len = (uint32_t)strlen(t);
	uint32_t s = x64_add_rodata(C, t, len, 1u);
	x64_em_lea_sym(C, X64_RDI, s, 0);
	x64_em_mov_ri(C, X64_SZ32, X64_RSI, len);
	x64_em_call_sym(C, x64_need_helper(C, X64H_PROF_TEXT));
}

static void put_rdi(struct x64_ctx *C, char c)
{
	x64_em_mov_ri(C, X64_SZ32, X64_RSI, (uint8_t)c);
	x64_em_call_sym(C, x64_need_helper(C, X64H_PROF_PUT));
}

/* "\nmote: prof refused ERRNO\n" (rax = -errno) and status 125 */
static void refused(struct x64_ctx *C)
{
	x64_em_mov_rr(C, X64_SZ64, X64_R14, X64_RAX);
	x64_em_unary(C, X64_UN_NEG, X64_SZ64, X64_R14);
	x64_em_lea_sym(C, X64_R12, out_sym(C), 0);
	x64_em_mov_ri(C, X64_SZ32, X64_R13, 0);
	put_text(C, "\nmote: prof refused ");
	x64_em_mov_rr(C, X64_SZ64, X64_RDI, X64_R14);
	put_rdi(C, '\n');
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, 2);
	x64_em_mov_rr(C, X64_SZ64, X64_RSI, X64_R12);
	x64_em_mov_rr(C, X64_SZ64, X64_RDX, X64_R13);
	x64_em_syscall(C, X64_SYS_WRITE);
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, PROF_EXIT_REFUSED);
	x64_em_syscall(C, X64_SYS_EXIT_GROUP);
	x64_emit(C, XM_UD2);
}

static void emit_start(struct x64_ctx *C)
{
	uint32_t cb = cb_sym(C), sig = x64_need_helper(C, X64H_PROF_SIG);
	struct x64_fn *fn = prof_fn(C, X64H_PROF_START, "__mote_prof_start");
	uint32_t mapped = x64_new_label(C);
	if ((C->sigmask >> (SIG_PROF - 1)) & 1u) {   /* the profiler's signal is not the program's */
		error_plain("prof: the program handles SIGPROF (an #[isr(SIGPROF)] fn), the signal the "
			    "profiler samples with (docs/prof.md §2)");
		C->errors++;
	}
	enter(C, fn);
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, 0);
	x64_em_mov_ri(C, X64_SZ64, X64_RSI, (int64_t)PROF_SAMPLES * PROF_RECORD);
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, 3);
	x64_em_mov_ri(C, X64_SZ32, X64_R10, 0x22u | 0x4000u);   /* private, anonymous, noreserve */
	x64_em_mov_ri(C, X64_SZ64, X64_R8, -1);
	x64_em_mov_ri(C, X64_SZ32, X64_R9, 0);
	x64_em_syscall(C, X64_SYS_MMAP);
	x64_em_test_rr(C, X64_SZ64, X64_RAX, X64_RAX);
	x64_em_jcc(C, X64_CC_GE, mapped);
	refused(C);
	x64_place_label(C, mapped);
	x64_em_store_sym(C, X64_SZ64, cb, PROF_CB_BUF, X64_RAX);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, PROF_SAMPLES);
	x64_em_store_sym(C, X64_SZ64, cb, PROF_CB_CAP, X64_RAX);
	x64_em_syscall(C, SYS_GETPID);
	x64_em_store_sym(C, X64_SZ64, cb, PROF_CB_MAIN, X64_RAX);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, perf(C) ? 0 : PROF_GOT_ITIMER);
	x64_em_store_sym(C, X64_SZ64, cb, PROF_CB_EVENT, X64_RAX);
	sigaction_to(C, SIG_PROF, sig, 0);
	if (!((C->sigmask >> (SIG_TERM - 1)) & 1u))
		sigaction_to(C, SIG_TERM, x64_need_helper(C, X64H_PROF_TERM), 0);
	if (perf(C)) {
		uint8_t ev = C->ir->p->prof_event;
		uint32_t ok = x64_new_label(C);
		x64_em_mov_ri(C, X64_SZ32, X64_R14, ev == PROF_EV_CLOCK ? PROF_GOT_CLOCK : PROF_GOT_CYCLES);
		x64_em_mov_ri(C, X64_SZ32, X64_R15, ev == PROF_EV_CYCLES ? PROF_GOT_CYCLES_USER : PROF_GOT_CLOCK_USER);
		perf_open(C);
		x64_em_test_rr(C, X64_SZ64, X64_RAX, X64_RAX);
		x64_em_jcc(C, X64_CC_GE, ok);
		refused(C);
		x64_place_label(C, ok);
		x64_em_store_sym(C, X64_SZ64, cb, PROF_CB_EVENT, X64_R14);
	} else {
		setitimer_us(C, 1000000u / rate(C), 0);
	}
	leave(C);
}

static void emit_thread(struct x64_ctx *C)
{
	uint32_t cb = cb_sym(C);
	struct x64_fn *fn = prof_fn(C, X64H_PROF_THREAD, "__mote_prof_thread");
	enter(C, fn);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, 1u << (SIG_PROF - 1));
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 0), X64_RAX);
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, SIG_UNBLOCK_);
	x64_em_mov_rr(C, X64_SZ64, X64_RSI, X64_RSP);
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, 0);
	x64_em_mov_ri(C, X64_SZ32, X64_R10, 8);
	x64_em_syscall(C, X64_SYS_RT_SIGPROCMASK);
	if (perf(C)) {
		x64_em_load_sym(C, X64_SZ64, X64_R14, cb, PROF_CB_EVENT);
		x64_em_mov_rr(C, X64_SZ64, X64_R15, X64_R14);
		perf_open(C);   /* a refusal leaves the thread unsampled */
	}
	leave(C);
}

/* __mote_prof_sig(edi, rsi, rdx = the ucontext): one record. */
static void emit_sig(struct x64_ctx *C)
{
	uint32_t cb = cb_sym(C), ts = task_sym(C);
	prof_fn(C, X64H_PROF_SIG, "__mote_prof_sig");
	uint32_t out = x64_new_label(C), notag = x64_new_label(C), walk = x64_new_label(C);
	uint32_t done = x64_new_label(C);
	x64_em_load_sym(C, X64_SZ64, X64_RAX, cb, PROF_CB_STOP);
	x64_em_test_rr(C, X64_SZ64, X64_RAX, X64_RAX);
	x64_em_jcc(C, X64_CC_NE, out);
	x64_em_syscall(C, SYS_GETTID);   /* first: syscall clobbers rcx and r11 */
	x64_em_mov_rr(C, X64_SZ64, X64_RSI, X64_RAX);
	x64_em_lea_sym(C, X64_RAX, cb, 0);
	x64_em_mov_ri(C, X64_SZ32, X64_RCX, 1);
	struct x64_mi *m = x64_emit(C, XM_LOCK_XADD);
	m->sz = X64_SZ64;
	m->rs = X64_RCX;
	m->mem = AT(X64_RAX, PROF_CB_NEXT);
	x64_em_alu_rm(C, X64_ALU_CMP, X64_SZ64, X64_RCX, AT(X64_RAX, PROF_CB_CAP));
	x64_em_jcc(C, X64_CC_AE, out);
	x64_em_shift_ri(C, X64_SH_SHL, X64_SZ64, X64_RCX, 8);   /* × PROF_RECORD */
	x64_em_alu_rm(C, X64_ALU_ADD, X64_SZ64, X64_RCX, AT(X64_RAX, PROF_CB_BUF));
	/* uc_mcontext.gregs at 40: rbp 10, rsp 15, rip 16 */
	x64_em_mov_rm(C, X64_SZ64, X64_R8, AT(X64_RDX, 40 + 8 * 16));
	x64_em_mov_rm(C, X64_SZ64, X64_R9, AT(X64_RDX, 40 + 8 * 15));
	x64_em_mov_rm(C, X64_SZ64, X64_R10, AT(X64_RDX, 40 + 8 * 10));
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RCX, PROF_R_PC), X64_R8);
	x64_em_mov_rm(C, X64_SZ64, X64_R11, AT(X64_R9, 0));
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RCX, PROF_R_LR), X64_R11);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RCX, PROF_R_TID), X64_RSI);
	x64_em_mov_ri(C, X64_SZ32, X64_R11, 0);
	if (ts != UINT32_MAX) {
		x64_em_load_sym(C, X64_SZ64, X64_R8, ts, 0);
		x64_em_mov_mr(C, X64_SZ64, AT(X64_RCX, PROF_R_TASK), X64_R8);
		x64_em_test_rr(C, X64_SZ64, X64_R8, X64_R8);
		x64_em_jcc(C, X64_CC_E, notag);
		x64_em_load(C, 1, 0, X64_R11, AT(X64_R8, 0));
	} else {
		store0(C, AT(X64_RCX, PROF_R_TASK));
	}
	x64_place_label(C, notag);
	/* the frame-pointer chain: (saved rbp, return address) records */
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
	x64_place_label(C, out);
	x64_emit(C, XM_RET);
}

/* the buffer written out when it is nearly full; rdi, rsi kept */
static void flush_if_full(struct x64_ctx *C)
{
	uint32_t room = x64_new_label(C);
	x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ64, X64_R13, PROF_OUT_FLUSH);
	x64_em_jcc(C, X64_CC_B, room);
	x64_em_push(C, X64_RDI);
	x64_em_push(C, X64_RSI);
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, 2);
	x64_em_mov_rr(C, X64_SZ64, X64_RSI, X64_R12);
	x64_em_mov_rr(C, X64_SZ64, X64_RDX, X64_R13);
	x64_em_syscall(C, X64_SYS_WRITE);
	x64_em_mov_ri(C, X64_SZ32, X64_R13, 0);
	x64_em_pop(C, X64_RSI);
	x64_em_pop(C, X64_RDI);
	x64_place_label(C, room);
}

static void emit_put(struct x64_ctx *C)
{
	struct x64_fn *fn = prof_fn(C, X64H_PROF_PUT, "__mote_prof_put");
	uint32_t cnt = x64_new_label(C), dig = x64_new_label(C);
	fn->stack_frame = 8u + 8u + 16u;
	x64_em_push(C, X64_RBP);
	x64_em_mov_rr(C, X64_SZ64, X64_RBP, X64_RSP);
	flush_if_full(C);
	x64_em_mov_rr(C, X64_SZ64, X64_RAX, X64_RDI);
	x64_em_mov_ri(C, X64_SZ32, X64_RCX, 0);
	x64_place_label(C, cnt);
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_RCX, 1);
	x64_em_shift_ri(C, X64_SH_SHR, X64_SZ64, X64_RAX, 4);
	x64_em_jcc(C, X64_CC_NE, cnt);
	x64_em_lea(C, X64_R8, x64_mem_sib(X64_R12, X64_R13, 1, 0));   /* the first digit */
	x64_em_alu_rr(C, X64_ALU_ADD, X64_SZ64, X64_R13, X64_RCX);
	x64_em_lea(C, X64_R9, x64_mem_sib(X64_R8, X64_RCX, 1, 0));    /* past the last */
	x64_place_label(C, dig);
	x64_em_mov_rr(C, X64_SZ32, X64_RAX, X64_RDI);
	x64_em_alu_ri(C, X64_ALU_AND, X64_SZ32, X64_RAX, 15);
	x64_em_lea(C, X64_RDX, AT(X64_RAX, '0'));
	x64_em_lea(C, X64_R10, AT(X64_RAX, 'a' - 10));
	x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ32, X64_RAX, 10);
	struct x64_mi *m = x64_emit(C, XM_CMOVCC);
	m->cc = X64_CC_AE;
	m->sz = X64_SZ32;
	m->rd = X64_RDX;
	m->rs = X64_R10;
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_R9, 1);
	x64_em_store(C, 1, AT(X64_R9, 0), X64_RDX);
	x64_em_shift_ri(C, X64_SH_SHR, X64_SZ64, X64_RDI, 4);
	x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ64, X64_R9, X64_R8);
	x64_em_jcc(C, X64_CC_A, dig);
	x64_em_store(C, 1, x64_mem_sib(X64_R12, X64_R13, 1, 0), X64_RSI);
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_R13, 1);
	x64_em_pop(C, X64_RBP);
	x64_emit(C, XM_RET);
}

static void emit_text(struct x64_ctx *C)
{
	struct x64_fn *fn = prof_fn(C, X64H_PROF_TEXT, "__mote_prof_text");
	uint32_t copy = x64_new_label(C), end = x64_new_label(C);
	fn->stack_frame = 8u + 8u + 16u;
	x64_em_push(C, X64_RBP);
	x64_em_mov_rr(C, X64_SZ64, X64_RBP, X64_RSP);
	flush_if_full(C);
	x64_place_label(C, copy);
	x64_em_test_rr(C, X64_SZ64, X64_RSI, X64_RSI);
	x64_em_jcc(C, X64_CC_E, end);
	x64_em_load(C, 1, 0, X64_RAX, AT(X64_RDI, 0));
	x64_em_store(C, 1, x64_mem_sib(X64_R12, X64_R13, 1, 0), X64_RAX);
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_R13, 1);
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_RDI, 1);
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSI, 1);
	x64_em_jmp(C, copy);
	x64_place_label(C, end);
	x64_em_pop(C, X64_RBP);
	x64_emit(C, XM_RET);
}

/* __mote_prof_dump: rbx the control block, r14 the record being written,
 * r15 its address; [rsp] the rusage (or the zero itimerval), [rsp + 112]
 * the records, [rsp + 120] those taken, [rsp + 128] the frames. */
static void emit_dump(struct x64_ctx *C)
{
	uint32_t cb = cb_sym(C);
	struct x64_fn *fn = prof_fn(C, X64H_PROF_DUMP, "__mote_prof_dump");
	uint32_t out = x64_new_label(C), rec = x64_new_label(C), end = x64_new_label(C);
	uint32_t frame = x64_new_label(C), last = x64_new_label(C), nolr = x64_new_label(C);
	uint32_t fewer = x64_new_label(C);
	enter(C, fn);
	fn->stack_frame += 160u;   /* and the rusage below */
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 160);
	x64_em_lea_sym(C, X64_RBX, cb, 0);
	x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RBX, PROF_CB_DUMPED));
	x64_em_test_rr(C, X64_SZ64, X64_RAX, X64_RAX);
	x64_em_jcc(C, X64_CC_NE, out);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, 1);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RBX, PROF_CB_DUMPED), X64_RAX);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RBX, PROF_CB_STOP), X64_RAX);
	if (x64_win(C))   /* the sampler thread's last tick over (docs/windows.md §4.7) */
		x64_win_prof_stop(C);
	else if (!perf(C))
		setitimer_us(C, 0, 0);
	x64_em_lea_sym(C, X64_R12, out_sym(C), 0);
	x64_em_mov_ri(C, X64_SZ32, X64_R13, 0);
	put_text(C, "\nmote: prof begin 1 ");
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, perf(C) ? PROF_SRC_PERF : PROF_SRC_TIMER);
	put_rdi(C, ' ');
	x64_em_mov_rm(C, X64_SZ64, X64_RDI, AT(X64_RBX, PROF_CB_EVENT));
	put_rdi(C, ' ');
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, rate(C));
	put_rdi(C, ' ');
	x64_em_lea_sym(C, X64_RDI, x64_add_sym(C, X64SYM_MARK, X64M_TEXT), 0);
	put_rdi(C, ' ');
	x64_em_mov_rm(C, X64_SZ64, X64_RDI, AT(X64_RBX, PROF_CB_MAIN));
	put_rdi(C, ' ');
	if (C->bss_ds_base_sym != UINT32_MAX)
		x64_em_load_sym(C, X64_SZ64, X64_RDI, C->bss_ds_base_sym, 0);
	else
		x64_em_mov_ri(C, X64_SZ32, X64_RDI, 0);
	put_rdi(C, '\n');

	x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RBX, PROF_CB_NEXT));
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 120), X64_RAX);
	x64_em_alu_rm(C, X64_ALU_CMP, X64_SZ64, X64_RAX, AT(X64_RBX, PROF_CB_CAP));
	x64_em_jcc(C, X64_CC_B, fewer);
	x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RBX, PROF_CB_CAP));
	x64_place_label(C, fewer);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 112), X64_RAX);
	x64_em_mov_ri(C, X64_SZ32, X64_R14, 0);
	x64_em_mov_rm(C, X64_SZ64, X64_R15, AT(X64_RBX, PROF_CB_BUF));
	x64_place_label(C, rec);
	x64_em_alu_rm(C, X64_ALU_CMP, X64_SZ64, X64_R14, AT(X64_RSP, 112));
	x64_em_jcc(C, X64_CC_AE, end);
	put_text(C, "mote: prof s ");
	x64_em_mov_rm(C, X64_SZ64, X64_RDI, AT(X64_R15, PROF_R_TID));
	put_rdi(C, ' ');
	x64_em_mov_rm(C, X64_SZ64, X64_RDI, AT(X64_R15, PROF_R_TASK));
	put_rdi(C, ' ');
	x64_em_load(C, 1, 0, X64_RDI, AT(X64_R15, PROF_R_TAG));
	put_rdi(C, ' ');
	x64_em_mov_rm(C, X64_SZ64, X64_RDI, AT(X64_R15, PROF_R_PC));
	put_rdi(C, ' ');
	x64_em_load(C, 1, 0, X64_RAX, AT(X64_R15, PROF_R_TAG + 1));
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 128), X64_RAX);
	x64_em_mov_rm(C, X64_SZ64, X64_RDI, AT(X64_R15, PROF_R_LR));
	x64_em_test_rr(C, X64_SZ64, X64_RAX, X64_RAX);
	x64_em_jcc(C, X64_CC_E, nolr);
	put_rdi(C, ' ');
	x64_em_mov_ri(C, X64_SZ32, X64_RBX, 0);   /* the frame; the block is loaded again after */
	x64_place_label(C, frame);
	x64_em_mov_rm(C, X64_SZ64, X64_RDI, x64_mem_sib(X64_R15, X64_RBX, 8, PROF_R_FRAMES));
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_RBX, 1);
	x64_em_alu_rm(C, X64_ALU_CMP, X64_SZ64, X64_RBX, AT(X64_RSP, 128));
	x64_em_jcc(C, X64_CC_AE, last);
	put_rdi(C, ' ');
	x64_em_jmp(C, frame);
	x64_place_label(C, last);
	x64_place_label(C, nolr);
	put_rdi(C, '\n');
	x64_em_lea_sym(C, X64_RBX, cb, 0);
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_R14, 1);
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_R15, PROF_RECORD);
	x64_em_jmp(C, rec);

	x64_place_label(C, end);
	put_text(C, "mote: prof end ");
	x64_em_mov_rm(C, X64_SZ64, X64_RDI, AT(X64_RSP, 112));
	put_rdi(C, ' ');
	x64_em_mov_rm(C, X64_SZ64, X64_RDI, AT(X64_RSP, 120));
	x64_em_alu_rm(C, X64_ALU_SUB, X64_SZ64, X64_RDI, AT(X64_RSP, 112));
	put_rdi(C, ' ');
	if (x64_win(C)) {   /* GetProcessTimes (docs/windows.md §4.7) */
		x64_win_prof_cpu(C);
	} else {   /* getrusage(RUSAGE_SELF, [rsp]): user and system time in us */
		x64_em_mov_ri(C, X64_SZ32, X64_RDI, 0);
		x64_em_mov_rr(C, X64_SZ64, X64_RSI, X64_RSP);
		x64_em_syscall(C, SYS_GETRUSAGE);
		x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RSP, 0));
		x64_em_alu_rm(C, X64_ALU_ADD, X64_SZ64, X64_RAX, AT(X64_RSP, 16));
		struct x64_mi *mul = x64_emit(C, XM_IMUL_RRI);
		mul->sz = X64_SZ64;
		mul->rd = X64_RAX;
		mul->rs = X64_RAX;
		mul->imm = 1000000;
		x64_em_alu_rm(C, X64_ALU_ADD, X64_SZ64, X64_RAX, AT(X64_RSP, 8));
		x64_em_alu_rm(C, X64_ALU_ADD, X64_SZ64, X64_RAX, AT(X64_RSP, 24));
	}
	x64_em_mov_rr(C, X64_SZ64, X64_RDI, X64_RAX);
	put_rdi(C, '\n');
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, 2);
	x64_em_mov_rr(C, X64_SZ64, X64_RSI, X64_R12);
	x64_em_mov_rr(C, X64_SZ64, X64_RDX, X64_R13);
	x64_em_syscall(C, X64_SYS_WRITE);
	x64_place_label(C, out);
	leave(C);
}

static void emit_term(struct x64_ctx *C)
{
	struct x64_fn *fn = prof_fn(C, X64H_PROF_TERM, "__mote_prof_term");
	fn->stack_frame = 16u;
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 8);
	x64_em_call_sym(C, x64_need_helper(C, X64H_PROF_DUMP));
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, 128u + SIG_TERM);
	x64_em_syscall(C, X64_SYS_EXIT_GROUP);
	x64_emit(C, XM_UD2);
}

void x64_prof_helper(struct x64_ctx *C, enum x64_helper h)
{
	if (x64_win(C) && x64_win_prof_helper(C, h))   /* the sampler thread (docs/windows.md §4.7) */
		return;
	switch (h) {
	case X64H_PROF_START: emit_start(C); break;
	case X64H_PROF_SIG: emit_sig(C); break;
	case X64H_PROF_DUMP: emit_dump(C); break;
	case X64H_PROF_THREAD: emit_thread(C); break;
	case X64H_PROF_TERM: emit_term(C); break;
	case X64H_PROF_PUT: emit_put(C); break;
	case X64H_PROF_TEXT: emit_text(C); break;
	default: break;
	}
}
