#define _POSIX_C_SOURCE 200809L   /* strnlen, fileno */
/* The ESP32 application image and partition table (docs/esp.md §1, §2,
 * §4): the chips, the writer, the reader and their dumps. Every layout is
 * Espressif's, from the sources docs/esp.md §0 names. */

#include "esp_image.h"
#include "md5.h"
#include "sha256.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

/* ---- the chips ------------------------------------------------------------------- */

static const struct esp_chip esp_chips[] = {
	{
		.name = "esp32c3", .title = "ESP32-C3", .chip_id = 5,
		.irom_lo = 0x42000000, .irom_hi = 0x42800000,
		.drom_lo = 0x3C000000, .drom_hi = 0x3C800000,
		.boot_offset = 0,
		.magic = {0x6921506F, 0x1B31506F, 0x4881606F, 0x4361606F}, .nmagic = 4,
		.freq_code = {0xF, 0x0, 0x1, 0x2}, .rev_minor = 1,
		.uartdev = 0x3FCDF07C,
		.wdt_wprotect = 0x600080A8, .wdt_config0 = 0x60008090,
		.swd_wprotect = 0x600080B0, .swd_conf = 0x600080AC, .swd_key = 0x8F1D312A,
		.swd_auto_feed = 1u << 31,
		/* esptool's esp32c3.py RTC_CNTL_WDTCONFIG1_REG; ESP-IDF's
		 * gpio_reg.h GPIO_STRAP_REG and boot_mode.h's IS_1XXX (bit 3,
		 * GPIO9: fast SPI boot) */
		.wdt_config1 = 0x60008094, .strap_reg = 0x60004038, .strap_boot = 1u << 3,
	},
	{
		.name = "esp32c6", .title = "ESP32-C6", .chip_id = 13,
		.irom_lo = 0x42000000, .irom_hi = 0x42800000,
		.drom_lo = 0x42800000, .drom_hi = 0x43000000,
		.boot_offset = 0,
		.magic = {0x2CE0806F}, .nmagic = 1,
		.freq_code = {0x0, 0x0, 0xFF, 0x2},
		.uartdev = 0x4087F580,
		.wdt_wprotect = 0x600B1C18, .wdt_config0 = 0x600B1C00,
		.swd_wprotect = 0x600B1C20, .swd_conf = 0x600B1C1C, .swd_key = 0x50D83AA1,
		.swd_auto_feed = 1u << 18,
		.wdt_config1 = 0x600B1C04,   /* esptool's esp32c6.py; no strap check: RTS alone */
	},
};
#define NCHIPS (sizeof esp_chips / sizeof *esp_chips)

/* The rest of the family, to name a wrong chip (esptool's targets). */
static const struct {
	const char *title;
	uint32_t magic[2];
	uint32_t security_id;
} others[] = {
	{"ESP8266", {0xFFF0C101, 0}, 0xFFFFFFFF},
	{"ESP32", {0x00F01D83, 0}, 0},
	{"ESP32-S2", {0x000007C6, 0}, 2},
	{"ESP32-S3", {0x00000009, 0}, 9},
	{"ESP32-C2", {0x6F51306F, 0x7C41A06F}, 12},
	{"ESP32-H2", {0xD7B73E80, 0}, 16},
};

const struct esp_chip *esp_chip_by_name(const char *name)
{
	for (size_t i = 0; i < NCHIPS; i++)
		if (!strcmp(esp_chips[i].name, name))
			return &esp_chips[i];
	return NULL;
}

const struct esp_chip *esp_chip_by_id(uint16_t chip_id)
{
	for (size_t i = 0; i < NCHIPS; i++)
		if (esp_chips[i].chip_id == chip_id)
			return &esp_chips[i];
	return NULL;
}

const struct esp_chip *esp_chip_by_magic(uint32_t magic, const char **title)
{
	*title = NULL;
	for (size_t i = 0; i < NCHIPS; i++)
		for (uint32_t k = 0; k < esp_chips[i].nmagic; k++)
			if (esp_chips[i].magic[k] == magic) {
				*title = esp_chips[i].title;
				return &esp_chips[i];
			}
	for (size_t i = 0; i < sizeof others / sizeof *others; i++)
		if (others[i].magic[0] == magic || (others[i].magic[1] && others[i].magic[1] == magic))
			*title = others[i].title;
	return NULL;
}

const struct esp_chip *esp_chip_by_security_id(uint32_t id, const char **title)
{
	*title = NULL;
	const struct esp_chip *c = id <= 0xFFFF ? esp_chip_by_id((uint16_t)id) : NULL;
	if (c) {
		*title = c->title;
		return c;
	}
	for (size_t i = 0; i < sizeof others / sizeof *others; i++)
		if (others[i].security_id == id)
			*title = others[i].title;
	return NULL;
}

static const char *const mode_names[] = {"qio", "qout", "dio", "dout"};
static const char *const freq_names[] = {"80m", "40m", "26m", "20m"};
static const uint32_t freq_mhz[] = {80, 40, 26, 20};
static const char *const size_names[] = {"1MB", "2MB", "4MB", "8MB", "16MB"};

static int lookup(const char *s, const char *const *names, size_t n, uint8_t *out)
{
	for (size_t i = 0; i < n; i++)
		if (!strcmp(s, names[i])) {
			*out = (uint8_t)i;
			return 0;
		}
	return -1;
}

int esp_parse_mode(const char *s, uint8_t *mode)
{
	return lookup(s, mode_names, 4, mode);
}

int esp_parse_freq(const char *s, uint8_t *freq)
{
	return lookup(s, freq_names, 4, freq);
}

int esp_parse_size(const char *s, uint8_t *size)
{
	return lookup(s, size_names, 5, size);
}

const char *esp_mode_name(uint8_t mode)
{
	return mode < 4 ? mode_names[mode] : "?";
}

uint32_t esp_freq_mhz(uint8_t freq)
{
	return freq < 4 ? freq_mhz[freq] : 0;
}

uint32_t esp_size_bytes(uint8_t size)
{
	return size <= ESP_SIZE_16MB ? 0x100000u << size : 0;
}

int esp_size_freq_byte(const struct esp_chip *chip, const struct esp_flash_cfg *f)
{
	if (f->freq > 3 || f->size > ESP_SIZE_16MB || chip->freq_code[f->freq] == 0xFF)
		return -1;
	return f->size << 4 | chip->freq_code[f->freq];
}

void esp_flash_text(const struct esp_flash_cfg *f, char *buf, size_t n)
{
	snprintf(buf, n, "%s %" PRIu32 " MHz %" PRIu32 " MB", esp_mode_name(f->mode),
		 esp_freq_mhz(f->freq), esp_size_bytes(f->size) >> 20);
}

/* ---- little-endian fields --------------------------------------------------------- */

static void put16(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
	put16(p, v);
	put16(p + 2, v >> 16);
}

static uint32_t get16(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8;
}

static uint32_t get32(const uint8_t *p)
{
	return get16(p) | get16(p + 2) << 16;
}

/* ---- the writer -------------------------------------------------------------------- */

static uint8_t seg_kind(const struct esp_chip *c, uint32_t addr)
{
	if (c && addr >= c->irom_lo && addr < c->irom_hi)
		return ESP_SEG_IROM;
	if (c && addr >= c->drom_lo && addr < c->drom_hi)
		return ESP_SEG_DROM;
	return addr < ESP_PAD_LIMIT ? ESP_SEG_PAD : ESP_SEG_LOADED;
}

static int mapped(uint8_t kind)
{
	return kind == ESP_SEG_IROM || kind == ESP_SEG_DROM;
}

static int by_addr(const void *a, const void *b)
{
	uint32_t x = ((const struct esp_segment *)a)->addr, y = ((const struct esp_segment *)b)->addr;
	return x < y ? -1 : x > y;
}

static uint32_t pad4(uint32_t n)
{
	return (n + 3) & ~3u;
}

uint8_t *esp_image_write(arena *a, const struct esp_image_spec *s, uint32_t *len, char *err,
			 size_t errlen)
{
	const struct esp_chip *c = s->chip;
	int sf = esp_size_freq_byte(c, &s->flash);
	if (sf < 0 || s->flash.mode > ESP_MODE_DOUT) {
		snprintf(err, errlen, "the %s has no flash setting %s (docs/esp.md §1)", c->title,
			 s->flash.freq < 4 && s->flash.mode <= ESP_MODE_DOUT ? freq_names[s->flash.freq]
			 : "like that");
		return NULL;
	}
	if (!s->nseg || s->nseg > ESP_IMAGE_MAX_SEGMENTS) {
		snprintf(err, errlen, s->nseg ? "%u segments are more than ESP_IMAGE_MAX_SEGMENTS = %d"
			 : "an image needs a segment", (unsigned)s->nseg, ESP_IMAGE_MAX_SEGMENTS);
		return NULL;
	}
	/* the order: not mapped as given, then mapped by address */
	struct esp_segment ord[ESP_IMAGE_MAX_SEGMENTS], flash[ESP_IMAGE_MAX_SEGMENTS];
	uint32_t n = 0, nf = 0;
	for (uint32_t i = 0; i < s->nseg; i++) {
		struct esp_segment g = s->seg[i];
		g.kind = seg_kind(c, g.addr);
		if (!g.len || g.len >= ESP_SEG_MAX) {
			snprintf(err, errlen, "the segment at 0x%08" PRIx32 " has %" PRIu32 " bytes: a "
				 "segment has 1 to 16 MiB - 1", g.addr, g.len);
			return NULL;
		}
		if (g.kind == ESP_SEG_PAD) {
			snprintf(err, errlen, "the segment at 0x%08" PRIx32 " would not be loaded: load "
				 "addresses below 0x%08x are padding to the bootloader", g.addr, ESP_PAD_LIMIT);
			return NULL;
		}
		if (mapped(g.kind) && g.addr % 4) {
			snprintf(err, errlen, "the flash-mapped segment at 0x%08" PRIx32 " does not start "
				 "at a multiple of 4", g.addr);
			return NULL;
		}
		if (mapped(g.kind))
			flash[nf++] = g;
		else
			ord[n++] = g;
	}
	qsort(flash, nf, sizeof *flash, by_addr);
	for (uint32_t i = 1; i < nf; i++)
		if ((flash[i - 1].addr + flash[i - 1].len - 1) / ESP_MMU_PAGE >=
		    flash[i].addr / ESP_MMU_PAGE) {
			snprintf(err, errlen, "the flash-mapped segments at 0x%08" PRIx32 " and 0x%08" PRIx32
				 " share a 64 KB page of addresses, which one page of flash cannot be",
				 flash[i - 1].addr, flash[i].addr);
			return NULL;
		}
	/* lay out: a padding segment before a mapped one that would not be
	 * congruent (docs/esp.md §2) */
	uint32_t pos = ESP_IMAGE_HEADER, total = n;
	for (uint32_t i = 0; i < n; i++)
		pos += ESP_SEG_HEADER + pad4(ord[i].len);
	for (uint32_t i = 0; i < nf; i++) {
		if ((pos + ESP_SEG_HEADER) % ESP_MMU_PAGE != flash[i].addr % ESP_MMU_PAGE) {
			uint32_t l = (flash[i].addr - (pos + 2 * ESP_SEG_HEADER)) % ESP_MMU_PAGE;
			if (!l)
				l = ESP_MMU_PAGE;
			if (total < ESP_IMAGE_MAX_SEGMENTS)
				ord[total] = (struct esp_segment){.addr = 0, .data = NULL, .len = l,
								  .kind = ESP_SEG_PAD};
			total++;
			pos += ESP_SEG_HEADER + l;
		}
		if (total < ESP_IMAGE_MAX_SEGMENTS)
			ord[total] = flash[i];
		total++;
		pos += ESP_SEG_HEADER + pad4(flash[i].len);
	}
	if (total > ESP_IMAGE_MAX_SEGMENTS) {
		snprintf(err, errlen, "%u segments with the padding the flash-mapped ones need are more "
			 "than ESP_IMAGE_MAX_SEGMENTS = %d", (unsigned)total, ESP_IMAGE_MAX_SEGMENTS);
		return NULL;
	}
	uint32_t sum_at = (pos + 16) / 16 * 16 - 1, size = sum_at + 1 + SHA256_LEN;
	uint8_t *b = arena_alloc(a, size);
	memset(b, 0, size);
	b[0] = ESP_IMAGE_MAGIC;
	b[1] = (uint8_t)total;
	b[2] = s->flash.mode;
	b[3] = (uint8_t)sf;
	put32(b + 4, s->entry);
	b[8] = ESP_WP_DISABLED;
	put16(b + 12, c->chip_id);
	b[14] = (uint8_t)(c->rev_minor ? s->min_rev % 100 : s->min_rev / 100);
	put16(b + 15, s->min_rev);
	put16(b + 17, s->max_rev);
	b[23] = 1;
	uint8_t sum = ESP_CHECKSUM_SEED;
	pos = ESP_IMAGE_HEADER;
	for (uint32_t i = 0; i < total; i++) {
		put32(b + pos, ord[i].addr);
		put32(b + pos + 4, pad4(ord[i].len));
		pos += ESP_SEG_HEADER;
		if (ord[i].data) {
			memcpy(b + pos, ord[i].data, ord[i].len);
			for (uint32_t k = 0; k < ord[i].len; k++)
				sum ^= ord[i].data[k];
		}
		pos += pad4(ord[i].len);
	}
	b[sum_at] = sum;
	sha256(b, sum_at + 1, b + sum_at + 1);
	*len = size;
	return b;
}

/* ---- the reader -------------------------------------------------------------------- */

int esp_image_read(const uint8_t *b, size_t n, struct esp_image *im, char *err, size_t errlen)
{
	memset(im, 0, sizeof *im);
	if (n < ESP_IMAGE_HEADER) {
		snprintf(err, errlen, "%zu bytes are fewer than an image's header of %d", n,
			 ESP_IMAGE_HEADER);
		return -1;
	}
	if (b[0] != ESP_IMAGE_MAGIC) {
		snprintf(err, errlen, "byte 0 is 0x%02x, not the magic 0x%02x of an ESP image", b[0],
			 ESP_IMAGE_MAGIC);
		return -1;
	}
	im->nseg = b[1];
	if (!im->nseg || im->nseg > ESP_IMAGE_MAX_SEGMENTS) {
		snprintf(err, errlen, "the header counts %u segments: an image has 1 to "
			 "ESP_IMAGE_MAX_SEGMENTS = %d", (unsigned)im->nseg, ESP_IMAGE_MAX_SEGMENTS);
		return -1;
	}
	im->mode = b[2];
	im->size_freq = b[3];
	im->entry = get32(b + 4);
	im->wp_pin = b[8];
	memcpy(im->drv, b + 9, 3);
	im->chip_id = (uint16_t)get16(b + 12);
	im->chip = esp_chip_by_id(im->chip_id);
	im->min_rev_old = b[14];
	im->min_rev = (uint16_t)get16(b + 15);
	im->max_rev = (uint16_t)get16(b + 17);
	im->hash_appended = b[23];
	if (im->hash_appended > 1) {
		snprintf(err, errlen, "byte 23 (hash appended) is 0x%02x, not 0 or 1", b[23]);
		return -1;
	}
	size_t pos = ESP_IMAGE_HEADER;
	uint8_t sum = ESP_CHECKSUM_SEED;
	for (uint32_t i = 0; i < im->nseg; i++) {
		struct esp_segment *g = &im->seg[i];
		if (n - pos < ESP_SEG_HEADER) {
			snprintf(err, errlen, "the header of segment %u at 0x%zx runs past the end of the "
				 "file", (unsigned)i, pos);
			return -1;
		}
		g->addr = get32(b + pos);
		g->len = get32(b + pos + 4);
		g->file_off = (uint32_t)(pos + ESP_SEG_HEADER);
		g->data = b + g->file_off;
		g->kind = seg_kind(im->chip, g->addr);
		if (g->len % 4 || g->len >= ESP_SEG_MAX) {
			snprintf(err, errlen, "segment %u at 0x%zx has %" PRIu32 " bytes: not a multiple of "
				 "4 below 16 MiB", (unsigned)i, pos, g->len);
			return -1;
		}
		if (g->len > n - pos - ESP_SEG_HEADER) {
			snprintf(err, errlen, "segment %u at 0x%zx runs past the end of the file",
				 (unsigned)i, pos);
			return -1;
		}
		if (mapped(g->kind) && g->file_off % ESP_MMU_PAGE != g->addr % ESP_MMU_PAGE) {
			snprintf(err, errlen, "segment %u is mapped at 0x%08" PRIx32 " and its data is at "
				 "0x%06" PRIx32 " of the file: the two are not congruent modulo 64 KB, so the "
				 "bootloader cannot map it", (unsigned)i, g->addr, g->file_off);
			return -1;
		}
		for (uint32_t k = 0; k < g->len; k++)
			sum ^= g->data[k];
		pos += ESP_SEG_HEADER + g->len;
	}
	size_t sum_at = (pos + 16) / 16 * 16 - 1;
	size_t end = sum_at + 1 + (im->hash_appended ? SHA256_LEN : 0);
	if (end > n) {
		snprintf(err, errlen, "the file ends at 0x%zx, before the image's %s at 0x%zx", n,
			 sum_at >= n ? "checksum" : "appended SHA-256", sum_at >= n ? sum_at : sum_at + 1);
		return -1;
	}
	im->checksum_at = (uint32_t)sum_at;
	im->checksum = b[sum_at];
	im->checksum_calc = sum;
	if (im->hash_appended) {
		memcpy(im->digest, b + sum_at + 1, SHA256_LEN);
		sha256(b, sum_at + 1, im->digest_calc);
	}
	im->len = (uint32_t)end;
	im->trailing = (uint32_t)(n - end);
	return 0;
}

int esp_image_ok(const struct esp_image *im)
{
	return im->checksum == im->checksum_calc &&
	       (!im->hash_appended || !memcmp(im->digest, im->digest_calc, SHA256_LEN));
}

static void hex(char *out, const uint8_t *b, size_t n)
{
	for (size_t i = 0; i < n; i++)
		snprintf(out + 2 * i, 3, "%02x", b[i]);
}

/* Bytes 2 and 3 as text: the mode, and the frequency and size as the
 * image's chip codes them. */
static void flash_bytes_text(const struct esp_image *im, char *buf, size_t n)
{
	uint8_t size = im->size_freq >> 4, code = im->size_freq & 0xF;
	char freq[24] = "", sz[24];
	for (uint8_t f = 0; im->chip && f < 4 && !freq[0]; f++)
		if (im->chip->freq_code[f] == code) {
			/* the C6 codes 80 and 40 MHz alike */
			int both = f == ESP_FREQ_80M && im->chip->freq_code[ESP_FREQ_40M] == code;
			snprintf(freq, sizeof freq, both ? "80 or 40 MHz" : "%" PRIu32 " MHz", freq_mhz[f]);
		}
	if (!freq[0])
		snprintf(freq, sizeof freq, "frequency code 0x%x", code);
	if (size <= ESP_SIZE_16MB)
		snprintf(sz, sizeof sz, "%" PRIu32 " MB", esp_size_bytes(size) >> 20);
	else
		snprintf(sz, sizeof sz, "size code 0x%x", size);
	if (im->mode <= ESP_MODE_DOUT)
		snprintf(buf, n, "%s, %s, %s", mode_names[im->mode], freq, sz);
	else
		snprintf(buf, n, "mode 0x%02x, %s, %s", im->mode, freq, sz);
}

static void rev_text(uint16_t rev, char *buf, size_t n)
{
	if (rev == ESP_REV_ANY)
		snprintf(buf, n, "any");
	else
		snprintf(buf, n, "%u.%02u", rev / 100u, rev % 100u);
}

void esp_image_print(const struct esp_image *im, const char *name, FILE *out)
{
	char chip[48], fl[96], lo[16], hi[16], dg[65];
	if (im->chip)
		snprintf(chip, sizeof chip, "the %s (chip ID %u)", im->chip->title, im->chip_id);
	else
		snprintf(chip, sizeof chip, "chip ID %u, which mote does not know", im->chip_id);
	fprintf(out, "%s: ESP image for %s, %u segment%s, %" PRIu32 " bytes", name, chip,
		(unsigned)im->nseg, im->nseg == 1 ? "" : "s", im->len);
	if (im->trailing)
		fprintf(out, " (%" PRIu32 " more follow%s)", im->trailing, im->trailing == 1 ? "s" : "");
	flash_bytes_text(im, fl, sizeof fl);
	rev_text(im->min_rev, lo, sizeof lo);
	rev_text(im->max_rev, hi, sizeof hi);
	fprintf(out, "\n  flash %s (bytes 2-3: %02x %02x); entry 0x%08" PRIx32 "; revisions %s to %s "
		"(byte 14: %u)\n", fl, im->mode, im->size_freq, im->entry, lo, hi, im->min_rev_old);
	for (uint32_t i = 0; i < im->nseg; i++) {
		const struct esp_segment *g = &im->seg[i];
		char addr[16];
		if (g->kind == ESP_SEG_PAD && !g->addr)
			snprintf(addr, sizeof addr, "padding   ");
		else
			snprintf(addr, sizeof addr, "0x%08" PRIx32, g->addr);
		fprintf(out, "  segment %u: %s %7" PRIu32 " bytes at 0x%06" PRIx32 "%s\n", (unsigned)i, addr,
			g->len, g->file_off, g->kind == ESP_SEG_LOADED ? "  loaded"
			: g->kind == ESP_SEG_IROM ? "  mapped (IROM)" : g->kind == ESP_SEG_DROM
			? "  mapped (DROM)" : g->addr ? "  not loaded (below 0x10000000)" : "");
	}
	if (im->checksum == im->checksum_calc)
		fprintf(out, "  checksum 0x%02x (ok)\n", im->checksum);
	else
		fprintf(out, "  checksum 0x%02x (the image's is 0x%02x)\n", im->checksum,
			im->checksum_calc);
	if (!im->hash_appended) {
		fprintf(out, "  no sha256 appended\n");
		return;
	}
	hex(dg, im->digest, SHA256_LEN);
	if (!memcmp(im->digest, im->digest_calc, SHA256_LEN)) {
		fprintf(out, "  sha256 %s (ok)\n", dg);
	} else {
		fprintf(out, "  sha256 %s", dg);
		hex(dg, im->digest_calc, SHA256_LEN);
		fprintf(out, " (the image's is %s)\n", dg);
	}
}

int esp_image_set_flash(uint8_t *b, size_t n, uint8_t mode, uint8_t size_freq, char *err,
			size_t errlen)
{
	struct esp_image im;
	if (esp_image_read(b, n, &im, err, errlen) != 0)
		return -1;
	b[2] = mode;
	b[3] = size_freq;
	if (im.hash_appended)
		sha256(b, im.checksum_at + 1, b + im.checksum_at + 1);
	return 0;
}

/* ---- the partition table ----------------------------------------------------------- */

int esp_ptable_layout(struct esp_part p[2], uint32_t nvs_size, uint32_t app_size,
		      uint32_t flash_bytes, char *err, size_t errlen)
{
	if (!nvs_size || nvs_size % ESP_PT_SECTOR || !app_size || app_size % ESP_PT_SECTOR) {
		snprintf(err, errlen, "[partitions] %s = %" PRIu32 " bytes is not a multiple of 4 KB",
			 !nvs_size || nvs_size % ESP_PT_SECTOR ? "nvs" : "app",
			 !nvs_size || nvs_size % ESP_PT_SECTOR ? nvs_size : app_size);
		return -1;
	}
	if (nvs_size > ESP_APP_OFFSET - ESP_PT_NVS_OFFSET) {
		snprintf(err, errlen, "[partitions] nvs = %" PRIu32 " KB runs into the application at "
			 "0x%x: it starts at 0x%x and has room for %u KB", nvs_size / 1024, ESP_APP_OFFSET,
			 ESP_PT_NVS_OFFSET, (ESP_APP_OFFSET - ESP_PT_NVS_OFFSET) / 1024);
		return -1;
	}
	if (app_size > flash_bytes - ESP_APP_OFFSET) {
		snprintf(err, errlen, "[partitions] app = %" PRIu32 " KB runs past the end of the %" PRIu32
			 " MB flash: it starts at 0x%x and has room for %" PRIu32 " KB", app_size / 1024,
			 flash_bytes >> 20, ESP_APP_OFFSET, (flash_bytes - ESP_APP_OFFSET) / 1024);
		return -1;
	}
	memset(p, 0, 2 * sizeof *p);
	snprintf(p[0].name, sizeof p[0].name, "nvs");
	p[0].type = ESP_PT_TYPE_DATA;
	p[0].subtype = ESP_PT_SUB_NVS;
	p[0].offset = ESP_PT_NVS_OFFSET;
	p[0].size = nvs_size;
	snprintf(p[1].name, sizeof p[1].name, "factory");
	p[1].type = ESP_PT_TYPE_APP;
	p[1].subtype = ESP_PT_SUB_FACTORY;
	p[1].offset = ESP_APP_OFFSET;
	p[1].size = app_size;
	return 0;
}

void esp_ptable_write(uint8_t out[ESP_PT_BYTES], const struct esp_part *p, uint32_t n)
{
	memset(out, 0xFF, ESP_PT_BYTES);
	for (uint32_t i = 0; i < n; i++) {
		uint8_t *e = out + i * ESP_PT_ENTRY;
		memset(e, 0, ESP_PT_ENTRY);
		e[0] = 0xAA;
		e[1] = 0x50;
		e[2] = p[i].type;
		e[3] = p[i].subtype;
		put32(e + 4, p[i].offset);
		put32(e + 8, p[i].size);
		memcpy(e + 12, p[i].name, strnlen(p[i].name, 16));
		put32(e + 28, p[i].flags);
	}
	uint8_t *m = out + n * ESP_PT_ENTRY;
	m[0] = 0xEB;
	m[1] = 0xEB;
	md5(out, n * ESP_PT_ENTRY, m + 16);
}

int esp_ptable_read(const uint8_t *b, size_t n, struct esp_ptable *t, char *err, size_t errlen)
{
	memset(t, 0, sizeof *t);
	for (size_t at = 0;; at += ESP_PT_ENTRY) {
		if (at >= ESP_PT_BYTES && t->n)
			return 0;   /* full: the sector's end is the table's */
		if (at + ESP_PT_ENTRY > n || at >= ESP_PT_BYTES) {
			snprintf(err, errlen, "the partition table has no end after %u entr%s (an entry of "
				 "0xFF)", (unsigned)t->n, t->n == 1 ? "y" : "ies");
			return -1;
		}
		const uint8_t *e = b + at;
		if (e[0] == 0xFF && e[1] == 0xFF) {
			if (!t->n) {
				snprintf(err, errlen, "the partition table is empty");
				return -1;
			}
			return 0;
		}
		if (e[0] == 0xEB && e[1] == 0xEB) {
			if (t->has_md5) {
				snprintf(err, errlen, "the partition table has two MD5 entries");
				return -1;
			}
			uint8_t d[MD5_LEN];
			md5(b, at, d);
			t->has_md5 = 1;
			memcpy(t->md5, e + 16, MD5_LEN);
			t->md5_ok = !memcmp(d, e + 16, MD5_LEN);
			continue;
		}
		if (e[0] != 0xAA || e[1] != 0x50) {
			snprintf(err, errlen, "entry %zu of the partition table starts 0x%02x 0x%02x, not "
				 "the magic 0xAA 0x50", at / ESP_PT_ENTRY, e[0], e[1]);
			return -1;
		}
		if (t->has_md5) {
			snprintf(err, errlen, "the partition table has an entry after its MD5 entry");
			return -1;
		}
		if (t->n == ESP_PT_MAX) {
			snprintf(err, errlen, "the partition table has more than ESP_PT_MAX = %d entries",
				 ESP_PT_MAX);
			return -1;
		}
		struct esp_part *p = &t->p[t->n++];
		p->type = e[2];
		p->subtype = e[3];
		p->offset = get32(e + 4);
		p->size = get32(e + 8);
		memcpy(p->name, e + 12, 16);
		p->name[16] = 0;
		p->flags = get32(e + 28);
	}
}

void esp_ptable_print(const struct esp_ptable *t, const char *name, FILE *out)
{
	char dg[33];
	fprintf(out, "%s: ESP partition table, %u entr%s", name, (unsigned)t->n, t->n == 1 ? "y" : "ies");
	if (t->has_md5) {
		hex(dg, t->md5, MD5_LEN);
		fprintf(out, ", md5 %s (%s)\n", dg, t->md5_ok ? "ok" : "not the entries'");
	} else {
		fprintf(out, ", no md5\n");
	}
	for (uint32_t i = 0; i < t->n; i++) {
		const struct esp_part *p = &t->p[i];
		char type[16], sub[16];
		if (p->type == ESP_PT_TYPE_APP)
			snprintf(type, sizeof type, "app");
		else if (p->type == ESP_PT_TYPE_DATA)
			snprintf(type, sizeof type, "data");
		else
			snprintf(type, sizeof type, "0x%02x", p->type);
		if (p->type == ESP_PT_TYPE_APP && p->subtype == ESP_PT_SUB_FACTORY)
			snprintf(sub, sizeof sub, "factory");
		else if (p->type == ESP_PT_TYPE_DATA && p->subtype == ESP_PT_SUB_NVS)
			snprintf(sub, sizeof sub, "nvs");
		else
			snprintf(sub, sizeof sub, "0x%02x", p->subtype);
		fprintf(out, "  %-8s %-4s %-8s 0x%06" PRIx32 "  0x%06" PRIx32 " (%" PRIu32 " KB)\n", p->name,
			type, sub, p->offset, p->size, p->size / 1024);
	}
}
