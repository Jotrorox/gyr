#ifndef MOTE_FLASH_H
#define MOTE_FLASH_H

/* Programming a part and listening to it: `mote flash` and `--monitor`.
 * The specification is docs/flash.md.
 *
 * flash_stk500.c speaks STK500v1 to an Arduino running the ArduinoISP
 * sketch over a serial port, and holds the serial port helpers the
 * monitor shares; flash.c is the command: the programmers, the checks
 * before writing, the micronucleus path through avrdude, and the
 * monitor. */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* ---- the serial port (flash_stk500.c) ------------------------------------------ */

/* Opens path for reading and writing. A terminal is put in raw mode, 8N1,
 * at baud (one of the rates termios names: 1200 .. 115200), and *tty set;
 * anything else (a FIFO, a regular file) is opened as it is, read-only
 * when write is 0. Returns the descriptor, or -1 with a message in err. */
int serial_open(const char *path, uint32_t baud, int write, int *tty, char *err, size_t errlen);

/* Reads up to n bytes, waiting at most timeout_ms (-1: forever) for the
 * first; returns the count, 0 on a timeout or a signal, -1 at the end of
 * the input or on an error. */
long serial_read(int fd, uint8_t *buf, size_t n, int timeout_ms);

/* ---- STK500v1 (flash_stk500.c) --------------------------------------------------- */

/* A part the programmer may find, to name a signature that is not the
 * image's. */
struct flash_part {
	const char *name;
	uint8_t sig[3];
};

struct stk500_opts {
	const char *port;
	const char *part;             /* the image's part */
	uint8_t sig[3];               /* its signature */
	uint32_t page;                /* bytes in a flash page */
	uint32_t flash_size, eeprom_size;
	int settle_ms;                /* wait after opening (an Arduino resets) */
	uint32_t baud;                /* 0: STK500_BAUD */
	int chip_erase;               /* erase first (ArduinoISP); a bootloader erases page by page */
	int timeout_ms;               /* per answer */
	const struct flash_part *parts;
	uint32_t nparts;
	FILE *log;                    /* progress lines; NULL: quiet */
};

#define STK500_BAUD 19200          /* ArduinoISP */
#define STK500_ARDUINO_BAUD 115200 /* the Uno's optiboot ("arduino") */
#define STK500_SYNCS 3

/* Writes the n bytes of image to flash from address 0, in pages, and
 * verifies them by reading them back (docs/flash.md §3). Returns 0, or
 * -1 with the reason in err. */
int stk500_flash(const struct stk500_opts *o, const uint8_t *image, uint32_t n, char *err,
		 size_t errlen);

/* ---- micronucleus through avrdude (flash.c) --------------------------------------- */

/* The checks before handing an image to a micronucleus 1.x bootloader
 * that starts at boot (docs/flash.md §4, docs/hw.md §2): the image fits
 * below the 6 bytes it keeps there, and words 0 and 2 are rjmps it can
 * move. 0, or -1 with err. */
int micronucleus_check(const uint8_t *image, uint32_t n, uint32_t boot, char *err, size_t errlen);

/* The avrdude command line that writes hex to part through
 * micronucleus, into argv (NULL-terminated; at most 16 entries). */
void micronucleus_argv(const char *avrdude, const char *part, const char *hex, char *buf,
		       size_t buflen, const char **argv);

/* Runs argv (argv[0] found on PATH unless it names a path) and waits:
 * 0 when it exits 0, else -1 with err. */
int flash_spawn(const char *const *argv, char *err, size_t errlen);

/* ---- the monitor (flash.c) ------------------------------------------------------------ */

struct fmt_table;

struct monitor_opts {
	const char *port;
	uint32_t baud;
	uint64_t until_ns;            /* stop after this much time; 0: at the end of the input */
	const char *table_name;       /* for the header line */
	FILE *out;
	int wait_ms;                  /* a terminal that goes: wait this long for it to come back
					 (docs/flash.md §11); 0: do not */
	int wait_first;               /* and for a port that is not there yet */
	int frames;                   /* std.bytes frames, not records (docs/fmt.md §6.1) */
};

/* Reads the port and prints the deferred log (docs/flash.md §6). The
 * time of a line is the host's, from opening the port, for a terminal or
 * a FIFO; for a regular file (a capture) it is the byte's position at the
 * baud: byte k at k × 10 / baud s. Returns 0, or -1 with err. */
int monitor_run(const struct monitor_opts *o, const struct fmt_table *t, char *err, size_t errlen);

/* ---- USB CDC (flash_cdc.c, docs/flash.md §11) ------------------------------------------ */

#define CDC_WAIT_MS 10000          /* for a port to come (back); MOTE_MONITOR_WAIT_MS overrides */

/* The monitor's port when neither --port nor MOTE_PORT names one: a tty of
 * the probe's USB device (probe_usb, its sysfs directory: its UART bridge),
 * else the only ttyACM* or cu.usbmodem* in $MOTE_DEV (/dev). 1 with port,
 * 0 when there is none, -1 when there are several (why says). */
int cdc_choose(const char *probe_usb, char *port, size_t n, char *why, size_t wn);
/* DTR and RTS asserted: a CDC ACM device sends only to a host that is
 * there (pico-sdk's stdio_usb waits for DTR); refused quietly elsewhere. */
void cdc_lines(int fd);
/* Waits up to ms for path to exist: 1 when it does. */
int cdc_wait(const char *path, int ms);

#endif
