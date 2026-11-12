#ifndef MOTE_DAP_H
#define MOTE_DAP_H

/* A CMSIS-DAP v1 debug probe and the Arm debug interface behind it: the
 * specification is docs/flash.md §10. Five layers, each usable by the
 * one above and by the tests:
 *
 *   1. transport: 64-byte (DAP_Info's packet size) HID reports written and
 *      read on a device file, /dev/hidraw* on Linux, found in sysfs by
 *      its USB strings; or a test's function in place of the file;
 *   2. the CMSIS-DAP v1 commands (DAP_Info, DAP_Connect, DAP_SWJ_*,
 *      DAP_SWD_*, DAP_Transfer*, DAP_WriteABORT, ...);
 *   3. ADIv5 / ADIv6: the SWD wake-up and multidrop selection, the DP and
 *      AP registers, the MEM-AP's memory access with its 1 KB TAR wrap,
 *      WAIT and FAULT retried and sticky errors cleared;
 *   4. Cortex-M debug: halting, stepping, the core registers through
 *      DCRSR/DCRDR, reset with vector catch, the FPB's breakpoints;
 *   5. (flash_dap.c) the RP2 parts' flash algorithm through their boot
 *      ROM, the part check and mote flash's programmer cmsis-dap.
 *
 * No part is named here: what a part answers and how it is flashed is its
 * manifest's SWD (docs/manifest.md §16.7). libc and POSIX only. */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define DAP_MAX_PACKET 1024       /* bytes of a report (DAP_Info 0xFF), at most */
#define DAP_TIMEOUT_MS 1000       /* for an answer; MOTE_DAP_TIMEOUT_MS overrides */
#define DAP_RETRIES 3             /* a transfer answered WAIT, FAULT or not at all */
#define DAP_MAX_PROBES 8          /* probes the sysfs scan lists */
#define DAP_SWD_HZ 2000000        /* the SWD clock asked of the probe */
#define DAP_TAR_WRAP 1024         /* the MEM-AP increments TAR within 1 KB only (ADIv5 C2.2.2) */

/* What a failed operation returns: DAP_ERR is final (the reason is in
 * d->err); the others are worth a retry of the whole operation. */
enum { DAP_OK = 0, DAP_ERR = -1, DAP_EWAIT = -2, DAP_EFAULT = -3, DAP_ETIMEOUT = -4 };

/* ---- the part's identity (from its manifest's SWD) ---------------------------------- */

struct dap_target {
	uint32_t dpidr;           /* 0: not checked */
	uint32_t targetsel;       /* multidrop: the TARGETSEL that selects core 0's DP; 0: none */
	uint32_t ap;              /* the MEM-AP: its number (ADIv5) or base address (ADIv6) */
};

/* ---- a probe ---------------------------------------------------------------------------- */

struct dap {
	int fd;                   /* the device file; -1 with xfer */
	int stream;               /* a byte stream (a pty, a FIFO: the tests) rather than reports */
	/* in place of the file: one command's request to its response (the
	 * in-process tests); returns the response's length, 0 for no answer
	 * within timeout_ms, -1 on an error */
	int (*xfer)(void *ctx, const uint8_t *req, uint32_t n, uint8_t *resp, uint32_t cap,
		    int timeout_ms);
	void *ctx;
	uint32_t packet;          /* report size: 64 until DAP_Info says */
	int timeout_ms;
	char vendor[64], product[96], serial[64], fw[32], version[16];
	uint8_t caps;             /* DAP_Info 0xF0: bit 0 SWD */
	uint8_t count;            /* DAP_Info 0xFE: packets the probe buffers */
	/* the debug port as last set, ~0 when not known */
	uint32_t select, csw;
	int adiv6;                /* DPIDR's version is 3: APs by address */
	uint32_t ap;
	uint32_t dpidr, targetid, dlpidr, apidr;
	/* the FPB (dap_fpb_init) */
	uint32_t fpb_n, fpb_rev;
	/* counters for the report and the tests */
	uint32_t commands, waits, faults, timeouts;
	FILE *log;                /* a line per command (MOTE_DAP_TRACE); NULL: quiet */
	char err[400];
};

/* ---- 1. transport ----------------------------------------------------------------------- */

/* Opens path (a hidraw node; a terminal, FIFO or socket is a stream, set
 * raw) and asks the probe what it is (DAP_Info): vendor, product, serial,
 * firmware, protocol version, capabilities, packet count and size. A
 * probe without SWD is refused. 0, or -1 with d->err. */
int dap_open(struct dap *d, const char *path);
/* The same over a test's xfer function. */
int dap_open_xfer(struct dap *d, int (*xfer)(void *, const uint8_t *, uint32_t, uint8_t *, uint32_t, int),
		  void *ctx);
void dap_close(struct dap *d);

/* A probe the sysfs scan found. */
struct dap_found {
	char path[300];           /* the device file: DEV/hidrawN */
	char name[128];           /* HID_NAME: the USB manufacturer and product strings */
	char serial[64];          /* HID_UNIQ */
	char usb[600];            /* the USB device's directory in sysfs ("" when not found) */
	uint32_t vid, pid;
};

/* Scans SYSFS/class/hidraw/ for CMSIS-DAP probes: an interface whose HID
 * name, or the USB device's product or interface string, contains
 * "CMSIS-DAP" (the CMSIS-DAP convention). Up to max into out, device
 * files under dev ("/dev"); the count. note gets a line when a CMSIS-DAP
 * USB device was seen with no HID interface (a v2-only, bulk probe). */
int dap_find(const char *sysfs, const char *dev, struct dap_found *out, int max, char *note,
	     size_t notelen);

/* The probe to use: given (--probe), else $MOTE_PROBE, else the one the
 * scan of $MOTE_SYSFS (default /sys, on Linux) finds. 1 with path (and
 * usb, the USB device's sysfs directory, or ""), 0 when there is none
 * (why says what was looked at), -1 when the choice is ambiguous or
 * impossible (why says so). */
int dap_choose(const char *given, char *path, size_t n, char *usb, size_t un, char *why, size_t wn);

/* ---- 2. commands -------------------------------------------------------------------------- */

/* One command: req (n bytes) out, its answer in resp (the probe's packet
 * size at most). Commands that change nothing when repeated are sent
 * again after a timeout, DAP_Transfer and DAP_TransferBlock are not: they
 * return DAP_ETIMEOUT for the caller to redo the operation. The answer's
 * length, or a DAP_E* code. */
int dap_command(struct dap *d, const uint8_t *req, uint32_t n, uint8_t *resp);

/* DAP_HostStatus: the probe's LEDs (type 0 connected, 1 running). */
int dap_host_status(struct dap *d, int type, int on);
/* DAP_SWJ_Sequence: count bits of data, least significant first. */
int dap_swj_sequence(struct dap *d, uint32_t count, const uint8_t *data);
/* DAP_SWJ_Pins: the pins in select set to out; *in the pins read after. */
int dap_swj_pins(struct dap *d, uint8_t out, uint8_t select, uint32_t wait_us, uint8_t *in);

/* ---- 3. the debug port ----------------------------------------------------------------- */

/* Connects over SWD: DAP_Connect, the clock, the transfer settings, the
 * wake-up (line reset, JTAG-to-SWD, SWD-to-dormant, dormant-to-SWD with
 * its line reset), the multidrop TARGETSEL when t->targetsel, DPIDR (and
 * TARGETID, DLPIDR on DPv2), sticky errors cleared, the debug and system
 * power-up, and the MEM-AP's IDR. 0, or -1 with d->err. */
int dap_connect(struct dap *d, const struct dap_target *t);
/* DAP_Disconnect (and the LEDs off). */
void dap_disconnect(struct dap *d);

/* DP registers: addr is A[3:2] (0, 4, 8, 0xC) with the DP bank in bits
 * 7:4 (0x24 TARGETID, 0x34 DLPIDR). AP registers: reg is the ADIv5 offset
 * (CSW 0x00, TAR 0x04, DRW 0x0C, IDR 0xFC); on ADIv6, 0xD00 is added. */
int dap_dp_read(struct dap *d, uint32_t addr, uint32_t *v);
int dap_dp_write(struct dap *d, uint32_t addr, uint32_t v);
int dap_ap_read(struct dap *d, uint32_t reg, uint32_t *v);
int dap_ap_write(struct dap *d, uint32_t reg, uint32_t v);

/* Memory through the MEM-AP; any address and length (unaligned edges by
 * bytes), retried as a whole on WAIT, FAULT and a lost answer. */
int dap_read32(struct dap *d, uint32_t addr, uint32_t *v);
int dap_write32(struct dap *d, uint32_t addr, uint32_t v);
int dap_read_mem(struct dap *d, uint32_t addr, uint8_t *buf, uint32_t n);
int dap_write_mem(struct dap *d, uint32_t addr, const uint8_t *buf, uint32_t n);

/* ---- 4. Cortex-M debug ----------------------------------------------------------------- */

#define DAP_CPUID 0xE000ED00u
#define DAP_AIRCR 0xE000ED0Cu
#define DAP_DFSR 0xE000ED30u
#define DAP_DHCSR 0xE000EDF0u
#define DAP_DCRSR 0xE000EDF4u
#define DAP_DCRDR 0xE000EDF8u
#define DAP_DEMCR 0xE000EDFCu
#define DAP_FP_CTRL 0xE0002000u
#define DAP_FP_COMP0 0xE0002008u
#define DAP_DHCSR_KEY 0xA05F0000u
#define DAP_C_DEBUGEN 0x1u
#define DAP_C_HALT 0x2u
#define DAP_C_STEP 0x4u
#define DAP_C_MASKINTS 0x8u
#define DAP_S_REGRDY 0x10000u
#define DAP_S_HALT 0x20000u
#define DAP_S_LOCKUP 0x80000u
#define DAP_S_RESET_ST 0x2000000u
#define DAP_DFSR_BKPT 0x2u
#define DAP_VC_CORERESET 0x1u
#define DAP_MAX_FPB 8             /* comparators used */

/* Core registers by DCRSR's REGSEL: 0..12, 13 SP, 14 LR, 15 the PC (the
 * debug return address), 16 xPSR, 17 MSP, 18 PSP, 20 CONTROL/PRIMASK. */
int dap_reg_read(struct dap *d, uint32_t regsel, uint32_t *v);
int dap_reg_write(struct dap *d, uint32_t regsel, uint32_t v);
/* Halts the core (and waits for S_HALT), runs it, steps one instruction
 * (interrupts masked with mask). */
int dap_halt(struct dap *d);
int dap_run(struct dap *d, int mask);
int dap_step(struct dap *d, int mask);
/* DHCSR now (S_HALT, S_LOCKUP, S_RESET_ST, ...). */
int dap_status(struct dap *d, uint32_t *dhcsr);
/* Waits up to ms for S_HALT. 0, or -1 with d->err. */
int dap_wait_halt(struct dap *d, int ms);
/* A system reset through AIRCR.SYSRESETREQ; with halt, the core stops at
 * its reset vector (DEMCR.VC_CORERESET), else it runs. */
int dap_reset(struct dap *d, int halt);
/* The FPB: its comparators and revision read, the unit enabled. */
int dap_fpb_init(struct dap *d);
/* Comparator k breaks at addr (a Thumb instruction's address); 0 clears it. */
int dap_fpb_set(struct dap *d, uint32_t k, uint32_t addr);
/* The whole unit on or off (stepping over a breakpoint). */
int dap_fpb_enable(struct dap *d, int on);

/* ---- 5. flashing an RP2 part through its boot ROM (flash_dap.c) ------------------------ */

#include "manifest.h"

struct uf2_file;
struct opts;

#define DAP_SCRATCH 8192          /* bytes of SRAM at SWD.scratch the flash algorithm uses */
#define DAP_STACK 0x1000          /* its stack's top, from SWD.scratch; a sector's data above */
#define DAP_MAX_PARTS 16          /* manifests read to name a part the probe finds */
#define DAP_CALL_MS 5000          /* for a boot ROM function to come back */

/* A part as a probe sees it: its manifest's SWD, CPUID and flash. */
struct dap_part {
	char name[32];
	struct mf_swd swd;
	uint32_t cpuid, flash_start, flash_size, family;
};

/* The part of manifest m (p->swd.present 0 when it has no SWD). */
void dap_part_of(const struct manifest *m, struct dap_part *p);

struct dap_flash_opts {
	const char *probe;            /* the device file */
	const struct dap_part *part;  /* the image's part */
	const struct dap_part *known; /* std's parts with SWD, to name another */
	uint32_t nknown;
	FILE *log;                    /* progress lines; NULL: quiet */
	/* in place of the device file: the in-process tests' probe */
	int (*xfer)(void *, const uint8_t *, uint32_t, uint8_t *, uint32_t, int);
	void *ctx;
};

/* What a flash did, for the report and the tests. */
struct dap_flash_stats {
	uint32_t sectors, changed, bytes;
};

/* Writes the UF2 file's blocks to flash through the probe (docs/flash.md
 * §10.5): the part checked before anything is written, halted at its
 * reset vector, the boot ROM's functions found and called through a
 * trampoline in SRAM, each sector read first and only those that differ
 * erased and programmed, every sector read back and compared, and the
 * part reset to run. 0, or -1 with err. */
int dap_flash(const struct dap_flash_opts *o, const struct uf2_file *f, struct dap_flash_stats *st,
	      char *err, size_t errlen);

/* The plan of a dry run, printed: nothing is opened. */
void dap_flash_plan(const struct dap_flash_opts *o, const struct uf2_file *f, const char *why, FILE *out);

/* mote flash --programmer cmsis-dap of a UF2 file's n bytes for part (the
 * driver's; docs/flash.md §10.7): the probe chosen, the plan or the flash.
 * 0, or 1 after reporting. */
int flash_dap_run(const struct opts *o, const struct dap_part *part, const uint8_t *uf2, size_t n);
/* std's parts with SWD (their manifests read), at most DAP_MAX_PARTS. */
uint32_t dap_known_parts(const struct opts *o, struct dap_part *parts);

/* mote debug's gdb server (dap_gdb.c, docs/debug.md §12): serves lfd in
 * front of the probe at path, the part found among std's (the first whose
 * SWD identity answers), reset and halted at its reset vector, the FPB on.
 * An exit code. */
int dap_gdb_run(const struct opts *o, const char *path, int lfd, FILE *log);

#endif
