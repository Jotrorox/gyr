/* x86-64 startup (_start) and lazy runtime helpers (Phase 4, Task 69).
 *
 * Keeps minimal Linux static binaries well under 1 KB:
 *  - `_start` is 16 bytes when no data stacks are used (xor ebp, call main,
 *    xor edi, mov eax 231, syscall).
 *  - `mmap` (SYS_mmap = 9) is emitted only when `img->has_data_stacks` is set.
 *  - `__mote_trap` is emitted only when at least one check or trap references it. */

#include "x64_impl.h"
#include "simd.h"

#include <stdio.h>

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

uint32_t x64_cpu_sym(struct x64_ctx *C)
{
	if (C->cpu_sym == UINT32_MAX) {
		uint32_t fidx = C->img->nfns;
		x64_fn_add(C, "__mote_cpu", X64F_RUNTIME, NULL);
		C->cpu_sym = x64_sym_add(C, X64SYM_FN, fidx, "__mote_cpu");
	}
	return C->cpu_sym;
}

/* __mote_cpu (docs/simd.md §9.2): eax = the feature bits of §5.1. sse2
 * always; sse42 when cpuid 1 gives SSSE3, SSE4.1 and SSE4.2 (ecx bits 9,
 * 19, 20); avx2 when the OS saves the YMM state (ecx bit 27, xgetbv 0 bits
 * 1 and 2) and cpuid 7 gives AVX2 (ebx bit 5). rbx saved. */
static void emit_cpu_helper(struct x64_ctx *C)
{
	struct x64_fn *fn = &C->img->fns[C->syms[C->cpu_sym].idx];
	C->cur = fn;
	uint8_t b[16];
	uint32_t no42 = x64_new_label(C), done = x64_new_label(C);
	struct x64_mi *ps = x64_emit(C, XM_PUSH_R);
	ps->rd = X64_RBX;
	x64_em_mov_ri(C, X64_SZ32, X64_R8, 1);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, 1);
	x64_em_alu_rr(C, X64_ALU_XOR, X64_SZ32, X64_RCX, X64_RCX);
	x64_em_raw(C, b, x64_cpuid(b));
	x64_em_mov_rr(C, X64_SZ32, X64_R9, X64_RCX);
	x64_em_mov_rr(C, X64_SZ32, X64_RAX, X64_RCX);
	x64_em_alu_ri(C, X64_ALU_AND, X64_SZ32, X64_RAX, (1 << 9) | (1 << 19) | (1 << 20));
	x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ32, X64_RAX, (1 << 9) | (1 << 19) | (1 << 20));
	x64_em_jcc(C, X64_CC_NE, no42);
	x64_em_alu_ri(C, X64_ALU_OR, X64_SZ32, X64_R8, 2);
	x64_place_label(C, no42);
	struct x64_mi *t = x64_emit(C, XM_TEST_RI);
	t->sz = X64_SZ32;
	t->rd = X64_R9;
	t->imm = 1 << 27;
	x64_em_jcc(C, X64_CC_E, done);
	x64_em_alu_rr(C, X64_ALU_XOR, X64_SZ32, X64_RCX, X64_RCX);
	x64_em_raw(C, b, x64_xgetbv(b));
	x64_em_alu_ri(C, X64_ALU_AND, X64_SZ32, X64_RAX, 6);
	x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ32, X64_RAX, 6);
	x64_em_jcc(C, X64_CC_NE, done);
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, 7);
	x64_em_alu_rr(C, X64_ALU_XOR, X64_SZ32, X64_RCX, X64_RCX);
	x64_em_raw(C, b, x64_cpuid(b));
	t = x64_emit(C, XM_TEST_RI);
	t->sz = X64_SZ32;
	t->rd = X64_RBX;
	t->imm = 1 << 5;
	x64_em_jcc(C, X64_CC_E, done);
	x64_em_alu_ri(C, X64_ALU_OR, X64_SZ32, X64_R8, 4);
	x64_place_label(C, done);
	x64_em_mov_rr(C, X64_SZ32, X64_RAX, X64_R8);
	struct x64_mi *pp = x64_emit(C, XM_POP_R);
	pp->rd = X64_RBX;
	x64_emit(C, XM_RET);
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

	/* cpu.require's features (docs/simd.md §9): refused at once when one
	 * is missing, with status 126. */
	uint32_t req = simd_baseline(C->ir->p) & ~1u;
	if (req) {
		char msg[200];
		int n = snprintf(msg, sizeof msg, "mote: this program needs the CPU feature%s",
				 (req & (req - 1u)) ? "s" : "");
		for (int k = 1; k < SIMD_MAX_FEATURES; k++)
			if (req & (1u << k))
				n += snprintf(msg + n, sizeof msg - (size_t)n, " %s",
					      simd_feature_name(SIMD_ARCH_X86_64, k));
		n += snprintf(msg + n, sizeof msg - (size_t)n, " (cpu.require), which this machine lacks\n");
		uint32_t sym = x64_add_rodata(C, "__mote_cpu_msg", msg, (uint32_t)n, 1u);
		uint32_t ok = x64_new_label(C);
		x64_em_call_sym(C, x64_cpu_sym(C));
		x64_em_alu_ri(C, X64_ALU_AND, X64_SZ32, X64_RAX, (int32_t)req);
		x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ32, X64_RAX, (int32_t)req);
		x64_em_jcc(C, X64_CC_E, ok);
		x64_em_mov_ri(C, X64_SZ32, X64_RDI, 2);
		x64_em_lea_sym(C, X64_RSI, sym, 0);
		x64_em_mov_ri(C, X64_SZ32, X64_RDX, n);
		x64_em_mov_ri(C, X64_SZ32, X64_RAX, LINUX_X64_SYS_WRITE);
		x64_emit(C, XM_SYSCALL);
		x64_em_mov_ri(C, X64_SZ32, X64_RDI, 126);
		x64_em_mov_ri(C, X64_SZ32, X64_RAX, LINUX_X64_SYS_EXIT_GROUP);
		x64_emit(C, XM_SYSCALL);
		x64_place_label(C, ok);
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
	if (C->cpu_sym != UINT32_MAX)
		emit_cpu_helper(C);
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
