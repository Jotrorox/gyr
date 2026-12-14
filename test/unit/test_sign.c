/* The ad hoc signature of src/sign.c against a committed fixture
 * (docs/host.md §11, Phase 4 task 82).
 *
 * A fixed Mach-O (made here by macho_write: write(1, "signed\n", 7),
 * _exit(42), and 9000 bytes of constants, so that the signature hashes
 * several pages) is signed with the identifier gyr-sign-fixture, and its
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
#include <unistd.h>

#define IDENT "gyr-sign-fixture"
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

static void put32_le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static void put32_be(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

/* The offset of load command number `nth` of kind cmd (0x19 a segment, with
 * segname its name, or NULL for any), or 0. */
static size_t find_cmd(const uint8_t *b, size_t n, uint32_t cmd, const char *segname)
{
	uint32_t ncmds = get32_le(b + 16);
	size_t p = 32;
	for (uint32_t i = 0; i < ncmds && p + 8 <= n; i++) {
		uint32_t c = get32_le(b + p), sz = get32_le(b + p + 4);
		if (c == cmd && (!segname || !strncmp((const char *)b + p + 8, segname, 16)))
			return p;
		if (sz < 8)
			return 0;
		p += sz;
	}
	return 0;
}

static uint8_t *copy_of(arena *a, const uint8_t *b, size_t n)
{
	uint8_t *c = arena_alloc(a, n);
	memcpy(c, b, n);
	return c;
}

/* The image without its LC_CODE_SIGNATURE (the command zeroed, the
 * superblob left behind as data): what an unsigned image looks like. */
static uint8_t *unsigned_copy(arena *a, const uint8_t *img, size_t len)
{
	uint8_t *c = copy_of(a, img, len);
	size_t sc = find_cmd(c, len, 0x1du, NULL);
	CHECK(sc != 0 && sc + 16 == 32 + get32_le(c + 20));   /* the last command */
	put32_le(c + 16, get32_le(c + 16) - 1);
	put32_le(c + 20, get32_le(c + 20) - 16);
	memset(c + sc, 0, 16);
	return c;
}

/* verify refuses b with a message that contains want */
static void refuses(const uint8_t *b, size_t n, const char *want)
{
	char err[256] = {0};
	int rc = macho_verify_signature(b, n, NULL, err, sizeof err);
	if (rc == 0 || !strstr(err, want))
		fprintf(stderr, "test_sign: verify gave %d '%s', not '%s'\n", rc, err, want);
	CHECK(rc != 0 && strstr(err, want));
}

/* sign refuses b with a message that contains want */
static void sign_refuses(arena *a, const uint8_t *b, size_t n, const char *want)
{
	char err[256] = {0};
	uint8_t *out = NULL;
	size_t out_len = 0;
	int rc = macho_sign_buf(a, b, n, "x", &out, &out_len, err, sizeof err);
	if (rc == 0 || !strstr(err, want))
		fprintf(stderr, "test_sign: sign gave %d '%s', not '%s'\n", rc, err, want);
	CHECK(rc != 0 && strstr(err, want));
}

/* Malformed images: each is refused with its message, by the verifier and
 * by the signer (both read the load commands the same way). */
static void check_refusals(arena *a, const uint8_t *img, size_t len, uint32_t off)
{
	uint8_t *c;
	char err[256];

	/* the load commands */
	refuses(img, 16, "too small");
	sign_refuses(a, img, 16, "too small");
	c = copy_of(a, img, len);
	c[0] ^= 1u;
	refuses(c, len, "not a 64-bit Mach-O");
	c = copy_of(a, img, len);
	put32_le(c + 20, (uint32_t)len);
	refuses(c, len, "exceed file length");
	c = copy_of(a, img, len);
	put32_le(c + 16, get32_le(c + 16) + 1);
	refuses(c, len, "truncated Mach-O load command");
	c = copy_of(a, img, len);
	put32_le(c + 32 + 4, 4);
	refuses(c, len, "invalid load command 0 size");
	size_t text = find_cmd(img, len, 0x19u, "__TEXT");
	size_t linkedit = find_cmd(img, len, 0x19u, "__LINKEDIT");
	size_t sc = find_cmd(img, len, 0x1du, NULL);
	CHECK(text && linkedit && sc);
	if (!text || !linkedit || !sc)
		return;
	c = copy_of(a, img, len);
	put32_le(c + 32 + 4, 16);   /* the first command, __PAGEZERO */
	refuses(c, len, "truncated LC_SEGMENT_64");
	c = copy_of(a, img, len);
	put32_le(c + text + 64, 1000);
	refuses(c, len, "section table overflows");
	c = copy_of(a, img, len);
	put32_le(c + sc + 4, 8);
	put32_le(c + sc + 8, get32_le(img + sc));   /* the 8 bytes left: a command of 8 */
	put32_le(c + sc + 12, 8);
	refuses(c, len, "truncated LC_CODE_SIGNATURE");

	/* what the signer needs */
	CHECK(macho_sign_buf(NULL, img, len, "x", &c, &(size_t){0}, err, sizeof err) != 0);
	CHECK(strstr(err, "invalid arguments") != NULL);
	c = copy_of(a, img, len);
	c[text + 10] = 'X';
	sign_refuses(a, c, len, "no __TEXT");
	c = copy_of(a, img, len);
	c[linkedit + 10] = 'X';
	sign_refuses(a, c, len, "no __LINKEDIT");
	c = copy_of(a, img, len);
	put32_le(c + sc + 8, 0);
	sign_refuses(a, c, len, "out of range");
	/* an unsigned image is signed where its commands end, if there is room */
	uint8_t *bare = unsigned_copy(a, img, len);
	refuses(bare, len, "no LC_CODE_SIGNATURE");
	uint8_t *resigned = NULL;
	size_t resigned_len = 0;
	CHECK(macho_sign_buf(a, bare, len, NULL, &resigned, &resigned_len, err, sizeof err) == 0);
	CHECK(macho_verify_signature(resigned, resigned_len, NULL, err, sizeof err) == 0);
	c = copy_of(a, bare, len);
	uint32_t first_sect = get32_le(c + text + 72 + 48);   /* __text's offset */
	put32_le(c + 20, first_sect - 32 - 8);
	sign_refuses(a, c, len, "no header padding");

	/* the superblob and its CodeDirectory */
	c = copy_of(a, img, len);
	put32_le(c + sc + 12, (uint32_t)len);
	refuses(c, len, "out of bounds");
	c = copy_of(a, img, len);
	c[off] ^= 1u;
	refuses(c, len, "bad CS_SuperBlob magic");
	c = copy_of(a, img, len);
	put32_be(c + off + 4, 4);
	refuses(c, len, "corrupt CS_SuperBlob");
	c = copy_of(a, img, len);
	put32_be(c + off + 12, 5);
	refuses(c, len, "no CodeDirectory slot");
	uint32_t sb_len = get32_be(img + off + 4);
	c = copy_of(a, img, len);
	put32_be(c + off + 16, sb_len);
	refuses(c, len, "CodeDirectory offset");
	uint32_t cd = off + get32_be(img + off + 16);
	uint32_t cd_len = get32_be(img + cd + 4);
	c = copy_of(a, img, len);
	c[cd] ^= 1u;
	refuses(c, len, "bad CodeDirectory magic");
	c = copy_of(a, img, len);
	put32_be(c + cd + 4, 40);
	refuses(c, len, "exceeds SuperBlob");
	c = copy_of(a, img, len);
	c[cd + 37] = 1;   /* SHA-1 */
	refuses(c, len, "unsupported CodeDirectory hash");
	c = copy_of(a, img, len);
	c[cd + 39] = 9;
	refuses(c, len, "page shift");
	c = copy_of(a, img, len);
	put32_be(c + cd + 32, off + 1);
	refuses(c, len, "codeLimit");
	c = copy_of(a, img, len);
	put32_be(c + cd + 28, get32_be(img + cd + 28) + 1);
	refuses(c, len, "nCodeSlots");
	c = copy_of(a, img, len);
	put32_be(c + cd + 16, cd_len);
	refuses(c, len, "hash table overflows");
	c = copy_of(a, img, len);
	put32_be(c + cd + 16, 0);   /* the hashes read from the header: they pass the bound */
	put32_be(c + cd + 20, cd_len);
	refuses(c, len, "identOffset");
	c = copy_of(a, img, len);
	put32_be(c + cd + 16, 0);
	put32_be(c + cd + 20, cd_len - 1);
	c[cd + cd_len - 1] = 'x';
	refuses(c, len, "not NUL-terminated");
	c = copy_of(a, img, len);
	c[cd + 64 + 7] ^= 1u;   /* execSegBase */
	refuses(c, len, "execSeg");
}

/* macho_sign_file: the image on disk signed in place, named after its
 * file when no identifier is given, and what it refuses. */
static void check_sign_file(arena *a, const uint8_t *img, size_t len)
{
	char err[256], path[600], dump[700];
	snprintf(path, sizeof path, "%s/test_sign_%ld.bin", check_tmp(), (long)getpid());
	snprintf(dump, sizeof dump, "%s.txt", path);

	CHECK(macho_sign_file(NULL, NULL, err, sizeof err) != 0);
	CHECK(macho_sign_file("", NULL, err, sizeof err) != 0 && strstr(err, "empty path"));
	remove(path);
	CHECK(macho_sign_file(path, NULL, err, sizeof err) != 0 && strstr(err, "cannot open"));
	FILE *f = fopen(path, "wb");
	CHECK(f != NULL);
	if (!f)
		return;
	fclose(f);
	CHECK(macho_sign_file(path, NULL, err, sizeof err) != 0 && strstr(err, "empty"));
	f = fopen(path, "wb");
	fputs("not a Mach-O image, but long enough to have a header", f);
	fclose(f);
	CHECK(macho_sign_file(path, NULL, err, sizeof err) != 0 && strstr(err, "not a 64-bit"));

	uint8_t *bare = unsigned_copy(a, img, len);
	f = fopen(path, "wb");
	CHECK(f && fwrite(bare, 1, len, f) == len);
	if (f)
		fclose(f);
	CHECK(macho_sign_file(path, NULL, err, sizeof err) == 0);
	f = fopen(path, "rb");
	CHECK(f != NULL);
	if (f) {
		uint8_t *back = arena_alloc(a, len + 4096);
		size_t n = fread(back, 1, len + 4096, f);
		fclose(f);
		/* the verifier's report, as gyr sign prints it */
		FILE *out = fopen(dump, "w+");
		CHECK(out != NULL);
		if (out) {
			CHECK(macho_verify_signature(back, n, out, err, sizeof err) == 0);
			rewind(out);
			char line[256], want[700];
			snprintf(want, sizeof want, "Identifier=test_sign_%ld.bin\n", (long)getpid());
			CHECK(fgets(line, sizeof line, out) && !strcmp(line, want));
			CHECK(fgets(line, sizeof line, out) && !strncmp(line, "CodeDirectory v=20400 ", 22));
			CHECK(fgets(line, sizeof line, out) && !strncmp(line, "CodeLimit=", 10));
			CHECK(fgets(line, sizeof line, out) && strlen(line) == 7 + 40 + 1);
			CHECK(fgets(line, sizeof line, out) && !strcmp(line, "Status=OK\n"));
			fclose(out);
		}
	}
	/* signed again, with an identifier of its own */
	CHECK(macho_sign_file(path, "again", err, sizeof err) == 0);
	remove(path);
	remove(dump);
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

	check_refusals(&a, img, len, off);
	check_sign_file(&a, img, len);

	if (!check_failures)
		printf("sign: the superblob of %u bytes as test/sign/adhoc.txt and codesign have it\n", size);
	arena_free(&a);
	return CHECK_DONE();
}
