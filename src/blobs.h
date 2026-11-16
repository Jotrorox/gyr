#ifndef MOTE_BLOBS_H
#define MOTE_BLOBS_H

/* Declared blobs (docs/esp.md §6): the files `[c] blobs` of mote.toml
 * lists, each with its SHA-256 in a [[blob]] entry of mote.lock, refused
 * when it is not the file the lock records. */

#include <stddef.h>
#include <stdint.h>

struct program;

#define BLOBS_MAX 48          /* blobs, archives and objects of one project */
#define BLOBS_MAX_PATH 1024
#define BLOBS_LOCK_HEADER \
	"# mote.lock: the dependencies and the files read at compile time, written by mote. " \
	"Do not edit.\nversion = 1\n"

struct blob {
	char path[BLOBS_MAX_PATH];    /* as mote.toml writes it, relative to the project */
	uint64_t size;
	uint8_t sha256[32];
	int recorded;                 /* mote.lock has it (with this hash) */
};

struct blobs {
	struct blob b[BLOBS_MAX];
	int n;
};

/* Reads [c] blobs of PREFIXmote.toml (prefix: "" or "dir/"), hashes each
 * file and compares it with its entry in PREFIXmote.lock; with locked, a
 * blob without an entry is refused. Reports through diag; returns the
 * number of errors. No mote.toml, or no [c] blobs: 0 blobs. */
int blobs_check(const char *prefix, int locked, struct blobs *bs);

/* The [[blob]] entries for mote.lock, sorted by path, into buf; returns
 * the length (less than cap). */
size_t blobs_lock_text(const struct blobs *bs, char *buf, size_t cap);

/* The front end's: blobs_check for p's project, and the entries appended
 * to p->lock_deps, so that the lock the comptime pass writes has them.
 * Returns the number of errors. */
int blobs_resolve(struct program *p, int locked);

/* For a command that runs no front end (mote flash for an ESP part):
 * rewrites PREFIXmote.lock with bs's entries in place of its [[blob]]
 * ones, the rest kept; the file is not touched when nothing changes, and
 * not made for a project without blobs. 0, or -1 with err. */
int blobs_write_lock(const char *prefix, const struct blobs *bs, char *err, size_t errlen);

#endif
