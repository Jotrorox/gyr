/* The fake CMSIS-DAP probe and the fake RP2 part behind it (docs/flash.md
 * §10.9), shared by test/unit/test_dap.c's in-process tests and its
 * --serve mode (test/dap.sh): a CMSIS-DAP v1 command processor, an SWD
 * target at the DP/AP level (the line's dormant and reset states, the
 * multidrop TARGETSEL, DPv2 or ADIv6, CTRL/STAT's power-up, sticky
 * errors, a MEM-AP with its 1 KB TAR wrap), and behind the MEM-AP the
 * tree's own Cortex-M simulator running the part's machine from its
 * manifest, with a boot ROM written here: the magic, the function table
 * as the real one lays it out, and the flash functions modelled in C at
 * their entry addresses (the core executes the host's trampoline, the
 * call and the return for real). DHCSR, DCRSR/DCRDR, DEMCR, AIRCR, DFSR
 * and the FPB are mapped onto the simulator. Faults can be injected:
 * WAIT, a FAULT with its sticky error, a request that is never answered,
 * a stuck flash bit, no SWD, the packet size. */

#ifndef MOTE_FAKE_DAP_H
#define MOTE_FAKE_DAP_H

#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "arena.h"
#include "dap.h"
#include "diag.h"
#include "driver.h"
#include "manifest.h"
#include "resolve.h"
#include "sim_cm.h"
#include "types.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define FK_ROM_SIZE 0x8000u
#define FK_ROM_SP 0x20042000u
#define FK_RESET 0x100u            /* the boot ROM's reset handler: the boot, modelled */
#define FK_IDLE 0x110u             /* where it waits with no image (BOOTSEL) */
#define FK_TABLE 0x200u
#define FK_FUNCS 0x400u            /* the functions' bodies, 16 bytes apart */
#define FK_MAX_FUNCS 24

enum { FK_RP2040, FK_RP2350 };
enum { LINE_DORMANT, LINE_SWD, LINE_RESET };

struct fk_func {
	char code[3];
	uint32_t addr;             /* the Arm Secure (or only) entry */
};

struct fake {
	int part;                  /* FK_RP2040, FK_RP2350 */
	struct cm_machine m;
	arena a;
	struct cms *s;
	uint8_t rom[FK_ROM_SIZE];
	uint32_t rom_size, flash_base, flash_size;
	uint8_t *flash_keep;       /* the flash across a reset (a new simulator): every write to
				      the flash (the modelled functions) goes to both */
	uint32_t flash_top;        /* bytes of it ever written */
	struct fk_func funcs[FK_MAX_FUNCS];
	uint32_t nfuncs;
	/* the probe */
	uint32_t packet, caps;
	const char *version;
	uint32_t commands, sessions;
	int info_sized;            /* the host asked the packet size */
	/* the line and the DP */
	int line, selected, multidrop;
	uint64_t ones;             /* consecutive 1 bits on the line */
	uint8_t bits[24];          /* the last 192 bits, newest in bit 0 of bits[0]... */
	uint32_t select, ctrl, sticky, rdbuff, dpidr, targetid, targetsel, dlpidr, apidr, ap;
	int adiv6;
	/* the MEM-AP */
	uint32_t csw, tar;
	/* the core's debug */
	int halted, stepped, want_boot, lockup;
	uint32_t dhcsr, demcr, dfsr, dcrdr, reset_st;
	uint32_t fp_ctrl, fp_comp[8], fp_n, fp_rev;
	/* the flash functions' state */
	int connected, xip;
	/* the UART bridge (the probe's CDC) */
	int uart, cdc_fd;
	const char *uart_pin;
	uint32_t uart_baud, uart_sent;
	/* faults */
	uint32_t wait_n, fault_n, drop_at, stuck_addr;
	uint8_t stuck_mask;
	int no_resetreq;
	/* what the host did wrong */
	char violation[400];
	uint32_t violations;
	uint32_t erases, programs, calls;
};

/* The simulator's complaints (an erased flash that does not boot) are the
 * fake's business, not the test's output. */
static void fk_sink(void *ctx, const char *level, span sp, const char *msg)
{
	(void)ctx, (void)level, (void)sp, (void)msg;
}

static void diag_quiet_begin(void)
{
	diag_set_sink(fk_sink, NULL);
}

static void diag_quiet_end(void)
{
	diag_set_sink(NULL, NULL);
}

static void fk_violate(struct fake *f, const char *fmt, ...) DIAG_PRINTF(2, 3);
static void fk_violate(struct fake *f, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	if (!f->violations++)
		vsnprintf(f->violation, sizeof f->violation, fmt, ap);
	va_end(ap);
}

static void fk_put16(uint8_t *b, uint32_t v)
{
	b[0] = (uint8_t)v, b[1] = (uint8_t)(v >> 8);
}

static void fk_put32(uint8_t *b, uint32_t v)
{
	b[0] = (uint8_t)v, b[1] = (uint8_t)(v >> 8), b[2] = (uint8_t)(v >> 16), b[3] = (uint8_t)(v >> 24);
}

static uint32_t fk_get32(const uint8_t *b)
{
	return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}

static void fk_func(struct fake *f, const char *code, uint32_t addr)
{
	snprintf(f->funcs[f->nfuncs].code, 3, "%s", code);
	f->funcs[f->nfuncs++].addr = addr;
}

/* The boot ROM: the RP2040's (code, address) pairs, or the RP2350's
 * entries with flags (RISC-V 0x01, Arm Secure 0x04, Arm Non-secure 0x10:
 * a halfword each, in that order), decoys among them. Every body is
 * `bx lr; nop`; the Arm Secure entries are modelled at their address. */
static void fk_rom(struct fake *f)
{
	static const char *const codes[] = {"P3", "IF", "EX", "RE", "RP", "FC", "CX", "SR", "RA", "R3"};
	memset(f->rom, 0xFF, sizeof f->rom);
	fk_put32(f->rom, FK_ROM_SP);
	fk_put32(f->rom + 4, FK_RESET | 1);
	f->rom[0x10] = 'M', f->rom[0x11] = 'u', f->rom[0x12] = f->part == FK_RP2040 ? 1 : 2;
	f->rom[0x13] = f->part == FK_RP2040 ? 3 : 2;   /* the version */
	fk_put16(f->rom + 0x14, FK_TABLE);
	fk_put16(f->rom + 0x16, 0);
	fk_put16(f->rom + 0x18, 0);
	fk_put16(f->rom + FK_RESET, 0x4770);
	fk_put16(f->rom + FK_IDLE, 0xE7FE);   /* b . */
	uint32_t t = FK_TABLE, body = FK_FUNCS;
	f->nfuncs = 0;
	for (size_t k = 0; k < sizeof codes / sizeof *codes; k++) {
		uint32_t code = (uint32_t)(codes[k][0] | codes[k][1] << 8);
		if (f->part == FK_RP2040 && (codes[k][0] == 'S' || (codes[k][0] == 'R' && codes[k][1] == 'A')))
			continue;
		fk_put16(f->rom + t, code);
		if (f->part == FK_RP2040) {
			fk_put16(f->rom + t + 2, body | 1);
			fk_func(f, codes[k], body);
			t += 4;
		} else {
			/* RISC-V, Arm Secure and Arm Non-secure entries; "R3" has no
			 * Arm Secure one */
			int arm_s = codes[k][1] != '3';
			uint32_t flags = 0x01 | (arm_s ? 0x04 : 0) | 0x10;
			fk_put16(f->rom + t + 2, flags);
			fk_put16(f->rom + t + 4, body + 4);          /* RISC-V: not modelled */
			if (arm_s) {
				fk_put16(f->rom + t + 6, body | 1);
				fk_put16(f->rom + t + 8, (body + 8) | 1);   /* Non-secure: not modelled */
				fk_func(f, codes[k], body);
				t += 10;
			} else {
				fk_put16(f->rom + t + 6, (body + 8) | 1);
				t += 8;
			}
		}
		fk_put16(f->rom + body, 0x4770);       /* bx lr */
		fk_put16(f->rom + body + 2, 0xBF00);
		fk_put16(f->rom + body + 4, 0xDEFE);   /* udf: a wrong entry faults */
		fk_put16(f->rom + body + 8, 0xDEFE);
		body += 16;
	}
	fk_put16(f->rom + t, 0);
}

/* A new simulator for the part (a reset), the flash kept. */
static void fk_instance(struct fake *f)
{
	if (f->s) {
		arena_free(&f->a);
		memset(&f->a, 0, sizeof f->a);
	}
	f->s = cms_new(&f->a, &f->m);
	cms_load_bytes(f->s, 0, f->rom, f->rom_size);
	cms_load_bytes(f->s, f->flash_base, f->flash_keep, f->flash_top);   /* erased above */
	f->uart = f->uart_pin ? cms_log_uart(f->s, f->uart_pin, f->uart_baud) : -1;
	f->uart_sent = 0;
	f->lockup = 0;
	f->want_boot = 0;
}

/* The boot ROM's start of the image, or its wait with none. */
static void fk_boot(struct fake *f)
{
	fk_instance(f);
	diag_quiet_begin();
	int bad = cms_reset(f->s) != 0;
	diag_quiet_end();
	if (bad)
		cms_core_start(f->s, 0, FK_IDLE, FK_ROM_SP);
	f->xip = !bad;
	f->connected = 0;
}

/* A system reset (SYSRESETREQ, nRESET): with DEMCR.VC_CORERESET the core
 * halts at the boot ROM's reset handler, else the boot ROM boots. */
static void fk_reset(struct fake *f)
{
	f->reset_st = 1;
	if (f->demcr & 1) {
		fk_instance(f);
		cms_core_start(f->s, 0, FK_RESET, FK_ROM_SP);
		f->halted = 1;
		f->dfsr |= 0x9;   /* VCATCH, HALTED */
		f->xip = f->connected = 0;
	} else {
		fk_boot(f);
		f->halted = 0;
	}
}

static int fk_load(struct fake *f, int part, const char *std)
{
	memset(f, 0, sizeof *f);
	f->part = part;
	struct opts o;
	memset(&o, 0, sizeof o);
	o.cmd = CMD_SIM;
	o.std = std;
	o.target = part == FK_RP2040 ? "rp2040" : "rp2350";
	struct program p;
	int rc, ok = driver_front_end(&o, &p, &rc) && p.manifest &&
		     driver_cm_machine(p.manifest, &f->m) == 0;
	types_reset();
	program_free(&p);
	if (!ok)
		return -1;
	f->rom_size = part == FK_RP2040 ? 0x4000 : 0x8000;
	struct cm_region *r = &f->m.regions[f->m.nregions++];
	snprintf(r->name, sizeof r->name, "bootrom");
	r->base = 0, r->size = f->rom_size, r->kind = CM_MEM_ROM, r->exec = 1, r->cost = 2;
	for (int k = 0; k < f->m.nregions; k++)
		if (f->m.regions[k].base == 0x10000000u)
			f->flash_base = f->m.regions[k].base, f->flash_size = f->m.regions[k].size;
	f->flash_keep = malloc(f->flash_size);
	memset(f->flash_keep, 0xFF, f->flash_size);
	fk_rom(f);
	f->packet = 64;
	f->caps = 0x01;
	f->version = "1.3.0";
	f->line = LINE_DORMANT;   /* DPv2 parts power up dormant */
	f->multidrop = part == FK_RP2040;
	f->dpidr = part == FK_RP2040 ? 0x0BC12477u : 0x4C013477u;
	f->targetid = part == FK_RP2040 ? 0x01002927u : 0x00040927u;
	f->targetsel = 0x01002927u;
	f->dlpidr = 0x00000001u;
	f->apidr = part == FK_RP2040 ? 0x04770031u : 0x14770015u;
	f->adiv6 = part == FK_RP2350;
	f->ap = part == FK_RP2040 ? 0 : 0x2000;
	f->fp_n = part == FK_RP2040 ? 4 : 8;
	f->fp_rev = part == FK_RP2040 ? 0 : 1;
	f->cdc_fd = -1;
	fk_boot(f);   /* power-up: an erased flash, the boot ROM waits */
	return 0;
}

static void fk_free(struct fake *f)
{
	arena_free(&f->a);
	free(f->flash_keep);
	f->flash_keep = NULL;
}

/* ---- the core: the boot ROM's functions, halting, the FPB ------------------------------ */

static uint32_t fk_pc(struct fake *f)
{
	return cms_reg(f->s, 0, CMS_R_PC);
}

static int fk_fpb_hit(struct fake *f, uint32_t pc)
{
	if (!(f->fp_ctrl & 1))
		return 0;
	for (uint32_t k = 0; k < f->fp_n; k++) {
		uint32_t c = f->fp_comp[k], a;
		if (!(c & 1))
			continue;
		if (f->fp_rev == 0)
			a = (c & 0x1FFFFFFCu) | ((c >> 30) == 2 ? 2u : 0u);
		else
			a = c & ~1u;
		if (a == pc)
			return 1;
	}
	return 0;
}

static void fk_halt(struct fake *f, uint32_t why)
{
	f->halted = 1;
	f->dfsr |= 1 | why;
}

static uint32_t fk_flash_off(struct fake *f, uint32_t off, uint32_t n, const char *what)
{
	if (off % 256 || off + n > f->flash_size || n % 256)
		fk_violate(f, "%s(0x%x, %u): not whole pages of the flash", what, off, n);
	return off;
}

/* A modelled boot ROM function at pc: done in C, then a return to lr. */
static int fk_rom_func(struct fake *f, uint32_t pc)
{
	uint32_t k = 0;
	while (k < f->nfuncs && f->funcs[k].addr != pc)
		k++;
	if (k == f->nfuncs)
		return 0;
	const char *c = f->funcs[k].code;
	uint32_t r0 = cms_reg(f->s, 0, 0), r1 = cms_reg(f->s, 0, 1), r2 = cms_reg(f->s, 0, 2);
	f->calls++;
	if (!strcmp(c, "IF")) {
		f->connected = 1;
	} else if (!strcmp(c, "EX")) {
		if (!f->connected)
			fk_violate(f, "flash_exit_xip before connect_internal_flash");
		f->xip = 0;
	} else if (!strcmp(c, "CX")) {
		if (!f->connected)
			fk_violate(f, "flash_enter_cmd_xip before connect_internal_flash");
		f->xip = 1;
	} else if (!strcmp(c, "RE")) {
		if (!f->connected || f->xip)
			fk_violate(f, "flash_range_erase with the flash %s", f->xip ? "in XIP" : "not connected");
		if (r0 % 4096 || r1 % 4096)
			fk_violate(f, "flash_range_erase(0x%x, %u): not whole sectors", r0, r1);
		fk_flash_off(f, r0, r1, "flash_range_erase");
		for (uint32_t i = 0; i < r1 && r0 + i < f->flash_size; i++)
			cms_poke(f->s, f->flash_base + r0 + i, 0xFF), f->flash_keep[r0 + i] = 0xFF;
		f->erases++;
	} else if (!strcmp(c, "RP")) {
		if (!f->connected || f->xip)
			fk_violate(f, "flash_range_program with the flash %s", f->xip ? "in XIP" : "not connected");
		fk_flash_off(f, r0, r2, "flash_range_program");
		for (uint32_t i = 0; i < r2 && r0 + i < f->flash_size; i++) {
			uint32_t a = f->flash_base + r0 + i;
			uint8_t v = cms_peek(f->s, a) & cms_peek(f->s, r1 + i);   /* NOR: bits clear only */
			if (a == f->stuck_addr)
				v &= (uint8_t)~f->stuck_mask;
			cms_poke(f->s, a, v);
			f->flash_keep[r0 + i] = v;
			if (r0 + i + 1 > f->flash_top)
				f->flash_top = r0 + i + 1;
		}
		f->programs++;
	} else if (!strcmp(c, "SR")) {
		if (f->part != FK_RP2350 || r0 != 1)
			fk_violate(f, "bootrom_state_reset(%u)", r0);
	}
	uint32_t lr = cms_reg(f->s, 0, CMS_R_LR);
	cms_set_reg(f->s, 0, CMS_R_PC, lr & ~1u);
	return 1;
}

/* At the instruction about to run: the modelled functions done, then a
 * halt at a bkpt or a breakpoint, or the boot at the boot ROM's reset
 * handler. 1 when the core must not go on. */
static int fk_check(struct fake *f)
{
	for (int k = 0; k < 4 && fk_rom_func(f, fk_pc(f)); k++)
		;
	uint32_t pc = fk_pc(f);
	if (pc == FK_RESET) {
		f->want_boot = 1;
		return 1;
	}
	uint8_t hi = cms_peek(f->s, pc + 1);
	if (hi == 0xBE) {   /* bkpt: halts before it runs */
		fk_halt(f, 0x2);
		return 1;
	}
	if (fk_fpb_hit(f, pc)) {
		fk_halt(f, 0x2);
		return 1;
	}
	return 0;
}

struct fk_run {
	struct fake *f;
	uint32_t budget;
};

static int fk_after(void *ctx)
{
	struct fk_run *r = ctx;
	if (fk_check(r->f))
		return 1;
	return --r->budget == 0;
}

/* Runs the core for up to steps while it is not halted. */
static void fk_run(struct fake *f, uint32_t steps)
{
	if (f->halted || f->lockup)
		return;
	if (fk_check(f)) {
		if (f->want_boot)
			fk_boot(f);
		return;
	}
	struct fk_run r = {f, steps};
	diag_quiet_begin();
	enum cms_stop st = cms_run_hook(f->s, fk_after, &r);
	diag_quiet_end();
	if (st != CMS_RUNNING)
		f->lockup = 1;
	if (f->want_boot)
		fk_boot(f);
	if (f->uart >= 0) {
		const uint8_t *b;
		const uint64_t *t;
		uint32_t n = cms_uart_bytes(f->s, f->uart, &b, &t);
		if (n > f->uart_sent && f->cdc_fd >= 0) {
			ssize_t w = write(f->cdc_fd, b + f->uart_sent, n - f->uart_sent);
			(void)w;   /* nobody listening: dropped, as a UART does */
		}
		f->uart_sent = n;
	}
}

static void fk_step(struct fake *f)
{
	if (fk_check(f)) {
		if (f->want_boot)
			fk_boot(f);
		if (!f->halted)
			fk_halt(f, 0);
		return;
	}
	/* C_STEP is core 0's: with core 1 launched the simulator's step may
	 * be core 1's instruction, so step until core 0 has run one */
	uint64_t was = cms_cycles(f->s, 0);
	enum cms_stop st = CMS_RUNNING;
	diag_quiet_begin();
	for (int k = 0; k < 64 && st == CMS_RUNNING; k++) {
		st = cms_step(f->s);
		if (cms_cycles(f->s, 0) != was)
			break;
	}
	diag_quiet_end();
	if (st != CMS_RUNNING)
		f->lockup = 1;
	for (int k = 0; k < 4 && fk_rom_func(f, fk_pc(f)); k++)
		;
	fk_halt(f, 0);
}

static int fk_regsel(uint32_t sel)
{
	return sel <= 15 ? (int)sel : sel == 16 ? CMS_R_XPSR : sel == 17 ? CMS_R_MSP : sel == 18 ? CMS_R_PSP : -1;
}

/* A word, halfword or byte at addr through the MEM-AP: 0, or -1 (a bus
 * error: FAULT). */
static int fk_mem(struct fake *f, uint32_t addr, unsigned size, int write, uint32_t *v)
{
	if (addr >= 0xE0000000u) {
		uint32_t x = write ? *v : 0;
		switch (addr) {
		case DAP_CPUID:
			x = f->m.cpuid;
			break;
		case DAP_AIRCR:
			if (write && (x >> 16) == 0x05FA && (x & 4) && !f->no_resetreq)
				fk_reset(f);
			x = 0xFA050000u;
			break;
		case DAP_DFSR:
			if (write)
				f->dfsr &= ~x;
			x = f->dfsr;
			break;
		case DAP_DHCSR:
			if (write) {
				if ((x >> 16) != 0xA05F)
					break;
				f->dhcsr = x & 0xF;
				if (!(x & 1)) {
					f->halted = 0;
				} else if (x & 2) {
					if (!f->halted)
						fk_halt(f, 0);
				} else if (x & 4) {
					if (!f->halted)
						fk_violate(f, "C_STEP while running");
					f->halted = 0;
					fk_step(f);
				} else {
					f->halted = 0;
				}
				break;
			}
			if (!f->halted)
				fk_run(f, 20000);   /* time passes while the host polls */
			x = f->dhcsr | 0x10000 | (f->halted ? 0x20000u : 0) | (f->lockup ? 0x80000u : 0) |
			    (f->reset_st ? 0x2000000u : 0);
			f->reset_st = 0;
			break;
		case DAP_DCRSR:
			if (write) {
				int r = fk_regsel(x & 0x7F);
				if (!f->halted)
					fk_violate(f, "DCRSR while the core runs");
				if (r < 0)
					fk_violate(f, "DCRSR REGSEL %u", x & 0x7F);
				else if (x & 0x10000)
					cms_set_reg(f->s, 0, r, f->dcrdr);
				else
					f->dcrdr = cms_reg(f->s, 0, r);
			}
			break;
		case DAP_DCRDR:
			if (write)
				f->dcrdr = x;
			x = f->dcrdr;
			break;
		case DAP_DEMCR:
			if (write)
				f->demcr = x;
			x = f->demcr;
			break;
		case DAP_FP_CTRL:
			if (write && (x & 2))
				f->fp_ctrl = x & 1;
			x = f->fp_ctrl | (f->fp_n & 0xF) << 4 | (f->fp_n >> 4) << 12 | f->fp_rev << 28;
			break;
		default:
			if (addr >= DAP_FP_COMP0 && addr < DAP_FP_COMP0 + 4 * f->fp_n) {
				if (write)
					f->fp_comp[(addr - DAP_FP_COMP0) / 4] = x;
				x = f->fp_comp[(addr - DAP_FP_COMP0) / 4];
			}
			break;
		}
		if (!write)
			*v = x;
		return 0;
	}
	if (addr >= f->flash_base && addr < f->flash_base + f->flash_size && (write || !f->xip))
		return -1;   /* not through XIP: the flash is in command mode, or a write */
	char why[200];
	return cms_bus_access(f->s, write, addr, size, v, why, sizeof why);
}

/* ---- the debug port ------------------------------------------------------------------- */

/* A bit on the line (DAP_SWJ_Sequence, DAP_SWD_Sequence's output). */
static void fk_bit(struct fake *f, int b)
{
	for (int i = (int)sizeof f->bits - 1; i > 0; i--)
		f->bits[i] = (uint8_t)(f->bits[i] << 1 | f->bits[i - 1] >> 7);
	f->bits[0] = (uint8_t)(f->bits[0] << 1 | (b & 1));
	if (b) {
		f->ones++;
		return;
	}
	if (f->ones >= 50 && f->line != LINE_DORMANT) {   /* a line reset */
		f->line = LINE_RESET;
		f->selected = !f->multidrop;
	}
	f->ones = 0;
}

/* The last n bits as sent (the oldest first), compared with a sequence
 * given least significant bit first. */
static int fk_seen(struct fake *f, const uint8_t *seq, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++) {
		uint32_t age = n - 1 - i;   /* bit i of seq was sent age bits ago */
		int got = f->bits[age / 8] >> (age % 8) & 1;
		if (got != (seq[i / 8] >> (i % 8) & 1))
			return 0;
	}
	return 1;
}

static void fk_swj(struct fake *f, const uint8_t *data, uint32_t n)
{
	/* the selection alert, 4 low, the SWD activation code 0x1A */
	static const uint8_t wake[18] = {0x92, 0xF3, 0x09, 0x62, 0x95, 0x2D, 0x85, 0x86, 0xE9,
					 0xAF, 0xDD, 0xE3, 0xA2, 0x0E, 0xBC, 0x19, 0xA0, 0x01};
	static const uint8_t to_dormant[2] = {0xBC, 0xE3};
	for (uint32_t i = 0; i < n; i++) {
		int b = data[i / 8] >> (i % 8) & 1;
		fk_bit(f, b);
		if (f->line == LINE_DORMANT && fk_seen(f, wake, 140))
			f->line = LINE_SWD;   /* awake: a line reset comes next */
		else if (f->line == LINE_RESET && fk_seen(f, to_dormant, 16))
			f->line = LINE_DORMANT;
	}
}

/* A DP or AP access: the ACK (1 OK, 2 WAIT, 4 FAULT, 7 none). */
static uint32_t fk_access(struct fake *f, uint8_t req, uint32_t *v)
{
	int ap = req & 1, rd = req & 2;
	uint32_t a = req & 0xC;
	if (f->line == LINE_DORMANT || !f->selected)
		return 7;
	if (f->line == LINE_RESET) {
		if (ap || !rd || a != 0)
			return 7;   /* the first access after a line reset must read DPIDR */
		f->line = LINE_SWD;
	}
	if (!ap) {
		uint32_t bank = f->select & 0xF;
		if (rd) {
			switch (a) {
			case 0x0: *v = f->dpidr; break;
			case 0x4:
				*v = bank == 0 ? f->ctrl | (f->ctrl & 0x50000000u) << 1 | (f->sticky ? 0x20u : 0)
				   : bank == 2 ? f->targetid : bank == 3 ? f->dlpidr : 0;
				break;
			case 0x8: *v = f->rdbuff; break;
			default: *v = f->rdbuff; break;
			}
		} else if (a == 0x0) {
			if (*v & 0x1E)
				f->sticky = 0;
		} else if (a == 0x4 && bank == 0) {
			f->ctrl = *v & 0x50000000u;
		} else if (a == 0x8) {
			f->select = *v;
		}
		return 1;
	}
	if ((f->ctrl & 0x50000000u) != 0x50000000u) {
		fk_violate(f, "an AP access before the debug power-up");
		return 4;
	}
	if (f->sticky)
		return 4;
	if (f->wait_n) {
		f->wait_n--;
		return 2;
	}
	if (f->fault_n) {
		f->fault_n--;
		f->sticky = 1;
		return 4;
	}
	uint32_t reg, apn;
	if (f->adiv6) {
		uint32_t addr = (f->select & ~0xFu) | a;
		apn = addr & ~0xFFFu;
		reg = (addr & 0xFFF) - 0xD00;
		if ((addr & 0xFFF) < 0xD00)
			reg = 0x1000;
	} else {
		apn = f->select >> 24;
		reg = (f->select & 0xF0) | a;
	}
	if (apn != f->ap) {
		fk_violate(f, "an access to AP 0x%x, not the core's MEM-AP 0x%x", apn, f->ap);
		return 4;
	}
	switch (reg) {
	case 0x00:
		if (rd)
			*v = f->csw;
		else
			f->csw = *v;
		break;
	case 0x04:
		if (rd)
			*v = f->tar;
		else
			f->tar = *v;
		break;
	case 0x0C: {
		unsigned size = 1u << (f->csw & 7);
		if (size > 4)
			return 4;
		uint32_t x = 0, lane = 8 * (f->tar & 3);
		if (!rd)
			x = size == 4 ? *v : (*v >> lane) & (size == 1 ? 0xFFu : 0xFFFFu);
		if (fk_mem(f, size == 4 ? f->tar & ~3u : f->tar, size, !rd, &x) != 0) {
			f->sticky = 1;
			return 4;
		}
		if (rd)
			*v = size == 4 ? x : x << lane;
		if (f->csw & 0x10)
			f->tar = (f->tar & ~0x3FFu) | ((f->tar + size) & 0x3FFu);   /* the 1 KB wrap */
		break;
	}
	case 0xFC:
		if (rd)
			*v = f->apidr;
		break;
	default:
		fk_violate(f, "AP register 0x%x", reg);
		return 4;
	}
	if (rd)
		f->rdbuff = *v;
	return 1;
}

/* ---- the probe ------------------------------------------------------------------------ */

static uint32_t fk_info(struct fake *f, uint8_t id, uint8_t *r)
{
	const char *s = NULL;
	r[0] = 0x00;
	switch (id) {
	case 0x01: s = "Raspberry Pi"; break;
	case 0x02: s = "Debugprobe on Pico (CMSIS-DAP)"; break;
	case 0x03: s = "FAKE0001"; break;
	case 0x04: s = f->version; break;
	case 0x09: s = "v2.0.1"; break;
	case 0xF0: r[1] = 1, r[2] = (uint8_t)f->caps; return 3;
	case 0xFE: r[1] = 1, r[2] = 1; return 3;
	case 0xFF:
		f->info_sized = 1;
		r[1] = 2;
		fk_put16(r + 2, f->packet);
		return 4;
	default: r[1] = 0; return 2;
	}
	r[1] = (uint8_t)(strlen(s) + 1);
	memcpy(r + 2, s, strlen(s) + 1);
	return 2 + r[1];
}

/* One command: the answer's length into r, 0 when there is none (a
 * dropped request, DAP_TransferAbort). */
static uint32_t fk_command(struct fake *f, const uint8_t *q, uint32_t n, uint8_t *r)
{
	f->commands++;
	if (f->drop_at && f->commands == f->drop_at)
		return 0;
	if (n > f->packet && f->info_sized) {
		fk_violate(f, "a request of %u bytes, more than the packet of %u", n, f->packet);
		r[0] = q[0], r[1] = 0xFF;
		return 2;
	}
	r[0] = q[0];
	switch (q[0]) {
	case 0x00:
		return fk_info(f, q[1], r);
	case 0x01: case 0x04: case 0x11: case 0x13:
		r[1] = 0;
		return 2;
	case 0x02:
		r[1] = (f->caps & 1) && (q[1] == 0 || q[1] == 1) ? 1 : 0;
		return 2;
	case 0x03:
		f->sessions++;
		r[1] = 0;
		return 2;
	case 0x07:
		return 0;
	case 0x08:
		f->sticky = 0;
		r[1] = 0;
		return 2;
	case 0x10:
		if ((q[2] & 0x80) && (q[1] & 0x80))
			fk_reset(f);
		r[1] = 0x80;
		return 2;
	case 0x12:
		fk_swj(f, q + 2, q[1] ? q[1] : 256);
		r[1] = 0;
		return 2;
	case 0x1D: {   /* DAP_SWD_Sequence: the TARGETSEL write */
		if (strcmp(f->version, "1.2.0") < 0) {
			r[0] = 0xFF;
			return 1;
		}
		uint32_t at = 2, out = 2, cnt = q[1];
		uint8_t seen[16] = {0};
		uint32_t nbits = 0;
		for (uint32_t k = 0; k < cnt && at < n; k++) {
			uint32_t info = q[at++], bits = (info & 0x3F) ? (info & 0x3F) : 64;
			if (info & 0x80) {
				memset(r + out, 0, (bits + 7) / 8);
				out += (bits + 7) / 8;
				nbits += bits;
				continue;
			}
			for (uint32_t i = 0; i < bits; i++, nbits++)
				if (nbits < 128 && (q[at + i / 8] >> (i % 8) & 1))
					seen[nbits / 8] |= (uint8_t)(1u << (nbits % 8));
			at += (bits + 7) / 8;
		}
		/* request 0x99, 5 cycles not driven, 32 bits and parity */
		if (f->line == LINE_RESET && seen[0] == 0x99 && nbits == 46 && f->multidrop) {
			uint32_t v = 0;
			for (int i = 0; i < 32; i++)
				v |= (uint32_t)(seen[(13 + i) / 8] >> ((13 + i) % 8) & 1) << i;
			f->selected = v == f->targetsel;
		}
		r[1] = 0;
		return out;
	}
	case 0x05: {
		uint32_t cnt = q[2], at = 3, out = 3, done = 0, ack = 1;
		for (; done < cnt && at < n; done++) {
			uint8_t req = q[at++];
			uint32_t v = 0;
			if (req & 0x30)
				fk_violate(f, "a value match");
			if (!(req & 2)) {
				v = fk_get32(q + at);
				at += 4;
			}
			ack = fk_access(f, req, &v);
			if (ack != 1)
				break;
			if (req & 2) {
				fk_put32(r + out, v);
				out += 4;
			}
		}
		r[1] = (uint8_t)done;
		r[2] = (uint8_t)ack;
		return out;
	}
	case 0x06: {
		uint32_t cnt = (uint32_t)(q[2] | q[3] << 8), at = 5, out = 4, done = 0, ack = 1;
		uint8_t req = q[4];
		for (; done < cnt; done++) {
			uint32_t v = 0;
			if (!(req & 2)) {
				v = fk_get32(q + at);
				at += 4;
			}
			ack = fk_access(f, req, &v);
			if (ack != 1)
				break;
			if (req & 2) {
				fk_put32(r + out, v);
				out += 4;
			}
		}
		fk_put16(r + 1, done);
		r[3] = (uint8_t)ack;
		return out;
	}
	default:
		r[0] = 0xFF;
		return 1;
	}
}

#endif
