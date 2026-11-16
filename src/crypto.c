/* mote crypto: the dumps of sha256.c and rsa.c (docs/crypto.md §8).
 *
 *   mote crypto sha256 FILE...
 *   mote crypto key KEY.pem
 *   mote crypto sign --key KEY.pem [--salt HEX] [-o SIG] FILE
 *   mote crypto verify --key KEY.pem SIG FILE
 *   mote crypto block --key KEY.pem [--salt HEX] [-o OUT] FILE
 *   mote crypto dump-block FILE
 *
 * Files are read through fixed buffers: a key file has a limit
 * (CRYPTO_KEY_MAX), a file that is hashed has none. */

#include "driver.h"
#include "rsa.h"
#include "sha256.h"

#include <stdio.h>
#include <string.h>

#define CRYPTO_KEY_MAX 16384   /* bytes of a key file */

static int usage(void)
{
	fputs("usage: mote crypto sha256 FILE...\n"
	      "       mote crypto key KEY.pem\n"
	      "       mote crypto sign --key KEY.pem [--salt HEX] [-o SIG] FILE\n"
	      "       mote crypto verify --key KEY.pem SIG FILE\n"
	      "       mote crypto block --key KEY.pem [--salt HEX] [-o OUT] FILE\n"
	      "       mote crypto dump-block FILE\n", stderr);
	return EXIT_USAGE;
}

static int cannot(const char *what, const char *path)
{
	fprintf(stderr, "mote: crypto: cannot %s '%s'\n", what, path);
	return EXIT_USAGE;
}

static void hex(FILE *f, const uint8_t *b, size_t n)
{
	for (size_t i = 0; i < n; i++)
		fprintf(f, "%02x", b[i]);
}

/* A long number: 32 bytes a line, indented. */
static void hex_lines(const uint8_t *b, size_t n)
{
	for (size_t i = 0; i < n; i += 32) {
		fputs("    ", stdout);
		hex(stdout, b + i, n - i < 32 ? n - i : 32);
		putchar('\n');
	}
}

/* SHA-256 of the first `limit` bytes of f (all of it when limit < 0). */
static int hash_stream(FILE *f, long limit, uint8_t out[SHA256_LEN])
{
	struct sha256 s;
	uint8_t buf[4096];
	sha256_init(&s);
	for (;;) {
		size_t want = sizeof buf;
		if (limit >= 0 && (long)want > limit)
			want = (size_t)limit;
		if (want == 0)
			break;
		size_t got = fread(buf, 1, want, f);
		if (got == 0)
			break;
		sha256_update(&s, buf, got);
		if (limit >= 0)
			limit -= (long)got;
	}
	sha256_final(&s, out);
	return ferror(f) || limit > 0 ? -1 : 0;
}

static int hash_file(const char *path, uint8_t out[SHA256_LEN])
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return -1;
	int rc = hash_stream(f, -1, out);
	fclose(f);
	return rc;
}

/* Up to max bytes of a file; -1 when it cannot be read, -2 when it is longer. */
static long read_file(const char *path, uint8_t *buf, size_t max)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return -1;
	size_t n = fread(buf, 1, max, f);
	int more = n == max && fgetc(f) != EOF;
	int bad = ferror(f);
	fclose(f);
	return bad ? -1 : more ? -2 : (long)n;
}

/* The key of --key: private when key is not NULL, else its public half. */
static int load_key(const char *path, struct rsa_key *key, struct rsa_pub *pub)
{
	static uint8_t text[CRYPTO_KEY_MAX];
	char err[RSA_ERR];
	if (!path) {
		fputs("mote: crypto: no key: give one with --key KEY.pem\n", stderr);
		return EXIT_USAGE;
	}
	long n = read_file(path, text, sizeof text);
	if (n == -1)
		return cannot("read", path);
	if (n == -2) {
		fprintf(stderr, "mote: crypto: %s: a key file longer than CRYPTO_KEY_MAX (%d bytes)\n",
			path, CRYPTO_KEY_MAX);
		return EXIT_ERRORS;
	}
	int rc = key ? rsa_key_pem(key, (const char *)text, (size_t)n, err, sizeof err)
		     : rsa_pub_pem(pub, (const char *)text, (size_t)n, err, sizeof err);
	bn_wipe(text, sizeof text);
	if (rc < 0) {
		fprintf(stderr, "mote: crypto: %s: %s\n", path, err);
		return EXIT_ERRORS;
	}
	return EXIT_OK;
}

/* The salt of --salt (64 hex digits), or 32 bytes of /dev/urandom. */
static int get_salt(const struct opts *o, uint8_t salt[RSA_PSS_SALT])
{
	if (!o->salt) {
		if (rsa_random(salt, RSA_PSS_SALT) < 0) {
			fputs("mote: crypto: cannot read a salt from /dev/urandom\n", stderr);
			return EXIT_ERRORS;
		}
		return EXIT_OK;
	}
	size_t n = strlen(o->salt);
	int bad = n != 2 * RSA_PSS_SALT;
	for (size_t i = 0; i < n && !bad; i++) {
		char c = o->salt[i];
		int v = c >= '0' && c <= '9' ? c - '0'
			: c >= 'a' && c <= 'f' ? c - 'a' + 10
			: c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
		if (v < 0)
			bad = 1;
		else
			salt[i / 2] = (uint8_t)(i % 2 ? salt[i / 2] | v : v << 4);
	}
	if (bad) {
		fprintf(stderr, "mote: crypto: --salt takes %d bytes as %d hex digits, not '%s'\n",
			RSA_PSS_SALT, 2 * RSA_PSS_SALT, o->salt);
		return EXIT_USAGE;
	}
	return EXIT_OK;
}

static int write_file(const char *path, const uint8_t *b, size_t n)
{
	FILE *f = fopen(path, "wb");
	if (!f)
		return cannot("write", path);
	int bad = fwrite(b, 1, n, f) != n;
	bad |= fclose(f) != 0;
	return bad ? cannot("write", path) : EXIT_OK;
}

/* What Secure Boot V2 takes from a key, and the digest the eFuse holds. */
static void print_sb2_key(const struct rsa_pub *pub)
{
	uint8_t block[RSA_SB2_BLOCK], be[RSA_SB2_BYTES], dig[SHA256_LEN];
	uint32_t e, mprime;
	char err[RSA_ERR];

	memset(block, 0, sizeof block);
	if (rsa_sb2_values(pub, block + RSA_SB2_OFF_N, &e, block + RSA_SB2_OFF_RR, &mprime, err,
			   sizeof err) < 0) {
		printf("Secure Boot V2: %s\n", err);
		return;
	}
	for (int i = 0; i < 4; i++) {
		block[RSA_SB2_OFF_E + i] = (uint8_t)(e >> (8 * i));
		block[RSA_SB2_OFF_MPRIME + i] = (uint8_t)(mprime >> (8 * i));
	}
	for (int i = 0; i < RSA_SB2_BYTES; i++)
		be[i] = block[RSA_SB2_OFF_RR + RSA_SB2_BYTES - 1 - i];
	rsa_sb2_key_digest(block, dig);
	puts("Secure Boot V2:");
	puts("  R (2^6144 mod n) =");
	hex_lines(be, sizeof be);
	printf("  M' (-1/n mod 2^32) = 0x%08x\n", (unsigned)mprime);
	fputs("  key digest = ", stdout);
	hex(stdout, dig, sizeof dig);
	putchar('\n');
}

static void print_pub(const struct rsa_pub *pub)
{
	uint8_t be[RSA_MAX_BYTES];
	size_t kb = rsa_bytes(pub);
	bn_to_be(be, kb, pub->n, pub->k);
	printf("  n (%d bits) =\n", pub->bits);
	hex_lines(be, kb);
	size_t eb = (size_t)(bn_bits(pub->e, RSA_MAX_LIMBS) + 7) / 8;
	bn_to_be(be, eb, pub->e, RSA_MAX_LIMBS);
	fputs("  e = 0x", stdout);
	hex(stdout, be, eb);
	putchar('\n');
}

static int crypto_key(const struct opts *o)
{
	struct rsa_pub pub;
	if (o->ninputs != 2)
		return usage();
	int rc = load_key(o->inputs[1], NULL, &pub);
	if (rc != EXIT_OK)
		return rc;
	printf("%s: RSA public key\n", o->inputs[1]);
	print_pub(&pub);
	print_sb2_key(&pub);
	return EXIT_OK;
}

static int crypto_sign(const struct opts *o)
{
	static struct rsa_key key;
	uint8_t dig[SHA256_LEN], salt[RSA_PSS_SALT], sig[RSA_MAX_BYTES];
	char err[RSA_ERR];

	if (o->ninputs != 2)
		return usage();
	int rc = get_salt(o, salt);
	if (rc == EXIT_OK)
		rc = load_key(o->key, &key, NULL);
	if (rc != EXIT_OK)
		return rc;
	if (hash_file(o->inputs[1], dig) < 0) {
		rsa_key_wipe(&key);
		return cannot("read", o->inputs[1]);
	}
	size_t kb = rsa_bytes(&key.pub);
	int bits = key.pub.bits;
	rc = rsa_pss_sign(&key, dig, salt, sizeof salt, sig, err, sizeof err);
	rsa_key_wipe(&key);
	if (rc < 0) {
		fprintf(stderr, "mote: crypto: %s\n", err);
		return EXIT_ERRORS;
	}
	if (o->output) {
		rc = write_file(o->output, sig, kb);
		if (rc == EXIT_OK)
			printf("%s: %zu bytes, the RSASSA-PSS signature of %s by a %d-bit key\n",
			       o->output, kb, o->inputs[1], bits);
		return rc;
	}
	fputs("sha256 = ", stdout);
	hex(stdout, dig, sizeof dig);
	fputs("\nsalt = ", stdout);
	hex(stdout, salt, sizeof salt);
	printf("\nsignature (RSASSA-PSS, SHA-256, MGF1-SHA-256, %d-bit key) =\n", bits);
	hex_lines(sig, kb);
	return EXIT_OK;
}

static int crypto_verify(const struct opts *o)
{
	struct rsa_pub pub;
	uint8_t dig[SHA256_LEN], sig[RSA_MAX_BYTES + 1];

	if (o->ninputs != 3)
		return usage();
	int rc = load_key(o->key, NULL, &pub);
	if (rc != EXIT_OK)
		return rc;
	long n = read_file(o->inputs[1], sig, sizeof sig);
	if (n == -1)
		return cannot("read", o->inputs[1]);
	if (hash_file(o->inputs[2], dig) < 0)
		return cannot("read", o->inputs[2]);
	if (n < 0 || rsa_pss_verify(&pub, dig, RSA_PSS_SALT, sig, (size_t)n) < 0) {
		fprintf(stderr, "mote: crypto: %s is not the RSASSA-PSS signature (SHA-256, salt %d) "
			"of %s under %s\n", o->inputs[1], RSA_PSS_SALT, o->inputs[2], o->key);
		return EXIT_ERRORS;
	}
	printf("%s: signature ok (RSASSA-PSS, SHA-256, salt %d, %d-bit key)\n", o->inputs[2],
	       RSA_PSS_SALT, pub.bits);
	return EXIT_OK;
}

/* One block as text; with the image's digest when there is an image. */
static int dump_block(const uint8_t *block, const uint8_t *digest)
{
	struct rsa_sb2 b;
	uint8_t dig[SHA256_LEN];
	char err[RSA_ERR];

	if (rsa_sb2_parse(block, &b, err, sizeof err) < 0) {
		fprintf(stderr, "mote: crypto: %s\n", err);
		return EXIT_ERRORS;
	}
	printf("  magic 0x%02x, version 0x%02x (RSA)\n", block[0], b.version);
	fputs("  image digest (SHA-256) = ", stdout);
	hex(stdout, b.digest, sizeof b.digest);
	putchar('\n');
	print_pub(&b.pub);
	puts("  R =");
	hex_lines(b.rr, sizeof b.rr);
	printf("  M' = 0x%08x\n", (unsigned)b.mprime);
	puts("  signature =");
	hex_lines(b.sig, sizeof b.sig);
	printf("  crc32 = 0x%08x\n", (unsigned)b.crc);
	rsa_sb2_key_digest(block, dig);
	fputs("  key digest = ", stdout);
	hex(stdout, dig, sizeof dig);
	putchar('\n');
	if (rsa_sb2_verify(block, digest, err, sizeof err) < 0) {
		fflush(stdout);
		fprintf(stderr, "mote: crypto: %s\n", err);
		return EXIT_ERRORS;
	}
	printf("  verified: R, M', %sthe signature (RSASSA-PSS, SHA-256, salt %d)\n",
	       digest ? "the image's digest, " : "", RSA_PSS_SALT);
	return EXIT_OK;
}

static int crypto_block(const struct opts *o)
{
	static struct rsa_key key;
	uint8_t dig[SHA256_LEN], salt[RSA_PSS_SALT], block[RSA_SB2_BLOCK];
	char err[RSA_ERR];

	if (o->ninputs != 2)
		return usage();
	int rc = get_salt(o, salt);
	if (rc == EXIT_OK)
		rc = load_key(o->key, &key, NULL);
	if (rc != EXIT_OK)
		return rc;
	if (hash_file(o->inputs[1], dig) < 0) {
		rsa_key_wipe(&key);
		return cannot("read", o->inputs[1]);
	}
	rc = rsa_sb2_block(block, &key, dig, salt, err, sizeof err);
	rsa_key_wipe(&key);
	if (rc < 0) {
		fprintf(stderr, "mote: crypto: %s\n", err);
		return EXIT_ERRORS;
	}
	if (o->output) {
		rc = write_file(o->output, block, sizeof block);
		if (rc == EXIT_OK)
			printf("%s: %d bytes, the Secure Boot V2 signature block of %s\n", o->output,
			       RSA_SB2_BLOCK, o->inputs[1]);
		return rc;
	}
	printf("signature block of %s (%d bytes):\n", o->inputs[1], RSA_SB2_BLOCK);
	return dump_block(block, dig);
}

static int crypto_dump(const struct opts *o)
{
	uint8_t sector[RSA_SB2_SECTOR], dig[SHA256_LEN];
	const char *path = o->ninputs == 2 ? o->inputs[1] : NULL;
	FILE *f;
	long size;
	int blocks = 0, rc = EXIT_OK;

	if (!path)
		return usage();
	f = fopen(path, "rb");
	if (!f || fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) < 0) {
		if (f)
			fclose(f);
		return cannot("read", path);
	}
	rewind(f);
	/* A block alone, or an image that ends with the sector of its blocks. */
	long image = size == RSA_SB2_BLOCK ? 0 : size - RSA_SB2_SECTOR;
	if (size != RSA_SB2_BLOCK && (size < RSA_SB2_SECTOR || size % RSA_SB2_SECTOR != 0)) {
		fclose(f);
		fprintf(stderr, "mote: crypto: %s has %ld bytes: neither a signature block (%d) nor "
			"an image that ends with a signature sector (a multiple of %d)\n", path, size,
			RSA_SB2_BLOCK, RSA_SB2_SECTOR);
		return EXIT_ERRORS;
	}
	memset(sector, 0xFF, sizeof sector);
	size_t want = size == RSA_SB2_BLOCK ? RSA_SB2_BLOCK : RSA_SB2_SECTOR;
	if (hash_stream(f, image, dig) < 0 || fread(sector, 1, want, f) != want) {
		fclose(f);
		return cannot("read", path);
	}
	fclose(f);
	if (image > 0) {
		printf("%s: an image of %ld bytes and its signature sector\n", path, image);
		fputs("  image digest (SHA-256) = ", stdout);
		hex(stdout, dig, sizeof dig);
		putchar('\n');
	}
	for (int i = 0; i < RSA_SB2_BLOCKS && rc == EXIT_OK; i++) {
		const uint8_t *b = sector + i * RSA_SB2_BLOCK;
		if (b[0] == 0xFF)
			break;
		printf("signature block %d:\n", i);
		rc = dump_block(b, image > 0 ? dig : NULL);
		blocks++;
	}
	if (rc == EXIT_OK && blocks == 0) {
		fprintf(stderr, "mote: crypto: %s: no signature block (the sector is erased)\n", path);
		rc = EXIT_ERRORS;
	}
	return rc;
}

int cmd_crypto(const struct opts *o)
{
	const char *sub = o->ninputs ? o->inputs[0] : "";

	if (strcmp(sub, "sha256") == 0) {
		int rc = o->ninputs > 1 ? EXIT_OK : usage();
		for (int i = 1; i < o->ninputs; i++) {
			uint8_t dig[SHA256_LEN];
			if (hash_file(o->inputs[i], dig) < 0) {
				rc = cannot("read", o->inputs[i]);
				continue;
			}
			hex(stdout, dig, sizeof dig);
			printf("  %s\n", o->inputs[i]);
		}
		return rc;
	}
	if (strcmp(sub, "key") == 0)
		return crypto_key(o);
	if (strcmp(sub, "sign") == 0)
		return crypto_sign(o);
	if (strcmp(sub, "verify") == 0)
		return crypto_verify(o);
	if (strcmp(sub, "block") == 0)
		return crypto_block(o);
	if (strcmp(sub, "dump-block") == 0)
		return crypto_dump(o);
	if (*sub)
		fprintf(stderr, "mote: crypto: unknown subcommand '%s'\n", sub);
	return usage();
}
