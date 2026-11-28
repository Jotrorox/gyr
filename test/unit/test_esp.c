/* The ESP32 image, the partition table, MD5, SLIP and the ROM loader's
 * packets (docs/esp.md §10), and the fake ROM loader on a pseudo-terminal.
 *
 *   test_esp ROOT            the unit tests; ROOT is the repository (for
 *                            vendor/esp32c3/bootloader.bin)
 *   test_esp --serve [c3|c6] [opts]
 *                            the fake of fake_esp.h on a pty: prints the pty's
 *                            name, serves until SIGTERM, then writes its dump
 *                            and report
 *
 * --serve's options: --lines FILE (the line states mote appends, MOTE_ESP_LINES:
 * the fake then starts in the application), --app HEX (bytes the application
 * sends every 100 ms: a deferred log's records), --dump FILE (the flash from 0
 * to the highest byte written), --report FILE, --drop N, --bad N, --always-bad,
 * --stall N, --stuck ADDR, --no-security-info, --strapped (plugged in with
 * the BOOT button held: GPIO9 latched low, download mode from the start;
 * the report then says how the chip was reset), --magic HEX, --efuse DUMP (the
 * eFuse's read registers from a mote fuse dump; the report then counts eFuse
 * reads and the refused eFuse writes, docs/esp.md §14.7).
 *
 * Every expected byte here is worked out from Espressif's documentation
 * (docs/esp.md §0), not copied from the code under test. */

#define _XOPEN_SOURCE 700
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#else
#define _DEFAULT_SOURCE    /* glibc: cfmakeraw, which POSIX does not name */
#endif

#include "check.h"
#include "driver.h"
#include "esp_image.h"
#include "fake_esp.h"
#include "flash_esp.h"
#include "md5.h"
#include "sha256.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* ---- MD5: RFC 1321, A.5 ---------------------------------------------------------------- */

static int md5_is(const char *msg, const char *want)
{
	uint8_t d[MD5_LEN];
	char hex[33];
	md5(msg, strlen(msg), d);
	for (int i = 0; i < 16; i++)
		snprintf(hex + 2 * i, 3, "%02x", d[i]);
	return !strcmp(hex, want);
}

static void test_md5(void)
{
	CHECK(md5_is("", "d41d8cd98f00b204e9800998ecf8427e"));
	CHECK(md5_is("a", "0cc175b9c0f1b6a831c399e269772661"));
	CHECK(md5_is("abc", "900150983cd24fb0d6963f7d28e17f72"));
	CHECK(md5_is("message digest", "f96b697d7cb7938d525a2f31aaf161d0"));
	CHECK(md5_is("abcdefghijklmnopqrstuvwxyz", "c3fcd3d76192e4007dfb496cca67e13b"));
	CHECK(md5_is("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789",
		     "d174ab98d277d9f5a5611c2c9f419d9f"));
	CHECK(md5_is("1234567890123456789012345678901234567890123456789012345678901234567890"
		     "1234567890", "57edf4a22be3c955ac49da2e2107b67a"));
	/* in pieces of every size: the same digest */
	const char *m = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789"
			"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789"
			"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
	uint8_t whole[MD5_LEN], parts[MD5_LEN];
	size_t n = strlen(m);
	md5(m, n, whole);
	for (size_t step = 1; step < 70; step++) {
		struct md5 c;
		md5_init(&c);
		for (size_t at = 0; at < n; at += step)
			md5_update(&c, m + at, n - at < step ? n - at : step);
		md5_final(&c, parts);
		CHECK(!memcmp(whole, parts, MD5_LEN));
	}
}

/* ---- SLIP and packets (docs/esp.md §8.1, §8.2) ------------------------------------------ */

static void test_slip(void)
{
	static const uint8_t in[] = {0x01, 0xC0, 0xDB, 0x02};
	static const uint8_t want[] = {0xC0, 0x01, 0xDB, 0xDC, 0xDB, 0xDD, 0x02, 0xC0};
	uint8_t out[16];
	CHECK(slip_encode(in, sizeof in, out) == sizeof want && !memcmp(out, want, sizeof want));
	/* boot text, then the frame, an empty frame, then one with a bad escape */
	static const uint8_t line[] = {'E', 'S', 'P', '\n', 0xC0, 0x01, 0xDB, 0xDC, 0xDB, 0xDD, 0x02,
				       0xC0, 0xC0, 0xC0, 0x05, 0xDB, 0x00, 0xC0, 0x07, 0xC0};
	struct slip_dec d;
	int frames = 0, bad = 0;
	memset(&d, 0, sizeof d);
	for (size_t i = 0; i < sizeof line; i++) {
		int r = slip_feed(&d, line[i]);
		if (r == 1 && frames == 0)
			CHECK(d.n == 4 && !memcmp(d.buf, in, 4));
		if (r == 1 && frames == 1)
			CHECK(d.n == 1 && d.buf[0] == 0x07);
		frames += r == 1;
		bad += r == -1;
	}
	CHECK(frames == 2 && bad == 1);
	/* a frame longer than ESP_MAX_FRAME is dropped, and the next one read */
	memset(&d, 0, sizeof d);
	CHECK(slip_feed(&d, 0xC0) == 0);
	for (int i = 0; i < ESP_MAX_FRAME + 10; i++)
		CHECK(slip_feed(&d, 0x11) == 0);
	CHECK(slip_feed(&d, 0xC0) == -1);
	CHECK(slip_feed(&d, 0x22) == 0 && slip_feed(&d, 0xC0) == 1 && d.n == 1 && d.buf[0] == 0x22);

	/* SYNC: 00 08, 36 bytes, no checksum, 07 07 12 20 and 32 x 55 */
	uint8_t sync[36] = {0x07, 0x07, 0x12, 0x20}, pkt[64];
	memset(sync + 4, 0x55, 32);
	CHECK(esp_command(pkt, ESP_SYNC, sync, 36, 0) == 44);
	static const uint8_t head[] = {0x00, 0x08, 0x24, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0x07, 0x12, 0x20};
	CHECK(!memcmp(pkt, head, sizeof head) && pkt[12] == 0x55 && pkt[43] == 0x55);
	/* FLASH_DATA's checksum: 0xEF ^ 1 ^ 2 ^ 4 = 0xE8, in the header little-endian */
	static const uint8_t data[] = {1, 2, 4};
	CHECK(esp_checksum(data, 3) == 0xE8 && esp_checksum(data, 0) == 0xEF);
	CHECK(esp_command(pkt, ESP_FLASH_DATA, data, 3, 0xE8) == 11);
	static const uint8_t fd[] = {0x00, 0x03, 0x03, 0x00, 0xE8, 0x00, 0x00, 0x00, 1, 2, 4};
	CHECK(!memcmp(pkt, fd, sizeof fd));
	CHECK(!strcmp(esp_command_name(0x13), "SPI_FLASH_MD5") && !strcmp(esp_command_name(0x0D), "SPI_ATTACH"));
	CHECK(!strcmp(esp_command_name(0x02), "FLASH_BEGIN") && !strcmp(esp_command_name(0x04), "FLASH_END"));
	CHECK(!strcmp(esp_command_name(0x09), "WRITE_REG") && !strcmp(esp_command_name(0x0B), "SPI_SET_PARAMS"));
	CHECK(!strcmp(esp_command_name(0x14), "GET_SECURITY_INFO") && !strcmp(esp_command_name(0x77), "a command"));
	CHECK(strstr(esp_rom_error(0x07), "CRC") && strstr(esp_rom_error(0x08), "write"));
	CHECK(strstr(esp_rom_error(0x05), "invalid") && strstr(esp_rom_error(0x06), "act"));
	CHECK(strstr(esp_rom_error(0x09), "read error") && strstr(esp_rom_error(0x0A), "length"));
	CHECK(strstr(esp_rom_error(0x0B), "eflate") && strstr(esp_rom_error(0x55), "not name"));
	/* esptool's USBJTAGSerialReset and HardReset(uses_usb), reset.py */
	static const struct esp_line_step enter[] = {{0, 0, 100}, {1, 0, 100}, {1, 1, 0}, {0, 1, 100}, {0, 0, 0}};
	static const struct esp_line_step run[] = {{0, 1, 200}, {0, 0, 200}};
	CHECK(esp_enter_nsteps == 5 && !memcmp(esp_enter_steps, enter, sizeof enter));
	CHECK(esp_run_nsteps == 2 && !memcmp(esp_run_steps, run, sizeof run));
}

/* ---- the chips (docs/esp.md §1) --------------------------------------------------------- */

static void test_chips(void)
{
	const struct esp_chip *c3 = esp_chip_by_name("esp32c3"), *c6 = esp_chip_by_name("esp32c6");
	const char *t;
	CHECK(c3 && c6 && c3->chip_id == 5 && c6->chip_id == 13 && !esp_chip_by_name("esp32"));
	CHECK(esp_chip_by_id(5) == c3 && esp_chip_by_id(13) == c6 && !esp_chip_by_id(9));
	CHECK(esp_chip_by_magic(0x6921506F, &t) == c3 && esp_chip_by_magic(0x1B31506F, &t) == c3);
	CHECK(esp_chip_by_magic(0x4881606F, &t) == c3 && esp_chip_by_magic(0x4361606F, &t) == c3);
	CHECK(esp_chip_by_magic(0x2CE0806F, &t) == c6 && !strcmp(t, "ESP32-C6"));
	CHECK(!esp_chip_by_magic(0x00F01D83, &t) && t && !strcmp(t, "ESP32"));
	CHECK(!esp_chip_by_magic(0x7C41A06F, &t) && t && !strcmp(t, "ESP32-C2"));
	CHECK(!esp_chip_by_magic(0x12345678, &t) && !t);
	CHECK(esp_chip_by_security_id(5, &t) == c3 && esp_chip_by_security_id(13, &t) == c6);
	CHECK(!esp_chip_by_security_id(9, &t) && t && !strcmp(t, "ESP32-S3"));
	CHECK(!esp_chip_by_security_id(77, &t) && !t && !esp_chip_by_security_id(0x10005, &t));
	uint8_t v;
	CHECK(esp_parse_mode("qio", &v) == 0 && v == 0 && esp_parse_mode("dout", &v) == 0 && v == 3);
	CHECK(esp_parse_mode("spi", &v) != 0 && esp_parse_freq("80m", &v) == 0 && v == ESP_FREQ_80M);
	CHECK(esp_parse_size("16MB", &v) == 0 && v == 4 && esp_parse_size("3MB", &v) != 0);
	CHECK(esp_size_bytes(ESP_SIZE_4MB) == 4u << 20 && esp_size_bytes(9) == 0);
	CHECK(esp_freq_mhz(ESP_FREQ_26M) == 26 && esp_freq_mhz(7) == 0 && !strcmp(esp_mode_name(9), "?"));
	/* byte 3: size code high, frequency code low; the C3's 80 MHz is 0xF, the C6's 0 */
	struct esp_flash_cfg f = ESP_FLASH_DEFAULT;
	CHECK(esp_size_freq_byte(c3, &f) == 0x2F && esp_size_freq_byte(c6, &f) == 0x20);
	f.freq = ESP_FREQ_26M;
	f.size = ESP_SIZE_16MB;
	CHECK(esp_size_freq_byte(c3, &f) == 0x41 && esp_size_freq_byte(c6, &f) == -1);
	char text[48];
	esp_flash_text(&f, text, sizeof text);
	CHECK(!strcmp(text, "dio 26 MHz 16 MB"));
}

/* ---- the image (docs/esp.md §2) --------------------------------------------------------- */

static uint32_t rd32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static int all(const uint8_t *b, size_t from, size_t to, uint8_t v)
{
	for (size_t i = from; i < to; i++)
		if (b[i] != v)
			return 0;
	return 1;
}

static void dump_to(const struct esp_image *im, char *buf, size_t n)
{
	FILE *f = tmpfile();
	memset(buf, 0, n);
	esp_image_print(im, "x.bin", f);
	rewind(f);
	size_t k = fread(buf, 1, n - 1, f);
	buf[k] = 0;
	fclose(f);
}

/* The ESP32-C3: one RAM segment of 5 bytes and one in IROM of 16.
 *
 *   0x00000  header, 24 bytes
 *   0x00018  segment 0: 0x3FC80000, 8 bytes (5 padded to 8)       data at 0x00020
 *   0x00028  the padding segment: address 0. IROM's data must land at an
 *            offset congruent to 0x42000020, 0x20 mod 0x10000: with this
 *            header at 0x28 and the next at 0x30 + L, L = (0x20 - 0x38)
 *            mod 0x10000 = 0xFFE8                                  data at 0x00030
 *   0x10018  segment 2: 0x42000020, 16 bytes                       data at 0x10020
 *   0x10030  zeros to 0x1003E; checksum at 0x1003F:
 *            0xEF ^ (1^2^3^4^5 = 1) ^ (16 x 0xA5 = 0) = 0xEE
 *   0x10040  SHA-256 of the 0x10040 bytes before; 0x10060 bytes in all */
static void test_image_c3(void)
{
	static const uint8_t ram[5] = {1, 2, 3, 4, 5};
	uint8_t rom[16];
	memset(rom, 0xA5, sizeof rom);
	struct esp_image_spec s = {
		.chip = esp_chip_by_name("esp32c3"), .entry = 0x42000020, .flash = ESP_FLASH_DEFAULT,
		.min_rev = 3, .max_rev = ESP_REV_ANY, .nseg = 2,
	};
	/* the mapped one given first: the writer puts the RAM segment before it */
	s.seg[0] = (struct esp_segment){.addr = 0x42000020, .data = rom, .len = 16};
	s.seg[1] = (struct esp_segment){.addr = 0x3FC80000, .data = ram, .len = 5};
	arena a = {0};
	char err[300];
	uint32_t len = 0;
	uint8_t *b = esp_image_write(&a, &s, &len, err, sizeof err);
	CHECK(b && len == 0x10060);
	if (!b || len != 0x10060)
		return;
	static const uint8_t header[24] = {
		0xE9, 3, 0x02, 0x2F,     /* magic, 3 segments, dio, 4 MB | 80 MHz */
		0x20, 0x00, 0x00, 0x42,  /* entry */
		0xEE, 0, 0, 0,           /* WP pin disabled, drive settings */
		0x05, 0x00,              /* chip ID 5 */
		0x03,                    /* the C3's old field: the minor revision */
		0x03, 0x00, 0xFF, 0xFF,  /* revisions 0.03 to any */
		0, 0, 0, 0, 0x01,        /* reserved; hash appended */
	};
	CHECK(!memcmp(b, header, 24));
	CHECK(rd32(b + 0x18) == 0x3FC80000 && rd32(b + 0x1C) == 8);
	CHECK(!memcmp(b + 0x20, ram, 5) && all(b, 0x25, 0x28, 0));
	CHECK(rd32(b + 0x28) == 0 && rd32(b + 0x2C) == 0xFFE8 && all(b, 0x30, 0x10018, 0));
	CHECK(rd32(b + 0x10018) == 0x42000020 && rd32(b + 0x1001C) == 16);
	CHECK(all(b, 0x10020, 0x10030, 0xA5) && all(b, 0x10030, 0x1003F, 0));
	CHECK(b[0x1003F] == 0xEE);
	uint8_t dg[SHA256_LEN];
	sha256(b, 0x10040, dg);
	CHECK(!memcmp(b + 0x10040, dg, SHA256_LEN));

	/* read back, field by field */
	static struct esp_image im;
	CHECK(esp_image_read(b, len, &im, err, sizeof err) == 0 && esp_image_ok(&im));
	CHECK(im.chip == s.chip && im.chip_id == 5 && im.mode == 2 && im.size_freq == 0x2F);
	CHECK(im.entry == 0x42000020 && im.wp_pin == 0xEE && im.min_rev_old == 3);
	CHECK(im.min_rev == 3 && im.max_rev == 0xFFFF && im.hash_appended == 1 && im.nseg == 3);
	CHECK(im.seg[0].kind == ESP_SEG_LOADED && im.seg[0].file_off == 0x20 && im.seg[0].len == 8);
	CHECK(im.seg[1].kind == ESP_SEG_PAD && im.seg[1].len == 0xFFE8);
	CHECK(im.seg[2].kind == ESP_SEG_IROM && im.seg[2].file_off == 0x10020 && im.seg[2].len == 16);
	CHECK(im.checksum_at == 0x1003F && im.checksum == 0xEE && im.len == 0x10060 && !im.trailing);
	char text[1200];
	dump_to(&im, text, sizeof text);
	CHECK(strstr(text, "x.bin: ESP image for the ESP32-C3 (chip ID 5), 3 segments, 65632 bytes\n"));
	CHECK(strstr(text, "flash dio, 80 MHz, 4 MB (bytes 2-3: 02 2f); entry 0x42000020; revisions "
			   "0.03 to any (byte 14: 3)\n"));
	CHECK(strstr(text, "segment 1: padding      65512 bytes at 0x000030\n"));
	CHECK(strstr(text, "segment 2: 0x42000020      16 bytes at 0x010020  mapped (IROM)\n"));
	CHECK(strstr(text, "checksum 0xee (ok)\n") && strstr(text, " (ok)\n"));

	/* what follows the image is counted; a wrong checksum or digest is seen */
	uint8_t *c = arena_alloc(&a, len + 3);
	memcpy(c, b, len);
	memset(c + len, 0xFF, 3);
	CHECK(esp_image_read(c, len + 3, &im, err, sizeof err) == 0 && im.trailing == 3 && esp_image_ok(&im));
	c[0x21] ^= 0x10;
	CHECK(esp_image_read(c, len, &im, err, sizeof err) == 0 && !esp_image_ok(&im));
	CHECK(im.checksum == 0xEE && im.checksum_calc == 0xFE);
	dump_to(&im, text, sizeof text);
	CHECK(strstr(text, "checksum 0xee (the image's is 0xfe)") && strstr(text, " (the image's is "));
	c[0x21] ^= 0x10;
	c[len - 1] ^= 1;
	CHECK(esp_image_read(c, len, &im, err, sizeof err) == 0 && !esp_image_ok(&im));
	CHECK(im.checksum == im.checksum_calc);
	c[len - 1] ^= 1;

	/* the bootloader's flash bytes: set, and the digest made again */
	CHECK(esp_image_set_flash(c, len, 0, 0x1F, err, sizeof err) == 0 && c[2] == 0 && c[3] == 0x1F);
	CHECK(esp_image_read(c, len, &im, err, sizeof err) == 0 && esp_image_ok(&im));
	CHECK(memcmp(c + 0x10040, b + 0x10040, 32) != 0 && !memcmp(c + 4, b + 4, 0x10040 - 4));
	dump_to(&im, text, sizeof text);
	CHECK(strstr(text, "flash qio, 80 MHz, 2 MB (bytes 2-3: 00 1f)"));
	CHECK(esp_image_set_flash(c, 10, 0, 0, err, sizeof err) != 0);

	/* the reader's refusals */
	memcpy(c, b, len);
	c[0] = 0xEA;
	CHECK(esp_image_read(c, len, &im, err, sizeof err) != 0 && strstr(err, "magic"));
	c[0] = 0xE9;
	CHECK(esp_image_read(c, 23, &im, err, sizeof err) != 0 && strstr(err, "header"));
	c[1] = 0;
	CHECK(esp_image_read(c, len, &im, err, sizeof err) != 0 && strstr(err, "ESP_IMAGE_MAX_SEGMENTS"));
	c[1] = 17;
	CHECK(esp_image_read(c, len, &im, err, sizeof err) != 0 && strstr(err, "17 segments"));
	c[1] = 3;
	c[23] = 2;
	CHECK(esp_image_read(c, len, &im, err, sizeof err) != 0 && strstr(err, "byte 23"));
	c[23] = 1;
	c[0x1C] = 6;   /* a length that is not a multiple of 4 */
	CHECK(esp_image_read(c, len, &im, err, sizeof err) != 0 && strstr(err, "multiple of 4"));
	c[0x1C] = 8;
	CHECK(esp_image_read(c, 0x1C, &im, err, sizeof err) != 0 && strstr(err, "header of segment 0"));
	CHECK(esp_image_read(c, 0x8000, &im, err, sizeof err) != 0 && strstr(err, "segment 1"));
	CHECK(esp_image_read(c, 0x10030, &im, err, sizeof err) != 0 && strstr(err, "checksum"));
	CHECK(esp_image_read(c, 0x10050, &im, err, sizeof err) != 0 && strstr(err, "SHA-256"));
	c[0x2C] = 0xE4;   /* the padding 4 bytes shorter: IROM no longer congruent */
	memmove(c + 0x10014, c + 0x10018, 24);
	CHECK(esp_image_read(c, len, &im, err, sizeof err) != 0 && strstr(err, "not congruent"));
	/* a chip ID mote does not know: read, nothing mapped */
	memcpy(c, b, len);
	c[12] = 9;
	CHECK(esp_image_read(c, len, &im, err, sizeof err) == 0 && !im.chip && im.seg[2].kind == ESP_SEG_LOADED);
	dump_to(&im, text, sizeof text);
	CHECK(strstr(text, "chip ID 9, which mote does not know"));
	c[2] = 7;
	c[3] = 0xEE;
	c[23] = 0;
	CHECK(esp_image_read(c, len, &im, err, sizeof err) == 0 && im.trailing == 32);
	dump_to(&im, text, sizeof text);
	CHECK(strstr(text, "mode 0x07, frequency code 0xe, size code 0xe") && strstr(text, "no sha256 appended"));
	CHECK(strstr(text, "(32 more follow)"));
	arena_free(&a);
}

/* The ESP32-C6: chip ID 13, 80 MHz coded 0, the major revision in byte 14,
 * DROM at 0x42800000. A RAM segment, one in IROM and one in DROM, 4 bytes
 * each, given as DROM, RAM, IROM:
 *
 *   0x00018  0x40800000, 4 bytes                                   data at 0x00020
 *   0x00024  padding: L = (0x20 - 0x34) mod 0x10000 = 0xFFEC       data at 0x0002C
 *   0x10018  0x42000020 (IROM), 4 bytes                            data at 0x10020
 *   0x10024  padding: L = (0x40 - 0x34) = 0xC                      data at 0x1002C
 *   0x10038  0x42800040 (DROM), 4 bytes                            data at 0x10040
 *   0x10044  zeros; checksum at 0x1004F: 0xEF ^ (AA^BB^CC^DD = 0)
 *            ^ (11^22^33^44 = 0x44) ^ (DE^AD^BE^EF = 0x22) = 0x89
 *   0x10050  SHA-256; 0x10070 bytes in all */
static void test_image_c6(void)
{
	static const uint8_t ram[4] = {0xAA, 0xBB, 0xCC, 0xDD}, irom[4] = {0x11, 0x22, 0x33, 0x44};
	static const uint8_t drom[4] = {0xDE, 0xAD, 0xBE, 0xEF};
	struct esp_image_spec s = {
		.chip = esp_chip_by_name("esp32c6"), .entry = 0x42000020, .flash = ESP_FLASH_DEFAULT,
		.min_rev = 101, .max_rev = 199, .nseg = 3,
	};
	s.seg[0] = (struct esp_segment){.addr = 0x42800040, .data = drom, .len = 4};
	s.seg[1] = (struct esp_segment){.addr = 0x40800000, .data = ram, .len = 4};
	s.seg[2] = (struct esp_segment){.addr = 0x42000020, .data = irom, .len = 4};
	arena a = {0};
	char err[300], text[1200];
	uint32_t len = 0;
	uint8_t *b = esp_image_write(&a, &s, &len, err, sizeof err);
	CHECK(b && len == 0x10070);
	if (!b || len != 0x10070)
		return;
	static const uint8_t header[24] = {
		0xE9, 5, 0x02, 0x20,     /* 5 segments, dio, 4 MB | 80 MHz as the C6 codes it */
		0x20, 0x00, 0x00, 0x42, 0xEE, 0, 0, 0,
		0x0D, 0x00,              /* chip ID 13 */
		0x01,                    /* the major revision */
		0x65, 0x00, 0xC7, 0x00,  /* revisions 1.01 to 1.99 */
		0, 0, 0, 0, 0x01,
	};
	CHECK(!memcmp(b, header, 24));
	CHECK(rd32(b + 0x18) == 0x40800000 && rd32(b + 0x1C) == 4 && !memcmp(b + 0x20, ram, 4));
	CHECK(rd32(b + 0x24) == 0 && rd32(b + 0x28) == 0xFFEC && all(b, 0x2C, 0x10018, 0));
	CHECK(rd32(b + 0x10018) == 0x42000020 && rd32(b + 0x1001C) == 4 && !memcmp(b + 0x10020, irom, 4));
	CHECK(rd32(b + 0x10024) == 0 && rd32(b + 0x10028) == 0xC && all(b, 0x1002C, 0x10038, 0));
	CHECK(rd32(b + 0x10038) == 0x42800040 && rd32(b + 0x1003C) == 4 && !memcmp(b + 0x10040, drom, 4));
	CHECK(all(b, 0x10044, 0x1004F, 0) && b[0x1004F] == 0x89);
	uint8_t dg[SHA256_LEN];
	sha256(b, 0x10050, dg);
	CHECK(!memcmp(b + 0x10050, dg, SHA256_LEN));
	static struct esp_image im;
	CHECK(esp_image_read(b, len, &im, err, sizeof err) == 0 && esp_image_ok(&im));
	CHECK(im.chip == s.chip && im.chip_id == 13 && im.nseg == 5 && im.min_rev == 101 && im.max_rev == 199);
	CHECK(im.seg[2].kind == ESP_SEG_IROM && im.seg[4].kind == ESP_SEG_DROM && im.seg[4].file_off == 0x10040);
	dump_to(&im, text, sizeof text);
	CHECK(strstr(text, "for the ESP32-C6 (chip ID 13), 5 segments, 65648 bytes"));
	CHECK(strstr(text, "flash dio, 80 or 40 MHz, 4 MB (bytes 2-3: 02 20)") &&
	      strstr(text, "revisions 1.01 to 1.99 (byte 14: 1)"));
	CHECK(strstr(text, "segment 4: 0x42800040       4 bytes at 0x010040  mapped (DROM)"));
	arena_free(&a);
}

/* The padding rule's corners and the writer's refusals. */
static void test_image_rules(void)
{
	uint8_t d[8] = {0};
	arena a = {0};
	char err[300];
	uint32_t len = 0;
	static struct esp_image im;
	struct esp_image_spec s = {.chip = esp_chip_by_name("esp32c3"), .flash = ESP_FLASH_DEFAULT,
				   .max_rev = ESP_REV_ANY, .nseg = 1};
	/* IROM at ...20 right after the header: its data is at 0x20, no padding */
	s.seg[0] = (struct esp_segment){.addr = 0x42010020, .data = d, .len = 8};
	uint8_t *b = esp_image_write(&a, &s, &len, err, sizeof err);
	CHECK(b && b[1] == 1 && rd32(b + 0x18) == 0x42010020 && len == 0x30 + 32);
	/* at ...28 the padding would be empty (0x28 - 0x28): a whole page instead */
	s.seg[0].addr = 0x42000028;
	b = esp_image_write(&a, &s, &len, err, sizeof err);
	CHECK(b && b[1] == 2 && rd32(b + 0x1C) == 0x10000 && rd32(b + 0x10020) == 0x42000028);
	CHECK(b && esp_image_read(b, len, &im, err, sizeof err) == 0 && im.seg[1].file_off == 0x10028);
	/* DROM then IROM on the C3: 0x3C000020 lands at 0x20, 0x42000020 a page on */
	s.nseg = 2;
	s.seg[0] = (struct esp_segment){.addr = 0x42000020, .data = d, .len = 8};
	s.seg[1] = (struct esp_segment){.addr = 0x3C000020, .data = d, .len = 8};
	b = esp_image_write(&a, &s, &len, err, sizeof err);
	CHECK(b && esp_image_read(b, len, &im, err, sizeof err) == 0 && im.nseg == 3);
	CHECK(im.seg[0].kind == ESP_SEG_DROM && im.seg[0].file_off == 0x20 && im.seg[2].kind == ESP_SEG_IROM &&
	      im.seg[2].file_off == 0x10020 && im.seg[1].len == 0x10020 - 0x28 - 16);
	/* refusals */
	s.seg[1].addr = 0x42000100;   /* the same 64 KB page as 0x42000020 */
	CHECK(!esp_image_write(&a, &s, &len, err, sizeof err) && strstr(err, "share a 64 KB page"));
	s.seg[1].addr = 0x42010002;
	CHECK(!esp_image_write(&a, &s, &len, err, sizeof err) && strstr(err, "multiple of 4"));
	s.seg[1].addr = 0x00001000;
	CHECK(!esp_image_write(&a, &s, &len, err, sizeof err) && strstr(err, "would not be loaded"));
	s.seg[1].addr = 0x3FC80000;
	s.seg[1].len = 0;
	CHECK(!esp_image_write(&a, &s, &len, err, sizeof err) && strstr(err, "0 bytes"));
	s.nseg = 0;
	CHECK(!esp_image_write(&a, &s, &len, err, sizeof err) && strstr(err, "needs a segment"));
	s.nseg = 17;
	CHECK(!esp_image_write(&a, &s, &len, err, sizeof err) && strstr(err, "17 segments"));
	/* nine mapped segments need nine paddings: 18 */
	s.nseg = 9;
	for (uint32_t i = 0; i < 9; i++)
		s.seg[i] = (struct esp_segment){.addr = 0x42000040 + i * 0x20000, .data = d, .len = 8};
	CHECK(!esp_image_write(&a, &s, &len, err, sizeof err) && strstr(err, "with the padding"));
	s.nseg = 1;
	s.chip = esp_chip_by_name("esp32c6");
	s.flash.freq = ESP_FREQ_26M;
	CHECK(!esp_image_write(&a, &s, &len, err, sizeof err) && strstr(err, "26m"));
	arena_free(&a);
}

/* Espressif's own image: the second-stage bootloader in vendor/. This
 * reader finds its checksum and its SHA-256 right, and md5.c gives the
 * digest md5(1) gave when the file was fetched (vendor/esp32c3/README.md). */
static void test_vendor(const char *root)
{
	char path[2048], err[300];
	static uint8_t b[0x8000];
	static struct esp_image im;
	snprintf(path, sizeof path, "%s/vendor/esp32c3/bootloader.bin", root);
	FILE *f = fopen(path, "rb");
	CHECK(f != NULL);
	if (!f)
		return;
	size_t n = fread(b, 1, sizeof b, f);
	fclose(f);
	CHECK(n == 11776);
	CHECK(esp_image_read(b, n, &im, err, sizeof err) == 0 && esp_image_ok(&im));
	CHECK(im.chip == esp_chip_by_name("esp32c3") && im.nseg == 3 && im.hash_appended && !im.trailing);
	CHECK(im.mode == ESP_MODE_DIO && im.size_freq == 0x1F && im.entry == 0x403CE000);
	uint8_t dg[MD5_LEN];
	static const uint8_t want[MD5_LEN] = {0xf2, 0x51, 0x09, 0x7c, 0xd3, 0x91, 0x36, 0x05,
					      0xa1, 0x2d, 0xfd, 0xac, 0xf4, 0xc2, 0xb9, 0x81};
	md5(b, n, dg);
	CHECK(!memcmp(dg, want, MD5_LEN));
	/* its flash size set to 4 MB, as mote flash does: still an image that holds */
	CHECK(esp_image_set_flash(b, n, ESP_MODE_DIO, 0x2F, err, sizeof err) == 0);
	CHECK(esp_image_read(b, n, &im, err, sizeof err) == 0 && esp_image_ok(&im) && im.size_freq == 0x2F);
}

/* The entry the backend's flash will call (docs/esp.md §12): a project's
 * plan with the application handed over in memory, as a dry run. */
static void test_project(const char *root)
{
	static const uint8_t code[8] = {0x13, 0, 0, 0, 0x6f, 0, 0, 0};
	struct esp_image_spec s = {
		.chip = esp_chip_by_name("esp32c3"), .entry = 0x40380000, .flash = ESP_FLASH_DEFAULT,
		.max_rev = ESP_REV_ANY, .nseg = 1,
	};
	s.seg[0] = (struct esp_segment){.addr = 0x40380000, .data = code, .len = 8};
	arena a = {0};
	char err[300], dir[2048], fmt[2100];
	uint32_t len = 0;
	uint8_t *b = esp_image_write(&a, &s, &len, err, sizeof err);
	CHECK(b && len == 0x30 + 32);
	struct opts o = {.cmd = CMD_FLASH, .dry_run = 1, .locked = 1};
	snprintf(dir, sizeof dir, "%s/test/esp/proj", root);
	CHECK(b && esp_cmd_flash_project(&o, dir, "prog.bin", b, len, fmt, sizeof fmt) == EXIT_OK);
	CHECK(!strcmp(fmt, "prog.fmt"));
	/* an image for the other chip is refused */
	s.chip = esp_chip_by_name("esp32c6");
	b = esp_image_write(&a, &s, &len, err, sizeof err);
	CHECK(b && esp_cmd_flash_project(&o, dir, "prog.bin", b, len, fmt, sizeof fmt) == EXIT_ERRORS);
	fflush(stdout);
	arena_free(&a);
}

/* ---- the partition table (docs/esp.md §4) ------------------------------------------------ */

static void test_ptable(void)
{
	/* nvs: data (1), nvs (2), at 0x9000, 0x6000 bytes; factory: app (0),
	 * factory (0), at 0x10000, 0x100000 bytes; then EB EB, 14 x FF and the
	 * MD5 of those 64 bytes, which md5(1) gives as e6c39985...adaa5 */
	static const uint8_t want[96] = {
		0xAA, 0x50, 0x01, 0x02, 0x00, 0x90, 0x00, 0x00, 0x00, 0x60, 0x00, 0x00, 'n', 'v', 's', 0,
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
		0xAA, 0x50, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x10, 0x00, 'f', 'a', 'c', 't',
		'o', 'r', 'y', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
		0xEB, 0xEB, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
		0xe6, 0xc3, 0x99, 0x85, 0xbd, 0x0f, 0x44, 0x3a, 0x39, 0xe6, 0x86, 0x5e, 0x11, 0x0a, 0xda, 0xa5,
	};
	struct esp_part p[2];
	uint8_t t[ESP_PT_BYTES];
	char err[300], text[600];
	static struct esp_ptable pt;
	CHECK(esp_ptable_layout(p, ESP_PT_NVS_SIZE, ESP_APP_SIZE, 4u << 20, err, sizeof err) == 0);
	esp_ptable_write(t, p, 2);
	CHECK(!memcmp(t, want, sizeof want) && all(t, 96, ESP_PT_BYTES, 0xFF));
	CHECK(esp_ptable_read(t, sizeof t, &pt, err, sizeof err) == 0 && pt.n == 2 && pt.has_md5 && pt.md5_ok);
	CHECK(!strcmp(pt.p[0].name, "nvs") && pt.p[0].type == 1 && pt.p[0].subtype == 2 &&
	      pt.p[0].offset == 0x9000 && pt.p[0].size == 0x6000);
	CHECK(!strcmp(pt.p[1].name, "factory") && pt.p[1].type == 0 && pt.p[1].subtype == 0 &&
	      pt.p[1].offset == 0x10000 && pt.p[1].size == 0x100000 && pt.p[1].flags == 0);
	FILE *f = tmpfile();
	esp_ptable_print(&pt, "pt.bin", f);
	t[2] = 0x40;   /* an entry changed: the MD5 is no longer the entries' */
	t[35] = 0x10;
	CHECK(esp_ptable_read(t, sizeof t, &pt, err, sizeof err) == 0 && !pt.md5_ok);
	esp_ptable_print(&pt, "bad.bin", f);
	memset(t + 64, 0xFF, 32);   /* without the MD5 entry: still a table */
	CHECK(esp_ptable_read(t, sizeof t, &pt, err, sizeof err) == 0 && pt.n == 2 && !pt.has_md5);
	esp_ptable_print(&pt, "none.bin", f);
	rewind(f);
	size_t k = fread(text, 1, sizeof text - 1, f);
	text[k] = 0;
	fclose(f);
	CHECK(strstr(text, "pt.bin: ESP partition table, 2 entries, md5 e6c39985bd0f443a39e6865e110adaa5 (ok)\n"
			   "  nvs      data nvs      0x009000  0x006000 (24 KB)\n"
			   "  factory  app  factory  0x010000  0x100000 (1024 KB)\n"));
	CHECK(strstr(text, "(not the entries')") && strstr(text, "0x40 0x02") && strstr(text, "app  0x10") &&
	      strstr(text, "none.bin: ESP partition table, 2 entries, no md5\n"));
	/* refusals */
	esp_ptable_write(t, p, 2);
	t[32] = 0x12;
	CHECK(esp_ptable_read(t, sizeof t, &pt, err, sizeof err) != 0 && strstr(err, "entry 1"));
	t[32] = 0xAA;
	memcpy(t + 96, t + 64, 32);
	CHECK(esp_ptable_read(t, sizeof t, &pt, err, sizeof err) != 0 && strstr(err, "two MD5"));
	memcpy(t + 96, t, 32);
	CHECK(esp_ptable_read(t, sizeof t, &pt, err, sizeof err) != 0 && strstr(err, "after its MD5"));
	CHECK(esp_ptable_read(t, 64, &pt, err, sizeof err) != 0 && strstr(err, "no end after 2 entries"));
	memset(t, 0xFF, sizeof t);
	CHECK(esp_ptable_read(t, sizeof t, &pt, err, sizeof err) != 0 && strstr(err, "empty"));
	for (uint32_t i = 0; i < ESP_PT_BYTES / 32; i++)
		memcpy(t + i * 32, want, 32);   /* 96 entries: one more than ESP_PT_MAX */
	CHECK(esp_ptable_read(t, sizeof t, &pt, err, sizeof err) != 0 && strstr(err, "ESP_PT_MAX"));
	esp_ptable_write(t, p, 1);
	for (uint32_t i = 1; i < ESP_PT_MAX; i++)
		memcpy(t + i * 32, want, 32);
	memcpy(t + ESP_PT_MAX * 32, want + 64, 32);   /* 95 and an MD5 entry: full, no 0xFF end */
	CHECK(esp_ptable_read(t, sizeof t, &pt, err, sizeof err) == 0 && pt.n == ESP_PT_MAX && !pt.md5_ok);
	/* the layout's limits */
	CHECK(esp_ptable_layout(p, 0x7000, ESP_APP_SIZE, 4u << 20, err, sizeof err) == 0);
	CHECK(esp_ptable_layout(p, 0x8000, ESP_APP_SIZE, 4u << 20, err, sizeof err) != 0 &&
	      strstr(err, "runs into the application"));
	CHECK(esp_ptable_layout(p, 0x6001, ESP_APP_SIZE, 4u << 20, err, sizeof err) != 0 &&
	      strstr(err, "nvs") && strstr(err, "multiple of 4 KB"));
	CHECK(esp_ptable_layout(p, 0x6000, 0x100800, 4u << 20, err, sizeof err) != 0 && strstr(err, "app"));
	CHECK(esp_ptable_layout(p, 0x6000, 0x3F0000, 4u << 20, err, sizeof err) == 0);
	CHECK(esp_ptable_layout(p, 0x6000, 0x3F1000, 4u << 20, err, sizeof err) != 0 &&
	      strstr(err, "past the end of the 4 MB flash"));
}

/* ---- the fake's own rules (so that a test passing against it means something) ------------- */

static size_t fake_cmd(struct fake_esp *f, uint8_t op, const uint8_t *d, size_t n, uint32_t chk,
		       uint8_t *status)
{
	uint8_t p[8 + 16 + 0x400], out[1024];
	p[0] = 0;
	p[1] = op;
	p[2] = (uint8_t)n;
	p[3] = (uint8_t)(n >> 8);
	p[4] = (uint8_t)chk;
	p[5] = p[6] = p[7] = 0;
	if (n)
		memcpy(p + 8, d, n);
	size_t k = fake_esp_command(f, p, 8 + n, out);
	/* the last frame's status and error: before its closing 0xC0 are four status bytes */
	status[0] = k >= 6 ? out[k - 5] : 0xFF;
	status[1] = k >= 6 ? out[k - 4] : 0xFF;
	return k;
}

static void put_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8), p[2] = (uint8_t)(v >> 16), p[3] = (uint8_t)(v >> 24);
}

/* A command whose answer's value field is wanted (a READ_REG): 1 when it
 * was answered without error, its value in *v (a frame with nothing to
 * escape in its first bytes). */
static int fake_cmd_value(struct fake_esp *f, uint8_t op, const uint8_t *d, size_t n, uint32_t *v)
{
	uint8_t p[8 + 16], out[1024];
	p[0] = 0, p[1] = op, p[2] = (uint8_t)n, p[3] = 0;
	p[4] = p[5] = p[6] = p[7] = 0;
	memcpy(p + 8, d, n);
	size_t k = fake_esp_command(f, p, 8 + n, out);
	if (k < 14 || out[0] != 0xC0 || out[2] != op || out[k - 5] != 0)
		return 0;
	*v = (uint32_t)out[5] | (uint32_t)out[6] << 8 | (uint32_t)out[7] << 16 | (uint32_t)out[8] << 24;
	return 1;
}

static void test_fake(void)
{
	struct fake_esp f;
	uint8_t st[2], d[16 + 0x400] = {0};
	fake_esp_init(&f, 0);
	/* the flash commands need SPI_ATTACH; FLASH_BEGIN takes five words */
	d[8] = 0x00, d[9] = 0x04;   /* block size 0x400 */
	d[0] = 0x00, d[1] = 0x04, d[4] = 1, d[13] = 0x10;   /* 0x400 bytes, 1 block, at 0x1000 */
	CHECK(fake_cmd(&f, 0x02, d, 20, 0, st) && st[0] == 1 && st[1] == 0x06);
	uint8_t z[8] = {0};
	CHECK(fake_cmd(&f, 0x0D, z, 8, 0, st) && st[0] == 0);
	CHECK(fake_cmd(&f, 0x02, d, 16, 0, st) && st[0] == 1 && st[1] == 0x05);
	f.flash[0x1000] = 0x00;
	f.flash[0x1FFF] = 0x00;
	f.flash[0x2000] = 0x12;
	CHECK(fake_cmd(&f, 0x02, d, 20, 0, st) && st[0] == 0);
	CHECK(f.flash[0x1000] == 0xFF && f.flash[0x1FFF] == 0xFF && f.flash[0x2000] == 0x12);
	/* FLASH_DATA: the checksum is checked, and flash only loses bits */
	memset(d, 0, 16);
	d[1] = 0x04;
	memset(d + 16, 0xF0, 0x400);
	CHECK(fake_cmd(&f, 0x03, d, sizeof d, 0x00, st) && st[0] == 1 && st[1] == 0x07);
	CHECK(fake_cmd(&f, 0x03, d, sizeof d, 0xEF, st) && st[0] == 0 && f.flash[0x1000] == 0xF0);
	memset(d + 16, 0x3C, 0x400);
	CHECK(fake_cmd(&f, 0x03, d, sizeof d, 0xEF, st) && st[0] == 0 && f.flash[0x1000] == 0x30);
	d[4] = 1;   /* a sequence number past the blocks FLASH_BEGIN announced */
	CHECK(fake_cmd(&f, 0x03, d, sizeof d, 0xEF, st) && st[0] == 1 && st[1] == 0x05);
	/* the lines: download mode only after DTR alone, then RTS alone, then release */
	fake_esp_lines(&f, 0, 1);
	fake_esp_lines(&f, 0, 0);
	CHECK(f.mode == FAKE_APP && fake_cmd(&f, 0x0D, z, 8, 0, st) == 0);
	fake_esp_lines(&f, 1, 0);
	fake_esp_lines(&f, 1, 1);
	fake_esp_lines(&f, 0, 1);
	CHECK(f.mode == FAKE_RESET);
	fake_esp_lines(&f, 0, 0);
	CHECK(f.mode == FAKE_DOWNLOAD && !f.attached && fake_cmd(&f, 0x0D, z, 8, 0, st) > 0);
	free(f.flash);
	/* strapped into download mode by the BOOT button: an RTS reset (a core
	 * reset) keeps it there; the RTC watchdog, armed with the key and a
	 * timeout, resets the system and samples the straps again */
	fake_esp_init(&f, 0);
	fake_esp_strapped(&f);
	uint8_t r[16];
	memset(r, 0, sizeof r);
	r[0] = 0x38, r[1] = 0x40, r[2] = 0x00, r[3] = 0x60;   /* READ_REG GPIO_STRAP */
	uint32_t v = 0;
	CHECK(fake_cmd_value(&f, 0x0A, r, 4, &v) && v == 0x04 && f.nstrap_reads == 1);
	fake_esp_lines(&f, 0, 1);
	fake_esp_lines(&f, 0, 0);
	CHECK(f.mode == FAKE_DOWNLOAD);
	/* CONFIG0 without the key, or without a timeout, arms nothing */
	put_le32(r, 0x60008090), put_le32(r + 4, ESP_WDT_RESET_CONFIG0), put_le32(r + 8, 0xFFFFFFFF);
	CHECK(fake_cmd(&f, 0x09, r, 16, 0, st) && st[0] == 0 && !f.wdt_armed);
	put_le32(r, 0x600080A8), put_le32(r + 4, ESP_WDT_KEY);
	CHECK(fake_cmd(&f, 0x09, r, 16, 0, st) && st[0] == 0);
	put_le32(r, 0x60008090), put_le32(r + 4, ESP_WDT_RESET_CONFIG0);
	CHECK(fake_cmd(&f, 0x09, r, 16, 0, st) && st[0] == 0 && !f.wdt_armed);
	put_le32(r, 0x60008094), put_le32(r + 4, ESP_WDT_RESET_TIMEOUT);
	CHECK(fake_cmd(&f, 0x09, r, 16, 0, st) && st[0] == 0);
	put_le32(r, 0x60008090), put_le32(r + 4, ESP_WDT_RESET_CONFIG0);
	CHECK(fake_cmd(&f, 0x09, r, 16, 0, st) && st[0] == 0 && f.wdt_armed);
	fake_esp_wdt_fire(&f);
	CHECK(f.mode == FAKE_APP && f.nwdt == 1 && f.strap == 0x0C && f.armed_config1 == 2000 &&
	      f.armed_config0 == 0xD0000102u);
	fake_esp_wdt_fire(&f);   /* once */
	CHECK(f.nwdt == 1);
	free(f.flash);
	/* FLASH_END is not answered and the loader answers nothing after it,
	 * until a reset */
	fake_esp_init(&f, 0);
	uint8_t one[4] = {1, 0, 0, 0};
	CHECK(fake_cmd(&f, 0x04, one, 4, 0, st) == 0 && f.mode == FAKE_EXITED && f.nend == 1);
	CHECK(fake_cmd(&f, 0x0D, z, 8, 0, st) == 0);
	free(f.flash);
}

/* ---- the fake on a pseudo-terminal -------------------------------------------------------- */

static volatile sig_atomic_t serve_stop;

static void on_term(int sig)
{
	(void)sig;
	serve_stop = 1;
}

static uint64_t ms_now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static int serve(int argc, char **argv)
{
	struct fake_esp f;
	const char *lines = NULL, *dump = NULL, *report = NULL, *efuse = NULL;
	uint8_t app[64];
	size_t napp = 0;
	int k = 2, c6 = 0, strapped = 0;
	if (k < argc && (!strcmp(argv[k], "c3") || !strcmp(argv[k], "c6")))
		c6 = argv[k++][1] == '6';
	fake_esp_init(&f, c6);
	for (; k < argc; k++) {
		const char *a = argv[k], *v = k + 1 < argc ? argv[k + 1] : "";
		if (!strcmp(a, "--lines"))
			lines = v, k++;
		else if (!strcmp(a, "--dump"))
			dump = v, k++;
		else if (!strcmp(a, "--report"))
			report = v, k++;
		else if (!strcmp(a, "--drop"))
			f.drop_data = atoi(v), k++;
		else if (!strcmp(a, "--bad"))
			f.bad_data = atoi(v), k++;
		else if (!strcmp(a, "--always-bad"))
			f.always_bad = 1;
		else if (!strcmp(a, "--stall"))
			f.stall_after = atoi(v), k++;
		else if (!strcmp(a, "--stuck"))
			f.stuck = 1, f.stuck_at = (uint32_t)strtoul(v, NULL, 0), k++;
		else if (!strcmp(a, "--efuse")) {   /* docs/esp.md §14.7 */
			efuse = v, k++;
			if (fake_esp_efuse_load(&f, v) != 0) {
				fprintf(stderr, "test_esp --serve: cannot read the eFuse dump %s\n", v);
				return 2;
			}
		} else if (!strcmp(a, "--no-security-info"))
			f.has_security_info = 0;
		else if (!strcmp(a, "--strapped"))   /* plugged in with BOOT held */
			strapped = 1;
		else if (!strcmp(a, "--magic"))
			f.magic = (uint32_t)strtoul(v, NULL, 0), k++;
		else if (!strcmp(a, "--app")) {
			for (const char *h = v; h[0] && h[1] && napp < sizeof app; h += 2) {
				char b[3] = {h[0], h[1], 0};
				app[napp++] = (uint8_t)strtoul(b, NULL, 16);
			}
			k++;
		} else {
			fprintf(stderr, "test_esp --serve: unknown option %s\n", a);
			return 2;
		}
	}
	if (lines)
		f.mode = FAKE_APP;   /* a board runs its program until it is reset */
	if (strapped)
		fake_esp_strapped(&f);
	int m = posix_openpt(O_RDWR | O_NOCTTY);
	if (m < 0 || grantpt(m) || unlockpt(m)) {
		perror("test_esp --serve: no pseudo-terminal");
		return 2;
	}
	const char *slave = ptsname(m);
	int sfd = open(slave, O_RDWR | O_NOCTTY);   /* held: no hang-up between sessions */
	struct termios t;
	if (sfd >= 0 && tcgetattr(sfd, &t) == 0) {
		cfmakeraw(&t);
		tcsetattr(sfd, TCSANOW, &t);
	}
	fcntl(m, F_SETFL, fcntl(m, F_GETFL) | O_NONBLOCK);
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = on_term;
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	printf("%s\n", slave);
	fflush(stdout);
	static uint8_t frame[4096];
	size_t fn = 0;
	int in_frame = 0, esc = 0;
	long lines_at = 0;
	uint64_t start = ms_now(), app_at = 0, wdt_at = 0;
	while (!serve_stop && ms_now() - start < 120000) {
		fd_set rd;
		struct timeval tv = {0, 10000};
		FD_ZERO(&rd);
		FD_SET(m, &rd);
		int r = select(m + 1, &rd, NULL, NULL, &tv);
		/* the lines mote set since the last look */
		FILE *lf = lines ? fopen(lines, "r") : NULL;
		if (lf) {
			char line[64];
			int dtr, rts;
			fseek(lf, lines_at, SEEK_SET);
			while (fgets(line, sizeof line, lf) && strchr(line, '\n')) {
				if (sscanf(line, "dtr=%d rts=%d", &dtr, &rts) == 2)
					fake_esp_lines(&f, dtr, rts);
				lines_at = ftell(lf);
			}
			fclose(lf);
		}
		if (r > 0) {
			uint8_t buf[512], out[1024];
			ssize_t n = read(m, buf, sizeof buf);
			for (ssize_t i = 0; i < n; i++) {
				uint8_t b = buf[i];
				if (b == 0xC0) {
					if (in_frame && fn) {
						size_t on = fake_esp_command(&f, frame, fn, out);
						for (size_t at = 0; at < on;) {
							ssize_t w = write(m, out + at, on - at);
							if (w > 0)
								at += (size_t)w;
							else if (errno != EAGAIN && errno != EINTR)
								break;
						}
					}
					in_frame = 1;
					fn = 0;
					esc = 0;
				} else if (in_frame && esc) {
					esc = 0;
					if (fn < sizeof frame)
						frame[fn++] = b == 0xDC ? 0xC0 : 0xDB;
				} else if (in_frame && b == 0xDB) {
					esc = 1;
				} else if (in_frame && fn < sizeof frame) {
					frame[fn++] = b;
				}
			}
		}
		/* the RTC watchdog's reset 2000 slow-clock cycles (15 ms) after it
		 * was armed */
		if (f.wdt_armed && !wdt_at)
			wdt_at = ms_now() + 15;
		if (wdt_at && ms_now() >= wdt_at) {
			fake_esp_wdt_fire(&f);
			wdt_at = 0;
		}
		/* the application: its log's records, again and again */
		if (f.mode == FAKE_APP && napp && ms_now() >= app_at) {
			ssize_t w = write(m, app, napp);
			(void)w;   /* nobody listening: the bytes are lost, as on a board */
			app_at = ms_now() + 100;
		}
	}
	if (dump) {
		FILE *o = fopen(dump, "wb");
		if (o) {
			fwrite(f.flash, 1, f.hi, o);
			fclose(o);
		}
	}
	FILE *o = report ? fopen(report, "w") : stdout;
	if (o) {
		fprintf(o, "mode %s\n", f.mode == FAKE_APP ? "application" : f.mode == FAKE_DOWNLOAD
			? "download" : f.mode == FAKE_EXITED ? "loader exited" : "reset");
		fprintf(o, "commands %d, sync %d, flash_data %d, md5 %d, flash_end %d, resets %d\n", f.ncmd,
			f.nsync, f.ndata, f.nmd5, f.nend, f.nresets);
		fprintf(o, "at the first FLASH_BEGIN: rtc watchdog %s, super watchdog %s, flash size 0x%x\n",
			f.wdt_off_at_begin ? "off" : "running", f.swd_fed_at_begin ? "feeding itself"
			: "running", (unsigned)f.size_at_begin);
		if (efuse)
			fprintf(o, "efuse reads %d, efuse writes %d\n", f.efuse_reads, f.efuse_writes);
		if (strapped || f.nwdt)
			fprintf(o, "strapped into download mode at the start: %s; GPIO_STRAP read %d times; watchdog "
				"resets %d (CONFIG1 %u, CONFIG0 0x%08x)\n", strapped ? "yes" : "no", f.nstrap_reads,
				f.nwdt, (unsigned)f.armed_config1, (unsigned)f.armed_config0);
		if (o != stdout)
			fclose(o);
	}
	free(f.flash);
	return 0;
}

int main(int argc, char **argv)
{
	if (argc >= 2 && !strcmp(argv[1], "--serve"))
		return serve(argc, argv);
	if (argc != 2) {
		fprintf(stderr, "usage: test_esp ROOT | --serve [c3|c6] [opts]\n");
		return 2;
	}
	test_md5();
	test_slip();
	test_chips();
	test_image_c3();
	test_image_c6();
	test_image_rules();
	test_vendor(argv[1]);
	test_project(argv[1]);
	test_ptable();
	test_fake();
	return CHECK_DONE();
}
