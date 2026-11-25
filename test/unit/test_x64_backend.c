/* Unit tests for the x86-64 native host backend (src/x64*.c, Phase 4 Task 69):
 *  1. Minimal Linux x86-64 static ELF64 `hello` (<= 1024 bytes, no mmap, verified
 *     with llvm-readelf -h -l and llvm-objdump -d).
 *  2. Arithmetic, loop (branch relaxation), division/remainder, variable shift,
 *     overflow trap (lazy __mote_trap), direct memory-immediate FIELD_RMW, and
 *     SSE2 scalar f32/f64 FP under both System V AMD64 ABI (with debug .symtab)
 *     and Win64 ABI mode.
 *  3. Dynamic ELF64 executable with IRF_EXTERN import (`puts`), PT_INTERP,
 *     PT_DYNAMIC, DT_NEEDED libc.so.6, GLOB_DAT GOT, and `call [rip + ...]`.
 *  4. Shared library (ET_DYN, exported symbol) and conditional data-stack `mmap`
 *     in `_start` (emitted only when `ir->ds_region != NULL`). */

#define _POSIX_C_SOURCE 200809L

#include "check.h"
#include "x64.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define LLVM_READELF "/opt/homebrew/opt/llvm@22/bin/llvm-readelf"
#define LLVM_OBJDUMP "/opt/homebrew/opt/llvm@22/bin/llvm-objdump"

static int have_llvm_tools(void)
{
	return access(LLVM_READELF, X_OK) == 0 && access(LLVM_OBJDUMP, X_OK) == 0;
}

/* Runs a shell command capturing stdout into buf[0..cap), returns exit status. */
static int run_capture(const char *cmd, char *buf, size_t cap)
{
	FILE *fp = popen(cmd, "r");
	if (!fp)
		return -1;
	size_t n = 0;
	while (n + 1 < cap) {
		size_t r = fread(buf + n, 1, cap - 1 - n, fp);
		if (r == 0)
			break;
		n += r;
	}
	buf[n] = '\0';
	return pclose(fp);
}

static uint16_t rd16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint64_t rd64(const uint8_t *p)
{
	uint64_t v = 0;
	for (int i = 0; i < 8; i++)
		v |= (uint64_t)p[i] << (i * 8);
	return v;
}

/* ---- Minimal IR construction helpers ---- */

static struct type ty_unit  = { .kind = TY_UNIT,  .laid = 2, .size = 0, .align = 1 };
static struct type ty_bool  = { .kind = TY_BOOL,  .laid = 2, .size = 1, .align = 1 };
static struct type ty_u8    = { .kind = TY_INT,   .bits = 8,  .laid = 2, .size = 1, .align = 1 };
static struct type ty_u32   = { .kind = TY_INT,   .bits = 32, .laid = 2, .size = 4, .align = 4 };
static struct type ty_i32   = { .kind = TY_INT,   .bits = 32, .flags = INT_SIGNED, .laid = 2, .size = 4, .align = 4 };
static struct type ty_i64   = { .kind = TY_INT,   .bits = 64, .flags = INT_SIGNED, .laid = 2, .size = 8, .align = 8 };
static struct type ty_f32   = { .kind = TY_FLOAT, .bits = 32, .laid = 2, .size = 4, .align = 4 };
static struct type ty_f64   = { .kind = TY_FLOAT, .bits = 64, .laid = 2, .size = 8, .align = 8 };
static struct type ty_ptr_u8  = { .kind = TY_PTR, .a = &ty_u8,  .laid = 2, .size = 8, .align = 8 };
static struct type ty_ptr_u32 = { .kind = TY_PTR, .a = &ty_u32, .laid = 2, .size = 8, .align = 8 };

static struct ir_opnd op_reg(uint32_t r)
{
	struct ir_opnd o = { IRO_REG, r, 0 };
	return o;
}

static struct ir_opnd op_imm(int64_t v)
{
	struct ir_opnd o = { IRO_IMM, 0, v };
	return o;
}

static struct ir_opnd *mk_opnds(arena *a, const struct ir_opnd *src, uint32_t n)
{
	struct ir_opnd *p = arena_alloc(a, n * sizeof *p);
	memcpy(p, src, n * sizeof *p);
	return p;
}

static uint32_t *mk_succ1(arena *a, uint32_t b0)
{
	uint32_t *p = arena_alloc(a, sizeof *p);
	p[0] = b0;
	return p;
}

static uint32_t *mk_succ2(arena *a, uint32_t b0, uint32_t b1)
{
	uint32_t *p = arena_alloc(a, 2 * sizeof *p);
	p[0] = b0;
	p[1] = b1;
	return p;
}

static struct host_manifest mk_linux_x64_hm(uint8_t abi)
{
	static struct host_syscall syscalls[] = {
		{ "write",      1,   3 },
		{ "mmap",       9,   6 },
		{ "exit_group", 231, 1 },
	};
	struct host_manifest hm;
	memset(&hm, 0, sizeof hm);
	hm.name = "linux-x86_64";
	hm.arch = HOST_ARCH_X86_64;
	hm.os = HOST_OS_LINUX;
	hm.abi = abi;
	hm.image = HOST_IMAGE_ELF64;
	hm.boundary = HOST_BOUNDARY_SYSCALL;
	hm.page_size = 4096;
	hm.va_bits = 48;
	hm.data_stack = 256ull * 1024ull * 1024ull;
	hm.syscalls = syscalls;
	hm.nsyscalls = (uint32_t)(sizeof syscalls / sizeof syscalls[0]);
	return hm;
}

/* ---- Test 1: Minimal Linux x86-64 static ELF64 hello (<= 1024 bytes) ---- */

static void test_static_hello(void)
{
	arena a;
	arena_init(&a, 0);

	static const uint8_t msg[] = "Hello, world!\n";
	struct ir_static st_msg;
	memset(&st_msg, 0, sizeof st_msg);
	st_msg.name = "hello_msg";
	st_msg.space = IRS_FLASH;
	st_msg.blob = msg;
	st_msg.blob_len = (uint32_t)(sizeof msg - 1u);
	st_msg.align = 1;
	st_msg.id = 0;

	struct ir_reg regs[2] = {
		{ &ty_ptr_u8, "p" },
		{ &ty_i64,    "n" },
	};

	struct ir_insn ins[3];
	memset(ins, 0, sizeof ins);
	/* r0 = global hello_msg */
	ins[0].op = IR_GLOBAL;
	ins[0].dst = 0;
	ins[0].glob = &st_msg;
	/* r1 = intrinsic sys_write(1, r0, 14) */
	struct ir_opnd wargs[3] = { op_imm(1), op_reg(0), op_imm(14) };
	ins[1].op = IR_INTRINSIC;
	ins[1].dst = 1;
	ins[1].name = "sys_write";
	ins[1].n = 3;
	ins[1].a = mk_opnds(&a, wargs, 3);
	/* ret */
	ins[2].op = IR_RET;
	ins[2].dst = IR_NONE;

	struct ir_block blk = { ins, 3, 3 };
	struct ir_func fn_main;
	memset(&fn_main, 0, sizeof fn_main);
	fn_main.name = "main";
	fn_main.ret = &ty_unit;
	fn_main.flags = IRF_MAIN | IRF_LOWERED;
	fn_main.regs = regs;
	fn_main.nregs = 2;
	fn_main.blocks = &blk;
	fn_main.nblocks = 1;

	struct ir_static *statics[1] = { &st_msg };
	struct ir_func *funcs[1] = { &fn_main };
	struct ir_program prog;
	memset(&prog, 0, sizeof prog);
	prog.funcs = funcs;
	prog.nfuncs = 1;
	prog.statics = statics;
	prog.nstatics = 1;

	struct host_manifest hm = mk_linux_x64_hm(HOST_ABI_SYSV64);
	struct x64_image *img = x64_build(&prog, &hm, 0);
	CHECK(img != NULL);
	if (!img) {
		arena_free(&a);
		return;
	}

	/* Static ELF64 hello must be well under 1024 bytes! */
	CHECK(img->elf.size > 176 && img->elf.size <= 1024);
	CHECK(img->has_data_stacks == 0);
	CHECK(img->data_size == 0);
	CHECK(img->bss_size == 0);
	CHECK(img->rodata_size == 14);
	CHECK(img->nfns == 2); /* _start + main, no __mote_trap */

	/* Check ELF64 header bytes. */
	CHECK(memcmp(img->elf.bytes, "\x7f" "ELF\x02\x01\x01", 7) == 0);
	CHECK(rd16(img->elf.bytes + 16) == ELF64_ET_EXEC);
	CHECK(rd16(img->elf.bytes + 18) == EM_X86_64);
	CHECK(rd64(img->elf.bytes + 24) == img->entry_vaddr);
	CHECK(img->entry_vaddr == img->text_vaddr);

	/* Verify x64_print_asm and x64_print_size work cleanly. */
	char asm_buf[4096];
	FILE *memf = fmemopen(asm_buf, sizeof asm_buf, "w");
	CHECK(memf != NULL);
	if (memf) {
		x64_print_asm(img, memf);
		x64_print_size(img, memf);
		fclose(memf);
		CHECK(strstr(asm_buf, "<_start>:") != NULL);
		CHECK(strstr(asm_buf, "<main>:") != NULL);
		CHECK(strstr(asm_buf, "syscall") != NULL);
		CHECK(strstr(asm_buf, "ELF64:") != NULL);
	}

	/* Verify emitted ELF64 with LLVM 22 readelf and objdump. */
	if (have_llvm_tools()) {
		char path[600];
		snprintf(path, sizeof path, "%s/mote_x64_hello_%ld.elf", check_tmp(), (long)getpid());
		CHECK(x64_write_file(img, path) == 0);

		char cmd[1400], out[8192];
		snprintf(cmd, sizeof cmd, "%s -h -l %s 2>&1", LLVM_READELF, path);
		CHECK(run_capture(cmd, out, sizeof out) == 0);
		CHECK(strstr(out, "Advanced Micro Devices X86-64") != NULL);
		CHECK(strstr(out, "EXEC") != NULL);
		CHECK(strstr(out, "LOAD") != NULL);
		CHECK(strstr(out, "GNU_STACK") != NULL);

		/* Also verify raw .text disassembly with llvm-objdump via binary mode
		 * (static release ELF has no section headers, so check ELF with debug too). */
		unlink(path);

		/* Re-build with X64_F_DEBUG so llvm-objdump -d disassembles .text cleanly. */
		struct x64_image *dimg = x64_build(&prog, &hm, X64_F_DEBUG);
		CHECK(dimg != NULL);
		if (dimg) {
			CHECK(x64_write_file(dimg, path) == 0);
			snprintf(cmd, sizeof cmd, "%s -d --x86-asm-syntax=intel %s 2>&1",
				 LLVM_OBJDUMP, path);
			CHECK(run_capture(cmd, out, sizeof out) == 0);
			CHECK(strstr(out, "<_start>:") != NULL);
			CHECK(strstr(out, "<main>:") != NULL);
			CHECK(strstr(out, "syscall") != NULL);
			CHECK(strstr(out, "rip +") != NULL);
			CHECK(strstr(out, "(bad)") == NULL);
			unlink(path);
			x64_free(dimg);
		}
	}

	printf("  static hello ELF64 size: %zu bytes (.text %llu B, .rodata %llu B)\n",
	       img->elf.size, (unsigned long long)img->text_size,
	       (unsigned long long)img->rodata_size);

	x64_free(img);
	arena_free(&a);
}

/* ---- Test 2: Arithmetic, loop, div/rem, shift, FP, FIELD_RMW, traps (SysV64 & Win64) ---- */

static void build_and_check_compute(uint8_t abi, const char *tag)
{
	arena a;
	arena_init(&a, 0);

	/* Static u32 register word in .data for FIELD_RMW test. */
	static const uint8_t init_word[4] = { 0x11, 0x00, 0x00, 0x00 };
	struct ir_static st_reg;
	memset(&st_reg, 0, sizeof st_reg);
	st_reg.name = "ctrl_reg";
	st_reg.space = IRS_RAM;
	st_reg.var = 1;
	st_reg.ty = &ty_u32;
	st_reg.blob = init_word;
	st_reg.blob_len = 4;
	st_reg.align = 4;

	/* fn compute(a: i64, b: i64, sh: u32, x: f64, y: f64) -> i64
	 *   r0=a, r1=b, r2=sh, r3=x, r4=y
	 *   r5=sum, r6=i, r7=cond, r8=tmp_div, r9=tmp_rem, r10=tmp_sh,
	 *   r11=fsum, r12=fprod, r13=fint, r14=ptr, r15=res, r16=f32v */
	struct ir_reg cregs[17] = {
		{ &ty_i64, "a" },  { &ty_i64, "b" },  { &ty_u32, "sh" },
		{ &ty_f64, "x" },  { &ty_f64, "y" },  { &ty_i64, "sum" },
		{ &ty_i64, "i" },  { &ty_bool, "c" }, { &ty_i64, "q" },
		{ &ty_i64, "r" },  { &ty_i64, "s" },  { &ty_f64, "fs" },
		{ &ty_f64, "fp" }, { &ty_i64, "fi" }, { &ty_ptr_u32, "p" },
		{ &ty_i64, "res" }, { &ty_f32, "f32v" },
	};

	/* Block 0 (entry): init sum=0, i=0, br 1 */
	struct ir_insn b0[3];
	memset(b0, 0, sizeof b0);
	b0[0].op = IR_COPY; b0[0].dst = 5; b0[0].n = 1; b0[0].a = mk_opnds(&a, &(struct ir_opnd){ IRO_IMM, 0, 0 }, 1);
	b0[1].op = IR_COPY; b0[1].dst = 6; b0[1].n = 1; b0[1].a = mk_opnds(&a, &(struct ir_opnd){ IRO_IMM, 0, 0 }, 1);
	b0[2].op = IR_BR;   b0[2].dst = IR_NONE; b0[2].nsucc = 1; b0[2].succ = mk_succ1(&a, 1);

	/* Block 1 (loop header): r7 = (i < a); cbr r7, 2, 3 */
	struct ir_insn b1[2];
	memset(b1, 0, sizeof b1);
	struct ir_opnd lt_ops[2] = { op_reg(6), op_reg(0) };
	b1[0].op = IR_LT;  b1[0].dst = 7; b1[0].n = 2; b1[0].a = mk_opnds(&a, lt_ops, 2);
	b1[1].op = IR_CBR; b1[1].dst = IR_NONE; b1[1].n = 1; b1[1].a = mk_opnds(&a, &(struct ir_opnd){ IRO_REG, 7, 0 }, 1);
	b1[1].nsucc = 2; b1[1].succ = mk_succ2(&a, 2, 3);

	/* Block 2 (loop body): check_add(sum, i); sum = sum + i; i = i + 1; br 1 */
	struct ir_insn b2[4];
	memset(b2, 0, sizeof b2);
	struct ir_opnd add_ops[2] = { op_reg(5), op_reg(6) };
	b2[0].op = IR_CHECK_ADD; b2[0].dst = IR_NONE; b2[0].aux = IRT_OVERFLOW; b2[0].ty = &ty_i64;
	b2[0].n = 2; b2[0].a = mk_opnds(&a, add_ops, 2);
	b2[1].op = IR_ADD; b2[1].dst = 5; b2[1].n = 2; b2[1].a = mk_opnds(&a, add_ops, 2);
	struct ir_opnd inc_ops[2] = { op_reg(6), op_imm(1) };
	b2[2].op = IR_ADD; b2[2].dst = 6; b2[2].n = 2; b2[2].a = mk_opnds(&a, inc_ops, 2);
	b2[3].op = IR_BR;  b2[3].dst = IR_NONE; b2[3].nsucc = 1; b2[3].succ = mk_succ1(&a, 1);

	/* Block 3 (post-loop): div, rem, shl(var), fp ops, FIELD_RMW, ret */
	struct ir_insn b3[11];
	memset(b3, 0, sizeof b3);
	struct ir_opnd ab[2] = { op_reg(5), op_reg(1) };
	b3[0].op = IR_DIV; b3[0].dst = 8; b3[0].n = 2; b3[0].a = mk_opnds(&a, ab, 2);
	b3[1].op = IR_REM; b3[1].dst = 9; b3[1].n = 2; b3[1].a = mk_opnds(&a, ab, 2);
	struct ir_opnd sh_ops[2] = { op_reg(8), op_reg(2) };
	b3[2].op = IR_SHL; b3[2].dst = 10; b3[2].n = 2; b3[2].a = mk_opnds(&a, sh_ops, 2);
	struct ir_opnd xy[2] = { op_reg(3), op_reg(4) };
	b3[3].op = IR_ADD; b3[3].dst = 11; b3[3].n = 2; b3[3].a = mk_opnds(&a, xy, 2);
	struct ir_opnd fp_ops[2] = { op_reg(11), op_reg(4) };
	b3[4].op = IR_MUL; b3[4].dst = 12; b3[4].n = 2; b3[4].a = mk_opnds(&a, fp_ops, 2);
	b3[5].op = IR_CAST; b3[5].dst = 16; b3[5].n = 1; b3[5].a = mk_opnds(&a, &(struct ir_opnd){ IRO_REG, 12, 0 }, 1);
	b3[6].op = IR_CAST; b3[6].dst = 13; b3[6].n = 1; b3[6].a = mk_opnds(&a, &(struct ir_opnd){ IRO_REG, 12, 0 }, 1);
	b3[7].op = IR_GLOBAL; b3[7].dst = 14; b3[7].glob = &st_reg;
	/* Direct memory-immediate FIELD_RMW: set bits 4..7 = 0xF (or dword ptr [ptr], 0xf0) */
	struct ir_opnd rmw_ops[2] = { op_reg(14), op_imm(0xf) };
	b3[8].op = IR_FIELD_RMW; b3[8].dst = IR_NONE; b3[8].ty = &ty_u32;
	b3[8].k = 4; b3[8].j = 4; b3[8].mask = 0xf0u; b3[8].keep = ~0xf0u;
	b3[8].n = 2; b3[8].a = mk_opnds(&a, rmw_ops, 2);
	struct ir_opnd fin_ops[2] = { op_reg(10), op_reg(13) };
	b3[9].op = IR_ADD; b3[9].dst = 15; b3[9].n = 2; b3[9].a = mk_opnds(&a, fin_ops, 2);
	b3[10].op = IR_RET; b3[10].dst = IR_NONE; b3[10].n = 1; b3[10].a = mk_opnds(&a, &(struct ir_opnd){ IRO_REG, 15, 0 }, 1);

	struct ir_block cblocks[4] = {
		{ b0, 3, 3 }, { b1, 2, 2 }, { b2, 4, 4 }, { b3, 11, 11 },
	};
	struct ir_func fn_compute;
	memset(&fn_compute, 0, sizeof fn_compute);
	fn_compute.name = "compute";
	fn_compute.ret = &ty_i64;
	fn_compute.nparams = 5;
	fn_compute.flags = IRF_LOWERED;
	fn_compute.regs = cregs;
	fn_compute.nregs = 17;
	fn_compute.blocks = cblocks;
	fn_compute.nblocks = 4;

	/* fn main() -> i32 { let r = compute(10, 3, 2, f64(1), f64(2)); return r as i32; } */
	struct ir_reg mregs[4] = {
		{ &ty_f64, "fx" }, { &ty_f64, "fy" }, { &ty_i64, "r" }, { &ty_i32, "rc" },
	};
	struct ir_insn mins[5];
	memset(mins, 0, sizeof mins);
	mins[0].op = IR_CAST; mins[0].dst = 0; mins[0].n = 1; mins[0].a = mk_opnds(&a, &(struct ir_opnd){ IRO_IMM, 0, 1 }, 1);
	mins[1].op = IR_CAST; mins[1].dst = 1; mins[1].n = 1; mins[1].a = mk_opnds(&a, &(struct ir_opnd){ IRO_IMM, 0, 2 }, 1);
	struct ir_opnd cargs[5] = { op_imm(10), op_imm(3), op_imm(2), op_reg(0), op_reg(1) };
	mins[2].op = IR_CALL; mins[2].dst = 2; mins[2].callee = &fn_compute;
	mins[2].n = 5; mins[2].a = mk_opnds(&a, cargs, 5);
	mins[3].op = IR_CAST; mins[3].dst = 3; mins[3].n = 1; mins[3].a = mk_opnds(&a, &(struct ir_opnd){ IRO_REG, 2, 0 }, 1);
	mins[4].op = IR_RET;  mins[4].dst = IR_NONE; mins[4].n = 1; mins[4].a = mk_opnds(&a, &(struct ir_opnd){ IRO_REG, 3, 0 }, 1);

	struct ir_block mblk = { mins, 5, 5 };
	struct ir_func fn_main;
	memset(&fn_main, 0, sizeof fn_main);
	fn_main.name = "main";
	fn_main.ret = &ty_i32;
	fn_main.flags = IRF_MAIN | IRF_LOWERED;
	fn_main.regs = mregs;
	fn_main.nregs = 4;
	fn_main.blocks = &mblk;
	fn_main.nblocks = 1;

	struct ir_static *statics[1] = { &st_reg };
	struct ir_func *funcs[2] = { &fn_compute, &fn_main };
	struct ir_program prog;
	memset(&prog, 0, sizeof prog);
	prog.funcs = funcs;
	prog.nfuncs = 2;
	prog.statics = statics;
	prog.nstatics = 1;

	struct host_manifest hm = mk_linux_x64_hm(abi);
	struct x64_image *img = x64_build(&prog, &hm, X64_F_DEBUG);
	CHECK(img != NULL);
	if (!img) {
		arena_free(&a);
		return;
	}

	CHECK(img->win64 == (abi == HOST_ABI_WIN64 ? 1u : 0u));
	CHECK(img->nfns == 4); /* _start, compute, main, __mote_trap */
	CHECK(img->trap_sites >= 1);
	CHECK(img->data_size == 4);

	if (have_llvm_tools()) {
		char path[600];
		snprintf(path, sizeof path, "%s/mote_x64_%s_%ld.elf", check_tmp(), tag, (long)getpid());
		CHECK(x64_write_file(img, path) == 0);

		char cmd[1400], out[16384];
		snprintf(cmd, sizeof cmd, "%s -h -l -S %s 2>&1", LLVM_READELF, path);
		CHECK(run_capture(cmd, out, sizeof out) == 0);
		CHECK(strstr(out, "Advanced Micro Devices X86-64") != NULL);
		CHECK(strstr(out, ".symtab") != NULL);
		CHECK(strstr(out, ".data") != NULL);

		snprintf(cmd, sizeof cmd, "%s -d --x86-asm-syntax=intel %s 2>&1",
			 LLVM_OBJDUMP, path);
		CHECK(run_capture(cmd, out, sizeof out) == 0);
		CHECK(strstr(out, "<compute>:") != NULL);
		CHECK(strstr(out, "<__mote_trap>:") != NULL);
		CHECK(strstr(out, "idiv") != NULL);
		CHECK(strstr(out, "shl") != NULL);
		CHECK(strstr(out, "addsd") != NULL);
		CHECK(strstr(out, "mulsd") != NULL);
		CHECK(strstr(out, "cvtsd2ss") != NULL);
		CHECK(strstr(out, "cvttsd2si") != NULL);
		CHECK(strstr(out, "or\tdword ptr") != NULL || strstr(out, "or dword ptr") != NULL);
		CHECK(strstr(out, "(bad)") == NULL);
		if (abi == HOST_ABI_WIN64) {
			/* Win64 main must allocate at least 32-byte shadow space before calling compute. */
			CHECK(strstr(out, "sub\trsp,") != NULL || strstr(out, "sub rsp,") != NULL);
		}
		unlink(path);
	}

	printf("  compute (%s) ELF64: %zu bytes (.text %llu B, %u fns)\n",
	       tag, img->elf.size, (unsigned long long)img->text_size, img->nfns);

	x64_free(img);
	arena_free(&a);
}

/* ---- Test 3: Dynamic ELF64 with IRF_EXTERN import (`puts`) ---- */

static void test_dynamic_elf64(void)
{
	arena a;
	arena_init(&a, 0);

	static const uint8_t msg[] = "hello dynamic";
	struct ir_static st_msg;
	memset(&st_msg, 0, sizeof st_msg);
	st_msg.name = "dyn_msg";
	st_msg.space = IRS_FLASH;
	st_msg.blob = msg;
	st_msg.blob_len = (uint32_t)(sizeof msg); /* includes NUL terminator */
	st_msg.align = 1;

	/* extern "C" fn puts(s: *u8) -> i32 */
	struct ir_reg pregs[1] = { { &ty_ptr_u8, "s" } };
	struct ir_func fn_puts;
	memset(&fn_puts, 0, sizeof fn_puts);
	fn_puts.name = "puts";
	fn_puts.ret = &ty_i32;
	fn_puts.nparams = 1;
	fn_puts.flags = IRF_EXTERN;
	fn_puts.regs = pregs;
	fn_puts.nregs = 1;

	/* fn main() -> i32 { return puts(dyn_msg); } */
	struct ir_reg mregs[2] = { { &ty_ptr_u8, "p" }, { &ty_i32, "rc" } };
	struct ir_insn mins[3];
	memset(mins, 0, sizeof mins);
	mins[0].op = IR_GLOBAL; mins[0].dst = 0; mins[0].glob = &st_msg;
	mins[1].op = IR_CALL;   mins[1].dst = 1; mins[1].callee = &fn_puts;
	mins[1].n = 1; mins[1].a = mk_opnds(&a, &(struct ir_opnd){ IRO_REG, 0, 0 }, 1);
	mins[2].op = IR_RET;    mins[2].dst = IR_NONE;
	mins[2].n = 1; mins[2].a = mk_opnds(&a, &(struct ir_opnd){ IRO_REG, 1, 0 }, 1);

	struct ir_block mblk = { mins, 3, 3 };
	struct ir_func fn_main;
	memset(&fn_main, 0, sizeof fn_main);
	fn_main.name = "main";
	fn_main.ret = &ty_i32;
	fn_main.flags = IRF_MAIN | IRF_LOWERED;
	fn_main.regs = mregs;
	fn_main.nregs = 2;
	fn_main.blocks = &mblk;
	fn_main.nblocks = 1;

	struct ir_static *statics[1] = { &st_msg };
	struct ir_func *funcs[2] = { &fn_puts, &fn_main };
	struct ir_program prog;
	memset(&prog, 0, sizeof prog);
	prog.funcs = funcs;
	prog.nfuncs = 2;
	prog.statics = statics;
	prog.nstatics = 1;

	struct host_manifest hm = mk_linux_x64_hm(HOST_ABI_SYSV64);
	struct x64_image *img = x64_build(&prog, &hm, X64_F_DYNAMIC | X64_F_DEBUG);
	CHECK(img != NULL);
	if (!img) {
		arena_free(&a);
		return;
	}

	CHECK(img->nimports == 1);
	CHECK(img->nneeded == 1);
	CHECK(strcmp(img->imports[0], "puts") == 0);
	CHECK(strcmp(img->needed[0], "libc.so.6") == 0);
	CHECK(img->got_vaddr != 0);

	if (have_llvm_tools()) {
		char path[600];
		snprintf(path, sizeof path, "%s/mote_x64_dyn_%ld.elf", check_tmp(), (long)getpid());
		CHECK(x64_write_file(img, path) == 0);

		char cmd[1400], out[16384];
		snprintf(cmd, sizeof cmd, "%s -h -l -d -r %s 2>&1", LLVM_READELF, path);
		CHECK(run_capture(cmd, out, sizeof out) == 0);
		CHECK(strstr(out, "INTERP") != NULL);
		CHECK(strstr(out, "/lib64/ld-linux-x86-64.so.2") != NULL);
		CHECK(strstr(out, "DYNAMIC") != NULL);
		CHECK(strstr(out, "libc.so.6") != NULL);
		CHECK(strstr(out, "R_X86_64_GLOB_DAT") != NULL);
		CHECK(strstr(out, "puts") != NULL);

		snprintf(cmd, sizeof cmd, "%s -d --x86-asm-syntax=intel %s 2>&1",
			 LLVM_OBJDUMP, path);
		CHECK(run_capture(cmd, out, sizeof out) == 0);
		CHECK(strstr(out, "call\tqword ptr [rip +") != NULL ||
		      strstr(out, "call qword ptr [rip +") != NULL);
		CHECK(strstr(out, "(bad)") == NULL);
		unlink(path);
	}

	printf("  dynamic ELF64: %zu bytes (.text %llu B, GOT @ 0x%llx)\n",
	       img->elf.size, (unsigned long long)img->text_size,
	       (unsigned long long)img->got_vaddr);

	x64_free(img);
	arena_free(&a);
}

/* ---- Test 4: Shared library (ET_DYN) and conditional data-stack mmap ---- */

static void test_shared_and_datastack(void)
{
	arena a;
	arena_init(&a, 0);

	/* Exported function add2(a: i64, b: i64) -> i64 */
	struct ir_reg regs[3] = {
		{ &ty_i64, "a" }, { &ty_i64, "b" }, { &ty_i64, "r" },
	};
	struct ir_insn ins[2];
	memset(ins, 0, sizeof ins);
	struct ir_opnd ab[2] = { op_reg(0), op_reg(1) };
	ins[0].op = IR_ADD; ins[0].dst = 2; ins[0].n = 2; ins[0].a = mk_opnds(&a, ab, 2);
	ins[1].op = IR_RET; ins[1].dst = IR_NONE; ins[1].n = 1; ins[1].a = mk_opnds(&a, &(struct ir_opnd){ IRO_REG, 2, 0 }, 1);

	struct ir_block blk = { ins, 2, 2 };
	struct ir_func fn_add2;
	memset(&fn_add2, 0, sizeof fn_add2);
	fn_add2.name = "add2";
	fn_add2.ret = &ty_i64;
	fn_add2.nparams = 2;
	fn_add2.flags = IRF_EXPORT | IRF_LOWERED;
	fn_add2.regs = regs;
	fn_add2.nregs = 3;
	fn_add2.blocks = &blk;
	fn_add2.nblocks = 1;

	struct ir_func *funcs[1] = { &fn_add2 };
	struct ir_program prog;
	memset(&prog, 0, sizeof prog);
	prog.funcs = funcs;
	prog.nfuncs = 1;

	struct host_manifest hm = mk_linux_x64_hm(HOST_ABI_SYSV64);
	struct x64_image *so = x64_build(&prog, &hm, X64_F_SHARED | X64_F_DEBUG);
	CHECK(so != NULL);
	if (so) {
		CHECK(rd16(so->elf.bytes + 16) == ELF64_ET_DYN);
		CHECK(so->nfns == 1); /* no _start in shared library */
		if (have_llvm_tools()) {
			char path[600];
			snprintf(path, sizeof path, "%s/mote_x64_lib_%ld.so", check_tmp(), (long)getpid());
			CHECK(x64_write_file(so, path) == 0);
			char cmd[1400], out[8192];
			snprintf(cmd, sizeof cmd, "%s -h --dyn-syms %s 2>&1", LLVM_READELF, path);
			CHECK(run_capture(cmd, out, sizeof out) == 0);
			CHECK(strstr(out, "DYN") != NULL);
			CHECK(strstr(out, "add2") != NULL);
			unlink(path);
		}
		x64_free(so);
	}

	/* Now test data-stack mmap emission in _start when ir->ds_region != NULL. */
	struct ir_static fake_ds;
	memset(&fake_ds, 0, sizeof fake_ds);
	fake_ds.name = "__ds_region";
	prog.ds_region = &fake_ds;
	fn_add2.flags = IRF_MAIN | IRF_LOWERED;
	fn_add2.nparams = 0;

	struct x64_image *ds_img = x64_build(&prog, &hm, X64_F_DEBUG);
	CHECK(ds_img != NULL);
	if (ds_img) {
		CHECK(ds_img->has_data_stacks == 1);
		CHECK(ds_img->bss_size >= 8);
		char asm_buf[4096];
		FILE *memf = fmemopen(asm_buf, sizeof asm_buf, "w");
		CHECK(memf != NULL);
		if (memf) {
			x64_print_asm(ds_img, memf);
			fclose(memf);
			/* _start must emit mmap (eax = 9) + syscall + store [rip + ...], rax. */
			CHECK(strstr(asm_buf, "mov eax, 0x9") != NULL);
			CHECK(strstr(asm_buf, "syscall") != NULL);
		}
		x64_free(ds_img);
	}

	arena_free(&a);
}

int main(void)
{
	test_static_hello();
	build_and_check_compute(HOST_ABI_SYSV64, "sysv64");
	build_and_check_compute(HOST_ABI_WIN64,  "win64");
	test_dynamic_elf64();
	test_shared_and_datastack();
	if (check_failures == 0)
		printf("test_x64_backend: all checks passed\n");
	return CHECK_DONE();
}
