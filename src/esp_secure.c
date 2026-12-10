#define _POSIX_C_SOURCE 200809L   /* strnlen, fileno */
/* Signed ESP images (docs/esp.md §13): what Secure Boot V2's signature
 * covers of an image, the signature sector made, extended and read back.
 * The block is rsa.c's (docs/crypto.md §7). Nothing here writes to a
 * device, and nothing in gyr writes an eFuse. */

#include "esp_secure.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#define SECTOR RSA_SB2_SECTOR
#define BLOCK RSA_SB2_BLOCK

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static void hex(char *out, const uint8_t *b, size_t n)
{
	for (size_t i = 0; i < n; i++)
		snprintf(out + 2 * i, 3, "%02x", b[i]);
}

/* ---- the content (docs/esp.md §13.2) ------------------------------------------------- */

uint8_t *esp_secure_content(arena *a, const uint8_t *b, size_t n, uint32_t *len, char *err,
			    size_t errlen)
{
	static struct esp_image im;
	int mapped = 0;
	if (esp_image_read(b, n, &im, err, errlen) != 0)
		return NULL;
	if (!esp_image_ok(&im)) {
		snprintf(err, errlen, "its %s is not the one its bytes give: a damaged image is not "
			 "signed", im.checksum != im.checksum_calc ? "checksum" : "appended SHA-256");
		return NULL;
	}
	for (uint32_t i = 0; i < im.trailing; i++)
		if (b[im.len + i] != 0xFF) {
			snprintf(err, errlen, "%" PRIu32 " bytes follow the image that are neither a "
				 "signature sector nor 0xFF", im.trailing);
			return NULL;
		}
	for (uint32_t i = 0; i < im.nseg; i++)
		mapped |= im.seg[i].kind == ESP_SEG_IROM || im.seg[i].kind == ESP_SEG_DROM;
	if (!mapped || im.len % ESP_MMU_PAGE == 0) {
		/* 0xFF to the next sector (nothing, for an image padded already) */
		uint32_t total = (im.len + SECTOR - 1) / SECTOR * SECTOR;
		uint8_t *out = arena_alloc(a, total);
		memcpy(out, b, im.len);
		memset(out + im.len, 0xFF, total - im.len);
		*len = total;
		return out;
	}
	if (!im.hash_appended) {
		snprintf(err, errlen, "the image has no SHA-256 appended: secure padding applies only "
			 "to an image that has one");
		return NULL;
	}
	if (im.nseg >= ESP_IMAGE_MAX_SEGMENTS) {
		snprintf(err, errlen, "the image has ESP_IMAGE_MAX_SEGMENTS = %d segments already: "
			 "there is none left for the secure padding", ESP_IMAGE_MAX_SEGMENTS);
		return NULL;
	}
	/* one more padding segment after the last, so that the image with its
	 * checksum block (16) and digest (32) ends on a 64 KB boundary */
	const struct esp_segment *last = &im.seg[im.nseg - 1];
	uint32_t end = last->file_off + last->len;
	uint32_t pad = (ESP_MMU_PAGE - ((end + ESP_SEG_HEADER) % ESP_MMU_PAGE) - 16 - SHA256_LEN) %
		       ESP_MMU_PAGE;
	if (pad == 0)
		pad = ESP_MMU_PAGE;   /* no segment is empty */
	uint32_t total = end + ESP_SEG_HEADER + pad + 16 + SHA256_LEN;
	uint8_t *out = arena_alloc(a, total);
	memset(out, 0, total);
	memcpy(out, b, end);
	out[1] = (uint8_t)(im.nseg + 1);
	put32(out + end, 0);
	put32(out + end + 4, pad);
	out[total - SHA256_LEN - 1] = im.checksum;   /* zeros change no XOR */
	sha256(out, total - SHA256_LEN, out + total - SHA256_LEN);
	*len = total;
	return out;
}

/* ---- the sector read back -------------------------------------------------------------- */

int esp_secure_read(const uint8_t *b, size_t n, struct esp_sector *s)
{
	static struct esp_image im;
	char err[RSA_ERR];
	memset(s, 0, sizeof *s);
	if (n < 2 * SECTOR || n % SECTOR != 0 || n - SECTOR > UINT32_MAX ||
	    b[n - SECTOR] != RSA_SB2_MAGIC)
		return 0;
	if (esp_image_read(b, n, &im, err, sizeof err) != 0 || im.len > n - SECTOR)
		return 0;
	const uint8_t *sec = b + n - SECTOR;
	s->content = (uint32_t)(n - SECTOR);
	sha256(b, s->content, s->digest);
	while (s->n < RSA_SB2_BLOCKS && sec[s->n * BLOCK] != 0xFF) {
		const uint8_t *blk = sec + s->n * BLOCK;
		struct rsa_sb2 parsed;
		int i = s->n++;
		if (rsa_sb2_parse(blk, &parsed, s->blk[i].why, sizeof s->blk[i].why) != 0)
			continue;
		rsa_sb2_key_digest(blk, s->blk[i].key);
		s->blk[i].ok = rsa_sb2_verify(blk, s->digest, s->blk[i].why, sizeof s->blk[i].why) == 0;
	}
	s->tail_ok = 1;
	for (size_t i = (size_t)s->n * BLOCK; i < SECTOR; i++)
		s->tail_ok &= sec[i] == 0xFF;
	return 1;
}

int esp_secure_ok(const struct esp_sector *s)
{
	int ok = s->n > 0 && s->tail_ok;
	for (int i = 0; i < s->n; i++)
		ok &= s->blk[i].ok;
	return ok;
}

void esp_secure_print(const struct esp_sector *s, FILE *out)
{
	char h[2 * SHA256_LEN + 1];
	hex(h, s->digest, SHA256_LEN);
	fprintf(out, "  signature sector at 0x%06" PRIx32 " over %" PRIu32 " bytes, sha256 %s: %d "
		"block%s\n", s->content, s->content, h, s->n, s->n == 1 ? "" : "s");
	for (int i = 0; i < s->n; i++) {
		if (!s->blk[i].ok) {
			fprintf(out, "  signature block %d: %s\n", i, s->blk[i].why);
			continue;
		}
		hex(h, s->blk[i].key, SHA256_LEN);
		fprintf(out, "  signature block %d: RSA-%d, key digest %s, verified\n", i, RSA_SB2_BITS, h);
	}
	if (!s->tail_ok)
		fprintf(out, "  the sector after its %d block%s is not erased (0xFF)\n", s->n,
			s->n == 1 ? "" : "s");
}

/* ---- signing ---------------------------------------------------------------------------- */

int esp_secure_key_digest(const struct rsa_pub *pub, uint8_t out[SHA256_LEN], char *err,
			  size_t errlen)
{
	uint8_t block[BLOCK];
	uint32_t e, mprime;
	memset(block, 0, sizeof block);
	if (rsa_sb2_values(pub, block + RSA_SB2_OFF_N, &e, block + RSA_SB2_OFF_RR, &mprime, err,
			   errlen) < 0)
		return -1;
	put32(block + RSA_SB2_OFF_E, e);
	put32(block + RSA_SB2_OFF_MPRIME, mprime);
	rsa_sb2_key_digest(block, out);
	return 0;
}

uint8_t *esp_secure_sign(arena *a, const uint8_t *b, size_t n, const struct rsa_key *key,
			 const uint8_t salt[RSA_PSS_SALT], uint32_t *len, int *index, char *err,
			 size_t errlen)
{
	static struct esp_sector s;
	uint8_t kd[SHA256_LEN], digest[SHA256_LEN];
	uint8_t *out;
	int at = 0;
	if (esp_secure_key_digest(&key->pub, kd, err, errlen) != 0)
		return NULL;
	if (esp_secure_read(b, n, &s)) {
		/* one more block for the same content */
		if (s.n == RSA_SB2_BLOCKS) {
			snprintf(err, errlen, "the image has RSA_SB2_BLOCKS = %d signature blocks already: "
				 "the sector holds no more", RSA_SB2_BLOCKS);
			return NULL;
		}
		for (int i = 0; i < s.n; i++) {
			if (!s.blk[i].ok) {
				snprintf(err, errlen, "signature block %d does not verify (%s): nothing is "
					 "added to it", i, s.blk[i].why);
				return NULL;
			}
			if (!memcmp(s.blk[i].key, kd, SHA256_LEN)) {
				snprintf(err, errlen, "signature block %d is this key's already", i);
				return NULL;
			}
		}
		if (!s.tail_ok) {
			snprintf(err, errlen, "the signature sector after its %d block%s is not erased "
				 "(0xFF): nothing is added to it", s.n, s.n == 1 ? "" : "s");
			return NULL;
		}
		out = arena_alloc(a, n);
		memcpy(out, b, n);
		memcpy(digest, s.digest, SHA256_LEN);
		*len = (uint32_t)n;
		at = s.n;
	} else {
		uint32_t clen = 0;
		uint8_t *c = esp_secure_content(a, b, n, &clen, err, errlen);
		if (!c)
			return NULL;
		out = arena_alloc(a, (size_t)clen + SECTOR);
		memcpy(out, c, clen);
		memset(out + clen, 0xFF, SECTOR);
		sha256(out, clen, digest);
		*len = clen + SECTOR;
	}
	if (rsa_sb2_block(out + *len - SECTOR + (size_t)at * BLOCK, key, digest, salt, err, errlen) !=
	    0)
		return NULL;
	*index = at;
	return out;
}

/* ---- the key file (docs/esp.md §13.4) --------------------------------------------------- */

int esp_secure_load_key(const char *path, struct esp_sign_key *k, char *err, size_t errlen)
{
	static char text[ESP_SECURE_KEY_MAX + 1];
	char why[RSA_ERR], why2[RSA_ERR];
	struct stat st;
	memset(k, 0, sizeof *k);
	FILE *f = fopen(path, "rb");
	if (!f || fstat(fileno(f), &st) != 0) {
		snprintf(err, errlen, "cannot read the key '%s'", path);
		if (f)
			fclose(f);
		return -1;
	}
	size_t n = fread(text, 1, sizeof text, f);
	fclose(f);
	int rc = -1;
	if (n > ESP_SECURE_KEY_MAX) {
		snprintf(err, errlen, "%s: a key file longer than ESP_SECURE_KEY_MAX (%d bytes)", path,
			 ESP_SECURE_KEY_MAX);
	} else if (rsa_key_pem(&k->key, text, n, why, sizeof why) == 0) {
		k->has_private = 1;
		k->pub = k->key.pub;
#ifdef _WIN32
		/* Windows keeps who may read a file in its ACL, not in mode bits,
		 * which read 0666 for every writable file */
		if (0)
#else
		if (st.st_mode & 077)
#endif
			snprintf(err, errlen, "%s is accessible to others (mode %04o): a signing key is "
				 "its owner's alone; chmod 600 %s", path, (unsigned)(st.st_mode & 07777), path);
		else
			rc = 0;
	} else if (rsa_pub_pem(&k->pub, text, n, why2, sizeof why2) == 0) {
		rc = 0;
	} else {
		text[n] = 0;
		snprintf(err, errlen, "%s: %s", path, strstr(text, "PUBLIC KEY-----") ? why2 : why);
	}
	bn_wipe(text, sizeof text);
	if (rc == 0 && k->pub.bits != RSA_SB2_BITS) {
		snprintf(err, errlen, "Secure Boot V2 takes an RSA key of %d bits; %s has %d",
			 RSA_SB2_BITS, path, k->pub.bits);
		rc = -1;
	}
	if (rc == 0 && esp_secure_key_digest(&k->pub, k->digest, why, sizeof why) != 0) {
		snprintf(err, errlen, "%s: %s", path, why);
		rc = -1;
	}
	if (rc != 0)
		esp_secure_wipe_key(k);
	return rc;
}

void esp_secure_wipe_key(struct esp_sign_key *k)
{
	rsa_key_wipe(&k->key);
	k->has_private = 0;
}
