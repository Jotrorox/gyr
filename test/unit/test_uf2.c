/* UF2 files and the boot ROM's CRC (docs/flash.md §9.1, docs/thumb.md §2):
 * the writer read back by the reader (addresses, data, the zero padding,
 * the family), each refusal of the reader (a magic, the family flag, a
 * block count, a misaligned or overlapping address, a payload size, a
 * length), CRC-32/MPEG-2's check value, the drive's checks (flash_uf2.c),
 * and — the plan's test — an image gyr builds for the RP2040, whose first
 * 256 bytes pass the boot ROM's CRC check, recomputed here by a second,
 * table-driven implementation; and the same blink for the RP2350, its
 * IMAGE_DEF block found and read by a reader of this file's own.
 *
 * usage: test_uf2 GYR BLINK.gyr (the image is built into a temporary
 * directory) */

#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE   /* macOS: mkdtemp */

#include "check.h"
#include "arena.h"
#include "uf2.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8), p[2] = (uint8_t)(v >> 16), p[3] = (uint8_t)(v >> 24);
}

/* A table-driven CRC-32/MPEG-2, independent of uf2.c's bitwise one. */
static uint32_t crc_table(const uint8_t *b, size_t n)
{
	static uint32_t t[256];
	if (!t[1])
		for (uint32_t i = 0; i < 256; i++) {
			uint32_t c = i << 24;
			for (int k = 0; k < 8; k++)
				c = c & 0x80000000u ? (c << 1) ^ 0x04C11DB7u : c << 1;
			t[i] = c;
		}
	uint32_t crc = 0xFFFFFFFFu;
	for (size_t i = 0; i < n; i++)
		crc = crc << 8 ^ t[(crc >> 24 ^ b[i]) & 0xFF];
	return crc;
}

static void test_crc(void)
{
	const uint8_t check[] = "123456789";
	CHECK(crc32_mpeg2(check, 9) == 0x0376E6E7u);   /* the catalogue's check value */
	CHECK(crc_table(check, 9) == 0x0376E6E7u);
	CHECK(crc32_mpeg2_more(crc32_mpeg2(check, 4), check + 4, 5) == 0x0376E6E7u);
	CHECK(crc32_mpeg2(check, 0) == 0xFFFFFFFFu);
}

static uint8_t image[1000];

static int read_err(const uint8_t *b, size_t n, const char *want)
{
	arena a = {0};
	struct uf2_file f;
	char err[300] = "";
	int rc = uf2_read(&a, b, n, &f, err, sizeof err);
	arena_free(&a);
	if (rc == 0 || !strstr(err, want)) {
		fprintf(stderr, "expected an error with '%s', got %d '%s'\n", want, rc, err);
		return 0;
	}
	return 1;
}

static void test_round_trip(void)
{
	for (uint32_t i = 0; i < sizeof image; i++)
		image[i] = (uint8_t)(i * 7 + 3);
	CHECK(uf2_count(1000) == 4 && uf2_count(256) == 1 && uf2_count(257) == 2);
	uint8_t blocks[4 * UF2_BLOCK];
	uf2_encode(blocks, 0x10000000, image, sizeof image, 0xE48BFF56);
	/* the fields as docs/flash.md §9.1 lists them */
	CHECK(get32(blocks) == 0x0A324655u && get32(blocks + 4) == 0x9E5D5157u);
	CHECK(get32(blocks + 8) == 0x2000 && get32(blocks + 12) == 0x10000000);
	CHECK(get32(blocks + 16) == 256 && get32(blocks + 20) == 0 && get32(blocks + 24) == 4);
	CHECK(get32(blocks + 28) == 0xE48BFF56u && get32(blocks + 508) == 0x0AB16F30u);
	CHECK(get32(blocks + 3 * UF2_BLOCK + 12) == 0x10000300 && get32(blocks + 3 * UF2_BLOCK + 20) == 3);
	arena a = {0};
	struct uf2_file f;
	char err[300];
	CHECK(uf2_read(&a, blocks, sizeof blocks, &f, err, sizeof err) == 0);
	CHECK(f.n == 4 && f.family == 0xE48BFF56u);
	for (uint32_t k = 0; k < f.n && k < 4; k++) {
		CHECK(f.blocks[k].addr == 0x10000000 + 256 * k);
		for (uint32_t j = 0; j < 256; j++) {
			uint32_t i = 256 * k + j;
			if (f.blocks[k].data[j] != (i < sizeof image ? image[i] : 0)) {
				CHECK(!"a data byte differs");
				break;
			}
		}
	}
	/* the block table */
	char *text = NULL;
	size_t len = 0;
	FILE *out = open_memstream(&text, &len);
	uf2_print(&f, "x.uf2", "rp2040", out);
	fclose(out);
	CHECK(strstr(text, "uf2 x.uf2: 4 blocks of 256 bytes, family 0xe48bff56 (rp2040)\n") == text);
	CHECK(strstr(text, "  0x10000000..0x10000400  blocks 0..3  crc32 0x") != NULL);
	free(text);
	arena_free(&a);

	/* each refusal */
	uint8_t bad[4 * UF2_BLOCK];
	memcpy(bad, blocks, sizeof bad);
	bad[UF2_BLOCK + 1] ^= 1;                      /* block 1's first magic */
	CHECK(read_err(bad, sizeof bad, "block 1: its magic numbers are not UF2's"));
	memcpy(bad, blocks, sizeof bad);
	put32(bad + 2 * UF2_BLOCK + 508, 0);           /* block 2's final magic */
	CHECK(read_err(bad, sizeof bad, "block 2: its magic"));
	memcpy(bad, blocks, sizeof bad);
	put32(bad + 8, 0);                             /* no family flag */
	CHECK(read_err(bad, sizeof bad, "block 0 has no family ID"));
	memcpy(bad, blocks, sizeof bad);
	put32(bad + 8, 0x2001);                        /* not main flash */
	CHECK(read_err(bad, sizeof bad, "flags 0x00002001"));
	memcpy(bad, blocks, sizeof bad);
	put32(bad + UF2_BLOCK + 24, 5);                /* a wrong block count */
	CHECK(read_err(bad, sizeof bad, "block 1 says it is block 1 of 5, and the file holds 4"));
	memcpy(bad, blocks, sizeof bad);
	put32(bad + 3 * UF2_BLOCK + 20, 2);            /* a wrong block number */
	CHECK(read_err(bad, sizeof bad, "block 3 says it is block 2 of 4"));
	memcpy(bad, blocks, sizeof bad);
	put32(bad + UF2_BLOCK + 12, 0x10000080);       /* misaligned */
	CHECK(read_err(bad, sizeof bad, "0x10000080, which is not 256-aligned"));
	memcpy(bad, blocks, sizeof bad);
	put32(bad + 2 * UF2_BLOCK + 12, 0x10000000);   /* overlapping block 1 */
	CHECK(read_err(bad, sizeof bad, "block 2 at 0x10000000 overlaps or comes before block 1"));
	memcpy(bad, blocks, sizeof bad);
	put32(bad + 16, 476);                          /* a payload size */
	CHECK(read_err(bad, sizeof bad, "block 0 carries 476 data bytes, not 256"));
	memcpy(bad, blocks, sizeof bad);
	put32(bad + UF2_BLOCK + 28, 0xE48BFF59u);      /* another family */
	CHECK(read_err(bad, sizeof bad, "block 1 is for family 0xe48bff59, and block 0 for 0xe48bff56"));
	CHECK(read_err(blocks, sizeof blocks - 1, "not a whole number of 512-byte UF2 blocks"));
	CHECK(read_err(blocks, 0, "0 bytes are not"));
}

/* The drive's checks: INFO_UF2.TXT's Board-ID, a forced drive, the copy. */
static void test_drive(const char *tmp)
{
	char d[600], p[700], err[600];
	snprintf(d, sizeof d, "%s/media/user/RPI-RP2", tmp);
	snprintf(p, sizeof p, "%s/media", tmp);
	mkdir(p, 0755);
	snprintf(p, sizeof p, "%s/media/user", tmp);
	mkdir(p, 0755);
	CHECK(mkdir(d, 0755) == 0);
	const char *boards[] = {"RPI-RP2", "RP2350"}, *parts[] = {"rp2040", "rp2350"};
	struct uf2_flash_opts o = {
		.volume = "RPI-RP2", .board = "RPI-RP2", .part = "rp2040", .root = tmp,
		.boards = boards, .parts = parts, .nparts = 2,
	};
	char path[700];
	CHECK(uf2_find_drive(&o, path, sizeof path, err, sizeof err) == 1);
	CHECK(!strcmp(path, d));
	int note = 1;
	CHECK(uf2_check_drive(&o, path, &note, err, sizeof err) == -1);
	CHECK(strstr(err, "has no INFO_UF2.TXT, so it is no boot ROM's drive") != NULL);
	snprintf(p, sizeof p, "%s/INFO_UF2.TXT", d);
	FILE *f = fopen(p, "w");
	fputs("UF2 Bootloader v1.0\nModel: Raspberry Pi RP2350\nBoard-ID: RP2350\n", f);
	fclose(f);
	CHECK(uf2_check_drive(&o, path, &note, err, sizeof err) == -1);
	CHECK(strstr(err, "is the rp2350 (Board-ID: RP2350 in its INFO_UF2.TXT), and the image is "
		      "for the rp2040 (Board-ID: RPI-RP2)") != NULL);
	f = fopen(p, "w");
	fputs("UF2 Bootloader v3.0\r\nModel: Raspberry Pi RP2\r\nBoard-ID: RPI-RP2\r\n", f);
	fclose(f);
	CHECK(uf2_check_drive(&o, path, &note, err, sizeof err) == 0 && note == 0);
	CHECK(uf2_copy(path, "x.uf2", image, 512, err, sizeof err) == 0);
	snprintf(p, sizeof p, "%s/x.uf2", d);
	struct stat st;
	CHECK(stat(p, &st) == 0 && st.st_size == 512);
	CHECK(uf2_wait_gone(path, 100, err, sizeof err) == -1);
	CHECK(strstr(err, "is still there 0.100 s after the copy") != NULL);
	/* a second drive of the name: which one is not guessed */
	snprintf(p, sizeof p, "%s/Volumes", tmp);
	mkdir(p, 0755);
	snprintf(p, sizeof p, "%s/Volumes/RPI-RP2", tmp);
	CHECK(mkdir(p, 0755) == 0);
	CHECK(uf2_find_drive(&o, path, sizeof path, err, sizeof err) == -1);
	CHECK(strstr(err, "2 drives named RPI-RP2 are mounted") != NULL);
	rmdir(p);
	/* a forced drive without INFO_UF2.TXT is taken, with a note */
	snprintf(p, sizeof p, "%s/plain", tmp);
	mkdir(p, 0755);
	o.drive = p;
	CHECK(uf2_find_drive(&o, path, sizeof path, err, sizeof err) == 1 && !strcmp(path, p));
	CHECK(uf2_check_drive(&o, path, &note, err, sizeof err) == 0 && note == 1);
	o.drive = "/nonexistent/drive";
	CHECK(uf2_find_drive(&o, path, sizeof path, err, sizeof err) == -1);
	CHECK(uf2_wait_gone("/nonexistent/drive", 1000, err, sizeof err) == 0);
	o.drive = NULL;
	o.root = "/nonexistent";
	CHECK(uf2_find_drive(&o, path, sizeof path, err, sizeof err) == 0);
}

/* The commands system() runs: sh's quoting, or cmd.exe's on Windows. */
#ifdef _WIN32
#define SH_BUILD(t) "\"\"%s\" build --target " t " -o \"%s\" \"%s\" >NUL\""
#define SH_RM_RF "rmdir /s /q \"%s\""
#else
#define SH_BUILD(t) "'%s' build --target " t " -o '%s' '%s' >/dev/null"
#define SH_RM_RF "rm -rf '%s'"
#endif

/* The image gyr builds for the RP2040: its first block is the start of
 * flash, and its first 256 bytes pass the boot ROM's check. */
static void test_built(const char *gyr, const char *blink, const char *tmp)
{
	char cmd[2000], file[700];
	snprintf(file, sizeof file, "%s/blink.uf2", tmp);
	snprintf(cmd, sizeof cmd, SH_BUILD("rp2040"), gyr, file, blink);
	CHECK(system(cmd) == 0);
	FILE *f = fopen(file, "rb");
	CHECK(f != NULL);
	if (!f)
		return;
	uint8_t b[UF2_BLOCK];
	size_t n = fread(b, 1, sizeof b, f);
	fclose(f);
	CHECK(n == UF2_BLOCK);
	CHECK(get32(b) == 0x0A324655u && get32(b + 12) == 0x10000000 && get32(b + 16) == 256);
	CHECK(get32(b + 28) == 0xE48BFF56u);
	const uint8_t *flash = b + 32;
	uint32_t crc = crc_table(flash, 252), stored = get32(flash + 252);
	printf("boot2: crc32 of bytes 0..251 0x%08x, bytes 252..255 0x%08x\n", crc, stored);
	CHECK(crc == stored);
	CHECK(flash[0] == 0x00 && flash[1] == 0xB5);   /* push {lr}: the second stage's first instruction */
}

/* The same blink built for the RP2350 (docs/thumb.md §2.1): family
 * 0xe48bff59, and the boot ROM's IMAGE_DEF found by a reader written
 * from the datasheet (§5.9.3, §5.9.5), not from gyr's: a block in the
 * first 4 KB, word-aligned, from the start marker 0xffffded3 through
 * items of one-byte sizes in words to the LAST item, whose size is the
 * items' words, then the link (0: the block alone) and the end marker
 * 0xab123579; the IMAGE_TYPE item (0x42) of an executable (1) for Arm
 * (0) on the RP2350 (1). The vector table comes before it. */
static void test_imagedef(const char *gyr, const char *blink, const char *tmp)
{
	char cmd[2000], file[700];
	snprintf(file, sizeof file, "%s/blink2350.uf2", tmp);
	snprintf(cmd, sizeof cmd, SH_BUILD("rp2350"), gyr, file, blink);
	CHECK(system(cmd) == 0);
	FILE *f = fopen(file, "rb");
	CHECK(f != NULL);
	if (!f)
		return;
	static uint8_t flash[4096];
	uint8_t b[UF2_BLOCK];
	uint32_t blocks = 0;
	while (fread(b, 1, sizeof b, f) == UF2_BLOCK) {
		CHECK(get32(b + 28) == 0xE48BFF59u);
		uint32_t at = get32(b + 12) - 0x10000000u, n = get32(b + 16);
		if (at < sizeof flash && n <= sizeof flash - at)
			memcpy(flash + at, b + 32, n);
		blocks++;
	}
	fclose(f);
	CHECK(blocks >= 1);
	uint32_t start = UINT32_MAX;
	for (uint32_t a = 0; a + 20 <= sizeof flash && start == UINT32_MAX; a += 4)
		if (get32(flash + a) == 0xFFFFDED3u)
			start = a;
	CHECK(start != UINT32_MAX);
	if (start == UINT32_MAX)
		return;
	uint32_t sp = get32(flash), reset = get32(flash + 4);
	CHECK(sp >> 28 == 2 && (reset & 1) && reset - 0x10000000u > start);   /* the vector table first */
	uint32_t a = start + 4, words = 0;
	int exe = 0, last = 0;
	while (a + 4 <= sizeof flash && !last) {
		uint32_t h = get32(flash + a);
		uint32_t type = h & 0x7F, size = (h >> 8) & 0xFF;
		if ((h & 0xFF) == 0xFF) {   /* LAST: a two-byte size, the items' words */
			CHECK(((h >> 8) & 0xFFFF) == words);
			last = 1;
			a += 4;
			break;
		}
		CHECK(!(h & 0x80) && size >= 1);   /* one-byte sizes */
		if (type == 0x42) {
			uint32_t flags = h >> 16;
			printf("imagedef: at 0x%03x, image type flags 0x%04x\n", start, flags);
			exe = (flags & 15) == 1 && ((flags >> 8) & 7) == 0 && ((flags >> 12) & 7) == 1;
		}
		words += size;
		a += 4 * (size ? size : 1);
	}
	CHECK(last && exe);
	CHECK(a + 8 <= sizeof flash && get32(flash + a) == 0 && get32(flash + a + 4) == 0xAB123579u);
}

int main(int argc, char **argv)
{
	const char *base = getenv("TMPDIR");
	char tmpl[600];
	snprintf(tmpl, sizeof tmpl, "%s/test_uf2.XXXXXX", base && *base ? base : "/tmp");
	char *dir = mkdtemp(tmpl);
	CHECK(dir != NULL);
	test_crc();
	test_round_trip();
	if (dir)
		test_drive(dir);
	if (argc == 3 && dir) {
		test_built(argv[1], argv[2], dir);
		test_imagedef(argv[1], argv[2], dir);
	} else
		CHECK(!"usage: test_uf2 GYR BLINK.gyr");
	if (dir) {
		char cmd[800];
		snprintf(cmd, sizeof cmd, SH_RM_RF, dir);
		CHECK(system(cmd) == 0);
	}
	return CHECK_DONE();
}
