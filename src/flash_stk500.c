/* STK500v1 as an Arduino running the ArduinoISP sketch speaks it, and the
 * serial port under it (docs/flash.md §3, §5). POSIX termios and poll;
 * no retries cleverer than three syncs. */

#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE    /* glibc: B57600 and B115200, which POSIX does not name */
#define _DARWIN_C_SOURCE   /* macOS: the same */

#include "flash.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/select.h>
#include <string.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* ---- the serial port --------------------------------------------------------------- */

static speed_t speed_of(uint32_t baud)
{
	switch (baud) {
	case 1200: return B1200;
	case 2400: return B2400;
	case 4800: return B4800;
	case 9600: return B9600;
	case 19200: return B19200;
	case 38400: return B38400;
#ifdef B57600
	case 57600: return B57600;
#endif
#ifdef B115200
	case 115200: return B115200;
#endif
	default: return (speed_t)0;
	}
}

int serial_open(const char *path, uint32_t baud, int write, int *tty, char *err, size_t errlen)
{
	*tty = 0;
	struct stat st;
	if (stat(path, &st) != 0) {
		snprintf(err, errlen, "cannot open the port '%s': %s", path, strerror(errno));
		return -1;
	}
	int plain = S_ISREG(st.st_mode) || S_ISFIFO(st.st_mode);
	int fd = open(path, (plain && !write ? O_RDONLY : O_RDWR) | O_NOCTTY);
	if (fd < 0) {
		snprintf(err, errlen, "cannot open the port '%s': %s", path, strerror(errno));
		return -1;
	}
	if (plain || !isatty(fd))
		return fd;
	*tty = 1;
	speed_t sp = speed_of(baud);
	struct termios t;
	if (sp == (speed_t)0) {
		snprintf(err, errlen, "%u baud is not a rate the serial port can be set to (1200, "
			 "2400, 4800, 9600, 19200, 38400, 57600, 115200)", baud);
		close(fd);
		return -1;
	}
	if (tcgetattr(fd, &t) != 0) {
		snprintf(err, errlen, "cannot read the settings of '%s': %s", path, strerror(errno));
		close(fd);
		return -1;
	}
	t.c_iflag &= ~(tcflag_t)(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON |
				 IXOFF);
	t.c_oflag &= ~(tcflag_t)OPOST;
	t.c_lflag &= ~(tcflag_t)(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
	t.c_cflag &= ~(tcflag_t)(CSIZE | PARENB | CSTOPB);
	t.c_cflag |= CS8 | CREAD | CLOCAL;
	t.c_cc[VMIN] = 0;
	t.c_cc[VTIME] = 0;
	if (cfsetispeed(&t, sp) != 0 || cfsetospeed(&t, sp) != 0 || tcsetattr(fd, TCSANOW, &t) != 0) {
		snprintf(err, errlen, "cannot set '%s' to %u baud 8N1: %s", path, baud,
			 strerror(errno));
		close(fd);
		return -1;
	}
	tcflush(fd, TCIOFLUSH);
	return fd;
}

long serial_read(int fd, uint8_t *buf, size_t n, int timeout_ms)
{
	/* select, not poll: macOS's poll does not wait on devices. */
	fd_set rd;
	FD_ZERO(&rd);
	FD_SET(fd, &rd);
	struct timeval tv = {timeout_ms / 1000, (timeout_ms % 1000) * 1000};
	int r = select(fd + 1, &rd, NULL, NULL, timeout_ms < 0 ? NULL : &tv);
	if (r < 0)
		return errno == EINTR ? 0 : -1;   /* a signal: the caller looks why */
	if (r == 0)
		return 0;
	ssize_t k = read(fd, buf, n);
	return k > 0 ? (long)k : -1;
}

/* ---- STK500v1 ---------------------------------------------------------------------- */

enum {
	STK_OK = 0x10,
	STK_INSYNC = 0x14,
	CRC_EOP = 0x20,
	STK_GET_SYNC = 0x30,
	STK_SET_DEVICE = 0x42,
	STK_ENTER_PROGMODE = 0x50,
	STK_LEAVE_PROGMODE = 0x51,
	STK_LOAD_ADDRESS = 0x55,
	STK_UNIVERSAL = 0x56,
	STK_PROG_PAGE = 0x64,
	STK_READ_PAGE = 0x74,
	STK_READ_SIGN = 0x75,
};

struct link {
	int fd;
	int timeout_ms;
	char *err;
	size_t errlen;
};

static void sleep_ms(int ms)
{
	struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};
	while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
	}
}

/* Exactly n bytes, or -1 when they do not all come in time (a signal
 * counts as the time running out). */
static int recv_n(struct link *l, uint8_t *buf, size_t n)
{
	size_t got = 0;
	while (got < n) {
		long k = serial_read(l->fd, buf + got, n - got, l->timeout_ms);
		if (k <= 0)
			return -1;
		got += (size_t)k;
	}
	return 0;
}

static int send_all(struct link *l, const uint8_t *buf, size_t n)
{
	size_t done = 0;
	while (done < n) {
		ssize_t k = write(l->fd, buf + done, n - done);
		if (k < 0 && errno == EINTR)
			continue;
		if (k <= 0) {
			snprintf(l->err, l->errlen, "cannot write to the programmer: %s", strerror(errno));
			return -1;
		}
		done += (size_t)k;
	}
	return 0;
}

/* Sends a command (CRC_EOP added) and reads INSYNC, nres bytes into res,
 * OK. what names the command in the error. */
static int command(struct link *l, const uint8_t *cmd, size_t n, uint8_t *res, size_t nres,
		   const char *what)
{
	uint8_t buf[300];
	memcpy(buf, cmd, n);
	buf[n] = CRC_EOP;
	if (send_all(l, buf, n + 1) != 0)
		return -1;
	uint8_t in[300];
	if (recv_n(l, in, nres + 2) != 0) {
		snprintf(l->err, l->errlen, "the programmer did not answer %s", what);
		return -1;
	}
	if (in[0] != STK_INSYNC || in[nres + 1] != STK_OK) {
		snprintf(l->err, l->errlen, "the programmer answered %s with 0x%02x ... 0x%02x, not "
			 "INSYNC ... OK (0x14 ... 0x10)", what, in[0], in[nres + 1]);
		return -1;
	}
	if (nres)
		memcpy(res, in + 1, nres);
	return 0;
}

/* GET_SYNC, at most STK500_SYNCS times. */
static int sync_up(struct link *l, const char *port, uint32_t baud)
{
	static const uint8_t cmd[2] = {STK_GET_SYNC, CRC_EOP};
	for (int i = 0; i < STK500_SYNCS; i++) {
		tcflush(l->fd, TCIFLUSH);
		uint8_t in[2];
		if (send_all(l, cmd, 2) != 0)
			return -1;
		if (recv_n(l, in, 2) == 0 && in[0] == STK_INSYNC && in[1] == STK_OK)
			return 0;
	}
	snprintf(l->err, l->errlen, "no sync with the programmer on %s at %u baud after %d attempts "
		 "(an Arduino running the ArduinoISP sketch talks at %d baud, the Uno's optiboot at %d: "
		 "programmer \"arduino\")", port, baud, STK500_SYNCS, STK500_BAUD, STK500_ARDUINO_BAUD);
	return -1;
}

static void put16(uint8_t *b, uint32_t v)
{
	b[0] = (uint8_t)(v >> 8);
	b[1] = (uint8_t)v;
}

/* SET_DEVICE: ArduinoISP takes the page size from it (and the sizes). */
static int set_device(struct link *l, const struct stk500_opts *o)
{
	uint8_t c[21] = {STK_SET_DEVICE};
	/* devicecode 0 (an AVR: reset active low), revision, progtype,
	 * parmode, polling, selftimed, lockbytes, fusebytes, the poll values. */
	c[4] = 1, c[5] = 1, c[6] = 1, c[7] = 1, c[8] = 3;
	c[9] = c[10] = c[11] = c[12] = 0xFF;
	put16(c + 13, o->page);
	put16(c + 15, o->eeprom_size);
	put16(c + 17, o->flash_size >> 16);
	put16(c + 19, o->flash_size & 0xFFFF);
	return command(l, c, sizeof c, NULL, 0, "SET_DEVICE");
}

static int load_address(struct link *l, uint32_t byte_addr)
{
	uint32_t w = byte_addr / 2;
	uint8_t c[3] = {STK_LOAD_ADDRESS, (uint8_t)w, (uint8_t)(w >> 8)};
	return command(l, c, 3, NULL, 0, "LOAD_ADDRESS");
}

static const char *part_named(const struct stk500_opts *o, const uint8_t *sig)
{
	for (uint32_t i = 0; i < o->nparts; i++)
		if (!memcmp(o->parts[i].sig, sig, 3))
			return o->parts[i].name;
	return NULL;
}

static int program(struct link *l, const struct stk500_opts *o, const uint8_t *image, uint32_t n)
{
	uint8_t sig[3];
	if (set_device(l, o) || command(l, (const uint8_t[]){STK_ENTER_PROGMODE}, 1, NULL, 0,
					  "ENTER_PROGMODE"))
		return -1;
	if (command(l, (const uint8_t[]){STK_READ_SIGN}, 1, sig, 3, "READ_SIGN"))
		return -1;
	if (memcmp(sig, o->sig, 3)) {
		const char *other = part_named(o, sig);
		snprintf(l->err, l->errlen, "the part answers with signature %02X %02X %02X (%s), but "
			 "the image is for the %s (%02X %02X %02X); nothing was written", sig[0], sig[1],
			 sig[2], other ? other : "a part no manifest names", o->part, o->sig[0], o->sig[1],
			 o->sig[2]);
		return -1;
	}
	if (o->log)
		fprintf(o->log, "signature %02X %02X %02X: the %s\n", sig[0], sig[1], sig[2], o->part);
	/* Chip erase (Programming Enable is needed again after it); a
	 * bootloader erases each page as it writes it, and ignores this. */
	uint8_t er[5] = {STK_UNIVERSAL, 0xAC, 0x80, 0x00, 0x00}, ignored;
	if (o->chip_erase) {
		if (command(l, er, 5, &ignored, 1, "the chip erase"))
			return -1;
		sleep_ms(20);
		if (command(l, (const uint8_t[]){STK_ENTER_PROGMODE}, 1, NULL, 0, "ENTER_PROGMODE"))
			return -1;
	}
	uint32_t pages = (n + o->page - 1) / o->page;
	uint8_t c[4 + 256];
	for (uint32_t pg = 0; pg < pages; pg++) {
		uint32_t a = pg * o->page;
		c[0] = STK_PROG_PAGE;
		put16(c + 1, o->page);
		c[3] = 'F';
		for (uint32_t i = 0; i < o->page; i++)
			c[4 + i] = a + i < n ? image[a + i] : 0xFF;
		if (load_address(l, a) || command(l, c, 4 + o->page, NULL, 0, "PROG_PAGE"))
			return -1;
	}
	if (o->log)
		fprintf(o->log, "wrote %u bytes in %u page%s of %u\n", n, pages, pages == 1 ? "" : "s",
			o->page);
	uint8_t back[256];
	for (uint32_t pg = 0; pg < pages; pg++) {
		uint32_t a = pg * o->page;
		uint8_t r[4] = {STK_READ_PAGE, 0, 0, 'F'};
		put16(r + 1, o->page);
		if (load_address(l, a) || command(l, r, 4, back, o->page, "READ_PAGE"))
			return -1;
		for (uint32_t i = 0; i < o->page; i++) {
			uint8_t want = a + i < n ? image[a + i] : 0xFF;
			if (back[i] != want) {
				snprintf(l->err, l->errlen, "verify failed at 0x%04x: wrote 0x%02x, read "
					 "back 0x%02x", a + i, want, back[i]);
				return -1;
			}
		}
	}
	if (o->log)
		fprintf(o->log, "verified %u bytes\n", n);
	return 0;
}

int stk500_flash(const struct stk500_opts *o, const uint8_t *image, uint32_t n, char *err,
		 size_t errlen)
{
	if (!o->page || o->page > 256 || o->page % 2 || n > o->flash_size) {
		snprintf(err, errlen, "%u bytes in pages of %u do not fit the %s's %u bytes of flash", n,
			 o->page, o->part, o->flash_size);
		return -1;
	}
	int tty;
	int fd = serial_open(o->port, o->baud ? o->baud : STK500_BAUD, 1, &tty, err, errlen);
	if (fd < 0)
		return -1;
	struct link l = {fd, o->timeout_ms, err, errlen};
	if (o->settle_ms > 0)
		sleep_ms(o->settle_ms);
	int rc = sync_up(&l, o->port, o->baud ? o->baud : STK500_BAUD);
	if (rc == 0) {
		rc = program(&l, o, image, n);
		/* Leave programming mode in any case, keeping the first error. */
		char keep[1];
		struct link quiet = {fd, o->timeout_ms, keep, sizeof keep};
		int left = command(rc ? &quiet : &l, (const uint8_t[]){STK_LEAVE_PROGMODE}, 1, NULL, 0,
				   "LEAVE_PROGMODE");
		rc = rc ? rc : left;
	}
	close(fd);
	return rc;
}
