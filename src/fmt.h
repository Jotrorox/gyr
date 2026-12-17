#ifndef GYR_FMT_H
#define GYR_FMT_H

/* Deferred logging (std.fmt): the log table and its decoder. The
 * specification is docs/fmt.md.
 *
 * The type checker turns each log call `log.info("x = {}", x)` into a
 * record (an ID, then the arguments in wire layout) and adds a site to
 * the program's table: the ID, the level, the format string as written,
 * the argument types and the source location. The driver writes the
 * table beside the image (PROG.fmt, text); `gyr sim` and `gyr flash
 * --monitor` read it back and decode the byte stream with
 * fmt_decoder_feed(), the one decoder both use. */

#include "arena.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* Fixed limits; hitting one is an error naming it. */
#define FMT_MAX_SITES 4096    /* log calls in a program (IDs 1 ..= FMT_MAX_SITES) */
#define FMT_MAX_ARGS 16       /* arguments of one log call */
#define FMT_MAX_TEXT 1024     /* bytes of a format string as written */

/* The argument types a record carries, and their sizes in wire layout. */
enum fmt_kind { FK_U8, FK_U16, FK_U32, FK_U64, FK_I8, FK_I16, FK_I32, FK_I64, FK_BOOL,
		FK_Q8, FK_Q16, FK_Q32,   /* q<I,F> of 8, 16, 32 bits: its raw bits, F in fmt_site.frac */
		FK__COUNT };
extern const char *const fmt_kind_names[FK__COUNT];
uint32_t fmt_kind_size(int kind);

enum fmt_level { FL_TRACE, FL_DEBUG, FL_INFO, FL_WARN, FL_ERROR, FL__COUNT };
extern const char *const fmt_level_names[FL__COUNT];

struct fmt_site {
	uint16_t id;
	uint8_t level;                 /* enum fmt_level */
	uint8_t nargs;
	uint8_t args[FMT_MAX_ARGS];    /* enum fmt_kind */
	uint8_t frac[FMT_MAX_ARGS];    /* FK_Q*: the fraction bits F of q<I,F> */
	const char *text;              /* the format string as written between its quotes */
	const char *loc;               /* "main.gyr:12:5" */
};

struct fmt_table {
	arena *a;                      /* where sites and their text live */
	struct fmt_site *sites;        /* by ID - 1 */
	uint32_t n, cap;
	/* The soft UART the logger sends on (docs/fmt.md §4): its pin's name
	 * ("" when the image does not say) and baud (0: none). */
	char pin[8];
	uint32_t baud;
	const void *sink;              /* the sink's struct declaration, to tell two UARTs at one baud apart */
	uint32_t nuarts;               /* soft UARTs in the image */
	/* The part's console the logger sends on instead of a UART (docs/fmt.md
	 * §5: "usb-serial-jtag", the manifest's CONSOLE); "" when none */
	char console[24];
	/* The part and the clock the image is built for (docs/fmt.md §5):
	 * gyr sim PROG.hex runs at that clock. "" and 0 when not known. */
	char part[32];
	uint64_t clock;
	/* The bootloader the image is built for (docs/fmt.md §5, docs/hw.md):
	 * micronucleus's start address, 0 for none. */
	uint32_t micronucleus;
};

/* Checks a format string as written (escapes still in it): its
 * placeholders are {} and {:x}, {:X}, {:b}; {{ and }} are braces.
 * Returns the number of placeholders, or -1 with a message in err. */
int fmt_scan(const char *text, size_t len, char *err, size_t errlen);

/* The next piece of a format string that passed fmt_scan, from *s on (the
 * buffer formatter's pieces, docs/fmt.md §9): 1 for a run of literal
 * text, copied to out as written but with "{{" and "}}" as one brace
 * (escapes stay escapes; at most cap bytes), its length in *n; 2 for a
 * placeholder, its spec ('d', 'x', 'X', 'b') in *spec; 0 at the end. */
int fmt_piece(const char **s, const char *e, char *out, size_t cap, size_t *n, char *spec);

/* Format specifier parsed for #[format] buffer/sink format calls:
 * {} or {: [[FILL] <|>|^] [+] [0] [WIDTH] [.PREC] [x|X|b|e|E] [?] }. */
struct fmt_spec {
	char kind;     /* 'd', 'x', 'X', 'b', 'e', 'E' */
	uint8_t zero;  /* 1 for zero-padding ('0') */
	uint8_t width; /* minimum width (0 = none, 1..64) */
	int8_t prec;   /* decimal precision (-1 = default, 0..16) */
	uint8_t debug; /* 1 for '?': strings quoted and escaped */
	char align;    /* '<', '>', '^', or 0 for the type's own (numbers right, the rest left) */
	char fill;     /* the byte padding is made of with an alignment (' ' by default) */
	uint8_t plus;  /* 1 for '+': a sign on non-negative numbers too */
};

/* Checks a buffer/sink format string as written: {} and
 * {: [[FILL]<|>|^][+][0][WIDTH][.PREC][x|X|b|e|E][?] };
 * {{ and }} are braces. Returns placeholder count, or -1 with message in err. */
int fmt_scan_buf(const char *text, size_t len, char *err, size_t errlen);

/* The next piece of a format string that passed fmt_scan_buf, from *s on:
 * 1 literal run (length in *n), 2 placeholder (spec in *spec), 0 end. */
int fmt_piece_buf(const char **s, const char *e, char *out, size_t cap, size_t *n,
		  struct fmt_spec *spec);

/* Adds a site with the next ID and returns it, or NULL when the table
 * has FMT_MAX_SITES already. text and loc are copied. */
struct fmt_site *fmt_add(struct fmt_table *t, int level, const char *text, size_t len,
			 const char *loc);

/* A copy of src's sites and uart into dst, allocated in dst->a. */
void fmt_copy(struct fmt_table *dst, const struct fmt_table *src);

/* The table as text (docs/fmt.md §5). */
void fmt_write(const struct fmt_table *t, FILE *out);

/* Reads a table written by fmt_write from source-map file `file`,
 * reporting errors at its lines; returns the number reported. */
int fmt_read(struct fmt_table *t, uint32_t file);

/* The decoder (docs/fmt.md §6): fed the bytes of the stream with the
 * time each arrived (ns), it prints one line per record, "TIME LEVEL
 * text" with the format string filled in, and a line for bytes it had
 * to skip to find the next record. */
#define FMT_FRAME_MAX 256           /* a frame's bytes before the zero, COBS-encoded */
#define FMT_GYR_STATE 2048         /* bytes kept for std.fmt.decode's Decoder (docs/fmt.md §10.3) */
#define FMT_GYR_OUT 16384          /* bytes of text one call of it may write */
struct fmt_decoder {
	const struct fmt_table *t;
	FILE *out;
	const char *prefix;            /* printed before each line ("" for none) */
	uint8_t buf[2 + 8 * FMT_MAX_ARGS];
	uint64_t times[2 + 8 * FMT_MAX_ARGS];   /* when each byte of buf came */
	uint32_t n;                    /* bytes of the record so far */
	uint32_t need;                 /* its length, once the ID is known (0: not yet) */
	const struct fmt_site *site;
	uint64_t skipped;              /* bytes dropped since the last record */
	uint64_t skip_time;
	uint64_t records, dropped;     /* totals */
	/* frames (docs/fmt.md §6.1): the stream is std.bytes frames, not records */
	int frames;
	uint8_t frame[FMT_FRAME_MAX + 1];
	uint32_t fn;                   /* bytes of the frame so far (the first FMT_FRAME_MAX + 1 kept) */
	uint64_t ftime;                /* when its first byte came */
	/* When gyr links the decoder written in Gyr (docs/fmt.md §10.3): its
	 * state, and the table as the bytes it reads (§10.2). Unused otherwise. */
	union {
		uint64_t align;
		unsigned char bytes[FMT_GYR_STATE];
	} gyr;
	const uint8_t *table;
	size_t table_len;
};

/* Frames instead of records (docs/fmt.md §6.1): each run of bytes up to a
 * zero is COBS-decoded and its CRC-8 checked (docs/bytes.md §7); a good
 * frame is one line, "TIME frame N bytes: hh hh …", any other one a "?"
 * line. Call after fmt_decoder_init. */
void fmt_decoder_frames(struct fmt_decoder *d);

void fmt_decoder_init(struct fmt_decoder *d, const struct fmt_table *t, FILE *out,
		      const char *prefix);
void fmt_decoder_feed(struct fmt_decoder *d, uint8_t b, uint64_t t_ns);
/* The end of the stream: a record cut short is reported. */
void fmt_decoder_finish(struct fmt_decoder *d, uint64_t t_ns);

/* Which decoder this gyr links (docs/fmt.md §10.3): "std.fmt.decode
 * (Gyr, built by stage 0 for HOST)" or "src/fmt.c (C)". */
const char *fmt_decoder_impl(void);

/* The table as the bytes std.fmt.decode reads (docs/fmt.md §10.2), in
 * t's arena; an empty table for NULL. *n: their length. */
const uint8_t *fmt_table_bytes(const struct fmt_table *t, size_t *n);

/* The soft UART's bit time (docs/avr.md §6.9): round(hz / baud) cycles,
 * which must be at least the transmitter's 9 and within 2 % of the baud.
 * Returns 0 with *cycles, or -1 with the reason in err. */
int fmt_uart_cycles(uint64_t hz, uint64_t baud, const char *part, uint64_t *cycles, char *err,
		    size_t errlen);

/* "12.345678" (seconds, to the microsecond, rounded down). */
void fmt_time(uint64_t t_ns, char *buf, size_t n);

#endif
