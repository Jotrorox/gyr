/* Unit tests for the x86-64 encoder and disassembler (src/x64_enc.h, src/x64_enc.c).
 *
 * Encodes every supported integer, memory/SIB/RIP-relative, atomic, bit-op,
 * control-flow, SSE2 scalar FP, SSE2 128-bit SIMD, SSE4.2, and AVX2 256-bit
 * VEX instruction, checks disassembler round-trip length and mnemonic, and
 * verifies every single byte against LLVM 22 (`clang --target=x86_64-linux-gnu -c`
 * + `llvm-objdump -d`) when installed. */

#define _POSIX_C_SOURCE 200809L

#include "check.h"
#include "x64_enc.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAX_CASES 512

struct enc_case {
	const char *asm_text;   /* Intel-syntax assembly for LLVM cross-check (NULL to skip) */
	const char *want_mnem;  /* expected disasm prefix */
	uint8_t bytes[16];
	size_t len;
};

static struct enc_case cases[MAX_CASES];
static size_t ncases;

static void add_case(const char *asm_text, const char *want_mnem, const uint8_t *b, size_t n)
{
	CHECK(ncases < MAX_CASES);
	CHECK(n > 0 && n <= X64_MAX_INSN);
	if (ncases >= MAX_CASES || n == 0 || n > X64_MAX_INSN)
		return;
	struct enc_case *c = &cases[ncases++];
	c->asm_text = asm_text;
	c->want_mnem = want_mnem;
	memcpy(c->bytes, b, n);
	c->len = n;

	char dbuf[128];
	memset(dbuf, 0, sizeof dbuf);
	size_t dlen = x64_disasm(b, n, 0x401000ull, dbuf, sizeof dbuf);
	if (dlen != n) {
		fprintf(stderr, "disasm length mismatch for '%s': got %zu, want %zu ('%s')\n",
			asm_text ? asm_text : want_mnem, dlen, n, dbuf);
		CHECK(dlen == n);
	}
	if (want_mnem && strncmp(dbuf, want_mnem, strlen(want_mnem)) != 0) {
		fprintf(stderr, "disasm mnemonic mismatch for '%s': got '%s', want prefix '%s'\n",
			asm_text ? asm_text : want_mnem, dbuf, want_mnem);
		CHECK(strncmp(dbuf, want_mnem, strlen(want_mnem)) == 0);
	}
}

static void populate_cases(void)
{
	uint8_t b[16];
	size_t n;

	/* ---- MOV: reg/reg, reg/imm, mem/reg, reg/mem, mem/imm ---- */
	n = x64_mov_rr(b, X64_SZ64, X64_RAX, X64_RBX); add_case("mov rax, rbx", "mov", b, n);
	n = x64_mov_rr(b, X64_SZ64, X64_R12, X64_R15); add_case("mov r12, r15", "mov", b, n);
	n = x64_mov_rr(b, X64_SZ32, X64_RAX, X64_R9);  add_case("mov eax, r9d", "mov", b, n);
	n = x64_mov_rr(b, X64_SZ16, X64_RCX, X64_R8);  add_case("mov cx, r8w", "mov", b, n);
	n = x64_mov_rr(b, X64_SZ8,  X64_RAX, X64_RBX); add_case("mov al, bl", "mov", b, n);
	n = x64_mov_rr(b, X64_SZ8,  X64_RDI, X64_RSI); add_case("mov dil, sil", "mov", b, n);
	n = x64_mov_rr(b, X64_SZ8,  X64_RSP, X64_RBP); add_case("mov spl, bpl", "mov", b, n);

	n = x64_mov_ri32(b, X64_SZ8,  X64_RDI, 0x7f);        add_case("mov dil, 0x7f", "mov", b, n);
	n = x64_mov_ri32(b, X64_SZ16, X64_R10, 0x1234);      add_case("mov r10w, 0x1234", "mov", b, n);
	n = x64_mov_ri32(b, X64_SZ32, X64_RAX, 0x12345678);  add_case("mov eax, 0x12345678", "mov", b, n);
	n = x64_mov_ri32(b, X64_SZ32, X64_R11, 42);          add_case("mov r11d, 42", "mov", b, n);
	n = x64_mov_ri32(b, X64_SZ64, X64_RAX, -12345);      add_case("mov rax, -12345", "mov", b, n);
	n = x64_mov_ri64(b, X64_R15, 0x123456789abcdef0ull); add_case("movabs r15, 0x123456789abcdef0", "movabs", b, n);

	/* Memory addressing edge cases: [rax], [rsp], [r12], [rbp], [r13], disp8, disp32, SIB, RIP-rel */
	n = x64_mov_rm(b, X64_SZ64, X64_RAX, x64_mem_disp(X64_RBX, 0));     add_case("mov rax, qword ptr [rbx]", "mov", b, n);
	n = x64_mov_rm(b, X64_SZ64, X64_RAX, x64_mem_disp(X64_RSP, 0));     add_case("mov rax, qword ptr [rsp]", "mov", b, n);
	n = x64_mov_rm(b, X64_SZ64, X64_RAX, x64_mem_disp(X64_R12, 0));     add_case("mov rax, qword ptr [r12]", "mov", b, n);
	n = x64_mov_rm(b, X64_SZ64, X64_RAX, x64_mem_disp(X64_RBP, 0));     add_case("mov rax, qword ptr [rbp]", "mov", b, n);
	n = x64_mov_rm(b, X64_SZ64, X64_RAX, x64_mem_disp(X64_R13, 0));     add_case("mov rax, qword ptr [r13]", "mov", b, n);
	n = x64_mov_rm(b, X64_SZ64, X64_R8,  x64_mem_disp(X64_RSP, 0x20));  add_case("mov r8, qword ptr [rsp + 0x20]", "mov", b, n);
	n = x64_mov_rm(b, X64_SZ64, X64_R8,  x64_mem_disp(X64_RBP, -0x1000)); add_case("mov r8, qword ptr [rbp - 0x1000]", "mov", b, n);
	n = x64_mov_rm(b, X64_SZ32, X64_R9,  x64_mem_sib(X64_R8, X64_R10, 4, 0x18)); add_case("mov r9d, dword ptr [r8 + r10*4 + 0x18]", "mov", b, n);
	n = x64_mov_rm(b, X64_SZ64, X64_RAX, x64_mem_rip(0x1234));          add_case("mov rax, qword ptr [rip + 0x1234]", "mov", b, n);
	n = x64_mov_mr(b, X64_SZ64, x64_mem_disp(X64_RBP, -8), X64_RDI);    add_case("mov qword ptr [rbp - 8], rdi", "mov", b, n);
	n = x64_mov_mr(b, X64_SZ8,  x64_mem_sib(X64_RAX, X64_RCX, 1, 0), X64_RDI); add_case("mov byte ptr [rax + rcx], dil", "mov", b, n);
	n = x64_mov_mi(b, X64_SZ32, x64_mem_disp(X64_RSP, 16), 0x11223344); add_case("mov dword ptr [rsp + 16], 0x11223344", "mov", b, n);
	n = x64_mov_mi(b, X64_SZ64, x64_mem_disp(X64_RBP, -16), -1);        add_case("mov qword ptr [rbp - 16], -1", "mov", b, n);

	/* MOVZX / MOVSX / MOVSXD */
	n = x64_movzx_rr(b, X64_SZ32, X64_SZ8,  X64_RAX, X64_RDI); add_case("movzx eax, dil", "movzx", b, n);
	n = x64_movzx_rr(b, X64_SZ64, X64_SZ8,  X64_R8,  X64_R9);  add_case("movzx r8, r9b", "movzx", b, n);
	n = x64_movzx_rr(b, X64_SZ32, X64_SZ16, X64_RBX, X64_RCX); add_case("movzx ebx, cx", "movzx", b, n);
	n = x64_movzx_rm(b, X64_SZ32, X64_SZ8,  X64_RAX, x64_mem_disp(X64_RSI, 4)); add_case("movzx eax, byte ptr [rsi + 4]", "movzx", b, n);
	n = x64_movzx_rm(b, X64_SZ32, X64_SZ16, X64_R10, x64_mem_disp(X64_R12, 2)); add_case("movzx r10d, word ptr [r12 + 2]", "movzx", b, n);
	n = x64_movsx_rr(b, X64_SZ64, X64_SZ8,  X64_RAX, X64_RBX); add_case("movsx rax, bl", "movsx", b, n);
	n = x64_movsx_rr(b, X64_SZ64, X64_SZ16, X64_R11, X64_R12); add_case("movsx r11, r12w", "movsx", b, n);
	n = x64_movsx_rm(b, X64_SZ64, X64_SZ8,  X64_RDX, x64_mem_disp(X64_RBP, -1)); add_case("movsx rdx, byte ptr [rbp - 1]", "movsx", b, n);
	n = x64_movsxd_rr(b, X64_RAX, X64_RCX);                    add_case("movsxd rax, ecx", "movsxd", b, n);
	n = x64_movsxd_rm(b, X64_R14, x64_mem_disp(X64_RSP, 8));   add_case("movsxd r14, dword ptr [rsp + 8]", "movsxd", b, n);

	/* LEA, PUSH, POP */
	n = x64_lea(b, X64_SZ64, X64_RDI, x64_mem_rip(0x40));                  add_case("lea rdi, [rip + 0x40]", "lea", b, n);
	n = x64_lea(b, X64_SZ64, X64_RAX, x64_mem_sib(X64_RDI, X64_RSI, 8, 16)); add_case("lea rax, [rdi + rsi*8 + 16]", "lea", b, n);
	n = x64_lea(b, X64_SZ64, X64_R12, x64_mem_disp(X64_RBP, -64));         add_case("lea r12, [rbp - 64]", "lea", b, n);
	n = x64_push_r(b, X64_RBP);  add_case("push rbp", "push", b, n);
	n = x64_push_r(b, X64_R15);  add_case("push r15", "push", b, n);
	n = x64_pop_r(b, X64_RBP);   add_case("pop rbp", "pop", b, n);
	n = x64_pop_r(b, X64_R12);   add_case("pop r12", "pop", b, n);
	n = x64_push_i(b, 7);        add_case("push 7", "push", b, n);
	n = x64_push_i(b, 0x12345);  add_case("push 0x12345", "push", b, n);

	/* ---- ALU (add, sub, and, or, xor, cmp, test) ---- */
	n = x64_alu_rr(b, X64_ALU_ADD, X64_SZ64, X64_RAX, X64_RDI); add_case("add rax, rdi", "add", b, n);
	n = x64_alu_rr(b, X64_ALU_SUB, X64_SZ64, X64_R10, X64_R11); add_case("sub r10, r11", "sub", b, n);
	n = x64_alu_rr(b, X64_ALU_AND, X64_SZ32, X64_RCX, X64_RDX); add_case("and ecx, edx", "and", b, n);
	n = x64_alu_rr(b, X64_ALU_OR,  X64_SZ16, X64_RAX, X64_RBX); add_case("or ax, bx", "or", b, n);
	n = x64_alu_rr(b, X64_ALU_XOR, X64_SZ32, X64_RAX, X64_RAX); add_case("xor eax, eax", "xor", b, n);
	n = x64_alu_rr(b, X64_ALU_CMP, X64_SZ64, X64_RSI, X64_R8);  add_case("cmp rsi, r8", "cmp", b, n);
	n = x64_alu_rr(b, X64_ALU_CMP, X64_SZ8,  X64_RDI, X64_RSI); add_case("cmp dil, sil", "cmp", b, n);

	n = x64_alu_ri(b, X64_ALU_ADD, X64_SZ64, X64_RSP, 32);        add_case("add rsp, 32", "add", b, n);
	n = x64_alu_ri(b, X64_ALU_SUB, X64_SZ64, X64_RSP, 0x200);     add_case("sub rsp, 0x200", "sub", b, n);
	n = x64_alu_ri(b, X64_ALU_ADD, X64_SZ64, X64_RAX, 0x12345);   add_case("add rax, 0x12345", "add", b, n);
	n = x64_alu_ri(b, X64_ALU_AND, X64_SZ32, X64_R9,  0xff00);    add_case("and r9d, 0xff00", "and", b, n);
	n = x64_alu_ri(b, X64_ALU_OR,  X64_SZ8,  X64_RAX, 0x0f);      add_case("or al, 0x0f", "or", b, n);
	n = x64_alu_ri(b, X64_ALU_XOR, X64_SZ8,  X64_RDI, 1);         add_case("xor dil, 1", "xor", b, n);
	n = x64_alu_ri(b, X64_ALU_CMP, X64_SZ64, X64_R12, -1);        add_case("cmp r12, -1", "cmp", b, n);

	n = x64_alu_rm(b, X64_ALU_ADD, X64_SZ64, X64_RAX, x64_mem_disp(X64_RBP, -8));  add_case("add rax, qword ptr [rbp - 8]", "add", b, n);
	n = x64_alu_mr(b, X64_ALU_OR,  X64_SZ32, x64_mem_disp(X64_RDI, 4), X64_RSI);   add_case("or dword ptr [rdi + 4], esi", "or", b, n);
	n = x64_alu_mi(b, X64_ALU_OR,  X64_SZ32, x64_mem_disp(X64_RDI, 0), 0x10);      add_case("or dword ptr [rdi], 0x10", "or", b, n);
	n = x64_alu_mi(b, X64_ALU_AND, X64_SZ32, x64_mem_disp(X64_RDI, 4), 0x12340);   add_case("and dword ptr [rdi + 4], 0x12340", "and", b, n);
	n = x64_alu_mi(b, X64_ALU_OR,  X64_SZ8,  x64_mem_disp(X64_R8, 0), 0x04);       add_case("or byte ptr [r8], 0x04", "or", b, n);

	n = x64_test_rr(b, X64_SZ64, X64_RAX, X64_RAX); add_case("test rax, rax", "test", b, n);
	n = x64_test_rr(b, X64_SZ8,  X64_RDI, X64_RDI); add_case("test dil, dil", "test", b, n);
	n = x64_test_ri(b, X64_SZ64, X64_RAX, 0x12345); add_case("test rax, 0x12345", "test", b, n);
	n = x64_test_ri(b, X64_SZ32, X64_RBX, 0xff);    add_case("test ebx, 0xff", "test", b, n);
	n = x64_test_mi(b, X64_SZ8,  x64_mem_disp(X64_RDI, 0), 1); add_case("test byte ptr [rdi], 1", "test", b, n);

	/* ---- Unary, MUL/IMUL/DIV/IDIV, CDQ/CQO ---- */
	n = x64_unary_r(b, X64_UN_NEG,  X64_SZ64, X64_RAX); add_case("neg rax", "neg", b, n);
	n = x64_unary_r(b, X64_UN_NOT,  X64_SZ32, X64_R10); add_case("not r10d", "not", b, n);
	n = x64_unary_r(b, X64_UN_MUL,  X64_SZ64, X64_RCX); add_case("mul rcx", "mul", b, n);
	n = x64_unary_m(b, X64_UN_NEG, X64_SZ32, x64_mem_disp(X64_RSP, 8)); add_case("neg dword ptr [rsp + 8]", "neg", b, n);
	n = x64_unary_m(b, X64_UN_NOT, X64_SZ64, x64_mem_disp(X64_R13, 0)); add_case("not qword ptr [r13]", "not", b, n);
	n = x64_unary_r(b, X64_UN_IMUL, X64_SZ64, X64_R9);  add_case("imul r9", "imul", b, n);
	n = x64_unary_r(b, X64_UN_DIV,  X64_SZ64, X64_RBX); add_case("div rbx", "div", b, n);
	n = x64_unary_r(b, X64_UN_IDIV, X64_SZ32, X64_R11); add_case("idiv r11d", "idiv", b, n);
	n = x64_imul_rr(b, X64_SZ64, X64_RAX, X64_RDI);             add_case("imul rax, rdi", "imul", b, n);
	n = x64_imul_rm(b, X64_SZ32, X64_R8, x64_mem_disp(X64_RSP, 4)); add_case("imul r8d, dword ptr [rsp + 4]", "imul", b, n);
	n = x64_imul_rri(b, X64_SZ64, X64_RAX, X64_RBX, 10);        add_case("imul rax, rbx, 10", "imul", b, n);
	n = x64_imul_rri(b, X64_SZ64, X64_R12, X64_R13, 1000);      add_case("imul r12, r13, 1000", "imul", b, n);
	n = x64_cdq(b); add_case("cdq", "cdq", b, n);
	n = x64_cqo(b); add_case("cqo", "cqo", b, n);

	/* ---- Shifts, rotates, bit ops, CMOVcc, SETcc, atomics, fences ---- */
	n = x64_shift_ri(b, X64_SH_SHL, X64_SZ64, X64_RAX, 1);  add_case("shl rax, 1", "shl", b, n);
	n = x64_shift_ri(b, X64_SH_SHL, X64_SZ64, X64_RAX, 5);  add_case("shl rax, 5", "shl", b, n);
	n = x64_shift_ri(b, X64_SH_SHR, X64_SZ32, X64_R9,  3);  add_case("shr r9d, 3", "shr", b, n);
	n = x64_shift_ri(b, X64_SH_SAR, X64_SZ64, X64_R14, 63); add_case("sar r14, 63", "sar", b, n);
	n = x64_shift_ri(b, X64_SH_ROL, X64_SZ64, X64_RBX, 7);  add_case("rol rbx, 7", "rol", b, n);
	n = x64_shift_ri(b, X64_SH_ROR, X64_SZ32, X64_RCX, 16); add_case("ror ecx, 16", "ror", b, n);
	n = x64_shift_rcl(b, X64_SH_SHL, X64_SZ64, X64_RAX);    add_case("shl rax, cl", "shl", b, n);
	n = x64_shift_rcl(b, X64_SH_SHR, X64_SZ64, X64_R8);     add_case("shr r8, cl", "shr", b, n);
	n = x64_shift_rcl(b, X64_SH_SAR, X64_SZ32, X64_RDX);    add_case("sar edx, cl", "sar", b, n);

	n = x64_bt_rr(b, X64_BT_BT,  X64_SZ64, X64_RAX, X64_RCX); add_case("bt rax, rcx", "bt", b, n);
	n = x64_bt_rr(b, X64_BT_BTS, X64_SZ64, X64_R8,  X64_R9);  add_case("bts r8, r9", "bts", b, n);
	n = x64_bt_rr(b, X64_BT_BTR, X64_SZ32, X64_RBX, X64_RDX); add_case("btr ebx, edx", "btr", b, n);
	n = x64_bt_rr(b, X64_BT_BTC, X64_SZ64, X64_RSI, X64_RDI); add_case("btc rsi, rdi", "btc", b, n);
	n = x64_bt_ri(b, X64_BT_BT,  X64_SZ64, X64_RAX, 7);       add_case("bt rax, 7", "bt", b, n);
	n = x64_bt_ri(b, X64_BT_BTS, X64_SZ32, X64_R10, 3);       add_case("bts r10d, 3", "bts", b, n);
	n = x64_bswap(b, X64_SZ32, X64_RAX);                      add_case("bswap eax", "bswap", b, n);
	n = x64_bswap(b, X64_SZ64, X64_R12);                      add_case("bswap r12", "bswap", b, n);
	n = x64_lzcnt_rr(b, X64_SZ64, X64_RAX, X64_RBX);          add_case("lzcnt rax, rbx", "lzcnt", b, n);
	n = x64_tzcnt_rr(b, X64_SZ32, X64_R8,  X64_R9);           add_case("tzcnt r8d, r9d", "tzcnt", b, n);
	n = x64_popcnt_rr(b, X64_SZ64, X64_R10, X64_R11);         add_case("popcnt r10, r11", "popcnt", b, n);

	n = x64_cmovcc_rr(b, X64_CC_E,  X64_SZ64, X64_RAX, X64_RBX); add_case("cmove rax, rbx", "cmove", b, n);
	n = x64_cmovcc_rr(b, X64_CC_L,  X64_SZ32, X64_R8,  X64_R9);  add_case("cmovl r8d, r9d", "cmovl", b, n);
	n = x64_cmovcc_rr(b, X64_CC_AE, X64_SZ64, X64_R12, X64_R13); add_case("cmovae r12, r13", "cmovae", b, n);
	n = x64_setcc_r(b, X64_CC_E,  X64_RAX); add_case("sete al", "sete", b, n);
	n = x64_setcc_r(b, X64_CC_NE, X64_RDI); add_case("setne dil", "setne", b, n);
	n = x64_setcc_r(b, X64_CC_G,  X64_R10); add_case("setg r10b", "setg", b, n);

	n = x64_xchg_rr(b, X64_SZ64, X64_RAX, X64_RBX); add_case("xchg rax, rbx", "xchg", b, n);
	n = x64_xchg_rr(b, X64_SZ64, X64_RCX, X64_RDX); add_case("xchg rcx, rdx", "xchg", b, n);
	n = x64_xchg_mr(b, X64_SZ64, x64_mem_disp(X64_RDI, 0), X64_RAX); add_case("xchg qword ptr [rdi], rax", "xchg", b, n);
	n = x64_lock_cmpxchg(b, X64_SZ64, x64_mem_disp(X64_RDI, 0), X64_RSI); add_case("lock cmpxchg qword ptr [rdi], rsi", "lock cmpxchg", b, n);
	n = x64_lock_cmpxchg(b, X64_SZ32, x64_mem_disp(X64_R8, 8), X64_R9);   add_case("lock cmpxchg dword ptr [r8 + 8], r9d", "lock cmpxchg", b, n);
	n = x64_lock_xadd(b, X64_SZ64, x64_mem_disp(X64_RDI, 0), X64_RAX);    add_case("lock xadd qword ptr [rdi], rax", "lock xadd", b, n);
	n = x64_lock_xadd(b, X64_SZ8,  x64_mem_disp(X64_RSI, 1), X64_RDI);    add_case("lock xadd byte ptr [rsi + 1], dil", "lock xadd", b, n);
	n = x64_fence(b, X64_LFENCE); add_case("lfence", "lfence", b, n);
	n = x64_fence(b, X64_MFENCE); add_case("mfence", "mfence", b, n);
	n = x64_fence(b, X64_SFENCE); add_case("sfence", "sfence", b, n);

	/* ---- Control flow & system ---- */
	n = x64_jmp_rel32(b, 0x100);           add_case("L0: jmp L0 + 0x105", "jmp", b, n);
	n = x64_jmp_rel8(b, 0x20);             add_case("L0b: jmp L0b + 0x22", "jmp", b, n);
	n = x64_jcc_rel32(b, X64_CC_E, 0x100); add_case("L1: je L1 + 0x106", "je", b, n);
	n = x64_jcc_rel32(b, X64_CC_L, -0x200); add_case("L2: jl L2 - 0x1fa", "jl", b, n);
	n = x64_jcc_rel8(b, X64_CC_NE, -0x20); add_case("L2b: jne L2b - 0x1e", "jne", b, n);
	n = x64_call_rel32(b, 0x200);          add_case("L3: call L3 + 0x205", "call", b, n);
	n = x64_call_r(b, X64_RAX);            add_case("call rax", "call", b, n);
	n = x64_call_r(b, X64_R11);            add_case("call r11", "call", b, n);
	n = x64_call_m(b, x64_mem_rip(0x2000)); add_case("call qword ptr [rip + 0x2000]", "call", b, n);
	n = x64_jmp_r(b, X64_RCX);             add_case("jmp rcx", "jmp", b, n);
	n = x64_jmp_m(b, x64_mem_rip(0x1000)); add_case("jmp qword ptr [rip + 0x1000]", "jmp", b, n);
	n = x64_ret(b);     add_case("ret", "ret", b, n);
	n = x64_syscall(b); add_case("syscall", "syscall", b, n);
	n = x64_ud2(b);     add_case("ud2", "ud2", b, n);
	n = x64_int3(b);    add_case("int3", "int3", b, n);
	n = x64_nop(b);     add_case("nop", "nop", b, n);
	n = x64_rdtsc(b);   add_case("rdtsc", "rdtsc", b, n);
	n = x64_cpuid(b);   add_case("cpuid", "cpuid", b, n);
	n = x64_pause(b);   add_case("pause", "pause", b, n);

	/* ---- SSE2 scalar FP ---- */
	n = x64_sse_rr(b, X64_SSE_MOVSS, X64_XMM0, X64_XMM1);  add_case("movss xmm0, xmm1", "movss", b, n);
	n = x64_sse_rm(b, X64_SSE_MOVSS, X64_XMM8, x64_mem_disp(X64_RDI, 4)); add_case("movss xmm8, dword ptr [rdi + 4]", "movss", b, n);
	n = x64_sse_mr(b, X64_SSE_MOVSS, x64_mem_disp(X64_RSP, 0), X64_XMM2); add_case("movss dword ptr [rsp], xmm2", "movss", b, n);
	n = x64_sse_rr(b, X64_SSE_MOVSD, X64_XMM3, X64_XMM15); add_case("movsd xmm3, xmm15", "movsd", b, n);
	n = x64_sse_rm(b, X64_SSE_MOVSD, X64_XMM0, x64_mem_rip(0x20)); add_case("movsd xmm0, qword ptr [rip + 0x20]", "movsd", b, n);
	n = x64_sse_mr(b, X64_SSE_MOVSD, x64_mem_disp(X64_RBP, -8), X64_XMM1); add_case("movsd qword ptr [rbp - 8], xmm1", "movsd", b, n);
	n = x64_movd_xr(b, X64_SZ32, X64_XMM0, X64_RAX);       add_case("movd xmm0, eax", "movd", b, n);
	n = x64_movd_xr(b, X64_SZ64, X64_XMM9, X64_R10);       add_case("movq xmm9, r10", "movq", b, n);
	n = x64_movd_rx(b, X64_SZ32, X64_RBX,  X64_XMM4);      add_case("movd ebx, xmm4", "movd", b, n);
	n = x64_movd_rx(b, X64_SZ64, X64_R12,  X64_XMM11);     add_case("movq r12, xmm11", "movq", b, n);
	n = x64_sse_rr(b, X64_SSE_ADDSS, X64_XMM0, X64_XMM1);  add_case("addss xmm0, xmm1", "addss", b, n);
	n = x64_sse_rr(b, X64_SSE_ADDSD, X64_XMM2, X64_XMM10); add_case("addsd xmm2, xmm10", "addsd", b, n);
	n = x64_sse_rr(b, X64_SSE_SUBSS, X64_XMM1, X64_XMM2);  add_case("subss xmm1, xmm2", "subss", b, n);
	n = x64_sse_rr(b, X64_SSE_SUBSD, X64_XMM8, X64_XMM9);  add_case("subsd xmm8, xmm9", "subsd", b, n);
	n = x64_sse_rr(b, X64_SSE_MULSS, X64_XMM3, X64_XMM4);  add_case("mulss xmm3, xmm4", "mulss", b, n);
	n = x64_sse_rr(b, X64_SSE_MULSD, X64_XMM5, X64_XMM6);  add_case("mulsd xmm5, xmm6", "mulsd", b, n);
	n = x64_sse_rr(b, X64_SSE_DIVSS, X64_XMM0, X64_XMM7);  add_case("divss xmm0, xmm7", "divss", b, n);
	n = x64_sse_rr(b, X64_SSE_DIVSD, X64_XMM1, X64_XMM8);  add_case("divsd xmm1, xmm8", "divsd", b, n);
	n = x64_sse_rr(b, X64_SSE_SQRTSS, X64_XMM0, X64_XMM1); add_case("sqrtss xmm0, xmm1", "sqrtss", b, n);
	n = x64_sse_rr(b, X64_SSE_SQRTSD, X64_XMM2, X64_XMM3); add_case("sqrtsd xmm2, xmm3", "sqrtsd", b, n);
	n = x64_sse_rr(b, X64_SSE_UCOMISS, X64_XMM0, X64_XMM1); add_case("ucomiss xmm0, xmm1", "ucomiss", b, n);
	n = x64_sse_rr(b, X64_SSE_UCOMISD, X64_XMM8, X64_XMM9); add_case("ucomisd xmm8, xmm9", "ucomisd", b, n);
	n = x64_sse_rr(b, X64_SSE_CVTSS2SD, X64_XMM0, X64_XMM1); add_case("cvtss2sd xmm0, xmm1", "cvtss2sd", b, n);
	n = x64_sse_rr(b, X64_SSE_CVTSD2SS, X64_XMM1, X64_XMM2); add_case("cvtsd2ss xmm1, xmm2", "cvtsd2ss", b, n);
	n = x64_cvtsi2ss(b, X64_SZ32, X64_XMM0, X64_RAX);      add_case("cvtsi2ss xmm0, eax", "cvtsi2ss", b, n);
	n = x64_cvtsi2ss(b, X64_SZ64, X64_XMM8, X64_R9);       add_case("cvtsi2ss xmm8, r9", "cvtsi2ss", b, n);
	n = x64_cvtsi2sd(b, X64_SZ32, X64_XMM1, X64_RCX);      add_case("cvtsi2sd xmm1, ecx", "cvtsi2sd", b, n);
	n = x64_cvtsi2sd(b, X64_SZ64, X64_XMM2, X64_RDI);      add_case("cvtsi2sd xmm2, rdi", "cvtsi2sd", b, n);
	n = x64_cvttss2si(b, X64_SZ32, X64_RAX, X64_XMM0);     add_case("cvttss2si eax, xmm0", "cvttss2si", b, n);
	n = x64_cvttss2si(b, X64_SZ64, X64_R10, X64_XMM11);    add_case("cvttss2si r10, xmm11", "cvttss2si", b, n);
	n = x64_cvttsd2si(b, X64_SZ32, X64_RDX, X64_XMM1);     add_case("cvttsd2si edx, xmm1", "cvttsd2si", b, n);
	n = x64_cvttsd2si(b, X64_SZ64, X64_RAX, X64_XMM2);     add_case("cvttsd2si rax, xmm2", "cvttsd2si", b, n);
	n = x64_sse_rr(b, X64_SSE_MINSS, X64_XMM0, X64_XMM1);  add_case("minss xmm0, xmm1", "minss", b, n);
	n = x64_sse_rr(b, X64_SSE_MINSD, X64_XMM2, X64_XMM3);  add_case("minsd xmm2, xmm3", "minsd", b, n);
	n = x64_sse_rr(b, X64_SSE_MAXSS, X64_XMM4, X64_XMM5);  add_case("maxss xmm4, xmm5", "maxss", b, n);
	n = x64_sse_rr(b, X64_SSE_MAXSD, X64_XMM6, X64_XMM7);  add_case("maxsd xmm6, xmm7", "maxsd", b, n);
	n = x64_sse_rr(b, X64_SSE_XORPS, X64_XMM0, X64_XMM0);  add_case("xorps xmm0, xmm0", "xorps", b, n);
	n = x64_sse_rr(b, X64_SSE_XORPD, X64_XMM8, X64_XMM8);  add_case("xorpd xmm8, xmm8", "xorpd", b, n);

	/* ---- SSE2 128-bit SIMD ---- */
	n = x64_sse_rm(b, X64_SSE_MOVDQU, X64_XMM0, x64_mem_disp(X64_RDI, 0));  add_case("movdqu xmm0, xmmword ptr [rdi]", "movdqu", b, n);
	n = x64_sse_mr(b, X64_SSE_MOVDQU, x64_mem_disp(X64_RSI, 16), X64_XMM1); add_case("movdqu xmmword ptr [rsi + 16], xmm1", "movdqu", b, n);
	n = x64_sse_rr(b, X64_SSE_MOVDQA, X64_XMM2, X64_XMM3); add_case("movdqa xmm2, xmm3", "movdqa", b, n);
	n = x64_sse_rm(b, X64_SSE_MOVUPS, X64_XMM4, x64_mem_disp(X64_RAX, 0));  add_case("movups xmm4, xmmword ptr [rax]", "movups", b, n);
	n = x64_sse_mr(b, X64_SSE_MOVAPS, x64_mem_disp(X64_RSP, 32), X64_XMM5); add_case("movaps xmmword ptr [rsp + 32], xmm5", "movaps", b, n);
	n = x64_sse_rr(b, X64_SSE_PADDB, X64_XMM0, X64_XMM1);  add_case("paddb xmm0, xmm1", "paddb", b, n);
	n = x64_sse_rr(b, X64_SSE_PADDW, X64_XMM2, X64_XMM3);  add_case("paddw xmm2, xmm3", "paddw", b, n);
	n = x64_sse_rr(b, X64_SSE_PADDD, X64_XMM4, X64_XMM5);  add_case("paddd xmm4, xmm5", "paddd", b, n);
	n = x64_sse_rr(b, X64_SSE_PADDQ, X64_XMM6, X64_XMM7);  add_case("paddq xmm6, xmm7", "paddq", b, n);
	n = x64_sse_rr(b, X64_SSE_PSUBB, X64_XMM0, X64_XMM8);  add_case("psubb xmm0, xmm8", "psubb", b, n);
	n = x64_sse_rr(b, X64_SSE_PSUBW, X64_XMM1, X64_XMM9);  add_case("psubw xmm1, xmm9", "psubw", b, n);
	n = x64_sse_rr(b, X64_SSE_PSUBD, X64_XMM2, X64_XMM10); add_case("psubd xmm2, xmm10", "psubd", b, n);
	n = x64_sse_rr(b, X64_SSE_PSUBQ, X64_XMM3, X64_XMM11); add_case("psubq xmm3, xmm11", "psubq", b, n);
	n = x64_sse_rr(b, X64_SSE_PMULLW, X64_XMM0, X64_XMM1); add_case("pmullw xmm0, xmm1", "pmullw", b, n);
	n = x64_sse_rr(b, X64_SSE_PAND,  X64_XMM0, X64_XMM1);  add_case("pand xmm0, xmm1", "pand", b, n);
	n = x64_sse_rr(b, X64_SSE_POR,   X64_XMM2, X64_XMM3);  add_case("por xmm2, xmm3", "por", b, n);
	n = x64_sse_rr(b, X64_SSE_PXOR,  X64_XMM4, X64_XMM5);  add_case("pxor xmm4, xmm5", "pxor", b, n);
	n = x64_sse_rr(b, X64_SSE_PANDN, X64_XMM6, X64_XMM7);  add_case("pandn xmm6, xmm7", "pandn", b, n);
	n = x64_sse_rr(b, X64_SSE_PCMPEQB, X64_XMM0, X64_XMM1); add_case("pcmpeqb xmm0, xmm1", "pcmpeqb", b, n);
	n = x64_sse_rr(b, X64_SSE_PCMPEQW, X64_XMM2, X64_XMM3); add_case("pcmpeqw xmm2, xmm3", "pcmpeqw", b, n);
	n = x64_sse_rr(b, X64_SSE_PCMPEQD, X64_XMM4, X64_XMM5); add_case("pcmpeqd xmm4, xmm5", "pcmpeqd", b, n);
	n = x64_sse_rr(b, X64_SSE_PCMPGTB, X64_XMM0, X64_XMM1); add_case("pcmpgtb xmm0, xmm1", "pcmpgtb", b, n);
	n = x64_sse_rr(b, X64_SSE_PCMPGTW, X64_XMM2, X64_XMM3); add_case("pcmpgtw xmm2, xmm3", "pcmpgtw", b, n);
	n = x64_sse_rr(b, X64_SSE_PCMPGTD, X64_XMM4, X64_XMM5); add_case("pcmpgtd xmm4, xmm5", "pcmpgtd", b, n);
	n = x64_pmovmskb(b, X64_RAX, X64_XMM0);                add_case("pmovmskb eax, xmm0", "pmovmskb", b, n);
	n = x64_pmovmskb(b, X64_R8,  X64_XMM15);               add_case("pmovmskb r8d, xmm15", "pmovmskb", b, n);
	n = x64_pshufd(b, X64_XMM0, X64_XMM1, 0xe4);           add_case("pshufd xmm0, xmm1, 0xe4", "pshufd", b, n);
	n = x64_pshift_ri(b, X64_PSLLW, X64_XMM0, 2);          add_case("psllw xmm0, 2", "psllw", b, n);
	n = x64_pshift_ri(b, X64_PSLLD, X64_XMM8, 4);          add_case("pslld xmm8, 4", "pslld", b, n);
	n = x64_pshift_ri(b, X64_PSLLQ, X64_XMM1, 8);          add_case("psllq xmm1, 8", "psllq", b, n);
	n = x64_pshift_ri(b, X64_PSRLW, X64_XMM2, 1);          add_case("psrlw xmm2, 1", "psrlw", b, n);
	n = x64_pshift_ri(b, X64_PSRLD, X64_XMM3, 3);          add_case("psrld xmm3, 3", "psrld", b, n);
	n = x64_pshift_ri(b, X64_PSRLQ, X64_XMM4, 5);          add_case("psrlq xmm4, 5", "psrlq", b, n);
	n = x64_pshift_ri(b, X64_PSRAW, X64_XMM5, 7);          add_case("psraw xmm5, 7", "psraw", b, n);
	n = x64_pshift_ri(b, X64_PSRAD, X64_XMM6, 15);         add_case("psrad xmm6, 15", "psrad", b, n);
	n = x64_sse_rr(b, X64_SSE_ADDPS, X64_XMM0, X64_XMM1);  add_case("addps xmm0, xmm1", "addps", b, n);
	n = x64_sse_rr(b, X64_SSE_SUBPS, X64_XMM2, X64_XMM3);  add_case("subps xmm2, xmm3", "subps", b, n);
	n = x64_sse_rr(b, X64_SSE_MULPS, X64_XMM4, X64_XMM5);  add_case("mulps xmm4, xmm5", "mulps", b, n);
	n = x64_sse_rr(b, X64_SSE_DIVPS, X64_XMM6, X64_XMM7);  add_case("divps xmm6, xmm7", "divps", b, n);
	n = x64_sse_rr(b, X64_SSE_ADDPD, X64_XMM0, X64_XMM1);  add_case("addpd xmm0, xmm1", "addpd", b, n);
	n = x64_sse_rr(b, X64_SSE_SUBPD, X64_XMM2, X64_XMM3);  add_case("subpd xmm2, xmm3", "subpd", b, n);
	n = x64_sse_rr(b, X64_SSE_MULPD, X64_XMM4, X64_XMM5);  add_case("mulpd xmm4, xmm5", "mulpd", b, n);
	n = x64_sse_rr(b, X64_SSE_DIVPD, X64_XMM6, X64_XMM7);  add_case("divpd xmm6, xmm7", "divpd", b, n);
	n = x64_sse_rr(b, X64_SSE_MINPS, X64_XMM0, X64_XMM1);  add_case("minps xmm0, xmm1", "minps", b, n);
	n = x64_sse_rr(b, X64_SSE_MAXPS, X64_XMM2, X64_XMM3);  add_case("maxps xmm2, xmm3", "maxps", b, n);
	n = x64_cmpps(b, X64_XMM0, X64_XMM1, 1);               add_case("cmpps xmm0, xmm1, 1", "cmpltps", b, n);
	n = x64_sse_rr(b, X64_SSE_BLENDVPS, X64_XMM1, X64_XMM2); add_case("blendvps xmm1, xmm2, xmm0", "blendvps", b, n);

	/* ---- SSE4.2 ---- */
	n = x64_sse_rr(b, X64_SSE_PMULLD,  X64_XMM0, X64_XMM1);  add_case("pmulld xmm0, xmm1", "pmulld", b, n);
	n = x64_sse_rr(b, X64_SSE_PMINSB,  X64_XMM2, X64_XMM3);  add_case("pminsb xmm2, xmm3", "pminsb", b, n);
	n = x64_sse_rr(b, X64_SSE_PMINSD,  X64_XMM4, X64_XMM5);  add_case("pminsd xmm4, xmm5", "pminsd", b, n);
	n = x64_sse_rr(b, X64_SSE_PMINUW,  X64_XMM6, X64_XMM7);  add_case("pminuw xmm6, xmm7", "pminuw", b, n);
	n = x64_sse_rr(b, X64_SSE_PMINUD,  X64_XMM8, X64_XMM9);  add_case("pminud xmm8, xmm9", "pminud", b, n);
	n = x64_sse_rr(b, X64_SSE_PMAXSB,  X64_XMM0, X64_XMM10); add_case("pmaxsb xmm0, xmm10", "pmaxsb", b, n);
	n = x64_sse_rr(b, X64_SSE_PMAXSD,  X64_XMM1, X64_XMM11); add_case("pmaxsd xmm1, xmm11", "pmaxsd", b, n);
	n = x64_sse_rr(b, X64_SSE_PMAXUW,  X64_XMM2, X64_XMM12); add_case("pmaxuw xmm2, xmm12", "pmaxuw", b, n);
	n = x64_sse_rr(b, X64_SSE_PMAXUD,  X64_XMM3, X64_XMM13); add_case("pmaxud xmm3, xmm13", "pmaxud", b, n);
	n = x64_sse_rr(b, X64_SSE_PCMPEQQ, X64_XMM4, X64_XMM14); add_case("pcmpeqq xmm4, xmm14", "pcmpeqq", b, n);
	n = x64_sse_rr(b, X64_SSE_PCMPGTQ, X64_XMM5, X64_XMM15); add_case("pcmpgtq xmm5, xmm15", "pcmpgtq", b, n);
	n = x64_sse_rr(b, X64_SSE_PBLENDVB, X64_XMM1, X64_XMM2); add_case("pblendvb xmm1, xmm2, xmm0", "pblendvb", b, n);
	n = x64_crc32_rr(b, X64_SZ32, X64_SZ8,  X64_RAX, X64_RDI); add_case("crc32 eax, dil", "crc32", b, n);
	n = x64_crc32_rr(b, X64_SZ32, X64_SZ16, X64_RAX, X64_RBX); add_case("crc32 eax, bx", "crc32", b, n);
	n = x64_crc32_rr(b, X64_SZ32, X64_SZ32, X64_R8,  X64_R9);  add_case("crc32 r8d, r9d", "crc32", b, n);
	n = x64_crc32_rr(b, X64_SZ64, X64_SZ64, X64_RAX, X64_R12); add_case("crc32 rax, r12", "crc32", b, n);
	n = x64_crc32_rm(b, X64_SZ64, X64_SZ64, X64_RAX, x64_mem_disp(X64_RDI, 8)); add_case("crc32 rax, qword ptr [rdi + 8]", "crc32", b, n);

	/* ---- AVX2 256-bit VEX (both 2-byte C5 and 3-byte C4 forms) ---- */
	n = x64_avx_rm(b, X64_AVX_VMOVDQU, 1, X64_XMM0, 0, x64_mem_disp(X64_RDI, 0));  add_case("vmovdqu ymm0, ymmword ptr [rdi]", "vmovdqu", b, n);
	n = x64_avx_mr(b, X64_AVX_VMOVDQU, 1, x64_mem_disp(X64_R8, 32), X64_XMM9);     add_case("vmovdqu ymmword ptr [r8 + 32], ymm9", "vmovdqu", b, n);
	n = x64_avx_rm(b, X64_AVX_VMOVUPS, 1, X64_XMM1, 0, x64_mem_sib(X64_R8, X64_R9, 4, 0x10)); add_case("vmovups ymm1, ymmword ptr [r8 + r9*4 + 0x10]", "vmovups", b, n);
	n = x64_avx_mr(b, X64_AVX_VMOVUPS, 1, x64_mem_disp(X64_RSI, 0), X64_XMM2);     add_case("vmovups ymmword ptr [rsi], ymm2", "vmovups", b, n);
	n = x64_avx_rr(b, X64_AVX_VPADDB,  1, X64_XMM0, X64_XMM1, X64_XMM2);  add_case("vpaddb ymm0, ymm1, ymm2", "vpaddb", b, n);
	n = x64_avx_rr(b, X64_AVX_VPADDW,  1, X64_XMM3, X64_XMM4, X64_XMM5);  add_case("vpaddw ymm3, ymm4, ymm5", "vpaddw", b, n);
	n = x64_avx_rr(b, X64_AVX_VPADDD,  1, X64_XMM8, X64_XMM9, X64_XMM10); add_case("vpaddd ymm8, ymm9, ymm10", "vpaddd", b, n);
	n = x64_avx_rr(b, X64_AVX_VPADDQ,  1, X64_XMM0, X64_XMM7, X64_XMM6);  add_case("vpaddq ymm0, ymm7, ymm6", "vpaddq", b, n);
	n = x64_avx_rr(b, X64_AVX_VPSUBB,  1, X64_XMM1, X64_XMM2, X64_XMM3);  add_case("vpsubb ymm1, ymm2, ymm3", "vpsubb", b, n);
	n = x64_avx_rr(b, X64_AVX_VPSUBW,  1, X64_XMM2, X64_XMM3, X64_XMM4);  add_case("vpsubw ymm2, ymm3, ymm4", "vpsubw", b, n);
	n = x64_avx_rr(b, X64_AVX_VPSUBD,  1, X64_XMM3, X64_XMM4, X64_XMM5);  add_case("vpsubd ymm3, ymm4, ymm5", "vpsubd", b, n);
	n = x64_avx_rr(b, X64_AVX_VPSUBQ,  1, X64_XMM4, X64_XMM5, X64_XMM6);  add_case("vpsubq ymm4, ymm5, ymm6", "vpsubq", b, n);
	n = x64_avx_rr(b, X64_AVX_VPMULLD, 1, X64_XMM0, X64_XMM1, X64_XMM2);  add_case("vpmulld ymm0, ymm1, ymm2", "vpmulld", b, n);
	n = x64_avx_rr(b, X64_AVX_VPAND,   1, X64_XMM0, X64_XMM1, X64_XMM2);  add_case("vpand ymm0, ymm1, ymm2", "vpand", b, n);
	n = x64_avx_rr(b, X64_AVX_VPOR,    1, X64_XMM3, X64_XMM4, X64_XMM5);  add_case("vpor ymm3, ymm4, ymm5", "vpor", b, n);
	n = x64_avx_rr(b, X64_AVX_VPXOR,   1, X64_XMM8, X64_XMM8, X64_XMM8);  add_case("vpxor ymm8, ymm8, ymm8", "vpxor", b, n);
	n = x64_avx_rr(b, X64_AVX_VPCMPEQB, 1, X64_XMM0, X64_XMM1, X64_XMM2); add_case("vpcmpeqb ymm0, ymm1, ymm2", "vpcmpeqb", b, n);
	n = x64_avx_rr(b, X64_AVX_VPCMPEQW, 1, X64_XMM1, X64_XMM2, X64_XMM3); add_case("vpcmpeqw ymm1, ymm2, ymm3", "vpcmpeqw", b, n);
	n = x64_avx_rr(b, X64_AVX_VPCMPEQD, 1, X64_XMM2, X64_XMM3, X64_XMM4); add_case("vpcmpeqd ymm2, ymm3, ymm4", "vpcmpeqd", b, n);
	n = x64_avx_rr(b, X64_AVX_VPCMPEQQ, 1, X64_XMM3, X64_XMM4, X64_XMM5); add_case("vpcmpeqq ymm3, ymm4, ymm5", "vpcmpeqq", b, n);
	n = x64_avx_rr(b, X64_AVX_VPCMPGTB, 1, X64_XMM0, X64_XMM1, X64_XMM2); add_case("vpcmpgtb ymm0, ymm1, ymm2", "vpcmpgtb", b, n);
	n = x64_avx_rr(b, X64_AVX_VPCMPGTW, 1, X64_XMM1, X64_XMM2, X64_XMM3); add_case("vpcmpgtw ymm1, ymm2, ymm3", "vpcmpgtw", b, n);
	n = x64_avx_rr(b, X64_AVX_VPCMPGTD, 1, X64_XMM2, X64_XMM3, X64_XMM4); add_case("vpcmpgtd ymm2, ymm3, ymm4", "vpcmpgtd", b, n);
	n = x64_avx_rr(b, X64_AVX_VPCMPGTQ, 1, X64_XMM3, X64_XMM4, X64_XMM5); add_case("vpcmpgtq ymm3, ymm4, ymm5", "vpcmpgtq", b, n);
	n = x64_vpmovmskb(b, 1, X64_RAX, X64_XMM1);                           add_case("vpmovmskb eax, ymm1", "vpmovmskb", b, n);
	n = x64_vpmovmskb(b, 1, X64_R8,  X64_XMM12);                          add_case("vpmovmskb r8d, ymm12", "vpmovmskb", b, n);
	n = x64_avx_rr(b, X64_AVX_VADDPS,  1, X64_XMM0, X64_XMM1, X64_XMM2);  add_case("vaddps ymm0, ymm1, ymm2", "vaddps", b, n);
	n = x64_avx_rr(b, X64_AVX_VSUBPS,  1, X64_XMM3, X64_XMM4, X64_XMM5);  add_case("vsubps ymm3, ymm4, ymm5", "vsubps", b, n);
	n = x64_avx_rr(b, X64_AVX_VMULPS,  1, X64_XMM6, X64_XMM7, X64_XMM8);  add_case("vmulps ymm6, ymm7, ymm8", "vmulps", b, n);
	n = x64_avx_rr(b, X64_AVX_VDIVPS,  1, X64_XMM9, X64_XMM10, X64_XMM11); add_case("vdivps ymm9, ymm10, ymm11", "vdivps", b, n);
	n = x64_avx_rr(b, X64_AVX_VADDPD,  1, X64_XMM0, X64_XMM1, X64_XMM2);  add_case("vaddpd ymm0, ymm1, ymm2", "vaddpd", b, n);
	n = x64_avx_rr(b, X64_AVX_VSUBPD,  1, X64_XMM3, X64_XMM4, X64_XMM5);  add_case("vsubpd ymm3, ymm4, ymm5", "vsubpd", b, n);
	n = x64_avx_rr(b, X64_AVX_VMULPD,  1, X64_XMM6, X64_XMM7, X64_XMM8);  add_case("vmulpd ymm6, ymm7, ymm8", "vmulpd", b, n);
	n = x64_avx_rr(b, X64_AVX_VDIVPD,  1, X64_XMM9, X64_XMM10, X64_XMM11); add_case("vdivpd ymm9, ymm10, ymm11", "vdivpd", b, n);
	n = x64_avx_rr(b, X64_AVX_VPBROADCASTB, 1, X64_XMM0, 0, X64_XMM1);    add_case("vpbroadcastb ymm0, xmm1", "vpbroadcastb", b, n);
	n = x64_avx_rr(b, X64_AVX_VPBROADCASTW, 1, X64_XMM2, 0, X64_XMM3);    add_case("vpbroadcastw ymm2, xmm3", "vpbroadcastw", b, n);
	n = x64_avx_rm(b, X64_AVX_VPBROADCASTD, 1, X64_XMM8, 0, x64_mem_disp(X64_RAX, 0)); add_case("vpbroadcastd ymm8, dword ptr [rax]", "vpbroadcastd", b, n);
	n = x64_avx_rm(b, X64_AVX_VPBROADCASTQ, 1, X64_XMM9, 0, x64_mem_disp(X64_RBX, 8)); add_case("vpbroadcastq ymm9, qword ptr [rbx + 8]", "vpbroadcastq", b, n);
	n = x64_avx_rr(b, X64_AVX_VBROADCASTSS, 1, X64_XMM1, 0, X64_XMM2);    add_case("vbroadcastss ymm1, xmm2", "vbroadcastss", b, n);
	n = x64_avx_rm(b, X64_AVX_VBROADCASTSD, 1, X64_XMM3, 0, x64_mem_disp(X64_RDI, 0)); add_case("vbroadcastsd ymm3, qword ptr [rdi]", "vbroadcastsd", b, n);
	n = x64_vzeroupper(b);                                                add_case("vzeroupper", "vzeroupper", b, n);
	/* std.simd's (docs/simd.md §7) */
	n = x64_sse_rr(b, X64_SSE_PSADBW, X64_XMM14, X64_XMM15); add_case("psadbw xmm14, xmm15", "psadbw", b, n);
	n = x64_sse_rr(b, X64_SSE_PUNPCKLBW, X64_XMM1, X64_XMM1); add_case("punpcklbw xmm1, xmm1", "punpcklbw", b, n);
	n = x64_sse_rr(b, X64_SSE_PUNPCKLWD, X64_XMM9, X64_XMM9); add_case("punpcklwd xmm9, xmm9", "punpcklwd", b, n);
	n = x64_sse_rr(b, X64_SSE_PUNPCKLQDQ, X64_XMM2, X64_XMM3); add_case("punpcklqdq xmm2, xmm3", "punpcklqdq", b, n);
	n = x64_sse_rr(b, X64_SSE_PMINUB, X64_XMM0, X64_XMM1); add_case("pminub xmm0, xmm1", "pminub", b, n);
	n = x64_sse_rr(b, X64_SSE_PMAXUB, X64_XMM8, X64_XMM1); add_case("pmaxub xmm8, xmm1", "pmaxub", b, n);
	n = x64_sse_rr(b, X64_SSE_PMINSW, X64_XMM2, X64_XMM10); add_case("pminsw xmm2, xmm10", "pminsw", b, n);
	n = x64_sse_rr(b, X64_SSE_PMAXSW, X64_XMM3, X64_XMM4); add_case("pmaxsw xmm3, xmm4", "pmaxsw", b, n);
	n = x64_sse_rr(b, X64_SSE_PSLLW_X, X64_XMM0, X64_XMM15); add_case("psllw xmm0, xmm15", "psllw", b, n);
	n = x64_sse_rr(b, X64_SSE_PSLLD_X, X64_XMM1, X64_XMM15); add_case("pslld xmm1, xmm15", "pslld", b, n);
	n = x64_sse_rr(b, X64_SSE_PSLLQ_X, X64_XMM2, X64_XMM15); add_case("psllq xmm2, xmm15", "psllq", b, n);
	n = x64_sse_rr(b, X64_SSE_PSRLW_X, X64_XMM3, X64_XMM15); add_case("psrlw xmm3, xmm15", "psrlw", b, n);
	n = x64_sse_rr(b, X64_SSE_PSRLD_X, X64_XMM4, X64_XMM15); add_case("psrld xmm4, xmm15", "psrld", b, n);
	n = x64_sse_rr(b, X64_SSE_PSRLQ_X, X64_XMM5, X64_XMM15); add_case("psrlq xmm5, xmm15", "psrlq", b, n);
	n = x64_sse_rr(b, X64_SSE_PSRAW_X, X64_XMM6, X64_XMM15); add_case("psraw xmm6, xmm15", "psraw", b, n);
	n = x64_sse_rr(b, X64_SSE_PSRAD_X, X64_XMM7, X64_XMM15); add_case("psrad xmm7, xmm15", "psrad", b, n);
	n = x64_sse_rr(b, X64_SSE_MINPD, X64_XMM0, X64_XMM1); add_case("minpd xmm0, xmm1", "minpd", b, n);
	n = x64_sse_rr(b, X64_SSE_MAXPD, X64_XMM0, X64_XMM9); add_case("maxpd xmm0, xmm9", "maxpd", b, n);
	/* the conversions of the stage vectorize (docs/simd.md §7, §12) */
	n = x64_sse_rr(b, X64_SSE_PUNPCKHBW, X64_XMM1, X64_XMM15); add_case("punpckhbw xmm1, xmm15", "punpckhbw", b, n);
	n = x64_sse_rr(b, X64_SSE_PUNPCKHWD, X64_XMM9, X64_XMM9); add_case("punpckhwd xmm9, xmm9", "punpckhwd", b, n);
	n = x64_sse_rr(b, X64_SSE_PUNPCKLDQ, X64_XMM2, X64_XMM14); add_case("punpckldq xmm2, xmm14", "punpckldq", b, n);
	n = x64_sse_rr(b, X64_SSE_PUNPCKHDQ, X64_XMM10, X64_XMM3); add_case("punpckhdq xmm10, xmm3", "punpckhdq", b, n);
	n = x64_sse_rr(b, X64_SSE_PACKUSWB, X64_XMM14, X64_XMM15); add_case("packuswb xmm14, xmm15", "packuswb", b, n);
	n = x64_sse_rr(b, X64_SSE_PACKSSDW, X64_XMM0, X64_XMM1); add_case("packssdw xmm0, xmm1", "packssdw", b, n);
	n = x64_cmppd(b, X64_XMM0, X64_XMM1, 1); add_case("cmppd xmm0, xmm1, 1", "cmpltpd", b, n);
	n = x64_vcmpfp(b, 0, 1, X64_XMM0, X64_XMM1, X64_XMM2, 1); add_case("vcmpps ymm0, ymm1, ymm2, 1", "vcmpltps", b, n);
	n = x64_vcmpfp(b, 1, 1, X64_XMM8, X64_XMM9, X64_XMM10, 2); add_case("vcmppd ymm8, ymm9, ymm10, 2", "vcmplepd", b, n);
	n = x64_vpshift_ri(b, X64_PSLLW, 1, X64_XMM0, X64_XMM1, 3); add_case("vpsllw ymm0, ymm1, 3", "vpsllw", b, n);
	n = x64_vpshift_ri(b, X64_PSRLD, 1, X64_XMM8, X64_XMM9, 5); add_case("vpsrld ymm8, ymm9, 5", "vpsrld", b, n);
	n = x64_vpshift_ri(b, X64_PSRAD, 1, X64_XMM2, X64_XMM10, 7); add_case("vpsrad ymm2, ymm10, 7", "vpsrad", b, n);
	n = x64_vpshift_ri(b, X64_PSLLQ, 1, X64_XMM11, X64_XMM3, 9); add_case("vpsllq ymm11, ymm3, 9", "vpsllq", b, n);
	n = x64_avx_rr(b, X64_AVX_VPMOVSXBW, 1, X64_XMM0, 0, X64_XMM1); add_case("vpmovsxbw ymm0, xmm1", "vpmovsxbw", b, n);
	n = x64_avx_rr(b, X64_AVX_VPMOVSXWD, 1, X64_XMM8, 0, X64_XMM9); add_case("vpmovsxwd ymm8, xmm9", "vpmovsxwd", b, n);
	n = x64_avx_rr(b, X64_AVX_VPMOVSXDQ, 1, X64_XMM2, 0, X64_XMM10); add_case("vpmovsxdq ymm2, xmm10", "vpmovsxdq", b, n);
	n = x64_avx_rr(b, X64_AVX_VPMOVZXBW, 1, X64_XMM3, 0, X64_XMM4); add_case("vpmovzxbw ymm3, xmm4", "vpmovzxbw", b, n);
	n = x64_avx_rr(b, X64_AVX_VPMOVZXWD, 1, X64_XMM5, 0, X64_XMM11); add_case("vpmovzxwd ymm5, xmm11", "vpmovzxwd", b, n);
	n = x64_avx_rr(b, X64_AVX_VPMOVZXDQ, 1, X64_XMM12, 0, X64_XMM6); add_case("vpmovzxdq ymm12, xmm6", "vpmovzxdq", b, n);
	n = x64_avx_rr(b, X64_AVX_VPACKUSWB, 1, X64_XMM0, X64_XMM1, X64_XMM2); add_case("vpackuswb ymm0, ymm1, ymm2", "vpackuswb", b, n);
	n = x64_avx_rr(b, X64_AVX_VPACKSSDW, 1, X64_XMM8, X64_XMM9, X64_XMM10); add_case("vpackssdw ymm8, ymm9, ymm10", "vpackssdw", b, n);
	n = x64_avx_rr(b, X64_AVX_VPSLLW_X, 1, X64_XMM0, X64_XMM1, X64_XMM15); add_case("vpsllw ymm0, ymm1, xmm15", "vpsllw", b, n);
	n = x64_avx_rr(b, X64_AVX_VPSLLD_X, 1, X64_XMM2, X64_XMM3, X64_XMM15); add_case("vpslld ymm2, ymm3, xmm15", "vpslld", b, n);
	n = x64_avx_rr(b, X64_AVX_VPSLLQ_X, 1, X64_XMM4, X64_XMM5, X64_XMM15); add_case("vpsllq ymm4, ymm5, xmm15", "vpsllq", b, n);
	n = x64_avx_rr(b, X64_AVX_VPSRLW_X, 1, X64_XMM6, X64_XMM7, X64_XMM15); add_case("vpsrlw ymm6, ymm7, xmm15", "vpsrlw", b, n);
	n = x64_avx_rr(b, X64_AVX_VPSRLD_X, 1, X64_XMM8, X64_XMM9, X64_XMM15); add_case("vpsrld ymm8, ymm9, xmm15", "vpsrld", b, n);
	n = x64_avx_rr(b, X64_AVX_VPSRLQ_X, 1, X64_XMM10, X64_XMM11, X64_XMM15); add_case("vpsrlq ymm10, ymm11, xmm15", "vpsrlq", b, n);
	n = x64_avx_rr(b, X64_AVX_VPSRAW_X, 1, X64_XMM0, X64_XMM8, X64_XMM15); add_case("vpsraw ymm0, ymm8, xmm15", "vpsraw", b, n);
	n = x64_avx_rr(b, X64_AVX_VPSRAD_X, 1, X64_XMM1, X64_XMM9, X64_XMM15); add_case("vpsrad ymm1, ymm9, xmm15", "vpsrad", b, n);
	n = x64_vshufps(b, 1, X64_XMM0, X64_XMM1, X64_XMM2, 0x88); add_case("vshufps ymm0, ymm1, ymm2, 0x88", "vshufps", b, n);
	n = x64_vpermq(b, X64_XMM0, X64_XMM1, 0xd8); add_case("vpermq ymm0, ymm1, 0xd8", "vpermq", b, n);
	n = x64_vpermq(b, X64_XMM14, X64_XMM14, 0xd8); add_case("vpermq ymm14, ymm14, 0xd8", "vpermq", b, n);
	n = x64_vpblendvb(b, 1, X64_XMM0, X64_XMM1, X64_XMM2, X64_XMM3); add_case("vpblendvb ymm0, ymm1, ymm2, ymm3", "vpblendvb", b, n);
	n = x64_vpblendvb(b, 0, X64_XMM8, X64_XMM9, X64_XMM10, X64_XMM11); add_case("vpblendvb xmm8, xmm9, xmm10, xmm11", "vpblendvb", b, n);
	n = x64_vblendvps(b, 1, X64_XMM4, X64_XMM5, X64_XMM6, X64_XMM7); add_case("vblendvps ymm4, ymm5, ymm6, ymm7", "vblendvps", b, n);
	n = x64_shufps(b, X64_XMM14, X64_XMM15, 0x88); add_case("shufps xmm14, xmm15, 0x88", "shufps", b, n);
	n = x64_shufps(b, X64_XMM0, X64_XMM1, 0xe4); add_case("shufps xmm0, xmm1, 0xe4", "shufps", b, n);
	/* their VEX.128 forms in a function with YMM registers (x64_vex_of) */
	{
		uint8_t t[16];
		size_t k;
		k = x64_sse_rr(t, X64_SSE_ADDSS, X64_XMM0, X64_XMM1); n = x64_vex_of(t, k, b);
		add_case("vaddss xmm0, xmm0, xmm1", "vaddss", b, n);
		k = x64_sse_rr(t, X64_SSE_MULSD, X64_XMM9, X64_XMM12); n = x64_vex_of(t, k, b);
		add_case("vmulsd xmm9, xmm9, xmm12", "vmulsd", b, n);
		k = x64_sse_rm(t, X64_SSE_MOVSS, X64_XMM4, x64_mem_disp(X64_RCX, 0)); n = x64_vex_of(t, k, b);
		add_case("vmovss xmm4, dword ptr [rcx]", "vmovss", b, n);
		k = x64_sse_rm(t, X64_SSE_MOVSS, X64_XMM4, x64_mem_disp(X64_R8, 4)); n = x64_vex_of(t, k, b);
		add_case("vmovss xmm4, dword ptr [r8 + 4]", "vmovss", b, n);
		k = x64_sse_mr(t, X64_SSE_MOVSD, x64_mem_disp(X64_RSP, 16), X64_XMM10); n = x64_vex_of(t, k, b);
		add_case("vmovsd qword ptr [rsp + 16], xmm10", "vmovsd", b, n);
		k = x64_sse_rr(t, X64_SSE_MOVSS, X64_XMM2, X64_XMM3); n = x64_vex_of(t, k, b);
		add_case("vmovss xmm2, xmm2, xmm3", "vmovss", b, n);
		k = x64_sse_rr(t, X64_SSE_MOVAPS, X64_XMM5, X64_XMM4); n = x64_vex_of(t, k, b);
		add_case("vmovaps xmm5, xmm4", "vmovaps", b, n);
		k = x64_sse_rm(t, X64_SSE_MOVDQU, X64_XMM11, x64_mem_disp(X64_RSI, 32)); n = x64_vex_of(t, k, b);
		add_case("vmovdqu xmm11, xmmword ptr [rsi + 32]", "vmovdqu", b, n);
		k = x64_sse_rr(t, X64_SSE_UCOMISS, X64_XMM1, X64_XMM2); n = x64_vex_of(t, k, b);
		add_case("vucomiss xmm1, xmm2", "vucomiss", b, n);
		k = x64_sse_rr(t, X64_SSE_CVTSS2SD, X64_XMM3, X64_XMM8); n = x64_vex_of(t, k, b);
		add_case("vcvtss2sd xmm3, xmm3, xmm8", "vcvtss2sd", b, n);
		k = x64_sse_rr(t, X64_SSE_PXOR, X64_XMM14, X64_XMM14); n = x64_vex_of(t, k, b);
		add_case("vpxor xmm14, xmm14, xmm14", "vpxor", b, n);
		k = x64_sse_rr(t, X64_SSE_PMULLD, X64_XMM1, X64_XMM9); n = x64_vex_of(t, k, b);
		add_case("vpmulld xmm1, xmm1, xmm9", "vpmulld", b, n);
		k = x64_movd_xr(t, X64_SZ32, X64_XMM0, X64_RAX); n = x64_vex_of(t, k, b);
		add_case("vmovd xmm0, eax", "vmovd", b, n);
		k = x64_movd_xr(t, X64_SZ64, X64_XMM9, X64_R10); n = x64_vex_of(t, k, b);
		add_case("vmovq xmm9, r10", "vmovq", b, n);
		k = x64_movd_rx(t, X64_SZ64, X64_R11, X64_XMM3); n = x64_vex_of(t, k, b);
		add_case("vmovq r11, xmm3", "vmovq", b, n);
		k = x64_cvtsi2ss(t, X64_SZ64, X64_XMM8, X64_R9); n = x64_vex_of(t, k, b);
		add_case("vcvtsi2ss xmm8, xmm8, r9", "vcvtsi2ss", b, n);
		k = x64_cvttsd2si(t, X64_SZ32, X64_RDX, X64_XMM6); n = x64_vex_of(t, k, b);
		add_case("vcvttsd2si edx, xmm6", "vcvttsd2si", b, n);
		k = x64_pshufd(t, X64_XMM0, X64_XMM1, 0xe4); n = x64_vex_of(t, k, b);
		add_case("vpshufd xmm0, xmm1, 0xe4", "vpshufd", b, n);
		k = x64_pshift_ri(t, X64_PSRAW, X64_XMM12, 8); n = x64_vex_of(t, k, b);
		add_case("vpsraw xmm12, xmm12, 8", "vpsraw", b, n);
		k = x64_shufps(t, X64_XMM14, X64_XMM15, 0x88); n = x64_vex_of(t, k, b);
		add_case("vshufps xmm14, xmm14, xmm15, 0x88", "vshufps", b, n);
	}
	n = x64_avx_rr(b, X64_AVX_VPSADBW, 1, X64_XMM14, X64_XMM0, X64_XMM15); add_case("vpsadbw ymm14, ymm0, ymm15", "vpsadbw", b, n);
	n = x64_avx_rr(b, X64_AVX_VPMULLW, 1, X64_XMM1, X64_XMM2, X64_XMM3); add_case("vpmullw ymm1, ymm2, ymm3", "vpmullw", b, n);
	n = x64_avx_rr(b, X64_AVX_VPMINUB, 1, X64_XMM1, X64_XMM2, X64_XMM3); add_case("vpminub ymm1, ymm2, ymm3", "vpminub", b, n);
	n = x64_avx_rr(b, X64_AVX_VPMAXUB, 1, X64_XMM1, X64_XMM2, X64_XMM3); add_case("vpmaxub ymm1, ymm2, ymm3", "vpmaxub", b, n);
	n = x64_avx_rr(b, X64_AVX_VPMINSW, 1, X64_XMM1, X64_XMM2, X64_XMM3); add_case("vpminsw ymm1, ymm2, ymm3", "vpminsw", b, n);
	n = x64_avx_rr(b, X64_AVX_VPMAXSW, 1, X64_XMM1, X64_XMM2, X64_XMM3); add_case("vpmaxsw ymm1, ymm2, ymm3", "vpmaxsw", b, n);
	n = x64_avx_rr(b, X64_AVX_VPMINSB, 1, X64_XMM1, X64_XMM2, X64_XMM3); add_case("vpminsb ymm1, ymm2, ymm3", "vpminsb", b, n);
	n = x64_avx_rr(b, X64_AVX_VPMAXSB, 1, X64_XMM1, X64_XMM2, X64_XMM3); add_case("vpmaxsb ymm1, ymm2, ymm3", "vpmaxsb", b, n);
	n = x64_avx_rr(b, X64_AVX_VPMINUW, 1, X64_XMM1, X64_XMM2, X64_XMM3); add_case("vpminuw ymm1, ymm2, ymm3", "vpminuw", b, n);
	n = x64_avx_rr(b, X64_AVX_VPMAXUW, 1, X64_XMM1, X64_XMM2, X64_XMM3); add_case("vpmaxuw ymm1, ymm2, ymm3", "vpmaxuw", b, n);
	n = x64_avx_rr(b, X64_AVX_VPMINSD, 1, X64_XMM1, X64_XMM2, X64_XMM3); add_case("vpminsd ymm1, ymm2, ymm3", "vpminsd", b, n);
	n = x64_avx_rr(b, X64_AVX_VPMAXSD, 1, X64_XMM1, X64_XMM2, X64_XMM3); add_case("vpmaxsd ymm1, ymm2, ymm3", "vpmaxsd", b, n);
	n = x64_avx_rr(b, X64_AVX_VPMINUD, 1, X64_XMM1, X64_XMM2, X64_XMM3); add_case("vpminud ymm1, ymm2, ymm3", "vpminud", b, n);
	n = x64_avx_rr(b, X64_AVX_VPMAXUD, 1, X64_XMM1, X64_XMM2, X64_XMM3); add_case("vpmaxud ymm1, ymm2, ymm3", "vpmaxud", b, n);
	n = x64_avx_rr(b, X64_AVX_VMINPS, 1, X64_XMM1, X64_XMM2, X64_XMM3); add_case("vminps ymm1, ymm2, ymm3", "vminps", b, n);
	n = x64_avx_rr(b, X64_AVX_VMAXPS, 1, X64_XMM1, X64_XMM2, X64_XMM3); add_case("vmaxps ymm1, ymm2, ymm3", "vmaxps", b, n);
	n = x64_avx_rr(b, X64_AVX_VMINPD, 1, X64_XMM1, X64_XMM2, X64_XMM3); add_case("vminpd ymm1, ymm2, ymm3", "vminpd", b, n);
	n = x64_avx_rr(b, X64_AVX_VMAXPD, 1, X64_XMM1, X64_XMM2, X64_XMM3); add_case("vmaxpd ymm1, ymm2, ymm3", "vmaxpd", b, n);
	n = x64_vextracti128(b, X64_XMM15, X64_XMM14, 1); add_case("vextracti128 xmm15, ymm14, 1", "vextracti128", b, n);
	n = x64_vextracti128(b, X64_XMM1, X64_XMM2, 0); add_case("vextracti128 xmm1, ymm2, 0", "vextracti128", b, n);
	n = x64_xgetbv(b); add_case("xgetbv", "xgetbv", b, n);

	n = x64_pshift_ri(b, X64_PSLLDQ, X64_XMM15, 15); add_case("pslldq xmm15, 15", "pslldq", b, n);
	n = x64_pshift_ri(b, X64_PSRLDQ, X64_XMM14, 1); add_case("psrldq xmm14, 1", "psrldq", b, n);
	n = x64_sse_rr(b, X64_SSE_AESIMC, X64_XMM14, X64_XMM15); add_case("aesimc xmm14, xmm15", "aesimc", b, n);
	n = x64_sse_rr(b, X64_SSE_AESENC, X64_XMM14, X64_XMM15); add_case("aesenc xmm14, xmm15", "aesenc", b, n);
	n = x64_sse_rr(b, X64_SSE_AESENCLAST, X64_XMM14, X64_XMM15); add_case("aesenclast xmm14, xmm15", "aesenclast", b, n);
	n = x64_sse_rr(b, X64_SSE_AESDEC, X64_XMM14, X64_XMM15); add_case("aesdec xmm14, xmm15", "aesdec", b, n);
	n = x64_sse_rr(b, X64_SSE_AESDECLAST, X64_XMM14, X64_XMM15); add_case("aesdeclast xmm14, xmm15", "aesdeclast", b, n);
}

static int hex_val(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
	if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
	return -1;
}

/* The fixture: llvm-objdump -d -M intel's listing of the cases' text as
 * LLVM's assembler made it (test/x64/objdump.sh). */
#define FIX_MAX 1024

struct fix_insn {
	uint64_t addr;
	uint8_t bytes[16];
	size_t len;
	char mnem[32];
};

static struct fix_insn fix[FIX_MAX];
static size_t nfix;

static int read_fixture(const char *path)
{
	FILE *f = fopen(path, "r");
	if (!f) {
		fprintf(stderr, "test_x64_enc: cannot read %s\n", path);
		return -1;
	}
	char line[512];
	while (fgets(line, sizeof line, f)) {
		char *p = line;
		while (*p == ' ')
			p++;
		char *colon = strchr(p, ':');
		if (!colon || !isxdigit((unsigned char)*p))
			continue;
		char *q = p;
		while (isxdigit((unsigned char)*q))
			q++;
		if (q != colon || colon[1] != ' ')
			continue;
		uint64_t addr = strtoull(p, NULL, 16);
		p = colon + 2;
		uint8_t b[16];
		size_t n = 0;
		while (n < 16) {
			while (*p == ' ')
				p++;
			if (!isxdigit((unsigned char)p[0]) || !isxdigit((unsigned char)p[1]) ||
			    (p[2] != ' ' && p[2] != '\t' && p[2] != '\n'))
				break;
			b[n++] = (uint8_t)((hex_val(p[0]) << 4) | hex_val(p[1]));
			p += 2;
		}
		while (*p == ' ' || *p == '\t')
			p++;
		if (nfix >= FIX_MAX)
			break;
		struct fix_insn *x = &fix[nfix++];
		x->addr = addr;
		memcpy(x->bytes, b, n);
		x->len = n;
		size_t k = 0;
		while (*p && *p != ' ' && *p != '\t' && *p != '\n' && k + 1 < sizeof x->mnem)
			x->mnem[k++] = *p++;
		x->mnem[k] = '\0';
		if (!strcmp(x->mnem, "lock") || !strcmp(x->mnem, "rep"))
			x->mnem[0] = '\0';   /* a prefix llvm-objdump prints on its own line */
	}
	fclose(f);
	return 0;
}

/* Every `size_t x64_NAME(` of the header appears as a call in the source. */
static int check_entry_points(const char *header, const char *source, int *n)
{
	static char src[1 << 18];
	FILE *h = fopen(header, "r"), *s = fopen(source, "r");
	int missing = 0;
	*n = 0;
	if (!h || !s) {
		fprintf(stderr, "test_x64_enc: cannot read %s or %s\n", header, source);
		if (h)
			fclose(h);
		if (s)
			fclose(s);
		return 1;
	}
	size_t ns = fread(src, 1, sizeof src - 1, s);
	src[ns] = '\0';
	char line[512];
	while (fgets(line, sizeof line, h)) {
		if (strncmp(line, "size_t x64_", 11) != 0)
			continue;
		char name[64], call[80];
		size_t k = 0;
		const char *p = line + 7;
		while (*p && *p != '(' && k + 1 < sizeof name)
			name[k++] = *p++;
		name[k] = '\0';
		snprintf(call, sizeof call, "%s(", name);
		(*n)++;
		if (!strstr(src, call)) {
			fprintf(stderr, "test_x64_enc: no case calls %s\n", name);
			missing++;
		}
	}
	fclose(h);
	fclose(s);
	return missing;
}

int main(int argc, char **argv)
{
	populate_cases();
	if (argc == 2 && !strcmp(argv[1], "--source")) {
		printf("# The cases of test/unit/test_x64_enc.c, for test/x64/objdump.sh.\n");
		printf("\t.intel_syntax noprefix\n\t.text\n\t.globl\tforms\nforms:\n");
		for (size_t i = 0; i < ncases; i++)
			if (cases[i].asm_text)
				printf("\t%s\n", cases[i].asm_text);
		return 0;
	}
	if (argc != 4) {
		fprintf(stderr, "usage: test_x64_enc HEADER SOURCE FIXTURE | --source\n");
		return 2;
	}
	CHECK(ncases >= 180);
	int nentries = 0;
	CHECK(check_entry_points(argv[1], argv[2], &nentries) == 0);
	if (read_fixture(argv[3]) != 0)
		return 1;
	size_t fi = 0;
	uint64_t off = 0;
	int bad_bytes = 0, bad_mnem = 0, checked = 0;
	for (size_t i = 0; i < ncases; i++) {
		const struct enc_case *c = &cases[i];
		if (!c->asm_text)
			continue;
		/* the fixture's bytes from off: one listed instruction, or a
		 * prefix and the instruction after it */
		uint8_t got[32];
		size_t ng = 0;
		const char *mnem = NULL;
		while (fi < nfix && ng < c->len && fix[fi].addr == off + ng) {
			if (!mnem && fix[fi].mnem[0])
				mnem = fix[fi].mnem;
			if (ng + fix[fi].len <= sizeof got)
				memcpy(got + ng, fix[fi].bytes, fix[fi].len);
			ng += fix[fi].len;
			fi++;
		}
		checked++;
		if (ng != c->len || memcmp(got, c->bytes, c->len) != 0) {
			fprintf(stderr, "bytes %4llx '%s': gyr", (unsigned long long)off, c->asm_text);
			for (size_t k = 0; k < c->len; k++)
				fprintf(stderr, " %02x", c->bytes[k]);
			fprintf(stderr, ", llvm");
			for (size_t k = 0; k < ng && k < sizeof got; k++)
				fprintf(stderr, " %02x", got[k]);
			fprintf(stderr, "\n");
			bad_bytes++;
			break;   /* the offsets after it mean nothing */
		}
		if (mnem) {
			char dbuf[128], mine[32];
			size_t k = 0;
			x64_disasm(c->bytes, c->len, off, dbuf, sizeof dbuf);
			const char *p = dbuf;
			if (!strncmp(p, "lock ", 5))
				p += 5;
			while (*p && *p != ' ' && k + 1 < sizeof mine)
				mine[k++] = *p++;
			mine[k] = '\0';
			if (strcmp(mine, mnem) != 0) {
				fprintf(stderr, "mnem  %4llx '%s': gyr '%s', llvm-objdump '%s'\n",
					(unsigned long long)off, c->asm_text, mine, mnem);
				bad_mnem++;
			}
		}
		off += c->len;
	}
	CHECK(bad_bytes == 0);
	CHECK(bad_mnem == 0);
	if (!check_failures)
		printf("x64 forms: %d instructions as LLVM's assembler encodes them and llvm-objdump "
		       "names them, %d entry points\n", checked, nentries);
	return CHECK_DONE();
}
