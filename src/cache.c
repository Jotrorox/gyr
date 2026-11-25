/* Content-addressed IR cache implementation (Task 86, docs/cache.md). */

#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE

#include "cache.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* On-disk header layout (88 bytes, little-endian):
 *   [0..3]   magic "MCAC"
 *   [4..7]   version (u32)
 *   [8..11]  kind (u32: enum cache_entry_kind)
 *   [12..15] flags (u32, reserved = 0)
 *   [16..47] key[32] (SHA-256 content key, must match filename)
 *   [48..55] payload_len (u64)
 *   [56..87] payload_sha256[32] (SHA-256 over header[0..55] || payload)
 */
#define CACHE_HDR_DIGEST_PREFIX 56u

/* Structured module blob magic + header:
 *   [0..3]   "MBLB"
 *   [4..35]  interface_digest[32]
 *   [36..39] ir_len (u32)
 *   [40..43] summary_len (u32)
 *   [44..47] root_spec_len (u32)
 *   [48..]   ir_bytes || summary_bytes || root_spec_bytes
 */
#define CACHE_BLOB_MAGIC "MBLB"
#define CACHE_BLOB_HDR_LEN 48u

static void put_u32_le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void put_u64_le(uint8_t *p, uint64_t v)
{
	put_u32_le(p, (uint32_t)(v & 0xffffffffu));
	put_u32_le(p + 4, (uint32_t)(v >> 32));
}

static uint32_t get_u32_le(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}

static uint64_t get_u64_le(const uint8_t *p)
{
	return (uint64_t)get_u32_le(p) | ((uint64_t)get_u32_le(p + 4) << 32);
}

static void sha_u8(struct sha256 *s, uint8_t v)
{
	sha256_update(s, &v, 1);
}

static void sha_u32(struct sha256 *s, uint32_t v)
{
	uint8_t b[4];
	put_u32_le(b, v);
	sha256_update(s, b, sizeof b);
}

static void sha_u64(struct sha256 *s, uint64_t v)
{
	uint8_t b[8];
	put_u64_le(b, v);
	sha256_update(s, b, sizeof b);
}

static void sha_bytes(struct sha256 *s, const void *data, size_t len)
{
	sha_u64(s, (uint64_t)len);
	if (len > 0 && data)
		sha256_update(s, data, len);
}

static void set_err(struct ir_cache *c, const char *fmt, ...)
	__attribute__((format(printf, 2, 3)));

static void set_err(struct ir_cache *c, const char *fmt, ...)
{
	if (!c)
		return;
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(c->last_error, sizeof c->last_error, fmt, ap);
	va_end(ap);
	if (c->diag_fp)
		fprintf(c->diag_fp, "mote: cache: %s\n", c->last_error);
}

static int ensure_dir(const char *path)
{
	struct stat st;
	if (stat(path, &st) == 0)
		return S_ISDIR(st.st_mode) ? 0 : -1;
	if (mkdir(path, 0755) == 0)
		return 0;
	if (errno == EEXIST) {
		if (stat(path, &st) == 0 && S_ISDIR(st.st_mode))
			return 0;
	}
	return -1;
}

static int mkdir_p(const char *path)
{
	size_t len = strlen(path);
	if (len == 0 || len >= MOTE_CACHE_PATH_MAX)
		return -1;
	char buf[MOTE_CACHE_PATH_MAX];
	memcpy(buf, path, len + 1);
	while (len > 1 && buf[len - 1] == '/')
		buf[--len] = '\0';

	for (size_t i = 1; i < len; i++) {
		if (buf[i] == '/') {
			buf[i] = '\0';
			if (ensure_dir(buf) != 0)
				return -1;
			buf[i] = '/';
		}
	}
	return ensure_dir(buf);
}

static int write_all(int fd, const uint8_t *buf, size_t len)
{
	size_t off = 0;
	while (off < len) {
		ssize_t n = write(fd, buf + off, len - off);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (n == 0)
			return -1;
		off += (size_t)n;
	}
	return 0;
}

static int read_all(int fd, uint8_t *buf, size_t len)
{
	size_t off = 0;
	while (off < len) {
		ssize_t n = read(fd, buf + off, len - off);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (n == 0)
			return -1;
		off += (size_t)n;
	}
	return 0;
}

static int cmp_import_digest(const void *pa, const void *pb)
{
	const struct cache_import_digest *a = (const struct cache_import_digest *)pa;
	const struct cache_import_digest *b = (const struct cache_import_digest *)pb;
	const char *na = a->name ? a->name : "";
	const char *nb = b->name ? b->name : "";
	int c = strcmp(na, nb);
	if (c != 0)
		return c;
	return memcmp(a->digest, b->digest, SHA256_LEN);
}

static void compute_entry_integrity(const uint8_t hdr_prefix[CACHE_HDR_DIGEST_PREFIX],
				    const uint8_t *payload, uint64_t payload_len,
				    uint8_t out[SHA256_LEN])
{
	struct sha256 s;
	sha256_init(&s);
	sha256_update(&s, hdr_prefix, CACHE_HDR_DIGEST_PREFIX);
	if (payload_len > 0 && payload)
		sha256_update(&s, payload, (size_t)payload_len);
	sha256_final(&s, out);
}

int cache_open_dir(struct ir_cache *c, const char *cache_dir)
{
	if (!c || !cache_dir || !*cache_dir)
		return -1;
	memset(c, 0, sizeof *c);
	size_t len = strlen(cache_dir);
	while (len > 1 && cache_dir[len - 1] == '/')
		len--;
	if (len == 0 || len >= sizeof c->dir) {
		set_err(c, "cache directory path too long");
		return -1;
	}
	memcpy(c->dir, cache_dir, len);
	c->dir[len] = '\0';
	if (mkdir_p(c->dir) != 0) {
		set_err(c, "cannot create cache directory '%s': %s", c->dir, strerror(errno));
		return -1;
	}
	return 0;
}

int cache_open(struct ir_cache *c, const char *project_root)
{
	if (!c || !project_root || !*project_root)
		return -1;
	size_t rlen = strlen(project_root);
	while (rlen > 1 && project_root[rlen - 1] == '/')
		rlen--;
	char dir[MOTE_CACHE_PATH_MAX];
	int n;
	if (rlen == 1 && project_root[0] == '/')
		n = snprintf(dir, sizeof dir, "/.mote/cache");
	else
		n = snprintf(dir, sizeof dir, "%.*s/.mote/cache", (int)rlen, project_root);
	if (n < 0 || (size_t)n >= sizeof dir) {
		memset(c, 0, sizeof *c);
		set_err(c, "project root path too long");
		return -1;
	}
	return cache_open_dir(c, dir);
}

void cache_set_diag(struct ir_cache *c, FILE *fp)
{
	if (c)
		c->diag_fp = fp;
}

void cache_key_compute(const struct cache_key_input *in, uint8_t key_out[SHA256_LEN])
{
	struct sha256 s;
	sha256_init(&s);

	/* 1. Compiler version / ABI tag + format magic. */
	sha256_update(&s, MOTE_CACHE_MAGIC, MOTE_CACHE_MAGIC_LEN);
	sha_u32(&s, MOTE_CACHE_VERSION);
	if (in && in->compiler_tag) {
		sha_u8(&s, 1);
		sha_bytes(&s, in->compiler_tag, strlen(in->compiler_tag));
	} else {
		sha_u8(&s, 0);
	}

	/* 2. Module source bytes. */
	sha_bytes(&s, in ? in->source : NULL, in ? in->source_len : 0);

	/* 3. Canonically sorted imports' interface digests. */
	uint32_t nimp = (in && in->imports) ? in->nimports : 0;
	sha_u32(&s, nimp);
	if (nimp > 0) {
		struct cache_import_digest stack_buf[32];
		struct cache_import_digest *sorted = stack_buf;
		if (nimp > 32) {
			sorted = (struct cache_import_digest *)malloc(
				(size_t)nimp * sizeof *sorted);
			if (!sorted)
				abort();
		}
		memcpy(sorted, in->imports, (size_t)nimp * sizeof *sorted);
		qsort(sorted, nimp, sizeof *sorted, cmp_import_digest);
		for (uint32_t i = 0; i < nimp; i++) {
			const char *nm = sorted[i].name ? sorted[i].name : "";
			sha_bytes(&s, nm, strlen(nm));
			sha256_update(&s, sorted[i].digest, SHA256_LEN);
		}
		if (sorted != stack_buf)
			free(sorted);
	}

	/* 4. Target/host manifest digest. */
	if (in && in->target_digest) {
		sha_u8(&s, 1);
		sha256_update(&s, in->target_digest, SHA256_LEN);
	} else {
		sha_u8(&s, 0);
	}

	/* 5. mote.lock digest (explicit presence flag). */
	if (in && in->lock_digest) {
		sha_u8(&s, 1);
		sha256_update(&s, in->lock_digest, SHA256_LEN);
	} else {
		sha_u8(&s, 0);
	}

	/* 6. Optional caller root-pattern digest (per-root specialisations). */
	if (in && in->root_digest) {
		sha_u8(&s, 1);
		sha256_update(&s, in->root_digest, SHA256_LEN);
	} else {
		sha_u8(&s, 0);
	}

	sha256_final(&s, key_out);
}

void cache_root_pattern_digest(const char *callee, uint64_t root_mask, const void *extra,
			       size_t extra_len, uint8_t out[SHA256_LEN])
{
	struct sha256 s;
	sha256_init(&s);
	sha256_update(&s, "MROOT", 5);
	const char *nm = callee ? callee : "";
	sha_bytes(&s, nm, strlen(nm));
	sha_u64(&s, root_mask);
	sha_bytes(&s, extra, extra_len);
	sha256_final(&s, out);
}

void cache_key_hex(const uint8_t key[SHA256_LEN], char hex[65])
{
	static const char lut[] = "0123456789abcdef";
	for (size_t i = 0; i < SHA256_LEN; i++) {
		hex[2 * i] = lut[key[i] >> 4];
		hex[2 * i + 1] = lut[key[i] & 0x0fu];
	}
	hex[64] = '\0';
}

static int cache_fanout_dir(const struct ir_cache *c, const char hex[65], char *buf,
			    size_t buf_cap)
{
	int n = snprintf(buf, buf_cap, "%s/%c%c", c->dir, hex[0], hex[1]);
	return (n < 0 || (size_t)n >= buf_cap) ? -1 : 0;
}

int cache_entry_path(const struct ir_cache *c, const uint8_t key[SHA256_LEN], char *buf,
		     size_t buf_cap)
{
	if (!c || !key || !buf || buf_cap == 0)
		return -1;
	char hex[65];
	cache_key_hex(key, hex);
	int n = snprintf(buf, buf_cap, "%s/%c%c/%s.mcache", c->dir, hex[0], hex[1], hex);
	return (n < 0 || (size_t)n >= buf_cap) ? -1 : 0;
}

enum cache_status cache_get(struct ir_cache *c, arena *a, const uint8_t key[SHA256_LEN],
			    struct cache_entry *out)
{
	if (!c || !a || !key || !out)
		return CACHE_IO_ERR;
	memset(out, 0, sizeof *out);
	c->last_error[0] = '\0';

	char path[MOTE_CACHE_PATH_MAX];
	if (cache_entry_path(c, key, path, sizeof path) != 0) {
		set_err(c, "cache entry path overflow");
		return CACHE_IO_ERR;
	}

	int fd = open(path, O_RDONLY);
	if (fd < 0) {
		if (errno == ENOENT) {
			c->stats.misses++;
			return CACHE_MISS;
		}
		set_err(c, "cannot open cache entry '%s': %s", path, strerror(errno));
		return CACHE_IO_ERR;
	}

	struct stat st;
	if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
		close(fd);
		c->stats.poisoned++;
		set_err(c, "cache poisoned: '%s' is not a regular file", path);
		return CACHE_POISONED;
	}

	if (st.st_size < 0 || (uint64_t)st.st_size < MOTE_CACHE_HEADER_LEN) {
		close(fd);
		c->stats.poisoned++;
		set_err(c, "cache poisoned: '%s' truncated (%" PRId64 " bytes < %u header)",
			path, (int64_t)st.st_size, MOTE_CACHE_HEADER_LEN);
		return CACHE_POISONED;
	}

	uint64_t file_size = (uint64_t)st.st_size;
	if (file_size > MOTE_CACHE_MAX_ENTRY) {
		close(fd);
		c->stats.poisoned++;
		set_err(c, "cache poisoned: '%s' exceeds maximum entry size (%" PRIu64 " bytes)",
			path, file_size);
		return CACHE_POISONED;
	}

	uint8_t hdr[MOTE_CACHE_HEADER_LEN];
	if (read_all(fd, hdr, sizeof hdr) != 0) {
		close(fd);
		c->stats.poisoned++;
		set_err(c, "cache poisoned: '%s' short read on header", path);
		return CACHE_POISONED;
	}
	c->stats.bytes_read += sizeof hdr;

	if (memcmp(hdr, MOTE_CACHE_MAGIC, MOTE_CACHE_MAGIC_LEN) != 0) {
		close(fd);
		c->stats.poisoned++;
		set_err(c, "cache poisoned: '%s' bad magic (expected '%s')", path,
			MOTE_CACHE_MAGIC);
		return CACHE_POISONED;
	}

	uint32_t version = get_u32_le(hdr + 4);
	uint32_t kind = get_u32_le(hdr + 8);
	uint32_t flags = get_u32_le(hdr + 12);
	const uint8_t *file_key = hdr + 16;
	uint64_t payload_len = get_u64_le(hdr + 48);
	const uint8_t *file_digest = hdr + 56;

	if (version != MOTE_CACHE_VERSION) {
		close(fd);
		c->stats.poisoned++;
		set_err(c, "cache poisoned: '%s' version mismatch (got %u, want %u)", path,
			version, MOTE_CACHE_VERSION);
		return CACHE_POISONED;
	}

	if (kind < CACHE_KIND_MODULE_IR || kind > CACHE_KIND_ROOT_SPEC || flags != 0) {
		close(fd);
		c->stats.poisoned++;
		set_err(c, "cache poisoned: '%s' invalid header metadata (kind=%u, flags=%u)",
			path, kind, flags);
		return CACHE_POISONED;
	}

	if (payload_len != file_size - MOTE_CACHE_HEADER_LEN) {
		close(fd);
		c->stats.poisoned++;
		set_err(c,
			"cache poisoned: '%s' length mismatch (header=%" PRIu64
			", actual=%" PRIu64 ")",
			path, payload_len, file_size - MOTE_CACHE_HEADER_LEN);
		return CACHE_POISONED;
	}

	if (memcmp(file_key, key, SHA256_LEN) != 0) {
		close(fd);
		c->stats.poisoned++;
		set_err(c, "cache poisoned: '%s' embedded key does not match filename key", path);
		return CACHE_POISONED;
	}

	uint8_t *payload = NULL;
	if (payload_len > 0) {
		payload = (uint8_t *)arena_alloc(a, (size_t)payload_len);
		if (read_all(fd, payload, (size_t)payload_len) != 0) {
			close(fd);
			c->stats.poisoned++;
			set_err(c, "cache poisoned: '%s' truncated payload", path);
			return CACHE_POISONED;
		}
		c->stats.bytes_read += payload_len;
	}
	close(fd);

	uint8_t computed[SHA256_LEN];
	compute_entry_integrity(hdr, payload, payload_len, computed);
	if (memcmp(computed, file_digest, SHA256_LEN) != 0) {
		c->stats.poisoned++;
		set_err(c,
			"cache poisoned: '%s' SHA-256 integrity mismatch; discarding and recomputing",
			path);
		return CACHE_POISONED;
	}

	out->version = version;
	out->kind = kind;
	memcpy(out->key, file_key, SHA256_LEN);
	memcpy(out->payload_sha256, file_digest, SHA256_LEN);
	out->payload_len = payload_len;
	out->payload = payload;

	c->stats.hits++;
	return CACHE_HIT;
}

int cache_put(struct ir_cache *c, const struct cache_entry *entry)
{
	if (!c || !entry)
		return -1;
	c->last_error[0] = '\0';

	uint32_t kind = entry->kind ? entry->kind : CACHE_KIND_MODULE_IR;
	if (kind < CACHE_KIND_MODULE_IR || kind > CACHE_KIND_ROOT_SPEC) {
		set_err(c, "invalid cache entry kind %u", kind);
		return -1;
	}
	if (entry->payload_len > 0 && !entry->payload) {
		set_err(c, "NULL payload with non-zero length");
		return -1;
	}
	if (entry->payload_len > MOTE_CACHE_MAX_ENTRY - MOTE_CACHE_HEADER_LEN) {
		set_err(c, "cache entry payload exceeds maximum size");
		return -1;
	}

	char hex[65];
	cache_key_hex(entry->key, hex);

	char sub[MOTE_CACHE_PATH_MAX];
	if (cache_fanout_dir(c, hex, sub, sizeof sub) != 0) {
		set_err(c, "cache fan-out path overflow");
		return -1;
	}
	if (ensure_dir(sub) != 0) {
		set_err(c, "cannot create cache subdir '%s': %s", sub, strerror(errno));
		return -1;
	}

	char final_path[MOTE_CACHE_PATH_MAX];
	if (cache_entry_path(c, entry->key, final_path, sizeof final_path) != 0) {
		set_err(c, "cache final path overflow");
		return -1;
	}

	uint8_t hdr[MOTE_CACHE_HEADER_LEN];
	memcpy(hdr, MOTE_CACHE_MAGIC, MOTE_CACHE_MAGIC_LEN);
	put_u32_le(hdr + 4, MOTE_CACHE_VERSION);
	put_u32_le(hdr + 8, kind);
	put_u32_le(hdr + 12, 0u);
	memcpy(hdr + 16, entry->key, SHA256_LEN);
	put_u64_le(hdr + 48, entry->payload_len);
	compute_entry_integrity(hdr, entry->payload, entry->payload_len, hdr + 56);

	/* Create a unique sibling temporary file in the same directory for atomic rename. */
	char tmp_path[MOTE_CACHE_PATH_MAX];
	int fd = -1;
	unsigned long pid = (unsigned long)getpid();
	for (unsigned attempt = 0; attempt < 64; attempt++) {
		uint64_t seq = ++c->tmp_seq;
		int n = snprintf(tmp_path, sizeof tmp_path, "%s/.tmp.%.16s.%lu.%" PRIu64, sub, hex,
				 pid, seq);
		if (n < 0 || (size_t)n >= sizeof tmp_path) {
			set_err(c, "cache temp path overflow");
			return -1;
		}
		fd = open(tmp_path, O_WRONLY | O_CREAT | O_EXCL, 0644);
		if (fd >= 0)
			break;
		if (errno != EEXIST) {
			set_err(c, "cannot create temp cache file '%s': %s", tmp_path,
				strerror(errno));
			return -1;
		}
	}
	if (fd < 0) {
		set_err(c, "could not allocate unique temp file in '%s'", sub);
		return -1;
	}

	if (write_all(fd, hdr, sizeof hdr) != 0 ||
	    (entry->payload_len > 0 &&
	     write_all(fd, entry->payload, (size_t)entry->payload_len) != 0)) {
		int saved = errno;
		close(fd);
		unlink(tmp_path);
		set_err(c, "write failed for '%s': %s", tmp_path, strerror(saved));
		return -1;
	}

	if (close(fd) != 0) {
		int saved = errno;
		unlink(tmp_path);
		set_err(c, "close failed for '%s': %s", tmp_path, strerror(saved));
		return -1;
	}

	if (rename(tmp_path, final_path) != 0) {
		int saved = errno;
		unlink(tmp_path);
		set_err(c, "atomic rename '%s' -> '%s' failed: %s", tmp_path, final_path,
			strerror(saved));
		return -1;
	}

	c->stats.writes++;
	c->stats.bytes_written += sizeof hdr + entry->payload_len;
	return 0;
}

int cache_remove(struct ir_cache *c, const uint8_t key[SHA256_LEN])
{
	if (!c || !key)
		return -1;
	char path[MOTE_CACHE_PATH_MAX];
	if (cache_entry_path(c, key, path, sizeof path) != 0)
		return -1;
	if (unlink(path) != 0 && errno != ENOENT) {
		set_err(c, "cannot remove cache entry '%s': %s", path, strerror(errno));
		return -1;
	}
	return 0;
}

uint8_t *cache_blob_encode(arena *a, const struct cache_module_blob *blob, size_t *out_len)
{
	if (!a || !blob || !out_len)
		return NULL;
	size_t total = CACHE_BLOB_HDR_LEN + (size_t)blob->ir_len + (size_t)blob->summary_len +
		       (size_t)blob->root_spec_len;
	uint8_t *buf = (uint8_t *)arena_alloc(a, total);
	memcpy(buf, CACHE_BLOB_MAGIC, 4);
	memcpy(buf + 4, blob->interface_digest, SHA256_LEN);
	put_u32_le(buf + 36, blob->ir_len);
	put_u32_le(buf + 40, blob->summary_len);
	put_u32_le(buf + 44, blob->root_spec_len);

	size_t off = CACHE_BLOB_HDR_LEN;
	if (blob->ir_len > 0 && blob->ir_bytes) {
		memcpy(buf + off, blob->ir_bytes, blob->ir_len);
		off += blob->ir_len;
	}
	if (blob->summary_len > 0 && blob->summary_bytes) {
		memcpy(buf + off, blob->summary_bytes, blob->summary_len);
		off += blob->summary_len;
	}
	if (blob->root_spec_len > 0 && blob->root_spec_bytes) {
		memcpy(buf + off, blob->root_spec_bytes, blob->root_spec_len);
		off += blob->root_spec_len;
	}
	*out_len = total;
	return buf;
}

int cache_blob_decode(const uint8_t *buf, size_t len, struct cache_module_blob *out)
{
	if (!buf || !out || len < CACHE_BLOB_HDR_LEN)
		return -1;
	if (memcmp(buf, CACHE_BLOB_MAGIC, 4) != 0)
		return -1;
	uint32_t ir_len = get_u32_le(buf + 36);
	uint32_t sum_len = get_u32_le(buf + 40);
	uint32_t spec_len = get_u32_le(buf + 44);
	uint64_t need = (uint64_t)CACHE_BLOB_HDR_LEN + ir_len + sum_len + spec_len;
	if (need != (uint64_t)len)
		return -1;

	memset(out, 0, sizeof *out);
	memcpy(out->interface_digest, buf + 4, SHA256_LEN);
	size_t off = CACHE_BLOB_HDR_LEN;
	out->ir_len = ir_len;
	out->ir_bytes = ir_len ? buf + off : NULL;
	off += ir_len;
	out->summary_len = sum_len;
	out->summary_bytes = sum_len ? buf + off : NULL;
	off += sum_len;
	out->root_spec_len = spec_len;
	out->root_spec_bytes = spec_len ? buf + off : NULL;
	return 0;
}

const char *cache_status_str(enum cache_status st)
{
	switch (st) {
	case CACHE_HIT:
		return "hit";
	case CACHE_MISS:
		return "miss";
	case CACHE_POISONED:
		return "poisoned";
	case CACHE_IO_ERR:
		return "io_error";
	}
	return "unknown";
}

const char *cache_last_error(const struct ir_cache *c)
{
	return c ? c->last_error : "";
}
