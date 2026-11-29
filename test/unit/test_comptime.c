/* The comptime interpreter's Phase 1 gates that a golden diff cannot
 * state on its own:
 *
 *   - the CRC-16 table built by comptime crc16.build_table(0x1021) equals
 *     a table computed here in C, byte for byte in the target layout;
 *   - an evaluation that needs N steps passes with a budget of N and
 *     aborts with a budget of N - 1, naming N - 1;
 *   - SHA-256 (what gyr.lock records) matches the FIPS 180-4 vectors,
 *     including inputs that straddle the padding boundary;
 *   - comptime_to_bytes lays out structs, capped arrays and big-endian
 *     integers as the type checker's layouts say.
 *
 * usage: test_comptime TESTDIR STDDIR   (test/comptime and std) */

#define _XOPEN_SOURCE 700

#include "comptime.h"
#include "roots.h"
#include "types.h"
#include "check.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *testdir, *stddir;

/* Loads file and runs every stage up to and including comptime. Returns
 * the number of comptime errors, or -1 if an earlier stage failed. */
static int run(struct program *p, const char *file, const struct comptime_opts *o)
{
	char path[2048];
	const char *files[1] = {path};
	snprintf(path, sizeof path, "%s/%s", testdir, file);
	if (program_load(p, files, 1, stddir) != 0 || p->parse_errors)
		return -1;
	int before = diag_error_count();
	program_resolve(p);
	if (diag_error_count() != before || types_check(p, 0, stdout) != 0 ||
	    roots_check(p, 0, stdout) != 0)
		return -1;
	return comptime_run(p, o);
}

static void done(struct program *p)
{
	types_reset();
	program_free(p);
}

static struct decl *find(struct program *p, const char *name)
{
	return symtab_get(&p->mods[0]->items, intern_cstr(&p->names, name));
}

static void test_crc_table(void)
{
	struct program p;
	struct comptime_opts o = {.no_lock = 1};
	CHECK(run(&p, "crc16.gyr", &o) == 0);
	struct decl *d = find(&p, "CRC_TABLE");
	CHECK(d && d->val);
	if (d && d->val) {
		uint8_t got[600], want[512];
		for (unsigned i = 0; i < 256; i++) {
			uint16_t crc = (uint16_t)(i << 8);
			for (int b = 0; b < 8; b++)
				crc = crc & 0x8000 ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
			want[2 * i] = (uint8_t)crc;  /* AVR: little-endian */
			want[2 * i + 1] = (uint8_t)(crc >> 8);
		}
		long n = comptime_to_bytes(d->val, d->ty, got, sizeof got);
		CHECK(n == 512);
		CHECK(n == 512 && memcmp(got, want, 512) == 0);
		CHECK(comptime_to_bytes(d->val, d->ty, got, 511) == -1);  /* too small */
	}
	struct decl *c = find(&p, "CHECK");
	CHECK(c && c->val && c->val->kind == CV_INT && c->val->u.i == 0x29B1);
	done(&p);
}

/* Runs crc16.gyr with the given budget; returns the errors and copies
 * what was printed to stderr into msg. */
static int with_budget(uint64_t budget, char *msg, size_t cap, uint64_t *steps)
{
	struct program p;
	struct comptime_opts o = {.budget = budget, .no_lock = 1};
	FILE *tmp = tmpfile();
	int saved = dup(2);
	fflush(stderr);
	dup2(fileno(tmp), 2);
	int errors = run(&p, "crc16.gyr", &o);
	fflush(stderr);
	dup2(saved, 2);
	close(saved);
	rewind(tmp);
	size_t n = fread(msg, 1, cap - 1, tmp);
	msg[n] = 0;
	fclose(tmp);
	struct decl *d = find(&p, "CRC_TABLE");
	*steps = d ? comptime_steps(d) : 0;
	done(&p);
	return errors;
}

static void test_budget_exact(void)
{
	char msg[8192], want[128];
	uint64_t need, s;
	CHECK(with_budget(0, msg, sizeof msg, &need) == 0);  /* default budget */
	CHECK(need > 1000);
	CHECK(with_budget(need, msg, sizeof msg, &s) == 0);
	CHECK(s == need);
	CHECK(with_budget(need - 1, msg, sizeof msg, &s) == 1);
	snprintf(want, sizeof want, "exceeded its budget of %llu steps", (unsigned long long)(need - 1));
	CHECK(strstr(msg, want) != NULL);
	CHECK(strstr(msg, "while evaluating constant 'CRC_TABLE'") != NULL);
}

static void hex(const uint8_t *h, char *out)
{
	for (int i = 0; i < 32; i++)
		snprintf(out + 2 * i, 3, "%02x", h[i]);
}

static void test_sha256(void)
{
	static const struct {
		const char *in;
		size_t repeat;
		const char *out;
	} v[] = {
		{"", 1, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
		{"abc", 1, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
		/* 56 bytes: the length no longer fits in the first padded block */
		{"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 1,
		 "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"},
		/* 64 bytes: exactly one block, padding in a block of its own */
		{"a", 64, "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb"},
		{"a", 1000000, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"},
	};
	for (size_t i = 0; i < sizeof v / sizeof *v; i++) {
		size_t len = strlen(v[i].in) * v[i].repeat;
		uint8_t *buf = malloc(len + 1), h[32];
		char got[65];
		for (size_t r = 0; r < v[i].repeat; r++)
			memcpy(buf + r * strlen(v[i].in), v[i].in, strlen(v[i].in));
		ct_sha256(buf, len, h);
		hex(h, got);
		CHECK(strcmp(got, v[i].out) == 0);
		free(buf);
	}
}

static void test_layout(void)
{
	struct program p;
	struct comptime_opts o = {.no_lock = 1};
	CHECK(run(&p, "values.gyr", &o) == 0);
	uint8_t b[64];
	struct decl *d = find(&p, "P");  /* Point { x: 7, y: -1 }: two i16 */
	CHECK(d && comptime_to_bytes(d->val, d->ty, b, sizeof b) == 4);
	CHECK(b[0] == 7 && b[1] == 0 && b[2] == 0xff && b[3] == 0xff);
	d = find(&p, "STACK");  /* [u8; ..4] holding [1, 2]: length prefix */
	CHECK(d && comptime_to_bytes(d->val, d->ty, b, sizeof b) == 5);
	CHECK(b[0] == 2 && b[1] == 1 && b[2] == 2);
	d = find(&p, "AREAS");  /* [u16; 3] */
	CHECK(d && comptime_to_bytes(d->val, d->ty, b, sizeof b) == 6);
	CHECK(b[2] == 48 && b[3] == 0 && b[4] == 15);
	d = find(&p, "BLINK");  /* units have no byte layout yet */
	CHECK(d && comptime_to_bytes(d->val, d->ty, b, sizeof b) == -1);
	done(&p);
}

int main(int argc, char **argv)
{
	if (argc != 3) {
		fprintf(stderr, "usage: test_comptime TESTDIR STDDIR\n");
		return 2;
	}
	testdir = argv[1];
	stddir = argv[2];
	test_sha256();
	test_crc_table();
	test_budget_exact();
	test_layout();
	return CHECK_DONE();
}
