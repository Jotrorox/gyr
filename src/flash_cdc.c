/* The monitor over USB CDC (docs/flash.md §11): which port, the modem
 * lines a CDC ACM device wants, and a port that goes away and comes back
 * (a board re-enumerating after a flash or a reset). */

#if defined(__APPLE__)
#define _DARWIN_C_SOURCE   /* TIOCMBIS */
#else
#define _DEFAULT_SOURCE    /* TIOCMBIS, realpath */
#endif

#include "flash.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

void cdc_lines(int fd)
{
	int bits = TIOCM_DTR | TIOCM_RTS;
	ioctl(fd, TIOCMBIS, &bits);   /* a pseudo-terminal or a FIFO refuses: nothing to do */
}

int cdc_wait(const char *path, int ms)
{
	for (int waited = 0;; waited += 50) {
		if (access(path, F_OK) == 0)
			return 1;
		if (waited >= ms)
			return 0;
		struct timespec ts = {0, 50000000};
		nanosleep(&ts, NULL);
	}
}

/* The USB device above a sysfs directory (the one with idVendor). */
static int usb_of(const char *dir, char *out, size_t n)
{
	char p[PATH_MAX], probe[PATH_MAX + 16];
	if (!realpath(dir, p))
		return 0;
	for (;;) {
		snprintf(probe, sizeof probe, "%s/idVendor", p);
		if (access(probe, F_OK) == 0) {
			snprintf(out, n, "%s", p);
			return 1;
		}
		char *s = strrchr(p, '/');
		if (!s || s == p)
			return 0;
		*s = 0;
	}
}

static int by_name(const void *a, const void *b)
{
	return strcmp((const char *)a, (const char *)b);
}

int cdc_choose(const char *probe_usb, char *port, size_t n, char *why, size_t wn)
{
	const char *dev = getenv("MOTE_DEV"), *sysfs = getenv("MOTE_SYSFS");
	char names[16][64], dir[PATH_MAX], path[PATH_MAX + 80], usb[PATH_MAX];
	int k = 0;
	DIR *dp;
	struct dirent *e;
	dev = dev && *dev ? dev : "/dev";
	sysfs = sysfs && *sysfs ? sysfs : "/sys";
	why[0] = 0;
	if (probe_usb && *probe_usb) {
		/* the probe's own UART bridge: a tty of the same USB device */
		snprintf(dir, sizeof dir, "%s/class/tty", sysfs);
		dp = opendir(dir);
		while (dp && k < 16 && (e = readdir(dp)) != NULL) {
			if (e->d_name[0] == '.' || strlen(e->d_name) >= sizeof names[0])
				continue;
			int pn = snprintf(path, sizeof path, "%s/%s/device", dir, e->d_name);
			if (pn < (int)sizeof path && usb_of(path, usb, sizeof usb) &&
			    !strcmp(usb, probe_usb))
				snprintf(names[k++], sizeof names[0], "%.*s", (int)sizeof names[0] - 1,
					 e->d_name);
		}
		if (dp)
			closedir(dp);
		if (k) {
			qsort(names, (size_t)k, sizeof names[0], by_name);
			snprintf(port, n, "%s/%s", dev, names[0]);
			return 1;
		}
	}
	dp = opendir(dev);
	while (dp && k < 16 && (e = readdir(dp)) != NULL)
		if ((!strncmp(e->d_name, "ttyACM", 6) || !strncmp(e->d_name, "cu.usbmodem", 11)) &&
		    strlen(e->d_name) < sizeof names[0])
			snprintf(names[k++], sizeof names[0], "%.*s", (int)sizeof names[0] - 1,
				 e->d_name);
	if (dp)
		closedir(dp);
	qsort(names, (size_t)k, sizeof names[0], by_name);
	if (k == 1) {
		snprintf(port, n, "%s/%s", dev, names[0]);
		return 1;
	}
	if (k == 0) {
		snprintf(why, wn, "no serial port: give --port PATH or set MOTE_PORT (no USB CDC port, "
			 "%s/ttyACM* or %s/cu.usbmodem*, is there)", dev, dev);
		return 0;
	}
	snprintf(why, wn, "%d USB CDC ports (%s/%s, %s/%s%s): name one with --port PATH or MOTE_PORT", k,
		 dev, names[0], dev, names[1], k > 2 ? ", ..." : "");
	return -1;
}
