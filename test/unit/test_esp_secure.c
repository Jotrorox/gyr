/* Signed ESP images (docs/esp.md §13): the secure padding, the signature
 * sector made, extended and read back, and the key file's rules.
 *
 *   test_esp_secure ROOT     ROOT is the repository (the test keys of
 *                            test/crypto, vendor/esp32c3/bootloader.bin)
 *
 * The padding lengths and the offsets are worked out from docs/esp.md
 * §13.2 and docs/crypto.md §7.1, not taken from the code under test. */

#define _XOPEN_SOURCE 700
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#endif

#include "check.h"
#include "esp_secure.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static arena A;
static char tmpdir[512];
static const uint8_t salt[RSA_PSS_SALT] = {1, 2, 3, 4, 5, 6, 7, 8};

static uint8_t *slurp(const char *path, size_t *n)
{
	FILE *f = fopen(path, "rb");
	uint8_t *b = arena_alloc(&A, 1 << 16);
	*n = f ? fread(b, 1, 1 << 16, f) : 0;
	if (f)
		fclose(f);
	return b;
}

/* A copy of ROOT/rel in the temp directory with this mode; its path. */
static const char *copy(const char *root, const char *rel, const char *name, mode_t mode)
{
	static char out[8][800];
	static int k;
	char src[800];
	size_t n;
	char *dst = out[k++ % 8];
	snprintf(src, sizeof src, "%s/%s", root, rel);
	snprintf(dst, 800, "%s/%s", tmpdir, name);
	uint8_t *b = slurp(src, &n);
	FILE *f = fopen(dst, "wb");
	CHECK(f && n && fwrite(b, 1, n, f) == n);
	if (f)
		fclose(f);
	CHECK(chmod(dst, mode) == 0);
	return dst;
}

/* An image of mapped segment(s) made by the writer. */
static uint8_t *image(uint32_t nram, uint32_t irom_len, uint32_t *len)
{
	static struct esp_image_spec s;
	static uint8_t zeros[0x10000], ram[4] = {1, 2, 3, 4};
	char err[200];
	memset(&s, 0, sizeof s);
	s.chip = esp_chip_by_name("esp32c3");
	s.entry = 0x42000020;
	s.flash = (struct esp_flash_cfg)ESP_FLASH_DEFAULT;
	s.max_rev = ESP_REV_ANY;
	for (uint32_t i = 0; i < nram; i++)
		s.seg[s.nseg++] = (struct esp_segment){.addr = 0x3FC80000 + 16 * i, .data = ram, .len = 4};
	s.seg[s.nseg++] = (struct esp_segment){.addr = 0x42000020, .data = zeros, .len = irom_len};
	uint8_t *b = esp_image_write(&A, &s, len, err, sizeof err);
	CHECK(b != NULL);
	return b;
}

/* The content of image b: its length must be total, its last segment a
 * padding segment of pad bytes. */
static void padded(const uint8_t *b, uint32_t n, uint32_t total, uint32_t pad)
{
	static struct esp_image im, was;
	char err[300];
	uint32_t len = 0;
	uint8_t *c = esp_secure_content(&A, b, n, &len, err, sizeof err);
	CHECK(c != NULL);
	if (!c)
		return;
	CHECK(len == total && len % 0x10000 == 0);
	CHECK(esp_image_read(b, n, &was, err, sizeof err) == 0);
	CHECK(esp_image_read(c, len, &im, err, sizeof err) == 0);
	CHECK(esp_image_ok(&im) && im.len == len && im.trailing == 0);
	CHECK(im.nseg == was.nseg + 1 && c[1] == b[1] + 1);
	CHECK(im.seg[im.nseg - 1].kind == ESP_SEG_PAD && im.seg[im.nseg - 1].addr == 0);
	CHECK(im.seg[im.nseg - 1].len == pad);
	CHECK(im.checksum == was.checksum);
	/* everything up to the old footer is the image's, but the count */
	uint32_t end = was.seg[was.nseg - 1].file_off + was.seg[was.nseg - 1].len;
	CHECK(!memcmp(c + 2, b + 2, end - 2) && c[0] == b[0]);
	for (uint32_t i = end + 8; i < len - 33; i++)
		if (c[i]) {
			CHECK(!"the padding is zeros");
			break;
		}
	/* the appended digest is the SHA-256 of what is before it */
	uint8_t d[SHA256_LEN];
	sha256(c, len - 32, d);
	CHECK(!memcmp(d, c + len - 32, 32));
}

static void test_content(const char *root)
{
	uint32_t n = 0, len = 0;
	char err[300], path[800];
	uint8_t *b;

	/* one mapped segment of 8 bytes: it ends at 0x28; the padding
	 * segment's header ends at 0x30 = 48; L = 65536 - 48 - 16 - 32 */
	b = image(0, 8, &n);
	CHECK(n == 0x28 + 8 + 32);
	padded(b, n, 0x10000, 65440);
	/* a loaded segment before it: 4 bytes at 0x20, then a padding segment
	 * up to the mapped one's data at 0x10020, which ends at 0x10028 */
	b = image(1, 8, &n);
	padded(b, n, 0x20000, 65440);
	/* a mapped segment that ends at 0xFFC8: (0xFFC8 + 8) mod 64 KB is
	 * 0xFFD0, L would be 0, and is a whole page */
	b = image(0, 0xFFC8 - 0x20, &n);
	CHECK(n == 0xFFD0 + 32);
	padded(b, n, 0x20000, 0x10000);
	/* one that ends at 0xFFDC: checksum at 0xFFDF, digest to 0x10000;
	 * nothing to pad */
	b = image(0, 0xFFDC - 0x20, &n);
	CHECK(n == 0x10000);
	uint8_t *c = esp_secure_content(&A, b, n, &len, err, sizeof err);
	CHECK(c && len == n && !memcmp(c, b, n));

	/* 0xFF after an image is dropped; anything else is refused */
	b = image(0, 8, &n);
	uint8_t *t = arena_alloc(&A, n + 100);
	memcpy(t, b, n);
	memset(t + n, 0xFF, 100);
	c = esp_secure_content(&A, t, n + 100, &len, err, sizeof err);
	CHECK(c && len == 0x10000);
	t[n + 50] = 0;
	CHECK(!esp_secure_content(&A, t, n + 100, &len, err, sizeof err));
	CHECK(strstr(err, "100 bytes follow the image"));
	/* a damaged image */
	memcpy(t, b, n);
	t[0x21] ^= 1;
	CHECK(!esp_secure_content(&A, t, n, &len, err, sizeof err) && strstr(err, "damaged"));
	CHECK(!esp_secure_content(&A, t, 10, &len, err, sizeof err));
	/* no digest appended: header byte 23 cleared, the 32 bytes cut */
	memcpy(t, b, n);
	t[23] = 0;
	CHECK(!esp_secure_content(&A, t, n - 32, &len, err, sizeof err));
	CHECK(strstr(err, "no SHA-256 appended"));
	/* 14 loaded segments, a padding segment and the mapped one are 16 */
	b = image(14, 8, &n);
	CHECK(b[1] == 16);
	CHECK(!esp_secure_content(&A, b, n, &len, err, sizeof err));
	CHECK(strstr(err, "ESP_IMAGE_MAX_SEGMENTS = 16"));

	/* Espressif's bootloader maps nothing: 11776 bytes, 0xFF to 12288 */
	size_t bn;
	snprintf(path, sizeof path, "%s/vendor/esp32c3/bootloader.bin", root);
	b = slurp(path, &bn);
	CHECK(bn == 11776);
	c = esp_secure_content(&A, b, bn, &len, err, sizeof err);
	CHECK(c && len == 12288 && !memcmp(c, b, bn));
	for (uint32_t i = 11776; c && i < len; i++)
		if (c[i] != 0xFF) {
			CHECK(!"0xFF after the bootloader");
			break;
		}
}

static int verifies(const uint8_t *b, size_t n)
{
	static struct esp_sector s;
	return esp_secure_read(b, n, &s) && esp_secure_ok(&s);
}

static void put_crc(uint8_t *blk)
{
	uint32_t c = rsa_crc32(blk, RSA_SB2_OFF_CRC);
	for (int i = 0; i < 4; i++)
		blk[RSA_SB2_OFF_CRC + i] = (uint8_t)(c >> (8 * i));
}

static void test_sign(const char *root)
{
	static struct esp_sign_key k1, k2, k3, small;
	static struct esp_sector s;
	char err[600];
	uint32_t n = 0, len = 0, len2 = 0, len3 = 0, len4 = 0;
	int at = -1;
	uint8_t d[SHA256_LEN];

	CHECK(esp_secure_load_key(copy(root, "test/crypto/test3072.pem", "k1.pem", 0600), &k1, err,
				  sizeof err) == 0);
	CHECK(esp_secure_load_key(copy(root, "test/crypto/second3072.pem", "k2.pem", 0600), &k2, err,
				  sizeof err) == 0);
	CHECK(esp_secure_load_key(copy(root, "test/crypto/third3072.pem", "k3.pem", 0400), &k3, err,
				  sizeof err) == 0);
	CHECK(k1.has_private && k2.has_private && k3.has_private);
	CHECK(memcmp(k1.digest, k2.digest, 32) && memcmp(k2.digest, k3.digest, 32));

	uint8_t *b = image(1, 8, &n);
	CHECK(!esp_secure_read(b, n, &s));
	uint8_t *sg = esp_secure_sign(&A, b, n, &k1.key, salt, &len, &at, err, sizeof err);
	CHECK(sg && at == 0 && len == 0x20000 + 4096);
	if (!sg)
		return;
	const uint32_t sec = 0x20000;
	/* the block by its offsets (docs/crypto.md §7.1) */
	CHECK(sg[sec] == 0xE7 && sg[sec + 1] == 0x02 && sg[sec + 2] == 0 && sg[sec + 3] == 0);
	sha256(sg, sec, d);
	CHECK(!memcmp(sg + sec + 4, d, 32));
	for (uint32_t i = sec + 1216; i < len; i++)
		if (sg[i] != 0xFF) {
			CHECK(!"the sector after block 0 is 0xFF");
			break;
		}
	/* the key digest: SHA-256 of the block's bytes 36 to 812 */
	sha256(sg + sec + 36, 776, d);
	CHECK(!memcmp(d, k1.digest, 32));
	CHECK(esp_secure_read(sg, len, &s) && esp_secure_ok(&s));
	CHECK(s.n == 1 && s.content == sec && s.tail_ok && s.blk[0].ok);
	CHECK(!memcmp(s.blk[0].key, k1.digest, 32));
	/* the same salt gives the same bytes: the signature is a function of
	 * key, content and salt */
	uint8_t *again = esp_secure_sign(&A, b, n, &k1.key, salt, &len2, &at, err, sizeof err);
	CHECK(again && len2 == len && !memcmp(again, sg, len));
	/* the dump */
	FILE *f = tmpfile();
	char text[1024] = "";
	esp_secure_print(&s, f);
	rewind(f);
	size_t tn = fread(text, 1, sizeof text - 1, f);
	text[tn] = 0;
	CHECK(strstr(text, "signature sector at 0x020000 over 131072 bytes, sha256 "));
	CHECK(strstr(text, ": 1 block\n  signature block 0: RSA-3072, key digest "));
	CHECK(strstr(text, ", verified\n"));

	/* one bit changed at a time: in the content (a segment's data, the
	 * secure padding, the image's own digest), and in each field of the
	 * block, with its CRC left and with its CRC made right again */
	const struct {
		uint32_t off;
		int crc;   /* the offset is in the block: also try with the CRC fixed */
	} flip[] = {
		{0x24, 0}, {0x15000, 0}, {0x20000 - 5, 0}, {1, 0},
		{sec + 0, 1}, {sec + 1, 1}, {sec + 2, 1}, {sec + 3, 1}, {sec + 4, 1}, {sec + 35, 1},
		{sec + 36, 1}, {sec + 419, 1}, {sec + 420, 1}, {sec + 423, 1}, {sec + 424, 1},
		{sec + 807, 1}, {sec + 808, 1}, {sec + 811, 1}, {sec + 812, 1}, {sec + 1195, 1},
		{sec + 1196, 0}, {sec + 1199, 0}, {sec + 1200, 1}, {sec + 1215, 1},
		{sec + 1216, 0}, {sec + 4095, 0},
	};
	uint8_t *w = arena_alloc(&A, len);
	for (size_t i = 0; i < sizeof flip / sizeof flip[0]; i++) {
		memcpy(w, sg, len);
		w[flip[i].off] ^= 0x10;
		if (verifies(w, len)) {
			fprintf(stderr, "a change at 0x%x verifies\n", (unsigned)flip[i].off);
			CHECK(!"a changed byte is caught");
		}
		if (flip[i].crc) {
			put_crc(w + sec);
			if (verifies(w, len)) {
				fprintf(stderr, "a change at 0x%x verifies with its CRC fixed\n", (unsigned)flip[i].off);
				CHECK(!"a changed field is caught behind a right CRC");
			}
		}
	}
	CHECK(verifies(sg, len));
	/* a failing block says why, and the dump has the reason */
	memcpy(w, sg, len);
	w[sec + 900] ^= 1;
	put_crc(w + sec);
	CHECK(esp_secure_read(w, len, &s) && !esp_secure_ok(&s) && s.blk[0].why[0]);
	rewind(f);
	esp_secure_print(&s, f);
	fclose(f);
	/* nothing is appended to it */
	CHECK(!esp_secure_sign(&A, w, len, &k2.key, salt, &len2, &at, err, sizeof err));
	CHECK(strstr(err, "signature block 0 does not verify"));
	memcpy(w, sg, len);
	w[sec + 3000] = 0;
	CHECK(!esp_secure_sign(&A, w, len, &k2.key, salt, &len2, &at, err, sizeof err));
	CHECK(strstr(err, "not erased"));
	/* not signed: a length that is no multiple of 4096, no magic */
	CHECK(!esp_secure_read(sg, len - 1, &s) && !esp_secure_read(sg, 4096, &s));

	/* a second and a third key; the same key twice; a fourth block */
	CHECK(!esp_secure_sign(&A, sg, len, &k1.key, salt, &len2, &at, err, sizeof err));
	CHECK(strstr(err, "signature block 0 is this key's already"));
	uint8_t *s2 = esp_secure_sign(&A, sg, len, &k2.key, salt, &len2, &at, err, sizeof err);
	CHECK(s2 && at == 1 && len2 == len);
	if (!s2)
		return;
	CHECK(!memcmp(s2, sg, sec + 1216) && s2[sec + 1216] == 0xE7 && s2[sec + 2432] == 0xFF);
	CHECK(!memcmp(s2 + sec + 1216 + 4, sg + sec + 4, 32));   /* the same content's digest */
	CHECK(!esp_secure_sign(&A, s2, len2, &k2.key, salt, &len3, &at, err, sizeof err));
	CHECK(strstr(err, "signature block 1 is this key's already"));
	uint8_t *s3 = esp_secure_sign(&A, s2, len2, &k3.key, salt, &len3, &at, err, sizeof err);
	CHECK(s3 && at == 2 && len3 == len);
	if (!s3)
		return;
	CHECK(esp_secure_read(s3, len3, &s) && esp_secure_ok(&s) && s.n == 3);
	CHECK(!memcmp(s.blk[0].key, k1.digest, 32) && !memcmp(s.blk[1].key, k2.digest, 32) &&
	      !memcmp(s.blk[2].key, k3.digest, 32));
	CHECK(!esp_secure_sign(&A, s3, len3, &k1.key, salt, &len4, &at, err, sizeof err));
	CHECK(strstr(err, "RSA_SB2_BLOCKS = 3"));
	/* the second block changed: the first still verifies, the image does not */
	memcpy(w, s3, len);
	w[sec + 1216 + 813] ^= 1;
	put_crc(w + sec + 1216);
	CHECK(esp_secure_read(w, len, &s) && !esp_secure_ok(&s));
	CHECK(s.blk[0].ok && !s.blk[1].ok && s.blk[2].ok);

	/* a key that is not of 3072 bits signs nothing */
	CHECK(esp_secure_load_key(copy(root, "test/crypto/test2048.pem", "small.pem", 0600), &small,
				  err, sizeof err) != 0);
	CHECK(strstr(err, "Secure Boot V2 takes an RSA key of 3072 bits") && strstr(err, "has 2048"));
	static struct rsa_key k2048;
	size_t pn;
	char path[800];
	snprintf(path, sizeof path, "%s/test/crypto/test2048.pem", root);
	uint8_t *pem = slurp(path, &pn);
	CHECK(rsa_key_pem(&k2048, (const char *)pem, pn, err, sizeof err) == 0);
	CHECK(!esp_secure_sign(&A, b, n, &k2048, salt, &len2, &at, err, sizeof err));
	CHECK(esp_secure_key_digest(&k2048.pub, d, err, sizeof err) != 0);
	esp_secure_wipe_key(&k1);
	CHECK(!k1.has_private && k1.key.d[0] == 0);
}

static void test_key_files(const char *root)
{
	static struct esp_sign_key k, pub;
	char err[2000], path[800];

	/* a private key others can read (or write) is refused; its owner's alone is taken
	 * (not on Windows, whose mode bits say nothing of others: src/esp_secure.c) */
#ifndef _WIN32
	static const mode_t bad[] = {0644, 0640, 0604, 0660, 0602, 0610};
	for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
		const char *p = copy(root, "test/crypto/test3072.pem", "mode.pem", bad[i]);
		CHECK(esp_secure_load_key(p, &k, err, sizeof err) != 0);
		CHECK(strstr(err, "is accessible to others (mode 06") && strstr(err, "chmod 600"));
		CHECK(!k.has_private && k.key.d[0] == 0);
		unlink(p);
	}
#endif
	CHECK(esp_secure_load_key(copy(root, "test/crypto/test3072.pk8.pem", "pk8.pem", 0600), &k, err,
				  sizeof err) == 0 && k.has_private);
	/* a public key is exempt, and gives the same digest */
	CHECK(esp_secure_load_key(copy(root, "test/crypto/test3072.pub.pem", "pub.pem", 0644), &pub,
				  err, sizeof err) == 0);
	CHECK(!pub.has_private && !memcmp(pub.digest, k.digest, 32));
	/* no file; an encrypted key; no key at all; a file over the limit */
	snprintf(path, sizeof path, "%s/none.pem", tmpdir);
	CHECK(esp_secure_load_key(path, &k, err, sizeof err) != 0 && strstr(err, "cannot read the key"));
	static const char *texts[] = {
		"-----BEGIN ENCRYPTED PRIVATE KEY-----\nMIIB\n-----END ENCRYPTED PRIVATE KEY-----\n",
		"-----BEGIN RSA PRIVATE KEY-----\nProc-Type: 4,ENCRYPTED\n\nMIIB\n-----END RSA PRIVATE KEY-----\n",
		"-----BEGIN EC PRIVATE KEY-----\nMIIB\n-----END EC PRIVATE KEY-----\n",
		"-----BEGIN PUBLIC KEY-----\nMIIB\n-----END PUBLIC KEY-----\n",
		"not a key\n",
	};
	for (size_t i = 0; i < sizeof texts / sizeof texts[0]; i++) {
		snprintf(path, sizeof path, "%s/text.pem", tmpdir);
		FILE *f = fopen(path, "w");
		fputs(texts[i], f);
		fclose(f);
		chmod(path, 0600);
		err[0] = 0;
		CHECK(esp_secure_load_key(path, &k, err, sizeof err) != 0 && strstr(err, "text.pem: "));
		if (i < 2)
			CHECK(strstr(err, "ncrypted"));
	}
	snprintf(path, sizeof path, "%s/long.pem", tmpdir);
	FILE *f = fopen(path, "w");
	for (int i = 0; i < ESP_SECURE_KEY_MAX + 10; i++)
		fputc('\n', f);
	fclose(f);
	CHECK(esp_secure_load_key(path, &k, err, sizeof err) != 0 && strstr(err, "ESP_SECURE_KEY_MAX"));
}

int main(int argc, char **argv)
{
	char cmd[600];
	if (argc != 2) {
		fprintf(stderr, "usage: test_esp_secure ROOT\n");
		return 2;
	}
	const char *t = getenv("TMPDIR");
	snprintf(tmpdir, sizeof tmpdir, "%s/gyr-esp-secure.XXXXXX", t && *t ? t : "/tmp");
	if (!mkdtemp(tmpdir)) {
		perror("mkdtemp");
		return 2;
	}
	test_content(argv[1]);
	test_sign(argv[1]);
	test_key_files(argv[1]);
	arena_free(&A);
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", tmpdir);
	if (system(cmd) != 0)
		return 2;
	return CHECK_DONE();
}
