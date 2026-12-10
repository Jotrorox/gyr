/* gyr flash's parts that are not STK500v1 (docs/flash.md): the checks
 * before a micronucleus bootloader gets an image, handing it to avrdude,
 * and the monitor that decodes the deferred log from a serial port. */

#define _XOPEN_SOURCE 700

#include "flash.h"
#include "fmt.h"

#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <spawn.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef _WIN32
extern char **environ;   /* the UCRT's stdlib.h has it */
#endif

/* ---- micronucleus -------------------------------------------------------------------- */

int micronucleus_check(const uint8_t *image, uint32_t n, uint32_t boot, char *err, size_t errlen)
{
	if (boot < 12) {
		snprintf(err, errlen, "[flash] bootloader = 0x%04x leaves no room for a program", boot);
		return -1;
	}
	/* micronucleus 1.x keeps three words below itself (docs/hw.md §2):
	 * the OSCCAL it calibrated at B - 6, the program's reset vector at
	 * B - 4 and its PCINT0 vector at B - 2; avrdude's "available flash"
	 * (B - 4) counts the first as the program's. */
	uint32_t room = boot - 6;
	if (n > room) {
		snprintf(err, errlen, "the image is %u bytes, and micronucleus at 0x%04x leaves %u for a "
			 "program (it keeps its calibration and two vectors in the 6 bytes below it)", n,
			 boot, room);
		return -1;
	}
	for (uint32_t w = 0; w <= 2; w += 2) {
		uint16_t v = n >= 2 * w + 2 ? (uint16_t)(image[2 * w] | image[2 * w + 1] << 8) : 0;
		if ((v & 0xF000) != 0xC000) {
			snprintf(err, errlen, "the image's %s (word %u) is 0x%04x, not the rjmp micronucleus "
				 "moves below itself", w ? "PCINT0 vector" : "reset vector", w, v);
			return -1;
		}
	}
	return 0;
}

void micronucleus_argv(const char *avrdude, const char *part, const char *hex, char *buf,
		       size_t buflen, const char **argv)
{
	int k = 0;
	snprintf(buf, buflen, "flash:w:%s:i", hex);
	argv[k++] = avrdude;
	argv[k++] = "-c";
	argv[k++] = "micronucleus";
	argv[k++] = "-p";
	argv[k++] = part;
	argv[k++] = "-V";           /* micronucleus cannot read flash back */
	argv[k++] = "-x";
	argv[k++] = "wait=60";      /* plug the board in within a minute */
	argv[k++] = "-U";
	argv[k++] = buf;
	argv[k] = NULL;
}

int flash_spawn(const char *const *argv, char *err, size_t errlen)
{
	pid_t pid;
	int rc = posix_spawnp(&pid, argv[0], NULL, NULL, (char *const *)argv, environ);
	if (rc != 0) {
		snprintf(err, errlen, "cannot run %s: %s (install it, or name it with AVRDUDE)", argv[0],
			 strerror(rc));
		return -1;
	}
	int st;
	while (waitpid(pid, &st, 0) < 0) {
		if (errno != EINTR) {
			snprintf(err, errlen, "lost %s: %s", argv[0], strerror(errno));
			return -1;
		}
	}
	if (WIFEXITED(st) && WEXITSTATUS(st) == 0)
		return 0;
	if (WIFEXITED(st))
		snprintf(err, errlen, "%s failed (exit %d)", argv[0], WEXITSTATUS(st));
	else
		snprintf(err, errlen, "%s was stopped by signal %d", argv[0], WTERMSIG(st));
	return -1;
}

/* ---- the monitor ----------------------------------------------------------------------- */

static volatile sig_atomic_t stop_flag;

static void on_signal(int sig)
{
	(void)sig;
	stop_flag = 1;
}

static uint64_t now_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}

int monitor_run(const struct monitor_opts *o, const struct fmt_table *t, char *err, size_t errlen)
{
	int tty;
	FILE *out = o->out;
	if (o->wait_first && o->wait_ms > 0 && access(o->port, F_OK) != 0) {
		/* a board that re-enumerates after a flash (docs/flash.md §11) */
		fprintf(out, "# waiting up to %d.%03d s for %s\n", o->wait_ms / 1000, o->wait_ms % 1000, o->port);
		fflush(out);
		cdc_wait(o->port, o->wait_ms);
	}
	int fd = serial_open(o->port, o->baud, 0, &tty, err, errlen);
	if (fd < 0)
		return -1;
	if (tty)
		cdc_lines(fd);
	int capture = !tty && lseek(fd, 0, SEEK_CUR) >= 0;   /* a regular file */
	fprintf(out, "# monitor %s at %" PRIu32 " baud, %slog table %s; times are %s\n", o->port,
		o->baud, o->frames ? "frames, " : "", o->table_name, capture ? "the bytes' places at the baud (a capture)"
		: "the host's, from opening the port");
	fflush(out);
	struct sigaction sa, old_int, old_term;
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = on_signal;
	sigemptyset(&sa.sa_mask);
	stop_flag = 0;
	sigaction(SIGINT, &sa, &old_int);
	sigaction(SIGTERM, &sa, &old_term);
	struct fmt_decoder d;
	fmt_decoder_init(&d, t, out, "");
	if (o->frames)
		fmt_decoder_frames(&d);
	uint64_t t0 = now_ns(), k = 0, now = 0;
	const char *why = "end of input";
	for (;;) {
		uint8_t buf[256];
		if (stop_flag) {
			why = "interrupted";
			break;
		}
		now = capture ? k * 10000000000ull / o->baud : now_ns() - t0;
		if (o->until_ns && now >= o->until_ns) {
			why = "time is up";
			break;
		}
		long r = serial_read(fd, buf, sizeof buf, 100);
		if (r < 0 && tty && o->wait_ms > 0 && !stop_flag) {
			/* the port went (a hang-up, the device gone): the record
			 * being read is cut short, and the decoder starts again on
			 * the port that comes back (docs/flash.md §11) */
			close(fd);
			fd = -1;
			uint64_t gone = now_ns() - t0, totals[2] = {d.records, d.dropped};
			fmt_decoder_finish(&d, gone);
			fmt_decoder_init(&d, t, out, "");
	if (o->frames)
		fmt_decoder_frames(&d);
			d.records = totals[0], d.dropped = totals[1];
			fprintf(out, "# %s went away at %" PRIu64 ".%06" PRIu64 " s; waiting up to %d.%03d s for "
				"it\n", o->port, gone / 1000000000u, gone / 1000 % 1000000, o->wait_ms / 1000,
				o->wait_ms % 1000);
			fflush(out);
			uint64_t until_back = now_ns() + (uint64_t)o->wait_ms * 1000000u;
			int timed = o->until_ns && t0 + o->until_ns < until_back;
			if (timed)
				until_back = t0 + o->until_ns;
			while (fd < 0 && !stop_flag && now_ns() < until_back) {
				/* the old node lingers a moment: wait for it to go */
				struct timespec ts = {0, 50000000};
				nanosleep(&ts, NULL);
				if (access(o->port, F_OK) == 0 &&
				    (fd = serial_open(o->port, o->baud, 0, &tty, err, errlen)) >= 0) {
					uint8_t probe_byte;
					long pr = serial_read(fd, &probe_byte, 1, 50);
					if (pr < 0) {   /* still the dead one */
						close(fd);
						fd = -1;
					} else if (pr == 1) {
						fmt_decoder_feed(&d, probe_byte, now_ns() - t0);
						k++;
					}
				}
			}
			if (fd < 0) {
				why = stop_flag ? "interrupted" : timed ? "time is up" : "the port went away";
				break;
			}
			cdc_lines(fd);
			uint64_t back = now_ns() - t0;
			fprintf(out, "# %s is back at %" PRIu64 ".%06" PRIu64 " s\n", o->port,
				back / 1000000000u, back / 1000 % 1000000);
			fflush(out);
			continue;
		}
		if (r < 0)
			break;
		for (long i = 0; i < r; i++) {
			uint64_t at = capture ? k * 10000000000ull / o->baud : now_ns() - t0;
			if (o->until_ns && at >= o->until_ns) {
				why = "time is up";
				goto done;
			}
			fmt_decoder_feed(&d, buf[i], at);
			k++;
		}
		fflush(out);
	}
done:
	now = capture ? k * 10000000000ull / o->baud : now_ns() - t0;
	fmt_decoder_finish(&d, now);
	fprintf(out, "# %" PRIu64 " %s%s, %" PRIu64 " byte%s dropped; %s\n", d.records,
		o->frames ? "frame" : "record", d.records == 1 ? "" : "s", d.dropped, d.dropped == 1 ? "" : "s",
		why);
	fflush(out);
	sigaction(SIGINT, &old_int, NULL);
	sigaction(SIGTERM, &old_term, NULL);
	if (fd >= 0)
		close(fd);
	return 0;
}
