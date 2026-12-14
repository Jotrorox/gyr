/* Unit and native Apple Silicon execution tests for src/macho.c and src/sign.c. */

#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE

#include "arena.h"
#include "check.h"
#include "macho.h"
#include "sign.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <unistd.h>

#if defined(__APPLE__) && defined(__aarch64__)
#include <dlfcn.h>
#include <sys/wait.h>
#endif

/* ---- Tiny AArch64 instruction encoders for test payloads --------------------------- */

static void put32_le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static void put64_le(uint8_t *p, uint64_t v)
{
	put32_le(p, (uint32_t)v);
	put32_le(p + 4, (uint32_t)(v >> 32));
}

static uint32_t a64_adrp(uint32_t rd, uint64_t pc, uint64_t target)
{
	int64_t diff = ((int64_t)(target & ~0xfffULL) - (int64_t)(pc & ~0xfffULL)) >> 12;
	uint32_t immlo = (uint32_t)(diff & 3);
	uint32_t immhi = (uint32_t)((diff >> 2) & 0x7ffff);
	return 0x90000000u | (immlo << 29) | (immhi << 5) | (rd & 31u);
}

static uint32_t a64_add_x_imm(uint32_t rd, uint32_t rn, uint32_t imm12)
{
	return 0x91000000u | ((imm12 & 0xfffu) << 10) | ((rn & 31u) << 5) | (rd & 31u);
}

static uint32_t a64_ldr_x_uimm(uint32_t rt, uint32_t rn, uint32_t byte_off)
{
	return 0xf9400000u | (((byte_off / 8u) & 0xfffu) << 10) | ((rn & 31u) << 5) | (rt & 31u);
}

static uint32_t a64_ldr_w_uimm(uint32_t rt, uint32_t rn, uint32_t byte_off)
{
	return 0xb9400000u | (((byte_off / 4u) & 0xfffu) << 10) | ((rn & 31u) << 5) | (rt & 31u);
}

static uint32_t a64_str_w_uimm(uint32_t rt, uint32_t rn, uint32_t byte_off)
{
	return 0xb9000000u | (((byte_off / 4u) & 0xfffu) << 10) | ((rn & 31u) << 5) | (rt & 31u);
}

static uint32_t a64_movz_w(uint32_t rd, uint16_t imm16)
{
	return 0x52800000u | ((uint32_t)imm16 << 5) | (rd & 31u);
}

static uint32_t a64_add_w_reg(uint32_t rd, uint32_t rn, uint32_t rm)
{
	return 0x0b000000u | ((rm & 31u) << 16) | ((rn & 31u) << 5) | (rd & 31u);
}

static uint32_t a64_sub_w_reg(uint32_t rd, uint32_t rn, uint32_t rm)
{
	return 0x4b000000u | ((rm & 31u) << 16) | ((rn & 31u) << 5) | (rd & 31u);
}

static uint32_t a64_add_w_imm(uint32_t rd, uint32_t rn, uint32_t imm12)
{
	return 0x11000000u | ((imm12 & 0xfffu) << 10) | ((rn & 31u) << 5) | (rd & 31u);
}

static uint32_t a64_blr(uint32_t rn)
{
	return 0xd63f0000u | ((rn & 31u) << 5);
}

static uint32_t a64_br(uint32_t rn)
{
	return 0xd61f0000u | ((rn & 31u) << 5);
}

static uint32_t a64_ret(void)
{
	return 0xd65f03c0u;
}

static uint32_t a64_brk0(void)
{
	return 0xd4200000u;
}

/* ---- Native execution helpers (Apple Silicon macOS) -------------------------------- */

#if defined(__APPLE__) && defined(__aarch64__)
/* The files the native tests write go in a directory of their own under
 * $TMPDIR (else /tmp), made in main and removed at its end. */
static char tmp_dir[512];

static void tmp_path(char *buf, size_t n, const char *name)
{
	snprintf(buf, n, "%s/%s", tmp_dir, name);
}

static int run_binary_capture(const char *path, char *const argv[], char *out_buf, size_t out_cap,
			      int *exit_code_out)
{
	int fds[2];
	if (pipe(fds) != 0)
		return -1;

	pid_t pid = fork();
	if (pid < 0) {
		close(fds[0]);
		close(fds[1]);
		return -1;
	}
	if (pid == 0) {
		close(fds[0]);
		dup2(fds[1], STDOUT_FILENO);
		dup2(fds[1], STDERR_FILENO);
		close(fds[1]);
		execv(path, argv);
		_exit(127);
	}

	close(fds[1]);
	size_t used = 0;
	for (;;) {
		char tmp[256];
		ssize_t n = read(fds[0], tmp, sizeof(tmp));
		if (n <= 0)
			break;
		if (out_buf && out_cap > 1 && used < out_cap - 1) {
			size_t take = (size_t)n;
			if (take > out_cap - 1 - used)
				take = out_cap - 1 - used;
			memcpy(out_buf + used, tmp, take);
			used += take;
		}
	}
	if (out_buf && out_cap > 0)
		out_buf[used] = '\0';
	close(fds[0]);

	int status = 0;
	if (waitpid(pid, &status, 0) < 0)
		return -1;
	if (!WIFEXITED(status)) {
		*exit_code_out = -WTERMSIG(status);
		return 0;
	}
	*exit_code_out = WEXITSTATUS(status);
	return 0;
}
#endif

/* ---- Helper: build the minimal hello (write + _exit(42)) Mach-O -------------------- */

static int build_hello_image(arena *a, int no_sign, const char *ident, uint8_t **buf_out,
			     size_t *len_out, struct macho_layout *lay_out)
{
	static const uint8_t msg[] = "hello\n";
	static const struct macho_import imports[2] = {
	    { "_write", 1 },
	    { "_exit", 1 },
	};

	uint32_t insns[12];
	struct macho_input in;
	memset(&in, 0, sizeof(in));
	in.filetype = MACHO_EXECUTE;
	in.ident = ident;
	in.text_size = sizeof(insns);
	in.rodata = msg;
	in.rodata_size = 6;
	in.imports = imports;
	in.nimports = 2;
	in.no_sign = no_sign;

	char err[256] = {0};
	struct macho_layout lay;
	if (macho_layout(&in, &lay, err, sizeof(err)) != 0) {
		fprintf(stderr, "macho_layout failed: %s\n", err);
		return -1;
	}

	uint64_t pc = lay.text_vmaddr;
	uint64_t got_write = lay.got_vmaddr + 0;
	uint64_t got_exit = lay.got_vmaddr + 8;
	uint64_t msg_addr = lay.const_vmaddr;

	/* Stub-free indirect calls through __DATA,__got bound by dyld:
	 *   write(1, "hello\n", 6);
	 *   _exit(42);
	 */
	size_t k = 0;
	insns[k] = a64_adrp(16, pc + k * 4, got_write);
	k++;
	insns[k] = a64_ldr_x_uimm(16, 16, (uint32_t)(got_write & 0xfffu));
	k++;
	insns[k] = a64_movz_w(0, 1); /* fd = 1 */
	k++;
	insns[k] = a64_adrp(1, pc + k * 4, msg_addr);
	k++;
	insns[k] = a64_add_x_imm(1, 1, (uint32_t)(msg_addr & 0xfffu));
	k++;
	insns[k] = a64_movz_w(2, 6); /* len = 6 */
	k++;
	insns[k] = a64_blr(16);
	k++;
	insns[k] = a64_adrp(16, pc + k * 4, got_exit);
	k++;
	insns[k] = a64_ldr_x_uimm(16, 16, (uint32_t)(got_exit & 0xfffu));
	k++;
	insns[k] = a64_movz_w(0, 42); /* status = 42 */
	k++;
	insns[k] = a64_blr(16);
	k++;
	insns[k] = a64_brk0();
	k++;

	uint8_t text_bytes[sizeof(insns)];
	for (size_t i = 0; i < k; i++)
		put32_le(text_bytes + i * 4, insns[i]);

	in.text = text_bytes;
	struct macho_sym locals[1] = { { "_main", lay.text_vmaddr } };
	in.locals = locals;
	in.nlocals = 1;

	if (macho_write(a, &in, buf_out, len_out, lay_out, err, sizeof(err)) != 0) {
		fprintf(stderr, "macho_write failed: %s\n", err);
		return -1;
	}
	return 0;
}

/* ---- Test 1: minimal hello executable (<= 20 KB), determinism, tamper, native run -- */

static void test_hello_executable(void)
{
	arena a = {0};
	uint8_t *buf1 = NULL;
	size_t len1 = 0;
	struct macho_layout lay;

	CHECK(build_hello_image(&a, 0, "gyr_macho_test", &buf1, &len1, &lay) == 0);
	CHECK(buf1 != NULL);
	CHECK(lay.data_zerofill == 1);
	CHECK(len1 <= 20480); /* <= 20 KB target for hello on macOS */

	/* Deterministic UUID + signature: second build must match byte-for-byte. */
	uint8_t *buf2 = NULL;
	size_t len2 = 0;
	CHECK(build_hello_image(&a, 0, "gyr_macho_test", &buf2, &len2, NULL) == 0);
	CHECK(len1 == len2);
	CHECK(memcmp(buf1, buf2, len1) == 0);

	/* Self-verification of code signature. */
	char err[256] = {0};
	CHECK(macho_verify_signature(buf1, len1, NULL, err, sizeof(err)) == 0);

	/* Flip one byte in __text and confirm verifier catches the tamper. */
	uint8_t *tampered = arena_alloc(&a, len1);
	memcpy(tampered, buf1, len1);
	tampered[lay.text_fileoff] ^= 0x01u;
	CHECK(macho_verify_signature(tampered, len1, NULL, err, sizeof(err)) != 0);

#if defined(__APPLE__) && defined(__aarch64__)
	char path[600];
	tmp_path(path, sizeof path, "gyr_macho_test");
	CHECK(macho_write_file(path, buf1, len1, 1, err, sizeof(err)) == 0);

	/* 1. Execute natively on Apple Silicon macOS. */
	char out[4096];
	int rc = -999;
	char *run_argv[2] = { path, NULL };
	CHECK(run_binary_capture(path, run_argv, out, sizeof(out), &rc) == 0);
	CHECK(rc == 42);
	CHECK(strcmp(out, "hello\n") == 0);

	/* 2. Inspect with /usr/bin/otool -l. */
	char *otool_argv[4] = { "/usr/bin/otool", "-l", path, NULL };
	rc = -999;
	CHECK(run_binary_capture("/usr/bin/otool", otool_argv, out, sizeof(out), &rc) == 0);
	CHECK(rc == 0);
	CHECK(strstr(out, "__PAGEZERO") != NULL);
	CHECK(strstr(out, "__TEXT") != NULL);
	CHECK(strstr(out, "__DATA") != NULL);
	CHECK(strstr(out, "__LINKEDIT") != NULL);
	CHECK(strstr(out, "LC_DYLD_INFO_ONLY") != NULL);
	CHECK(strstr(out, "LC_CODE_SIGNATURE") != NULL);

	/* 3. Verify with /usr/bin/codesign -dv --verbose=4 and --verify --strict. */
	char *cs_dv_argv[5] = {
	    "/usr/bin/codesign", "-dv", "--verbose=4", path, NULL,
	};
	rc = -999;
	CHECK(run_binary_capture("/usr/bin/codesign", cs_dv_argv, out, sizeof(out), &rc) == 0);
	CHECK(rc == 0);
	CHECK(strstr(out, "Identifier=gyr_macho_test") != NULL);
	CHECK(strstr(out, "Signature=adhoc") != NULL);

	char *cs_ver_argv[5] = {
	    "/usr/bin/codesign", "--verify", "--strict", path, NULL,
	};
	rc = -999;
	CHECK(run_binary_capture("/usr/bin/codesign", cs_ver_argv, out, sizeof(out), &rc) == 0);
	CHECK(rc == 0);

	unlink(path);
#endif

	arena_free(&a);
}

/* ---- Test 2: executable with initialized __data, __bss, and internal pointer rebase */

static void test_data_and_rebase_executable(void)
{
	arena a = {0};
	static const uint8_t msg[] = "rebase!\n";
	static const struct macho_import imports[2] = {
	    { "_write", 1 },
	    { "_exit", 1 },
	};

	uint32_t insns[16];
	uint8_t data_bytes[16]; /* [0..7] = ptr to msg (rebased), [8..11] = exit base 76 */
	memset(data_bytes, 0, sizeof(data_bytes));

	struct macho_input in;
	memset(&in, 0, sizeof(in));
	in.filetype = MACHO_EXECUTE;
	in.ident = "gyr_rebase_test";
	in.text_size = sizeof(insns);
	in.rodata = msg;
	in.rodata_size = 8;
	in.data = data_bytes;
	in.data_size = sizeof(data_bytes);
	in.bss_size = 16;
	in.imports = imports;
	in.nimports = 2;

	char err[256] = {0};
	struct macho_layout lay;
	CHECK(macho_layout(&in, &lay, err, sizeof(err)) == 0);
	CHECK(lay.has_data_seg == 1);
	CHECK(lay.data_zerofill == 0);

	/* Store unslid vmaddr of msg at __data[0..7], and 76 at __data[8..11]. */
	put64_le(data_bytes + 0, lay.const_vmaddr);
	put32_le(data_bytes + 8, 76u);

	uint64_t rebase_offsets[1] = { lay.data_vmaddr - lay.data_seg_vmaddr };
	in.rebases = rebase_offsets;
	in.nrebases = 1;

	uint64_t pc = lay.text_vmaddr;
	size_t k = 0;
	/* x1 = *(uint64_t *)lay.data_vmaddr (dyld slid pointer to "rebase!\n") */
	insns[k] = a64_adrp(1, pc + k * 4, lay.data_vmaddr);
	k++;
	insns[k] = a64_ldr_x_uimm(1, 1, (uint32_t)(lay.data_vmaddr & 0xfffu));
	k++;
	insns[k] = a64_movz_w(0, 1);
	k++;
	insns[k] = a64_movz_w(2, 8);
	k++;
	insns[k] = a64_adrp(16, pc + k * 4, lay.got_vmaddr);
	k++;
	insns[k] = a64_ldr_x_uimm(16, 16, (uint32_t)(lay.got_vmaddr & 0xfffu));
	k++;
	insns[k] = a64_blr(16);
	k++;
	/* Touch __bss: w9 = *(uint32_t *)bss + 1; store back; status = data[8] + w9 = 77 */
	insns[k] = a64_adrp(10, pc + k * 4, lay.bss_vmaddr);
	k++;
	insns[k] = a64_ldr_w_uimm(9, 10, (uint32_t)(lay.bss_vmaddr & 0xfffu));
	k++;
	insns[k] = a64_add_w_imm(9, 9, 1);
	k++;
	insns[k] = a64_str_w_uimm(9, 10, (uint32_t)(lay.bss_vmaddr & 0xfffu));
	k++;
	insns[k] = a64_adrp(11, pc + k * 4, lay.data_vmaddr + 8);
	k++;
	insns[k] = a64_ldr_w_uimm(0, 11, (uint32_t)((lay.data_vmaddr + 8) & 0xfffu));
	k++;
	insns[k] = a64_add_w_reg(0, 0, 9);
	k++;
	insns[k] = a64_adrp(16, pc + k * 4, lay.got_vmaddr + 8);
	k++;
	insns[k] = a64_ldr_x_uimm(16, 16, (uint32_t)((lay.got_vmaddr + 8) & 0xfffu));
	k++;
	/* wait: need blr x16, let's check array bounds: we wrote 16 insns above! Use br x16! */
	/* Replace last instruction? No, we need 17 insns OR use br x16 after ldr!
	 * Actually let's check: insns has 16 entries, k==16 here, so let's make insns[17]! */
	(void)k;

	uint32_t insns17[17];
	memcpy(insns17, insns, sizeof(insns));
	insns17[16] = a64_br(16); /* tail-call _exit(77) */

	in.text_size = sizeof(insns17);
	/* Recompute layout with exact 17-instruction size (still fits in same 16 KB page). */
	CHECK(macho_layout(&in, &lay, err, sizeof(err)) == 0);
	/* Verify addresses did not shift (text_fileoff is unchanged; const_fileoff shifted by 16). */
	put64_le(data_bytes + 0, lay.const_vmaddr);
	/* Re-patch instructions with final layout. */
	pc = lay.text_vmaddr;
	k = 0;
	insns17[k] = a64_adrp(1, pc + k * 4, lay.data_vmaddr);
	k++;
	insns17[k] = a64_ldr_x_uimm(1, 1, (uint32_t)(lay.data_vmaddr & 0xfffu));
	k++;
	insns17[k] = a64_movz_w(0, 1);
	k++;
	insns17[k] = a64_movz_w(2, 8);
	k++;
	insns17[k] = a64_adrp(16, pc + k * 4, lay.got_vmaddr);
	k++;
	insns17[k] = a64_ldr_x_uimm(16, 16, (uint32_t)(lay.got_vmaddr & 0xfffu));
	k++;
	insns17[k] = a64_blr(16);
	k++;
	insns17[k] = a64_adrp(10, pc + k * 4, lay.bss_vmaddr);
	k++;
	insns17[k] = a64_ldr_w_uimm(9, 10, (uint32_t)(lay.bss_vmaddr & 0xfffu));
	k++;
	insns17[k] = a64_add_w_imm(9, 9, 1);
	k++;
	insns17[k] = a64_str_w_uimm(9, 10, (uint32_t)(lay.bss_vmaddr & 0xfffu));
	k++;
	insns17[k] = a64_adrp(11, pc + k * 4, lay.data_vmaddr + 8);
	k++;
	insns17[k] = a64_ldr_w_uimm(0, 11, (uint32_t)((lay.data_vmaddr + 8) & 0xfffu));
	k++;
	insns17[k] = a64_add_w_reg(0, 0, 9);
	k++;
	insns17[k] = a64_adrp(16, pc + k * 4, lay.got_vmaddr + 8);
	k++;
	insns17[k] = a64_ldr_x_uimm(16, 16, (uint32_t)((lay.got_vmaddr + 8) & 0xfffu));
	k++;
	insns17[k] = a64_br(16);
	k++;

	uint8_t text_bytes[sizeof(insns17)];
	for (size_t i = 0; i < k; i++)
		put32_le(text_bytes + i * 4, insns17[i]);
	in.text = text_bytes;

	uint8_t *buf = NULL;
	size_t len = 0;
	CHECK(macho_write(&a, &in, &buf, &len, NULL, err, sizeof(err)) == 0);
	CHECK(macho_verify_signature(buf, len, NULL, err, sizeof(err)) == 0);

#if defined(__APPLE__) && defined(__aarch64__)
	char path[600];
	tmp_path(path, sizeof path, "gyr_rebase_test");
	CHECK(macho_write_file(path, buf, len, 1, err, sizeof(err)) == 0);

	char out[1024];
	int rc = -999;
	char *argv[2] = { path, NULL };
	CHECK(run_binary_capture(path, argv, out, sizeof(out), &rc) == 0);
	CHECK(rc == 77);
	CHECK(strcmp(out, "rebase!\n") == 0);

	unlink(path);
#endif

	arena_free(&a);
}

/* ---- Test 3: minimal MH_DYLIB exporting _gyr_add(a, b) -> a + b ------------------- */

static void test_dylib_add(void)
{
	arena a = {0};
	uint8_t text_bytes[8];
	put32_le(text_bytes + 0, a64_add_w_reg(0, 0, 1)); /* add w0, w0, w1 */
	put32_le(text_bytes + 4, a64_ret());              /* ret */

	struct macho_input in;
	memset(&in, 0, sizeof(in));
	in.filetype = MACHO_DYLIB;
	in.ident = "libgyr_add_test.dylib";
	in.install_name = "/tmp/libgyr_add_test.dylib";
	in.text = text_bytes;
	in.text_size = sizeof(text_bytes);

	char err[256] = {0};
	struct macho_layout lay;
	CHECK(macho_layout(&in, &lay, err, sizeof(err)) == 0);
	CHECK(lay.has_data_seg == 0);
	CHECK(lay.text_seg_vmaddr == 0);

	struct macho_export exports[1] = {
	    { "_gyr_add", lay.text_vmaddr },
	};
	in.exports = exports;
	in.nexports = 1;

	uint8_t *buf = NULL;
	size_t len = 0;
	CHECK(macho_write(&a, &in, &buf, &len, NULL, err, sizeof(err)) == 0);
	CHECK(len <= 20480);
	CHECK(macho_verify_signature(buf, len, NULL, err, sizeof(err)) == 0);

#if defined(__APPLE__) && defined(__aarch64__)
	char path[600];
	tmp_path(path, sizeof path, "libgyr_add_test.dylib");
	CHECK(macho_write_file(path, buf, len, 1, err, sizeof(err)) == 0);

	char out[1024];
	int rc = -999;
	char *cs_argv[5] = {
	    "/usr/bin/codesign", "--verify", "--strict", path, NULL,
	};
	CHECK(run_binary_capture("/usr/bin/codesign", cs_argv, out, sizeof(out), &rc) == 0);
	CHECK(rc == 0);

	void *h = dlopen(path, RTLD_NOW);
	CHECK(h != NULL);
	if (h) {
		void *sym = dlsym(h, "gyr_add");
		CHECK(sym != NULL);
		if (sym) {
			int (*fn)(int, int) = NULL;
			memcpy(&fn, &sym, sizeof(fn));
			CHECK(fn(19, 23) == 42);
			CHECK(fn(-10, 52) == 42);
		}
		dlclose(h);
	}
	unlink(path);
#endif

	arena_free(&a);
}

/* ---- Test 4: MH_DYLIB with prefix-sharing export trie, __data, and __got import ---- */

static void test_dylib_trie_and_imports(void)
{
	arena a = {0};
	static const struct macho_import imports[1] = {
	    { "_getpid", 1 },
	};
	uint8_t data_bytes[8];
	put32_le(data_bytes + 0, 10u); /* initial bias = 10 */
	put32_le(data_bytes + 4, 0u);

	/* 6 small functions:
	 *   0: _gyr          -> return 100              (2 insns = 8 B, off 0)
	 *   1: _gyr_add      -> return a + b            (2 insns = 8 B, off 8)
	 *   2: _gyr_sub      -> return a - b            (2 insns = 8 B, off 16)
	 *   3: _gyr_add_bias -> return a + bias         (4 insns = 16 B, off 24)
	 *   4: _gyr_set_bias -> bias = a; return        (3 insns = 12 B, off 40)
	 *   5: _gyr_pid      -> tail-call getpid()      (3 insns = 12 B, off 52)
	 * Total = 16 insns = 64 bytes.
	 */
	uint32_t insns[16];
	struct macho_input in;
	memset(&in, 0, sizeof(in));
	in.filetype = MACHO_DYLIB;
	in.ident = "libgyr_multi_test.dylib";
	in.install_name = "/tmp/libgyr_multi_test.dylib";
	in.text_size = sizeof(insns);
	in.data = data_bytes;
	in.data_size = sizeof(data_bytes);
	in.imports = imports;
	in.nimports = 1;

	char err[256] = {0};
	struct macho_layout lay;
	CHECK(macho_layout(&in, &lay, err, sizeof(err)) == 0);
	CHECK(lay.data_seg_index == 1);

	uint64_t pc = lay.text_vmaddr;
	/* _gyr (off 0) */
	insns[0] = a64_movz_w(0, 100);
	insns[1] = a64_ret();
	/* _gyr_add (off 8) */
	insns[2] = a64_add_w_reg(0, 0, 1);
	insns[3] = a64_ret();
	/* _gyr_sub (off 16) */
	insns[4] = a64_sub_w_reg(0, 0, 1);
	insns[5] = a64_ret();
	/* _gyr_add_bias (off 24) */
	insns[6] = a64_adrp(9, pc + 24, lay.data_vmaddr);
	insns[7] = a64_ldr_w_uimm(9, 9, (uint32_t)(lay.data_vmaddr & 0xfffu));
	insns[8] = a64_add_w_reg(0, 0, 9);
	insns[9] = a64_ret();
	/* _gyr_set_bias (off 40) */
	insns[10] = a64_adrp(9, pc + 40, lay.data_vmaddr);
	insns[11] = a64_str_w_uimm(0, 9, (uint32_t)(lay.data_vmaddr & 0xfffu));
	insns[12] = a64_ret();
	/* _gyr_pid (off 52) */
	insns[13] = a64_adrp(16, pc + 52, lay.got_vmaddr);
	insns[14] = a64_ldr_x_uimm(16, 16, (uint32_t)(lay.got_vmaddr & 0xfffu));
	insns[15] = a64_br(16);

	uint8_t text_bytes[sizeof(insns)];
	for (size_t i = 0; i < 16; i++)
		put32_le(text_bytes + i * 4, insns[i]);
	in.text = text_bytes;

	/* Deliberately insert longer prefix-sharing names BEFORE shorter prefix "_gyr". */
	struct macho_export exports[6] = {
	    { "_gyr_add_bias", pc + 24 },
	    { "_gyr_sub", pc + 16 },
	    { "_gyr_add", pc + 8 },
	    { "_gyr", pc + 0 },
	    { "_gyr_set_bias", pc + 40 },
	    { "_gyr_pid", pc + 52 },
	};
	in.exports = exports;
	in.nexports = 6;

	uint8_t *buf = NULL;
	size_t len = 0;
	CHECK(macho_write(&a, &in, &buf, &len, NULL, err, sizeof(err)) == 0);
	CHECK(macho_verify_signature(buf, len, NULL, err, sizeof(err)) == 0);

#if defined(__APPLE__) && defined(__aarch64__)
	char path[600];
	tmp_path(path, sizeof path, "libgyr_multi_test.dylib");
	CHECK(macho_write_file(path, buf, len, 1, err, sizeof(err)) == 0);

	void *h = dlopen(path, RTLD_NOW);
	CHECK(h != NULL);
	if (h) {
		int (*fn_gyr)(void) = NULL;
		int (*fn_add)(int, int) = NULL;
		int (*fn_sub)(int, int) = NULL;
		int (*fn_add_bias)(int) = NULL;
		void (*fn_set_bias)(int) = NULL;
		int (*fn_pid)(void) = NULL;

		void *s0 = dlsym(h, "gyr");
		void *s1 = dlsym(h, "gyr_add");
		void *s2 = dlsym(h, "gyr_sub");
		void *s3 = dlsym(h, "gyr_add_bias");
		void *s4 = dlsym(h, "gyr_set_bias");
		void *s5 = dlsym(h, "gyr_pid");
		CHECK(s0 && s1 && s2 && s3 && s4 && s5);
		if (s0 && s1 && s2 && s3 && s4 && s5) {
			memcpy(&fn_gyr, &s0, sizeof(fn_gyr));
			memcpy(&fn_add, &s1, sizeof(fn_add));
			memcpy(&fn_sub, &s2, sizeof(fn_sub));
			memcpy(&fn_add_bias, &s3, sizeof(fn_add_bias));
			memcpy(&fn_set_bias, &s4, sizeof(fn_set_bias));
			memcpy(&fn_pid, &s5, sizeof(fn_pid));

			CHECK(fn_gyr() == 100);
			CHECK(fn_add(19, 23) == 42);
			CHECK(fn_sub(50, 8) == 42);
			CHECK(fn_add_bias(32) == 42);
			fn_set_bias(5);
			CHECK(fn_add_bias(37) == 42);
			CHECK(fn_pid() == (int)getpid());
		}
		dlclose(h);
	}
	unlink(path);
#endif

	arena_free(&a);
}

/* ---- Test 5: signing unsigned Mach-O via macho_sign_buf & re-signing via sign_file - */

static void test_sign_buf_and_file(void)
{
	arena a = {0};
	uint8_t *unsigned_buf = NULL;
	size_t unsigned_len = 0;
	char err[256] = {0};

	/* Build without LC_CODE_SIGNATURE (no_sign = 1). */
	CHECK(build_hello_image(&a, 1, "unsigned_id", &unsigned_buf, &unsigned_len, NULL) == 0);
	CHECK(macho_verify_signature(unsigned_buf, unsigned_len, NULL, err, sizeof(err)) != 0);

	/* Append LC_CODE_SIGNATURE and sign in memory. */
	uint8_t *signed_buf = NULL;
	size_t signed_len = 0;
	CHECK(macho_sign_buf(&a, unsigned_buf, unsigned_len, "signed_later", &signed_buf,
			     &signed_len, err, sizeof(err)) == 0);
	CHECK(signed_len <= 20480);
	CHECK(macho_verify_signature(signed_buf, signed_len, NULL, err, sizeof(err)) == 0);

#if defined(__APPLE__) && defined(__aarch64__)
	char path[600];
	tmp_path(path, sizeof path, "gyr_resign_test");
	CHECK(macho_write_file(path, signed_buf, signed_len, 1, err, sizeof(err)) == 0);

	/* Re-sign on disk with a new identifier using macho_sign_file(). */
	CHECK(macho_sign_file(path, "resigned_id", err, sizeof(err)) == 0);

	char out[2048];
	int rc = -999;
	char *cs_dv_argv[5] = {
	    "/usr/bin/codesign", "-dv", "--verbose=4", path, NULL,
	};
	CHECK(run_binary_capture("/usr/bin/codesign", cs_dv_argv, out, sizeof(out), &rc) == 0);
	CHECK(rc == 0);
	CHECK(strstr(out, "Identifier=resigned_id") != NULL);
	CHECK(strstr(out, "Signature=adhoc") != NULL);

	char *cs_ver_argv[5] = {
	    "/usr/bin/codesign", "--verify", "--strict", path, NULL,
	};
	rc = -999;
	CHECK(run_binary_capture("/usr/bin/codesign", cs_ver_argv, out, sizeof(out), &rc) == 0);
	CHECK(rc == 0);

	/* Execute the re-signed binary natively. */
	char *run_argv[2] = { path, NULL };
	rc = -999;
	CHECK(run_binary_capture(path, run_argv, out, sizeof(out), &rc) == 0);
	CHECK(rc == 42);
	CHECK(strcmp(out, "hello\n") == 0);

	unlink(path);
#endif

	arena_free(&a);
}

/* ---- Test 6: what macho_layout, macho_write and macho_write_file refuse -------------- */

/* macho_write refuses in with a message that contains want */
static void write_refuses(arena *a, const struct macho_input *in, const char *want)
{
	char err[256] = {0};
	uint8_t *buf = NULL;
	size_t len = 0;
	int rc = macho_write(a, in, &buf, &len, NULL, err, sizeof err);
	if (rc == 0 || !strstr(err, want))
		fprintf(stderr, "test_macho: macho_write gave %d '%s', not '%s'\n", rc, err, want);
	CHECK(rc != 0 && strstr(err, want));
}

static void test_refusals(void)
{
	arena a = {0};
	static const uint8_t text[8] = {0};
	static const uint8_t data[16] = {0};
	static const char *const no_path[1] = {""};
	static const struct macho_import nameless[1] = {{"", 1}};
	static const struct macho_import far[1] = {{"_f", 9}};
	static const struct macho_import flat[2] = {{"_f", MACHO_ORDINAL_FLAT}, {"_g", 2}};
	static const char *const two[2] = {"/usr/lib/libSystem.B.dylib", "/usr/lib/libz.dylib"};
	static const struct macho_export unnamed[1] = {{"", 0x100000000ull}};
	static const struct macho_export low[1] = {{"_low", 0x10}};
	static const struct macho_export twice[2] = {{"_f", 0x100000000ull}, {"_f", 0x100000004ull}};
	static const uint64_t far_rebase[1] = {1u << 20};
	static const struct macho_sym locals[2] = {{"", 0}, {"_local", 0x100000000ull}};
	char err[256] = {0};
	struct macho_layout lay;
	uint8_t *buf = NULL;
	size_t len = 0;

	struct macho_input ok;
	memset(&ok, 0, sizeof ok);
	ok.filetype = MACHO_EXECUTE;
	ok.text = text;
	ok.text_size = sizeof text;

	CHECK(macho_layout(NULL, &lay, err, sizeof err) != 0 && strstr(err, "NULL argument"));
	CHECK(macho_write(NULL, &ok, &buf, &len, NULL, err, sizeof err) != 0 &&
	      strstr(err, "NULL argument"));
	struct macho_input in = ok;
	in.filetype = 7;
	write_refuses(&a, &in, "unsupported Mach-O filetype");
	in = ok;
	in.text_size = 0;
	write_refuses(&a, &in, "cannot be empty");
	in = ok;
	in.entry_offset = sizeof text;
	write_refuses(&a, &in, "entry_offset");
	in = ok;
	in.ndylibs = 1;
	write_refuses(&a, &in, "NULL dylibs array");
	in = ok;
	in.dylibs = no_path;
	in.ndylibs = 1;
	write_refuses(&a, &in, "empty dylib path");
	in = ok;
	in.text = NULL;
	write_refuses(&a, &in, "NULL __text");
	in = ok;
	in.rodata_size = 4;
	write_refuses(&a, &in, "NULL __const");
	in = ok;
	in.data_size = 4;
	write_refuses(&a, &in, "NULL __data");
	in = ok;
	in.nimports = 1;
	write_refuses(&a, &in, "NULL imports array");
	in = ok;
	in.imports = nameless;
	in.nimports = 1;
	write_refuses(&a, &in, "empty import symbol name");
	in = ok;
	in.imports = far;
	in.nimports = 1;
	write_refuses(&a, &in, "exceeds ndylibs");
	in = ok;
	in.nexports = 1;
	write_refuses(&a, &in, "NULL exports array");
	in = ok;
	in.exports = unnamed;
	in.nexports = 1;
	write_refuses(&a, &in, "empty export symbol name");
	in = ok;
	in.exports = low;
	in.nexports = 1;
	write_refuses(&a, &in, "below __TEXT base");
	in = ok;
	in.exports = twice;
	in.nexports = 2;
	write_refuses(&a, &in, "duplicate exported symbol");
	in = ok;
	in.nrebases = 1;
	write_refuses(&a, &in, "NULL rebases array");
	in = ok;
	in.rebases = far_rebase;
	in.nrebases = 1;
	write_refuses(&a, &in, "initialized __DATA");
	in.data = data;
	in.data_size = sizeof data;
	write_refuses(&a, &in, "outside __DATA");
	in = ok;
	in.nlocals = 1;
	write_refuses(&a, &in, "NULL locals array");

	/* what is not refused: a flat import and one from a second library
	 * (the ordinal changes twice), and a nameless local (skipped) */
	in = ok;
	in.imports = flat;
	in.nimports = 2;
	in.dylibs = two;
	in.ndylibs = 2;
	in.locals = locals;
	in.nlocals = 2;
	CHECK(macho_write(&a, &in, &buf, &len, NULL, err, sizeof err) == 0);
	CHECK(macho_verify_signature(buf, len, NULL, err, sizeof err) == 0);

	CHECK(macho_write_file(NULL, buf, len, 1, err, sizeof err) != 0 &&
	      strstr(err, "invalid arguments"));
	CHECK(macho_write_file("x", buf, 0, 1, err, sizeof err) != 0);
	char path[600];
	snprintf(path, sizeof path, "%s/no-such-dir-%ld/image", check_tmp(), (long)getpid());
	CHECK(macho_write_file(path, buf, len, 1, err, sizeof err) != 0 && strstr(err, "cannot create"));
#if !defined(_WIN32)
	/* a target that is no regular file is written as it is */
	CHECK(macho_write_file("/dev/null", buf, len, 0, err, sizeof err) == 0);
#endif
	arena_free(&a);
}

int main(void)
{
#if defined(__APPLE__) && defined(__aarch64__)
	const char *tmp = getenv("TMPDIR");
	if (!tmp || !*tmp)
		tmp = "/tmp";
	size_t tl = strlen(tmp);
	while (tl > 1 && tmp[tl - 1] == '/')
		tl--;
	snprintf(tmp_dir, sizeof tmp_dir, "%.*s/gyr-macho.XXXXXX", (int)tl, tmp);
	if (!mkdtemp(tmp_dir)) {
		fprintf(stderr, "test_macho: mkdtemp %s failed\n", tmp_dir);
		return 1;
	}
#else
	printf("test_macho: not an Apple Silicon Mac: the native runs, otool and codesign skipped\n");
#endif
	test_hello_executable();
	test_data_and_rebase_executable();
	test_dylib_add();
	test_dylib_trie_and_imports();
	test_sign_buf_and_file();
	test_refusals();
#if defined(__APPLE__) && defined(__aarch64__)
	rmdir(tmp_dir);
#endif
	return CHECK_DONE();
}
