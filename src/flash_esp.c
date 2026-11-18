/* mote flash for an ESP32-C3 or -C6: SLIP, the ROM loader's commands, the
 * USB-Serial-JTAG's reset sequences, and the flash itself (docs/esp.md
 * §8). The protocol is esptool's documentation's, the sequences its
 * reset.py's (docs/esp.md §0). */

#if defined(__APPLE__)
#define _DARWIN_C_SOURCE   /* TIOCMGET */
#else
#define _DEFAULT_SOURCE
#endif

#include "flash_esp.h"
#include "flash.h"
#include "md5.h"

#include <errno.h>
#include <inttypes.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* ---- SLIP -------------------------------------------------------------------------- */

#define SLIP_END 0xC0
#define SLIP_ESC 0xDB
#define SLIP_ESC_END 0xDC
#define SLIP_ESC_ESC 0xDD

size_t slip_encode(const uint8_t *in, size_t n, uint8_t *out)
{
	size_t k = 0;
	out[k++] = SLIP_END;
	for (size_t i = 0; i < n; i++) {
		if (in[i] == SLIP_END || in[i] == SLIP_ESC) {
			out[k++] = SLIP_ESC;
			out[k++] = in[i] == SLIP_END ? SLIP_ESC_END : SLIP_ESC_ESC;
		} else {
			out[k++] = in[i];
		}
	}
	out[k++] = SLIP_END;
	return k;
}

int slip_feed(struct slip_dec *d, uint8_t byte)
{
	if (!d->in_frame) {
		if (byte == SLIP_END) {
			d->in_frame = 1;
			d->n = 0;
			d->esc = d->over = 0;
		}
		return 0;   /* outside a frame: the ROM's boot text */
	}
	if (d->in_frame == 2) {   /* the frame handed out is the caller's no more */
		d->in_frame = 1;
		d->n = 0;
		d->esc = d->over = 0;
	}
	if (byte == SLIP_END) {
		if (!d->n && !d->over && !d->esc)
			return 0;   /* two ends in a row: this one starts the frame */
		/* an end is also where the next frame may start: noise that held
		 * a 0xC0 then costs one frame, not the answer after it */
		d->in_frame = 2;
		return d->over || d->esc ? -1 : 1;
	}
	if (d->esc) {
		d->esc = 0;
		if (byte == SLIP_ESC_END)
			byte = SLIP_END;
		else if (byte == SLIP_ESC_ESC)
			byte = SLIP_ESC;
		else
			d->over = 1;   /* no such escape */
	} else if (byte == SLIP_ESC) {
		d->esc = 1;
		return 0;
	}
	if (d->n == ESP_MAX_FRAME)
		d->over = 1;
	else
		d->buf[d->n++] = byte;
	return 0;
}

/* ---- packets ------------------------------------------------------------------------- */

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

uint8_t esp_checksum(const uint8_t *b, size_t n)
{
	uint8_t s = ESP_CHECKSUM_SEED;
	for (size_t i = 0; i < n; i++)
		s ^= b[i];
	return s;
}

size_t esp_command(uint8_t *out, uint8_t op, const uint8_t *data, size_t n, uint32_t chk)
{
	out[0] = 0x00;
	out[1] = op;
	out[2] = (uint8_t)n;
	out[3] = (uint8_t)(n >> 8);
	put32(out + 4, chk);
	if (n)
		memcpy(out + ESP_CMD_HEADER, data, n);
	return ESP_CMD_HEADER + n;
}

const char *esp_command_name(uint8_t op)
{
	switch (op) {
	case ESP_FLASH_BEGIN: return "FLASH_BEGIN";
	case ESP_FLASH_DATA: return "FLASH_DATA";
	case ESP_FLASH_END: return "FLASH_END";
	case ESP_SYNC: return "SYNC";
	case ESP_WRITE_REG: return "WRITE_REG";
	case ESP_READ_REG: return "READ_REG";
	case ESP_SPI_SET_PARAMS: return "SPI_SET_PARAMS";
	case ESP_SPI_ATTACH: return "SPI_ATTACH";
	case ESP_SPI_FLASH_MD5: return "SPI_FLASH_MD5";
	case ESP_GET_SECURITY_INFO: return "GET_SECURITY_INFO";
	default: return "a command";
	}
}

const char *esp_rom_error(uint8_t code)
{
	switch (code) {
	case 0x05: return "the message is invalid";
	case 0x06: return "failed to act on the message";
	case 0x07: return "invalid CRC in the message";
	case 0x08: return "flash write error";
	case 0x09: return "flash read error";
	case 0x0A: return "flash read length error";
	case 0x0B: return "deflate error";
	default: return "an error the ROM's documentation does not name";
	}
}

/* ---- the lines ------------------------------------------------------------------------- */

/* esptool's USBJTAGSerialReset: idle; DTR (the boot strap); through
 * DTR 1 RTS 1 to RTS alone (reset); out of reset. */
const struct esp_line_step esp_enter_steps[] = {
	{0, 0, 100}, {1, 0, 100}, {1, 1, 0}, {0, 1, 100}, {0, 0, 0},
};
const size_t esp_enter_nsteps = sizeof esp_enter_steps / sizeof *esp_enter_steps;
/* esptool's HardReset with uses_usb. */
const struct esp_line_step esp_run_steps[] = {{0, 1, 200}, {0, 0, 200}};
const size_t esp_run_nsteps = sizeof esp_run_steps / sizeof *esp_run_steps;

struct esp {
	const struct esp_flash_opts *o;
	int fd, tty;
	int timeout_ms;
	struct slip_dec dec;
	uint8_t rx[512];
	size_t rxn, rxi;
	char *err;
	size_t errlen;
	int reading;    /* mote fuse --read: nothing is written (docs/esp.md §14.3) */
	int usj;        /* the ROM talks through the USB-Serial-JTAG */
	int strapped;   /* GPIO_STRAP said download mode by strapping (§8.3) */
	uint32_t strap; /* its value, when strapped */
};

static void sleep_ms(int ms)
{
	struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000};
	while (ms > 0 && nanosleep(&ts, &ts) != 0 && errno == EINTR)
		;
}

static uint64_t now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void run_steps(struct esp *e, const struct esp_line_step *st, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		int bits = 0;
		if (e->tty && ioctl(e->fd, TIOCMGET, &bits) == 0) {
			bits = (bits & ~(TIOCM_DTR | TIOCM_RTS)) | (st[i].dtr ? TIOCM_DTR : 0) |
			       (st[i].rts ? TIOCM_RTS : 0);
			ioctl(e->fd, TIOCMSET, &bits);   /* a pseudo-terminal has no lines: left alone */
		}
		if (e->o->lines) {
			FILE *f = fopen(e->o->lines, "a");
			if (f) {
				fprintf(f, "dtr=%d rts=%d\n", st[i].dtr, st[i].rts);
				fclose(f);
			}
		}
		if (e->o->trace)
			fprintf(e->o->trace, "esp: lines dtr=%d rts=%d\n", st[i].dtr, st[i].rts);
		sleep_ms(st[i].ms);
	}
}

/* ---- commands and answers ---------------------------------------------------------------- */

enum { A_OK = 0, A_TIMEOUT = -1, A_PORT = -2, A_STATUS = -3 };

static int send_cmd(struct esp *e, uint8_t op, const uint8_t *data, size_t n, uint32_t chk)
{
	uint8_t pkt[ESP_CMD_HEADER + 16 + ESP_FLASH_BLOCK], frame[2 * sizeof pkt + 2];
	size_t len = slip_encode(pkt, esp_command(pkt, op, data, n, chk), frame);
	if (e->o->trace)
		fprintf(e->o->trace, "esp: > %s, %zu bytes\n", esp_command_name(op), n);
	for (size_t at = 0; at < len;) {
		ssize_t w = write(e->fd, frame + at, len - at);
		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0) {
			snprintf(e->err, e->errlen, "cannot write to %s: %s", e->o->port, strerror(errno));
			return A_PORT;
		}
		at += (size_t)w;
	}
	return A_OK;
}

/* The answer to op: its value and its data (status bytes included) into
 * resp (at most cap). */
static int receive(struct esp *e, uint8_t op, int timeout_ms, uint32_t *value, uint8_t *resp,
		   size_t cap, size_t *rlen)
{
	uint64_t until = now_ms() + (uint64_t)timeout_ms;
	int skipped = 0;
	for (;;) {
		while (e->rxi < e->rxn) {
			if (slip_feed(&e->dec, e->rx[e->rxi++]) != 1)
				continue;
			const uint8_t *b = e->dec.buf;
			size_t n = e->dec.n;
			if (n < ESP_CMD_HEADER || b[0] != 0x01 || (size_t)(b[2] | b[3] << 8) != n - ESP_CMD_HEADER)
				continue;   /* not a response */
			if (b[1] != op) {
				if (++skipped > ESP_SKIP) {
					snprintf(e->err, e->errlen, "%s on %s answers %s with other packets (more "
						 "than ESP_SKIP = %d)", "the ROM loader", e->o->port,
						 esp_command_name(op), ESP_SKIP);
					return A_PORT;
				}
				continue;
			}
			*value = get32(b + 4);
			*rlen = n - ESP_CMD_HEADER < cap ? n - ESP_CMD_HEADER : cap;
			memcpy(resp, b + ESP_CMD_HEADER, *rlen);
			if (e->o->trace)
				fprintf(e->o->trace, "esp: < %s, %zu bytes, value 0x%08" PRIx32 "\n",
					esp_command_name(op), *rlen, *value);
			return A_OK;
		}
		uint64_t now = now_ms();
		if (now >= until) {
			snprintf(e->err, e->errlen, "no answer to %s on %s in %d ms", esp_command_name(op),
				 e->o->port, timeout_ms);
			return A_TIMEOUT;
		}
		long r = serial_read(e->fd, e->rx, sizeof e->rx, (int)(until - now));
		if (r < 0) {
			snprintf(e->err, e->errlen, "the port %s went away while waiting for the answer to "
				 "%s", e->o->port, esp_command_name(op));
			return A_PORT;
		}
		e->rxi = 0;
		e->rxn = (size_t)r;
	}
}

/* A command and its answer, the status bytes checked and taken off. */
static int command(struct esp *e, uint8_t op, const uint8_t *data, size_t n, uint32_t chk,
		   int timeout_ms, uint32_t *value, uint8_t *resp, size_t cap, size_t *rlen)
{
	uint8_t own[64];
	uint32_t v;
	size_t l;
	if (!resp)
		resp = own, cap = sizeof own;
	int rc = send_cmd(e, op, data, n, chk);
	if (rc == A_OK)
		rc = receive(e, op, timeout_ms, value ? value : &v, resp, cap, &l);
	if (rc != A_OK)
		return rc;
	if (l < ESP_STATUS_BYTES) {
		snprintf(e->err, e->errlen, "the answer to %s has %zu bytes, fewer than the ROM's %d "
			 "status bytes", esp_command_name(op), l, ESP_STATUS_BYTES);
		return A_STATUS;
	}
	l -= ESP_STATUS_BYTES;
	if (resp[l]) {
		snprintf(e->err, e->errlen, "the ROM loader refused %s: error 0x%02x (%s)",
			 esp_command_name(op), resp[l + 1], esp_rom_error(resp[l + 1]));
		return A_STATUS;
	}
	if (rlen)
		*rlen = l;
	return A_OK;
}

static int words(struct esp *e, uint8_t op, const uint32_t *w, size_t n, int timeout_ms)
{
	uint8_t d[32];
	for (size_t i = 0; i < n; i++)
		put32(d + 4 * i, w[i]);
	return command(e, op, d, 4 * n, 0, timeout_ms, NULL, NULL, 0, NULL);
}

static int read_reg(struct esp *e, uint32_t addr, uint32_t *v)
{
	uint8_t d[4];
	put32(d, addr);
	return command(e, ESP_READ_REG, d, 4, 0, e->timeout_ms, v, NULL, 0, NULL);
}

/* The eFuse controllers' register windows of the C3 and the C6 (docs/esp.md
 * §14.5): no WRITE_REG goes there, whatever asks for it. */
int esp_efuse_window(uint32_t addr)
{
	return (addr >= 0x60008800u && addr < 0x60008A00u) || (addr >= 0x600B0800u && addr < 0x600B0A00u);
}

static int write_reg(struct esp *e, uint32_t addr, uint32_t v)
{
	if (esp_efuse_window(addr)) {
		snprintf(e->err, e->errlen, "WRITE_REG to 0x%08" PRIx32 " refused: it is in an eFuse "
			 "controller's registers, and mote writes no eFuse (docs/esp.md §14.5)", addr);
		return A_STATUS;
	}
	uint32_t w[4] = {addr, v, 0xFFFFFFFF, 0};
	return words(e, ESP_WRITE_REG, w, 4, e->timeout_ms);
}

/* ---- the sequence ----------------------------------------------------------------------- */

/* Download mode and SYNC (docs/esp.md §8.4, step 1). */
static int enter_download(struct esp *e)
{
	static uint8_t sync[36] = {0x07, 0x07, 0x12, 0x20};
	memset(sync + 4, 0x55, 32);
	for (int round = 1; round <= ESP_CONNECT_TRIES; round++) {
		run_steps(e, esp_enter_steps, esp_enter_nsteps);
		for (int k = 1; k <= ESP_SYNC_TRIES; k++) {
			int rc = command(e, ESP_SYNC, sync, sizeof sync, 0, ESP_SYNC_TIMEOUT_MS, NULL, NULL, 0,
					 NULL);
			if (rc == A_PORT)
				return -1;
			if (rc != A_OK)
				continue;
			/* the ROM answers a SYNC eight times: let the rest go by */
			uint8_t junk[64];
			while (serial_read(e->fd, junk, sizeof junk, 50) > 0)
				;
			e->rxi = e->rxn = 0;
			memset(&e->dec, 0, sizeof e->dec);
			if (e->o->log)
				fprintf(e->o->log, "esp: %s is in download mode (the USB-Serial-JTAG reset "
					"sequence; SYNC answered)\n", e->o->port);
			if (e->o->trace)
				fprintf(e->o->trace, "esp: SYNC %d of reset sequence %d answered\n", k, round);
			return 0;
		}
	}
	snprintf(e->err, e->errlen, "no answer to SYNC on %s: after %d reset sequences and %d SYNCs "
		 "each, nothing there speaks the ROM loader's protocol (is it the board's USB-Serial-"
		 "JTAG port? holding BOOT while plugging it in enters download mode by hand)",
		 e->o->port, ESP_CONNECT_TRIES, ESP_SYNC_TRIES);
	return -1;
}

/* Step 2: the chip by GET_SECURITY_INFO's chip ID, else by its magic. */
static int identify(struct esp *e)
{
	const struct esp_chip *want = e->o->chip, *is = NULL;
	const char *title = NULL;
	char what[48] = "";
	uint8_t info[64];
	size_t n = 0;
	int rc = command(e, ESP_GET_SECURITY_INFO, NULL, 0, 0, e->timeout_ms, NULL, info, sizeof info,
			 &n);
	if (rc == A_PORT)
		return -1;
	if (rc == A_OK && n >= 16) {
		uint32_t id = get32(info + 12);
		is = esp_chip_by_security_id(id, &title);
		snprintf(what, sizeof what, "chip ID %" PRIu32, id);
	}
	if (!title) {
		uint32_t magic;
		if (read_reg(e, ESP_MAGIC_REG, &magic) != A_OK)
			return -1;
		is = esp_chip_by_magic(magic, &title);
		if (!title) {
			snprintf(e->err, e->errlen, "the chip on %s has magic value 0x%08" PRIx32 "%s%s, "
				 "which is no chip mote knows: nothing was written", e->o->port, magic,
				 what[0] ? " and " : "", what);
			return -1;
		}
		snprintf(what, sizeof what, "magic 0x%08" PRIx32, magic);
	}
	if (is != want) {
		if (e->reading)
			snprintf(e->err, e->errlen, "the chip on %s is an %s (%s), and the part is the %s: "
				 "its eFuse was not read", e->o->port, title, what, want->title);
		else
			snprintf(e->err, e->errlen, "the chip on %s is an %s (%s), and the images are for the "
				 "%s: nothing was written", e->o->port, title, what, want->title);
		return -1;
	}
	if (e->o->log)
		fprintf(e->o->log, "esp: the chip is the %s (%s)\n", title, what);
	return 0;
}

/* Step 3: on the USB-Serial-JTAG the ROM leaves the RTC and super
 * watchdogs running (esptool's disable_watchdogs). */
static int watchdogs(struct esp *e)
{
	const struct esp_chip *c = e->o->chip;
	uint32_t dev, conf;
	if (read_reg(e, c->uartdev, &dev) != A_OK)
		return -1;
	if ((dev & 0xFF) != ESP_UARTDEV_USB_JTAG)
		return 0;
	e->usj = 1;
	if (write_reg(e, c->wdt_wprotect, ESP_WDT_KEY) != A_OK ||
	    write_reg(e, c->wdt_config0, 0) != A_OK || write_reg(e, c->wdt_wprotect, 0) != A_OK ||
	    write_reg(e, c->swd_wprotect, c->swd_key) != A_OK ||
	    read_reg(e, c->swd_conf, &conf) != A_OK ||
	    write_reg(e, c->swd_conf, conf | c->swd_auto_feed) != A_OK ||
	    write_reg(e, c->swd_wprotect, 0) != A_OK)
		return -1;
	if (e->o->log)
		fprintf(e->o->log, "esp: the ROM talks through the USB-Serial-JTAG: RTC watchdog off, "
			"super watchdog feeding itself\n");
	/* the strap now, while the ROM answers (§8.3): a refusal or no answer
	 * (Secure Download Mode) leaves the RTS reset */
	uint32_t strap;
	if (c->strap_reg) {
		char ignored[200], *err = e->err;
		size_t errlen = e->errlen;
		e->err = ignored;
		e->errlen = sizeof ignored;
		int got = read_reg(e, c->strap_reg, &strap);
		e->err = err;
		e->errlen = errlen;
		if (got == A_OK && !(strap & c->strap_boot)) {
			e->strapped = 1;
			e->strap = strap;
			if (e->o->log)
				fprintf(e->o->log, "esp: GPIO_STRAP 0x%04" PRIx32 ": the chip was strapped into download "
					"mode (its BOOT button)\n", strap & 0xFFFF);
		}
	}
	return 0;
}

static int per_mb(int base, uint32_t ms_per_mb, uint32_t bytes)
{
	uint64_t t = (uint64_t)ms_per_mb * bytes / 0x100000u;
	return t > (uint64_t)base ? (int)t : base;
}

static void md5_padded(const struct esp_flash_image *im, uint8_t out[MD5_LEN])
{
	static const uint8_t ff[4] = {0xFF, 0xFF, 0xFF, 0xFF};
	struct md5 m;
	md5_init(&m);
	md5_update(&m, im->data, im->len);
	md5_update(&m, ff, (4 - im->len % 4) % 4);
	md5_final(&m, out);
}

static void hex16(char out[33], const uint8_t *d)
{
	for (int i = 0; i < MD5_LEN; i++)
		snprintf(out + 2 * i, 3, "%02x", d[i]);
}

/* Step 5: one image. */
static int write_image(struct esp *e, const struct esp_flash_image *im)
{
	uint32_t size = (im->len + 3) & ~3u, blocks = (size + ESP_FLASH_BLOCK - 1) / ESP_FLASH_BLOCK;
	uint32_t begin[5] = {size, blocks, ESP_FLASH_BLOCK, im->offset, 0};
	int retried = 0;
	if (words(e, ESP_FLASH_BEGIN, begin, 5, per_mb(e->timeout_ms, ESP_ERASE_MS_PER_MB, size)) != A_OK)
		return -1;
	for (uint32_t seq = 0; seq < blocks; seq++) {
		uint8_t d[16 + ESP_FLASH_BLOCK];
		uint32_t at = seq * ESP_FLASH_BLOCK, take = im->len - at < ESP_FLASH_BLOCK ? im->len - at
			: ESP_FLASH_BLOCK;
		put32(d, ESP_FLASH_BLOCK);
		put32(d + 4, seq);
		put32(d + 8, 0);
		put32(d + 12, 0);
		memset(d + 16, 0xFF, ESP_FLASH_BLOCK);
		memcpy(d + 16, im->data + at, take);
		int rc = A_TIMEOUT;
		for (int k = 1; k <= ESP_BLOCK_TRIES && rc != A_OK && rc != A_PORT; k++) {
			rc = command(e, ESP_FLASH_DATA, d, sizeof d, esp_checksum(d + 16, ESP_FLASH_BLOCK),
				     e->timeout_ms, NULL, NULL, 0, NULL);
			if (rc != A_OK && rc != A_PORT && k < ESP_BLOCK_TRIES) {
				retried++;
				if (e->o->log)
					fprintf(e->o->log, "esp: %s: block %" PRIu32 " of %" PRIu32 " again (%s)\n",
						im->name, seq, blocks, e->err);
			}
		}
		if (rc != A_OK) {
			char why[300];
			snprintf(why, sizeof why, "%s", e->err);
			snprintf(e->err, e->errlen, "%s: block %" PRIu32 " of %" PRIu32 " at 0x%06" PRIx32
				 " was not written in %d tries: %s", im->name, seq, blocks, im->offset + at,
				 ESP_BLOCK_TRIES, why);
			return -1;
		}
	}
	if (e->o->log)
		fprintf(e->o->log, "esp: %s: %" PRIu32 " bytes at 0x%06" PRIx32 " in %" PRIu32 " block%s "
			"of %u%s\n", im->name, im->len, im->offset, blocks, blocks == 1 ? "" : "s",
			ESP_FLASH_BLOCK, retried ? ", with blocks sent again" : "");
	return 0;
}

/* Step 6: the ROM's MD5 of an image's range against the host's. */
static int verify_image(struct esp *e, const struct esp_flash_image *im)
{
	uint32_t size = (im->len + 3) & ~3u;
	uint8_t d[16], resp[64], want[MD5_LEN];
	char whex[33], got[33];
	size_t n = 0;
	put32(d, im->offset);
	put32(d + 4, size);
	put32(d + 8, 0);
	put32(d + 12, 0);
	if (command(e, ESP_SPI_FLASH_MD5, d, 16, 0, per_mb(e->timeout_ms, ESP_MD5_MS_PER_MB, size), NULL,
		    resp, sizeof resp, &n) != A_OK)
		return -1;
	md5_padded(im, want);
	hex16(whex, want);
	if (n == 32) {   /* the ROM: ASCII hex */
		for (int i = 0; i < 32; i++)
			got[i] = (char)(resp[i] >= 'A' && resp[i] <= 'F' ? resp[i] + 32 : resp[i]);
		got[32] = 0;
	} else if (n == MD5_LEN) {   /* a stub: raw */
		hex16(got, resp);
	} else {
		snprintf(e->err, e->errlen, "SPI_FLASH_MD5 answered %zu bytes, neither 32 hex digits nor "
			 "16 bytes", n);
		return -1;
	}
	if (strcmp(got, whex)) {
		snprintf(e->err, e->errlen, "%s: the flash at 0x%06" PRIx32 " (%" PRIu32 " bytes) has "
			 "MD5 %.32s, and the image's is %s: it was not written as sent", im->name,
			 im->offset, size, got, whex);
		return -1;
	}
	if (e->o->log)
		fprintf(e->o->log, "esp: %s: md5 %s verified\n", im->name, whex);
	return 0;
}

/* §8.3: out of download mode into the application. On the
 * USB-Serial-JTAG, RTS is a core reset, which does not sample the strapping
 * pins again (esptool's advanced-options page): a chip put into download
 * mode by its BOOT button (GPIO_STRAP's SPI-boot bit 0) would stay there.
 * So, as esptool's ESP32-S3 hard_reset does for its USB port, such a chip
 * is reset by the RTC watchdog instead (ESP32C3ROM.watchdog_reset's four
 * writes, then 500 ms), a system reset that samples them again; the C6
 * has no strap_reg (esptool does not reset it by its watchdog). The words
 * that say which into how. */
static void reset_into_app(struct esp *e, char *how, size_t n)
{
	const struct esp_chip *c = e->o->chip;
	char ignored[200];
	struct esp q = *e;   /* a refusal here leaves the RTS reset: no error */
	q.err = ignored;
	q.errlen = sizeof ignored;
	q.timeout_ms = e->timeout_ms < 500 ? e->timeout_ms : 500;
	uint32_t strap = e->strap;
	if (e->usj && e->strapped && write_reg(&q, c->wdt_wprotect, ESP_WDT_KEY) == A_OK &&
	    write_reg(&q, c->wdt_config1, ESP_WDT_RESET_TIMEOUT) == A_OK &&
	    write_reg(&q, c->wdt_config0, ESP_WDT_RESET_CONFIG0) == A_OK) {
		/* the lock: the reset may come before its answer */
		q.timeout_ms = 100;
		write_reg(&q, c->wdt_wprotect, 0);
		sleep_ms(500);
		snprintf(how, n, "the RTC watchdog: GPIO_STRAP 0x%04" PRIx32 " says the chip was strapped into "
			 "download mode, which an RTS reset keeps", strap & 0xFFFF);
		return;
	}
	run_steps(e, esp_run_steps, esp_run_nsteps);
	snprintf(how, n, "RTS");
}

int esp_flash(const struct esp_flash_opts *o, char *err, size_t errlen)
{
	struct esp e = {.o = o, .err = err, .errlen = errlen};
	e.timeout_ms = o->timeout_ms > 0 ? o->timeout_ms : ESP_TIMEOUT_MS;
	e.fd = serial_open(o->port, ESP_BAUD, 1, &e.tty, err, errlen);
	if (e.fd < 0)
		return -1;
	int rc = enter_download(&e);
	if (rc == 0)
		rc = identify(&e);
	if (rc == 0)
		rc = watchdogs(&e);
	if (rc == 0) {
		uint32_t attach[2] = {0, 0};
		uint32_t params[6] = {0, o->flash_bytes, 0x10000, ESP_FLASH_SECTOR, 0x100, 0xFFFF};
		if (words(&e, ESP_SPI_ATTACH, attach, 2, e.timeout_ms) != A_OK ||
		    words(&e, ESP_SPI_SET_PARAMS, params, 6, e.timeout_ms) != A_OK)
			rc = -1;
	}
	for (uint32_t i = 0; rc == 0 && i < o->n; i++)
		rc = write_image(&e, &o->img[i]);
	for (uint32_t i = 0; rc == 0 && i < o->n; i++)
		rc = verify_image(&e, &o->img[i]);
	if (rc == 0) {
		/* no FLASH_END: to the ROM loader it means leaving the loader for
		 * the application (esptool's write_flash skips it for the ROM:
		 * "it causes the loader to exit and run user code"), after which
		 * nothing answers; the reset of §8.3 starts the application */
		char how[160];
		reset_into_app(&e, how, sizeof how);
		if (o->log)
			fprintf(o->log, "esp: reset into the application (%s)\n", how);
	}
	close(e.fd);
	return rc;
}

/* mote fuse --read (docs/esp.md §14.3): §8.4's steps 1 to 3, then READ_REG
 * at each address, then the reset into the application. Nothing else is
 * sent. */
int esp_read_regs(const struct esp_flash_opts *o, const uint32_t *addr, uint32_t n, uint32_t *out,
		  char *err, size_t errlen)
{
	struct esp e = {.o = o, .err = err, .errlen = errlen, .reading = 1};
	e.timeout_ms = o->timeout_ms > 0 ? o->timeout_ms : ESP_TIMEOUT_MS;
	e.fd = serial_open(o->port, ESP_BAUD, 1, &e.tty, err, errlen);
	if (e.fd < 0)
		return -1;
	int rc = enter_download(&e);
	if (rc == 0)
		rc = identify(&e);
	if (rc == 0)
		rc = watchdogs(&e);
	for (uint32_t i = 0; rc == 0 && i < n; i++)
		if (read_reg(&e, addr[i], &out[i]) != A_OK)
			rc = -1;
	if (rc == 0) {
		char how[160];
		reset_into_app(&e, how, sizeof how);
		if (o->log)
			fprintf(o->log, "esp: %" PRIu32 " registers read; reset into the application (%s)\n",
				n, how);
	}
	close(e.fd);
	return rc;
}
