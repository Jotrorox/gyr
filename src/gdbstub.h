#ifndef GYR_GDBSTUB_H
#define GYR_GDBSTUB_H

/* A GDB remote serial protocol server on localhost (docs/debug.md §9,
 * §12): gdb or lldb sets breakpoints by file and line, continues, steps
 * and reads the registers and memory of a target behind a backend: the
 * Cortex-M simulator (gyr sim --gdb, gdb_serve) or a CMSIS-DAP probe
 * (gyr debug's probe server, dap_gdb.c). POSIX sockets only. */

#include <stdint.h>
#include <stdio.h>

struct cms;

#define GDB_MAX_BREAKS 64           /* breakpoints at once (the simulator's) */
#define GDB_MAX_PACKET 4096         /* bytes of one packet */

/* Why a resume ended. */
enum { GDB_STOP_TRAP, GDB_STOP_EXIT, GDB_STOP_ERROR };

/* What the server debugs: one core's registers (0..15 and 16, xPSR),
 * memory, breakpoints, and running it. */
struct gdb_backend {
	void *ctx;
	uint32_t (*reg)(void *ctx, int r);
	void (*set_reg)(void *ctx, int r, uint32_t v);
	int (*read)(void *ctx, uint32_t addr, uint8_t *b, uint32_t n);         /* 0, or -1 */
	int (*write)(void *ctx, uint32_t addr, const uint8_t *b, uint32_t n);
	int (*brk)(void *ctx, uint32_t addr, int set);   /* 0; -1 when there is no room */
	/* One instruction (step), or on until a breakpoint, the end of the
	 * program, or poll(pctx) answering 1 (an interrupt, or the debugger
	 * gone), asked now and then: a GDB_STOP_*. */
	int (*resume)(void *ctx, int step, int (*poll)(void *), void *pctx);
	int (*state)(void *ctx);   /* GDB_STOP_TRAP while there is a program to debug */
	void (*detach)(void *ctx); /* the debugger leaves (may be NULL) */
	/* A thread per core (docs/debug.md §9.1; NULL: one, core 0): how many
	 * cores run now (a held one is none), the core reg, set_reg and a step
	 * act on (0-based), and the core whose breakpoint or step ended the last
	 * resume. Stopping stops every core. */
	int (*threads)(void *ctx);
	void (*select)(void *ctx, int core);
	int (*stopper)(void *ctx);
};

/* A socket listening on 127.0.0.1:port (0: a free one); *bound is the
 * port. The descriptor, or -1 after reporting. */
int gdb_listen(int port, int *bound);

/* Closes a socket of gdb_listen's (closesocket on Windows). */
void gdb_close(int fd);

/* Accepts one connection on lfd and serves it until the debugger
 * detaches, kills the program or hangs up, or the program ends. log, when
 * not NULL, gets one line per packet (the tests' transcript). 0, or -1
 * when no debugger connected. */
int gdb_serve_backend(const struct gdb_backend *b, int lfd, FILE *log);

/* The same in front of the simulator, which must be reset (core 0 at its
 * first instruction): software breakpoints by address, memory by peek
 * and poke. */
int gdb_serve(struct cms *s, int lfd, FILE *log);

#endif
