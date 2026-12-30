/* The content-addressed cache's store and byte coding (docs/cache.md §2,
 * §4, §5). */

#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE

#include "cache.h"
#include "diag.h"
#include "path.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* A whole-line // comment cannot be inside a Gyr literal. Retain its
 * width since program and shader engines can inspect byte offsets. */
void cache_check_source(struct sha256 *hash, const struct source_file *f)
{
	uint32_t from = 0;
	if (f->gyr) {
		for (uint32_t i = 0; i < f->nlines; i++) {
			uint32_t a = f->line_starts[i];
			uint32_t b = i + 1 < f->nlines ? f->line_starts[i + 1] - 1 : f->len;
			while (a < b && (f->text[a] == ' ' || f->text[a] == '\t'))
				a++;
			if (b - a >= 2 && f->text[a] == '/' && f->text[a + 1] == '/') {
				sha256_update(hash, f->text + from, a + 2 - from);
				uint32_t width = b - a;
				sha256_update(hash, &width, sizeof width);
				from = b;
			}
		}
	}
	sha256_update(hash, f->text + from, f->len - from);
}

/* The header (88 bytes, little-endian):
 *   [0..3]   magic "MCAC"
 *   [4..7]   version
 *   [8..11]  kind (enum cache_kind)
 *   [12..15] flags, 0
 *   [16..47] the key, as the file is named
 *   [48..55] the payload's length
 *   [56..87] SHA-256 of header[0..55] and the payload */
#define HDR_DIGESTED 56u

static void put32(uint8_t *p, uint32_t v)
{
	for (int i = 0; i < 4; i++)
		p[i] = (uint8_t)(v >> (8 * i));
}

static void put64(uint8_t *p, uint64_t v)
{
	put32(p, (uint32_t)v);
	put32(p + 4, (uint32_t)(v >> 32));
}

static uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t get64(const uint8_t *p)
{
	return (uint64_t)get32(p) | (uint64_t)get32(p + 4) << 32;
}

static void set_err(struct ir_cache *c, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static void set_err(struct ir_cache *c, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(c->last_error, sizeof c->last_error, fmt, ap);
	va_end(ap);
}

static int ensure_dir(const char *path)
{
	struct stat st;
	if (stat(path, &st) == 0)
		return S_ISDIR(st.st_mode) ? 0 : -1;
	if (mkdir(path, 0755) == 0)
		return 0;
	return errno == EEXIST && stat(path, &st) == 0 && S_ISDIR(st.st_mode) ? 0 : -1;
}

static int mkdir_p(const char *path)
{
	char buf[CACHE_PATH_MAX];
	size_t len = strlen(path);
	if (len == 0 || len >= sizeof buf)
		return -1;
	memcpy(buf, path, len + 1);
	while (len > 1 && buf[len - 1] == '/')
		buf[--len] = 0;
	for (size_t i = 1; i < len; i++)
		if (buf[i] == '/') {
			buf[i] = 0;
			if (ensure_dir(buf) != 0)
				return -1;
			buf[i] = '/';
		}
	return ensure_dir(buf);
}

static int write_all(int fd, const uint8_t *b, size_t n)
{
	while (n) {
		ssize_t k = write(fd, b, n);
		if (k < 0 && errno == EINTR)
			continue;
		if (k <= 0)
			return -1;
		b += k;
		n -= (size_t)k;
	}
	return 0;
}

static int read_all(int fd, uint8_t *b, size_t n)
{
	while (n) {
		ssize_t k = read(fd, b, n);
		if (k < 0 && errno == EINTR)
			continue;
		if (k <= 0)
			return -1;
		b += k;
		n -= (size_t)k;
	}
	return 0;
}

static void digest(const uint8_t hdr[HDR_DIGESTED], const uint8_t *payload, size_t n,
		   uint8_t out[SHA256_LEN])
{
	struct sha256 s;
	sha256_init(&s);
	sha256_update(&s, hdr, HDR_DIGESTED);
	if (n)
		sha256_update(&s, payload, n);
	sha256_final(&s, out);
}

/* The executable gyr runs as: argv0 when it names a path, else the first
 * PATH entry that holds it. 0 when found, with its stat in *st. */
static int find_exe(const char *argv0, struct stat *st)
{
#ifdef _WIN32
	/* argv0 when it names the file, else the module's own path: argv0 is
	 * as typed, often without its .exe */
	char self[CACHE_PATH_MAX];
	if (argv0 && (strchr(argv0, '/') || strchr(argv0, '\\')) && stat(argv0, st) == 0 &&
	    S_ISREG(st->st_mode))
		return 0;
	if (gyr_exe_path(self, sizeof self) == 0)
		return stat(self, st);
	return -1;
#else
	if (!argv0 || !*argv0)
		return -1;
	if (strchr(argv0, '/'))
		return stat(argv0, st);
	char probe[CACHE_PATH_MAX];
	return path_executable(argv0, probe, sizeof probe) ? stat(probe, st) : -1;
#endif
}

int cache_open(struct ir_cache *c, const char *dir, const char *argv0)
{
	memset(c, 0, sizeof *c);
	size_t len = dir ? strlen(dir) : 0;
	while (len > 1 && dir[len - 1] == '/')
		len--;
	if (len == 0 || len + 80 >= sizeof c->dir) {   /* room for /xx/<64>.mcache and a temp name */
		set_err(c, "the cache directory's path is empty or longer than CACHE_PATH_MAX (%u)",
			CACHE_PATH_MAX);
		return -1;
	}
	memcpy(c->dir, dir, len);
	c->dir[len] = 0;
	if (mkdir_p(c->dir) != 0) {
		set_err(c, "cannot make the cache directory '%s': %s", c->dir, strerror(errno));
		return -1;
	}
	/* the compiler's identity (§2) */
	struct cache_buf w = {.a = &c->a};
	cache_put_u(&w, CACHE_VERSION);
	cache_put_str(&w, __DATE__ " " __TIME__);
	struct stat st;
	if (find_exe(argv0, &st) == 0) {
		cache_put_u(&w, (uint64_t)st.st_size);
		cache_put_u(&w, (uint64_t)st.st_ino);
		cache_put_u(&w, (uint64_t)st.st_mtime);
#if defined(__APPLE__)
		cache_put_u(&w, (uint64_t)st.st_mtimespec.tv_nsec);
#elif defined(_WIN32)
		cache_put_u(&w, 0);   /* the UCRT's stat has whole seconds */
#else
		cache_put_u(&w, (uint64_t)st.st_mtim.tv_nsec);
#endif
	}
	sha256(w.b, w.n, c->tag);
	return 0;
}

void cache_close(struct ir_cache *c)
{
	arena_free(&c->a);
	c->lines = NULL;
	c->nlines = c->caplines = 0;
}

void cache_key(const struct ir_cache *c, enum cache_kind kind, const void *material, size_t n,
	       uint8_t key[SHA256_LEN])
{
	struct sha256 s;
	uint8_t b[8];
	sha256_init(&s);
	sha256_update(&s, CACHE_MAGIC, 4);
	put32(b, CACHE_VERSION);
	put32(b + 4, (uint32_t)kind);
	sha256_update(&s, b, 8);
	sha256_update(&s, c->tag, SHA256_LEN);
	put64(b, (uint64_t)n);
	sha256_update(&s, b, 8);
	if (n)
		sha256_update(&s, material, n);
	sha256_final(&s, key);
}

void cache_key_hex(const uint8_t key[SHA256_LEN], char hex[65])
{
	static const char lut[] = "0123456789abcdef";
	for (int i = 0; i < SHA256_LEN; i++) {
		hex[2 * i] = lut[key[i] >> 4];
		hex[2 * i + 1] = lut[key[i] & 15];
	}
	hex[64] = 0;
}

int cache_entry_path(const struct ir_cache *c, const uint8_t key[SHA256_LEN], char *buf,
		     size_t cap)
{
	char hex[65];
	cache_key_hex(key, hex);
	int n = snprintf(buf, cap, "%s/%c%c/%s.mcache", c->dir, hex[0], hex[1], hex);
	return n < 0 || (size_t)n >= cap ? -1 : 0;
}

enum cache_status cache_lookup(struct ir_cache *c, arena *a, enum cache_kind kind,
			       const uint8_t key[SHA256_LEN], const uint8_t **payload, size_t *len)
{
	char path[CACHE_PATH_MAX + 128];
	*payload = NULL;
	*len = 0;
	c->last_error[0] = 0;
	if (cache_entry_path(c, key, path, sizeof path) != 0) {
		set_err(c, "the entry's path is longer than CACHE_PATH_MAX (%u)", CACHE_PATH_MAX);
		return CACHE_IO_ERR;
	}
	int fd = open(path, O_RDONLY);
	if (fd < 0) {
		if (errno == ENOENT)
			return CACHE_MISS;
#ifdef _WIN32
		/* Windows opens no directory: what fstat finds below elsewhere */
		struct stat dst;
		if (stat(path, &dst) == 0 && !S_ISREG(dst.st_mode)) {
			set_err(c, "%s: not a regular file", path);
			return CACHE_POISONED;
		}
#endif
		set_err(c, "cannot open '%s': %s", path, strerror(errno));
		return CACHE_IO_ERR;
	}
	struct stat st;
	uint8_t hdr[CACHE_HEADER_LEN];
	const char *why = NULL;
	uint64_t size = 0, plen = 0;
	if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode))
		why = "not a regular file";
	else if ((size = (uint64_t)st.st_size) < CACHE_HEADER_LEN)
		why = "shorter than its header";
	else if (size > CACHE_MAX_ENTRY)
		why = "longer than CACHE_MAX_ENTRY";
	else if (read_all(fd, hdr, sizeof hdr) != 0)
		why = "its header cannot be read";
	else if (memcmp(hdr, CACHE_MAGIC, 4) != 0)
		why = "its magic is wrong";
	else if (get32(hdr + 4) != CACHE_VERSION)
		why = "another version wrote it";
	else if (get32(hdr + 8) != (uint32_t)kind || get32(hdr + 12) != 0)
		why = "its kind or flags are wrong";
	else if ((plen = get64(hdr + 48)) != size - CACHE_HEADER_LEN)
		why = "its length is not the header's";
	else if (memcmp(hdr + 16, key, SHA256_LEN) != 0)
		why = "its key is not its name";
	uint8_t *b = NULL;
	if (!why && plen) {
		b = arena_alloc(a, (size_t)plen);
		if (read_all(fd, b, (size_t)plen) != 0)
			why = "its payload cannot be read";
	}
	if (!why)
		futimens(fd, NULL);   /* its last use, for cache_prune(); a read-only cache keeps the old */
	close(fd);
	if (!why) {
		uint8_t d[SHA256_LEN];
		digest(hdr, b, (size_t)plen, d);
		if (memcmp(d, hdr + 56, SHA256_LEN) != 0)
			why = "its SHA-256 does not match its contents";
	}
	if (why) {
		set_err(c, "%s: %s", path, why);
		return CACHE_POISONED;
	}
	c->stats.bytes_read += size;
	*payload = b;
	*len = (size_t)plen;
	return CACHE_HIT;
}

int cache_store(struct ir_cache *c, enum cache_kind kind, const uint8_t key[SHA256_LEN],
		const uint8_t *payload, size_t len)
{
	char hex[65], sub[CACHE_PATH_MAX + 128], final[CACHE_PATH_MAX + 128],
		tmp[CACHE_PATH_MAX + 256];
	c->last_error[0] = 0;
	if (len > CACHE_MAX_ENTRY - CACHE_HEADER_LEN) {
		set_err(c, "an entry of %zu bytes is longer than CACHE_MAX_ENTRY (%u)", len,
			CACHE_MAX_ENTRY);
		return -1;
	}
	cache_key_hex(key, hex);
	snprintf(sub, sizeof sub, "%s/%c%c", c->dir, hex[0], hex[1]);
	if (ensure_dir(sub) != 0) {
		set_err(c, "cannot make '%s': %s", sub, strerror(errno));
		return -1;
	}
	cache_entry_path(c, key, final, sizeof final);
	uint8_t hdr[CACHE_HEADER_LEN];
	memcpy(hdr, CACHE_MAGIC, 4);
	put32(hdr + 4, CACHE_VERSION);
	put32(hdr + 8, (uint32_t)kind);
	put32(hdr + 12, 0);
	memcpy(hdr + 16, key, SHA256_LEN);
	put64(hdr + 48, (uint64_t)len);
	digest(hdr, payload, len, hdr + 56);
	int fd = -1;
	for (int attempt = 0; attempt < 64 && fd < 0; attempt++) {
		snprintf(tmp, sizeof tmp, "%s/.tmp.%.16s.%ld.%" PRIu64, sub, hex, (long)getpid(),
			 ++c->tmp_seq);
		fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL, 0644);
		if (fd < 0 && errno != EEXIST) {
			set_err(c, "cannot make '%s': %s", tmp, strerror(errno));
			return -1;
		}
	}
	if (fd < 0) {
		set_err(c, "no free temporary name in '%s'", sub);
		return -1;
	}
	int bad = write_all(fd, hdr, sizeof hdr) != 0 || (len && write_all(fd, payload, len) != 0);
	if (close(fd) != 0)
		bad = 1;
	if (bad || rename(tmp, final) != 0) {
		set_err(c, "cannot write '%s': %s", final, strerror(errno));
		unlink(tmp);
		return -1;
	}
	c->stats.writes++;
	c->stats.bytes_written += sizeof hdr + len;
	return 0;
}

void cache_note(struct ir_cache *c, const char *module, enum cache_verdict v, const char *why)
{
	switch (v) {
	case CV_HIT: c->stats.hits++; break;
	case CV_MISS: c->stats.misses++; break;
	case CV_POISONED: c->stats.poisoned++; break;
	case CV_UNCACHED: c->stats.uncached++; break;
	}
	if (c->nlines == CACHE_REPORT_MAX) {
		c->dropped++;
		return;
	}
	if (c->nlines == c->caplines) {   /* doubled in the cache's arena */
		uint32_t cap = c->caplines ? 2 * c->caplines : 64;
		struct cache_line *l = arena_alloc(&c->a, cap * sizeof *l);
		if (c->nlines)
			memcpy(l, c->lines, c->nlines * sizeof *l);
		c->lines = l;
		c->caplines = cap;
	}
	struct cache_line *l = &c->lines[c->nlines++];
	l->module = arena_strndup(&c->a, module, strlen(module));
	l->v = v;
	l->why = why ? arena_strndup(&c->a, why, strlen(why)) : NULL;
}

/* ---- the byte coding ------------------------------------------------------ */

void cache_reserve(struct cache_buf *w, size_t more)
{
	if (w->n + more <= w->cap)
		return;
	size_t cap = w->cap ? w->cap : 256;
	while (cap < w->n + more)
		cap *= 2;
	uint8_t *b = arena_alloc(w->a, cap);
	if (w->n)
		memcpy(b, w->b, w->n);
	w->b = b;
	w->cap = cap;
}

void cache_put_u(struct cache_buf *w, uint64_t v)
{
	cache_reserve(w, 10);
	cache_put_u_raw(w, v);
}

void cache_put_i(struct cache_buf *w, int64_t v)
{
	cache_put_u(w, ((uint64_t)v << 1) ^ (uint64_t)(v >> 63));
}

void cache_put_bytes(struct cache_buf *w, const void *p, size_t n)
{
	cache_reserve(w, n);
	if (n)
		memcpy(w->b + w->n, p, n);
	w->n += n;
}

void cache_put_str(struct cache_buf *w, const char *s)
{
	if (!s) {
		cache_put_u(w, 0);
		return;
	}
	size_t n = strlen(s);
	cache_put_u(w, n + 1);
	cache_put_bytes(w, s, n);
}

uint64_t cache_get_u(struct cache_rd *r)
{
	uint64_t v = 0;
	for (int shift = 0; shift < 64; shift += 7) {
		if (r->i >= r->n) {
			r->bad = 1;
			return 0;
		}
		uint8_t b = r->b[r->i++];
		v |= (uint64_t)(b & 0x7f) << shift;
		if (!(b & 0x80))
			return v;
	}
	r->bad = 1;
	return 0;
}

int64_t cache_get_i(struct cache_rd *r)
{
	uint64_t u = cache_get_u(r);
	return (int64_t)(u >> 1) ^ -(int64_t)(u & 1);
}

void cache_get_bytes(struct cache_rd *r, void *p, size_t n)
{
	if (r->bad || n > r->n - r->i) {
		r->bad = 1;
		memset(p, 0, n);
		return;
	}
	memcpy(p, r->b + r->i, n);
	r->i += n;
}

const char *cache_get_str(struct cache_rd *r, arena *a)
{
	uint64_t n = cache_get_u(r);
	if (r->bad || n == 0)
		return NULL;
	n--;
	if (n > CACHE_STR_MAX || n > r->n - r->i) {
		r->bad = 1;
		return NULL;
	}
	const char *s = arena_strndup(a, (const char *)r->b + r->i, (size_t)n);
	r->i += (size_t)n;
	return s;
}

const char *cache_status_str(enum cache_status st)
{
	switch (st) {
	case CACHE_HIT: return "hit";
	case CACHE_MISS: return "miss";
	case CACHE_POISONED: return "poisoned";
	case CACHE_IO_ERR: return "io error";
	}
	return "?";
}

/* ---- keeping the directory small (docs/toolchain.md) ------------------------ */

static void err_set(char *err, size_t cap, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

static void err_set(char *err, size_t cap, const char *fmt, ...)
{
	if (!err || !cap)
		return;
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(err, cap, fmt, ap);
	va_end(ap);
}

/* A size: digits, then K, M or G (powers of 1024), with an optional B. */
static int parse_size(const char *v, uint64_t *out)
{
	uint64_t n = 0;
	const char *s = v;
	if (*s < '0' || *s > '9')
		return -1;
	for (; *s >= '0' && *s <= '9'; s++) {
		if (n > (UINT64_MAX - 9) / 10)
			return -1;
		n = n * 10 + (uint64_t)(*s - '0');
	}
	unsigned shift = 0;
	switch (*s) {
	case 'k': case 'K': shift = 10; s++; break;
	case 'm': case 'M': shift = 20; s++; break;
	case 'g': case 'G': shift = 30; s++; break;
	}
	if (*s == 'b' || *s == 'B')
		s++;
	if (*s || (shift && n > (UINT64_MAX >> shift)))
		return -1;
	*out = n << shift;
	return 0;
}

int cache_policy_env(struct cache_policy *pol, char *err, size_t cap)
{
	pol->max_bytes = CACHE_SIZE_DEFAULT;
	pol->max_days = CACHE_DAYS_DEFAULT;
	const char *v = getenv("GYR_CACHE_MAX");
	if (v && *v && parse_size(v, &pol->max_bytes) != 0) {
		err_set(err, cap, "GYR_CACHE_MAX='%s' is not a size (bytes, or a number with K, M or G; "
			"0: no cap)", v);
		return -1;
	}
	v = getenv("GYR_CACHE_DAYS");
	if (v && *v) {
		uint64_t d;
		if (parse_size(v, &d) != 0 || d > 100000 || strpbrk(v, "kKmMgGbB")) {
			err_set(err, cap, "GYR_CACHE_DAYS='%s' is not a number of days (0: no limit)", v);
			return -1;
		}
		pol->max_days = (uint32_t)d;
	}
	return 0;
}

static int is_hex2(const char *n)
{
	for (int i = 0; i < 2; i++)
		if (!((n[i] >= '0' && n[i] <= '9') || (n[i] >= 'a' && n[i] <= 'f')))
			return 0;
	return n[2] == 0;
}

/* <64 lowercase hex>.mcache */
static int is_entry_name(const char *n)
{
	for (int i = 0; i < 64; i++)
		if (!((n[i] >= '0' && n[i] <= '9') || (n[i] >= 'a' && n[i] <= 'f')))
			return 0;
	return !strcmp(n + 64, ".mcache");
}

struct swept {
	char name[2 + 1 + 64 + 8];   /* xx/<hex>.mcache */
	time_t mtime;
	uint64_t size;
};

static int cmp_swept(const void *a, const void *b)
{
	const struct swept *x = a, *y = b;
	if (x->mtime != y->mtime)
		return x->mtime < y->mtime ? -1 : 1;
	return strcmp(x->name, y->name);
}

/* Every entry of dir into *out (grown in a), temporaries older than
 * tmp_age (or all with tmp_age < 0) removed on the way. */
static int sweep_list(const char *dir, arena *a, struct swept **out, uint32_t *n, long tmp_age,
		      struct cache_sweep *s, char *err, size_t cap)
{
	uint32_t capn = 0;
	*out = NULL;
	*n = 0;
	DIR *d = opendir(dir);
	if (!d) {
		if (errno == ENOENT)
			return 0;
		err_set(err, cap, "cannot read the cache directory '%s': %s", dir, strerror(errno));
		return -1;
	}
	time_t now = time(NULL);
	int rc = 0;
	struct dirent *e;
	while (rc == 0 && (e = readdir(d)) != NULL) {
		if (!is_hex2(e->d_name))
			continue;
		char sub[CACHE_PATH_MAX + 8];
		snprintf(sub, sizeof sub, "%s/%s", dir, e->d_name);
		DIR *sd = opendir(sub);
		if (!sd)
			continue;
		struct dirent *f;
		while ((f = readdir(sd)) != NULL) {
			int entry = is_entry_name(f->d_name);
			int tmp = !strncmp(f->d_name, ".tmp.", 5);
			if (!entry && !tmp)
				continue;
			char path[sizeof sub + sizeof f->d_name + 2];
			snprintf(path, sizeof path, "%s/%s", sub, f->d_name);
			struct stat st;
			if (lstat(path, &st) != 0 || !S_ISREG(st.st_mode))
				continue;
			if (tmp) {
				if (tmp_age < 0 || now - st.st_mtime > tmp_age) {
					if (unlink(path) == 0) {
						s->removed++;
						s->removed_bytes += (uint64_t)st.st_size;
					}
				}
				continue;
			}
			if (*n == CACHE_SWEEP_MAX) {
				err_set(err, cap, "the cache directory '%s' holds more than CACHE_SWEEP_MAX "
					"(%u) entries", dir, CACHE_SWEEP_MAX);
				rc = -1;
				break;
			}
			if (*n == capn) {
				uint32_t c2 = capn ? 2 * capn : 256;
				struct swept *g = arena_alloc(a, (size_t)c2 * sizeof *g);
				if (*n)
					memcpy(g, *out, (size_t)*n * sizeof *g);
				*out = g;
				capn = c2;
			}
			struct swept *w = &(*out)[(*n)++];
			snprintf(w->name, sizeof w->name, "%.2s/%.71s", e->d_name, f->d_name);
			w->mtime = st.st_mtime;
			w->size = (uint64_t)st.st_size;
		}
		closedir(sd);
	}
	closedir(d);
	return rc;
}

static void remove_entry(const char *dir, const struct swept *w, struct cache_sweep *s)
{
	char path[CACHE_PATH_MAX + 128];
	snprintf(path, sizeof path, "%s/%s", dir, w->name);
	if (unlink(path) == 0 || errno == ENOENT) {   /* another process's prune got there first */
		s->removed++;
		s->removed_bytes += w->size;
	} else {
		s->kept++;
		s->kept_bytes += w->size;
	}
}

/* The xx/ directories left empty (rmdir refuses the others). */
static void remove_empty_subdirs(const char *dir)
{
	DIR *d = opendir(dir);
	if (!d)
		return;
	struct dirent *e;
	while ((e = readdir(d)) != NULL) {
		if (!is_hex2(e->d_name))
			continue;
		char sub[CACHE_PATH_MAX + 8];
		snprintf(sub, sizeof sub, "%s/%s", dir, e->d_name);
		rmdir(sub);
	}
	closedir(d);
}

int cache_prune(const char *dir, const struct cache_policy *pol, struct cache_sweep *s,
		char *err, size_t cap)
{
	memset(s, 0, sizeof *s);
	arena a = {0};
	struct swept *v;
	uint32_t n;
	int rc = sweep_list(dir, &a, &v, &n, CACHE_TMP_AGE, s, err, cap);
	if (rc == 0) {
		qsort(v, n, sizeof *v, cmp_swept);
		uint64_t total = 0;
		for (uint32_t i = 0; i < n; i++)
			total += v[i].size;
		time_t oldest = pol->max_days ? time(NULL) - (time_t)pol->max_days * 86400 : 0;
		/* oldest first: what is too old, then what is over the cap */
		for (uint32_t i = 0; i < n; i++) {
			if ((pol->max_days && v[i].mtime < oldest) ||
			    (pol->max_bytes && total > pol->max_bytes)) {
				total -= v[i].size;
				remove_entry(dir, &v[i], s);
			} else {
				s->kept++;
				s->kept_bytes += v[i].size;
			}
		}
		if (s->removed)
			remove_empty_subdirs(dir);
	}
	arena_free(&a);
	return rc;
}

int cache_prune_auto(const char *dir, const struct cache_policy *pol, struct cache_sweep *s,
		     char *err, size_t cap)
{
	memset(s, 0, sizeof *s);
	char stamp[CACHE_PATH_MAX + 16];
	snprintf(stamp, sizeof stamp, "%s/pruned", dir);
	struct stat st;
	if (stat(stamp, &st) == 0 && time(NULL) - st.st_mtime < CACHE_PRUNE_EVERY)
		return 0;
	int fd = open(stamp, O_WRONLY | O_CREAT, 0644);
	if (fd >= 0) {
		futimens(fd, NULL);
		close(fd);
	}
	return cache_prune(dir, pol, s, err, cap) == 0 ? 1 : -1;
}

int cache_clear(const char *dir, struct cache_sweep *s, char *err, size_t cap)
{
	memset(s, 0, sizeof *s);
	arena a = {0};
	struct swept *v;
	uint32_t n;
	int rc = sweep_list(dir, &a, &v, &n, -1, s, err, cap);
	for (uint32_t i = 0; i < n; i++)
		remove_entry(dir, &v[i], s);
	arena_free(&a);
	if (rc == 0) {
		char stamp[CACHE_PATH_MAX + 16];
		snprintf(stamp, sizeof stamp, "%s/pruned", dir);
		unlink(stamp);
		remove_empty_subdirs(dir);
		rmdir(dir);   /* refused when something else is in it */
	}
	return rc;
}
