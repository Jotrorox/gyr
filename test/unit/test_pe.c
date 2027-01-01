/* Unit tests for the 64-bit PE32+ executable & DLL writer and parser
 * (src/pe.h, src/pe.c):
 *  - Minimal hello.exe (kernel32.dll GetStdHandle/WriteFile/ExitProcess),
 *    <= 4096 B (exact 2048 B), RIP-relative IAT calls, .pdata/.xdata unwind
 *  - PE32+ DLL (IMAGE_FILE_DLL, base 0x180000000) exporting 2 functions
 *    with multi-prologue .pdata/.xdata (PUSH_NONVOL, SET_FPREG, ALLOC_SMALL,
 *    ALLOC_LARGE op0/op1, SAVE_NONVOL, SAVE_XMM128), .data+.bss, and .reloc
 *  - Multi-DLL interleaved imports + ordinal import + BSS-only .data
 *  - Comprehensive corrupt / truncated PE rejection in pe_parse() & pe_dump()
 *  - Invalid input rejection in pe_layout() & pe_write()
 *
 * Passing --dump-dir DIR writes hello.exe, mylib.dll, and multi_dll.exe to DIR
 * for independent verification with llvm-readobj / llvm-objdump. */

#include "arena.h"
#include "check.h"
#include "desktop.h"
#include "pe.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *dump_dir;

static uint32_t rd32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}

static uint16_t rd16(const uint8_t *p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}

static uint64_t rd64(const uint8_t *p)
{
	return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

static void wr16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void wr32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void wr64(uint8_t *p, uint64_t v)
{
	wr32(p, (uint32_t)(v & 0xffffffffu));
	wr32(p + 4, (uint32_t)(v >> 32));
}

static void patch_checksum(uint8_t *buf, size_t len)
{
	uint32_t pe_off = rd32(buf + 0x3c);
	uint32_t csum = pe_checksum(buf, len);
	wr32(buf + pe_off + 24u + 64u, csum);
}

static void maybe_dump(const char *name, const struct pe_buf *buf)
{
	if (!dump_dir)
		return;
	char path[512];
	int n = snprintf(path, sizeof path, "%s/%s", dump_dir, name);
	CHECK(n > 0 && (size_t)n < sizeof path);
	FILE *fp = fopen(path, "wb");
	CHECK(fp != NULL);
	if (fp) {
		CHECK(pe_write_fp(buf, fp) == 0);
		CHECK(fclose(fp) == 0);
	}
}

/* ---- Minimal x86-64 instruction emitters for test payloads ----------------- */

static size_t emit_call_rip_iat(uint8_t *code, size_t pos, uint32_t text_rva, uint32_t iat_rva)
{
	/* ff 15 disp32 : call qword ptr [rip + disp32] */
	int32_t disp = (int32_t)((int64_t)iat_rva - (int64_t)(text_rva + pos + 6u));
	code[pos + 0] = 0xff;
	code[pos + 1] = 0x15;
	wr32(code + pos + 2, (uint32_t)disp);
	return pos + 6u;
}

static size_t emit_lea_rdx_rip(uint8_t *code, size_t pos, uint32_t text_rva, uint32_t target_rva)
{
	/* 48 8d 15 disp32 : lea rdx, [rip + disp32] */
	int32_t disp = (int32_t)((int64_t)target_rva - (int64_t)(text_rva + pos + 7u));
	code[pos + 0] = 0x48;
	code[pos + 1] = 0x8d;
	code[pos + 2] = 0x15;
	wr32(code + pos + 3, (uint32_t)disp);
	return pos + 7u;
}

/* ---- Test 1: Minimal hello.exe (<= 4 KB, exact 2048 B) --------------------- */

static void test_hello_exe(void)
{
	arena a = {0};
	char err[256] = {0};

	static const char msg[] = "Hello, Windows!\r\n";
	static const struct pe_import imports[3] = {
		{"kernel32.dll", "GetStdHandle", 0, 0},
		{"kernel32.dll", "WriteFile", 0, 0},
		{"kernel32.dll", "ExitProcess", 0, 0},
	};
	static const struct pe_unwind_op main_ops[1] = {
		{PE_UNWIND_ALLOC, 4, 0, 56}, /* sub rsp, 56 (32 shadow + 8 5th arg + 8 written + 8 align) */
	};
	struct pe_func_unwind funcs[1] = {
		{0, 0, 4, 0, 0, main_ops, 1},
	};

	/* Pass 1: query exact RVAs before finalizing RIP-relative displacements. */
	uint8_t code[64];
	memset(code, 0, sizeof code);

	/* Compute exact code size:
	 *   48 83 ec 38              sub rsp, 56          (4 B)
	 *   b9 f5 ff ff ff           mov ecx, -11         (5 B) STD_OUTPUT_HANDLE
	 *   ff 15 <disp>             call [GetStdHandle]  (6 B)
	 *   48 89 c1                 mov rcx, rax         (3 B) hFile
	 *   48 8d 15 <disp>          lea rdx, [msg]       (7 B) lpBuffer
	 *   41 b8 11 00 00 00        mov r8d, 17          (6 B) nNumberOfBytesToWrite
	 *   4c 8d 4c 24 28           lea r9, [rsp+0x28]   (5 B) lpNumberOfBytesWritten
	 *   48 c7 44 24 20 00 00 00 00 mov qword [rsp+0x20], 0 (9 B) lpOverlapped
	 *   ff 15 <disp>             call [WriteFile]     (6 B)
	 *   31 c9                    xor ecx, ecx         (2 B) uExitCode = 0
	 *   ff 15 <disp>             call [ExitProcess]   (6 B)
	 *   cc                       int3                 (1 B)
	 * Total = 60 bytes. */
	const size_t code_len = 60;

	struct pe_input in;
	memset(&in, 0, sizeof in);
	in.kind = PE_EXE;
	in.text_size = code_len;
	in.rodata = (const uint8_t *)msg;
	in.rodata_size = sizeof(msg) - 1u;
	in.imports = imports;
	in.nimports = 3;
	in.funcs = funcs;
	in.nfuncs = 1;

	struct pe_layout lay;
	CHECK(pe_layout(&in, &lay, err, sizeof err) == 0);
	CHECK(lay.image_base == PE_EXE_BASE);
	CHECK(lay.nsections == 3); /* .text, .rdata, .pdata */
	CHECK(lay.size_of_headers == 512);
	CHECK(lay.text_rva == 0x1000u);
	CHECK(lay.entry_rva == 0x1000u);
	CHECK(lay.rdata_rva == 0x2000u);
	CHECK(lay.iat_rva == 0x2000u);
	CHECK(lay.pdata_rva == 0x3000u);
	CHECK(lay.has_data == 0);
	CHECK(lay.has_reloc == 0);
	CHECK(lay.file_size == 2048u);
	CHECK(lay.file_size <= 4096u);

	uint32_t iat_getstd = pe_import_rva(&in, &lay, 0);
	uint32_t iat_write = pe_import_rva(&in, &lay, 1);
	uint32_t iat_exit = pe_import_rva(&in, &lay, 2);
	CHECK(iat_getstd == lay.iat_rva + 0u);
	CHECK(iat_write == lay.iat_rva + 8u);
	CHECK(iat_exit == lay.iat_rva + 16u);

	/* Pass 2: assemble x86-64 machine code with finalized RVAs. */
	size_t p = 0;
	code[p++] = 0x48; code[p++] = 0x83; code[p++] = 0xec; code[p++] = 0x38; /* sub rsp, 56 */
	code[p++] = 0xb9; wr32(code + p, 0xfffffff5u); p += 4;                  /* mov ecx, -11 */
	p = emit_call_rip_iat(code, p, lay.text_rva, iat_getstd);
	code[p++] = 0x48; code[p++] = 0x89; code[p++] = 0xc1;                   /* mov rcx, rax */
	p = emit_lea_rdx_rip(code, p, lay.text_rva, lay.rodata_rva);
	code[p++] = 0x41; code[p++] = 0xb8; wr32(code + p, (uint32_t)(sizeof(msg) - 1u)); p += 4;
	code[p++] = 0x4c; code[p++] = 0x8d; code[p++] = 0x4c; code[p++] = 0x24; code[p++] = 0x28;
	code[p++] = 0x48; code[p++] = 0xc7; code[p++] = 0x44; code[p++] = 0x24; code[p++] = 0x20;
	wr32(code + p, 0u); p += 4;
	p = emit_call_rip_iat(code, p, lay.text_rva, iat_write);
	code[p++] = 0x31; code[p++] = 0xc9;                                     /* xor ecx, ecx */
	p = emit_call_rip_iat(code, p, lay.text_rva, iat_exit);
	code[p++] = 0xcc;                                                       /* int3 */
	CHECK(p == code_len);

	in.text = code;
	funcs[0].begin_rva = lay.text_rva;
	funcs[0].end_rva = lay.text_rva + (uint32_t)code_len;

	struct pe_buf buf;
	struct pe_layout lay2;
	CHECK(pe_write(&a, &in, &buf, &lay2, err, sizeof err) == 0);
	CHECK(buf.size == 2048u);
	CHECK(buf.size <= 4096u);
	CHECK(lay2.file_size == lay.file_size);

	/* Validate via pe_parse() and pe_dump(). */
	struct pe_parsed parsed;
	CHECK(pe_parse(buf.bytes, buf.size, &parsed, err, sizeof err) == 0);
	CHECK(parsed.machine == PE_MACHINE_AMD64);
	CHECK(parsed.magic == PE_OPT_MAGIC_PE32P);
	CHECK(parsed.nsections == 3);
	CHECK(parsed.subsystem == PE_SUBSYSTEM_CUI);
	CHECK(parsed.dll_characteristics ==
	      (PE_DLLCHAR_HIGH_ENTROPY_VA | PE_DLLCHAR_DYNAMIC_BASE |
	       PE_DLLCHAR_NX_COMPAT | PE_DLLCHAR_TERMINAL_SERVER_AWARE));
	CHECK(parsed.image_base == PE_EXE_BASE);
	CHECK(parsed.entry_rva == 0x1000u);
	CHECK(parsed.checksum != 0);
	CHECK(parsed.checksum == pe_checksum(buf.bytes, buf.size));
	CHECK(parsed.nimport_dlls == 1);
	CHECK(parsed.nimports == 3);
	CHECK(parsed.nexports == 0);
	CHECK(parsed.nfuncs == 1);
	CHECK(parsed.nrelocs == 0);
	CHECK(strcmp(parsed.sections[0].name, ".text") == 0);
	CHECK(strcmp(parsed.sections[1].name, ".rdata") == 0);
	CHECK(strcmp(parsed.sections[2].name, ".pdata") == 0);

	/* Verify pe_dump() writes valid dumpbin-like output without error. */
	FILE *tmp = tmpfile();
	CHECK(tmp != NULL);
	if (tmp) {
		CHECK(pe_dump(buf.bytes, buf.size, tmp, err, sizeof err) == 0);
		CHECK(ftell(tmp) > 200);
		fclose(tmp);
	}

	maybe_dump("hello.exe", &buf);
	arena_free(&a);
}

/* ---- Test 2: PE32+ DLL with exports, rich .pdata/.xdata, .data, .reloc ----- */

static void test_dll_exports_unwind_reloc(void)
{
	arena a = {0};
	char err[256] = {0};

	/* 3 functions in .text:
	 *   fn_add  (off 0x00..0x18, 24 B): frame ptr + push rbp + push rbx + sub rsp, 32
	 *   fn_mul  (off 0x20..0x38, 24 B): push r12 + push r13 + sub rsp, 0x200 (ALLOC_LARGE op0)
	 *   fn_big  (off 0x40..0x60, 32 B): push rdi + sub rsp, 0x90000 (ALLOC_LARGE op1)
	 *                                   + SAVE_NONVOL rsi + SAVE_XMM128 xmm6 */
	uint8_t code[96];
	memset(code, 0x90, sizeof code);
	/* fn_add prologue: 55 (push rbp), 48 89 e5 (mov rbp, rsp), 53 (push rbx),
	 *                  48 83 ec 20 (sub rsp, 32), ... c3 (ret) */
	code[0x00] = 0x55;
	code[0x01] = 0x48; code[0x02] = 0x89; code[0x03] = 0xe5;
	code[0x04] = 0x53;
	code[0x05] = 0x48; code[0x06] = 0x83; code[0x07] = 0xec; code[0x08] = 0x20;
	code[0x09] = 0x48; code[0x0a] = 0x8d; code[0x0b] = 0x04; code[0x0c] = 0x11; /* lea rax,[rcx+rdx] */
	code[0x0d] = 0x48; code[0x0e] = 0x83; code[0x0f] = 0xc4; code[0x10] = 0x20;
	code[0x11] = 0x5b; code[0x12] = 0x5d; code[0x13] = 0xc3;

	/* fn_mul prologue: 41 54 (push r12), 41 55 (push r13),
	 *                  48 81 ec 00 02 00 00 (sub rsp, 0x200) */
	code[0x20] = 0x41; code[0x21] = 0x54;
	code[0x22] = 0x41; code[0x23] = 0x55;
	code[0x24] = 0x48; code[0x25] = 0x81; code[0x26] = 0xec; wr32(code + 0x27, 0x200u);
	code[0x2b] = 0x48; code[0x2c] = 0x0f; code[0x2d] = 0xaf; code[0x2e] = 0xca; /* imul rcx, rdx */
	code[0x2f] = 0x48; code[0x30] = 0x89; code[0x31] = 0xc8;
	code[0x32] = 0x48; code[0x33] = 0x81; code[0x34] = 0xc4; wr32(code + 0x35, 0x200u);
	code[0x39] = 0x41; code[0x3a] = 0x5d; code[0x3b] = 0x41; code[0x3c] = 0x5c;
	code[0x3d] = 0xc3;

	/* fn_big prologue: 57 (push rdi), 48 81 ec 00 00 09 00 (sub rsp, 0x90000),
	 *                  48 89 b4 24 00 01 00 00 (mov [rsp+0x100], rsi),
	 *                  0f 29 74 24 20 (movaps [rsp+0x20], xmm6) */
	code[0x40] = 0x57;
	code[0x41] = 0x48; code[0x42] = 0x81; code[0x43] = 0xec; wr32(code + 0x44, 0x90000u);
	code[0x48] = 0x48; code[0x49] = 0x89; code[0x4a] = 0xb4; code[0x4b] = 0x24;
	wr32(code + 0x4c, 0x100u);
	code[0x50] = 0x0f; code[0x51] = 0x29; code[0x52] = 0x74; code[0x53] = 0x24; code[0x54] = 0x20;
	code[0x5f] = 0xc3;

	static const struct pe_unwind_op add_ops[4] = {
		/* Intentionally in forward prologue order to test descending sort! */
		{PE_UNWIND_PUSH_NONVOL, 1, PE_REG_RBP, 0},
		{PE_UNWIND_SET_FPREG, 4, 0, 0},
		{PE_UNWIND_PUSH_NONVOL, 5, PE_REG_RBX, 0},
		{PE_UNWIND_ALLOC, 9, 0, 32},
	};
	static const struct pe_unwind_op mul_ops[3] = {
		{PE_UNWIND_PUSH_NONVOL, 2, PE_REG_R12, 0},
		{PE_UNWIND_PUSH_NONVOL, 4, PE_REG_R13, 0},
		{PE_UNWIND_ALLOC, 11, 0, 0x200u},
	};
	static const struct pe_unwind_op big_ops[4] = {
		{PE_UNWIND_PUSH_NONVOL, 1, PE_REG_RDI, 0},
		{PE_UNWIND_ALLOC, 8, 0, 0x90000u},
		{PE_UNWIND_SAVE_NONVOL, 16, PE_REG_RSI, 0x100u},
		{PE_UNWIND_SAVE_XMM128, 21, 6, 0x20u},
	};

	/* Deliberately pass functions out of address order to verify .pdata sorting! */
	struct pe_func_unwind funcs[3] = {
		{0x1040u, 0x1060u, 21, 0, 0, big_ops, 4},
		{0x1000u, 0x1014u, 9, PE_REG_RBP, 0, add_ops, 4},
		{0x1020u, 0x103eu, 11, 0, 0, mul_ops, 3},
	};

	/* Deliberately pass exports unsorted (gyr_mul before gyr_add) to verify sorting! */
	static const struct pe_export exports[2] = {
		{"gyr_mul", 0x1020u},
		{"gyr_add", 0x1000u},
	};

	/* .data with 2 64-bit function pointers (needing DIR64 relocs) + 4096 B across 2 pages + BSS */
	uint8_t data_bytes[4112];
	memset(data_bytes, 0, sizeof data_bytes);
	wr64(data_bytes + 0, PE_DLL_BASE + 0x1000u);
	wr64(data_bytes + 8, PE_DLL_BASE + 0x1020u);
	wr64(data_bytes + 4096, PE_DLL_BASE + 0x1040u); /* 2nd page: odd count -> tests ABSOLUTE pad */

	uint32_t relocs[3] = {0, 0, 0};

	struct pe_input in;
	memset(&in, 0, sizeof in);
	in.kind = PE_DLL;
	in.dll_name = "mylib.dll";
	in.text = code;
	in.text_size = sizeof code;
	in.data = data_bytes;
	in.data_size = sizeof data_bytes;
	in.bss_size = 256;
	in.exports = exports;
	in.nexports = 2;
	in.funcs = funcs;
	in.nfuncs = 3;

	/* First layout without relocs to find data_rva, then populate relocs. */
	struct pe_layout lay0;
	CHECK(pe_layout(&in, &lay0, err, sizeof err) == 0);
	CHECK(lay0.image_base == PE_DLL_BASE);
	CHECK(lay0.entry_rva == 0);
	CHECK(lay0.has_data == 1);

	relocs[0] = lay0.data_rva + 4096u; /* intentionally unsorted to test sorting */
	relocs[1] = lay0.data_rva + 8u;
	relocs[2] = lay0.data_rva + 0u;
	in.relocs = relocs;
	in.nrelocs = 3;

	struct pe_layout lay;
	CHECK(pe_layout(&in, &lay, err, sizeof err) == 0);
	CHECK(lay.nsections == 5); /* .text, .rdata, .pdata, .data, .reloc */
	CHECK(lay.has_reloc == 1);
	CHECK(lay.data_rva == lay0.data_rva); /* .reloc is after .data so data_rva stays fixed! */

	struct pe_buf buf;
	CHECK(pe_write(&a, &in, &buf, NULL, err, sizeof err) == 0);

	struct pe_parsed parsed;
	CHECK(pe_parse(buf.bytes, buf.size, &parsed, err, sizeof err) == 0);
	CHECK((parsed.characteristics & PE_FILE_DLL) != 0);
	CHECK(parsed.image_base == PE_DLL_BASE);
	CHECK(parsed.nsections == 5);
	CHECK(parsed.nexports == 2);
	CHECK(parsed.nfuncs == 3);
	CHECK(parsed.nreloc_blocks == 2);
	CHECK(parsed.nrelocs == 3);

	/* Verify .pdata entries are sorted ascending: 0x1000, 0x1020, 0x1040 */
	CHECK(rd32(buf.bytes + lay.pdata_raw_off + 0) == 0x1000u);
	CHECK(rd32(buf.bytes + lay.pdata_raw_off + 12) == 0x1020u);
	CHECK(rd32(buf.bytes + lay.pdata_raw_off + 24) == 0x1040u);

	/* Verify pe_dump() succeeds */
	FILE *tmp = tmpfile();
	CHECK(tmp != NULL);
	if (tmp) {
		CHECK(pe_dump(buf.bytes, buf.size, tmp, err, sizeof err) == 0);
		CHECK(ftell(tmp) > 400);
		fclose(tmp);
	}

	maybe_dump("mylib.dll", &buf);
	arena_free(&a);
}

/* ---- Test 3: Multi-DLL interleaved imports + ordinal import + BSS-only ----- */

static void test_multi_dll_and_bss(void)
{
	arena a = {0};
	char err[256] = {0};

	static const uint8_t text[16] = {
		0x31, 0xc0, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90,
		0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
	};
	/* Interleaved DLLs + case-insensitive match ("KERNEL32.DLL") + ordinal import */
	static const struct pe_import imports[6] = {
		{"kernel32.dll", "ExitProcess", 0, 0},
		{"ntdll.dll", "RtlCaptureContext", 0, 0},
		{"ws2_32.dll", "WSAStartup", 0, 0},
		{"KERNEL32.DLL", "GetStdHandle", 0, 0},
		{"ws2_32.dll", NULL, 0, 115}, /* ordinal import */
		{"ntdll.dll", "NtQuerySystemInformation", 0, 0},
	};

	struct pe_input in;
	memset(&in, 0, sizeof in);
	in.kind = PE_EXE;
	in.text = text;
	in.text_size = sizeof text;
	in.bss_size = 8192; /* BSS-only .data section (SizeOfRawData == 0) */
	in.imports = imports;
	in.nimports = 6;

	struct pe_layout lay;
	CHECK(pe_layout(&in, &lay, err, sizeof err) == 0);
	CHECK(lay.has_data == 1);
	CHECK(lay.data_raw_size == 0);
	CHECK(lay.data_raw_off == 0);
	CHECK(lay.bss_rva == lay.data_rva);
	CHECK(lay.data_vsize == 8192);

	/* Expected IAT grouping (first-seen DLL order):
	 *   kernel32.dll: slot 0 = ExitProcess, slot 1 = GetStdHandle, slot 2 = NULL
	 *   ntdll.dll:    slot 3 = RtlCaptureContext, slot 4 = NtQuerySystemInformation, slot 5 = NULL
	 *   ws2_32.dll:   slot 6 = WSAStartup, slot 7 = Ordinal 115, slot 8 = NULL */
	CHECK(pe_import_rva(&in, &lay, 0) == lay.iat_rva + 0u * 8u);
	CHECK(pe_import_rva(&in, &lay, 3) == lay.iat_rva + 1u * 8u);
	CHECK(pe_import_rva(&in, &lay, 1) == lay.iat_rva + 3u * 8u);
	CHECK(pe_import_rva(&in, &lay, 5) == lay.iat_rva + 4u * 8u);
	CHECK(pe_import_rva(&in, &lay, 2) == lay.iat_rva + 6u * 8u);
	CHECK(pe_import_rva(&in, &lay, 4) == lay.iat_rva + 7u * 8u);
	CHECK(pe_import_rva(&in, &lay, 99) == 0);

	struct pe_buf buf;
	CHECK(pe_write(&a, &in, &buf, NULL, err, sizeof err) == 0);

	/* Check the ordinal thunk directly in IAT */
	uint32_t ord_iat_off = lay.rdata_raw_off + (pe_import_rva(&in, &lay, 4) - lay.rdata_rva);
	CHECK(rd64(buf.bytes + ord_iat_off) == ((1ULL << 63) | 115ULL));

	struct pe_parsed parsed;
	CHECK(pe_parse(buf.bytes, buf.size, &parsed, err, sizeof err) == 0);
	CHECK(parsed.nimport_dlls == 3);
	CHECK(parsed.nimports == 6);

	maybe_dump("multi_dll.exe", &buf);
	arena_free(&a);
}

/* ---- Test 3b: extra sections with long names and a COFF symbol table ------- */

static void test_debug_sections_and_symbols(void)
{
	arena a = {0};
	char err[256] = {0};
	static const uint8_t text[32] = {0xc3};
	static const uint8_t info[5] = {1, 2, 3, 4, 5};
	static const uint8_t abbrev[3] = {9, 8, 7};
	static const uint8_t data[8] = {0x11};
	const struct pe_extra_sect xs[3] = {
		{".debug_info", info, sizeof info},   /* 11 bytes: "/4" in the string table */
		{".debug_line_str", abbrev, sizeof abbrev},
		{".dbg", abbrev, sizeof abbrev},       /* 4 bytes: in the header */
	};
	const struct pe_symbol syms[3] = {
		{"main", 0x1000u, 1},
		{"a_long_function_name", 0x1010u, 1},
		{"counter", 0x2000u, 0},
	};
	struct pe_input in;
	memset(&in, 0, sizeof in);
	in.kind = PE_EXE;
	in.text = text;
	in.text_size = sizeof text;
	in.data = data;
	in.data_size = sizeof data;
	in.extra = xs;
	in.nextra = 3;
	in.syms = syms;
	in.nsyms = 3;
	struct pe_layout lay;
	CHECK(pe_layout(&in, &lay, err, sizeof err) == 0);
	CHECK(lay.nsections == 5);
	CHECK(lay.extra_rva[0] == lay.data_rva + 0x1000u);
	CHECK(lay.symtab_off == lay.extra_raw_off[2] + lay.extra_raw_size[2]);
	CHECK(lay.strtab_size == 4u + 12u + 16u + 21u);
	CHECK(lay.file_size == lay.symtab_off + 3u * 18u + lay.strtab_size);
	struct pe_buf buf;
	CHECK(pe_write(&a, &in, &buf, NULL, err, sizeof err) == 0);
	const uint8_t *coff = buf.bytes + PE_DOS_STUB_END + 4u;
	CHECK(rd32(coff + 8) == lay.symtab_off);
	CHECK(rd32(coff + 12) == 3u);
	const uint8_t *sh = coff + 20u + 240u + 2u * 40u;   /* .text, .data, then the extras */
	CHECK(memcmp(sh, "/4\0", 3) == 0);
	CHECK(memcmp(sh + 40, "/16\0", 4) == 0);
	CHECK(memcmp(sh + 80, ".dbg\0", 5) == 0);
	CHECK(rd32(sh + 36) == (PE_SCN_CNT_INITIALIZED_DATA | PE_SCN_MEM_DISCARDABLE | PE_SCN_MEM_READ));
	CHECK(memcmp(buf.bytes + lay.extra_raw_off[0], info, sizeof info) == 0);
	const uint8_t *sy = buf.bytes + lay.symtab_off;
	const uint8_t *st = sy + 3u * 18u;
	CHECK(memcmp(sy, "main", 4) == 0 && rd16(sy + 12) == 1u && rd16(sy + 14) == 0x20u);
	CHECK(rd32(sy + 18) == 0u && strcmp((const char *)st + rd32(sy + 22), "a_long_function_name") == 0);
	CHECK(rd32(sy + 18 + 8) == 0x10u);
	CHECK(rd16(sy + 36 + 12) == 2u && rd32(sy + 36 + 8) == 0u && rd16(sy + 36 + 14) == 0u);
	struct pe_parsed parsed;
	CHECK(pe_parse(buf.bytes, buf.size, &parsed, err, sizeof err) == 0);
	CHECK(parsed.nsections == 5);
	CHECK(strcmp(parsed.sections[2].name, ".debug_info") == 0);
	CHECK(strcmp(parsed.sections[3].name, ".debug_line_str") == 0);
	CHECK(strcmp(parsed.sections[4].name, ".dbg") == 0);
	/* a long name past the string table is refused */
	uint8_t *bad = arena_alloc(&a, buf.size);
	memcpy(bad, buf.bytes, buf.size);
	memcpy(bad + (sh - buf.bytes), "/9999", 5);
	wr32(bad + PE_DOS_STUB_END + 4u + 20u + 64u, 0);   /* no checksum to recompute */
	CHECK(pe_parse(bad, buf.size, &parsed, err, sizeof err) != 0);
	maybe_dump("debug.exe", &buf);
	arena_free(&a);
}

/* Follow directory links in the file, including the RVA back to the data.
 * The application may have an icon or only version metadata. */
static void test_desktop_resources(void)
{
	arena a = {0};
	char err[256] = {0};
	static const uint8_t text[] = {0xc3}, icon[] = {1, 2, 3, 4, 5};
	static const uint8_t name[] = {'A', 0, ' ', 0, 0x3e, 0xd8, 0xe9, 0xdd, 0, 0};
	struct desktop_app app = {.name = "A \xf0\x9f\xa7\xa9", .id = "app.example", .version = "1.2.3"};
	CHECK(desktop_validate(&app, 0) == 0);
	for (int has_icon = 0; has_icon <= 1; has_icon++) {
		if (has_icon) {
			app.png = icon;
			app.png_len = sizeof icon;
			app.pixels = 256;
		}
		struct pe_extra_sect rsrc = {.name = ".rsrc"};
		struct pe_input in = {.kind = PE_EXE, .subsystem = PE_SUBSYSTEM_GUI, .text = text,
				      .text_size = sizeof text, .extra = &rsrc, .nextra = 1};
		struct pe_layout lay;
		CHECK(pe_layout(&in, &lay, err, sizeof err) == 0);
		uint32_t rva = lay.extra_rva[0];
		desktop_win_resources(&a, &app, rva, &rsrc);
		struct pe_buf buf;
		CHECK(pe_write(&a, &in, &buf, &lay, err, sizeof err) == 0);
		struct pe_parsed pe;
		CHECK(pe_parse(buf.bytes, buf.size, &pe, err, sizeof err) == 0);
		CHECK(pe.subsystem == PE_SUBSYSTEM_GUI);
		CHECK(pe.dir_rva[PE_DIR_RESOURCE] == rva && pe.dir_size[PE_DIR_RESOURCE] == rsrc.size);
		CHECK(!(pe.sections[1].characteristics & PE_SCN_MEM_DISCARDABLE));
		const uint8_t *base = buf.bytes + lay.extra_raw_off[0];
		unsigned types = has_icon ? 3u : 1u;
		CHECK(rd16(base + 14) == types);
		for (unsigned i = 0; i < types; i++) {
			uint32_t type = rd32(base + 16 + 8 * i);
			CHECK(type == (i == types - 1 ? 16u : i ? 14u : 3u));
			uint32_t off = rd32(base + 20 + 8 * i);
			for (unsigned level = 0; level < 2; level++) {
				CHECK(off & 0x80000000u);
				const uint8_t *dir = base + (off & 0x7fffffffu);
				CHECK(rd16(dir + 14) == 1 && rd32(dir + 16) == (level ? 0x409u : 1u));
				off = rd32(dir + 20);
			}
			uint32_t payload = rd32(base + off) - rva, len = rd32(base + off + 4);
			CHECK(payload % 4 == 0 && payload + len <= rsrc.size);
			const uint8_t *data = base + payload;
			if (type == 3) {
				CHECK(len == sizeof icon && !memcmp(data, icon, sizeof icon));
			} else if (type == 14) {
				CHECK(len == 20 && rd16(data + 6) == 0); /* 0 encodes 256 px */
				CHECK(rd32(data + 14) == sizeof icon && rd16(data + 18) == 1);
			} else {
				CHECK(rd16(data) == len && rd32(data + 40) == 0xfeef04bdu);
				CHECK(rd32(data + 48) == 0x00010002u && rd32(data + 52) == 0x00030000u);
				unsigned matches = 0;
				for (size_t j = 0; j + sizeof name <= len; j += 2)
					matches += !memcmp(data + j, name, sizeof name);
				CHECK(matches == 2); /* FileDescription, ProductName */
			}
		}
	}
	arena_free(&a);
}

/* ---- Test 4: Corrupt & truncated PE rejection ------------------------------ */

static void test_corrupt_rejection(void)
{
	arena a = {0};
	char err[256] = {0};

	/* Build a valid baseline DLL (exercises imports, exports, .pdata, .xdata, .reloc) */
	static const uint8_t code[32] = {0x48, 0x83, 0xec, 0x28, 0x48, 0x83, 0xc4, 0x28, 0xc3};
	static const struct pe_import imports[1] = {{"kernel32.dll", "ExitProcess", 0, 0}};
	static const struct pe_export exports[2] = {{"alpha", 0x1000u}, {"beta", 0x1008u}};
	static const struct pe_unwind_op ops[1] = {{PE_UNWIND_ALLOC, 4, 0, 40}};
	static const struct pe_func_unwind funcs[2] = {
		{0x1000u, 0x1009u, 4, 0, 0, ops, 1},
		{0x1010u, 0x1018u, 4, 0, 0, ops, 1},
	};
	static const uint8_t data_b[16] = {0};
	struct pe_input in;
	memset(&in, 0, sizeof in);
	in.kind = PE_DLL;
	in.has_entry = 1;
	in.entry_offset = 0;
	in.dll_name = "bad.dll";
	in.text = code;
	in.text_size = sizeof code;
	in.data = data_b;
	in.data_size = sizeof data_b;
	in.imports = imports;
	in.nimports = 1;
	in.exports = exports;
	in.nexports = 2;
	in.funcs = funcs;
	in.nfuncs = 2;

	struct pe_layout l0;
	CHECK(pe_layout(&in, &l0, err, sizeof err) == 0);
	uint32_t reloc = l0.data_rva;
	in.relocs = &reloc;
	in.nrelocs = 1;

	struct pe_buf good;
	struct pe_layout lay;
	CHECK(pe_write(&a, &in, &good, &lay, err, sizeof err) == 0);
	CHECK(pe_parse(good.bytes, good.size, NULL, err, sizeof err) == 0);

	/* 1. NULL and truncated lengths */
	CHECK(pe_parse(NULL, 0, NULL, err, sizeof err) == -1);
	CHECK(pe_parse(good.bytes, 0, NULL, err, sizeof err) == -1);
	CHECK(pe_parse(good.bytes, 32, NULL, err, sizeof err) == -1);
	CHECK(pe_parse(good.bytes, 64, NULL, err, sizeof err) == -1);
	CHECK(pe_parse(good.bytes, 200, NULL, err, sizeof err) == -1);
	CHECK(pe_parse(good.bytes, good.size - 1, NULL, err, sizeof err) == -1);
	CHECK(pe_dump(good.bytes, 100, NULL, err, sizeof err) == -1);

	uint8_t *mut = arena_alloc(&a, good.size);
	uint32_t pe_off = rd32(good.bytes + 0x3c);

	/* 2. Bad DOS magic */
	memcpy(mut, good.bytes, good.size);
	mut[0] = 'X';
	CHECK(pe_parse(mut, good.size, NULL, err, sizeof err) == -1);

	/* 3. Bad PE signature */
	memcpy(mut, good.bytes, good.size);
	mut[pe_off + 1] = 'X';
	CHECK(pe_parse(mut, good.size, NULL, err, sizeof err) == -1);

	/* 4. Checksum mismatch (1-bit flip in .text) */
	memcpy(mut, good.bytes, good.size);
	mut[lay.text_raw_off] ^= 0x01u;
	CHECK(pe_parse(mut, good.size, NULL, err, sizeof err) == -1);

	/* 5. Wrong machine (x86-32 = 0x014c) with recomputed checksum */
	memcpy(mut, good.bytes, good.size);
	wr16(mut + pe_off + 4u, 0x014cu);
	patch_checksum(mut, good.size);
	CHECK(pe_parse(mut, good.size, NULL, err, sizeof err) == -1);

	/* 6. Wrong Optional Header magic (PE32 = 0x010b) */
	memcpy(mut, good.bytes, good.size);
	wr16(mut + pe_off + 24u, 0x010bu);
	patch_checksum(mut, good.size);
	CHECK(pe_parse(mut, good.size, NULL, err, sizeof err) == -1);

	/* 7. Unaligned ImageBase */
	memcpy(mut, good.bytes, good.size);
	wr64(mut + pe_off + 24u + 24u, PE_DLL_BASE + 0x1000ULL);
	patch_checksum(mut, good.size);
	CHECK(pe_parse(mut, good.size, NULL, err, sizeof err) == -1);

	/* 8. Invalid FileAlignment (300, not power of two) */
	memcpy(mut, good.bytes, good.size);
	wr32(mut + pe_off + 24u + 36u, 300u);
	patch_checksum(mut, good.size);
	CHECK(pe_parse(mut, good.size, NULL, err, sizeof err) == -1);

	/* 9. Entry point inside non-executable .rdata */
	memcpy(mut, good.bytes, good.size);
	wr32(mut + pe_off + 24u + 16u, lay.rdata_rva);
	patch_checksum(mut, good.size);
	CHECK(pe_parse(mut, good.size, NULL, err, sizeof err) == -1);

	/* 10. Unsorted .pdata entries (swap entry 0 and entry 1) */
	memcpy(mut, good.bytes, good.size);
	uint8_t rf0[12];
	memcpy(rf0, mut + lay.pdata_raw_off, 12);
	memcpy(mut + lay.pdata_raw_off, mut + lay.pdata_raw_off + 12, 12);
	memcpy(mut + lay.pdata_raw_off + 12, rf0, 12);
	patch_checksum(mut, good.size);
	CHECK(pe_parse(mut, good.size, NULL, err, sizeof err) == -1);

	/* 11. Corrupt UNWIND_INFO version = 7 */
	memcpy(mut, good.bytes, good.size);
	uint32_t x_off = lay.rdata_raw_off + (lay.xdata_rva - lay.rdata_rva);
	mut[x_off] = 7u;
	patch_checksum(mut, good.size);
	CHECK(pe_parse(mut, good.size, NULL, err, sizeof err) == -1);

	/* 12. Unsorted Export Name Table (swap alpha and beta pointers) */
	memcpy(mut, good.bytes, good.size);
	uint32_t exp_off = lay.rdata_raw_off + (lay.export_dir_rva - lay.rdata_rva);
	uint32_t names_rva = rd32(mut + exp_off + 32u);
	uint32_t names_off = lay.rdata_raw_off + (names_rva - lay.rdata_rva);
	uint32_t n0 = rd32(mut + names_off);
	uint32_t n1 = rd32(mut + names_off + 4u);
	wr32(mut + names_off, n1);
	wr32(mut + names_off + 4u, n0);
	patch_checksum(mut, good.size);
	CHECK(pe_parse(mut, good.size, NULL, err, sizeof err) == -1);

	/* 13. Corrupt Import Descriptor DLL Name RVA out of bounds */
	memcpy(mut, good.bytes, good.size);
	uint32_t imp_off = lay.rdata_raw_off + (lay.import_dir_rva - lay.rdata_rva);
	wr32(mut + imp_off + 12u, 0xdeadbeefu);
	patch_checksum(mut, good.size);
	CHECK(pe_parse(mut, good.size, NULL, err, sizeof err) == -1);

	/* 14. Corrupt .reloc PageRVA not 4 KB aligned */
	memcpy(mut, good.bytes, good.size);
	wr32(mut + lay.reloc_raw_off, lay.data_rva + 4u);
	patch_checksum(mut, good.size);
	CHECK(pe_parse(mut, good.size, NULL, err, sizeof err) == -1);

	arena_free(&a);
}

/* ---- Test 5: Invalid pe_layout / pe_write input rejection ------------------ */

static void test_invalid_inputs(void)
{
	arena a = {0};
	char err[256] = {0};
	struct pe_layout lay;
	struct pe_buf buf;
	static const uint8_t code[16] = {0xc3};

	struct pe_input in;
	memset(&in, 0, sizeof in);
	in.kind = PE_EXE;
	in.text = code;
	in.text_size = 0; /* empty .text */
	CHECK(pe_layout(&in, &lay, err, sizeof err) == -1);

	in.text_size = sizeof code;
	in.image_base = 0x140001000ULL; /* not 64 KB aligned */
	CHECK(pe_layout(&in, &lay, err, sizeof err) == -1);
	in.image_base = 0;

	/* Invalid unwind op: ALLOC size not 8-byte aligned */
	static const struct pe_unwind_op bad_op[1] = {{PE_UNWIND_ALLOC, 4, 0, 12}};
	static const struct pe_func_unwind bad_fn[1] = {{0x1000u, 0x1010u, 4, 0, 0, bad_op, 1}};
	in.funcs = bad_fn;
	in.nfuncs = 1;
	CHECK(pe_layout(&in, &lay, err, sizeof err) == -1);
	in.funcs = NULL;
	in.nfuncs = 0;

	/* Duplicate export name */
	static const struct pe_export dup_exp[2] = {{"foo", 0x1000u}, {"foo", 0x1004u}};
	in.kind = PE_DLL;
	in.exports = dup_exp;
	in.nexports = 2;
	CHECK(pe_write(&a, &in, &buf, NULL, err, sizeof err) == -1);
	in.exports = NULL;
	in.nexports = 0;

	/* Overlapping .pdata functions */
	static const struct pe_func_unwind ov_fns[2] = {
		{0x1000u, 0x100au, 0, 0, 0, NULL, 0},
		{0x1008u, 0x1010u, 0, 0, 0, NULL, 0},
	};
	in.funcs = ov_fns;
	in.nfuncs = 2;
	CHECK(pe_write(&a, &in, &buf, NULL, err, sizeof err) == -1);
	in.funcs = NULL;
	in.nfuncs = 0;

	/* Duplicate reloc RVA */
	static const uint32_t dup_rel[2] = {0x1000u, 0x1000u};
	in.relocs = dup_rel;
	in.nrelocs = 2;
	CHECK(pe_write(&a, &in, &buf, NULL, err, sizeof err) == -1);

	arena_free(&a);
}

int main(int argc, char **argv)
{
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--dump-dir") == 0 && i + 1 < argc)
			dump_dir = argv[++i];
	}

	test_hello_exe();
	test_dll_exports_unwind_reloc();
	test_multi_dll_and_bss();
	test_debug_sections_and_symbols();
	test_desktop_resources();
	test_corrupt_rejection();
	test_invalid_inputs();
	return CHECK_DONE();
}
