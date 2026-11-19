#ifndef MOTE_FAKE_ESP_H
#define MOTE_FAKE_ESP_H

/* A fake ESP32 ROM loader (docs/esp.md §10): the commands mote flash
 * sends, answered as esptool's "Serial Protocol" page says the ROM
 * answers them, over a flash array that behaves as NOR flash does
 * (FLASH_BEGIN erases whole sectors to 0xFF, FLASH_DATA can only clear
 * bits), and a model of how the USB-Serial-JTAG reads DTR and RTS.
 *
 * It is written from the documentation, not from flash_esp.c: its SLIP
 * codec and packet reader are its own. It can be another chip, drop an
 * answer, call a checksum wrong, stall, or have a bit that will not
 * program. test_esp --serve puts it on a pseudo-terminal. */

#include "md5.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FAKE_FLASH_BYTES (4u << 20)
#define FAKE_SECTOR 0x1000u
#define FAKE_KEY_WDT 0x50D83AA1u

/* FAKE_EXITED: the ROM loader left after FLASH_END and answers nothing */
enum { FAKE_APP, FAKE_DOWNLOAD, FAKE_RESET, FAKE_EXITED };

struct fake_esp {
	uint8_t *flash;
	/* which chip */
	uint32_t magic;               /* at 0x40001000 */
	uint32_t chip_id;             /* GET_SECURITY_INFO's */
	int has_security_info;
	uint32_t uartdev_addr;        /* reads 3: the USB-Serial-JTAG */
	uint32_t wdt_wprotect_addr, wdt_config0_addr, swd_wprotect_addr, swd_conf_addr;
	uint32_t swd_key, swd_auto_feed;
	uint32_t wdt_config1_addr, strap_addr;   /* strap_addr 0: not modelled (the C6) */
	/* faults */
	int drop_data;                /* the Nth FLASH_DATA (from 1) is not answered, once */
	int bad_data;                 /* the Nth FLASH_DATA is answered "invalid CRC", once */
	int always_bad;               /* every FLASH_DATA is */
	int stall_after;              /* no answer after this many commands; 0: never */
	int stuck;                    /* bit 0 of flash[stuck_at] stays 1 */
	uint32_t stuck_at;
	/* state */
	int mode;                     /* FAKE_* */
	int boot_latch, dtr, rts;
	/* GPIO_STRAP as the last system reset latched it: bit 3 is GPIO9, 1
	 * for SPI boot, 0 when the BOOT button held it low (ESP-IDF's
	 * boot_mode.h); an RTS reset is a core reset and keeps it (esptool's
	 * advanced-options page), the RTC watchdog's system reset samples the
	 * pins again, the button released by then */
	uint32_t strap;
	uint32_t wdt_config1;
	int wdt_armed;                /* CONFIG0 enabled the watchdog: a system reset follows */
	uint32_t armed_config0, armed_config1;
	int attached;
	uint32_t params_size;
	int begun;
	uint32_t off, size, blocks, bsize;
	uint32_t wdt_wprotect, wdt_config0, swd_wprotect, swd_conf;
	/* what happened */
	int ncmd, ndata, nsync, nend, nmd5, nresets, nwdt, nstrap_reads;
	int wdt_off_at_begin, swd_fed_at_begin, size_at_begin; /* at the first FLASH_BEGIN */
	uint32_t hi;                  /* one past the highest byte written */
	/* the eFuse (docs/esp.md §14.5): its read registers, served from a
	 * dump; a WRITE_REG into the controller's window is refused and
	 * counted, never applied */
	uint32_t efuse_base;          /* the controller's window, 0x200 bytes */
	uint32_t efuse[0x200 / 4];
	int efuse_reads, efuse_writes;
};

#define FAKE_EFUSE_WINDOW 0x200u

static void fake_esp_init(struct fake_esp *f, int c6)
{
	memset(f, 0, sizeof *f);
	f->flash = malloc(FAKE_FLASH_BYTES);
	memset(f->flash, 0xFF, FAKE_FLASH_BYTES);
	f->has_security_info = 1;
	f->mode = FAKE_DOWNLOAD;
	f->wdt_config0 = 0x80000000u;   /* the RTC watchdog runs */
	f->strap = 0x0C;                /* GPIO8 and GPIO9 high: SPI boot */
	f->efuse_base = c6 ? 0x600B0800u : 0x60008800u;   /* the TRMs' DR_REG_EFUSE_BASE */
	if (c6) {
		f->magic = 0x2CE0806F;
		f->chip_id = 13;
		f->uartdev_addr = 0x4087F580;
		f->wdt_wprotect_addr = 0x600B1C18;
		f->wdt_config0_addr = 0x600B1C00;
		f->swd_wprotect_addr = 0x600B1C20;
		f->swd_conf_addr = 0x600B1C1C;
		f->swd_key = 0x50D83AA1;
		f->swd_auto_feed = 1u << 18;
		f->wdt_config1_addr = 0x600B1C04;
	} else {
		f->magic = 0x1B31506F;      /* an ESP32-C3 of revision 3 */
		f->chip_id = 5;
		f->uartdev_addr = 0x3FCDF07C;
		f->wdt_wprotect_addr = 0x600080A8;
		f->wdt_config0_addr = 0x60008090;
		f->swd_wprotect_addr = 0x600080B0;
		f->swd_conf_addr = 0x600080AC;
		f->swd_key = 0x8F1D312A;
		f->swd_auto_feed = 1u << 31;
		f->wdt_config1_addr = 0x60008094;
		f->strap_addr = 0x60004038;     /* the C3's TRM: GPIO_STRAP_REG */
	}
}

/* The board was plugged in with its BOOT button held: GPIO9 latched low,
 * the ROM in download mode from the start. */
static void fake_esp_strapped(struct fake_esp *f)
{
	f->strap = 0x04;
	f->mode = FAKE_DOWNLOAD;
}

/* The RTC watchdog's reset, once armed: a system reset, which samples the
 * strapping pins again (the button released: SPI boot) and boots the
 * application; the watchdog runs again after it. */
static void fake_esp_wdt_fire(struct fake_esp *f)
{
	if (!f->wdt_armed)
		return;
	f->wdt_armed = 0;
	f->strap = 0x0C;
	f->mode = FAKE_APP;
	f->boot_latch = 0;
	f->attached = f->begun = 0;
	f->wdt_config0 = 0x80000000u;
	f->wdt_config1 = 0;
	f->swd_conf = 0;
	f->nresets++;
	f->nwdt++;
}

/* A dump of mote fuse's format (docs/esp.md §14.3) into the eFuse's read
 * registers: BLOCK0 is six words from EFUSE_RD_WR_DIS_REG (window + 0x2C),
 * BLOCK1 six from + 0x44, BLOCK2 to BLOCK10 eight each from + 0x5C (the
 * C3's TRM; esptool's mem_definition.py). 0, or -1 on a line it cannot
 * read. */
static int fake_esp_efuse_load(struct fake_esp *f, const char *path)
{
	FILE *in = fopen(path, "r");
	char line[512];
	if (!in)
		return -1;
	while (fgets(line, sizeof line, in)) {
		unsigned blk, w[8];
		int n, at = 0;
		if (line[0] == '#' || line[0] == '\n')
			continue;
		if (sscanf(line, "BLOCK%u%n", &blk, &at) != 1 || blk > 10) {
			fclose(in);
			return -1;
		}
		for (n = 0; n < 8; n++) {
			int k = 0;
			if (sscanf(line + at, " %8x%n", &w[n], &k) != 1)
				break;
			at += k;
		}
		uint32_t off = blk == 0 ? 0x2C : blk == 1 ? 0x44 : 0x5C + 0x20 * (blk - 2);
		if (n != (blk < 2 ? 6 : 8)) {
			fclose(in);
			return -1;
		}
		for (int k = 0; k < n; k++)
			f->efuse[off / 4 + (uint32_t)k] = w[k];
	}
	fclose(in);
	return 0;
}

static uint32_t fake_get32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* One response as a SLIP frame appended to out; returns the bytes added. */
static size_t fake_respond(uint8_t *out, uint8_t op, uint32_t value, const uint8_t *data, size_t n,
			   uint8_t status, uint8_t error)
{
	uint8_t p[8 + 64 + 4];
	size_t len = 8 + n + 4, k = 0;
	p[0] = 0x01;
	p[1] = op;
	p[2] = (uint8_t)(n + 4);
	p[3] = (uint8_t)((n + 4) >> 8);
	p[4] = (uint8_t)value;
	p[5] = (uint8_t)(value >> 8);
	p[6] = (uint8_t)(value >> 16);
	p[7] = (uint8_t)(value >> 24);
	if (n)
		memcpy(p + 8, data, n);
	p[8 + n] = status;
	p[9 + n] = error;
	p[10 + n] = p[11 + n] = 0;
	out[k++] = 0xC0;
	for (size_t i = 0; i < len; i++) {
		if (p[i] == 0xC0) {
			out[k++] = 0xDB;
			out[k++] = 0xDC;
		} else if (p[i] == 0xDB) {
			out[k++] = 0xDB;
			out[k++] = 0xDD;
		} else {
			out[k++] = p[i];
		}
	}
	out[k++] = 0xC0;
	return k;
}

/* The lines as the USB-Serial-JTAG reads them (a model of what esptool's
 * two sequences rely on): DTR alone asks for download mode; RTS alone
 * holds the chip in reset; leaving reset boots, into download mode when
 * it was asked for since the last reset, else into the application. */
static void fake_esp_lines(struct fake_esp *f, int dtr, int rts)
{
	int was_reset = f->rts && !f->dtr;
	f->dtr = dtr;
	f->rts = rts;
	if (dtr && !rts)
		f->boot_latch = 1;
	if (rts && !dtr) {
		f->mode = FAKE_RESET;
	} else if (was_reset) {
		/* a core reset: the straps as latched, download mode while GPIO9 was low */
		f->mode = f->boot_latch || !(f->strap & 0x08) ? FAKE_DOWNLOAD : FAKE_APP;
		f->boot_latch = 0;
		f->attached = f->begun = 0;
		f->wdt_config0 = 0x80000000u;
		f->swd_conf = 0;
		f->nresets++;
	}
}

/* One decoded command packet; the SLIP frames of its answers into out (at
 * most 1024 bytes); returns their length. */
static size_t fake_esp_command(struct fake_esp *f, const uint8_t *p, size_t n, uint8_t *out)
{
	if (f->mode != FAKE_DOWNLOAD || n < 8 || p[0] != 0x00)
		return 0;   /* the application does not speak the protocol */
	uint8_t op = p[1];
	size_t dn = (size_t)(p[2] | p[3] << 8);
	uint32_t chk = fake_get32(p + 4);
	const uint8_t *d = p + 8;
	f->ncmd++;
	if (f->stall_after && f->ncmd > f->stall_after)
		return 0;
	if (dn != n - 8)
		return fake_respond(out, op, 0, NULL, 0, 1, 0x05);
	switch (op) {
	case 0x08: {   /* SYNC: answered eight times */
		static const uint8_t head[4] = {0x07, 0x07, 0x12, 0x20};
		size_t k = 0;
		if (dn != 36 || memcmp(d, head, 4))
			return fake_respond(out, op, 0, NULL, 0, 1, 0x05);
		for (int i = 4; i < 36; i++)
			if (d[i] != 0x55)
				return fake_respond(out, op, 0, NULL, 0, 1, 0x05);
		f->nsync++;
		for (int i = 0; i < 8; i++)
			k += fake_respond(out + k, op, 0, NULL, 0, 0, 0);
		return k;
	}
	case 0x0A: {   /* READ_REG */
		if (dn != 4)
			return fake_respond(out, op, 0, NULL, 0, 1, 0x05);
		uint32_t a = fake_get32(d), v = 0;
		if (a - f->efuse_base < FAKE_EFUSE_WINDOW) {
			f->efuse_reads++;
			return fake_respond(out, op, f->efuse[(a - f->efuse_base) / 4], NULL, 0, 0, 0);
		}
		if (a == 0x40001000)
			v = f->magic;
		else if (a == f->uartdev_addr)
			v = 0xAB000003;   /* only the low byte is the port */
		else if (a == f->swd_conf_addr)
			v = f->swd_conf;
		else if (a == f->wdt_config0_addr)
			v = f->wdt_config0;
		else if (f->strap_addr && a == f->strap_addr) {
			v = f->strap;
			f->nstrap_reads++;
		}
		return fake_respond(out, op, v, NULL, 0, 0, 0);
	}
	case 0x09: {   /* WRITE_REG: address, value, mask, delay */
		if (dn != 16)
			return fake_respond(out, op, 0, NULL, 0, 1, 0x05);
		uint32_t a = fake_get32(d), v = fake_get32(d + 4);
		if (a - f->efuse_base < FAKE_EFUSE_WINDOW) {
			f->efuse_writes++;   /* counted, refused, not applied */
			return fake_respond(out, op, 0, NULL, 0, 1, 0x06);
		}
		if (a == f->wdt_wprotect_addr)
			f->wdt_wprotect = v;
		else if (a == f->swd_wprotect_addr)
			f->swd_wprotect = v;
		else if (a == f->wdt_config1_addr && f->wdt_wprotect == FAKE_KEY_WDT)
			f->wdt_config1 = v;
		else if (a == f->wdt_config0_addr && f->wdt_wprotect == FAKE_KEY_WDT) {
			f->wdt_config0 = v;   /* only with the key in place */
			if ((v & 1u << 31) && f->wdt_config1) {   /* wdt_en with a timeout: armed */
				f->wdt_armed = 1;
				f->armed_config0 = v;
				f->armed_config1 = f->wdt_config1;
			}
		}
		else if (a == f->swd_conf_addr && f->swd_wprotect == f->swd_key)
			f->swd_conf = v;
		return fake_respond(out, op, 0, NULL, 0, 0, 0);
	}
	case 0x14: {   /* GET_SECURITY_INFO: flags, crypt count, 7 purposes, chip ID, API */
		uint8_t info[20] = {0};
		if (!f->has_security_info || dn)
			return fake_respond(out, op, 0, NULL, 0, 1, 0x05);
		info[12] = (uint8_t)f->chip_id;
		info[13] = (uint8_t)(f->chip_id >> 8);
		return fake_respond(out, op, 0, info, sizeof info, 0, 0);
	}
	case 0x0D:   /* SPI_ATTACH: two words for the ROM */
		if (dn != 8)
			return fake_respond(out, op, 0, NULL, 0, 1, 0x05);
		f->attached = 1;
		return fake_respond(out, op, 0, NULL, 0, 0, 0);
	case 0x0B:   /* SPI_SET_PARAMS */
		if (dn != 24 || fake_get32(d) != 0 || fake_get32(d + 8) != 0x10000 ||
		    fake_get32(d + 12) != 0x1000 || fake_get32(d + 16) != 0x100 ||
		    fake_get32(d + 20) != 0xFFFF)
			return fake_respond(out, op, 0, NULL, 0, 1, 0x05);
		f->params_size = fake_get32(d + 4);
		return fake_respond(out, op, 0, NULL, 0, 0, 0);
	case 0x02: {   /* FLASH_BEGIN: erases now; five words for the ROM */
		if (dn != 20 || fake_get32(d + 16) != 0)
			return fake_respond(out, op, 0, NULL, 0, 1, 0x05);
		if (!f->attached)
			return fake_respond(out, op, 0, NULL, 0, 1, 0x06);
		f->size = fake_get32(d);
		f->blocks = fake_get32(d + 4);
		f->bsize = fake_get32(d + 8);
		f->off = fake_get32(d + 12);
		if (f->off > FAKE_FLASH_BYTES || f->size > FAKE_FLASH_BYTES - f->off || f->bsize > 0x400 ||
		    (f->size && (uint64_t)f->blocks * f->bsize < f->size))
			return fake_respond(out, op, 0, NULL, 0, 1, 0x05);
		if (f->size) {
			uint32_t lo = f->off / FAKE_SECTOR * FAKE_SECTOR;
			uint32_t hi = (f->off + f->size + FAKE_SECTOR - 1) / FAKE_SECTOR * FAKE_SECTOR;
			memset(f->flash + lo, 0xFF, hi - lo);
		}
		if (!f->begun && !f->ndata) {
			f->wdt_off_at_begin = f->wdt_config0 == 0;
			f->swd_fed_at_begin = (f->swd_conf & f->swd_auto_feed) != 0;
			f->size_at_begin = (int)f->params_size;
		}
		f->begun = 1;
		return fake_respond(out, op, 0, NULL, 0, 0, 0);
	}
	case 0x03: {   /* FLASH_DATA: size, sequence, 0, 0, data; checksum over the data */
		f->ndata++;
		if (f->drop_data && f->ndata == f->drop_data)
			return 0;
		if (f->always_bad || (f->bad_data && f->ndata == f->bad_data))
			return fake_respond(out, op, 0, NULL, 0, 1, 0x07);
		if (!f->begun)
			return fake_respond(out, op, 0, NULL, 0, 1, 0x06);
		if (dn < 16 || fake_get32(d) != dn - 16 || fake_get32(d) != f->bsize ||
		    fake_get32(d + 4) >= f->blocks || fake_get32(d + 8) || fake_get32(d + 12))
			return fake_respond(out, op, 0, NULL, 0, 1, 0x05);
		uint8_t sum = 0xEF;
		for (size_t i = 16; i < dn; i++)
			sum ^= d[i];
		if (chk != sum)
			return fake_respond(out, op, 0, NULL, 0, 1, 0x07);
		uint32_t at = f->off + fake_get32(d + 4) * f->bsize;
		if (at > FAKE_FLASH_BYTES - f->bsize)
			return fake_respond(out, op, 0, NULL, 0, 1, 0x08);
		for (uint32_t i = 0; i < f->bsize; i++)
			f->flash[at + i] &= d[16 + i];
		if (f->stuck && f->stuck_at >= at && f->stuck_at < at + f->bsize)
			f->flash[f->stuck_at] |= 1;
		if (at + f->bsize > f->hi)
			f->hi = at + f->bsize;
		return fake_respond(out, op, 0, NULL, 0, 0, 0);
	}
	case 0x04:   /* FLASH_END: the ROM loader leaves to run the application,
		      * unanswered (esptool skips it for the ROM: "it causes the
		      * loader to exit and run user code"; a C3 never answered it),
		      * and answers nothing until the next reset */
		f->nend++;
		f->begun = 0;
		f->mode = FAKE_EXITED;
		return 0;
	case 0x13: {   /* SPI_FLASH_MD5: address, size, 0, 0; 32 hex digits from the ROM */
		uint8_t dg[16], text[33];
		if (dn != 16)
			return fake_respond(out, op, 0, NULL, 0, 1, 0x05);
		if (!f->attached)
			return fake_respond(out, op, 0, NULL, 0, 1, 0x06);
		uint32_t a = fake_get32(d), z = fake_get32(d + 4);
		if (a > FAKE_FLASH_BYTES || z > FAKE_FLASH_BYTES - a)
			return fake_respond(out, op, 0, NULL, 0, 1, 0x0A);
		md5(f->flash + a, z, dg);
		for (int i = 0; i < 16; i++)
			snprintf((char *)text + 2 * i, 3, "%02x", dg[i]);
		f->nmd5++;
		return fake_respond(out, op, 0, text, 32, 0, 0);
	}
	default:
		return fake_respond(out, op, 0, NULL, 0, 1, 0x05);
	}
}

#endif
