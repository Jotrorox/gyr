/* mote fuse's decoder, dumps and dry-run checks (docs/esp.md §14.7).
 *
 *   test_fuse STD      STD is the standard library (for the C3's manifest)
 *
 * The eFuse words here are worked out by hand from the positions of
 * esptool 4.8.1's espefuse/efuse_defs/esp32c3.yaml (a field's bit b of
 * its block is bit b % 32 of word b / 32), and the MAC's byte order from
 * its targets/esp32c3.py read_mac; none is copied from the code under
 * test. */

#include "check.h"
#include "diag.h"
#include "driver.h"
#include "flash_esp.h"
#include "fuse.h"
#include "manifest.h"
#include "resolve.h"
#include "types.h"

#include <stdlib.h>
#include <string.h>

/* A table by hand: three blocks of the C3 (BLOCK0, BLOCK1, BLOCK4 at
 * index 2) and some of its fields with esp32c3.yaml's numbers. */
static struct mf_efuse_field hand_fields[] = {
	{"WR_DIS", "", 0, MF_EF_UINT, 0, 32, -1, -1},
	{"RD_DIS", "", 0, MF_EF_UINT, 32, 7, 0, -1},
	{"SPI_BOOT_CRYPT_CNT", "", 0, MF_EF_PARITY, 82, 3, 4, -1},
	{"SECURE_BOOT_KEY_REVOKE0", "", 0, MF_EF_BOOL, 85, 1, 5, -1},
	{"KEY_PURPOSE_0", "", 0, MF_EF_PURPOSE, 88, 4, 8, -1},
	{"SECURE_BOOT_EN", "", 0, MF_EF_BOOL, 116, 1, 15, -1},
	{"MAC", "", 1, MF_EF_MAC, 0, 48, 20, -1},
	{"V_DIG_DBIAS20", "", 1, MF_EF_UINT, 157, 8, 20, -1},
	{"BLOCK_KEY0", "", 2, MF_EF_BYTES, 0, 256, 23, 0},
};

static struct mf_efuse hand;

static void hand_init(void)
{
	memset(&hand, 0, sizeof hand);
	hand.base = 0x60008800;
	hand.size = 0x200;
	hand.blocks[0] = (struct mf_efuse_block){"BLOCK0", 0x6000882C, 6, -1, -1, 0};
	hand.blocks[1] = (struct mf_efuse_block){"BLOCK1", 0x60008844, 6, 20, -1, 1};
	hand.blocks[2] = (struct mf_efuse_block){"BLOCK4", 0x6000889C, 8, 23, 0, 1};
	hand.nblocks = 3;
	hand.fields = hand_fields;
	hand.nfields = sizeof hand_fields / sizeof *hand_fields;
	static const char *const p[] = {"USER", "RESERVED", "", "", "XTS_AES_128_KEY", "HMAC_DOWN_ALL",
		"HMAC_DOWN_JTAG", "HMAC_DOWN_DIGITAL_SIGNATURE", "HMAC_UP", "SECURE_BOOT_DIGEST0",
		"SECURE_BOOT_DIGEST1", "SECURE_BOOT_DIGEST2", "", "", "", ""};
	for (int i = 0; i < 16; i++)
		hand.purposes[i] = p[i];
	hand.npurposes = 16;
}

static const struct mf_efuse_field *F(const char *name)
{
	const struct mf_efuse_field *f = fuse_field(&hand, name);
	CHECK(f != NULL);
	return f;
}

static int fmt_is(const char *name, const struct fuse_state *s, const char *want)
{
	fuse_value v;
	char buf[100];
	fuse_get(s, F(name), v);
	fuse_format(&hand, F(name), v, buf, sizeof buf);
	if (strcmp(buf, want))
		fprintf(stderr, "%s formats as '%s', not '%s'\n", name, buf, want);
	return !strcmp(buf, want);
}

/* The key digest of docs/esp.md §13.9 (checked with espsecure.py). */
static const uint8_t digest[32] = {
	0xa7, 0x82, 0xc2, 0x4a, 0x37, 0xfa, 0xc4, 0x3f, 0xca, 0x97, 0x7d, 0xcb, 0x61, 0xc5, 0x8b, 0xbc,
	0x7d, 0xa6, 0x62, 0xde, 0x1a, 0xd6, 0x64, 0x80, 0xfe, 0x16, 0xe3, 0xf5, 0x29, 0x1d, 0x50, 0xd6,
};

static void t_decode(void)
{
	struct fuse_state s;
	memset(&s, 0, sizeof s);
	/* KEY_PURPOSE_0 bits 88-91: word 2 bits 24-27 */
	s.w[0][2] = 0x09000000;
	CHECK(fuse_get32(&s, F("KEY_PURPOSE_0")) == 9);
	CHECK(fmt_is("KEY_PURPOSE_0", &s, "9 SECURE_BOOT_DIGEST0"));
	s.w[0][2] = 0x02000000;
	CHECK(fmt_is("KEY_PURPOSE_0", &s, "2 (unassigned)"));
	/* SECURE_BOOT_EN bit 116: word 3 bit 20 */
	s.w[0][3] = 0x00100000;
	CHECK(fuse_get32(&s, F("SECURE_BOOT_EN")) == 1);
	s.w[0][3] = 0x00200000;   /* bit 117, AGGRESSIVE_REVOKE: not this one */
	CHECK(fuse_get32(&s, F("SECURE_BOOT_EN")) == 0);
	/* SPI_BOOT_CRYPT_CNT bits 82-84: word 2 bits 18-20 */
	s.w[0][2] = 3u << 18;
	CHECK(fmt_is("SPI_BOOT_CRYPT_CNT", &s, "3 (even: off)"));
	s.w[0][2] = 7u << 18;
	CHECK(fmt_is("SPI_BOOT_CRYPT_CNT", &s, "7 (odd: on)"));
	/* V_DIG_DBIAS20 0x5a at bits 157-164, across words 4 and 5 of BLOCK1:
	 * value bit 1 is word 4 bit 30; bits 3, 4, 6 are word 5 bits 0, 1, 3 */
	s.w[1][4] = 1u << 30;
	s.w[1][5] = 0x0B;
	CHECK(fuse_get32(&s, F("V_DIG_DBIAS20")) == 0x5A);
	/* the other bits of both words set: word 4 bits 29 and 31 are value
	 * bits 0 and 2, so 0x5a becomes 0x5d; bits 5 and up of word 5 are not
	 * the field's */
	s.w[1][4] = 0xBFFFFFFFu;
	s.w[1][5] = 0xFFFFFFE0u | 0x0B;
	CHECK(fuse_get32(&s, F("V_DIG_DBIAS20")) == 0x5D);
	/* the MAC 34:85:18:01:02:03: read_mac packs ">II" of word 1, word 0 */
	s.w[1][0] = 0x18010203;
	s.w[1][1] = 0x00003485;
	CHECK(fmt_is("MAC", &s, "34:85:18:01:02:03"));
	/* a key block: its bytes in memory order, little-endian words */
	s.w[2][0] = 0x4ac282a7;
	s.w[2][7] = 0xd6501d29;
	fuse_value v;
	fuse_get(&s, F("BLOCK_KEY0"), v);
	CHECK(v[0] == 0xa7 && v[1] == 0x82 && v[3] == 0x4a && v[28] == 0x29 && v[31] == 0xd6);
	/* a put and a get again, the neighbours untouched */
	struct fuse_state t = s;
	fuse_value w;
	memset(w, 0, sizeof w);
	w[0] = 0xA5;
	fuse_put(&t, F("V_DIG_DBIAS20"), w);
	CHECK(fuse_get32(&t, F("V_DIG_DBIAS20")) == 0xA5);
	CHECK((t.w[1][4] & 0x1FFFFFFFu) == (s.w[1][4] & 0x1FFFFFFFu));
	CHECK((t.w[1][5] & ~0x1Fu) == (s.w[1][5] & ~0x1Fu));
	/* protect bits */
	memset(&s, 0, sizeof s);
	s.w[0][0] = 1u << 23;
	s.w[0][1] = 1u << 0;
	CHECK(fuse_wr_set(&hand, &s, 23) && !fuse_wr_set(&hand, &s, 8) && !fuse_wr_set(&hand, &s, -1));
	CHECK(fuse_rd_set(&hand, &s, 0) && !fuse_rd_set(&hand, &s, 1) && !fuse_rd_set(&hand, &s, 7));
	/* names in either case; a whole-block field names its block */
	CHECK(fuse_field(&hand, "secure_boot_en") == F("SECURE_BOOT_EN"));
	CHECK(fuse_field(&hand, "NO_SUCH") == NULL);
	CHECK(fuse_block(&hand, "block_key0") == 2 && fuse_block(&hand, "BLOCK1") == 1);
	CHECK(fuse_block(&hand, "MAC") == -1 && fuse_block(&hand, "BLOCK9") == -1);
}

static int parse_err(const char *text, const char *want)
{
	struct fuse_state s;
	char err[300] = "";
	int rc = fuse_dump_parse(&hand, text, strlen(text), &s, err, sizeof err);
	if (rc == 0 || !strstr(err, want))
		fprintf(stderr, "dump '%s': rc %d, '%s', not '%s'\n", text, rc, err, want);
	return rc != 0 && strstr(err, want);
}

#define B0 "BLOCK0 00000001 00000002 00000003 00000004 00000005 00000006\n"
#define B1 "BLOCK1 18010203 00003485 0 0 0 0\n"
#define B1OK "BLOCK1 18010203 00003485 00000000 00000000 00000000 00000000\n"
#define B4 "BLOCK4 4ac282a7 00000000 00000000 00000000 00000000 00000000 00000000 d6501d29\n"

static void t_dump(void)
{
	struct fuse_state s;
	char err[300];
	const char *ok = "# a comment\n\n" B0 B1OK "  \t\n" B4;
	CHECK(fuse_dump_parse(&hand, ok, strlen(ok), &s, err, sizeof err) == 0);
	CHECK(s.w[0][0] == 1 && s.w[0][5] == 6 && s.w[1][1] == 0x3485 && s.w[2][7] == 0xd6501d29);
	CHECK(parse_err(B0 B1 B4, "is not a word of eight hexadecimal digits"));
	CHECK(parse_err(B0 B4, "BLOCK1 is missing"));
	CHECK(parse_err(B0 B1OK B4 B0, "BLOCK0 a second time"));
	CHECK(parse_err(B0 B1OK B4 "BLOCK9 0\n", "'BLOCK9' is no block"));
	CHECK(parse_err("BLOCK0 00000001\n" B1OK B4, "BLOCK0 has 6 words, and the line 1"));
	CHECK(parse_err(B0 "BLOCK1 1 2 3 4 5 6 7\n", "not a word"));
	CHECK(parse_err(B0 "BLOCK1 00000001 00000002 00000003 00000004 00000005 00000006 00000007\n",
			"has 6 words, and the line more"));
	char longline[700];
	memset(longline, 'x', sizeof longline - 1);
	longline[sizeof longline - 1] = 0;
	CHECK(parse_err(longline, "longer than"));
	/* written and read again */
	FILE *f = tmpfile();
	CHECK(f != NULL);
	if (f) {
		char text[2000];
		fuse_dump_parse(&hand, ok, strlen(ok), &s, err, sizeof err);
		fuse_dump_write(f, &hand, &s, "ESP32-C3");
		rewind(f);
		size_t n = fread(text, 1, sizeof text, f);
		fclose(f);
		struct fuse_state r;
		CHECK(fuse_dump_parse(&hand, text, n, &r, err, sizeof err) == 0);
		CHECK(!memcmp(&r, &s, sizeof r));
		CHECK(!strncmp(text, "# mote fuse: ESP32-C3 eFuse\nBLOCK0 00000001 ", 44));
	}
}

static int value_is(const char *name, const char *text, int ok, const char *want_err)
{
	fuse_value v;
	char err[300] = "";
	int rc = fuse_parse_value(&hand, F(name), text, v, err, sizeof err);
	if ((rc == 0) != ok || (!ok && !strstr(err, want_err)))
		fprintf(stderr, "%s=%s: rc %d '%s'\n", name, text, rc, err);
	return (rc == 0) == ok && (ok || strstr(err, want_err));
}

static void t_values(void)
{
	fuse_value v;
	char err[300];
	CHECK(fuse_parse_value(&hand, F("KEY_PURPOSE_0"), "secure_boot_digest1", v, err, sizeof err) ==
	      0 && v[0] == 10);
	CHECK(fuse_parse_value(&hand, F("KEY_PURPOSE_0"), "0b1001", v, err, sizeof err) == 0 && v[0] == 9);
	CHECK(fuse_parse_value(&hand, F("WR_DIS"), "0x80000001", v, err, sizeof err) == 0 && v[0] == 1 &&
	      v[3] == 0x80);
	CHECK(fuse_parse_value(&hand, F("V_DIG_DBIAS20"), "255", v, err, sizeof err) == 0 && v[0] == 255);
	CHECK(value_is("V_DIG_DBIAS20", "256", 0, "is 8 bits wide, and 256 does not fit"));
	CHECK(value_is("KEY_PURPOSE_0", "2", 0, "2 is no key purpose"));
	CHECK(value_is("KEY_PURPOSE_0", "HMAC", 0, "or a key purpose"));
	CHECK(value_is("SECURE_BOOT_EN", "2", 0, "1 bit wide"));
	CHECK(value_is("SECURE_BOOT_EN", "0x", 0, "not a number"));
	CHECK(value_is("SECURE_BOOT_EN", "012a", 0, "not a number"));
	CHECK(value_is("WR_DIS", "99999999999999999999", 0, "not a number"));
	CHECK(fuse_parse_value(&hand, F("MAC"), "34:85:18:01:02:03", v, err, sizeof err) == 0 &&
	      v[0] == 0x03 && v[5] == 0x34);
	CHECK(value_is("MAC", "34:85:18:01:02", 0, "aa:bb:cc:dd:ee:ff"));
	CHECK(value_is("MAC", "34-85-18-01-02-03", 0, "aa:bb:cc:dd:ee:ff"));
	CHECK(value_is("BLOCK_KEY0", "a782", 0, "give 64 hexadecimal digits"));
	char hex[65];
	for (int i = 0; i < 32; i++)
		snprintf(hex + 2 * i, 3, "%02x", digest[i]);
	CHECK(fuse_parse_value(&hand, F("BLOCK_KEY0"), hex, v, err, sizeof err) == 0 &&
	      !memcmp(v, digest, 32));
	hex[5] = 'g';
	CHECK(value_is("BLOCK_KEY0", hex, 0, "not hexadecimal"));
}

static int nrefused;
static char refused[8][400];

static void on_refuse(void *ctx, const char *line)
{
	(void)ctx;
	if (nrefused < 8)
		snprintf(refused[nrefused], sizeof refused[0], "%s", line);
	nrefused++;
}

static int check_plan(const struct fuse_state *s, const char *name, uint32_t value, const char *want)
{
	struct fuse_plan p;
	fuse_value v;
	char err[200];
	memset(&p, 0, sizeof p);
	memset(v, 0, sizeof v);
	for (int i = 0; i < 4; i++)
		v[i] = (uint8_t)(value >> (8 * i));
	fuse_plan_add(&p, F(name), v, err, sizeof err);
	nrefused = 0;
	int n = fuse_check(&hand, s, &p, on_refuse, NULL);
	int ok = want ? n == 1 && strstr(refused[0], want) : n == 0;
	if (!ok)
		fprintf(stderr, "%s=%u: %d refusals, '%s', want '%s'\n", name, (unsigned)value, n,
			n ? refused[0] : "", want ? want : "none");
	return ok;
}

static void t_checks(void)
{
	struct fuse_state s;
	memset(&s, 0, sizeof s);
	s.w[0][2] = 0x04000000;   /* KEY_PURPOSE_0 4 */
	s.w[0][3] = 0x00100000;   /* SECURE_BOOT_EN */
	CHECK(check_plan(&s, "SECURE_BOOT_EN", 0, "from 1 to 0"));
	CHECK(check_plan(&s, "SECURE_BOOT_EN", 1, NULL));            /* no change */
	CHECK(check_plan(&s, "KEY_PURPOSE_0", 9, "value would have to be 13 (unassigned)"));
	CHECK(check_plan(&s, "KEY_PURPOSE_0", 5, NULL));             /* 0100 -> 0101 */
	s.w[0][0] = 1u << 8;                                        /* WR_DIS 8 */
	CHECK(check_plan(&s, "KEY_PURPOSE_0", 5, "write-protected by WR_DIS bit 8"));
	/* a key block: read-protected, then written (RS) */
	s.w[0][1] = 1;                                               /* RD_DIS 0 */
	CHECK(check_plan(&s, "BLOCK_KEY0", 1, "read-protected by RD_DIS bit 0"));
	s.w[0][1] = 0;
	CHECK(check_plan(&s, "BLOCK_KEY0", 1, NULL));                /* empty: may be written */
	s.w[2][0] = 0x10;
	CHECK(check_plan(&s, "BLOCK_KEY0", 0x11, "Reed-Solomon coded and written already"));
	s.w[0][0] |= 1u << 20;                                       /* BLOCK1's write protection */
	CHECK(check_plan(&s, "MAC", 1, "write-protected by WR_DIS bit 20"));
	/* the same field twice, and a full plan */
	struct fuse_plan p;
	fuse_value v;
	char err[200];
	memset(&p, 0, sizeof p);
	memset(v, 0, sizeof v);
	CHECK(fuse_plan_add(&p, F("MAC"), v, err, sizeof err) == 0);
	CHECK(fuse_plan_add(&p, F("MAC"), v, err, sizeof err) != 0 && strstr(err, "twice"));
	p.n = FUSE_MAX_CHANGES;
	CHECK(fuse_plan_add(&p, F("RD_DIS"), v, err, sizeof err) != 0 && strstr(err, "FUSE_MAX_CHANGES"));
}

static void t_digest(void)
{
	struct fuse_state s, a;
	struct fuse_plan p;
	char err[300];
	int chosen;
	memset(&s, 0, sizeof s);
	memset(&p, 0, sizeof p);
	CHECK(fuse_digest_plan(&hand, &s, 0, digest, -1, &p, &chosen, err, sizeof err) == 0);
	CHECK(chosen == 0 && p.n == 3);
	nrefused = 0;
	CHECK(fuse_check(&hand, &s, &p, on_refuse, NULL) == 0);
	fuse_apply(&s, &p, &a);
	/* the words esp32c3.yaml says: digest bytes a7 82 c2 4a in word 0,
	 * KEY_PURPOSE_0 9 at word 2 bits 24-27, WR_DIS bits 8 and 23 */
	CHECK(a.w[2][0] == 0x4ac282a7 && a.w[2][7] == 0xd6501d29);
	CHECK(a.w[0][2] == 0x09000000 && a.w[0][0] == 0x00800100 && a.w[0][1] == 0);
	FILE *f = tmpfile();
	if (f) {
		char out[4000];
		fuse_print_plan(f, &hand, &s, &p);
		rewind(f);
		size_t n = fread(out, 1, sizeof out - 1, f);
		out[n] = 0;
		fclose(f);
		CHECK(strstr(out, "  BLOCK0   word 0  0x6000882c  00000000 -> 00800100  sets 00800100\n"));
		CHECK(strstr(out, "  BLOCK4   word 0  0x6000889c  00000000 -> 4ac282a7  sets 4ac282a7\n"));
		CHECK(strstr(out, "WR_DIS bit 23 set: write-protected from then on: BLOCK4, BLOCK_KEY0\n"));
		CHECK(strstr(out, "KEY_PURPOSE_0: block 0 bit 88, 4 bits: 0 USER -> 9 SECURE_BOOT_DIGEST0"));
	}
	/* there already: nothing needed; another digest under the purpose: refused */
	memset(&p, 0, sizeof p);
	CHECK(fuse_digest_plan(&hand, &a, 0, digest, -1, &p, &chosen, err, sizeof err) == 1 && !p.n);
	uint8_t other[32];
	memcpy(other, digest, 32);
	other[0] ^= 1;
	CHECK(fuse_digest_plan(&hand, &a, 0, other, -1, &p, &chosen, err, sizeof err) == -1 &&
	      strstr(err, "already"));
	/* no free block (the table has one key block, and it is taken) */
	CHECK(fuse_digest_plan(&hand, &a, 1, digest, -1, &p, &chosen, err, sizeof err) == -1 &&
	      strstr(err, "no key block is free"));
	CHECK(fuse_digest_plan(&hand, &s, 1, digest, 3, &p, &chosen, err, sizeof err) == -1 &&
	      strstr(err, "no key block 3"));
	/* a plan that changes nothing */
	memset(&p, 0, sizeof p);
	fuse_value v;
	memset(v, 0, sizeof v);
	fuse_plan_add(&p, F("SECURE_BOOT_EN"), v, err, sizeof err);
	f = tmpfile();
	if (f) {
		char out[400];
		fuse_print_plan(f, &hand, &s, &p);
		rewind(f);
		size_t n = fread(out, 1, sizeof out - 1, f);
		out[n] = 0;
		fclose(f);
		CHECK(strstr(out, "SECURE_BOOT_EN: 0 already: no change\nthe burn would change nothing\n"));
	}
}

/* The C3's manifest table, loaded as mote loads it, against numbers typed
 * in from esp32c3.yaml and mem_definition.py. */
static void t_manifest(const char *std)
{
	struct opts o;
	struct program p;
	int loaded;
	memset(&o, 0, sizeof o);
	memset(&p, 0, sizeof p);
	o.cmd = CMD_CHECK;
	o.std = std;
	o.target = "esp32c3";
	o.need_part = 1;
	o.no_lock = 1;
	int ok = driver_front_end(&o, &p, &loaded);
	CHECK(ok && p.manifest && p.manifest->efuse);
	if (ok && p.manifest && p.manifest->efuse) {
		const struct mf_efuse *t = p.manifest->efuse;
		static const struct {
			const char *name;
			unsigned block, bit, width;
			int wr, rd;
		} want[] = {
			{"WR_DIS", 0, 0, 32, -1, -1},
			{"RD_DIS", 0, 32, 7, 0, -1},
			{"SOFT_DIS_JTAG", 0, 48, 3, 31, -1},
			{"SPI_BOOT_CRYPT_CNT", 0, 82, 3, 4, -1},
			{"SECURE_BOOT_KEY_REVOKE2", 0, 87, 1, 7, -1},
			{"KEY_PURPOSE_0", 0, 88, 4, 8, -1},
			{"KEY_PURPOSE_5", 0, 108, 4, 13, -1},
			{"SECURE_BOOT_EN", 0, 116, 1, 15, -1},
			{"SECURE_BOOT_AGGRESSIVE_REVOKE", 0, 117, 1, 16, -1},
			{"SECURE_VERSION", 0, 142, 16, 18, -1},
			{"MAC", 1, 0, 48, 20, -1},
			{"V_DIG_DBIAS20", 1, 157, 8, 20, -1},
			{"CUSTOM_MAC", 3, 200, 48, 22, -1},
			{"BLOCK_KEY0", 4, 0, 256, 23, 0},
			{"BLOCK_KEY5", 9, 0, 256, 28, 5},
			{"BLOCK_SYS_DATA2", 10, 0, 256, 29, 6},
		};
		CHECK(t->nblocks == 11 && t->nfields == 110 && t->base == 0x60008800);
		CHECK(t->blocks[0].addr == 0x6000882C && t->blocks[0].words == 6 && !t->blocks[0].rs);
		CHECK(t->blocks[1].addr == 0x60008844 && t->blocks[1].words == 6 && t->blocks[1].rs);
		CHECK(t->blocks[2].addr == 0x6000885C && t->blocks[10].addr == 0x6000895C);
		CHECK(t->blocks[4].wr == 23 && t->blocks[4].rd == 0 && t->blocks[10].rd == 6);
		for (size_t i = 0; i < sizeof want / sizeof *want; i++) {
			const struct mf_efuse_field *f = fuse_field(t, want[i].name);
			CHECK(f && f->block == want[i].block && f->bit == want[i].bit &&
			      f->width == want[i].width && f->wr == want[i].wr && f->rd == want[i].rd);
		}
		CHECK(!strcmp(t->purposes[9], "SECURE_BOOT_DIGEST0") && !strcmp(t->purposes[4],
			"XTS_AES_128_KEY") && !t->purposes[2][0]);
		CHECK(fuse_field(t, "MAC")->kind == MF_EF_MAC && fuse_field(t, "KEY_PURPOSE_3")->kind ==
		      MF_EF_PURPOSE && fuse_field(t, "SPI_BOOT_CRYPT_CNT")->kind == MF_EF_PARITY);
	}
	types_reset();
	program_free(&p);
}

/* flash_esp.c's guard (docs/esp.md §14.5): the eFuse windows of the C3
 * (DR_REG_EFUSE_BASE 0x60008800, 0x200 bytes) and the C6 (0x600B0800),
 * and the watchdog registers mote flash writes are outside them. */
static void t_guard(void)
{
	CHECK(esp_efuse_window(0x60008800) && esp_efuse_window(0x600089FC));
	CHECK(esp_efuse_window(0x600089D4));   /* EFUSE_CMD_REG of the C3 */
	CHECK(esp_efuse_window(0x600B0800) && esp_efuse_window(0x600B09FC));
	CHECK(!esp_efuse_window(0x600087FC) && !esp_efuse_window(0x60008A00));
	CHECK(!esp_efuse_window(0x600B07FC) && !esp_efuse_window(0x600B0A00));
	CHECK(!esp_efuse_window(0x600080A8) && !esp_efuse_window(0x60008090) &&
	      !esp_efuse_window(0x600080B0) && !esp_efuse_window(0x600080AC));   /* the C3's watchdogs */
	CHECK(!esp_efuse_window(0x600B1C18) && !esp_efuse_window(0x600B1C00) &&
	      !esp_efuse_window(0x600B1C20) && !esp_efuse_window(0x600B1C1C));   /* the C6's */
}

int main(int argc, char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: test_fuse STD\n");
		return 2;
	}
	hand_init();
	t_decode();
	t_dump();
	t_values();
	t_checks();
	t_digest();
	t_guard();
	t_manifest(argv[1]);
	return CHECK_DONE();
}
