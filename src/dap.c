/* A CMSIS-DAP v1 probe over SWD (docs/flash.md §10): the transport (HID
 * reports on a device file, the sysfs scan), the commands, the debug port
 * (ADIv5 and ADIv6), memory through the MEM-AP, and Cortex-M debug. */

#define _XOPEN_SOURCE 700  /* POSIX: select, realpath, opendir */

#include "dap.h"

#include "diag.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* CMSIS-DAP command IDs */
enum {
	ID_INFO = 0x00, ID_HOST_STATUS = 0x01, ID_CONNECT = 0x02, ID_DISCONNECT = 0x03,
	ID_TRANSFER_CONFIGURE = 0x04, ID_TRANSFER = 0x05, ID_TRANSFER_BLOCK = 0x06,
	ID_TRANSFER_ABORT = 0x07, ID_WRITE_ABORT = 0x08, ID_SWJ_PINS = 0x10, ID_SWJ_CLOCK = 0x11,
	ID_SWJ_SEQUENCE = 0x12, ID_SWD_CONFIGURE = 0x13, ID_SWD_SEQUENCE = 0x1D,
};

/* A transfer request byte: APnDP, RnW, A[3:2] */
#define REQ_AP 0x01u
#define REQ_R 0x02u
#define ACK_OK 1u
#define ACK_WAIT 2u
#define ACK_FAULT 4u

/* DP registers (A[3:2] and the bank in bits 7:4) */
#define DP_DPIDR 0x0u
#define DP_ABORT 0x0u
#define DP_CTRL_STAT 0x4u
#define DP_TARGETID 0x24u
#define DP_DLPIDR 0x34u
#define DP_SELECT 0x8u
#define DP_RDBUFF 0xCu
#define DP_TARGETSEL 0xCu
#define ABORT_CLEAR 0x1Eu          /* ORUNERRCLR | WDERRCLR | STKERRCLR | STKCMPCLR */
#define CSYSPWRUPACK 0x80000000u
#define CSYSPWRUPREQ 0x40000000u
#define CDBGPWRUPACK 0x20000000u
#define CDBGPWRUPREQ 0x10000000u

/* MEM-AP registers (ADIv5 offsets) and CSW */
#define AP_CSW 0x00u
#define AP_TAR 0x04u
#define AP_DRW 0x0Cu
#define AP_IDR 0xFCu
#define CSW_BASE 0xA2000000u        /* DbgSwEnable, HPROT privileged data, master debug; secure */
#define CSW_INC 0x10u
#define CSW_WORD 0x2u

static const char *cmd_name(uint8_t id)
{
	switch (id) {
	case ID_INFO: return "DAP_Info";
	case ID_HOST_STATUS: return "DAP_HostStatus";
	case ID_CONNECT: return "DAP_Connect";
	case ID_DISCONNECT: return "DAP_Disconnect";
	case ID_TRANSFER_CONFIGURE: return "DAP_TransferConfigure";
	case ID_TRANSFER: return "DAP_Transfer";
	case ID_TRANSFER_BLOCK: return "DAP_TransferBlock";
	case ID_WRITE_ABORT: return "DAP_WriteABORT";
	case ID_SWJ_PINS: return "DAP_SWJ_Pins";
	case ID_SWJ_CLOCK: return "DAP_SWJ_Clock";
	case ID_SWJ_SEQUENCE: return "DAP_SWJ_Sequence";
	case ID_SWD_CONFIGURE: return "DAP_SWD_Configure";
	case ID_SWD_SEQUENCE: return "DAP_SWD_Sequence";
	default: return "a command";
	}
}

static int fail(struct dap *d, const char *fmt, ...) DIAG_PRINTF(2, 3);
static int fail(struct dap *d, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(d->err, sizeof d->err, fmt, ap);
	va_end(ap);
	return DAP_ERR;
}

static void put32(uint8_t *b, uint32_t v)
{
	b[0] = (uint8_t)v, b[1] = (uint8_t)(v >> 8), b[2] = (uint8_t)(v >> 16), b[3] = (uint8_t)(v >> 24);
}

static uint32_t get32(const uint8_t *b)
{
	return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}

static void sleep_ms(int ms)
{
	struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};
	while (nanosleep(&ts, &ts) != 0 && errno == EINTR)
		;
}

static uint64_t now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* ---- 1. transport ------------------------------------------------------------------------- */

/* Waits up to ms for fd to be readable (select: macOS's poll does not
 * wait on devices, docs/flash.md §5): 1, 0 on a timeout, -1. */
static int wait_readable(int fd, int ms)
{
	for (;;) {
		fd_set rd;
		FD_ZERO(&rd);
		FD_SET(fd, &rd);
		struct timeval tv = {ms / 1000, (ms % 1000) * 1000};
		int r = select(fd + 1, &rd, NULL, NULL, ms < 0 ? NULL : &tv);
		if (r < 0 && errno == EINTR)
			continue;
		return r < 0 ? -1 : r > 0;
	}
}

/* One report out: a hidraw write starts with the report ID, 0 (the probe
 * has unnumbered reports); a stream gets the packet alone. */
static int send_report(struct dap *d, const uint8_t *req, uint32_t n)
{
	uint8_t buf[DAP_MAX_PACKET + 1];
	uint32_t off = d->stream ? 0 : 1, len = d->packet + off;
	memset(buf, 0, len);
	memcpy(buf + off, req, n);
	for (uint32_t done = 0; done < len;) {
		ssize_t w = write(d->fd, buf + done, len - done);
		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0)
			return fail(d, "cannot write to the probe: %s", w < 0 ? strerror(errno) : "nothing written");
		done += (uint32_t)w;
	}
	return 0;
}

/* One report in within ms: hidraw gives a report a read; a stream is read
 * until a packet's bytes are there. Its length, 0 on a timeout, -1. */
static int recv_report(struct dap *d, uint8_t *resp, int ms)
{
	uint64_t end = now_ms() + (uint64_t)(ms < 0 ? 0 : ms);
	uint32_t got = 0;
	do {
		uint64_t now = now_ms();
		int left = now >= end ? 0 : (int)(end - now);
		int r = wait_readable(d->fd, left);
		if (r < 0)
			return fail(d, "cannot wait for the probe: %s", strerror(errno));
		if (r == 0)
			return got && !d->stream ? (int)got : 0;
		ssize_t n = read(d->fd, resp + got, d->packet - got);
		if (n < 0 && (errno == EINTR || errno == EAGAIN))
			continue;
		if (n <= 0)
			return fail(d, "the probe went away (%s)", n < 0 ? strerror(errno) : "end of file");
		got += (uint32_t)n;
		if (!d->stream)
			return (int)got;
	} while (got < d->packet);
	return (int)got;
}

/* Reads and drops what is waiting: a late answer to a command that timed out. */
static void drain(struct dap *d)
{
	uint8_t junk[DAP_MAX_PACKET];
	if (d->xfer)
		return;
	while (recv_report(d, junk, 20) > 0)
		;
}

static int idempotent(uint8_t id)
{
	return id != ID_TRANSFER && id != ID_TRANSFER_BLOCK;
}

int dap_command(struct dap *d, const uint8_t *req, uint32_t n, uint8_t *resp)
{
	if (n > d->packet)
		return fail(d, "%s needs %u bytes, more than the probe's packet of %u", cmd_name(req[0]), n,
			    d->packet);
	d->commands++;
	for (int attempt = 0; attempt < DAP_RETRIES; attempt++) {
		int r;
		if (d->xfer) {
			r = d->xfer(d->ctx, req, n, resp, d->packet, d->timeout_ms);
			if (r < 0)
				return fail(d, "the probe went away");
		} else {
			if (send_report(d, req, n) != 0)
				return DAP_ERR;
			uint64_t end = now_ms() + (uint64_t)d->timeout_ms;
			for (;;) {
				uint64_t now = now_ms();
				r = recv_report(d, resp, now >= end ? 0 : (int)(end - now));
				if (r <= 0 || resp[0] == req[0] || resp[0] == 0xFF)
					break;
				/* a late answer to an earlier command: not this one's */
			}
			if (r < 0)
				return DAP_ERR;
		}
		if (r > 0 && resp[0] == 0xFF && req[0] != 0xFF)
			return fail(d, "the probe does not know %s (its CMSIS-DAP is %s)", cmd_name(req[0]),
				    d->version[0] ? d->version : "older than 1.0");
		if (r > 0) {
			if (d->log)
				fprintf(d->log, "dap: %s (%u bytes) -> %u bytes, status 0x%02x\n",
					cmd_name(req[0]), n, (unsigned)r, r > 1 ? resp[1] : 0);
			return r;
		}
		d->timeouts++;
		if (d->log)
			fprintf(d->log, "dap: %s: no answer within %d ms\n", cmd_name(req[0]), d->timeout_ms);
		uint8_t abort_req = ID_TRANSFER_ABORT;   /* DAP_TransferAbort has no answer */
		if (d->xfer)
			d->xfer(d->ctx, &abort_req, 1, resp, d->packet, 0);
		else
			send_report(d, &abort_req, 1);
		drain(d);
		if (!idempotent(req[0]))
			return DAP_ETIMEOUT;
	}
	return fail(d, "the probe did not answer %s (%d attempts, %d ms each)", cmd_name(req[0]),
		    DAP_RETRIES, d->timeout_ms);
}

/* A command whose answer is [id, status]: status 0 is DAP_OK. */
static int simple(struct dap *d, const uint8_t *req, uint32_t n)
{
	uint8_t resp[DAP_MAX_PACKET];
	int r = dap_command(d, req, n, resp);
	if (r < 0)
		return DAP_ERR;
	if (r < 2 || resp[1] != 0)
		return fail(d, "the probe refused %s (status 0x%02x)", cmd_name(req[0]), r >= 2 ? resp[1] : 0xFF);
	return 0;
}

/* DAP_Info id into buf as a string; 0, or -1. */
static int info(struct dap *d, uint8_t id, uint8_t *buf, uint32_t cap, uint32_t *len)
{
	uint8_t req[2] = {ID_INFO, id}, resp[DAP_MAX_PACKET];
	int r = dap_command(d, req, 2, resp);
	if (r < 0)
		return DAP_ERR;
	uint32_t l = r >= 2 ? resp[1] : 0;
	if (l + 2 > (uint32_t)r)
		return fail(d, "the probe's answer to DAP_Info 0x%02x is cut short", id);
	if (l > cap)
		l = cap;
	memcpy(buf, resp + 2, l);
	*len = l;
	return 0;
}

static void info_text(struct dap *d, uint8_t id, char *out, size_t cap)
{
	uint8_t b[DAP_MAX_PACKET];
	uint32_t l = 0;
	out[0] = 0;
	if (info(d, id, b, sizeof b, &l) != 0)
		return;
	if (l >= cap)
		l = (uint32_t)cap - 1;
	memcpy(out, b, l);
	out[l] = 0;
	while (l && out[l - 1] == 0)
		l--;
}

static int timeout_ms(void)
{
	const char *s = getenv("MOTE_DAP_TIMEOUT_MS");
	char *end;
	long v = s && *s ? strtol(s, &end, 10) : -1;
	return s && *s && !*end && v > 0 && v <= 60000 ? (int)v : DAP_TIMEOUT_MS;
}

static int ask(struct dap *d)
{
	d->select = d->csw = ~0u;
	d->timeout_ms = timeout_ms();
	d->packet = 64;   /* every HID probe takes a 64-byte report until it says otherwise */
	if (getenv("MOTE_DAP_TRACE") && *getenv("MOTE_DAP_TRACE"))
		d->log = stderr;
	uint8_t b[8];
	uint32_t l = 0;
	if (info(d, 0xFF, b, sizeof b, &l) != 0)
		return DAP_ERR;
	uint32_t size = l >= 2 ? (uint32_t)(b[0] | b[1] << 8) : 0;
	if (size < 16 || size > DAP_MAX_PACKET)
		return fail(d, "the probe's packet size is %u bytes; mote takes 16 to DAP_MAX_PACKET = %d",
			    size, DAP_MAX_PACKET);
	d->packet = size;   /* every report from here on */
	if (info(d, 0xFE, b, sizeof b, &l) != 0)
		return DAP_ERR;
	d->count = l ? b[0] : 1;
	if (info(d, 0xF0, b, sizeof b, &l) != 0)
		return DAP_ERR;
	d->caps = l ? b[0] : 0;
	info_text(d, 0x01, d->vendor, sizeof d->vendor);
	info_text(d, 0x02, d->product, sizeof d->product);
	info_text(d, 0x03, d->serial, sizeof d->serial);
	info_text(d, 0x04, d->version, sizeof d->version);
	info_text(d, 0x09, d->fw, sizeof d->fw);
	if (!(d->caps & 1))
		return fail(d, "the probe (%s %s) has no SWD (its capabilities are 0x%02x): mote debugs "
			    "Cortex-M parts over SWD only", d->vendor, d->product, d->caps);
	return 0;
}

int dap_open(struct dap *d, const char *path)
{
	memset(d, 0, sizeof *d);
	d->fd = open(path, O_RDWR | O_NOCTTY);
	if (d->fd < 0)
		return fail(d, "cannot open the probe %s: %s%s", path, strerror(errno),
			    errno == EACCES ? " (a udev rule gives the plugdev group the hidraw node: "
			    "test/hw/rp2350/README.md)" : "");
	struct stat st;
	fstat(d->fd, &st);
	struct termios tio;
	if (tcgetattr(d->fd, &tio) == 0) {   /* a terminal: the tests' pseudo-terminal */
		tio.c_iflag &= ~(tcflag_t)(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON | IXOFF);
		tio.c_oflag &= ~(tcflag_t)OPOST;
		tio.c_lflag &= ~(tcflag_t)(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
		tio.c_cflag &= ~(tcflag_t)(CSIZE | PARENB);
		tio.c_cflag |= CS8 | CLOCAL | CREAD;
		tio.c_cc[VMIN] = 1;
		tio.c_cc[VTIME] = 0;
		tcsetattr(d->fd, TCSANOW, &tio);
		d->stream = 1;
	} else {
		d->stream = S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode);
	}
	if (ask(d) != 0) {
		close(d->fd);
		d->fd = -1;
		return DAP_ERR;
	}
	return 0;
}

int dap_open_xfer(struct dap *d, int (*xfer)(void *, const uint8_t *, uint32_t, uint8_t *, uint32_t, int),
		  void *ctx)
{
	memset(d, 0, sizeof *d);
	d->fd = -1;
	d->xfer = xfer;
	d->ctx = ctx;
	return ask(d);
}

void dap_close(struct dap *d)
{
	if (d->fd >= 0)
		close(d->fd);
	d->fd = -1;
}

/* ---- discovery: sysfs -------------------------------------------------------------------- */

/* The first line of path (trimmed) into out; 0, or -1. */
static int read_line(const char *path, char *out, size_t n)
{
	FILE *f = fopen(path, "r");
	out[0] = 0;
	if (!f)
		return -1;
	if (!fgets(out, (int)n, f))
		out[0] = 0;
	fclose(f);
	size_t l = strlen(out);
	while (l && (out[l - 1] == '\n' || out[l - 1] == ' '))
		out[--l] = 0;
	return 0;
}

/* KEY=value of a uevent file into out; 1 when there. */
static int uevent(const char *path, const char *key, char *out, size_t n)
{
	FILE *f = fopen(path, "r");
	char line[512];
	size_t kl = strlen(key);
	int found = 0;
	out[0] = 0;
	while (f && !found && fgets(line, sizeof line, f)) {
		if (!strncmp(line, key, kl) && line[kl] == '=') {
			snprintf(out, n, "%s", line + kl + 1);
			size_t l = strlen(out);
			while (l && out[l - 1] == '\n')
				out[--l] = 0;
			found = 1;
		}
	}
	if (f)
		fclose(f);
	return found;
}

/* The USB device above dir (a directory with idVendor), into out. */
static int usb_parent(const char *dir, char *out, size_t n)
{
	char p[PATH_MAX], probe[PATH_MAX + 16];
	if (!realpath(dir, p))
		return 0;
	for (;;) {
		snprintf(probe, sizeof probe, "%s/idVendor", p);
		if (access(probe, R_OK) == 0) {
			if (snprintf(out, n, "%s", p) < (int)n)
				return 1;
			out[0] = 0;   /* a path cut short is none */
			return 0;
		}
		char *s = strrchr(p, '/');
		if (!s || s == p)
			return 0;
		*s = 0;
	}
}

static int is_cmsis_dap(const char *s)
{
	return strstr(s, "CMSIS-DAP") != NULL;
}

static int cmp_names(const void *a, const void *b)
{
	return strcmp(*(char *const *)a, *(char *const *)b);
}

int dap_find(const char *sysfs, const char *dev, struct dap_found *out, int max, char *note,
	     size_t notelen)
{
	char dir[PATH_MAX], path[PATH_MAX + 300], s[256];
	if (note && notelen)
		note[0] = 0;
	snprintf(dir, sizeof dir, "%s/class/hidraw", sysfs);
	DIR *dp = opendir(dir);
	int n = 0;
	char names[64][64];
	char *sorted[64];
	int nn = 0;
	struct dirent *e;
	while (dp && nn < 64 && (e = readdir(dp)) != NULL)
		if (!strncmp(e->d_name, "hidraw", 6) && strlen(e->d_name) < sizeof names[0]) {
			snprintf(names[nn], sizeof names[nn], "%.*s", (int)sizeof names[0] - 1,
				 e->d_name);
			sorted[nn] = names[nn];
			nn++;
		}
	if (dp)
		closedir(dp);
	qsort(sorted, (size_t)nn, sizeof *sorted, cmp_names);
	char usbs[DAP_MAX_PROBES * 2][600];
	int nusb = 0;
	for (int k = 0; k < nn; k++) {
		struct dap_found f;
		memset(&f, 0, sizeof f);
		snprintf(path, sizeof path, "%s/%s/device/uevent", dir, sorted[k]);
		uevent(path, "HID_NAME", f.name, sizeof f.name);
		uevent(path, "HID_UNIQ", f.serial, sizeof f.serial);
		if (uevent(path, "HID_ID", s, sizeof s)) {
			unsigned bus = 0, v = 0, p = 0;
			if (sscanf(s, "%x:%x:%x", &bus, &v, &p) == 3)
				f.vid = v, f.pid = p;
		}
		snprintf(path, sizeof path, "%s/%s/device", dir, sorted[k]);
		usb_parent(path, f.usb, sizeof f.usb);
		int yes = is_cmsis_dap(f.name);
		/* the interface's own string, then the device's product */
		char iface[PATH_MAX];
		snprintf(path, sizeof path, "%s/%s/device/..", dir, sorted[k]);
		if (!yes && realpath(path, iface)) {
			snprintf(path, sizeof path, "%s/interface", iface);
			yes = read_line(path, s, sizeof s) == 0 && is_cmsis_dap(s);
		}
		if (!yes && f.usb[0]) {
			snprintf(path, sizeof path, "%s/product", f.usb);
			yes = read_line(path, s, sizeof s) == 0 && is_cmsis_dap(s);
		}
		if (f.usb[0] && nusb < DAP_MAX_PROBES * 2)
			snprintf(usbs[nusb++], sizeof usbs[0], "%s", f.usb);
		if (!yes)
			continue;
		snprintf(f.path, sizeof f.path, "%s/%s", dev, sorted[k]);
		if (n < max)
			out[n] = f;
		n++;
	}
	/* a CMSIS-DAP USB device none of whose interfaces is a hidraw node:
	 * CMSIS-DAP v2 (bulk endpoints) only */
	snprintf(dir, sizeof dir, "%s/bus/usb/devices", sysfs);
	dp = note && notelen ? opendir(dir) : NULL;
	while (dp && !note[0] && (e = readdir(dp)) != NULL) {
		if (e->d_name[0] == '.')
			continue;
		if (snprintf(path, sizeof path, "%s/%s/product", dir, e->d_name) >= (int)sizeof path ||
		    read_line(path, s, sizeof s) != 0 || !is_cmsis_dap(s))
			continue;
		char real[PATH_MAX];
		if (snprintf(path, sizeof path, "%s/%s", dir, e->d_name) >= (int)sizeof path ||
		    !realpath(path, real))
			continue;
		int hid = 0;
		for (int k = 0; k < nusb; k++)
			hid |= !strcmp(usbs[k], real);
		if (!hid)
			snprintf(note, notelen, "the USB device %s (\"%s\") is a CMSIS-DAP probe with no HID "
				 "interface: it speaks CMSIS-DAP v2 over bulk endpoints only, which mote "
				 "does not in Phase 2 (debugprobe's firmware does by default; a build with "
				 "its CMSIS-DAP v1 HID interface works, test/hw/rp2350/README.md)", e->d_name, s);
	}
	if (dp)
		closedir(dp);
	return n;
}

int dap_choose(const char *given, char *path, size_t n, char *usb, size_t un, char *why, size_t wn)
{
	const char *env = getenv("MOTE_PROBE");
	usb[0] = 0;
	why[0] = 0;
	if (given && *given) {
		snprintf(path, n, "%s", given);
		return 1;
	}
	if (env && *env) {
		snprintf(path, n, "%s", env);
		return 1;
	}
	const char *sysfs = getenv("MOTE_SYSFS");
#ifndef __linux__
	if (!sysfs || !*sysfs) {
		snprintf(why, wn, "CMSIS-DAP probes are found through /dev/hidraw, on Linux only in this "
			 "phase; give --probe PATH or MOTE_PROBE for a device file that speaks CMSIS-DAP "
			 "reports");
		return 0;
	}
#endif
	if (!sysfs || !*sysfs)
		sysfs = "/sys";
	const char *dev = getenv("MOTE_DEV");
	struct dap_found f[DAP_MAX_PROBES];
	char note[600];
	int k = dap_find(sysfs, dev && *dev ? dev : "/dev", f, DAP_MAX_PROBES, note, sizeof note);
	if (k == 0) {
		snprintf(why, wn, "%s", note[0] ? note : "no CMSIS-DAP probe in /sys/class/hidraw (none "
			 "plugged in, or no HID interface named CMSIS-DAP)");
		return note[0] ? -1 : 0;
	}
	if (k > 1) {
		snprintf(why, wn, "%d CMSIS-DAP probes: %s (%s) and %s (%s); name one with --probe PATH", k,
			 f[0].path, f[0].serial, f[1].path, f[1].serial);
		return -1;
	}
	snprintf(path, n, "%s", f[0].path);
	snprintf(usb, un, "%s", f[0].usb);
	return 1;
}

/* ---- 2. commands -------------------------------------------------------------------------- */

int dap_host_status(struct dap *d, int type, int on)
{
	uint8_t req[3] = {ID_HOST_STATUS, (uint8_t)type, (uint8_t)(on != 0)};
	return simple(d, req, 3);
}

int dap_swj_sequence(struct dap *d, uint32_t count, const uint8_t *data)
{
	uint8_t req[2 + 32];
	if (count == 0 || count > 256)
		return fail(d, "a DAP_SWJ_Sequence is 1 to 256 bits, not %u", count);
	req[0] = ID_SWJ_SEQUENCE;
	req[1] = (uint8_t)(count & 0xFF);   /* 0 means 256 */
	memcpy(req + 2, data, (count + 7) / 8);
	return simple(d, req, 2 + (count + 7) / 8);
}

int dap_swj_pins(struct dap *d, uint8_t out, uint8_t select, uint32_t wait_us, uint8_t *in)
{
	uint8_t req[7] = {ID_SWJ_PINS, out, select}, resp[DAP_MAX_PACKET];
	put32(req + 3, wait_us);
	int r = dap_command(d, req, 7, resp);
	if (r < 0)
		return DAP_ERR;
	if (r < 2)
		return fail(d, "the probe's answer to DAP_SWJ_Pins is cut short");
	if (in)
		*in = resp[1];
	return 0;
}

/* The ACK of a DAP_Transfer answer as a DAP_E* code. */
static int ack_code(struct dap *d, uint8_t ack, const char *what)
{
	if ((ack & 7) == ACK_OK && !(ack & 8))
		return DAP_OK;
	if ((ack & 7) == ACK_WAIT) {
		d->waits++;
		return DAP_EWAIT;
	}
	if ((ack & 7) == ACK_FAULT) {
		d->faults++;
		return DAP_EFAULT;
	}
	if (ack & 8)
		return DAP_ETIMEOUT;   /* a parity error: worth another try */
	return fail(d, "the target does not answer %s over SWD (no ACK): is it powered, and are SWDIO, "
		    "SWCLK and GND wired?", what);
}

/* One DAP_Transfer of n requests; the reads' values replace data[i]. */
static int transfer(struct dap *d, const uint8_t *req, uint32_t *data, uint32_t n)
{
	uint8_t b[DAP_MAX_PACKET], resp[DAP_MAX_PACKET];
	uint32_t len = 3, reads = 0;
	b[0] = ID_TRANSFER;
	b[1] = 0;
	b[2] = (uint8_t)n;
	for (uint32_t i = 0; i < n; i++) {
		b[len++] = req[i];
		if (!(req[i] & REQ_R)) {
			put32(b + len, data[i]);
			len += 4;
		} else {
			reads++;
		}
	}
	if (len > d->packet || 3 + 4 * reads > d->packet)
		return fail(d, "a DAP_Transfer of %u requests does not fit the probe's packet of %u bytes", n,
			    d->packet);
	int r = dap_command(d, b, len, resp);
	if (r < 0)
		return r;
	if (r < 3)
		return fail(d, "the probe's answer to DAP_Transfer is cut short");
	uint32_t done = resp[1];
	int rc = ack_code(d, resp[2], (req[0] & REQ_AP) ? "an AP access" : "a DP access");
	if (rc != DAP_OK)
		return rc;
	if (done != n)
		return fail(d, "the probe did %u of %u transfers and says OK", done, n);
	uint32_t at = 3;
	for (uint32_t i = 0; i < n; i++)
		if (req[i] & REQ_R) {
			if (at + 4 > (uint32_t)r)
				return fail(d, "the probe's answer to DAP_Transfer is cut short");
			data[i] = get32(resp + at);
			at += 4;
		}
	return DAP_OK;
}

/* After a WAIT, a FAULT or a lost answer: the sticky errors cleared (a
 * FAULT sets STICKYERR, and every AP access faults until it is cleared),
 * and what the port holds is no longer known. */
static int recover(struct dap *d, int rc)
{
	d->select = d->csw = ~0u;
	if (rc == DAP_EWAIT)
		sleep_ms(1);
	uint8_t req[6] = {ID_WRITE_ABORT, 0};
	put32(req + 2, ABORT_CLEAR);
	return simple(d, req, 6);
}

/* ---- 3. the debug port --------------------------------------------------------------------- */

/* A list of transfers built for one DAP_Transfer, with SELECT written
 * when an access needs another bank or AP. */
struct xl {
	uint8_t req[32];
	uint32_t data[32];
	uint32_t n;
};

static void xl_add(struct xl *l, uint8_t req, uint32_t v)
{
	l->req[l->n] = req;
	l->data[l->n++] = v;
}

static void xl_select(struct dap *d, struct xl *l, uint32_t sel)
{
	if (d->select != sel) {
		xl_add(l, DP_SELECT, sel);
		d->select = sel;
	}
}

/* A DP access: the bank in addr's bits 7:4 goes to SELECT's DPBANKSEL
 * (only CTRL/STAT's address is banked, and DPIDR's on ADIv6). */
static void xl_dp(struct dap *d, struct xl *l, uint32_t addr, int read, uint32_t v)
{
	uint32_t a = addr & 0xC;
	if (a == 4 || (a == 0 && read && d->adiv6))
		xl_select(d, l, (d->select == ~0u ? 0 : d->select & ~0xFu) | (addr >> 4 & 0xF));
	xl_add(l, (uint8_t)(a | (read ? REQ_R : 0)), v);
}

static void xl_ap(struct dap *d, struct xl *l, uint32_t reg, int read, uint32_t v)
{
	uint32_t sel = d->adiv6 ? ((d->ap + 0xD00 + reg) & ~0xFu) : (d->ap << 24 | (reg & 0xF0));
	xl_select(d, l, sel | (d->select == ~0u ? 0 : d->select & 0xF));
	xl_add(l, (uint8_t)(REQ_AP | (reg & 0xC) | (read ? REQ_R : 0)), v);
}

/* Runs the list; on a failure, SELECT and CSW are not known any more. */
static int xl_run(struct dap *d, struct xl *l)
{
	int rc = transfer(d, l->req, l->data, l->n);
	if (rc != DAP_OK)
		d->select = d->csw = ~0u;
	return rc;
}

/* Retries op (WAIT, FAULT, a lost answer) after clearing the errors. */
#define RETRY(d, call)                                                                     \
	do {                                                                               \
		int rc_ = DAP_OK;                                                          \
		for (int k_ = 0; k_ <= DAP_RETRIES; k_++) {                                \
			rc_ = (call);                                                      \
			if (rc_ == DAP_OK || rc_ == DAP_ERR)                               \
				break;                                                     \
			if (k_ < DAP_RETRIES && recover(d, rc_) != 0)                      \
				return DAP_ERR;                                            \
		}                                                                          \
		if (rc_ != DAP_OK)                                                         \
			return rc_ == DAP_ERR ? DAP_ERR : retry_failed(d, rc_);            \
	} while (0)

static int retry_failed(struct dap *d, int rc)
{
	return fail(d, "the target answered %s %d times running",
		    rc == DAP_EWAIT ? "WAIT" : rc == DAP_EFAULT ? "FAULT" : "nothing (or garbled)",
		    DAP_RETRIES + 1);
}

static int dp_read_once(struct dap *d, uint32_t addr, uint32_t *v)
{
	struct xl l = {.n = 0};
	xl_dp(d, &l, addr, 1, 0);
	int rc = xl_run(d, &l);
	if (rc == DAP_OK)
		*v = l.data[l.n - 1];
	return rc;
}

int dap_dp_read(struct dap *d, uint32_t addr, uint32_t *v)
{
	RETRY(d, dp_read_once(d, addr, v));
	return 0;
}

static int dp_write_once(struct dap *d, uint32_t addr, uint32_t v)
{
	struct xl l = {.n = 0};
	if ((addr & 0xC) == DP_SELECT) {
		xl_add(&l, DP_SELECT, v);
		d->select = v;
	} else {
		xl_dp(d, &l, addr, 0, v);
	}
	return xl_run(d, &l);
}

int dap_dp_write(struct dap *d, uint32_t addr, uint32_t v)
{
	RETRY(d, dp_write_once(d, addr, v));
	return 0;
}

static int ap_once(struct dap *d, uint32_t reg, int read, uint32_t *v)
{
	struct xl l = {.n = 0};
	xl_ap(d, &l, reg, read, read ? 0 : *v);
	int rc = xl_run(d, &l);
	if (rc == DAP_OK && read)
		*v = l.data[l.n - 1];
	return rc;
}

int dap_ap_read(struct dap *d, uint32_t reg, uint32_t *v)
{
	RETRY(d, ap_once(d, reg, 1, v));
	return 0;
}

int dap_ap_write(struct dap *d, uint32_t reg, uint32_t v)
{
	if (reg == AP_CSW)
		d->csw = ~0u;
	RETRY(d, ap_once(d, reg, 0, &v));
	if (reg == AP_CSW)
		d->csw = v;
	return 0;
}

/* The wake-up (docs/flash.md §10.3), least significant bit first. */
static const uint8_t seq_line_reset[8] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
static const uint8_t seq_jtag_to_swd[2] = {0x9E, 0xE7};
static const uint8_t seq_swd_to_dormant[2] = {0xBC, 0xE3};
/* 8 high, the 128-bit selection alert, 4 low, the SWD activation code
 * 0x1A, 12 high */
static const uint8_t seq_dormant_to_swd[20] = {
	0xFF, 0x92, 0xF3, 0x09, 0x62, 0x95, 0x2D, 0x85, 0x86, 0xE9, 0xAF, 0xDD, 0xE3, 0xA2,
	0x0E, 0xBC, 0x19, 0xA0, 0xF1, 0xFF,
};

/* The multidrop TARGETSEL write, whose ACK no target drives: DAP_SWD_Sequence
 * with the request (8 bits out), 5 cycles in (turnaround, the ACK that is
 * not there, turnaround), the value and its parity (33 bits out). */
static int targetsel(struct dap *d, uint32_t v)
{
	uint8_t req[16], resp[DAP_MAX_PACKET];
	uint32_t par = 0;
	for (uint32_t x = v; x; x >>= 1)
		par ^= x & 1;
	req[0] = ID_SWD_SEQUENCE;
	req[1] = 3;
	req[2] = 8;
	req[3] = 0x99;   /* start, DP, write, A = 0xC, parity 1, stop, park */
	req[4] = 0x80 | 5;
	req[5] = 33;
	put32(req + 6, v);
	req[10] = (uint8_t)par;
	int r = dap_command(d, req, 11, resp);
	if (r < 0)
		return DAP_ERR;
	if (r < 2 || resp[1] != 0)
		return fail(d, "the probe refused DAP_SWD_Sequence (the multidrop TARGETSEL write; its "
			    "CMSIS-DAP is %s, and the sequence came with 1.2)", d->version);
	/* two idle cycles before the next request */
	uint8_t idle = 0;
	return dap_swj_sequence(d, 8, &idle);
}

int dap_connect(struct dap *d, const struct dap_target *t)
{
	uint8_t req[8], resp[DAP_MAX_PACKET];
	req[0] = ID_CONNECT;
	req[1] = 1;   /* SWD */
	int r = dap_command(d, req, 2, resp);
	if (r < 0)
		return DAP_ERR;
	if (r < 2 || resp[1] != 1)
		return fail(d, "the probe did not connect over SWD (DAP_Connect answered port %u)",
			    r >= 2 ? resp[1] : 0);
	dap_host_status(d, 0, 1);
	req[0] = ID_SWJ_CLOCK;
	put32(req + 1, DAP_SWD_HZ);
	if (simple(d, req, 5) != 0)
		return DAP_ERR;
	req[0] = ID_TRANSFER_CONFIGURE;
	req[1] = 0;      /* idle cycles after a transfer */
	req[2] = 64;     /* WAITs the probe retries itself */
	req[3] = 0;
	req[4] = 0;      /* match retries */
	req[5] = 0;
	if (simple(d, req, 6) != 0)
		return DAP_ERR;
	req[0] = ID_SWD_CONFIGURE;
	req[1] = 0;      /* one turnaround cycle, no data phase on WAIT/FAULT */
	if (simple(d, req, 2) != 0)
		return DAP_ERR;
	if (dap_swj_sequence(d, 64, seq_line_reset) != 0 || dap_swj_sequence(d, 16, seq_jtag_to_swd) != 0 ||
	    dap_swj_sequence(d, 56, seq_line_reset) != 0 || dap_swj_sequence(d, 16, seq_swd_to_dormant) != 0 ||
	    dap_swj_sequence(d, 160, seq_dormant_to_swd) != 0 || dap_swj_sequence(d, 64, seq_line_reset) != 0)
		return DAP_ERR;
	if (t->targetsel && targetsel(d, t->targetsel) != 0)
		return DAP_ERR;
	d->select = ~0u;
	d->adiv6 = 0;
	/* the first access after a line reset must be a DPIDR read (no retry:
	 * a FAULT here means nothing answered) */
	struct xl l = {.n = 0};
	xl_add(&l, DP_DPIDR | REQ_R, 0);
	int rc = transfer(d, l.req, l.data, 1);
	if (rc != DAP_OK) {
		if (rc != DAP_ERR)
			fail(d, "the target does not answer DPIDR (%s)", rc == DAP_EWAIT ? "WAIT" : "FAULT");
		return DAP_ERR;
	}
	d->dpidr = l.data[0];
	uint32_t version = d->dpidr >> 12 & 0xF;
	if (t->dpidr && d->dpidr != t->dpidr)
		return DAP_OK;   /* the caller names the part it found (flash_dap.c) */
	if (!(d->dpidr & 1) || version == 0)
		return fail(d, "DPIDR reads 0x%08x, which is no SW-DP's", d->dpidr);
	d->adiv6 = version >= 3;
	d->ap = t->ap;
	if (recover(d, DAP_OK) != 0)
		return DAP_ERR;
	if (dap_dp_write(d, DP_SELECT, 0) != 0 ||
	    dap_dp_write(d, DP_CTRL_STAT, CDBGPWRUPREQ | CSYSPWRUPREQ) != 0)
		return DAP_ERR;
	uint32_t cs = 0;
	for (int k = 0; k < 100; k++) {
		if (dap_dp_read(d, DP_CTRL_STAT, &cs) != 0)
			return DAP_ERR;
		if ((cs & (CDBGPWRUPACK | CSYSPWRUPACK)) == (CDBGPWRUPACK | CSYSPWRUPACK))
			break;
		sleep_ms(1);
	}
	if ((cs & (CDBGPWRUPACK | CSYSPWRUPACK)) != (CDBGPWRUPACK | CSYSPWRUPACK))
		return fail(d, "the debug port did not power up (CTRL/STAT 0x%08x after 100 polls)", cs);
	d->targetid = d->dlpidr = 0;
	if (version >= 2 && (dap_dp_read(d, DP_TARGETID, &d->targetid) != 0 ||
			     dap_dp_read(d, DP_DLPIDR, &d->dlpidr) != 0))
		return DAP_ERR;
	if (dap_ap_read(d, AP_IDR, &d->apidr) != 0)
		return DAP_ERR;
	if ((d->apidr >> 13 & 0xF) != 0x8)
		return fail(d, "AP 0x%x is no MEM-AP (IDR 0x%08x)", d->ap, d->apidr);
	d->csw = ~0u;
	return DAP_OK;
}

void dap_disconnect(struct dap *d)
{
	uint8_t req[1] = {ID_DISCONNECT}, resp[DAP_MAX_PACKET];
	dap_host_status(d, 1, 0);
	dap_host_status(d, 0, 0);
	dap_command(d, req, 1, resp);
}

/* ---- memory ------------------------------------------------------------------------------- */

/* CSW for size (0 byte, 2 word) with or without increment, set when it
 * is not; TAR set; then one access of DRW (read, or write v). */
static int mem_once(struct dap *d, uint32_t addr, uint32_t size, int read, uint32_t *v)
{
	struct xl l = {.n = 0};
	uint32_t csw = CSW_BASE | size;
	if (d->csw != csw) {
		xl_ap(d, &l, AP_CSW, 0, csw);
		d->csw = csw;
	}
	xl_ap(d, &l, AP_TAR, 0, addr);
	xl_ap(d, &l, AP_DRW, read, read ? 0 : *v);
	int rc = xl_run(d, &l);
	if (rc == DAP_OK && read)
		*v = l.data[l.n - 1];
	return rc;
}

int dap_read32(struct dap *d, uint32_t addr, uint32_t *v)
{
	RETRY(d, mem_once(d, addr & ~3u, CSW_WORD, 1, v));
	return 0;
}

int dap_write32(struct dap *d, uint32_t addr, uint32_t v)
{
	RETRY(d, mem_once(d, addr & ~3u, CSW_WORD, 0, &v));
	return 0;
}

static int write8(struct dap *d, uint32_t addr, uint8_t b)
{
	uint32_t v = (uint32_t)b << (8 * (addr & 3));   /* the byte lane */
	RETRY(d, mem_once(d, addr, 0, 0, &v));
	return 0;
}

/* n words at addr, not crossing a TAR wrap: CSW and TAR, then
 * DAP_TransferBlock in packets. */
static int block_once(struct dap *d, uint32_t addr, uint32_t *w, uint32_t n, int read)
{
	struct xl l = {.n = 0};
	uint32_t csw = CSW_BASE | CSW_INC | CSW_WORD;
	if (d->csw != csw) {
		xl_ap(d, &l, AP_CSW, 0, csw);
		d->csw = csw;
	}
	xl_ap(d, &l, AP_TAR, 0, addr);
	/* SELECT for DRW, so the block's request needs no SELECT of its own */
	struct xl l2 = {.n = 0};
	xl_ap(d, &l2, AP_DRW, read, 0);
	for (uint32_t i = 0; i + 1 < l2.n; i++)
		xl_add(&l, l2.req[i], l2.data[i]);
	int rc = xl_run(d, &l);
	if (rc != DAP_OK)
		return rc;
	uint32_t per = read ? (d->packet - 4) / 4 : (d->packet - 5) / 4;
	uint8_t b[DAP_MAX_PACKET], resp[DAP_MAX_PACKET];
	for (uint32_t done = 0; done < n;) {
		uint32_t k = n - done < per ? n - done : per;
		b[0] = ID_TRANSFER_BLOCK;
		b[1] = 0;
		b[2] = (uint8_t)k;
		b[3] = (uint8_t)(k >> 8);
		b[4] = (uint8_t)(REQ_AP | AP_DRW | (read ? REQ_R : 0));
		uint32_t len = 5;
		if (!read)
			for (uint32_t i = 0; i < k; i++, len += 4)
				put32(b + len, w[done + i]);
		int r = dap_command(d, b, len, resp);
		if (r < 0) {
			d->select = d->csw = ~0u;
			return r;
		}
		if (r < 4)
			return fail(d, "the probe's answer to DAP_TransferBlock is cut short");
		uint32_t got = (uint32_t)(resp[1] | resp[2] << 8);
		rc = ack_code(d, resp[3], "a block of memory accesses");
		if (rc == DAP_OK && got != k)
			return fail(d, "the probe did %u of %u block transfers and says OK", got, k);
		if (rc != DAP_OK) {
			d->select = d->csw = ~0u;
			return rc;
		}
		if (read) {
			if (4 + 4 * k > (uint32_t)r)
				return fail(d, "the probe's answer to DAP_TransferBlock is cut short");
			for (uint32_t i = 0; i < k; i++)
				w[done + i] = get32(resp + 4 + 4 * i);
		}
		done += k;
	}
	return DAP_OK;
}

/* Words at an aligned address, split at the TAR wraps, each piece retried
 * from its start (TAR written again). */
static int block(struct dap *d, uint32_t addr, uint32_t *w, uint32_t n, int read)
{
	while (n) {
		uint32_t room = (DAP_TAR_WRAP - (addr & (DAP_TAR_WRAP - 1))) / 4;
		uint32_t k = n < room ? n : room;
		RETRY(d, block_once(d, addr, w, k, read));
		addr += 4 * k, w += k, n -= k;
	}
	return 0;
}

int dap_read_mem(struct dap *d, uint32_t addr, uint8_t *buf, uint32_t n)
{
	uint32_t w[256];
	while (n) {
		uint32_t a = addr & ~3u, off = addr - a;
		uint32_t words = (off + n + 3) / 4;
		if (words > 256)
			words = 256;
		if (block(d, a, w, words, 1) != 0)
			return DAP_ERR;
		uint32_t k = 4 * words - off < n ? 4 * words - off : n;
		for (uint32_t i = 0; i < k; i++)
			buf[i] = (uint8_t)(w[(off + i) / 4] >> (8 * ((off + i) & 3)));
		addr += k, buf += k, n -= k;
	}
	return 0;
}

int dap_write_mem(struct dap *d, uint32_t addr, const uint8_t *buf, uint32_t n)
{
	while (n && (addr & 3)) {
		if (write8(d, addr, *buf) != 0)
			return DAP_ERR;
		addr++, buf++, n--;
	}
	uint32_t w[256];
	while (n >= 4) {
		uint32_t words = n / 4 > 256 ? 256 : n / 4;
		for (uint32_t i = 0; i < words; i++)
			w[i] = get32(buf + 4 * i);
		if (block(d, addr, w, words, 0) != 0)
			return DAP_ERR;
		addr += 4 * words, buf += 4 * words, n -= 4 * words;
	}
	while (n) {
		if (write8(d, addr, *buf) != 0)
			return DAP_ERR;
		addr++, buf++, n--;
	}
	return 0;
}

/* ---- 4. Cortex-M debug ------------------------------------------------------------------- */

int dap_status(struct dap *d, uint32_t *dhcsr)
{
	return dap_read32(d, DAP_DHCSR, dhcsr);
}

static int regrdy(struct dap *d)
{
	uint32_t v = 0;
	for (int k = 0; k < 100; k++) {
		if (dap_status(d, &v) != 0)
			return DAP_ERR;
		if (v & DAP_S_REGRDY)
			return 0;
	}
	return fail(d, "the core does not finish a register transfer (DHCSR 0x%08x): is it halted?", v);
}

int dap_reg_read(struct dap *d, uint32_t regsel, uint32_t *v)
{
	if (dap_write32(d, DAP_DCRSR, regsel & 0x7F) != 0 || regrdy(d) != 0)
		return DAP_ERR;
	return dap_read32(d, DAP_DCRDR, v);
}

int dap_reg_write(struct dap *d, uint32_t regsel, uint32_t v)
{
	if (dap_write32(d, DAP_DCRDR, v) != 0 || dap_write32(d, DAP_DCRSR, (regsel & 0x7F) | 0x10000) != 0)
		return DAP_ERR;
	return regrdy(d);
}

int dap_wait_halt(struct dap *d, int ms)
{
	uint64_t end = now_ms() + (uint64_t)ms;
	uint32_t v = 0;
	for (;;) {
		if (dap_status(d, &v) != 0)
			return DAP_ERR;
		if (v & DAP_S_HALT)
			return 0;
		if (now_ms() >= end)
			return fail(d, "the core did not halt within %d ms (DHCSR 0x%08x%s)", ms, v,
				    v & DAP_S_LOCKUP ? ": locked up" : "");
		sleep_ms(1);
	}
}

int dap_halt(struct dap *d)
{
	if (dap_write32(d, DAP_DHCSR, DAP_DHCSR_KEY | DAP_C_DEBUGEN | DAP_C_HALT) != 0)
		return DAP_ERR;
	return dap_wait_halt(d, 500);
}

int dap_run(struct dap *d, int mask)
{
	uint32_t m = mask ? DAP_C_MASKINTS : 0;
	/* C_MASKINTS changes only while halted: set it with C_HALT first */
	if (dap_write32(d, DAP_DHCSR, DAP_DHCSR_KEY | DAP_C_DEBUGEN | DAP_C_HALT | m) != 0)
		return DAP_ERR;
	return dap_write32(d, DAP_DHCSR, DAP_DHCSR_KEY | DAP_C_DEBUGEN | m);
}

int dap_step(struct dap *d, int mask)
{
	uint32_t m = mask ? DAP_C_MASKINTS : 0;
	if (dap_write32(d, DAP_DHCSR, DAP_DHCSR_KEY | DAP_C_DEBUGEN | DAP_C_HALT | m) != 0 ||
	    dap_write32(d, DAP_DHCSR, DAP_DHCSR_KEY | DAP_C_DEBUGEN | DAP_C_STEP | m) != 0)
		return DAP_ERR;
	return dap_wait_halt(d, 500);
}

int dap_reset(struct dap *d, int halt)
{
	uint32_t demcr = 0, v = 0;
	if (dap_write32(d, DAP_DHCSR, DAP_DHCSR_KEY | DAP_C_DEBUGEN | (halt ? DAP_C_HALT : 0)) != 0 ||
	    dap_read32(d, DAP_DEMCR, &demcr) != 0 ||
	    dap_write32(d, DAP_DEMCR, halt ? demcr | DAP_VC_CORERESET : demcr & ~DAP_VC_CORERESET) != 0 ||
	    dap_write32(d, DAP_DFSR, 0x1Fu) != 0 ||
	    dap_status(d, &v) != 0)   /* reading DHCSR clears a stale S_RESET_ST */
		return DAP_ERR;
	if (dap_write32(d, DAP_AIRCR, 0x05FA0004u) != 0) {
		/* the reset may cut the answer off; the port is asked again below */
		d->select = d->csw = ~0u;
	}
	uint64_t end = now_ms() + 1000;
	int seen = 0;
	for (;;) {
		int rc = dap_status(d, &v);
		if (rc == 0) {
			seen |= (v & DAP_S_RESET_ST) != 0;
			/* S_RESET_ST is cleared by the read that saw it, whose answer
			 * may have been lost; halted by the vector catch (DFSR.VCATCH,
			 * cleared before) is a reset too */
			uint32_t dfsr = 0;
			if (!seen && halt && (v & DAP_S_HALT) && dap_read32(d, DAP_DFSR, &dfsr) == 0)
				seen = (dfsr & 0x8) != 0;
			if (seen && (!halt || (v & DAP_S_HALT)))
				break;
		}
		if (now_ms() >= end)
			return fail(d, "the part did not reset within 1 s (DHCSR 0x%08x)", v);
		sleep_ms(1);
	}
	if (halt && dap_write32(d, DAP_DEMCR, demcr & ~DAP_VC_CORERESET) != 0)
		return DAP_ERR;
	return 0;
}

int dap_fpb_init(struct dap *d)
{
	uint32_t c = 0;
	if (dap_read32(d, DAP_FP_CTRL, &c) != 0)
		return DAP_ERR;
	d->fpb_n = (c >> 4 & 0xF) | (c >> 8 & 0x70);
	d->fpb_rev = c >> 28;
	if (d->fpb_n > DAP_MAX_FPB)
		d->fpb_n = DAP_MAX_FPB;
	for (uint32_t k = 0; k < d->fpb_n; k++)
		if (dap_fpb_set(d, k, 0) != 0)
			return DAP_ERR;
	return dap_fpb_enable(d, 1);
}

int dap_fpb_enable(struct dap *d, int on)
{
	return dap_write32(d, DAP_FP_CTRL, 2u | (on ? 1u : 0u));   /* KEY, ENABLE */
}

int dap_fpb_set(struct dap *d, uint32_t k, uint32_t addr)
{
	uint32_t v = 0;
	if (k >= d->fpb_n)
		return fail(d, "the FPB has %u comparators, not %u", d->fpb_n, k + 1);
	if (addr && d->fpb_rev == 0) {
		/* FPB rev 1 (ARMv6-M's BPU, ARMv7-M): the code region only, the
		 * halfword picked by REPLACE */
		if (addr >= 0x20000000u)
			return fail(d, "the FPB breaks in the code region only (below 0x20000000), not at "
				    "0x%08x", addr);
		v = (addr & 0x1FFFFFFCu) | ((addr & 2) ? 0x80000000u : 0x40000000u) | 1u;
	} else if (addr) {
		v = (addr & ~1u) | 1u;   /* rev 2 (ARMv8-M): BPADDR, BE */
	}
	return dap_write32(d, DAP_FP_COMP0 + 4 * k, v);
}
