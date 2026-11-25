/* x86-64 startup (_start) and lazy runtime helpers (Phase 4, Task 69).
 *
 * Keeps minimal Linux static binaries well under 1 KB:
 *  - `_start` is 16 bytes when no data stacks are used (xor ebp, call main,
 *    xor edi, mov eax 231, syscall).
 *  - `mmap` (SYS_mmap = 9) is emitted only when `img->has_data_stacks` is set.
 *  - `__mote_trap` is emitted only when at least one check or trap references it. */

#include "x64_impl.h"

#define LINUX_X64_SYS_WRITE      1
#define LINUX_X64_SYS_MMAP       9
#define LINUX_X64_SYS_EXIT_GROUP 231

#define LINUX_PROT_RW            3    /* PROT_READ | PROT_WRITE */
#define LINUX_MAP_PRIV_ANON      0x22 /* MAP_PRIVATE | MAP_ANONYMOUS */

uint32_t x64_trap_sym(struct x64_ctx *C)
{
	if (C->trap_sym == UINT32_MAX) {
		uint32_t fidx = C->img->nfns;
		x64_fn_add(C, "__mote_trap", X64F_RUNTIME, NULL);
		C->trap_sym = x64_sym_add(C, X64SYM_FN, fidx, "__mote_trap");
	}
	return C->trap_sym;
}

void x64_emit_start(struct x64_ctx *C, uint32_t main_sym, int main_returns_int)
{
	if (C->start_sym == UINT32_MAX)
		return;
	struct x64_fn *fn = &C->img->fns[C->syms[C->start_sym].idx];
	C->cur = fn;

	/* SysV64 ABI: clear frame pointer to mark the deepest stack frame.
	 * On Linux process entry RSP is 16-byte aligned, so `call main` leaves
	 * RSP % 16 == 8 at main's entry as required by SysV64. */
	x64_em_alu_rr(C, X64_ALU_XOR, X64_SZ32, X64_RBP, X64_RBP);

	/* Reserve virtual data-stack region via mmap() ONLY if data stacks are used. */
	if (C->img->has_data_stacks && C->ds_base_sym != UINT32_MAX) {
		uint64_t ds_len = (C->img->hm && C->img->hm->data_stack)
					  ? C->img->hm->data_stack
					  : (256ull * 1024ull * 1024ull);
		x64_em_mov_ri(C, X64_SZ32, X64_RDI, 0);
		x64_em_mov_ri(C, X64_SZ64, X64_RSI, (int64_t)ds_len);
		x64_em_mov_ri(C, X64_SZ32, X64_RDX, LINUX_PROT_RW);
		x64_em_mov_ri(C, X64_SZ32, X64_R10, LINUX_MAP_PRIV_ANON);
		x64_em_mov_ri(C, X64_SZ64, X64_R8, -1);
		x64_em_mov_ri(C, X64_SZ32, X64_R9, 0);
		x64_em_mov_ri(C, X64_SZ32, X64_RAX, LINUX_X64_SYS_MMAP);
		x64_emit(C, XM_SYSCALL);

		struct x64_mi *st = x64_emit(C, XM_STORE_SYM);
		st->sz = X64_SZ64;
		st->rs = X64_RAX;
		st->target = C->ds_base_sym;
		st->imm = 0;
	}

	/* Invoke main(). */
	if (main_sym != UINT32_MAX)
		x64_em_call_sym(C, main_sym);

	/* exit_group(status). */
	if (main_returns_int)
		x64_em_mov_rr(C, X64_SZ32, X64_RDI, X64_RAX);
	else
		x64_em_mov_ri(C, X64_SZ32, X64_RDI, 0);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, LINUX_X64_SYS_EXIT_GROUP);
	x64_emit(C, XM_SYSCALL);
}

void x64_emit_runtime(struct x64_ctx *C)
{
	if (C->trap_sym == UINT32_MAX)
		return;

	static const char msg[] = "mote: trap\n";
	if (C->trap_msg_sym == UINT32_MAX)
		C->trap_msg_sym = x64_add_rodata(C, "__mote_trap_msg", msg,
						 (uint32_t)(sizeof msg - 1u), 1u);

	struct x64_fn *fn = &C->img->fns[C->syms[C->trap_sym].idx];
	C->cur = fn;

	/* Save trap reason (incoming in EDI on SysV64 / ECX on Win64). */
	struct x64_mi *ps = x64_emit(C, XM_PUSH_R);
	ps->rd = C->abi_info.win64 ? X64_RCX : X64_RDI;

	/* write(2, "mote: trap\n", 11) */
	x64_em_mov_ri(C, X64_SZ32, X64_RDI, 2);
	x64_em_lea_sym(C, X64_RSI, C->trap_msg_sym, 0);
	x64_em_mov_ri(C, X64_SZ32, X64_RDX, (int64_t)(sizeof msg - 1u));
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, LINUX_X64_SYS_WRITE);
	x64_emit(C, XM_SYSCALL);

	/* exit_group(128 + reason) */
	struct x64_mi *pp = x64_emit(C, XM_POP_R);
	pp->rd = X64_RDI;
	x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ32, X64_RDI, 128);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, LINUX_X64_SYS_EXIT_GROUP);
	x64_emit(C, XM_SYSCALL);
	x64_emit(C, XM_UD2);
}
