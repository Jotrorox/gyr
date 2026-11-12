/* mote debug's gdb server in front of a CMSIS-DAP probe (docs/debug.md
 * §12): the GDB protocol of gdbstub.c over a backend that halts, steps
 * and runs the core through DHCSR, reads and writes its registers through
 * DCRSR/DCRDR and its memory through the MEM-AP, and breaks with the
 * FPB's comparators (flash takes no software breakpoint). */

#define _XOPEN_SOURCE 700

#include "dap.h"

#include "diag.h"
#include "driver.h"
#include "gdbstub.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct dgb {
	struct dap *d;
	uint32_t brk[DAP_MAX_FPB];   /* each comparator's address; 0: free */
	int failed;                  /* a probe error: reported once, the program "ends" */
};

static void oops(struct dgb *g)
{
	if (!g->failed)
		error_plain("gdb: the probe: %s", g->d->err);
	g->failed = 1;
}

static uint32_t dg_reg(void *ctx, int r)
{
	struct dgb *g = ctx;
	uint32_t v = 0;
	if (!g->failed && dap_reg_read(g->d, (uint32_t)r, &v) != 0)
		oops(g);
	return v;
}

static void dg_set_reg(void *ctx, int r, uint32_t v)
{
	struct dgb *g = ctx;
	if (!g->failed && dap_reg_write(g->d, (uint32_t)r, v) != 0)
		oops(g);
}

static int dg_read(void *ctx, uint32_t a, uint8_t *b, uint32_t n)
{
	struct dgb *g = ctx;
	return g->failed || dap_read_mem(g->d, a, b, n) != 0 ? -1 : 0;
}

static int dg_write(void *ctx, uint32_t a, const uint8_t *b, uint32_t n)
{
	struct dgb *g = ctx;
	return g->failed || dap_write_mem(g->d, a, b, n) != 0 ? -1 : 0;
}

static int dg_brk(void *ctx, uint32_t a, int set)
{
	struct dgb *g = ctx;
	uint32_t k = 0, fr = DAP_MAX_FPB;
	for (; k < g->d->fpb_n && g->brk[k] != a; k++)
		if (!g->brk[k] && fr == DAP_MAX_FPB)
			fr = k;
	if (!set && k < g->d->fpb_n) {
		g->brk[k] = 0;
		return dap_fpb_set(g->d, k, 0) != 0 ? -1 : 0;
	}
	if (!set || k < g->d->fpb_n)
		return 0;
	if (fr == DAP_MAX_FPB || !a)
		return -1;   /* every comparator taken */
	g->brk[fr] = a;
	return dap_fpb_set(g->d, fr, a) != 0 ? -1 : 0;
}

static int at_brk(struct dgb *g, uint32_t pc)
{
	for (uint32_t k = 0; k < g->d->fpb_n; k++)
		if (g->brk[k] && g->brk[k] == pc)
			return 1;
	return 0;
}

static int dg_resume(void *ctx, int step, int (*poll)(void *), void *pctx)
{
	struct dgb *g = ctx;
	struct dap *d = g->d;
	uint32_t s = 0, pc = 0;
	if (g->failed)
		return GDB_STOP_ERROR;
	/* one step first with the comparators off: a breakpoint at the pc
	 * would stop it before the instruction (the FPB matches the fetch) */
	if (dap_fpb_enable(d, 0) != 0 || dap_step(d, 1) != 0 || dap_fpb_enable(d, 1) != 0 ||
	    dap_reg_read(d, 15, &pc) != 0) {
		oops(g);
		return GDB_STOP_ERROR;
	}
	if (step || at_brk(g, pc))
		return GDB_STOP_TRAP;
	if (dap_run(d, 0) != 0) {
		oops(g);
		return GDB_STOP_ERROR;
	}
	for (;;) {
		if (dap_status(d, &s) != 0) {
			oops(g);
			return GDB_STOP_ERROR;
		}
		if (s & DAP_S_HALT)
			return GDB_STOP_TRAP;
		if (s & DAP_S_LOCKUP) {
			dap_halt(d);
			return GDB_STOP_ERROR;
		}
		if (poll(pctx)) {
			if (dap_halt(d) != 0)
				oops(g);
			return GDB_STOP_TRAP;
		}
		struct timespec ts = {0, 2000000};
		nanosleep(&ts, NULL);
	}
}

static int dg_state(void *ctx)
{
	struct dgb *g = ctx;
	return g->failed ? GDB_STOP_EXIT : GDB_STOP_TRAP;
}

/* The debugger left: the breakpoints cleared, the core running. */
static void dg_detach(void *ctx)
{
	struct dgb *g = ctx;
	if (g->failed)
		return;
	for (uint32_t k = 0; k < g->d->fpb_n; k++)
		if (g->brk[k])
			dap_fpb_set(g->d, k, 0);
	dap_run(g->d, 0);
}

int dap_gdb_run(const struct opts *o, const char *path, int lfd, FILE *log)
{
	struct dap d;
	struct dap_part known[DAP_MAX_PARTS];
	if (dap_open(&d, path) != 0) {
		error_plain("gdb: %s", d.err);
		return 1;
	}
	uint32_t n = dap_known_parts(o, known), k = 0;
	for (; k < n; k++) {
		struct dap_target t = {known[k].swd.dpidr, known[k].swd.targetsel, known[k].swd.ap};
		if (dap_connect(&d, &t) == 0 && d.dpidr == known[k].swd.dpidr &&
		    (!known[k].swd.targetid || d.targetid == known[k].swd.targetid))
			break;
	}
	int rc = 1;
	if (k == n) {
		error_plain("gdb: the probe at %s finds no part std's manifests describe (%s)", path,
			    d.err[0] ? d.err : "no SWD identity answered");
	} else if (dap_halt(&d) != 0 || dap_reset(&d, 1) != 0 || dap_fpb_init(&d) != 0) {
		error_plain("gdb: %s", d.err);
	} else {
		fprintf(stderr, "gdb: the %s through %s (%s), halted at its reset vector; the FPB has %u "
			"comparators\n", known[k].name, path, d.product, d.fpb_n);
		static struct dgb g;
		memset(&g, 0, sizeof g);
		g.d = &d;
		struct gdb_backend b = {&g, dg_reg, dg_set_reg, dg_read, dg_write, dg_brk, dg_resume,
					dg_state, dg_detach, NULL, NULL, NULL};
		rc = gdb_serve_backend(&b, lfd, log) != 0 || g.failed;
	}
	dap_disconnect(&d);
	dap_close(&d);
	return rc;
}
