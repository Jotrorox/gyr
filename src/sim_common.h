#ifndef GYR_SIM_COMMON_H
#define GYR_SIM_COMMON_H

/* What the two simulators share (docs/sim.md §9, docs/sim_cm.md §9): the
 * text-file readers (lines, tokens, numbers, times, Intel HEX), the .sim
 * script with its events, decoders and expectations, the write hook's
 * .regions table, the pin timeline and its VCD, and the pieces of the
 * report they print alike. Nothing here knows a core: a simulator hands
 * the script a struct simc_host (its clock, its pins, how to read its
 * memory, and the statements only it has), and drives the events, the
 * timeline and the decoders itself.
 *
 * Everything is allocated from the arena the simulator gives; files are
 * read through the source map (diag_load_file), so their errors are
 * diagnostics at a line. */

#include "arena.h"
#include "diag.h"

#include <stdint.h>
#include <stdio.h>

/* Fixed limits; hitting one is an error naming it (docs/sim.md §9.8). */
#define SIM_MAX_EVENTS 16384         /* `at` events in a script (a uart line: one per change) */
#define SIM_MAX_EXPECTS 256          /* `expect` statements */
#define SIM_MAX_PRINTS 64            /* `print` statements */
#define SIM_MAX_UARTS 4              /* `uart` decoders */
#define SIM_MAX_UART_BYTES 1048576   /* bytes one decoder keeps (a ten-minute frame log, docs/drivers.md §9.6) */
#define SIM_MAX_REGIONS 1024         /* regions in a .regions file */
#define SIM_MAX_CHANGES 1000000      /* pin changes in the timeline */
#define SIM_MAX_WS2812 2             /* `ws2812` decoders */
#define SIM_WS2812_FRAMES 64         /* frames a ws2812 decoder keeps the pixels of */
#define SIM_WS2812_PIXELS 256        /* pixels it keeps of a frame */

/* ---- numbers and text ------------------------------------------------------ */

/* floor(a * b / c) with a 128-bit intermediate. The result must fit. */
uint64_t simc_muldiv(uint64_t a, uint64_t b, uint64_t c);

/* One line of a source-map file: [pos, end) of text. */
struct simc_line {
	const char *text;
	uint32_t file, pos, end;
};

span simc_span(const struct simc_line *l, uint32_t a, uint32_t b);
/* The lines of a source-map file, one per call; 0 at the end. */
int simc_next_line(const struct source_file *f, uint32_t file, uint32_t *pos, struct simc_line *l);
/* The next whitespace-separated token [*a, *b), before any '#' when hash
 * is set; a quoted string is one token. Returns 0 at the end. */
int simc_token(struct simc_line *l, int hash, uint32_t *a, uint32_t *b);
int simc_tok_is(const struct simc_line *l, uint32_t a, uint32_t b, const char *w);
/* Decimal or 0x hex; 0, or -1. */
int simc_parse_num(const char *t, uint32_t a, uint32_t b, uint64_t *out);
/* N[.F]unit (ns, us, ms, s, cycles) -> cycles of a clock_hz clock,
 * rounded down; 0, or -1 (docs/sim.md §7). */
int simc_parse_time(uint64_t clock_hz, const char *t, uint32_t a, uint32_t b, uint64_t *out);
int simc_hexval(int c);
/* A quoted string with escapes (\n \r \t \\ \" \xNN) into bytes; returns
 * the length, or -1. */
int simc_unquote(arena *a, const struct simc_line *l, uint32_t a0, uint32_t b, uint8_t **out);
/* cycles at clock_hz as "1.300 ms": the largest of us, ms, s in which it
 * is at least 1, truncated to three decimals. */
void simc_fmt_time(uint64_t clock_hz, uint64_t cycles, char *buf, size_t n);
/* Bytes as a C string literal. */
void simc_put_string(FILE *out, const uint8_t *b, uint32_t n);

/* Intel HEX (record types 00, 01, 02, 04; 03 and 05 ignored; every
 * checksum checked): put() receives each data byte with its address and
 * the record's span, and returns 0, or -1 after reporting it (the rest of
 * that record is skipped). Returns the number of errors reported. */
int simc_read_hex(uint32_t file, int (*put)(void *ctx, uint32_t addr, uint8_t b, span sp), void *ctx);

/* ---- the timeline ------------------------------------------------------------ */

/* Changes of signals (pins, a core's sleep), in time order. */
struct simc_change {
	uint64_t t;
	uint16_t sig;
	uint8_t v;
};

struct simc_timeline {
	arena *a;
	struct simc_change *ch;
	uint32_t n, cap;
	int full;
	/* A VCD or an expectation reads it: when full, an error; otherwise it
	 * stops recording quietly (a long run, docs/sim.md §9.8). */
	int keep;
};

enum { SIMC_LOW = 0, SIMC_HIGH = 1, SIMC_Z = 2 };   /* pin values; a signal's 0/1 too */

void simc_record(struct simc_timeline *tl, uint64_t t, int sig, int v);
/* sig's logic toggles (high is 1, low and z 0): their count, and their
 * times into t[0..max). */
uint64_t simc_toggles(const struct simc_timeline *tl, int sig, uint64_t *t, uint32_t max);
/* sig's value at time t, dflt before its first change. */
int simc_level_at(const struct simc_timeline *tl, int sig, uint64_t t, int dflt);

/* One VCD variable: the timeline's signal, its name, its value at 0
 * before any change. Variables get the identifiers '!' + index. */
struct simc_vcd_sig {
	int sig;
	const char *name;
	int init;
};
/* The VCD of docs/sim.md §9.6: the timescale the largest power of ten
 * dividing the clock period, a $comment naming the device and the
 * factor, the changes of the listed signals, and the end of the run. */
void simc_write_vcd(FILE *out, const char *device, uint64_t clock_hz, const struct simc_vcd_sig *sigs,
		    int nsigs, const struct simc_timeline *tl, uint64_t now);

/* ---- the script ---------------------------------------------------------------- */

enum { SIMC_EV_PIN, SIMC_EV_MEM, SIMC_EV_EXT };

/* A scripted pin level, bytes written into memory, or a statement only
 * one simulator has (its host's at_statement fills ext). */
struct simc_ev {
	uint64_t t;
	uint32_t order;
	uint8_t kind;             /* SIMC_EV_* */
	uint8_t pin, level;
	span sp;
	uint8_t n;                /* mem: n bytes at addr */
	uint32_t addr;
	uint8_t val[16];
	uint8_t ext;              /* ext: the host's kind, and its operands */
	uint8_t dev;
	int32_t x, y;
};

enum {
	SIMC_X_TOGGLES, SIMC_X_TOGGLES_AT, SIMC_X_LEVEL, SIMC_X_UART, SIMC_X_MEM, SIMC_X_CYCLES,
	SIMC_X_STOP, SIMC_X_RESETS, SIMC_X_EXT, SIMC_X_WS2812,
};

struct simc_expect {
	span sp;
	uint8_t kind, pin, level;
	uint8_t ext;              /* SIMC_X_EXT: the host's kind */
	uint64_t n;               /* toggles, cycles, resets, stop; level: the time */
	uint64_t *times;          /* toggles at */
	uint32_t ntimes;
	uint32_t addr;            /* mem; ext: an operand */
	uint8_t *bytes;           /* uart text, mem bytes */
	uint32_t nbytes;
};

/* A uart decoder (docs/sim.md §9.7). */
struct simc_uart {
	uint8_t pin;
	uint8_t level;            /* logic level the decoder last saw */
	uint8_t busy, nbit, shift, full;
	uint32_t baud;
	uint64_t t0;
	uint8_t *bytes;
	uint64_t *times;          /* the start of each byte, when kept (the log's decoder) */
	uint8_t quiet;            /* added for the log, not by the script: not reported */
	uint32_t n, framing;
};

/* A WS2812 decoder (docs/sim.md §9.10): the frames on a pin, and their
 * timing against the datasheet's windows; times in ns. */
struct simc_ws2812 {
	uint8_t pin, level;
	uint8_t lastbit;          /* the last bit's value, for its low's window */
	uint64_t rise, fall;      /* cycles of the last edges; seen: a rise came */
	uint8_t seen;
	uint32_t bits, word;      /* bits of the frame being decoded; the pixel's so far */
	uint32_t frames;          /* frames ended by a latch */
	uint32_t partial;         /* of them, frames whose bits are no whole pixels */
	uint32_t minpx, maxpx;    /* pixels a frame */
	uint32_t *px;             /* the first SIM_WS2812_FRAMES frames' pixels, as sent (GRB) */
	uint16_t *npx;
	uint32_t *cur, *last;     /* the frame being decoded, the last one ended */
	uint16_t nlast;
	uint8_t cut;              /* the run ended inside a frame, or before its latch */
	uint64_t h0[2], h1[2], per[2];   /* least and most highs of a 0 and a 1, bit periods */
	uint64_t latch;           /* the shortest low that ended a frame (0: none yet) */
	uint32_t gaps;            /* lows inside a frame past the data window, short of a latch */
	uint64_t gap_max;
	uint32_t bad;             /* highs and lows outside the datasheet's windows */
	char why[160];            /* the first of them */
};

/* A write-hook region (docs/sim.md §9.3). */
struct simc_region {
	uint32_t pc_lo, pc_hi;    /* byte addresses, [lo, hi) */
	uint32_t lo, hi;          /* data addresses, [lo, hi) */
	const char *name;
	/* A tail region: lo is elem0 + len x esize, with len the len_bytes
	 * little-endian bytes at len_addr when the store happens. */
	uint8_t tail, len_bytes;
	uint32_t len_addr, elem0, esize;
};

struct simc_script;

/* What a simulator tells its script. */
struct simc_host {
	void *ctx;
	const char *name;                 /* the device, for messages */
	uint64_t clock_hz;
	int npins;
	const char *(*pin_name)(void *ctx, int pin);
	int (*pin_logic)(void *ctx, int pin);   /* the level a new decoder starts from */
	/* Memory the script's mem statements reach: mem_ok(addr) for each
	 * byte; without mem_rule the messages say "up to mem_top" (the AVR's
	 * data space), with it they name the rule. */
	uint32_t mem_top;
	const char *mem_rule;
	int (*mem_ok)(void *ctx, uint32_t addr);
	uint8_t (*peek)(void *ctx, uint32_t addr);
	/* For messages: the statements and expectations it takes. */
	const char *statements, *expects;
	/* Its own statements: each returns 1 when the words at [a, b) are one
	 * of its statements (handled, errors reported), 0 when not. at_ext is
	 * the rest of `at TIME:` (the event to fill: kind SIMC_EV_EXT); it
	 * also returns -1 after an error. */
	int (*statement)(void *ctx, struct simc_script *sc, struct simc_line *l, uint32_t a, uint32_t b,
			 span stmt);
	int (*at_ext)(void *ctx, struct simc_script *sc, struct simc_line *l, uint32_t a, uint32_t b,
		      span stmt, struct simc_ev *ev);
	int (*expect_ext)(void *ctx, struct simc_script *sc, struct simc_line *l, uint32_t a, uint32_t b,
			  span stmt);
	/* An SIMC_X_EXT expectation after the run: reports the failure. */
	void (*check_ext)(void *ctx, const struct simc_expect *x);
};

struct simc_script {
	arena *a;
	const struct simc_host *h;
	uint64_t until;           /* the run length; until_set when given */
	int until_set;
	struct simc_ev *ev;
	uint32_t nev, nextev;
	struct simc_expect *ex;
	uint32_t nex;
	int failed;
	struct { uint32_t addr; uint16_t count; } print[SIM_MAX_PRINTS];
	uint32_t nprint;
	struct simc_uart uart[SIM_MAX_UARTS];
	uint32_t nuart;
	struct simc_ws2812 ws[SIM_MAX_WS2812];
	uint32_t nws;
	struct simc_region *regions;
	uint32_t nregions;
	struct simc_timeline tl;
};

void simc_script_init(struct simc_script *sc, arena *a, const struct simc_host *h);
/* Reads a .sim script (docs/sim.md §9.1); returns the errors reported.
 * The events come out sorted by time, then by script order. */
int simc_load_script(struct simc_script *sc, uint32_t file);
/* A new expectation (NULL after reporting SIM_MAX_EXPECTS). */
struct simc_expect *simc_new_expect(struct simc_script *sc, span sp, int kind);
/* Adds a uart decoder on pin (quiet: for the log, not reported). */
struct simc_uart *simc_add_uart(struct simc_script *sc, int pin, uint32_t baud, int quiet);
/* The decoders: an edge of pin's logic level at time t; the end of the run. */
void simc_uart_pin(struct simc_script *sc, int pin, uint64_t t, int level);
void simc_uart_finish(struct simc_script *sc, uint64_t now);
/* The deferred log's decoder (docs/fmt.md §6): sim_log_uart's work. */
int simc_log_uart(struct simc_script *sc, const char *pin, uint32_t baud);
/* For --frames, fall back to the script's sole uart if pin is empty.
 * On success pin and baud describe the decoder actually used. */
int simc_frame_uart(struct simc_script *sc, char *pin, size_t cap, uint32_t *baud);
uint32_t simc_uart_bytes(const struct simc_script *sc, int u, const uint8_t **bytes,
			 const uint64_t **times);

/* The expectations after the run, given the simulator's state; each that
 * fails is an error at its line. stop: 0 until, 1 break, 2 error, 3
 * sleep, 4 bootsel (the Cortex-M simulator's boot ROM stand-in), 5 radio
 * (a radio's registers, which the simulator does not model). Returns
 * the number that failed. */
int simc_check(struct simc_script *sc, uint64_t cycles, uint64_t resets, int stop);
/* The report's uart (and ws2812), mem and expect lines. */
void simc_report_uarts(const struct simc_script *sc, FILE *out);
void simc_report_mems(const struct simc_script *sc, FILE *out);
void simc_report_expect(const struct simc_script *sc, FILE *out);

/* ---- the write hook ------------------------------------------------------------- */

/* Reads a .regions file (docs/sim.md §9.3): PC ranges within [0,
 * code_end), data ranges within [0, data_end). Returns the errors. */
int simc_load_regions(struct simc_script *sc, uint32_t file, uint32_t code_end, uint32_t data_end);
/* A store to addr by the instruction at pc: an error per region it hits
 * (the store still happens); returns how many. */
int simc_check_regions(const struct simc_script *sc, uint32_t pc, uint32_t addr, uint64_t cycles);

#endif
