/* The ad hoc signature of src/sign.c against a committed fixture
 * (docs/host.md §11, Phase 4 task 82).
 *
 * A fixed Mach-O (made here by macho_write: write(1, "signed\n", 7),
 * _exit(42), and 9000 bytes of constants, so that the signature hashes
 * several pages) is signed with the identifier mote-sign-fixture, and its
 * superblob is compared byte for byte with test/sign/adhoc.txt. The
 * fixture also records what codesign -dv --verbose=4 and codesign -d -r-
 * said of the same image on a Mac when test/sign/fixture.sh made it; this
 * test checks the superblob against those lines on any machine: the
 * identifier, the CodeDirectory's version, size, flags, hash count, page
 * size and executable segment, its SHA-256 (CandidateCDHashFull) and the
 * CDHash, codesign's first 20 bytes of it, in the designated requirement
 * too.
 *
 *   test_sign FIXTURE        the checks above, and the signature verified,
 *                            re-signed, tampered with
 *   test_sign --image PATH   the fixed image, for fixture.sh's codesign
 *   test_sign --hex          the superblob as the fixture's hex lines */

#include "a64_enc.h"
#include "arena.h"
#include "check.h"
#include "macho.h"
#include "sha256.h"
#include "sign.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IDENT "mote-sign-fixture"
#define SIG_MAX 8192

static uint32_t get32_be(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static uint64_t get64_be(const uint8_t *p)
{
	return (uint64_t)get32_be(p) << 32 | get32_be(p + 4);
}

static uint32_t get32_le(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* The fixed image, in a. 0, or -1. */
static int fixed_image(arena *a, const char *ident, uint8_t **out, size_t *len)
{
	static const struct macho_import imports[2] = {{"_write", 1}, {"_exit", 1}};
	static uint8_t rodata[7 + 9000];
	memcpy(rodata, "signed\n", 7);
	for (size_t i = 7; i < sizeof rodata; i++)
		rodata[i] = (uint8_t)(i * 7u + (i >> 8));

	struct macho_input in;
	memset(&in, 0, sizeof in);
	in.filetype = MACHO_EXECUTE;
	in.ident = ident;
	in.rodata = rodata;
	in.rodata_size = sizeof rodata;
	in.imports = imports;
	in.nimports = 2;
	uint32_t text[13];
	in.text_size = sizeof text;

	char err[256];
	struct macho_layout lay;
	if (macho_layout(&in, &lay, err, sizeof err) != 0) {
		fprintf(stderr, "test_sign: macho_layout: %s\n", err);
		return -1;
	}
	/* stub-free calls through the bound pointers of __DATA (docs/host.md) */
	uint64_t pc = lay.text_vmaddr, got = lay.got_vmaddr, msg = lay.const_vmaddr;
#define PAGE(x) ((int64_t)((x) & ~0xfffULL))
	text[0] = a64_adrp(A64_X16, PAGE(got) - PAGE(pc));
	text[1] = a64_ldr_uimm(1, A64_X16, A64_X16, (uint32_t)(got & 0xfff));
	text[2] = a64_adrp(A64_X1, PAGE(msg) - PAGE(pc + 8));
	text[3] = a64_add_imm(1, A64_X1, A64_X1, (uint32_t)(msg & 0xfff), 0);
	text[4] = a64_movz(0, A64_W0, 1, 0);
	text[5] = a64_movz(0, A64_W2, 7, 0);
	text[6] = a64_blr(A64_X16);                 /* write(1, "signed\n", 7) */
	text[7] = a64_adrp(A64_X16, PAGE(got + 8) - PAGE(pc + 28));
	text[8] = a64_ldr_uimm(1, A64_X16, A64_X16, (uint32_t)((got + 8) & 0xfff));
	text[9] = a64_movz(0, A64_W0, 42, 0);
	text[10] = a64_blr(A64_X16);                /* _exit(42) */
	text[11] = a64_brk(0);
	text[12] = a64_brk(1);
#undef PAGE
	uint8_t bytes[sizeof text];
	for (size_t i = 0; i < sizeof text / sizeof *text; i++) {
		bytes[4 * i] = (uint8_t)text[i];
		bytes[4 * i + 1] = (uint8_t)(text[i] >> 8);
		bytes[4 * i + 2] = (uint8_t)(text[i] >> 16);
		bytes[4 * i + 3] = (uint8_t)(text[i] >> 24);
	}
	in.text = bytes;
	in.text_size = sizeof bytes;
	if (macho_write(a, &in, out, len, NULL, err, sizeof err) != 0) {
		fprintf(stderr, "test_sign: macho_write: %s\n", err);
		return -1;
	}
	return 0;
}

/* The LC_CODE_SIGNATURE's region of a 64-bit Mach-O: 0, or -1. */
static int find_signature(const uint8_t *b, size_t n, uint32_t *off, uint32_t *size)
{
	if (n < 32 || get32_le(b) != 0xfeedfacfu)
		return -1;
	uint32_t ncmds = get32_le(b + 16);
	size_t p = 32;
	for (uint32_t i = 0; i < ncmds && p + 8 <= n; i++) {
		uint32_t cmd = get32_le(b + p), sz = get32_le(b + p + 4);
		if (cmd == 0x1du && p + 16 <= n) {
			*off = get32_le(b + p + 8);
			*size = get32_le(b + p + 12);
			return (uint64_t)*off + *size <= n ? 0 : -1;
		}
		if (sz < 8)
			return -1;
		p += sz;
	}
	return -1;
}

static int contains(const uint8_t *b, size_t n, const char *s, size_t m)
{
	for (size_t i = 0; i + m <= n; i++)
		if (!memcmp(b + i, s, m))
			return 1;
	return 0;
}

static void hexline(char *out, size_t cap, const uint8_t *p, size_t off, size_t n)
{
	size_t k = (size_t)snprintf(out, cap, "%04zx:", off);
	for (size_t i = 0; i < n && k + 4 < cap; i++)
		k += (size_t)snprintf(out + k, cap - k, " %02x", p[i]);
}

static void hex20(char *out, const uint8_t *p, size_t n)
{
	for (size_t i = 0; i < n; i++)
		snprintf(out + 2 * i, 3, "%02x", p[i]);
}

/* what the fixture's comment lines say codesign printed */
struct codesign_view {
	char ident[64];
	unsigned cd_version, cd_size, cd_flags, nhashes, nspecial;
	char cdhash[41];
	char cdhash_full[65];
	char designated[41];
	unsigned long long exec_base, exec_limit;
	unsigned exec_flags, page_size;
	int seen;
};

static void read_view(const char *line, struct codesign_view *v)
{
	const char *p;
	if (!strncmp(line, "Identifier=", 11)) {
		snprintf(v->ident, sizeof v->ident, "%.*s", (int)strcspn(line + 11, "\n"), line + 11);
		v->seen |= 1;
	} else if (sscanf(line, "CodeDirectory v=%x size=%u flags=%x(%*[^)]) hashes=%u+%u", &v->cd_version,
			  &v->cd_size, &v->cd_flags, &v->nhashes, &v->nspecial) == 5) {
		v->seen |= 2;
	} else if (sscanf(line, "CDHash=%40[0-9a-f]", v->cdhash) == 1) {
		v->seen |= 4;
	} else if (sscanf(line, "CandidateCDHashFull sha256=%64[0-9a-f]", v->cdhash_full) == 1) {
		v->seen |= 8;
	} else if ((p = strstr(line, "designated => cdhash H\"")) != NULL &&
		   sscanf(p, "designated => cdhash H\"%40[0-9a-f]\"", v->designated) == 1) {
		v->seen |= 16;
	} else if (sscanf(line, "Executable Segment base=%llu", &v->exec_base) == 1) {
		v->seen |= 32;
	} else if (sscanf(line, "Executable Segment limit=%llu", &v->exec_limit) == 1) {
		v->seen |= 64;
	} else if (sscanf(line, "Executable Segment flags=%x", &v->exec_flags) == 1) {
		v->seen |= 128;
	} else if (sscanf(line, "Page size=%u", &v->page_size) == 1) {
		v->seen |= 256;
	}
}

static int check_fixture(const char *path, const uint8_t *sig, uint32_t sig_size)
{
	FILE *f = fopen(path, "r");
	if (!f) {
		fprintf(stderr, "test_sign: cannot open %s\n", path);
		return -1;
	}
	static uint8_t want[SIG_MAX];
	size_t nwant = 0;
	struct codesign_view v;
	memset(&v, 0, sizeof v);
	char line[512];
	int bad_hex = 0;
	while (fgets(line, sizeof line, f)) {
		if (line[0] == '#') {
			const char *p = line + 1;
			while (*p == ' ')
				p++;
			read_view(p, &v);
			continue;
		}
		char *end;
		unsigned long off = strtoul(line, &end, 16);
		if (end == line || *end != ':')
			continue;
		if (off != nwant)
			bad_hex++;
		for (char *p = end + 1;;) {
			unsigned long byte = strtoul(p, &end, 16);
			if (end == p)
				break;
			if (nwant < SIG_MAX)
				want[nwant++] = (uint8_t)byte;
			p = end;
		}
	}
	fclose(f);
	CHECK(bad_hex == 0);
	if (nwant != sig_size)
		fprintf(stderr, "test_sign: the superblob has %u bytes, the fixture %zu\n", sig_size, nwant);
	CHECK(nwant == sig_size);
	for (size_t i = 0; i < nwant && i < sig_size; i++)
		if (want[i] != sig[i]) {
			fprintf(stderr, "test_sign: byte 0x%zx of the superblob is %02x, the fixture's %02x\n", i, sig[i],
				want[i]);
			CHECK(want[i] == sig[i]);
			break;
		}

	/* the superblob read as codesign read it */
	CHECK(v.seen == 511);
	CHECK(get32_be(sig) == CS_MAGIC_EMBEDDED_SIGNATURE);
	CHECK(get32_be(sig + 4) == sig_size || get32_be(sig + 4) <= sig_size);
	CHECK(get32_be(sig + 8) == 1);                   /* one blob: the CodeDirectory */
	CHECK(get32_be(sig + 12) == CS_SLOT_CODEDIRECTORY);
	uint32_t cd_off = get32_be(sig + 16);
	CHECK(cd_off + CS_CD_HEADER_SIZE <= sig_size);
	if (cd_off + CS_CD_HEADER_SIZE > sig_size)
		return 0;
	const uint8_t *cd = sig + cd_off;
	uint32_t cd_len = get32_be(cd + 4);
	CHECK(get32_be(cd) == CS_MAGIC_CODEDIRECTORY);
	CHECK(cd_off + cd_len <= sig_size);
	CHECK(get32_be(cd + 8) == v.cd_version);
	CHECK(cd_len == v.cd_size);
	CHECK(get32_be(cd + 12) == v.cd_flags);
	CHECK(get32_be(cd + 28) == v.nhashes);           /* nCodeSlots */
	CHECK(get32_be(cd + 24) == v.nspecial);          /* nSpecialSlots */
	CHECK(cd[37] == CS_HASHTYPE_SHA256 && cd[36] == CS_HASHSIZE_SHA256);
	CHECK((1u << cd[39]) == v.page_size);
	CHECK(get64_be(cd + 64) == v.exec_base);
	CHECK(get64_be(cd + 72) == v.exec_limit);
	CHECK(get64_be(cd + 80) == v.exec_flags);
	uint32_t ident_off = get32_be(cd + 20);
	CHECK(ident_off < cd_len && !strcmp((const char *)cd + ident_off, v.ident));
	CHECK(!strcmp(v.ident, IDENT));
	uint8_t d[SHA256_LEN];
	char hex[2 * SHA256_LEN + 1];
	sha256(cd, cd_len, d);
	hex20(hex, d, SHA256_LEN);
	if (strcmp(hex, v.cdhash_full) != 0)
		fprintf(stderr, "test_sign: the CodeDirectory's SHA-256 is %s, codesign's %s\n", hex, v.cdhash_full);
	CHECK(!strcmp(hex, v.cdhash_full));
	hex[40] = 0;
	CHECK(!strcmp(hex, v.cdhash));
	CHECK(!strcmp(hex, v.designated));
	return 0;
}

int main(int argc, char **argv)
{
	arena a = {0};
	uint8_t *img = NULL;
	size_t len = 0;
	if (fixed_image(&a, IDENT, &img, &len) != 0)
		return 1;
	uint32_t off = 0, size = 0;
	if (find_signature(img, len, &off, &size) != 0 || size > SIG_MAX) {
		fprintf(stderr, "test_sign: the image has no LC_CODE_SIGNATURE\n");
		return 1;
	}
	const uint8_t *sig = img + off;

	if (argc == 3 && !strcmp(argv[1], "--image")) {
		char err[256];
		int rc = macho_write_file(argv[2], img, len, 1, err, sizeof err);
		if (rc != 0)
			fprintf(stderr, "test_sign: %s\n", err);
		arena_free(&a);
		return rc ? 1 : 0;
	}
	if (argc == 2 && !strcmp(argv[1], "--hex")) {
		char line[128];
		for (uint32_t i = 0; i < size; i += 16) {
			hexline(line, sizeof line, sig + i, i, size - i < 16 ? size - i : 16);
			printf("%s\n", line);
		}
		arena_free(&a);
		return 0;
	}
	if (argc != 2) {
		fprintf(stderr, "usage: test_sign FIXTURE | --image PATH | --hex\n");
		return 2;
	}

	check_fixture(argv[1], sig, size);

	/* The image verifies; the signature is a function of the image: the
	 * same image twice, and the image signed again by macho_sign_buf, give
	 * the same bytes; a changed page, or a changed identifier, does not. */
	char err[256] = {0};
	CHECK(macho_verify_signature(img, len, NULL, err, sizeof err) == 0);
	uint8_t *img2 = NULL, *again = NULL, *renamed = NULL;
	size_t len2 = 0, again_len = 0, renamed_len = 0;
	CHECK(fixed_image(&a, IDENT, &img2, &len2) == 0);
	CHECK(len2 == len && memcmp(img, img2, len) == 0);
	CHECK(macho_sign_buf(&a, img, len, IDENT, &again, &again_len, err, sizeof err) == 0);
	CHECK(again_len == len && memcmp(again, img, len) == 0);
	CHECK(macho_sign_buf(&a, img, len, "renamed", &renamed, &renamed_len, err, sizeof err) == 0);
	CHECK(macho_verify_signature(renamed, renamed_len, NULL, err, sizeof err) == 0);
	CHECK(contains(renamed, renamed_len, "renamed", 8));
	CHECK(!contains(renamed, renamed_len, IDENT, sizeof IDENT));
	uint8_t *tampered = arena_alloc(&a, len);
	memcpy(tampered, img, len);
	tampered[off - 1] ^= 1u;   /* the last page hashed */
	CHECK(macho_verify_signature(tampered, len, NULL, err, sizeof err) != 0);

	if (!check_failures)
		printf("sign: the superblob of %u bytes as test/sign/adhoc.txt and codesign have it\n", size);
	arena_free(&a);
	return CHECK_DONE();
}
