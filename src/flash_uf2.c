/* Flashing by copy (docs/flash.md §9.2): the USB drive a boot ROM shows in
 * BOOTSEL mode found where the system mounts it, checked by its
 * INFO_UF2.TXT, the UF2 file written to it with write and fsync, and the
 * wait for the drive to go when the boot ROM reboots into the program. */

#define _XOPEN_SOURCE 700

#include "uf2.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int is_dir(const char *path)
{
	struct stat st;
	return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

/* Adds dir/volume when it is a directory: the count of drives found. */
static int probe(const char *dir, const char *volume, char *path, size_t cap, char *first,
		 size_t fcap, int found)
{
	char p[1200];
	snprintf(p, sizeof p, "%s/%s", dir, volume);
	if (!is_dir(p))
		return found;
	if (!found)
		snprintf(path, cap, "%s", p);
	else if (found == 1)
		snprintf(first, fcap, "%s", p);
	return found + 1;
}

/* Every directory below dir (one level), probed for volume, and with
 * deeper one level more (/media/USER/LABEL/...: some systems nest). */
static int probe_below(const char *dir, const char *volume, int deeper, char *path, size_t cap,
		       char *first, size_t fcap, int found)
{
	DIR *d = opendir(dir);
	if (!d)
		return found;
	struct dirent *e;
	while ((e = readdir(d))) {
		if (e->d_name[0] == '.')
			continue;
		char sub[1100];
		snprintf(sub, sizeof sub, "%s/%s", dir, e->d_name);
		if (!is_dir(sub))
			continue;
		found = probe(sub, volume, path, cap, first, fcap, found);
		if (deeper)
			found = probe_below(sub, volume, 0, path, cap, first, fcap, found);
	}
	closedir(d);
	return found;
}

int uf2_find_drive(const struct uf2_flash_opts *o, char *path, size_t cap, char *err, size_t errlen)
{
	if (o->drive) {
		if (!is_dir(o->drive)) {
			snprintf(err, errlen, "the drive '%s' is no directory (is the board in BOOTSEL "
				 "mode, and the drive mounted there?)", o->drive);
			return -1;
		}
		snprintf(path, cap, "%s", o->drive);
		return 1;
	}
	const char *root = o->root ? o->root : "";
	char dir[1024], other[1200] = "";
	int found = 0;
	snprintf(dir, sizeof dir, "%s/Volumes", root);
	found = probe(dir, o->volume, path, cap, other, sizeof other, found);
	snprintf(dir, sizeof dir, "%s/media", root);
	found = probe(dir, o->volume, path, cap, other, sizeof other, found);
	found = probe_below(dir, o->volume, 1, path, cap, other, sizeof other, found);
	snprintf(dir, sizeof dir, "%s/run/media", root);
	found = probe_below(dir, o->volume, 0, path, cap, other, sizeof other, found);
	if (found > 1) {
		snprintf(err, errlen, "%d drives named %s are mounted (%s, %s%s): name one with --drive "
			 "PATH or MOTE_DRIVE", found, o->volume, path, other, found > 2 ? ", ..." : "");
		return -1;
	}
	return found;
}

/* The Board-ID line of INFO_UF2.TXT into id; 0, or -1 when the file is
 * missing (1 when it has no Board-ID line). */
static int board_id(const char *path, char *id, size_t cap)
{
	char p[1200];
	snprintf(p, sizeof p, "%s/INFO_UF2.TXT", path);
	FILE *f = fopen(p, "r");
	if (!f)
		return -1;
	char line[256];
	int rc = 1;
	while (fgets(line, sizeof line, f)) {
		if (strncmp(line, "Board-ID:", 9))
			continue;
		char *s = line + 9;
		while (*s == ' ' || *s == '\t')
			s++;
		size_t n = strcspn(s, "\r\n");
		while (n && (s[n - 1] == ' ' || s[n - 1] == '\t'))
			n--;
		snprintf(id, cap, "%.*s", (int)n, s);
		rc = 0;
		break;
	}
	fclose(f);
	return rc;
}

int uf2_check_drive(const struct uf2_flash_opts *o, const char *path, int *note, char *err,
		    size_t errlen)
{
	char id[128] = "";
	*note = 0;
	int rc = board_id(path, id, sizeof id);
	if (rc != 0) {
		if (o->drive) {
			*note = 1;   /* forced: copied without the check */
			return 0;
		}
		snprintf(err, errlen, "%s has %s, so it is no boot ROM's drive: give --drive PATH to "
			 "copy there anyway", path, rc < 0 ? "no INFO_UF2.TXT" : "no Board-ID in its "
			 "INFO_UF2.TXT");
		return -1;
	}
	if (!strcmp(id, o->board))
		return 0;
	const char *other = NULL;
	for (uint32_t k = 0; k < o->nparts && !other; k++)   /* the first: a part before its RISC-V core section */
		if (!strcmp(o->boards[k], id))
			other = o->parts[k];
	snprintf(err, errlen, "the drive at %s is %s%s (Board-ID: %s in its INFO_UF2.TXT), and the "
		 "image is for the %s (Board-ID: %s); nothing was copied", path, other ? "the " : "",
		 other ? other : "a part no manifest names", id, o->part, o->board);
	return -1;
}

int uf2_copy(const char *path, const char *name, const uint8_t *b, size_t n, char *err,
	     size_t errlen)
{
	char p[1400];
	snprintf(p, sizeof p, "%s/%s", path, name);
	int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) {
		snprintf(err, errlen, "cannot write %s: %s", p, strerror(errno));
		return -1;
	}
	for (size_t o = 0; o < n;) {
		ssize_t w = write(fd, b + o, n - o);
		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0) {
			snprintf(err, errlen, "cannot write %s after %zu of %zu bytes: %s", p, o, n,
				 w < 0 ? strerror(errno) : "no progress");
			close(fd);
			return -1;
		}
		o += (size_t)w;
	}
	/* The boot ROM writes each block as it arrives; fsync hands the last
	 * ones over before the wait. A drive that is gone by then (the boot
	 * ROM rebooted on the last block) is no error. */
	if (fsync(fd) != 0 && errno != ENOENT && errno != EIO && errno != ENODEV) {
		snprintf(err, errlen, "cannot write %s: %s", p, strerror(errno));
		close(fd);
		return -1;
	}
	close(fd);
	return 0;
}

int uf2_wait_gone(const char *path, int timeout_ms, char *err, size_t errlen)
{
	struct timespec step = {0, 50 * 1000000L};
	for (int t = 0;; t += 50) {
		if (!is_dir(path))
			return 0;
		if (t >= timeout_ms)
			break;
		nanosleep(&step, NULL);
	}
	snprintf(err, errlen, "the drive at %s is still there %d.%03d s after the copy: the boot ROM "
		 "did not take the image (is the file whole, and for this part?)", path,
		 timeout_ms / 1000, timeout_ms % 1000);
	return -1;
}
