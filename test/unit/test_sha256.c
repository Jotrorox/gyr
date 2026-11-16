/* SHA-256 against the examples of the standard (docs/crypto.md §9):
 * FIPS 180-4's "abc" and its 448-bit message, the 896-bit message and the
 * million 'a' of NIST's "Secure Hash Standard: Examples" (SHA256.pdf and
 * the SHA-2 additional test vectors), and the empty message of the CAVP
 * SHA256ShortMsg.rsp (Len = 0). Then the streaming interface: the same
 * digests whatever the pieces. */

#include "check.h"
#include "sha256.h"

#include <string.h>

static const char m448[] = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
static const char m896[] = "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmn"
			   "hijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu";

static void hexstr(const uint8_t d[SHA256_LEN], char out[2 * SHA256_LEN + 1])
{
	for (int i = 0; i < SHA256_LEN; i++)
		snprintf(out + 2 * i, 3, "%02x", d[i]);
}

static int is(const void *msg, size_t n, const char *want)
{
	uint8_t d[SHA256_LEN];
	char h[2 * SHA256_LEN + 1];
	sha256(msg, n, d);
	hexstr(d, h);
	if (strcmp(h, want) != 0)
		fprintf(stderr, "  got  %s\n  want %s\n", h, want);
	return strcmp(h, want) == 0;
}

int main(void)
{
	uint8_t d[SHA256_LEN], d2[SHA256_LEN];
	char h[2 * SHA256_LEN + 1];
	struct sha256 s;

	CHECK(is("", 0, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
	CHECK(is("abc", 3, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
	CHECK(strlen(m448) * 8 == 448);
	CHECK(is(m448, strlen(m448),
		 "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
	CHECK(strlen(m896) * 8 == 896);
	CHECK(is(m896, strlen(m896),
		 "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1"));

	/* one million 'a', in pieces of 1, 2, 3, ... bytes */
	static uint8_t a[1000];
	memset(a, 'a', sizeof a);
	sha256_init(&s);
	for (size_t left = 1000000, piece = 1; left; piece = piece % 999 + 1) {
		size_t n = piece < left ? piece : left;
		sha256_update(&s, a, n);
		left -= n;
	}
	sha256_final(&s, d);
	hexstr(d, h);
	CHECK(strcmp(h, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0") == 0);
	/* sha256_final wipes the state */
	for (size_t i = 0; i < sizeof s; i++)
		CHECK(((uint8_t *)&s)[i] == 0);

	/* the 896-bit message cut in two at every place, and byte by byte */
	sha256(m896, strlen(m896), d);
	for (size_t cut = 0; cut <= strlen(m896); cut++) {
		sha256_init(&s);
		sha256_update(&s, m896, cut);
		sha256_update(&s, m896 + cut, strlen(m896) - cut);
		sha256_final(&s, d2);
		CHECK(memcmp(d, d2, sizeof d) == 0);
	}
	sha256_init(&s);
	for (size_t i = 0; i < strlen(m896); i++)
		sha256_update(&s, m896 + i, 1);
	sha256_update(&s, m896, 0);
	sha256_final(&s, d2);
	CHECK(memcmp(d, d2, sizeof d) == 0);

	/* every length around the padding's edges (55, 56, 63, 64, 65, ...):
	 * one piece and single bytes agree, and no two lengths collide */
	static uint8_t all[200][SHA256_LEN];
	for (size_t n = 0; n < 200; n++) {
		sha256(a, n, all[n]);
		sha256_init(&s);
		for (size_t i = 0; i < n; i++)
			sha256_update(&s, a + i, 1);
		sha256_final(&s, d2);
		CHECK(memcmp(all[n], d2, sizeof d2) == 0);
		for (size_t j = 0; j < n; j++)
			CHECK(memcmp(all[n], all[j], SHA256_LEN) != 0);
	}
	return CHECK_DONE();
}
