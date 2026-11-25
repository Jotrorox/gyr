/* Unit tests for 64-bit DWARF 5 debug emitter & Python-free debugger script
 * generator (src/dwarf64.h, src/dwarf64.c):
 *  - Complete AArch64 DWARF 5 bundle covering every Mote type (base types,
 *    structs, unions, `bits` bit-field registers, fixed arrays, Str/slices,
 *    growing arrays, relative/generational links, affine Fd, C-like & tagged
 *    variant_part enums, async `serve$state` struct), concrete/abstract
 *    subprograms, location expressions, nested inlined await chains, 64-bit
 *    .debug_line (min_inst=4), and 64-bit .debug_frame.
 *  - Complete x86-64 DWARF 5 bundle (min_inst=1, DW_OP_reg6 rbp).
 *  - Embeds both into ELF64 images via src/elf64.h and verifies ZERO DWARF
 *    errors via llvm-dwarfdump --verify --debug-info --debug-line (when
 *    present on the host).
 *  - Verifies Python-free GDB and LLDB pretty-printer script generation. */

#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE

#include "check.h"
#include "dwarf64.h"
#include "elf64.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *find_dwarfdump(void)
{
	static const char *const candidates[] = {
		"/opt/homebrew/opt/llvm@22/bin/llvm-dwarfdump",
		"/opt/homebrew/opt/llvm/bin/llvm-dwarfdump",
		"/usr/bin/llvm-dwarfdump",
	};
	for (size_t i = 0; i < sizeof candidates / sizeof candidates[0]; i++) {
		if (access(candidates[i], X_OK) == 0)
			return candidates[i];
	}
	return NULL;
}

static int run_cmd_capture(const char *cmd, char *buf, size_t cap)
{
	FILE *p = popen(cmd, "r");
	if (!p)
		return -1;
	size_t off = 0;
	while (off + 1 < cap) {
		size_t n = fread(buf + off, 1, cap - 1 - off, p);
		if (n == 0)
			break;
		off += n;
	}
	buf[off] = '\0';
	return pclose(p);
}

static void verify_elf_with_dwarfdump(const char *elf_path, int is_aarch64)
{
	const char *dd = find_dwarfdump();
	if (!dd)
		return;

	char cmd[1024];
	char *out = (char *)malloc(256u * 1024u);
	CHECK(out != NULL);
	if (!out)
		return;

	/* 1. Strict DWARF verification: must report zero errors! */
	snprintf(cmd, sizeof cmd, "\"%s\" --verify \"%s\" 2>&1", dd, elf_path);
	int rc = run_cmd_capture(cmd, out, 256u * 1024u);
	if (rc != 0)
		fprintf(stderr, "llvm-dwarfdump --verify output:\n%s\n", out);
	CHECK(rc == 0);
	CHECK(strstr(out, "No errors.") != NULL);

	/* 2. Inspect .debug_info and .debug_line output for expected Mote DIEs. */
	snprintf(cmd, sizeof cmd, "\"%s\" --debug-info --debug-line --debug-frame \"%s\" 2>&1", dd,
		 elf_path);
	rc = run_cmd_capture(cmd, out, 256u * 1024u);
	CHECK(rc == 0);

	CHECK(strstr(out, "version = 0x0005") != NULL);
	CHECK(strstr(out, "addr_size = 0x08") != NULL);
	CHECK(strstr(out, "serve$state") != NULL);
	CHECK(strstr(out, "DW_TAG_inlined_subroutine") != NULL);
	CHECK(strstr(out, "DW_AT_abstract_origin") != NULL);
	CHECK(strstr(out, "DW_AT_data_bit_offset") != NULL);
	CHECK(strstr(out, "DW_AT_bit_size") != NULL);
	CHECK(strstr(out, "DW_TAG_variant_part") != NULL);
	CHECK(strstr(out, "DW_TAG_enumeration_type") != NULL);
	CHECK(strstr(out, "DW_TAG_array_type") != NULL);
	CHECK(strstr(out, "DW_TAG_typedef") != NULL);
	CHECK(strstr(out, "\"Str\"") != NULL);
	CHECK(strstr(out, "\"Fd\"") != NULL);
	CHECK(strstr(out, "\"Request\"") != NULL);
	CHECK(strstr(out, "\"UART_CR\"") != NULL);
	CHECK(strstr(out, "\"GenLink<Node>\"") != NULL);
	CHECK(strstr(out, "\"req\"") != NULL);
	CHECK(strstr(out, "\"conn\"") != NULL);
	CHECK(strstr(out, "read_request") != NULL);
	if (is_aarch64) {
		CHECK(strstr(out, "min_inst_length: 4") != NULL);
		CHECK(strstr(out, "DW_OP_reg29") != NULL);
	} else {
		CHECK(strstr(out, "min_inst_length: 1") != NULL);
		CHECK(strstr(out, "DW_OP_reg6") != NULL);
	}

	free(out);
}

static void build_and_verify_arch(enum dwarf64_arch arch)
{
	arena a = {0};
	struct dwarf64_builder b;
	dwarf64_init(&b, &a, arch, "mote 0.4.0", "/workspace/app", "src/server.mt");
	uint32_t f_server = 0; /* primary file */
	uint32_t f_http = dwarf64_add_file(&b, "src/http.mt");
	CHECK(f_http == 1);

	/* 1. Every Mote base type. */
	uint32_t t_void = dwarf64_type_base(&b, D64_BASE_VOID);
	uint32_t t_bool = dwarf64_type_base(&b, D64_BASE_BOOL);
	uint32_t t_u8 = dwarf64_type_base(&b, D64_BASE_U8);
	uint32_t t_u16 = dwarf64_type_base(&b, D64_BASE_U16);
	uint32_t t_u32 = dwarf64_type_base(&b, D64_BASE_U32);
	uint32_t t_u64 = dwarf64_type_base(&b, D64_BASE_U64);
	uint32_t t_usize = dwarf64_type_base(&b, D64_BASE_USIZE);
	uint32_t t_i8 = dwarf64_type_base(&b, D64_BASE_I8);
	uint32_t t_i16 = dwarf64_type_base(&b, D64_BASE_I16);
	uint32_t t_i32 = dwarf64_type_base(&b, D64_BASE_I32);
	uint32_t t_i64 = dwarf64_type_base(&b, D64_BASE_I64);
	uint32_t t_isize = dwarf64_type_base(&b, D64_BASE_ISIZE);
	uint32_t t_f32 = dwarf64_type_base(&b, D64_BASE_F32);
	uint32_t t_f64 = dwarf64_type_base(&b, D64_BASE_F64);
	(void)t_bool;
	(void)t_i8;
	(void)t_i16;
	(void)t_i64;
	(void)t_isize;
	(void)t_f32;

	/* 2. Str, growing array [u8; >..], fixed array [u8; 64], affine Fd. */
	uint32_t t_str = dwarf64_type_slice(&b, "Str", t_u8);
	uint32_t t_grow = dwarf64_type_grow_array(&b, "[u8; >..]", t_u8);
	uint32_t t_buf64 = dwarf64_type_array(&b, "[u8; 64]", t_u8, 64u);
	uint32_t t_fd = dwarf64_type_fd(&b, "Fd");
	(void)t_grow;

	/* 3. Relative links: plain typedef + generational struct { offset, gen }. */
	uint32_t t_link = dwarf64_type_link(&b, "Link<Node>", t_u16, 2u, D64_NO_TYPE, 0u);
	uint32_t t_gen_link = dwarf64_type_link(&b, "GenLink<Node>", t_u16, 2u, t_u16, 2u);
	(void)t_link;
	(void)t_gen_link;

	/* 4. Bit-field `bits(u32)` register struct. */
	static const struct dwarf64_bitfield uart_bits[] = {
		{"en", 0, 1},
		{"tx_en", 1, 1},
		{"rx_en", 2, 1},
		{"baud_div", 4, 12},
	};
	uint32_t t_uart_cr = dwarf64_type_bits(&b, "UART_CR", 4u, t_u32, uart_bits, 4u);
	(void)t_uart_cr;

	/* 5. C-like enum and union. */
	static const struct dwarf64_enumerator status_items[] = {
		{"Ok", 200},
		{"NotFound", 404},
		{"Error", 500},
	};
	uint32_t t_status = dwarf64_type_enum(&b, "Status", t_u16, 2u, status_items, 3u);

	struct dwarf64_field u_fields[2] = {
		{"as_u64", t_u64, 0},
		{"as_f64", t_f64, 0},
	};
	uint32_t t_num_union = dwarf64_type_union(&b, "NumBits", 8u, u_fields, 2u);
	(void)t_num_union;

	/* 6. Tagged-union enum (`Event` with DW_TAG_variant_part). */
	struct dwarf64_field v_read_fields[2] = {
		{"fd", t_fd, 4},
		{"n", t_usize, 8},
	};
	struct dwarf64_field v_time_fields[1] = {
		{"ms", t_u64, 8},
	};
	struct dwarf64_variant ev_variants[2] = {
		{"Read", 0, v_read_fields, 2},
		{"Timeout", 1, v_time_fields, 1},
	};
	uint32_t t_event = dwarf64_type_tagged_enum(&b, "Event", 16u, t_u8, ev_variants, 2u);
	(void)t_event;

	/* 7. Request struct & async `serve$state` struct holding `req` + `conn`. */
	struct dwarf64_field req_fields[3] = {
		{"method", t_str, 0},
		{"path", t_str, 16},
		{"status", t_status, 32},
	};
	uint32_t t_req = dwarf64_type_struct(&b, "Request", 40u, req_fields, 3u);

	struct dwarf64_field serve_locals[2] = {
		{"req", t_req, 8},
		{"conn", t_fd, 48},
	};
	uint32_t t_serve_state = dwarf64_type_async_state(&b, "serve", 56u, t_u8, serve_locals, 2u);
	uint32_t t_serve_state_ptr = dwarf64_type_ptr(&b, t_serve_state);

	/* Layout a minimal ELF64 to obtain authentic 64-bit .text virtual addresses. */
	static const uint8_t code[64] = {0};
	struct elf64_image eimg;
	memset(&eimg, 0, sizeof eimg);
	eimg.machine = (arch == D64_ARCH_X86_64) ? EM_X86_64 : EM_AARCH64;
	eimg.text = code;
	eimg.text_size = sizeof code;
	eimg.debug = 1;

	struct elf64_layout lay;
	CHECK(elf64_static_layout(&eimg, &lay) == 0);
	uint64_t fn_lo = lay.text_vaddr;
	uint64_t fn_hi = fn_lo + sizeof code;
	eimg.entry = fn_lo;

	/* 8. Abstract async subprograms `serve` and `read_request`. */
	uint32_t sub_serve_abs =
		dwarf64_add_abstract_subprogram(&b, "serve", f_server, 12, 1, t_i32);
	struct dwarf64_var abs_conn = {
		.name = "conn",
		.type_id = t_fd,
		.decl_file = f_server,
		.decl_line = 12,
		.is_param = 1,
		.abstract_var = D64_NO_VAR,
		.loc = {D64_LOC_NONE, 0, 0, 0, 0},
	};
	uint32_t abs_conn_id = dwarf64_sub_add_var(&b, sub_serve_abs, &abs_conn);
	struct dwarf64_var abs_req = {
		.name = "req",
		.type_id = t_req,
		.decl_file = f_server,
		.decl_line = 14,
		.is_param = 0,
		.abstract_var = D64_NO_VAR,
		.loc = {D64_LOC_NONE, 0, 0, 0, 0},
	};
	uint32_t abs_req_id = dwarf64_sub_add_var(&b, sub_serve_abs, &abs_req);

	uint32_t sub_read_abs =
		dwarf64_add_abstract_subprogram(&b, "read_request", f_http, 42, 1, t_void);
	struct dwarf64_var abs_buf = {
		.name = "buf",
		.type_id = t_buf64,
		.decl_file = f_http,
		.decl_line = 43,
		.is_param = 0,
		.abstract_var = D64_NO_VAR,
		.loc = {D64_LOC_NONE, 0, 0, 0, 0},
	};
	uint32_t abs_buf_id = dwarf64_sub_add_var(&b, sub_read_abs, &abs_buf);

	/* 9. Concrete poll subprogram `serve$poll` with nested inlined await chain. */
	uint32_t sub_poll = dwarf64_add_subprogram(&b, "serve$poll", f_server, 12, 1, t_i32, 1,
						   fn_lo, fn_hi);

	struct dwarf64_var p_state = {
		.name = "state",
		.type_id = t_serve_state_ptr,
		.decl_file = f_server,
		.decl_line = 12,
		.is_param = 1,
		.abstract_var = D64_NO_VAR,
		.loc = {D64_LOC_REG, (arch == D64_ARCH_X86_64) ? 5u : 0u, 0, 0, 0},
	};
	dwarf64_sub_add_var(&b, sub_poll, &p_state);

	struct dwarf64_var v_tmp = {
		.name = "tmp",
		.type_id = t_u64,
		.decl_file = f_server,
		.decl_line = 13,
		.is_param = 0,
		.abstract_var = D64_NO_VAR,
		.loc = {D64_LOC_FBREG, 0, -16, 0, 0},
	};
	dwarf64_sub_add_var(&b, sub_poll, &v_tmp);

	/* Outer inlined await frame: `serve` inside `serve$poll`. */
	uint32_t inl_serve = dwarf64_add_inlined(&b, sub_poll, D64_NO_SUB, sub_serve_abs,
						 fn_lo + 8, fn_hi - 8, f_server, 12, 1);
	struct dwarf64_var inl_conn = {
		.is_param = 1,
		.abstract_var = abs_conn_id,
		.loc = {D64_LOC_BREG, (arch == D64_ARCH_X86_64) ? 5u : 0u, 48, 0, 0},
	};
	dwarf64_inline_add_var(&b, inl_serve, &inl_conn);
	struct dwarf64_var inl_req = {
		.is_param = 0,
		.abstract_var = abs_req_id,
		.loc = {D64_LOC_BREG, (arch == D64_ARCH_X86_64) ? 5u : 0u, 8, 0, 0},
	};
	dwarf64_inline_add_var(&b, inl_serve, &inl_req);

	/* Nested inlined await frame: `read_request` awaited by `serve`. */
	uint32_t inl_read = dwarf64_add_inlined(&b, sub_poll, inl_serve, sub_read_abs, fn_lo + 16,
						fn_lo + 40, f_server, 15, 5);
	struct dwarf64_var inl_buf = {
		.is_param = 0,
		.abstract_var = abs_buf_id,
		.loc = {D64_LOC_FBREG_DEREF, 0, -24, 0, 16},
	};
	dwarf64_inline_add_var(&b, inl_read, &inl_buf);

	/* 10. 64-bit CFI rows for .debug_frame. */
	struct dwarf64_cfi_row cfi[2];
	memset(cfi, 0, sizeof cfi);
	if (arch == D64_ARCH_AARCH64) {
		cfi[0].addr = fn_lo + 4;
		cfi[0].cfa_reg = 31; /* sp */
		cfi[0].cfa_offset = 32;
		cfi[0].saved_mask = (1u << 29) | (1u << 30);
		cfi[0].at[29] = 4; /* x29 at CFA - 32 */
		cfi[0].at[30] = 3; /* x30 at CFA - 24 */

		cfi[1].addr = fn_lo + 8;
		cfi[1].cfa_reg = 29; /* x29 */
		cfi[1].cfa_offset = 32;
		cfi[1].saved_mask = cfi[0].saved_mask;
		cfi[1].at[29] = 4;
		cfi[1].at[30] = 3;
	} else {
		cfi[0].addr = fn_lo + 1;
		cfi[0].cfa_reg = 7; /* rsp */
		cfi[0].cfa_offset = 16;
		cfi[0].saved_mask = (1u << 16) | (1u << 6);
		cfi[0].at[16] = 1; /* rip at CFA - 8 */
		cfi[0].at[6] = 2;  /* rbp at CFA - 16 */

		cfi[1].addr = fn_lo + 4;
		cfi[1].cfa_reg = 6; /* rbp */
		cfi[1].cfa_offset = 16;
		cfi[1].saved_mask = cfi[0].saved_mask;
		cfi[1].at[16] = 1;
		cfi[1].at[6] = 2;
	}
	dwarf64_sub_set_cfi(&b, sub_poll, cfi, 2u);

	/* 11. 64-bit .debug_line rows spanning both files. */
	uint32_t step = (arch == D64_ARCH_X86_64) ? 1u : 4u;
	struct dwarf64_line_row lrows[6] = {
		{fn_lo + 0, step, f_server, 12, 1, 0},
		{fn_lo + step, step, f_server, 12, 1, D64_ROW_PROLOGUE_END},
		{fn_lo + 2 * step, step, f_server, 15, 5, 0},
		{fn_lo + 3 * step, step, f_http, 42, 1, 0},
		{fn_lo + 4 * step, step, f_http, 88, 9, 0},
		{fn_lo + 5 * step, (uint32_t)(sizeof code - 5 * step), f_server, 20, 1, 0},
	};
	dwarf64_add_line_rows(&b, lrows, 6u);

	/* Encode DWARF 5 sections. */
	struct dwarf64_bundle bundle;
	CHECK(dwarf64_encode(&b, &bundle) == 0);
	CHECK(bundle.nsects == 6u);
	CHECK(strcmp(bundle.sects[0].elf_name, ".debug_abbrev") == 0);
	CHECK(strcmp(bundle.sects[0].macho_name, "__debug_abbrev") == 0);
	CHECK(strcmp(bundle.sects[1].elf_name, ".debug_info") == 0);
	CHECK(strcmp(bundle.sects[2].elf_name, ".debug_str") == 0);
	CHECK(strcmp(bundle.sects[3].elf_name, ".debug_line") == 0);
	CHECK(strcmp(bundle.sects[4].elf_name, ".debug_line_str") == 0);
	CHECK(strcmp(bundle.sects[5].elf_name, ".debug_frame") == 0);

	/* Embed directly into ELF64 via elf64_extra_sect. */
	struct elf64_extra_sect extra[D64_MAX_SECTS];
	uint32_t nextra = dwarf64_fill_elf64_sects(&bundle, extra, D64_MAX_SECTS);
	CHECK(nextra == 6u);

	struct elf64_sym sym = {
		.name = "serve$poll",
		.value = fn_lo,
		.size = sizeof code,
		.bind = ELF64_STB_GLOBAL,
		.type = ELF64_STT_FUNC,
		.sect = ELF64_SECT_TEXT,
	};
	eimg.syms = &sym;
	eimg.nsyms = 1;
	eimg.extra_sects = extra;
	eimg.nextra_sects = nextra;

	struct elf64_buf ebuf;
	CHECK(elf64_write_static(&a, &eimg, &ebuf) == 0);

	/* Write ELF64 to temp file, verify with llvm-dwarfdump --verify, and unlink. */
	char tmpl[600];
	snprintf(tmpl, sizeof tmpl, "%s/mote-dwarf64-%s.XXXXXX", check_tmp(),
		 arch == D64_ARCH_X86_64 ? "x64" : "arm64");
	int fd = mkstemp(tmpl);
	CHECK(fd >= 0);
	if (fd >= 0) {
		FILE *fp = fdopen(fd, "wb");
		CHECK(fp != NULL);
		if (fp) {
			CHECK(elf64_write_fp(&ebuf, fp) == 0);
			CHECK(fclose(fp) == 0);
			verify_elf_with_dwarfdump(tmpl, arch == D64_ARCH_AARCH64);
		} else {
			close(fd);
		}
		unlink(tmpl);
	}

	arena_free(&a);
}

static void test_pretty_printer_scripts(void)
{
	static const struct dwarf64_reg_field_desc uart_fields[] = {
		{"EN", 0, 1, "rw"},
		{"TX_EN", 1, 1, "rw"},
		{"RX_EN", 2, 1, "rw"},
		{"_", 3, 1, "ro"},
		{"BAUD_DIV", 4, 12, "rw"},
	};
	static const struct dwarf64_reg_desc regs[] = {
		{"UART_CR", 0x40034030ULL, 4, uart_fields, 5},
	};
	static const struct dwarf64_pool_desc pools[] = {
		{"conns", "Conn", 0x20001000ULL, 64, 32, 8, 8},
		{"nodes", "Node", 0, 24, 128, 16, 0},
	};
	static const struct dwarf64_task_field_desc tfields[] = {
		{"req", "Request", 8},
		{"conn", "Fd", 48},
	};
	static const struct dwarf64_task_desc tasks[] = {
		{"serve", 56, tfields, 2},
	};
	struct dwarf64_script_cfg cfg = {
		.target_name = "linux-aarch64",
		.regs = regs,
		.nregs = 1,
		.pools = pools,
		.npools = 2,
		.tasks = tasks,
		.ntasks = 1,
	};

	/* 1. GDB script: strictly Python-free with all 5 commands + decoders. */
	char *gdb_buf = NULL;
	size_t gdb_len = 0;
	FILE *fp = open_memstream(&gdb_buf, &gdb_len);
	CHECK(fp != NULL);
	if (fp) {
		CHECK(dwarf64_write_debug_script(fp, &cfg, D64_DBG_GDB) == 0);
		fclose(fp);
		CHECK(gdb_len > 0);
		CHECK(strstr(gdb_buf, "define mote-reg\n") != NULL);
		CHECK(strstr(gdb_buf, "define mote-reg-UART_CR\n") != NULL);
		CHECK(strstr(gdb_buf, "BAUD_DIV") != NULL);
		CHECK(strstr(gdb_buf, "define mote-pool\n") != NULL);
		CHECK(strstr(gdb_buf, "define mote-pool-conns\n") != NULL);
		CHECK(strstr(gdb_buf, "define mote-pool-nodes\n") != NULL);
		CHECK(strstr(gdb_buf, "define mote-str\n") != NULL);
		CHECK(strstr(gdb_buf, "define mote-fd\n") != NULL);
		CHECK(strstr(gdb_buf, "define mote-task\n") != NULL);
		CHECK(strstr(gdb_buf, "define mote-task-serve\n") != NULL);
		/* Ensure zero Python anywhere in the script (comment uses "Python", check code). */
		CHECK(strstr(gdb_buf, "python\n") == NULL);
		CHECK(strstr(gdb_buf, "import gdb") == NULL);
		free(gdb_buf);
	}

	/* 2. LLDB script: command aliases, zero Python. */
	char *lldb_buf = NULL;
	size_t lldb_len = 0;
	fp = open_memstream(&lldb_buf, &lldb_len);
	CHECK(fp != NULL);
	if (fp) {
		CHECK(dwarf64_write_debug_script(fp, &cfg, D64_DBG_LLDB) == 0);
		fclose(fp);
		CHECK(lldb_len > 0);
		CHECK(strstr(lldb_buf, "command alias mote-reg ") != NULL);
		CHECK(strstr(lldb_buf, "command alias mote-reg-UART_CR ") != NULL);
		CHECK(strstr(lldb_buf, "command alias mote-reg-UART_CR-BAUD_DIV ") != NULL);
		CHECK(strstr(lldb_buf, "command alias mote-pool ") != NULL);
		CHECK(strstr(lldb_buf, "command alias mote-pool-conns ") != NULL);
		CHECK(strstr(lldb_buf, "command alias mote-str ") != NULL);
		CHECK(strstr(lldb_buf, "command alias mote-fd ") != NULL);
		CHECK(strstr(lldb_buf, "command alias mote-task ") != NULL);
		CHECK(strstr(lldb_buf, "command alias mote-task-serve ") != NULL);
		CHECK(strstr(lldb_buf, "command script") == NULL);
		CHECK(strstr(lldb_buf, "import lldb") == NULL);
		free(lldb_buf);
	}
}

int main(void)
{
	build_and_verify_arch(D64_ARCH_AARCH64);
	build_and_verify_arch(D64_ARCH_X86_64);
	test_pretty_printer_scripts();
	return CHECK_DONE();
}
