/* The x86-64 backend's thread runtime (docs/threads.md §7, docs/x64.md
 * §7), a64_rt.c's on Linux x86-64: each thread program's descriptor,
 * __gyr_thread_spawn (its mapping [altstack][guard][stack][block], the
 * block from the template, its data stacks, clone3 (clone where the kernel
 * or QEMU's user mode has no clone3) with CLONE_SETTLS so
 * that fs_base is the block), __gyr_thread_entry, __gyr_thread_exit,
 * __gyr_thread_trapped and __gyr_thread_reap, main's thread's block
 * (arch_prctl(ARCH_SET_FS)) and each program's stack in its descriptor.
 * A block's word at X64_TB_SELF is its own address: fs:[X64_TB_SELF] is
 * the TLS base, 0 in main's thread (x64_emit_tls_base).
 *
 * With imports, pthreads own FS and the native stack. An ELF TLS word
 * points to B, or is zero for main and foreign threads. A worker runs
 * Gyr code on its own guarded stack and returns to the native stack
 * even after a contained trap. */

#include "x64_impl.h"
#include "stacks.h"

#include <string.h>

#define SLOT_STATE    0
#define SLOT_TID      4
#define SLOT_REASON   8
#define SLOT_FLAGS    12
#define SLOT_NOTIFY   16
#define SLOT_RESULT   24
#define SLOT_MAP      32
#define SLOT_MAP_LEN  40
#define SLOT_DS       48
#define SLOT_DS_LEN   56
#define SLOT_HANDLE   64

/* CLONE_VM | FS | FILES | SIGHAND | THREAD | SYSVSEM | SETTLS |
 * PARENT_SETTID | CHILD_CLEARTID */
#define LINUX_CLONE_THREAD_FLAGS 0x3D0F00u
#define LINUX_ENOMEM  12
#define LINUX_SIG_SETMASK 2u
/* every signal but the synchronous ones (SIGILL, SIGTRAP, SIGBUS, SIGFPE, SIGSEGV) */
#define LINUX_THREAD_MASK (~((UINT64_C(1) << 3) | (UINT64_C(1) << 4) | (UINT64_C(1) << 6) | \
			     (UINT64_C(1) << 7) | (UINT64_C(1) << 10)))

static struct x64_mem AT(uint8_t base, int32_t off)
{
	return x64_mem_disp(base, off);
}

static uint64_t page_of(const struct x64_ctx *C)
{
	return C->hm->page_size ? C->hm->page_size : 4096u;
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

static void store0(struct x64_ctx *C, struct x64_mem m)
{
	struct x64_mi *mi = x64_emit(C, XM_MOV_MI);
	mi->sz = X64_SZ64;
	mi->mem = m;
	mi->imm = 0;
}

void x64_thread_descs(struct x64_ctx *C)
{
	const struct ds_info *ds = C->ir->p ? C->ir->p->stacks : NULL;
	uint64_t page = page_of(C);
	for (uint32_t k = 1; k <= C->nthreads; k++) {
		uint32_t statics = C->tls_size[k] - X64_THREAD_HEADER, init = statics;
		while (init && (!C->tls_tmpl[k] || !C->tls_tmpl[k][init - 1]))
			init--;
		uint8_t *d = arena_alloc(C->a, 48u + init);
		memset(d, 0, 48u + init);
		/* the stack (x64_finish_threads), the block, the template's bytes,
		 * the data stacks' region, the program */
		uint64_t w[5] = {0, x64_align_up64(C->tls_size[k], page), init,
				 C->ir->tds_region[k] && ds ? x64_align_up64(ds->region ? ds->region : 1u, page) : 0,
				 k};
		for (int i = 0; i < 5; i++)
			for (int b = 0; b < 8; b++)
				d[i * 8 + b] = (uint8_t)(w[i] >> (8 * b));
		/* The region layout is shared with main, but a worker needs
		 * storage only for stacks whose tops its program references.
		 * Windows uses the descriptor's last word as a commit mask. */
		_Static_assert(IR_MAX_DS <= 64, "thread data stacks must fit the descriptor mask");
		if (x64_win(C))
			for (uint32_t j = 0; j < IR_MAX_DS; j++)
				if (C->ir->tds_top[k][j])
					d[40 + j / 8] |= (uint8_t)(1u << (j % 8));
		if (init)
			memcpy(d + 48, C->tls_tmpl[k], init);
		C->tdesc_sym[k] = x64_add_rodata(C, d, 48u + init, 8u);
		struct a64_thread_rec *t = &C->img->threads[k - 1];
		const struct node *x = C->ir->p && k <= C->ir->p->nthreads ? C->ir->p->threads[k - 1] : NULL;
		t->name = x && x->name ? x->name : "?";
		t->block = (uint32_t)w[1];
		t->statics = statics;
		t->init = init;
	}
	C->img->nthreads = C->nthreads;
	C->img->thread_header = X64_THREAD_HEADER;
}

/* rax = mmap(NULL, rsi, rw, private anonymous [noreserve], -1, 0); a
 * negative result to fail */
static void mmap_or(struct x64_ctx *C, int noreserve, uint32_t fail)
{
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, 0);
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, 3);
	x64_em_mov_ri(C, X64_SZ32, X64_R10, 0x22u | (noreserve ? 0x4000u : 0u));
	x64_em_mov_ri(C, X64_SZ64, X64_R8, -1);
	x64_em_mov_ri(C, X64_SZ32, X64_R9, 0);
	x64_em_syscall(C, X64_SYS_MMAP);
	x64_em_test_rr(C, X64_SZ64, X64_RAX, X64_RAX);
	x64_em_jcc(C, X64_CC_S, fail);
}

/* rt_sigprocmask(SIG_SETMASK, [rsp + set], [rsp + old] or NULL, 8) */
static void setmask(struct x64_ctx *C, int32_t set, int32_t old)
{
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, LINUX_SIG_SETMASK);
	x64_em_lea(C, X64_RSI, AT(X64_RSP, set));
	if (old < 0)
		x64_em_mov_ri(C, X64_SZ32, X64_RDX, 0);
	else
		x64_em_lea(C, X64_RDX, AT(X64_RSP, old));
	x64_em_mov_ri(C, X64_SZ32, X64_R10, 8);
	x64_em_syscall(C, X64_SYS_RT_SIGPROCMASK);
}

/* Static executables install the block directly as the thread pointer. */
static void emit_clone(struct x64_ctx *C, uint32_t entry, uint64_t stack_off, uint32_t made)
{
	/* clone3: struct clone_args at [rsp + 16], 88 bytes */
	for (int32_t o = 16; o < 16 + 88; o += 8)
		store0(C, AT(X64_RSP, o));
	x64_em_mov_ri(C, X64_SZ64, X64_RAX, LINUX_CLONE_THREAD_FLAGS);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 16 + 0), X64_RAX);
	x64_em_lea(C, X64_RAX, AT(X64_R12, SLOT_TID));
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 16 + 16), X64_RAX);   /* child_tid */
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 16 + 24), X64_RAX);   /* parent_tid */
	x64_em_add_imm(C, X64_RAX, X64_R13, (int64_t)stack_off);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 16 + 40), X64_RAX);   /* stack */
	x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RBX, 0));
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 16 + 48), X64_RAX);   /* stack_size */
	x64_em_mov_rm(C, X64_SZ64, X64_R15, AT(X64_RSP, 104));        /* B, kept for the child */
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 16 + 56), X64_R15);   /* tls */
	x64_em_lea(C, X64_RDI, AT(X64_RSP, 16));
	x64_em_mov_ri(C, X64_SZ32, X64_RSI, 88);
	x64_em_syscall(C, X64_SYS_CLONE3);
	/* a kernel (or QEMU's user mode) without clone3: clone(flags, stack,
	 * parent_tid, child_tid, tls), x86-64's order */
	uint32_t have3 = x64_new_label(C);
	x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ64, X64_RAX, -38);   /* -ENOSYS */
	x64_em_jcc(C, X64_CC_NE, have3);
	x64_em_mov_ri(C, X64_SZ64, X64_RDI, LINUX_CLONE_THREAD_FLAGS);
	x64_em_mov_rr(C, X64_SZ64, X64_RSI, X64_R15);
	x64_em_lea(C, X64_RDX, AT(X64_R12, SLOT_TID));
	x64_em_mov_rr(C, X64_SZ64, X64_R10, X64_RDX);
	x64_em_mov_rr(C, X64_SZ64, X64_R8, X64_R15);
	x64_em_syscall(C, X64_SYS_CLONE);
	x64_place_label(C, have3);
	x64_em_test_rr(C, X64_SZ64, X64_RAX, X64_RAX);
	x64_em_jcc(C, X64_CC_NE, made);
	/* the new thread on its stack (rsp = B): the outermost frame, its entry */
	x64_em_mov_ri(C, X64_SZ32, X64_RBP, 0);
	x64_em_mov_rr(C, X64_SZ64, X64_RDI, X64_R15);
	x64_em_push(C, X64_RBP);   /* a return address of 0 */
	x64_emit(C, XM_JMP_SYM)->target = entry;
}

/* The slot's tid acts as a completion futex. Set it before pthread_create,
 * since the child can finish before the parent returns. */
static void emit_pthread_create(struct x64_ctx *C, uint32_t entry)
{
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, 1);
	x64_em_mov_mr(C, X64_SZ32, AT(X64_R12, SLOT_TID), X64_RAX);
	x64_em_lea(C, X64_RDI, AT(X64_R12, SLOT_HANDLE));
	x64_em_mov_ri(C, X64_SZ32, X64_RSI, 0);
	x64_em_lea_sym(C, X64_RDX, entry, 0);
	x64_em_mov_rm(C, X64_SZ64, X64_RCX, AT(X64_RSP, 104));
	x64_em_call_got(C, x64_add_import(C, "pthread_create", X64_PTHREAD_LIB));
	/* pthread_create returns a positive int errno, clone a negative long. */
	x64_em_mov_rr(C, X64_SZ32, X64_RAX, X64_RAX);
	x64_em_unary(C, X64_UN_NEG, X64_SZ64, X64_RAX);
}

/* __gyr_thread_spawn (rdi the program's number, rsi the slot): rax = 0,
 * or -errno with the mappings unmapped. Keeps rbx, r12-r15. Frame: the
 * masks at [rsp], [rsp + 8], the clone_args at [rsp + 16], 88 bytes. */
static void emit_spawn(struct x64_ctx *C)
{
	const struct ds_info *ds = C->ir->p ? C->ir->p->stacks : NULL;
	uint32_t entry = x64_need_helper(C, X64H_THREAD_ENTRY);
	struct x64_fn *fn = helper_fn(C, X64H_THREAD_SPAWN, "__gyr_thread_spawn");
	uint64_t page = page_of(C), guard = x64_align_up64(X64_STACK_GUARD, page);
	uint64_t alt = x64_align_up64(X64_ALTSTACK_SIZE, page);
	uint32_t found = x64_new_label(C), out = x64_new_label(C), nomem = x64_new_label(C);
	uint32_t unmap = x64_new_label(C), no_ds = x64_new_label(C), made = x64_new_label(C);
	uint32_t fail = x64_new_label(C);
	static const uint8_t saved[5] = {X64_RBX, X64_R12, X64_R13, X64_R14, X64_R15};
	fn->stack_frame = 8u + 8u + 40u + 112u;
	x64_em_push(C, X64_RBP);
	x64_em_mov_rr(C, X64_SZ64, X64_RBP, X64_RSP);
	for (int k = 0; k < 5; k++)
		x64_em_push(C, saved[k]);
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 120);   /* rsp 16-aligned */
	/* r12 = the slot, rbx = the descriptor, r15 = the entry */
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
	/* r13 = the mapping: altstack, guard, stack, block; its length at [rsp + 112] */
	x64_em_mov_rm(C, X64_SZ64, X64_RSI, AT(X64_RBX, 0));
	x64_em_alu_rm(C, X64_ALU_ADD, X64_SZ64, X64_RSI, AT(X64_RBX, 8));
	x64_em_add_imm(C, X64_RSI, X64_RSI, (int64_t)(alt + guard));
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 112), X64_RSI);
	mmap_or(C, 0, nomem);
	x64_em_mov_rr(C, X64_SZ64, X64_R13, X64_RAX);
	x64_em_add_imm(C, X64_RDI, X64_R13, (int64_t)alt);
	x64_em_mov_ri(C, X64_SZ64, X64_RSI, (int64_t)guard);
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, 0);
	x64_em_syscall(C, X64_SYS_MPROTECT);
	/* the block B, above the stack, into [rsp + 104] */
	x64_em_add_imm(C, X64_RCX, X64_R13, (int64_t)(alt + guard));
	x64_em_alu_rm(C, X64_ALU_ADD, X64_SZ64, X64_RCX, AT(X64_RBX, 0));
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 104), X64_RCX);
	/* the template after the header: rcx = dst, rdx = src, rax counts */
	{
		uint32_t loop = x64_new_label(C), done = x64_new_label(C);
		x64_em_add_imm(C, X64_RCX, X64_RCX, X64_THREAD_HEADER);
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
	x64_em_mov_rm(C, X64_SZ64, X64_RCX, AT(X64_RSP, 104));
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RCX, X64_TB_SLOT), X64_R12);
	x64_em_add_imm(C, X64_RAX, X64_R13, (int64_t)alt);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RCX, X64_TB_GUARD), X64_RAX);
	x64_em_add_imm(C, X64_RAX, X64_RAX, (int64_t)guard);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RCX, X64_TB_LOW), X64_RAX);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RCX, X64_TB_TOP), X64_RCX);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RCX, X64_TB_ENTRY), X64_R15);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RCX, X64_TB_SELF), X64_RCX);
	x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RBX, 32));
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RCX, X64_TB_PROG), X64_RAX);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_R12, SLOT_MAP), X64_R13);
	x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RSP, 112));
	x64_em_mov_mr(C, X64_SZ64, AT(X64_R12, SLOT_MAP_LEN), X64_RAX);
	store0(C, AT(X64_R12, SLOT_DS));
	store0(C, AT(X64_R12, SLOT_DS_LEN));
	/* its data stacks, their guards as _start makes main's */
	x64_em_mov_rm(C, X64_SZ64, X64_RSI, AT(X64_RBX, 24));
	x64_em_test_rr(C, X64_SZ64, X64_RSI, X64_RSI);
	x64_em_jcc(C, X64_CC_E, no_ds);
	mmap_or(C, 1, unmap);
	x64_em_mov_rr(C, X64_SZ64, X64_R14, X64_RAX);
	x64_em_mov_rm(C, X64_SZ64, X64_RCX, AT(X64_RSP, 104));
	x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RBX, 24));
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RCX, X64_TB_DS), X64_R14);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RCX, X64_TB_DS_LEN), X64_RAX);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_R12, SLOT_DS), X64_R14);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_R12, SLOT_DS_LEN), X64_RAX);
	for (uint32_t k = 0; ds && ds->guard && k < ds->ns; k++) {
		x64_em_add_imm(C, X64_RDI, X64_R14, (int64_t)ds->s[k].guard_at);
		x64_em_mov_ri(C, X64_SZ64, X64_RSI, ds->guard);
		x64_em_mov_ri(C, X64_SZ32, X64_RDX, 0);
		x64_em_syscall(C, X64_SYS_MPROTECT);
	}
	x64_place_label(C, no_ds);
	/* the signals blocked while the thread is made: it starts with them blocked */
	x64_em_mov_ri(C, X64_SZ64, X64_RAX, (int64_t)LINUX_THREAD_MASK);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 0), X64_RAX);
	store0(C, AT(X64_RSP, 8));
	setmask(C, 0, 8);
	if (C->pthreads)
		emit_pthread_create(C, entry);
	else
		emit_clone(C, entry, alt + guard, made);
	x64_place_label(C, made);
	x64_em_mov_rr(C, X64_SZ64, X64_R15, X64_RAX);   /* tid, or -errno */
	setmask(C, 8, -1);
	x64_em_test_rr(C, X64_SZ64, X64_R15, X64_R15);
	x64_em_jcc(C, X64_CC_S, fail);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, 0);
	x64_em_jmp(C, out);
	x64_place_label(C, fail);   /* refused: what was mapped unmapped */
	{
		uint32_t keep = x64_new_label(C);
		x64_em_test_rr(C, X64_SZ64, X64_R14, X64_R14);
		x64_em_jcc(C, X64_CC_E, keep);
		x64_em_mov_rr(C, X64_SZ64, X64_RDI, X64_R14);
		x64_em_mov_rm(C, X64_SZ64, X64_RSI, AT(X64_RBX, 24));
		x64_em_syscall(C, X64_SYS_MUNMAP);
		x64_place_label(C, keep);
		x64_em_mov_rr(C, X64_SZ64, X64_RDI, X64_R13);
		x64_em_mov_rm(C, X64_SZ64, X64_RSI, AT(X64_RSP, 112));
		x64_em_syscall(C, X64_SYS_MUNMAP);
		x64_em_mov_rr(C, X64_SZ64, X64_RAX, X64_R15);
		x64_em_jmp(C, out);
	}
	x64_place_label(C, unmap);
	x64_em_mov_rr(C, X64_SZ64, X64_RDI, X64_R13);
	x64_em_mov_rm(C, X64_SZ64, X64_RSI, AT(X64_RSP, 112));
	x64_em_syscall(C, X64_SYS_MUNMAP);
	x64_place_label(C, nomem);
	x64_em_mov_ri(C, X64_SZ64, X64_RAX, -LINUX_ENOMEM);
	x64_place_label(C, out);
	x64_em_lea(C, X64_RSP, AT(X64_RBP, -40));
	for (int k = 5; k-- > 0;)
		x64_em_pop(C, saved[k]);
	x64_em_pop(C, X64_RBP);
	x64_emit(C, XM_RET);
}

static const uint8_t pthread_saved[] = {X64_RBP, X64_RBX, X64_R12, X64_R13, X64_R14, X64_R15};

static void set_pthread_block(struct x64_ctx *C, uint8_t reg)
{
	uint8_t code[16] = {0x64};   /* mov fs:[X64_TLS_BLOCK], reg */
	size_t n = x64_mov_mr(code + 1, X64_SZ64, AT(X64_NO_REG, X64_TLS_BLOCK), reg);
	x64_em_raw(C, code, n + 1);
}

/* __gyr_thread_entry (rdi = B): its alternate signal stack, its entry,
 * and the thread's end with state 2 and the entry's result */
static void emit_entry(struct x64_ctx *C)
{
	uint32_t ex = x64_need_helper(C, X64H_THREAD_EXIT);
	struct x64_fn *fn = helper_fn(C, X64H_THREAD_ENTRY, "__gyr_thread_entry");
	uint64_t alt = x64_align_up64(X64_ALTSTACK_SIZE, page_of(C));
	fn->stack_frame = 8u + 40u;
	if (C->pthreads) {
		/* Preserve the pthread caller's frame outside the Gyr stack.
		 * B is page aligned and immediately above that stack. */
		for (size_t i = 0; i < sizeof pthread_saved; i++)
			x64_em_push(C, pthread_saved[i]);
		x64_em_mov_mr(C, X64_SZ64, AT(X64_RDI, X64_TB_PTHREAD_SP), X64_RSP);
		set_pthread_block(C, X64_RDI);
		x64_em_mov_rr(C, X64_SZ64, X64_RSP, X64_RDI);
		x64_em_mov_ri(C, X64_SZ32, X64_RBP, 0);
		x64_em_push(C, X64_RBP);
	}
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 40);
	x64_em_mov_rr(C, X64_SZ64, X64_RBX, X64_RDI);
	/* stack_t: ss_sp, ss_flags, ss_size at [rsp] */
	x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RBX, X64_TB_GUARD));
	x64_em_add_imm(C, X64_RAX, X64_RAX, -(int64_t)alt);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 0), X64_RAX);
	store0(C, AT(X64_RSP, 8));
	x64_em_mov_ri(C, X64_SZ64, X64_RAX, (int64_t)alt);
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RSP, 16), X64_RAX);
	x64_em_mov_rr(C, X64_SZ64, X64_RDI, X64_RSP);
	x64_em_mov_ri(C, X64_SZ32, X64_RSI, 0);
	x64_em_syscall(C, X64_SYS_SIGALTSTACK);
	if (C->flags & HOST_OPT_PROF)   /* the thread sampled (docs/prof.md §2) */
		x64_em_call_sym(C, x64_need_helper(C, X64H_PROF_THREAD));
	x64_em_mov_rm(C, X64_SZ64, X64_RAX, AT(X64_RBX, X64_TB_ENTRY));
	x64_emit(C, XM_CALL_R)->rd = X64_RAX;
	x64_em_mov_rr(C, X64_SZ64, X64_RSI, X64_RAX);
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, 2);
	x64_em_call_sym(C, ex);
	x64_emit(C, XM_UD2);
}

/* __gyr_thread_exit (edi the state, rsi the result): the result and the
 * state into its slot, a byte to the notify descriptor, then exit (the
 * thread alone; the kernel clears tid and wakes the futex) */
static void emit_exit(struct x64_ctx *C)
{
	struct x64_fn *fn = helper_fn(C, X64H_THREAD_EXIT, "__gyr_thread_exit");
	uint32_t main_thread = x64_new_label(C), quiet = x64_new_label(C);
	fn->stack_frame = 8u + 16u;
	x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, 8);
	x64_emit_tls_base(C, X64_RCX);
	x64_em_test_rr(C, X64_SZ64, X64_RCX, X64_RCX);
	x64_em_jcc(C, X64_CC_E, main_thread);
	x64_em_mov_rm(C, X64_SZ64, X64_RCX, AT(X64_RCX, X64_TB_SLOT));
	x64_em_mov_mr(C, X64_SZ64, AT(X64_RCX, SLOT_RESULT), X64_RSI);
	x64_em_mov_rm(C, X64_SZ32, X64_RBX, AT(X64_RCX, SLOT_NOTIFY));
	struct x64_mi *m = x64_emit(C, XM_XCHG_MR);   /* the state, seq-cst */
	m->sz = X64_SZ32;
	m->rs = X64_RDI;
	m->mem = AT(X64_RCX, SLOT_STATE);
	x64_em_test_rr(C, X64_SZ32, X64_RBX, X64_RBX);
	x64_em_jcc(C, X64_CC_E, quiet);
	m = x64_emit(C, XM_MOV_MI);
	m->sz = X64_SZ8;
	m->mem = AT(X64_RSP, 0);
	m->imm = 0;
	x64_em_lea(C, X64_RDI, AT(X64_RBX, -1));
	x64_em_mov_rr(C, X64_SZ64, X64_RSI, X64_RSP);
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, 1);
	x64_em_syscall(C, X64_SYS_WRITE);
	x64_place_label(C, quiet);
	if (C->pthreads) {
		/* Publish completion for std.thread.ended, which uses a shared
		 * FUTEX_WAIT. Reap joins the pthread before freeing the mapping. */
		x64_emit_tls_base(C, X64_RCX);
		x64_em_mov_rm(C, X64_SZ64, X64_RDI, AT(X64_RCX, X64_TB_SLOT));
		x64_em_add_imm(C, X64_RDI, X64_RDI, SLOT_TID);
		x64_em_mov_ri(C, X64_SZ32, X64_RAX, 0);
		x64_em_mov_mr(C, X64_SZ32, AT(X64_RDI, 0), X64_RAX);
		x64_em_mov_ri(C, X64_SZ32, X64_RSI, 1);   /* FUTEX_WAKE */
		x64_em_mov_ri(C, X64_SZ32, X64_RDX, 1);
		x64_em_syscall(C, X64_SYS_FUTEX);
		x64_emit_tls_base(C, X64_RCX);
		x64_em_mov_rm(C, X64_SZ64, X64_RSP, AT(X64_RCX, X64_TB_PTHREAD_SP));
		x64_em_mov_ri(C, X64_SZ32, X64_RAX, 0);
		set_pthread_block(C, X64_RAX);
		for (size_t i = sizeof pthread_saved; i-- > 0;)
			x64_em_pop(C, pthread_saved[i]);
		x64_emit(C, XM_RET);
	} else {
		x64_em_mov_ri(C, X64_SZ32, X64_RDI, 0);
		x64_em_syscall(C, X64_SYS_EXIT);
		x64_emit(C, XM_UD2);
	}
	x64_place_label(C, main_thread);   /* the process ends, as main's return does */
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, 0);
	x64_em_syscall(C, X64_SYS_EXIT_GROUP);
	x64_emit(C, XM_UD2);
}

/* __gyr_thread_trapped (edi the reason): on a contained thread the reason
 * into its slot and the thread ends with state 3; else it returns,
 * touching rcx and rax alone */
static void emit_trapped(struct x64_ctx *C)
{
	uint32_t ex = x64_need_helper(C, X64H_THREAD_EXIT);
	struct x64_fn *fn = helper_fn(C, X64H_THREAD_TRAPPED, "__gyr_thread_trapped");
	uint32_t no = x64_new_label(C);
	fn->stack_frame = 8u;
	x64_emit_tls_base(C, X64_RCX);
	x64_em_test_rr(C, X64_SZ64, X64_RCX, X64_RCX);
	x64_em_jcc(C, X64_CC_E, no);
	x64_em_mov_rm(C, X64_SZ64, X64_RCX, AT(X64_RCX, X64_TB_SLOT));
	x64_em_mov_rm(C, X64_SZ32, X64_RAX, AT(X64_RCX, SLOT_FLAGS));
	x64_em_alu_ri(C, X64_ALU_AND, X64_SZ32, X64_RAX, 1);   /* contained */
	x64_em_jcc(C, X64_CC_E, no);
	x64_em_mov_mr(C, X64_SZ32, AT(X64_RCX, SLOT_REASON), X64_RDI);
	x64_em_mov_ri(C, X64_SZ32, X64_RSI, 0);
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, 3);
	x64_emit(C, XM_JMP_SYM)->target = ex;
	x64_place_label(C, no);
	x64_emit(C, XM_RET);
}

/* __gyr_thread_reap (rdi the slot): an ended thread's mappings unmapped */
static void emit_reap(struct x64_ctx *C)
{
	struct x64_fn *fn = helper_fn(C, X64H_THREAD_REAP, "__gyr_thread_reap");
	fn->stack_frame = 8u + 16u;
	x64_em_push(C, X64_RBX);
	x64_em_mov_rr(C, X64_SZ64, X64_RBX, X64_RDI);
	if (C->pthreads) {
		uint32_t joined = x64_new_label(C);
		x64_em_mov_rm(C, X64_SZ64, X64_RDI, AT(X64_RBX, SLOT_HANDLE));
		x64_em_mov_ri(C, X64_SZ32, X64_RSI, 0);
		x64_em_call_got(C, x64_add_import(C, "pthread_join", X64_PTHREAD_LIB));
		x64_em_test_rr(C, X64_SZ32, X64_RAX, X64_RAX);
		x64_em_jcc(C, X64_CC_E, joined);
		x64_emit(C, XM_UD2);   /* never release a stack still in use */
		x64_place_label(C, joined);
	}
	for (int k = 0; k < 2; k++) {
		uint32_t skip = x64_new_label(C);
		int32_t at = k ? SLOT_DS : SLOT_MAP, len = k ? SLOT_DS_LEN : SLOT_MAP_LEN;
		x64_em_mov_rm(C, X64_SZ64, X64_RDI, AT(X64_RBX, at));
		x64_em_mov_rm(C, X64_SZ64, X64_RSI, AT(X64_RBX, len));
		x64_em_test_rr(C, X64_SZ64, X64_RDI, X64_RDI);
		x64_em_jcc(C, X64_CC_E, skip);
		x64_em_syscall(C, X64_SYS_MUNMAP);
		store0(C, AT(X64_RBX, at));
		store0(C, AT(X64_RBX, len));
		x64_place_label(C, skip);
	}
	x64_em_pop(C, X64_RBX);
	x64_emit(C, XM_RET);
}

void x64_emit_thread_helpers(struct x64_ctx *C, enum x64_helper h)
{
	switch (h) {
	case X64H_THREAD_SPAWN: emit_spawn(C); break;
	case X64H_THREAD_ENTRY: emit_entry(C); break;
	case X64H_THREAD_EXIT: emit_exit(C); break;
	case X64H_THREAD_TRAPPED: emit_trapped(C); break;
	case X64H_THREAD_REAP: emit_reap(C); break;
	default: break;
	}
}

/* _start: main's thread's block, its self word 0, as fs_base */
void x64_emit_thread_start(struct x64_ctx *C)
{
	if (C->pthreads)
		return;   /* PT_TLS is zero-initialized by the loader */
	if (C->bss_main_tcb_sym == UINT32_MAX)
		C->bss_main_tcb_sym = x64_add_bss(C, X64_THREAD_HEADER, 16u);
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, X64_ARCH_SET_FS);
	x64_em_lea_sym(C, X64_RSI, C->bss_main_tcb_sym, 0);
	x64_em_syscall(C, X64_SYS_ARCH_PRCTL);
}

/* each thread program's stack into its descriptor: the bound of what its
 * entry calls, the margin and the runtime's, a page multiple; the default
 * when unbounded */
void x64_finish_threads(struct x64_ctx *C)
{
	uint64_t page = page_of(C), guard = x64_align_up64(X64_STACK_GUARD, page);
	for (uint32_t k = 1; k <= C->nthreads; k++) {
		const struct ir_func *e = C->ir->thread_entry[k];
		uint64_t d = 0;
		if (e && e->mark < C->ir->nfuncs && C->fn_idx[e->mark] != UINT32_MAX)
			d = x64_fn_bound(C, C->fn_idx[e->mark]);
		uint64_t need = d ? d + X64_STACK_MARGIN + X64_THREAD_RT_STACK : X64_STACK_DEFAULT;
		uint64_t s = x64_align_up64(need, page);
		if (C->tdesc_sym[k] != UINT32_MAX) {
			uint8_t *at = C->extra_ro + C->syms[C->tdesc_sym[k]].idx;
			for (int b = 0; b < 8; b++)
				at[b] = (uint8_t)(s >> (8 * b));
		}
		C->img->threads[k - 1].bound = d;
		C->img->threads[k - 1].stack = s;
		C->img->threads[k - 1].guard = guard;
	}
}
