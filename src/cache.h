#ifndef MOTE_CACHE_H
#define MOTE_CACHE_H

/* Content-addressed IR cache (Task 86, docs/cache.md).
 *
 * Stores compiled per-module IR, interface summaries, and per-caller
 * root-pattern specialisations under <project_root>/.mote/cache/<xx>/<key>.mcache.
 *
 * Every entry is addressed by the SHA-256 of its canonical inputs:
 *   - compiler ABI/format tag (MOTE_CACHE_MAGIC + MOTE_CACHE_VERSION)
 *   - module source bytes
 *   - canonically sorted imports' interface digests
 *   - target/host manifest digest
 *   - mote.lock digest (if present)
 *   - optional caller root-pattern digest (for per-root specialisations)
 *
 * Integrity / tamper detection:
 *   Each on-disk entry stores an explicit header + SHA-256 digest over
 *   (header_prefix || payload). cache_get() verifies magic, version, flags,
 *   exact file length, embedded key vs requested key, and recomputes the
 *   SHA-256 integrity digest. Any mismatch (1-bit flip, truncation, wrong
 *   magic/version, renamed file) returns CACHE_POISONED with a diagnostic so
 *   the compiler discards the entry and recomputes cleanly.
 *
 * Concurrency:
 *   cache_put() writes into a unique sibling temporary file in the same
 *   fan-out directory and publishes it with POSIX rename(), so concurrent
 *   builds never observe partial files. */

#include "arena.h"
#include "sha256.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define MOTE_CACHE_MAGIC      "MCAC"
#define MOTE_CACHE_MAGIC_LEN  4u
#define MOTE_CACHE_VERSION    1u
#define MOTE_CACHE_HEADER_LEN 88u
#define MOTE_CACHE_PATH_MAX   4096u
#define MOTE_CACHE_ERR_MAX    512u
#define MOTE_CACHE_MAX_ENTRY  (64u * 1024u * 1024u) /* 64 MiB safety cap */

enum cache_status {
	CACHE_HIT = 0,
	CACHE_MISS = 1,
	CACHE_POISONED = 2,
	CACHE_IO_ERR = 3,
};

enum cache_entry_kind {
	CACHE_KIND_MODULE_IR = 1,
	CACHE_KIND_SUMMARY = 2,
	CACHE_KIND_ROOT_SPEC = 3,
};

/* One imported module's public interface digest (public declarations & types). */
struct cache_import_digest {
	const char *name;
	uint8_t digest[SHA256_LEN];
};

/* Inputs hashed by cache_key_compute(). */
struct cache_key_input {
	const uint8_t *source;
	size_t source_len;

	const struct cache_import_digest *imports;
	uint32_t nimports;

	const uint8_t *target_digest; /* SHA256_LEN bytes, or NULL */
	const uint8_t *lock_digest;   /* SHA256_LEN bytes (mote.lock), or NULL if absent */
	const uint8_t *root_digest;   /* SHA256_LEN bytes (caller root pattern), or NULL */

	const char *compiler_tag;     /* optional extra ABI/compiler tag, or NULL */
};

/* On-disk / in-memory cache entry.
 * For cache_put(): set kind, key, payload, payload_len (version and
 * payload_sha256 are computed automatically if left zero).
 * For cache_get(): populated on CACHE_HIT with payload allocated in arena a. */
struct cache_entry {
	uint32_t version;
	uint32_t kind;
	uint8_t key[SHA256_LEN];
	uint8_t payload_sha256[SHA256_LEN];
	uint64_t payload_len;
	const uint8_t *payload;
};

/* Structured module payload bundling serialized module IR, interface summary,
 * and optional root-specialisation metadata into a single byte blob. */
struct cache_module_blob {
	uint8_t interface_digest[SHA256_LEN];
	const uint8_t *ir_bytes;
	uint32_t ir_len;
	const uint8_t *summary_bytes;
	uint32_t summary_len;
	const uint8_t *root_spec_bytes;
	uint32_t root_spec_len;
};

/* Cumulative cache telemetry. */
struct cache_stats {
	uint64_t hits;
	uint64_t misses;
	uint64_t poisoned;
	uint64_t writes;
	uint64_t bytes_read;
	uint64_t bytes_written;
};

/* Handle to an open content-addressed cache directory. */
struct ir_cache {
	char dir[MOTE_CACHE_PATH_MAX];
	struct cache_stats stats;
	char last_error[MOTE_CACHE_ERR_MAX];
	FILE *diag_fp; /* optional warning stream for poisoning/IO diagnostics */
	uint64_t tmp_seq;
};

/* Opens (and creates if needed) <project_root>/.mote/cache/.
 * Returns 0 on success, -1 on I/O or path error. */
int cache_open(struct ir_cache *c, const char *project_root);

/* Opens (and creates if needed) an explicit cache directory path.
 * Returns 0 on success, -1 on I/O or path error. */
int cache_open_dir(struct ir_cache *c, const char *cache_dir);

/* Configures an optional diagnostic stream (NULL disables printing; last_error
 * is always populated regardless). */
void cache_set_diag(struct ir_cache *c, FILE *fp);

/* Computes the deterministic 32-byte SHA-256 cache key for in.
 * Imports are canonically sorted internally so caller order does not matter. */
void cache_key_compute(const struct cache_key_input *in, uint8_t key_out[SHA256_LEN]);

/* Helper: computes a SHA-256 digest of a caller's root specialisation pattern
 * (callee symbol name, root bitmask, and optional extra specialisation bytes). */
void cache_root_pattern_digest(const char *callee, uint64_t root_mask, const void *extra,
			       size_t extra_len, uint8_t out[SHA256_LEN]);

/* Formats a 32-byte key as 64 lowercase hex characters + NUL. */
void cache_key_hex(const uint8_t key[SHA256_LEN], char hex[65]);

/* Formats the on-disk path <dir>/<xx>/<key>.mcache into buf.
 * Returns 0 on success, -1 if the buffer is too small. */
int cache_entry_path(const struct ir_cache *c, const uint8_t key[SHA256_LEN], char *buf,
		     size_t buf_cap);

/* Looks up key in c.
 * - CACHE_HIT: populates *out (payload allocated in a) and updates stats.
 * - CACHE_MISS: entry does not exist on disk.
 * - CACHE_POISONED: file exists but failed magic/version/length/key/SHA-256
 *   verification; c->last_error describes the exact failure.
 * - CACHE_IO_ERR: unexpected OS I/O error. */
enum cache_status cache_get(struct ir_cache *c, arena *a, const uint8_t key[SHA256_LEN],
			    struct cache_entry *out);

/* Atomically writes entry into c via sibling temporary file + rename().
 * Returns 0 on success, -1 on error (with c->last_error set). */
int cache_put(struct ir_cache *c, const struct cache_entry *entry);

/* Removes a single cached entry if present. Returns 0 on success or missing, -1 on error. */
int cache_remove(struct ir_cache *c, const uint8_t key[SHA256_LEN]);

/* Encodes/decodes a structured cache_module_blob to/from a flat payload buffer.
 * cache_blob_decode() returns 0 on valid input, -1 if malformed/truncated. */
uint8_t *cache_blob_encode(arena *a, const struct cache_module_blob *blob, size_t *out_len);
int cache_blob_decode(const uint8_t *buf, size_t len, struct cache_module_blob *out);

/* Human-readable status string and last diagnostic message. */
const char *cache_status_str(enum cache_status st);
const char *cache_last_error(const struct ir_cache *c);

#endif
