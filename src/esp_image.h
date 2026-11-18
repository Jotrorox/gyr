#ifndef MOTE_ESP_IMAGE_H
#define MOTE_ESP_IMAGE_H

/* The ESP32 application image, the partition table and the chips that
 * load them. The specification is docs/esp.md (§1, §2, §4).
 *
 * esp_image.c writes an image from its loadable regions and reads one
 * back, checking every field the second-stage bootloader does; the same
 * for the partition table at 0x8000. The RV32 backend's image step calls
 * esp_image_write (docs/esp.md §12). */

#include "arena.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* ---- the chips (docs/esp.md §1) ----------------------------------------------- */

#define ESP_MAX_MAGIC 4

struct esp_chip {
	const char *name;             /* "esp32c3": --target, a description's chip */
	const char *title;            /* "ESP32-C3": messages */
	uint16_t chip_id;             /* the image header's */
	uint32_t irom_lo, irom_hi;    /* flash-mapped code */
	uint32_t drom_lo, drom_hi;    /* flash-mapped data */
	uint32_t boot_offset;         /* the second-stage bootloader's place in flash */
	uint32_t magic[ESP_MAX_MAGIC]; /* at ESP_MAGIC_REG, by revision */
	uint32_t nmagic;
	uint8_t freq_code[4];         /* by ESP_FREQ_*; 0xFF: the chip has no such rate */
	int rev_minor;                /* header byte 14 holds the minor revision (the C3) */
	uint32_t uartdev;             /* UARTDEV_BUF_NO: its low byte is 3 on the USB-Serial-JTAG */
	uint32_t wdt_wprotect, wdt_config0;           /* the RTC watchdog */
	uint32_t swd_wprotect, swd_conf, swd_key, swd_auto_feed; /* the super watchdog */
	/* the reset into the application (docs/esp.md §8.3): the RTC watchdog's
	 * CONFIG1 (its timeout), and GPIO_STRAP with its SPI-boot bit, whose 0
	 * says the chip was strapped into download mode; strap_reg 0: the RTS
	 * reset alone (the C6: esptool's watchdog_reset falls back to it) */
	uint32_t wdt_config1, strap_reg, strap_boot;
};

#define ESP_MAGIC_REG 0x40001000u     /* READ_REG here names the chip */
#define ESP_WDT_KEY 0x50D83AA1u       /* the RTC watchdog's write key */
/* esptool's ESP32C3ROM.watchdog_reset: CONFIG1 (the timeout, in slow-clock
 * cycles), then CONFIG0 = wdt_en (31), stage 0 (bits 28..30) 5, bit 8
 * (wdt_chip_reset_en) and a chip reset width of 2 */
#define ESP_WDT_RESET_TIMEOUT 2000u
#define ESP_WDT_RESET_CONFIG0 (1u << 31 | 5u << 28 | 1u << 8 | 2u)
#define ESP_UARTDEV_USB_JTAG 3

const struct esp_chip *esp_chip_by_name(const char *name);
const struct esp_chip *esp_chip_by_id(uint16_t chip_id);
/* The chip with this magic value, or NULL; *title is its name when any
 * chip of the family has it (one mote has no images for too), else NULL. */
const struct esp_chip *esp_chip_by_magic(uint32_t magic, const char **title);
/* The same by the chip ID GET_SECURITY_INFO gives. */
const struct esp_chip *esp_chip_by_security_id(uint32_t id, const char **title);

/* Flash settings (docs/esp.md §1). */
enum { ESP_MODE_QIO, ESP_MODE_QOUT, ESP_MODE_DIO, ESP_MODE_DOUT };
enum { ESP_FREQ_80M, ESP_FREQ_40M, ESP_FREQ_26M, ESP_FREQ_20M };
enum { ESP_SIZE_1MB, ESP_SIZE_2MB, ESP_SIZE_4MB, ESP_SIZE_8MB, ESP_SIZE_16MB };

struct esp_flash_cfg {
	uint8_t mode, freq, size;     /* ESP_MODE_*, ESP_FREQ_*, ESP_SIZE_* */
};
#define ESP_FLASH_DEFAULT {ESP_MODE_DIO, ESP_FREQ_80M, ESP_SIZE_4MB}

/* "dio", "80m", "4MB" into the enums: 0, or -1 when s is not one. */
int esp_parse_mode(const char *s, uint8_t *mode);
int esp_parse_freq(const char *s, uint8_t *freq);
int esp_parse_size(const char *s, uint8_t *size);
const char *esp_mode_name(uint8_t mode);
uint32_t esp_freq_mhz(uint8_t freq);
uint32_t esp_size_bytes(uint8_t size);
/* Byte 3 of the header for these settings on chip; -1 when the chip has
 * no such frequency. */
int esp_size_freq_byte(const struct esp_chip *chip, const struct esp_flash_cfg *f);
/* "dio 80 MHz 4 MB" into buf. */
void esp_flash_text(const struct esp_flash_cfg *f, char *buf, size_t n);

/* ---- the image (docs/esp.md §2) ------------------------------------------------- */

#define ESP_IMAGE_MAGIC 0xE9
#define ESP_IMAGE_HEADER 24           /* the header and the extended header */
#define ESP_SEG_HEADER 8
#define ESP_IMAGE_MAX_SEGMENTS 16     /* the bootloader's limit, padding counted */
#define ESP_MMU_PAGE 0x10000u         /* a flash page the cache maps */
#define ESP_CHECKSUM_SEED 0xEF
#define ESP_WP_DISABLED 0xEE
#define ESP_PAD_LIMIT 0x10000000u     /* load addresses below it are padding, never loaded */
#define ESP_SEG_MAX 0x1000000u        /* a segment is shorter than 16 MiB */
#define ESP_REV_ANY 0xFFFFu

enum { ESP_SEG_LOADED, ESP_SEG_IROM, ESP_SEG_DROM, ESP_SEG_PAD };

struct esp_segment {
	uint32_t addr;                /* the load address */
	const uint8_t *data;
	uint32_t len;
	/* the reader's */
	uint32_t file_off;            /* of the data in the file */
	uint8_t kind;                 /* ESP_SEG_* */
};

/* What esp_image_write makes an image of. */
struct esp_image_spec {
	const struct esp_chip *chip;
	uint32_t entry;
	struct esp_flash_cfg flash;
	uint16_t min_rev, max_rev;    /* major × 100 + minor; ESP_REV_ANY */
	struct esp_segment seg[ESP_IMAGE_MAX_SEGMENTS];
	uint32_t nseg;
};

/* An image read back. */
struct esp_image {
	const struct esp_chip *chip;  /* NULL: a chip ID mote does not know */
	uint16_t chip_id;
	uint8_t mode, size_freq;      /* bytes 2 and 3 */
	uint32_t entry;
	uint8_t wp_pin, drv[3];
	uint8_t min_rev_old;          /* byte 14 */
	uint16_t min_rev, max_rev;
	uint8_t hash_appended;
	struct esp_segment seg[ESP_IMAGE_MAX_SEGMENTS];
	uint32_t nseg;
	uint32_t checksum_at;         /* the checksum byte's offset */
	uint8_t checksum, checksum_calc;
	uint8_t digest[32], digest_calc[32];
	uint32_t len;                 /* of the image, digest included */
	uint32_t trailing;            /* bytes of the file after it */
};

/* The image of s in arena a, *len bytes: the segments that are not mapped
 * in the order given, then the mapped ones by address with the padding
 * segments they need, the checksum and the SHA-256 (docs/esp.md §2).
 * NULL with the reason in err. */
uint8_t *esp_image_write(arena *a, const struct esp_image_spec *s, uint32_t *len, char *err,
			 size_t errlen);

/* Reads the n bytes of b as an image: 0, or -1 with the first thing wrong
 * in err. A checksum or digest that does not hold is not an error here:
 * esp_image_ok says. Segments point into b. */
int esp_image_read(const uint8_t *b, size_t n, struct esp_image *im, char *err, size_t errlen);
/* 1 when the checksum and (when appended) the digest are the image's. */
int esp_image_ok(const struct esp_image *im);
/* The dump (docs/esp.md §2). */
void esp_image_print(const struct esp_image *im, const char *name, FILE *out);

/* Sets bytes 2 and 3 of the image in b (n bytes, writable) and recomputes
 * its appended digest when it has one: what the ROM reads of a
 * second-stage bootloader (docs/esp.md §2). 0, or -1 with err. */
int esp_image_set_flash(uint8_t *b, size_t n, uint8_t mode, uint8_t size_freq, char *err,
			size_t errlen);

/* ---- the partition table (docs/esp.md §4) ---------------------------------------- */

#define ESP_PT_OFFSET 0x8000u
#define ESP_PT_ENTRY 32
#define ESP_PT_BYTES 0xC00u           /* the table: the rest of its sector is for a signature */
#define ESP_PT_MAX 95                 /* entries: 0xC00 / 32, less the MD5 entry */
#define ESP_PT_SECTOR 0x1000u
#define ESP_PT_NVS_OFFSET 0x9000u
#define ESP_PT_NVS_SIZE 0x6000u       /* the default */
#define ESP_APP_OFFSET 0x10000u
#define ESP_APP_SIZE 0x100000u        /* the default */
#define ESP_PT_TYPE_APP 0
#define ESP_PT_TYPE_DATA 1
#define ESP_PT_SUB_FACTORY 0
#define ESP_PT_SUB_NVS 2

struct esp_part {
	char name[17];
	uint8_t type, subtype;
	uint32_t offset, size, flags;
};

struct esp_ptable {
	struct esp_part p[ESP_PT_MAX];
	uint32_t n;
	int has_md5, md5_ok;
	uint8_t md5[16];
};

/* Mote's two partitions, nvs and factory, into p[2] (docs/esp.md §4):
 * 0, or -1 with err when a size is not a multiple of 4 KB, nvs runs into
 * the application or the application past the flash. */
int esp_ptable_layout(struct esp_part p[2], uint32_t nvs_size, uint32_t app_size,
		      uint32_t flash_bytes, char *err, size_t errlen);
/* The n entries, the MD5 entry and 0xFF to ESP_PT_BYTES into out. */
void esp_ptable_write(uint8_t out[ESP_PT_BYTES], const struct esp_part *p, uint32_t n);
/* Reads a table: 0, or -1 with err. */
int esp_ptable_read(const uint8_t *b, size_t n, struct esp_ptable *t, char *err, size_t errlen);
void esp_ptable_print(const struct esp_ptable *t, const char *name, FILE *out);

#endif
