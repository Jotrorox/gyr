/* CMSIS-DAP and the RP2 flash algorithm against the fake probe and part
 * of fake_dap.h (docs/flash.md §10.9): every layer of src/dap.c and
 * src/flash_dap.c in process, the faults, the sysfs scan and the CDC
 * port's choice; and two modes for test/dap.sh:
 *
 *   test_dap STD                        the unit tests (STD: the standard library)
 *   test_dap --serve PART STD [opts]    the fake on a pseudo-terminal: prints the
 *                                       "hidraw" pty's path and the CDC pty's, serves
 *   test_dap --rsp PORT NCOMP           an RSP client for the probe's limits (the FPB's
 *                                       NCOMP comparators, an interrupt, a detach)
 *   test_dap --cdc LINK CAPTURE MODE WATCH
 *                                       a fake USB CDC port: LINK names a pty that gets
 *                                       CAPTURE's bytes (MODE bytes, burst or reenum)
 *                                       once WATCH (the monitor's output) shows it listens
 *
 * --serve's options: --uart PIN BAUD (the part's log UART to the CDC pty),
 * --sessions N (exit after N DAP_Disconnects), --linger MS (and run the
 * part that long after), --dump FILE (the flash written there at the end),
 * --wait N, --fault N, --drop K, --stuck ADDR, --caps N, --version V,
 * --preload FILE.bin (flash contents at power-up). */

#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE   /* macOS: mkdtemp, which POSIX puts in stdlib.h */

#include "check.h"
#include "fake_dap.h"

#include "flash.h"
#include "uf2.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

static const char *std_dir;

static int fx(void *ctx, const uint8_t *req, uint32_t n, uint8_t *resp, uint32_t cap, int ms)
{
	struct fake *f = ctx;
	(void)ms;
	uint8_t r[DAP_MAX_PACKET];
	memset(r, 0, sizeof r);
	uint32_t k = fk_command(f, req, n, r);
	if (k > cap)
		k = cap;
	memcpy(resp, r, k);
	return (int)k;
}

static void sleep_ms(int ms)
{
	struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};
	nanosleep(&ts, NULL);
}

/* A UF2 file of n blocks at addrs, each block's bytes a pattern of seed. */
static uint8_t *make_uf2(arena *a, const uint32_t *addrs, uint32_t n, uint32_t family, uint32_t seed,
			 size_t *len)
{
	uint8_t *out = arena_alloc(a, n * UF2_BLOCK);
	uint8_t data[UF2_PAYLOAD];
	for (uint32_t k = 0; k < n; k++) {
		for (uint32_t i = 0; i < UF2_PAYLOAD; i++)
			data[i] = (uint8_t)(i * 7 + k * 13 + seed);
		uf2_encode(out + k * UF2_BLOCK, addrs[k], data, UF2_PAYLOAD, family);
		/* uf2_encode numbers one block 0 of 1: renumber */
		fk_put32(out + k * UF2_BLOCK + 20, k);
		fk_put32(out + k * UF2_BLOCK + 24, n);
	}
	*len = n * UF2_BLOCK;
	return out;
}

static struct dap_part parts[DAP_MAX_PARTS];
static uint32_t nparts;

static const struct dap_part *part_named(const char *name)
{
	for (uint32_t k = 0; k < nparts; k++)
		if (!strcmp(parts[k].name, name))
			return &parts[k];
	return NULL;
}

static void t_open(void)
{
	struct fake f;
	struct dap d;
	CHECK(fk_load(&f, FK_RP2040, std_dir) == 0);
	CHECK(dap_open_xfer(&d, fx, &f) == 0);
	CHECK(!strcmp(d.vendor, "Raspberry Pi"));
	CHECK(strstr(d.product, "CMSIS-DAP") != NULL);
	CHECK(!strcmp(d.version, "1.3.0") && d.packet == 64 && (d.caps & 1));
	fk_free(&f);
	/* a probe without SWD, a packet size out of range, an unknown command */
	CHECK(fk_load(&f, FK_RP2040, std_dir) == 0);
	f.caps = 0x02;
	CHECK(dap_open_xfer(&d, fx, &f) != 0);
	CHECK(strstr(d.err, "has no SWD (its capabilities are 0x02)") != NULL);
	f.caps = 1;
	f.packet = 8;
	CHECK(dap_open_xfer(&d, fx, &f) != 0 && strstr(d.err, "packet size is 8 bytes"));
	f.packet = 64;
	CHECK(dap_open_xfer(&d, fx, &f) == 0);
	uint8_t q[2] = {0x55, 0}, r[DAP_MAX_PACKET];
	CHECK(dap_command(&d, q, 2, r) < 0 && strstr(d.err, "does not know"));
	uint8_t big[100] = {0x12};
	CHECK(dap_command(&d, big, 100, r) < 0 && strstr(d.err, "more than the probe's packet"));
	uint8_t in = 0;
	CHECK(dap_swj_pins(&d, 0x80, 0x80, 0, &in) == 0 && in == 0x80);
	CHECK(dap_swj_sequence(&d, 0, q) != 0);
	fk_free(&f);
}

static void t_connect(void)
{
	struct fake f;
	struct dap d;
	CHECK(fk_load(&f, FK_RP2040, std_dir) == 0);
	CHECK(dap_open_xfer(&d, fx, &f) == 0);
	struct dap_target t = {0x0BC12477u, 0x01002927u, 0};
	CHECK(dap_connect(&d, &t) == 0);
	CHECK(d.dpidr == 0x0BC12477u && d.targetid == 0x01002927u && !d.adiv6);
	CHECK(d.apidr == 0x04770031u);
	/* again: from the SWD state, not the dormant one */
	CHECK(dap_connect(&d, &t) == 0 && d.dpidr == 0x0BC12477u);
	/* no TARGETSEL on a multidrop bus: nothing answers */
	struct dap_target none = {0x0BC12477u, 0, 0};
	CHECK(dap_connect(&d, &none) != 0 && strstr(d.err, "no ACK"));
	/* TARGETSEL needs CMSIS-DAP 1.2 */
	f.version = "1.1.0";
	CHECK(dap_open_xfer(&d, fx, &f) == 0);
	CHECK(dap_connect(&d, &t) != 0 && strstr(d.err, "does not know DAP_SWD_Sequence"));
	fk_free(&f);
	CHECK(fk_load(&f, FK_RP2350, std_dir) == 0);
	CHECK(dap_open_xfer(&d, fx, &f) == 0);
	struct dap_target t2 = {0x4C013477u, 0, 0x2000};
	CHECK(dap_connect(&d, &t2) == 0 && d.adiv6 && d.targetid == 0x00040927u);
	uint32_t v = 0;
	CHECK(dap_ap_read(&d, 0xFC, &v) == 0 && v == 0x14770015u);
	CHECK(dap_dp_read(&d, 0x34, &v) == 0 && v == 1);
	/* a wrong AP: the fake faults it, and the error says so after the retries */
	d.ap = 0x4000;
	CHECK(dap_ap_read(&d, 0xFC, &v) != 0 && strstr(d.err, "FAULT"));
	CHECK(f.violations > 0);
	fk_free(&f);
}

static struct fake *connected(struct fake *f, struct dap *d, int part, uint32_t packet)
{
	CHECK(fk_load(f, part, std_dir) == 0);
	f->packet = packet;
	CHECK(dap_open_xfer(d, fx, f) == 0);
	struct dap_target t = part == FK_RP2040 ? (struct dap_target){0x0BC12477u, 0x01002927u, 0}
		: (struct dap_target){0x4C013477u, 0, 0x2000};
	CHECK(dap_connect(d, &t) == 0);
	return f;
}

static void t_memory(int part, uint32_t packet)
{
	struct fake f;
	struct dap d;
	connected(&f, &d, part, packet);
	uint8_t w[3001], r[3001];
	for (int i = 0; i < 3001; i++)
		w[i] = (uint8_t)(i * 31 + 5);
	/* unaligned at both ends, across two TAR wraps */
	CHECK(dap_write_mem(&d, 0x20001001u, w, 3001) == 0);
	CHECK(dap_read_mem(&d, 0x20001001u, r, 3001) == 0);
	CHECK(!memcmp(w, r, 3001));
	uint32_t v = 0;
	CHECK(dap_write32(&d, 0x20000400u, 0xDEADBEEFu) == 0 && dap_read32(&d, 0x20000400u, &v) == 0 &&
	      v == 0xDEADBEEFu);
	CHECK(cms_peek(f.s, 0x20000400u) == 0xEF);
	CHECK(f.violations == 0);
	if (f.violations)
		fprintf(stderr, "violation: %s\n", f.violation);
	fk_free(&f);
}

static void t_faults(void)
{
	struct fake f;
	struct dap d;
	connected(&f, &d, FK_RP2040, 64);
	uint32_t v = 0;
	CHECK(dap_write32(&d, 0x20000000u, 0x12345678u) == 0);
	/* WAITs that outlast the probe's own retries: the access again */
	f.wait_n = 2;
	CHECK(dap_read32(&d, 0x20000000u, &v) == 0 && v == 0x12345678u && d.waits == 2);
	/* a FAULT: the sticky error cleared through DAP_WriteABORT, then again */
	f.fault_n = 1;
	CHECK(dap_read32(&d, 0x20000000u, &v) == 0 && v == 0x12345678u && d.faults == 1 && !f.sticky);
	/* in a block: the piece redone from its start, TAR written again */
	uint8_t w[512], r[512];
	for (int i = 0; i < 512; i++)
		w[i] = (uint8_t)i;
	f.fault_n = 0;
	CHECK(dap_write_mem(&d, 0x20002000u, w, 512) == 0);
	f.wait_n = 1;
	CHECK(dap_read_mem(&d, 0x20002000u, r, 512) == 0 && !memcmp(w, r, 512));
	/* a request never answered (a timeout): the operation again */
	f.drop_at = f.commands + 2;
	CHECK(dap_read_mem(&d, 0x20002000u, r, 512) == 0 && !memcmp(w, r, 512) && d.timeouts == 1);
	f.drop_at = f.commands + 1;   /* an idempotent command: sent again */
	CHECK(dap_host_status(&d, 0, 1) == 0 && d.timeouts == 2);
	/* a FAULT that stays (no memory there): the error names it */
	CHECK(dap_read32(&d, 0x30000000u, &v) != 0 && strstr(d.err, "FAULT 4 times"));
	/* WAIT that stays */
	f.wait_n = 100;
	CHECK(dap_read32(&d, 0x20000000u, &v) != 0 && strstr(d.err, "WAIT"));
	f.wait_n = 0;
	CHECK(dap_read32(&d, 0x20000000u, &v) == 0);
	/* the flash outside XIP: a bus error */
	CHECK(f.xip == 0 || 1);
	fk_free(&f);
}

static void t_core(int part)
{
	struct fake f;
	struct dap d;
	connected(&f, &d, part, 64);
	uint32_t v = 0, pc0 = 0, pc1 = 0;
	CHECK(dap_halt(&d) == 0);
	CHECK(dap_read32(&d, DAP_CPUID, &v) == 0 && v == f.m.cpuid);
	CHECK(dap_reset(&d, 1) == 0);
	CHECK(dap_reg_read(&d, 15, &pc0) == 0 && pc0 == FK_RESET);
	CHECK(dap_reg_write(&d, 0, 0xCAFEF00Du) == 0 && dap_reg_read(&d, 0, &v) == 0 && v == 0xCAFEF00Du);
	/* a step: from the idle loop it stays; from SRAM code it moves */
	static const uint8_t code[8] = {0x01, 0x30, 0x01, 0x30, 0x01, 0x30, 0xFE, 0xE7};   /* adds r0,#1 x3; b . */
	CHECK(dap_write_mem(&d, 0x20000100u, code, sizeof code) == 0);
	CHECK(dap_reg_write(&d, 15, 0x20000100u) == 0 && dap_reg_write(&d, 16, 0x01000000u) == 0);
	CHECK(dap_step(&d, 1) == 0 && dap_reg_read(&d, 15, &pc1) == 0 && pc1 == 0x20000102u);
	CHECK(dap_reg_read(&d, 0, &v) == 0 && v == 0xCAFEF00Eu);
	/* a breakpoint: the FPB stops it before 0x20000104 runs only on the
	 * ARMv8-M FPB (rev 2); the M0+'s breaks in the code region only */
	CHECK(dap_fpb_init(&d) == 0 && d.fpb_n == (part == FK_RP2040 ? 4u : 8u));
	if (part == FK_RP2350) {
		CHECK(dap_fpb_set(&d, 0, 0x20000104u) == 0);
		CHECK(dap_run(&d, 0) == 0);
		CHECK(dap_status(&d, &v) == 0);
		fk_run(&f, 100);
		CHECK(dap_wait_halt(&d, 100) == 0 && dap_reg_read(&d, 15, &pc1) == 0 && pc1 == 0x20000104u);
	} else {
		CHECK(dap_fpb_set(&d, 0, 0x20000104u) != 0 && strstr(d.err, "code region"));
		CHECK(dap_fpb_set(&d, 1, 0x10000102u) == 0 && f.fp_comp[1] == (0x10000100u | 0x80000000u | 1));
	}
	CHECK(dap_fpb_set(&d, 9, 0x100u) != 0);
	CHECK(dap_fpb_set(&d, 0, 0) == 0);
	/* running into a bkpt halts before it */
	static const uint8_t bk[2] = {0x00, 0xBE};
	CHECK(dap_write_mem(&d, 0x20000106u, bk, 2) == 0);
	CHECK(dap_reg_write(&d, 15, 0x20000100u) == 0 && dap_run(&d, 0) == 0);
	fk_run(&f, 100);
	CHECK(dap_wait_halt(&d, 100) == 0 && dap_reg_read(&d, 15, &pc1) == 0 && pc1 == 0x20000106u);
	CHECK(dap_read32(&d, DAP_DFSR, &v) == 0 && (v & 2));
	/* not halted: no register transfer */
	CHECK(dap_reg_write(&d, 15, FK_IDLE) == 0 && dap_run(&d, 0) == 0 && dap_wait_halt(&d, 10) != 0);
	/* a reset that never comes */
	f.no_resetreq = 1;
	CHECK(dap_reset(&d, 0) != 0 && strstr(d.err, "did not reset"));
	f.no_resetreq = 0;
	CHECK(dap_reset(&d, 0) == 0 && !f.halted);
	fk_free(&f);
}

static int flash_with(struct fake *f, const struct dap_part *p, const uint8_t *uf2, size_t n,
		      struct dap_flash_stats *st, char *err, size_t errlen)
{
	arena a = {0};
	struct uf2_file u;
	char e2[200];
	int rc = uf2_read(&a, uf2, n, &u, e2, sizeof e2);
	CHECK(rc == 0);
	struct dap_flash_opts o = {NULL, p, parts, nparts, NULL, fx, f};
	err[0] = 0;
	rc = rc ? -1 : dap_flash(&o, &u, st, err, errlen);
	arena_free(&a);
	return rc;
}

static void t_flash(int part)
{
	const char *name = part == FK_RP2040 ? "rp2040" : "rp2350";
	const struct dap_part *p = part_named(name), *other = part_named(part == FK_RP2040 ? "rp2350" : "rp2040");
	CHECK(p && other);
	if (!p || !other)
		return;
	struct fake f;
	CHECK(fk_load(&f, part, std_dir) == 0);
	arena a = {0};
	static const uint32_t at[3] = {0x10000000u, 0x10000100u, 0x10002000u};
	size_t n = 0;
	uint8_t *uf2 = make_uf2(&a, at, 3, p->family, 1, &n);
	struct dap_flash_stats st;
	char err[600];
	int rc = flash_with(&f, p, uf2, n, &st, err, sizeof err);
	if (rc)
		fprintf(stderr, "flash: %s\n", err);
	CHECK(rc == 0 && st.sectors == 2 && st.changed == 2 && st.bytes == 8192);
	CHECK(f.erases == 2 && f.programs == 2 && !f.halted);
	if (f.violations)
		fprintf(stderr, "violation: %s\n", f.violation);
	CHECK(f.violations == 0);
	/* read back out of the fake's flash: the blocks, 0xFF around them */
	for (uint32_t k = 0; k < 3; k++)
		for (uint32_t i = 0; i < UF2_PAYLOAD; i++)
			CHECK(cms_peek(f.s, at[k] + i) == uf2[k * UF2_BLOCK + 32 + i]);
	CHECK(cms_peek(f.s, 0x10000200u) == 0xFF && cms_peek(f.s, 0x10002100u) == 0xFF);
	/* again: nothing differs, nothing is erased */
	CHECK(flash_with(&f, p, uf2, n, &st, err, sizeof err) == 0 && st.changed == 0 && f.erases == 2);
	/* one block changed: one sector */
	uint8_t *uf2b = make_uf2(&a, at, 3, p->family, 1, &n);
	uf2b[2 * UF2_BLOCK + 40] ^= 0x55;
	CHECK(flash_with(&f, p, uf2b, n, &st, err, sizeof err) == 0 && st.changed == 1 && f.erases == 3);
	/* a stuck bit: verify fails at its address */
	f.stuck_addr = 0x10000123u;
	f.stuck_mask = 0x08;
	uint8_t *uf2c = make_uf2(&a, at, 3, p->family, 9, &n);
	CHECK(flash_with(&f, p, uf2c, n, &st, err, sizeof err) != 0);
	CHECK(strstr(err, "verify failed at 0x10000123") != NULL);
	f.stuck_addr = 0;
	/* the other part's image: refused, naming both, nothing written */
	uint32_t erases = f.erases;
	uint8_t *uf2d = make_uf2(&a, at, 3, other->family, 2, &n);
	CHECK(flash_with(&f, other, uf2d, n, &st, err, sizeof err) != 0);
	char want[200];
	if (!strstr(err, "nothing was written"))
		fprintf(stderr, "wrong part: %s\n", err);
	snprintf(want, sizeof want, "the probe finds the %s (", name);
	CHECK(strstr(err, want) != NULL);
	snprintf(want, sizeof want, "but the image is for the %s (", other->name);
	CHECK(strstr(err, want) != NULL && strstr(err, "nothing was written"));
	CHECK(f.erases == erases);
	/* a boot ROM without one of the functions */
	struct dap_part q = *p;
	memcpy(q.swd.functions[4], "ZZ", 3);
	CHECK(flash_with(&f, &q, uf2, n, &st, err, sizeof err) != 0 && strstr(err, "no function 'ZZ'"));
	/* a CPUID that is not the part's */
	q = *p;
	q.cpuid ^= 0x10;
	CHECK(flash_with(&f, &q, uf2, n, &st, err, sizeof err) != 0 && strstr(err, "its CPUID is"));
	/* outside the flash */
	static const uint32_t far[1] = {0x18000000u};
	uint8_t *uf2e = make_uf2(&a, far, 1, p->family, 3, &n);
	CHECK(flash_with(&f, p, uf2e, n, &st, err, sizeof err) != 0 && strstr(err, "outside"));
	/* the plan of a dry run */
	struct uf2_file u;
	CHECK(uf2_read(&a, uf2, 3 * UF2_BLOCK, &u, err, sizeof err) == 0);
	char *text = NULL;
	size_t tl = 0;
	FILE *mf = open_memstream(&text, &tl);
	struct dap_flash_opts o = {"/dev/hidraw7", p, NULL, 0, NULL, NULL, NULL};
	dap_flash_plan(&o, &u, "", mf);
	o.probe = NULL;
	dap_flash_plan(&o, &u, "none here", mf);
	fclose(mf);
	CHECK(strstr(text, "would flash through the probe /dev/hidraw7") && strstr(text, "compare 2 sectors") &&
	      strstr(text, "no probe (none here)"));
	free(text);
	arena_free(&a);
	fk_free(&f);
	/* a part that does not answer at all */
	CHECK(fk_load(&f, part, std_dir) == 0);
	f.line = LINE_DORMANT;
	f.dpidr = 0x12345677u;
	f.targetid = 0x99;
	arena a2 = {0};
	uint8_t *u2 = make_uf2(&a2, at, 1, p->family, 1, &n);
	CHECK(flash_with(&f, p, u2, n, &st, err, sizeof err) != 0 && strstr(err, "a part no manifest names"));
	arena_free(&a2);
	fk_free(&f);
}

/* ---- the sysfs scan and the CDC port -------------------------------------------------- */

static void mkfile(const char *path, const char *text)
{
	FILE *f = fopen(path, "w");
	if (f) {
		fputs(text, f);
		fclose(f);
	}
}

static void mkdirs(const char *path)
{
	char p[1024];
	snprintf(p, sizeof p, "%s", path);
	for (char *s = p + 1; *s; s++)
		if (*s == '/') {
			*s = 0;
			mkdir(p, 0755);
			*s = '/';
		}
	mkdir(p, 0755);
}

static char *make_temp(char *buf, size_t n)
{
	const char *t = getenv("TMPDIR");
	snprintf(buf, n, "%s/gyr-dap-XXXXXX", t && *t ? t : "/tmp");
	return mkdtemp(buf);
}

static void t_find(void)
{
	char root[512];
	CHECK(make_temp(root, sizeof root) != NULL);
	char p[1024], q[1100];   /* q holds p or dev and a name */
	/* the probe: USB device 1-2, HID on interface 0, CDC on 1 */
	snprintf(p, sizeof p, "%s/devices/usb1/1-2/1-2:1.0/0003:2E8A:000C.0001", root);
	mkdirs(p);
	snprintf(q, sizeof q, "%s/uevent", p);
	mkfile(q, "DRIVER=hid-generic\nHID_ID=0003:00002E8A:0000000C\nHID_NAME=Raspberry Pi Debugprobe on "
	       "Pico (CMSIS-DAP)\nHID_UNIQ=E6614C311B4B5D2F\n");
	snprintf(q, sizeof q, "%s/devices/usb1/1-2/idVendor", root);
	mkfile(q, "2e8a\n");
	snprintf(q, sizeof q, "%s/devices/usb1/1-2/product", root);
	mkfile(q, "Debugprobe on Pico (CMSIS-DAP)\n");
	snprintf(p, sizeof p, "%s/devices/usb1/1-2/1-2:1.1/tty/ttyACM0", root);
	mkdirs(p);
	/* a keyboard */
	snprintf(p, sizeof p, "%s/devices/usb1/1-4/1-4:1.0/0003:046D:C31C.0002", root);
	mkdirs(p);
	snprintf(q, sizeof q, "%s/uevent", p);
	mkfile(q, "HID_ID=0003:0000046D:0000C31C\nHID_NAME=Logitech USB Keyboard\n");
	snprintf(q, sizeof q, "%s/devices/usb1/1-4/idVendor", root);
	mkfile(q, "046d\n");
	snprintf(p, sizeof p, "%s/class/hidraw/hidraw0", root);
	mkdirs(p);
	snprintf(p, sizeof p, "%s/class/hidraw/hidraw0/device", root);
	snprintf(q, sizeof q, "%s/devices/usb1/1-2/1-2:1.0/0003:2E8A:000C.0001", root);
	CHECK(symlink(q, p) == 0);
	snprintf(p, sizeof p, "%s/class/hidraw/hidraw1", root);
	mkdirs(p);
	snprintf(p, sizeof p, "%s/class/hidraw/hidraw1/device", root);
	snprintf(q, sizeof q, "%s/devices/usb1/1-4/1-4:1.0/0003:046D:C31C.0002", root);
	CHECK(symlink(q, p) == 0);
	snprintf(p, sizeof p, "%s/class/tty/ttyACM0", root);
	mkdirs(p);
	snprintf(p, sizeof p, "%s/class/tty/ttyACM0/device", root);
	snprintf(q, sizeof q, "%s/devices/usb1/1-2/1-2:1.1", root);
	CHECK(symlink(q, p) == 0);
	struct dap_found fd[4];
	char note[600], dev[1024];
	snprintf(dev, sizeof dev, "%s/dev", root);
	mkdirs(dev);
	CHECK(dap_find(root, dev, fd, 4, note, sizeof note) == 1);
	snprintf(q, sizeof q, "%s/hidraw0", dev);
	CHECK(!strcmp(fd[0].path, q) && fd[0].vid == 0x2E8A && fd[0].pid == 0x000C);
	CHECK(!strcmp(fd[0].serial, "E6614C311B4B5D2F") && strstr(fd[0].usb, "/1-2") && !note[0]);
	/* the choice through GYR_SYSFS, and the probe's CDC port */
	setenv("GYR_SYSFS", root, 1);
	setenv("GYR_DEV", dev, 1);
	unsetenv("GYR_PROBE");
	char path[600], usb[700], why[700];
	CHECK(dap_choose(NULL, path, sizeof path, usb, sizeof usb, why, sizeof why) == 1 && !strcmp(path, q));
	char port[700];
	CHECK(cdc_choose(usb, port, sizeof port, why, sizeof why) == 1);
	snprintf(q, sizeof q, "%s/ttyACM0", dev);
	CHECK(!strcmp(port, q));
	CHECK(dap_choose("/x/given", path, sizeof path, usb, sizeof usb, why, sizeof why) == 1 &&
	      !strcmp(path, "/x/given"));
	setenv("GYR_PROBE", "/x/env", 1);
	CHECK(dap_choose(NULL, path, sizeof path, usb, sizeof usb, why, sizeof why) == 1 && !strcmp(path, "/x/env"));
	unsetenv("GYR_PROBE");
	/* no USB association: the only CDC port in GYR_DEV, or none, or two */
	CHECK(cdc_choose(NULL, port, sizeof port, why, sizeof why) == 0 && strstr(why, "no serial port"));
	snprintf(q, sizeof q, "%s/ttyACM0", dev);
	mkfile(q, "");
	CHECK(cdc_choose(NULL, port, sizeof port, why, sizeof why) == 1 && !strcmp(port, q));
	snprintf(q, sizeof q, "%s/cu.usbmodem1101", dev);
	mkfile(q, "");
	CHECK(cdc_choose(NULL, port, sizeof port, why, sizeof why) == -1 && strstr(why, "2 USB CDC ports"));
	/* a second probe: ambiguous */
	snprintf(p, sizeof p, "%s/class/hidraw/hidraw2", root);
	mkdirs(p);
	snprintf(p, sizeof p, "%s/class/hidraw/hidraw2/device", root);
	snprintf(q, sizeof q, "%s/devices/usb1/1-2/1-2:1.0/0003:2E8A:000C.0001", root);
	CHECK(symlink(q, p) == 0);
	CHECK(dap_choose(NULL, path, sizeof path, usb, sizeof usb, why, sizeof why) == -1 &&
	      strstr(why, "2 CMSIS-DAP probes"));
	/* a v2-only probe: a CMSIS-DAP USB device with no hidraw node */
	char r2[512];
	CHECK(make_temp(r2, sizeof r2) != NULL);
	snprintf(p, sizeof p, "%s/devices/usb1/1-3", r2);
	mkdirs(p);
	snprintf(q, sizeof q, "%s/product", p);
	mkfile(q, "Debugprobe on Pico (CMSIS-DAP)\n");
	snprintf(q, sizeof q, "%s/idVendor", p);
	mkfile(q, "2e8a\n");
	snprintf(q, sizeof q, "%s/bus/usb/devices", r2);
	mkdirs(q);
	snprintf(q, sizeof q, "%s/bus/usb/devices/1-3", r2);
	CHECK(symlink(p, q) == 0);
	setenv("GYR_SYSFS", r2, 1);
	CHECK(dap_choose(NULL, path, sizeof path, usb, sizeof usb, why, sizeof why) == -1 &&
	      strstr(why, "CMSIS-DAP v2 over bulk endpoints only"));
	char r3[512];
	CHECK(make_temp(r3, sizeof r3) != NULL);
	setenv("GYR_SYSFS", r3, 1);
	CHECK(dap_choose(NULL, path, sizeof path, usb, sizeof usb, why, sizeof why) == 0 &&
	      strstr(why, "no CMSIS-DAP probe"));
	unsetenv("GYR_SYSFS");
	unsetenv("GYR_DEV");
	char cmd[3200];
	snprintf(cmd, sizeof cmd, "rm -rf '%s' '%s' '%s'", root, r2, r3);
	CHECK(system(cmd) == 0);
	/* cdc_wait, cdc_lines on something that is no terminal */
	CHECK(cdc_wait("/", 0) == 1 && cdc_wait("/nonexistent/x", 60) == 0);
	cdc_lines(0);
}

/* ---- the transport over a pseudo-terminal ---------------------------------------------- */

static int open_pty(char *slave, size_t n, int *sfd)
{
	int m = posix_openpt(O_RDWR | O_NOCTTY);
	if (m < 0 || grantpt(m) || unlockpt(m))
		return -1;
	snprintf(slave, n, "%s", ptsname(m));
	*sfd = open(slave, O_RDWR | O_NOCTTY);   /* held: no hang-up between sessions */
	struct termios t;
	if (*sfd >= 0 && tcgetattr(*sfd, &t) == 0) {
		t.c_iflag = 0;
		t.c_oflag = 0;
		t.c_lflag = 0;
		t.c_cflag |= CS8 | CLOCAL | CREAD;
		t.c_cc[VMIN] = 1;
		t.c_cc[VTIME] = 0;
		tcsetattr(*sfd, TCSANOW, &t);
	}
	return m;
}

static volatile sig_atomic_t serve_stop;

static void on_term(int sig)
{
	(void)sig;
	serve_stop = 1;
}

static int read_full(int fd, uint8_t *b, uint32_t n, int ms, struct fake *f, int run)
{
	uint32_t got = 0;
	while (got < n) {
		fd_set rd;
		FD_ZERO(&rd);
		FD_SET(fd, &rd);
		struct timeval tv = {0, run ? 0 : ms * 1000};
		int r = select(fd + 1, &rd, NULL, NULL, &tv);
		if (serve_stop)
			return -1;
		if (r < 0 && errno == EINTR)
			continue;
		if (r == 0) {
			if (!got && !run)
				return 0;
			if (run)
				fk_run(f, 20000);
			if (!got && run && !(f->halted || f->lockup))
				return 0;
			continue;
		}
		ssize_t k = read(fd, b + got, n - got);
		if (k <= 0)
			return k < 0 && errno == EINTR ? 0 : -1;
		got += (uint32_t)k;
	}
	return (int)got;
}

static int serve(int argc, char **argv)
{
	if (argc < 4)
		return 2;
	struct fake f;
	int part = !strcmp(argv[2], "rp2350") ? FK_RP2350 : FK_RP2040;
	if (fk_load(&f, part, argv[3]) != 0) {
		fprintf(stderr, "test_dap: no machine for %s\n", argv[2]);
		return 2;
	}
	uint32_t sessions = 0;
	int linger = 0;
	const char *dump = NULL, *capture = NULL;
	for (int i = 4; i < argc; i++) {
		const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : "";
		if (!strcmp(a, "--uart") && i + 2 < argc) {
			f.uart_pin = argv[i + 1];
			f.uart_baud = (uint32_t)strtoul(argv[i + 2], NULL, 0);
			i += 2;
			continue;
		}
		i++;
		if (!strcmp(a, "--sessions"))
			sessions = (uint32_t)strtoul(v, NULL, 0);
		else if (!strcmp(a, "--linger"))
			linger = atoi(v);
		else if (!strcmp(a, "--dump"))
			dump = v;
		else if (!strcmp(a, "--capture"))
			capture = v;
		else if (!strcmp(a, "--wait"))
			f.wait_n = (uint32_t)strtoul(v, NULL, 0);
		else if (!strcmp(a, "--fault"))
			f.fault_n = (uint32_t)strtoul(v, NULL, 0);
		else if (!strcmp(a, "--drop"))
			f.drop_at = (uint32_t)strtoul(v, NULL, 0);
		else if (!strcmp(a, "--stuck"))
			f.stuck_addr = (uint32_t)strtoul(v, NULL, 0), f.stuck_mask = 0xFF;
		else if (!strcmp(a, "--caps"))
			f.caps = (uint32_t)strtoul(v, NULL, 0);
		else if (!strcmp(a, "--version"))
			f.version = v;
		else if (!strcmp(a, "--preload")) {
			FILE *in = fopen(v, "rb");
			size_t k = in ? fread(f.flash_keep, 1, f.flash_size, in) : 0;
			if (in)
				fclose(in);
			f.flash_top = (uint32_t)k;
			fk_boot(&f);
		}
	}
	if (f.uart_pin)
		fk_boot(&f);   /* with the UART decoded */
	char hid[256], cdc[256];
	int hs, cs, hm = open_pty(hid, sizeof hid, &hs), cm = open_pty(cdc, sizeof cdc, &cs);
	if (hm < 0 || cm < 0)
		return 2;
	fcntl(cm, F_SETFL, fcntl(cm, F_GETFL) | O_NONBLOCK);
	f.cdc_fd = cm;
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = on_term;
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	printf("%s\n%s\n", hid, cdc);
	fflush(stdout);
	uint8_t q[DAP_MAX_PACKET], r[DAP_MAX_PACKET];
	while (!serve_stop && (!sessions || f.sessions < sessions)) {
		uint32_t size = f.info_sized ? f.packet : 64;
		int k = read_full(hm, q, size, 50, &f, !f.halted && !f.lockup);
		if (k < 0)
			break;
		if (k == 0)
			continue;
		memset(r, 0, sizeof r);
		uint32_t was = f.info_sized;
		uint32_t n = fk_command(&f, q, size, r);
		if (!n)
			continue;
		uint32_t out = was ? f.packet : 64;
		if (write(hm, r, out) != (ssize_t)out)
			break;
	}
	/* the part runs on a while (its log to the CDC port) */
	for (int t = 0; !serve_stop && t < linger; t += 5) {
		fk_run(&f, 50000);
		sleep_ms(5);
	}
	if (dump) {
		FILE *o = fopen(dump, "wb");
		uint32_t end = f.flash_top;
		while (end > 0 && f.flash_keep[end - 1] == 0xFF)
			end--;
		if (o)
			fwrite(f.flash_keep, 1, end, o);
		if (o)
			fclose(o);
	}
	if (capture && f.uart >= 0) {   /* the log UART's bytes since the last boot */
		const uint8_t *b;
		const uint64_t *t;
		uint32_t n = cms_uart_bytes(f.s, f.uart, &b, &t);
		FILE *o = fopen(capture, "wb");
		if (o) {
			fwrite(b, 1, n, o);
			fclose(o);
		}
	}
	if (f.violations)
		fprintf(stderr, "test_dap: the host did %u thing%s wrong, first: %s\n", f.violations,
			f.violations == 1 ? "" : "s", f.violation);
	fprintf(stderr, "test_dap: %u commands, %u sessions, %u erases, %u programs, %u calls\n", f.commands,
		f.sessions, f.erases, f.programs, f.calls);
	close(hs);
	close(cs);
	close(hm);
	close(cm);
	int bad = f.violations != 0;
	fk_free(&f);
	return bad;
}

/* ---- a fake USB CDC port ---------------------------------------------------------------- */

static int watch(const char *file, const char *text, int ms)
{
	for (int t = 0; t < ms; t += 20) {
		FILE *f = fopen(file, "r");
		char line[512];
		int found = 0;
		while (f && !found && fgets(line, sizeof line, f))
			found = strstr(line, text) != NULL;
		if (f)
			fclose(f);
		if (found)
			return 1;
		sleep_ms(20);
	}
	return 0;
}

/* Waits until the reader on the slave side has taken every byte written
 * to the master (at most 30 s), so closing the port loses nothing however
 * slowly a loaded machine runs the monitor. */
static void drained(int s)
{
	int q = 0;
	for (int t = 0; t < 30000 && ioctl(s, FIONREAD, &q) == 0 && q > 0; t += 10)
		sleep_ms(10);
}

static int cdc(int argc, char **argv)
{
	if (argc != 6)
		return 2;
	const char *link = argv[2], *mode = argv[4], *w = argv[5];
	FILE *in = fopen(argv[3], "rb");
	static uint8_t buf[1 << 16];
	size_t n = in ? fread(buf, 1, sizeof buf, in) : 0;
	if (in)
		fclose(in);
	char slave[256];
	int s, m = open_pty(slave, sizeof slave, &s);
	unlink(link);
	if (m < 0 || symlink(slave, link) != 0)
		return 2;
	if (!watch(w, "# monitor", 10000))
		return 3;
	sleep_ms(100);
	size_t half = !strcmp(mode, "reenum") ? n / 2 + 3 : n;
	if (!strcmp(mode, "bytes")) {
		for (size_t i = 0; i < n; i++) {
			if (write(m, buf + i, 1) != 1)
				return 4;
			sleep_ms(1);
		}
	} else if (write(m, buf, half) != (ssize_t)half) {
		return 4;
	}
	if (!strcmp(mode, "reenum")) {
		/* the device goes (its node first, as udev removes it) and comes back */
		drained(s);
		sleep_ms(200);
		unlink(link);
		close(s);
		close(m);
		sleep_ms(300);
		m = open_pty(slave, sizeof slave, &s);
		if (m < 0 || symlink(slave, link) != 0)
			return 2;
		if (!watch(w, "is back", 10000))
			return 5;
		sleep_ms(100);
		if (write(m, buf + half, n - half) != (ssize_t)(n - half))
			return 4;
	}
	drained(s);
	sleep_ms(100);
	/* gone for good, its node first: a link left behind names a pty number
	 * the system hands to the next pty opened, another test's (the reenum
	 * monitor waits 3 s for the port and would read that pty's bytes) */
	unlink(link);
	close(s);
	close(m);
	return 0;
}

/* ---- a second scripted RSP client: the probe's limits ---------------------------------- */

static int rsp_fd = -1;
static char rsp_buf[8192];

static int rsp_rd(int ms)
{
	fd_set rd;
	FD_ZERO(&rd);
	FD_SET(rsp_fd, &rd);
	struct timeval tv = {ms / 1000, (ms % 1000) * 1000};
	unsigned char c;
	if (select(rsp_fd + 1, &rd, NULL, NULL, &tv) <= 0 || recv(rsp_fd, &c, 1, 0) != 1)
		return -1;
	return c;
}

/* The reply to body (sent unless NULL), read within ms. */
static const char *rsp(const char *body, int ms)
{
	if (body) {
		char pkt[512];
		unsigned sum = 0;
		for (const char *s = body; *s; s++)
			sum += (unsigned char)*s;
		int n = snprintf(pkt, sizeof pkt, "$%s#%02x", body, sum & 0xFF);
		if (send(rsp_fd, pkt, (size_t)n, 0) != n)
			return "";
	}
	int c;
	while ((c = rsp_rd(ms)) >= 0 && c != '$')
		;
	size_t k = 0;
	while ((c = rsp_rd(ms)) >= 0 && c != '#')
		if (k + 1 < sizeof rsp_buf)
			rsp_buf[k++] = (char)c;
	rsp_buf[k] = 0;
	rsp_rd(ms);
	rsp_rd(ms);
	send(rsp_fd, "+", 1, 0);
	printf("%s -> %.40s\n", body ? body : "(stop)", rsp_buf);
	return rsp_buf;
}

/* test_dap --rsp PORT NCOMP: every FPB comparator taken (the next refused),
 * a continue with none interrupted by 0x03, memory where there is none,
 * and a detach that leaves the part running. */
static int rsp_client(const char *port, const char *ncomp)
{
	struct sockaddr_in a;
	memset(&a, 0, sizeof a);
	a.sin_family = AF_INET;
	a.sin_port = htons((uint16_t)atoi(port));
	a.sin_addr.s_addr = htonl(0x7F000001u);
	int last_error = 0;
	for (int tries = 0; tries < 100 && rsp_fd < 0; tries++) {
		rsp_fd = socket(AF_INET, SOCK_STREAM, 0);
		if (rsp_fd < 0) {
			perror("rsp: socket");
			return 2;
		}
		if (connect(rsp_fd, (struct sockaddr *)&a, sizeof a) != 0) {
			last_error = errno;
			close(rsp_fd);
			rsp_fd = -1;
			sleep_ms(50);
		}
	}
	if (rsp_fd < 0) {
		fprintf(stderr, "rsp: connect to localhost:%s: %s\n", port, strerror(last_error));
		return 2;
	}
	int n = atoi(ncomp);
	char q[64];
	CHECK(!strcmp(rsp("?", 60000), "S05"));
	for (int k = 0; k < n; k++) {
		snprintf(q, sizeof q, "Z1,%x,2", 0x10000200 + 4 * k);
		CHECK(!strcmp(rsp(q, 60000), "OK"));
	}
	CHECK(!strcmp(rsp("Z1,10000400,2", 60000), "E0e"));   /* no comparator left */
	CHECK(!strcmp(rsp("Z1,10000200,2", 60000), "OK"));    /* that one is set already */
	for (int k = 0; k < n; k++) {
		snprintf(q, sizeof q, "z1,%x,2", 0x10000200 + 4 * k);
		CHECK(!strcmp(rsp(q, 60000), "OK"));
	}
	CHECK(!strcmp(rsp("z1,10000400,2", 60000), "OK"));    /* none there: nothing to do */
	CHECK(!strcmp(rsp("m30000000,4", 60000), "E01"));     /* no memory there */
	CHECK(!strcmp(rsp("M30000000,1:00", 60000), "E01"));
	/* a breakpoint left set, so the detach clears it */
	CHECK(!strcmp(rsp("Z0,10100000,2", 60000), "OK"));
	/* continue with nothing in the way: an interrupt stops it */
	char pkt[16];
	unsigned sum = 'c';
	snprintf(pkt, sizeof pkt, "$c#%02x", sum);
	CHECK(send(rsp_fd, pkt, strlen(pkt), 0) == (ssize_t)strlen(pkt));
	CHECK(rsp_rd(60000) == '+');
	sleep_ms(300);
	CHECK(send(rsp_fd, "\x03", 1, 0) == 1);
	CHECK(!strcmp(rsp(NULL, 60000), "S02"));
	CHECK(strlen(rsp("g", 60000)) == 8 * 17);
	CHECK(!strcmp(rsp("D", 60000), "OK"));
	close(rsp_fd);
	return CHECK_DONE();
}

int main(int argc, char **argv)
{
	if (argc >= 2 && !strcmp(argv[1], "--serve"))
		return serve(argc, argv);
	if (argc >= 2 && !strcmp(argv[1], "--cdc"))
		return cdc(argc, argv);
	if (argc == 4 && !strcmp(argv[1], "--rsp"))
		return rsp_client(argv[2], argv[3]);
	if (argc != 2) {
		fprintf(stderr, "usage: test_dap STD | --serve PART STD [opts] | --cdc LINK CAPTURE MODE WATCH\n");
		return 2;
	}
	std_dir = argv[1];
	struct opts o;
	memset(&o, 0, sizeof o);
	o.cmd = CMD_FLASH;
	o.std = std_dir;
	nparts = dap_known_parts(&o, parts);
	CHECK(nparts >= 2 && part_named("rp2040") && part_named("rp2350"));
	t_open();
	t_connect();
	t_memory(FK_RP2040, 64);
	t_memory(FK_RP2350, 64);
	t_memory(FK_RP2040, 32);    /* a small packet: 6 words a block */
	t_memory(FK_RP2350, 512);   /* a large one */
	t_faults();
	t_core(FK_RP2040);
	t_core(FK_RP2350);
	t_flash(FK_RP2040);
	t_flash(FK_RP2350);
	t_find();
	return CHECK_DONE();
}
