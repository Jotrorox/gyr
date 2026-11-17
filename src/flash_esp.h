#ifndef MOTE_FLASH_ESP_H
#define MOTE_FLASH_ESP_H

/* Flashing an ESP32-C3 or -C6 through its ROM loader's serial protocol.
 * The specification is docs/esp.md §8.
 *
 * flash_esp.c frames packets with SLIP, speaks the ROM loader's commands
 * (no stub, no compression), enters download mode through the
 * USB-Serial-JTAG's reading of DTR and RTS, refuses a chip that is not
 * the images', writes the images, verifies them by MD5 and resets into
 * the application. */

#include "esp_image.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* ---- SLIP (docs/esp.md §8.1) ------------------------------------------------------- */

#define ESP_MAX_FRAME 2048            /* bytes of a decoded frame */

/* The n bytes as one frame into out (at most 2 n + 2 bytes); the length. */
size_t slip_encode(const uint8_t *in, size_t n, uint8_t *out);

struct slip_dec {
	uint8_t buf[ESP_MAX_FRAME];
	size_t n;
	int in_frame, esc, over;
};

/* One byte from the line: 1 when it ends a frame (d->buf, d->n, until the
 * next call), -1 when the frame was longer than ESP_MAX_FRAME or badly
 * escaped (it is dropped), 0 otherwise. Bytes before the first 0xC0 are
 * dropped; after it every 0xC0 both ends a frame and starts the next. */
int slip_feed(struct slip_dec *d, uint8_t byte);

/* ---- packets (docs/esp.md §8.2) ------------------------------------------------------ */

enum {
	ESP_FLASH_BEGIN = 0x02,
	ESP_FLASH_DATA = 0x03,
	ESP_FLASH_END = 0x04,
	ESP_SYNC = 0x08,
	ESP_WRITE_REG = 0x09,
	ESP_READ_REG = 0x0A,
	ESP_SPI_SET_PARAMS = 0x0B,
	ESP_SPI_ATTACH = 0x0D,
	ESP_SPI_FLASH_MD5 = 0x13,
	ESP_GET_SECURITY_INFO = 0x14,
};

#define ESP_CMD_HEADER 8
#define ESP_STATUS_BYTES 4            /* the ROM's: flag, error, two reserved */
#define ESP_FLASH_BLOCK 0x400u        /* bytes of a FLASH_DATA block */
#define ESP_FLASH_SECTOR 0x1000u
#define ESP_SYNC_TRIES 8
#define ESP_CONNECT_TRIES 3
#define ESP_BLOCK_TRIES 3
#define ESP_SKIP 64                   /* answers to other commands skipped while waiting for one */
#define ESP_TIMEOUT_MS 3000           /* per answer; MOTE_ESP_TIMEOUT_MS overrides */
#define ESP_SYNC_TIMEOUT_MS 100
#define ESP_ERASE_MS_PER_MB 30000
#define ESP_MD5_MS_PER_MB 8000
#define ESP_BAUD 115200

/* 0xEF XORed with the n bytes: FLASH_DATA's checksum (and an image's). */
uint8_t esp_checksum(const uint8_t *b, size_t n);
/* A command packet (before SLIP) into out (ESP_CMD_HEADER + n bytes); the length. */
size_t esp_command(uint8_t *out, uint8_t op, const uint8_t *data, size_t n, uint32_t chk);
/* The name of a command ("FLASH_DATA"), and the ROM's words for an error code. */
const char *esp_command_name(uint8_t op);
const char *esp_rom_error(uint8_t code);

/* ---- the lines (docs/esp.md §8.3) ----------------------------------------------------- */

struct esp_line_step {
	int dtr, rts;     /* the state the lines are set to */
	int ms;           /* then this wait */
};
/* esptool's USBJTAGSerialReset and HardReset (for a USB port) as steps. */
extern const struct esp_line_step esp_enter_steps[], esp_run_steps[];
extern const size_t esp_enter_nsteps, esp_run_nsteps;

/* ---- the flash (docs/esp.md §8.4) ------------------------------------------------------ */

#define ESP_FLASH_MAX_IMAGES 8

struct esp_flash_image {
	const char *name;
	uint32_t offset;
	const uint8_t *data;
	uint32_t len;
};

struct esp_flash_opts {
	const char *port;
	const struct esp_chip *chip;  /* the images' */
	uint32_t flash_bytes;         /* the flash's size, for SPI_SET_PARAMS */
	struct esp_flash_image img[ESP_FLASH_MAX_IMAGES];
	uint32_t n;
	int timeout_ms;               /* 0: ESP_TIMEOUT_MS */
	FILE *log;                    /* progress lines; NULL: quiet */
	FILE *trace;                  /* a line per command, answer and line state; NULL: none */
	const char *lines;            /* MOTE_ESP_LINES: the file line states are appended to; NULL */
};

/* The whole sequence of docs/esp.md §8.4. 0, or -1 with the reason in err. */
int esp_flash(const struct esp_flash_opts *o, char *err, size_t errlen);

/* ---- reading registers: mote fuse (docs/esp.md §14.3, §14.5) ----------------------- */

/* 1 when addr is in the eFuse controller's register window of the C3 or
 * the C6: flash_esp.c sends no WRITE_REG there. */
int esp_efuse_window(uint32_t addr);
/* Download mode, the chip checked against o->chip, the watchdogs, then
 * READ_REG at each of the n addresses into out, then the reset into the
 * application; o's images are not used. 0, or -1 with the reason in err. */
int esp_read_regs(const struct esp_flash_opts *o, const uint32_t *addr, uint32_t n, uint32_t *out,
		  char *err, size_t errlen);

/* ---- the commands (esp_cmd.c, docs/esp.md §3, §9) -------------------------------------- */

struct opts;
/* mote build X.espimg: 1 when the inputs are an image description (then
 * *rc is the exit code), 0 when they are not. */
int esp_cmd_build(const struct opts *o, int *rc);
/* mote flash for an ESP part: 1 when the command line or the project's
 * mote.toml selects the esp programmer (then *rc is the exit code, and
 * fmt the log table beside the application image, for --monitor), 0 when
 * not. */
int esp_cmd_flash(const struct opts *o, int *rc, char *fmt, size_t fmtlen);
/* The flash of a project (docs/esp.md §5-§7): dir's mote.toml read, its
 * blobs checked against mote.lock, the bootloader with its flash bytes
 * set, the partition table and the application put into the plan, the
 * dumps and the plan printed and, unless --dry-run, the lock written and
 * the plan flashed. The application is the app_len bytes of app, called
 * name (the image the backend made: docs/esp.md §12), or with app NULL
 * the file or description [esp] app names. fmt: the log table beside the
 * application. Returns the exit code. */
int esp_cmd_flash_project(const struct opts *o, const char *dir, const char *name,
			  const uint8_t *app, size_t app_len, char *fmt, size_t fmtlen);
/* The application image of a compiled program (docs/esp.md §12): a
 * segment per run of img (the code, and the flash data at its data
 * window), entry the core's RISCV.boot, the default flash settings; NULL
 * with the reason in err. */
struct thumb_image;
uint8_t *esp_cmd_app_image(arena *a, const struct thumb_image *img, const char *chip_name, uint32_t entry,
			   uint32_t *len, char *err, size_t errlen);
/* 1 when dir is such a project whose application mote builds: src/main.mt
 * and no [esp] app (docs/esp.md §5, §12). */
int esp_cmd_project_builds(const char *dir);
/* 1 when dir is a project whose mote.toml says [flash] programmer = "esp". */
int esp_cmd_is_project(const char *dir);

#endif
