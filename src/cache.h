#ifndef GYR_CACHE_H
#define GYR_CACHE_H

/* The content-addressed cache under .gyr/cache/ (docs/cache.md, Phase 4
 * task 86). This file is the store: entries addressed by a SHA-256 key,
 * written atomically, checked on every read; and the byte coding a pass
 * writes its keys and payloads in. What is cached, and under which key, is
 * the pass's business: the root pass caches each module's summaries,
 * specialisations and report (roots.c, docs/cache.md §3).
 *
 * An entry is <dir>/<xx>/<64 hex>.mcache: an 88-byte header (magic,
 * version, kind, the key again, the payload's length, and the SHA-256 of
 * header and payload) and the payload. cache_lookup() refuses an entry
 * whose header, length, key or digest does not check (CACHE_POISONED:
 * the caller recomputes and the entry is written again); cache_store()
 * writes a sibling temporary file and renames it into place, so that no
 * reader sees half an entry. */

#include "arena.h"
#include "sha256.h"

#include <stddef.h>
#include <stdint.h>

#define CACHE_MAGIC "MCAC"
#define CACHE_VERSION 3u                     /* the entry format and the root pass's coding */
#define CACHE_HEADER_LEN 88u
#define CACHE_PATH_MAX 4096u                 /* bytes of a path, its NUL included */
#define CACHE_ERR_MAX 512u                   /* bytes of the last error */
#define CACHE_MAX_ENTRY (16u * 1024u * 1024u) /* bytes of an entry, header included */
#define CACHE_STR_MAX 65536u                 /* bytes of a string in a payload */
#define CACHE_REPORT_MAX 4096u               /* lines of the report (gyr check --cache) */
#define CACHE_SIZE_DEFAULT (64ull << 20)     /* bytes a cache directory keeps (GYR_CACHE_MAX) */
#define CACHE_DAYS_DEFAULT 30u               /* days an unused entry is kept (GYR_CACHE_DAYS) */
#define CACHE_PRUNE_EVERY 60                 /* seconds between a directory's automatic prunes */
#define CACHE_TMP_AGE 3600                   /* seconds before a writer's leftover temporary goes */
#define CACHE_SWEEP_MAX 1000000u             /* entries a prune or a clear looks at */

enum cache_status {
	CACHE_HIT,
	CACHE_MISS,
	CACHE_POISONED,   /* there, but its header, length, key or digest does not check */
	CACHE_IO_ERR,
};

enum cache_kind {
	CACHE_KIND_ROOTS = 1,   /* a unit of modules' root summaries (roots.c) */
	CACHE_KIND_IMAGE = 2,   /* a host's finished executable (driver.c, image_key) */
	CACHE_KIND_TEST = 3,    /* the last passing suite's inputs (gyr test --affected) */
	CACHE_KIND_CHECK = 4,   /* successful check through async lowering */
	CACHE_KIND_ANDROID_DEX = 5,  /* compiled activity bridge */
	CACHE_KIND_ANDROID_APK = 6,  /* debug-signed APK */
};

/* What a line of the report says of a module (docs/cache.md §6). */
enum cache_verdict {
	CV_HIT,        /* its pass's result came from the cache */
	CV_MISS,       /* computed, and stored */
	CV_POISONED,   /* its entry failed the check: computed, and stored again */
	CV_UNCACHED,   /* computed, and not stored (the line says why) */
};

struct cache_stats {
	uint32_t hits, misses, poisoned, uncached, writes;
	uint64_t bytes_read, bytes_written;
};

struct cache_line {
	const char *module;
	enum cache_verdict v;
	const char *why;   /* CV_UNCACHED, CV_POISONED: the reason */
};

/* An open cache: one per compilation, its report in its own arena. */
struct ir_cache {
	char dir[CACHE_PATH_MAX];
	uint8_t tag[SHA256_LEN];   /* the compiler's identity (cache_open) */
	struct cache_stats stats;
	char last_error[CACHE_ERR_MAX];
	uint64_t tmp_seq;
	arena a;
	struct cache_line *lines;
	uint32_t nlines, caplines;
	uint32_t dropped;          /* lines past CACHE_REPORT_MAX */
};

/* Opens dir (made if missing) with the identity of the running compiler:
 * the format version, this file's build time and, when argv0 (or PATH)
 * finds the executable, its size, inode and modification time, so that a
 * rebuilt gyr never reads another's entries. 0, or -1 with last_error. */
int cache_open(struct ir_cache *c, const char *dir, const char *argv0);
void cache_close(struct ir_cache *c);

/* Successful diagnostic checks only. Executables and test results
 * always use the complete source text. */
struct source_file;
void cache_check_source(struct sha256 *hash, const struct source_file *f);

/* The key of a payload of the given kind: SHA-256 over the magic, the
 * version, the compiler's tag, the kind and the key material. */
void cache_key(const struct ir_cache *c, enum cache_kind kind, const void *material, size_t n,
	       uint8_t key[SHA256_LEN]);

/* 64 lowercase hex digits and a NUL. */
void cache_key_hex(const uint8_t key[SHA256_LEN], char hex[65]);

/* <dir>/<xx>/<hex>.mcache into buf; -1 if it does not fit. */
int cache_entry_path(const struct ir_cache *c, const uint8_t key[SHA256_LEN], char *buf,
		     size_t cap);

/* The payload stored under key, read into a; *payload and *len set on a
 * hit. CACHE_POISONED and CACHE_IO_ERR leave the reason in last_error. */
enum cache_status cache_lookup(struct ir_cache *c, arena *a, enum cache_kind kind,
			       const uint8_t key[SHA256_LEN], const uint8_t **payload, size_t *len);

/* Writes payload under key, atomically. 0, or -1 with last_error. */
int cache_store(struct ir_cache *c, enum cache_kind kind, const uint8_t key[SHA256_LEN],
		const uint8_t *payload, size_t len);

/* A line of the report; past CACHE_REPORT_MAX lines only counted. */
void cache_note(struct ir_cache *c, const char *module, enum cache_verdict v, const char *why);

/* ---- the byte coding ------------------------------------------------------ */

/* A buffer that grows by doubling in an arena. */
struct cache_buf {
	arena *a;
	uint8_t *b;
	size_t n, cap;
};

/* Room for more bytes; then cache_put_u_raw() writes without asking,
 * at most 10 bytes a value (a pass's inner loop). */
void cache_reserve(struct cache_buf *w, size_t more);
static inline void cache_put_u_raw(struct cache_buf *w, uint64_t v)
{
	while (v >= 0x80) {
		w->b[w->n++] = (uint8_t)(v | 0x80);
		v >>= 7;
	}
	w->b[w->n++] = (uint8_t)v;
}
static inline void cache_put_i_raw(struct cache_buf *w, int64_t v)
{
	cache_put_u_raw(w, ((uint64_t)v << 1) ^ (uint64_t)(v >> 63));
}
void cache_put_u(struct cache_buf *w, uint64_t v);          /* LEB128 */
void cache_put_i(struct cache_buf *w, int64_t v);           /* zigzag LEB128 */
void cache_put_str(struct cache_buf *w, const char *s);     /* NULL, or its bytes */
void cache_put_bytes(struct cache_buf *w, const void *p, size_t n);

/* A reader over a payload: a read past the end, or a value out of range,
 * sets bad and returns 0 (NULL), so a decoder checks bad once at the end. */
struct cache_rd {
	const uint8_t *b;
	size_t n, i;
	int bad;
};

uint64_t cache_get_u(struct cache_rd *r);
int64_t cache_get_i(struct cache_rd *r);
/* The string, NUL-terminated in a (interned by the caller if needed). */
const char *cache_get_str(struct cache_rd *r, arena *a);
void cache_get_bytes(struct cache_rd *r, void *p, size_t n);

const char *cache_status_str(enum cache_status st);

/* ---- keeping the directory small ------------------------------------------ */

/* What a directory keeps: max_bytes of entries (0: no cap), none unused
 * for more than max_days days (0: no limit). An entry's modification time
 * is its last use: cache_lookup() sets it on a hit. */
struct cache_policy {
	uint64_t max_bytes;
	uint32_t max_days;
};

/* What a prune or a clear did. */
struct cache_sweep {
	uint32_t kept, removed;
	uint64_t kept_bytes, removed_bytes;
};

/* The policy from GYR_CACHE_MAX (bytes, with K, M or G; 0: no cap) and
 * GYR_CACHE_DAYS (0: no limit), the defaults where unset. 0, or -1 with
 * the reason in err. */
int cache_policy_env(struct cache_policy *pol, char *err, size_t cap);

/* Removes from dir the entries pol does not keep, the least recently used
 * first, and temporaries older than CACHE_TMP_AGE. Only the cache's own
 * files (xx/<64 hex>.mcache, xx/.tmp.*) are touched. 0, or -1 with the
 * reason in err (what was removed is still in *s). */
int cache_prune(const char *dir, const struct cache_policy *pol, struct cache_sweep *s,
		char *err, size_t cap);

/* cache_prune(), at most once in CACHE_PRUNE_EVERY seconds for dir (its
 * stamp file, dir/pruned, says when it last ran): what a compilation
 * that wrote entries calls. 1 when it pruned, 0 when it was too soon. */
int cache_prune_auto(const char *dir, const struct cache_policy *pol, struct cache_sweep *s,
		     char *err, size_t cap);

/* Removes every entry and temporary of dir, its emptied xx/ directories,
 * its stamp, and dir itself when nothing else is left in it. */
int cache_clear(const char *dir, struct cache_sweep *s, char *err, size_t cap);

#endif
