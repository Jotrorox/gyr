/* STK500v1 against a fake ArduinoISP on a pseudo-terminal (docs/flash.md
 * §3, §8): a child process holds the master side and answers as the
 * sketch does, with a part's memory behind it; the parent flashes through
 * the slave side with stk500_flash(). Four cases: a good flash and
 * verify, a signature that is not the image's part, no sync after three
 * attempts, and a verify that fails at a known address. And the Uno's
 * optiboot 4.4 ("arduino", docs/flash.md §3): 115200 baud only, SET_DEVICE
 * ignored, no chip erase (it erases each page as it writes it), over an
 * old program. */

#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE    /* glibc: B115200, which POSIX does not name */
#define _DARWIN_C_SOURCE   /* macOS: the same */

#include "check.h"
#include "flash.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

enum peer_mode { PEER_GOOD, PEER_328P, PEER_SILENT, PEER_CORRUPT, PEER_OPTIBOOT };

#define CORRUPT_AT 0x0047   /* the byte the corrupting peer flips */

static uint8_t mem[32768];

static int get(int fd, uint8_t *b, size_t n)
{
	size_t got = 0;
	while (got < n) {
		ssize_t k = read(fd, b + got, n - got);
		if (k <= 0)
			return -1;
		got += (size_t)k;
	}
	return 0;
}

static void put(int fd, const uint8_t *b, size_t n)
{
	if (write(fd, b, n) != (ssize_t)n)
		_exit(3);
}

static void ok(int fd)
{
	put(fd, (const uint8_t[]){0x14, 0x10}, 2);
}

/* The sketch's loop: one command, its arguments, CRC_EOP, the answer.
 * Returns after LEAVE_PROGMODE, exits when the line closes early. */
static void peer(int fd, enum peer_mode mode)
{
	uint32_t addr = 0, page = 0;
	int synced = 0, pmode = 0;
	int opti = mode == PEER_OPTIBOOT;
	memset(mem, opti ? 0x00 : 0xFF, sizeof mem);   /* optiboot: an old program there */
	if (opti) {
		page = 128;      /* its own, whatever SET_DEVICE says */
		pmode = 1;       /* it has no programming mode to enter */
	}
	for (;;) {
		uint8_t c, b[300];
		if (get(fd, &c, 1) != 0)
			_exit(0);
		if (mode == PEER_SILENT)
			continue;
		switch (c) {
		case 0x30:  /* GET_SYNC */
			if (get(fd, b, 1) != 0 || b[0] != 0x20)
				_exit(4);
			if (opti) {   /* at another rate it would read garbage: silent */
				struct termios tt;
				if (tcgetattr(fd, &tt) != 0 || cfgetospeed(&tt) != B115200)
					continue;
			}
			synced = 1;
			ok(fd);
			break;
		case 0x42:  /* SET_DEVICE: 20 bytes */
			if (get(fd, b, 21) != 0 || b[20] != 0x20)
				_exit(5);
			if (!opti)
				page = (uint32_t)b[12] << 8 | b[13];
			ok(fd);
			break;
		case 0x50:  /* ENTER_PROGMODE */
			if (get(fd, b, 1) != 0 || !synced || !page)
				_exit(6);
			pmode = 1;
			ok(fd);
			break;
		case 0x75: {  /* READ_SIGN */
			if (get(fd, b, 1) != 0 || !pmode)
				_exit(7);
			uint8_t s85[] = {0x14, 0x1E, 0x93, 0x0B, 0x10}, s328[] = {0x14, 0x1E, 0x95, 0x0F, 0x10};
			put(fd, mode == PEER_328P || opti ? s328 : s85, 5);
			break;
		}
		case 0x56:  /* UNIVERSAL: chip erase */
			if (get(fd, b, 5) != 0 || b[0] != 0xAC || b[1] != 0x80 || opti)
				_exit(8);   /* (optiboot would ignore it; the "arduino" programmer sends none) */
			memset(mem, 0xFF, sizeof mem);
			put(fd, (const uint8_t[]){0x14, 0x00, 0x10}, 3);
			break;
		case 0x55:  /* LOAD_ADDRESS, a word address */
			if (get(fd, b, 3) != 0)
				_exit(9);
			addr = 2 * ((uint32_t)b[0] | (uint32_t)b[1] << 8);
			ok(fd);
			break;
		case 0x64: {  /* PROG_PAGE */
			if (get(fd, b, 3) != 0 || b[2] != 'F' || !pmode)
				_exit(10);
			uint32_t n = (uint32_t)b[0] << 8 | b[1];
			if (n != page || get(fd, b, n + 1) != 0 || b[n] != 0x20 || addr + n > sizeof mem)
				_exit(11);
			for (uint32_t i = 0; i < n; i++)   /* programming only clears bits; optiboot erases first */
				mem[addr + i] = opti ? b[i] : mem[addr + i] & b[i];
			if (mode == PEER_CORRUPT && addr <= CORRUPT_AT && CORRUPT_AT < addr + n)
				mem[CORRUPT_AT] ^= 0x10;
			ok(fd);
			break;
		}
		case 0x74: {  /* READ_PAGE */
			if (get(fd, b, 4) != 0 || b[2] != 'F')
				_exit(12);
			uint32_t n = (uint32_t)b[0] << 8 | b[1];
			b[0] = 0x14;
			memcpy(b + 1, mem + addr, n);
			b[n + 1] = 0x10;
			put(fd, b, n + 2);
			break;
		}
		case 0x51:  /* LEAVE_PROGMODE */
			if (get(fd, b, 1) != 0)
				_exit(13);
			ok(fd);
			return;
		default:
			_exit(14);
		}
	}
}

/* Runs one flash against a fresh peer; returns stk500_flash's result,
 * with its message in err, and the peer's exit status in *status. */
static int run_at(enum peer_mode mode, const char *part, const uint8_t *sig, const uint8_t *img,
		  uint32_t n, char *err, size_t errlen, int *status, uint32_t baud)
{
	int m = posix_openpt(O_RDWR | O_NOCTTY);
	CHECK(m >= 0);
	CHECK(grantpt(m) == 0 && unlockpt(m) == 0);
	char slave[256];
	snprintf(slave, sizeof slave, "%s", ptsname(m));
	/* The master side raw, so the peer sees the bytes as sent. */
	int s0 = open(slave, O_RDWR | O_NOCTTY);
	struct termios t;
	tcgetattr(s0, &t);
	t.c_iflag = 0;
	t.c_oflag = 0;
	t.c_lflag = 0;
	t.c_cflag |= CS8 | CREAD | CLOCAL;
	tcsetattr(s0, TCSANOW, &t);
	fflush(stdout);
	fflush(stderr);
	pid_t pid = fork();
	CHECK(pid >= 0);
	if (pid == 0) {
		close(s0);
		peer(m, mode);
		_exit(0);
	}
	static const struct flash_part parts[] = {
		{"attiny85", {0x1E, 0x93, 0x0B}},
		{"atmega328p", {0x1E, 0x95, 0x0F}},
	};
	int opti = mode == PEER_OPTIBOOT;
	struct stk500_opts o = {
		.port = slave, .part = part, .page = opti ? 128 : 64, .flash_size = opti ? 32768 : 8192,
		.eeprom_size = opti ? 1024 : 512, .settle_ms = 0, .timeout_ms = 300, .parts = parts,
		.nparts = 2, .baud = baud, .chip_erase = !opti,
	};
	memcpy(o.sig, sig, 3);
	int rc = stk500_flash(&o, img, n, err, errlen);
	close(s0);
	close(m);
	/* The peer exits by itself: after LEAVE_PROGMODE, or when the line
	 * closes. A stuck one is killed after two seconds. */
	for (int i = 0; i < 200; i++) {
		if (waitpid(pid, status, WNOHANG) == pid)
			return rc;
		struct timespec ts = {0, 10000000L};
		nanosleep(&ts, NULL);
	}
	kill(pid, SIGTERM);
	waitpid(pid, status, 0);
	return rc;
}

static int run(enum peer_mode mode, const char *part, const uint8_t *sig, const uint8_t *img,
	       uint32_t n, char *err, size_t errlen, int *status)
{
	return run_at(mode, part, sig, img, n, err, errlen, status,
		      mode == PEER_OPTIBOOT ? STK500_ARDUINO_BAUD : 0);
}

static uint8_t image[300];
static const uint8_t sig85[3] = {0x1E, 0x93, 0x0B};

static void test_good(void)
{
	char err[512] = "";
	int st;
	int rc = run(PEER_GOOD, "attiny85", sig85, image, sizeof image, err, sizeof err, &st);
	if (rc != 0)
		fprintf(stderr, "good flash: %s\n", err);
	CHECK(rc == 0);
	CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);   /* left programming mode */
}

static void test_signature(void)
{
	char err[512] = "";
	int st;
	int rc = run(PEER_328P, "attiny85", sig85, image, sizeof image, err, sizeof err, &st);
	CHECK(rc != 0);
	CHECK(strstr(err, "1E 95 0F (atmega328p)") != NULL);
	CHECK(strstr(err, "the attiny85 (1E 93 0B)") != NULL);
	CHECK(strstr(err, "nothing was written") != NULL);
}

static void test_no_sync(void)
{
	char err[512] = "";
	int st;
	int rc = run(PEER_SILENT, "attiny85", sig85, image, sizeof image, err, sizeof err, &st);
	CHECK(rc != 0);
	CHECK(strstr(err, "no sync with the programmer") != NULL);
	CHECK(strstr(err, "after 3 attempts") != NULL);
}

/* The Uno's optiboot: the image over an old program, page by page at
 * 115200 baud, verified; at ArduinoISP's 19200 baud it does not answer. */
static void test_optiboot(void)
{
	static const uint8_t sig328[3] = {0x1E, 0x95, 0x0F};
	char err[512] = "";
	int st;
	int rc = run(PEER_OPTIBOOT, "atmega328p", sig328, image, sizeof image, err, sizeof err, &st);
	if (rc != 0)
		fprintf(stderr, "optiboot flash: %s\n", err);
	CHECK(rc == 0);
	CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
	rc = run_at(PEER_OPTIBOOT, "atmega328p", sig328, image, sizeof image, err, sizeof err, &st,
		    STK500_BAUD);
	CHECK(rc != 0);
	CHECK(strstr(err, "at 19200 baud after 3 attempts") != NULL);
	CHECK(strstr(err, "programmer \"arduino\"") != NULL);
}

static void test_verify(void)
{
	char err[512] = "";
	int st;
	int rc = run(PEER_CORRUPT, "attiny85", sig85, image, sizeof image, err, sizeof err, &st);
	CHECK(rc != 0);
	char want[80];
	snprintf(want, sizeof want, "verify failed at 0x%04x: wrote 0x%02x, read back 0x%02x",
		 CORRUPT_AT, image[CORRUPT_AT], image[CORRUPT_AT] ^ 0x10);
	if (!strstr(err, want))
		fprintf(stderr, "verify: got '%s', want '%s'\n", err, want);
	CHECK(strstr(err, want) != NULL);
}

static void test_bad_page(void)
{
	char err[512] = "";
	struct stk500_opts o = {.port = "/nonexistent", .part = "attiny85", .page = 0,
				.flash_size = 8192};
	CHECK(stk500_flash(&o, image, 10, err, sizeof err) != 0);
	CHECK(strstr(err, "do not fit") != NULL);
	o.page = 64;
	CHECK(stk500_flash(&o, image, 10, err, sizeof err) != 0);
	CHECK(strstr(err, "cannot open the port '/nonexistent'") != NULL);
}

/* The checks before micronucleus gets an image (docs/flash.md §4), and
 * avrdude's command line. */
static void test_micronucleus(void)
{
	char err[300];
	uint8_t img[6100];
	memset(img, 0xFF, sizeof img);
	img[0] = 0x00, img[1] = 0xC0;   /* rjmp .+0 */
	img[4] = 0xFE, img[5] = 0xCF;   /* rjmp 0 */
	CHECK(micronucleus_check(img, 28, 0x1780, err, sizeof err) == 0);
	CHECK(micronucleus_check(img, 6010, 0x1780, err, sizeof err) == 0);
	/* 6011..6012: avrdude's "available", but micronucleus 1.x writes
	 * its OSCCAL at 0x177a (docs/hw.md §2). */
	CHECK(micronucleus_check(img, 6011, 0x1780, err, sizeof err) != 0);
	CHECK(strstr(err, "leaves 6010 for a program") != NULL);
	CHECK(micronucleus_check(img, 28, 4, err, sizeof err) != 0);
	CHECK(micronucleus_check(img, 4, 0x1780, err, sizeof err) != 0);
	CHECK(strstr(err, "PCINT0 vector (word 2) is 0x0000") != NULL);
	img[4] = 0x11, img[5] = 0x24;   /* eor r1, r1: a table that ends at vector 0 */
	CHECK(micronucleus_check(img, 28, 0x1780, err, sizeof err) != 0);
	CHECK(strstr(err, "PCINT0 vector (word 2) is 0x2411") != NULL);
	img[0] = 0x11, img[1] = 0x24;   /* no vector table */
	CHECK(micronucleus_check(img, 28, 0x1780, err, sizeof err) != 0);
	CHECK(strstr(err, "reset vector (word 0) is 0x2411") != NULL);
	const char *argv[16];
	char buf[256];
	micronucleus_argv("avrdude", "attiny85", "blink.hex", buf, sizeof buf, argv);
	static const char *const want[] = {"avrdude", "-c", "micronucleus", "-p", "attiny85", "-V",
					   "-x", "wait=60", "-U", "flash:w:blink.hex:i", NULL};
	for (int i = 0; want[i] || argv[i]; i++)
		CHECK(want[i] && argv[i] && !strcmp(want[i], argv[i]));
	const char *nothing[] = {"/nonexistent/avrdude", NULL};
	CHECK(flash_spawn(nothing, err, sizeof err) != 0);
	const char *fails[] = {"false", NULL};
	CHECK(flash_spawn(fails, err, sizeof err) != 0);
	CHECK(strstr(err, "failed (exit 1)") != NULL);
	const char *works[] = {"true", NULL};
	CHECK(flash_spawn(works, err, sizeof err) == 0);
}

/* A port that is not a terminal is read as it is; a rate termios has no
 * name for is refused on a terminal. */
static void test_port(void)
{
	char err[300];
	int tty;
	int fd = serial_open("/dev/null", 9600, 0, &tty, err, sizeof err);
	CHECK(fd >= 0 && !tty);
	if (fd >= 0)
		close(fd);
	int m = posix_openpt(O_RDWR | O_NOCTTY);
	CHECK(m >= 0 && grantpt(m) == 0 && unlockpt(m) == 0);
	char slave[256];
	snprintf(slave, sizeof slave, "%s", ptsname(m));
	int hold = open(slave, O_RDWR | O_NOCTTY);   /* the line stays up between opens */
	CHECK(serial_open(slave, 12345, 1, &tty, err, sizeof err) < 0);
	CHECK(strstr(err, "12345 baud is not a rate") != NULL);
	fd = serial_open(slave, 115200, 1, &tty, err, sizeof err);
	if (fd < 0)
		fprintf(stderr, "port: %s\n", err);
	CHECK(fd >= 0 && tty);
	uint8_t b;
	if (fd >= 0) {
		CHECK(serial_read(fd, &b, 1, 10) == 0);   /* nothing: a timeout */
		close(fd);
	}
	close(hold);
	close(m);
}

/* test_flash --serve good|328p: the fake ArduinoISP for the whole
 * command (test/flash.sh): makes a pseudo-terminal, prints the path of
 * its slave side, and answers on it until gyr closes the line
 * (or 30 s pass). */
static int serve(const char *how)
{
	int m = posix_openpt(O_RDWR | O_NOCTTY);
	if (m < 0 || grantpt(m) || unlockpt(m))
		return 2;
	char slave[256];
	snprintf(slave, sizeof slave, "%s", ptsname(m));
	int hold = open(slave, O_RDWR | O_NOCTTY);   /* the line stays up until gyr opens it */
	struct termios t;
	if (hold < 0 || tcgetattr(hold, &t))
		return 2;
	t.c_iflag = 0;
	t.c_oflag = 0;
	t.c_lflag = 0;
	t.c_cflag |= CS8 | CREAD | CLOCAL;
	tcsetattr(hold, TCSANOW, &t);
	printf("%s\n", slave);
	fflush(stdout);
	alarm(30);
	peer(m, !strcmp(how, "328p") ? PEER_328P : PEER_GOOD);
	/* Unlike run_at, no parent holds the master open. Closing it now
	 * can discard the final OK before gyr reads it. Drop our spare slave
	 * and wait for gyr's close (EOF or EIO), still under the alarm. */
	close(hold);
	uint8_t extra;
	ssize_t n = read(m, &extra, 1);
	return n == 0 || (n < 0 && errno == EIO) ? 0 : 15;
}

int main(int argc, char **argv)
{
	if (argc == 3 && !strcmp(argv[1], "--serve"))
		return serve(argv[2]);
	for (size_t i = 0; i < sizeof image; i++)
		image[i] = (uint8_t)(i * 7 + 3);
	test_good();
	test_signature();
	test_no_sync();
	test_verify();
	test_optiboot();
	test_bad_page();
	test_micronucleus();
	test_port();
	return CHECK_DONE();
}
