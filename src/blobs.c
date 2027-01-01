/* Declared blobs and their [[blob]] entries in gyr.lock (docs/esp.md
 * §6). */

#include "blobs.h"
#include "cabi.h"
#include "host.h"
#include "arena.h"
#include "diag.h"
#include "resolve.h"
#include "sha256.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- [c] blobs of gyr.toml --------------------------------------------------------- */

/* The keys of [c] whose files are declared blobs: `blobs` (images flashed
 * as they are, docs/esp.md §6), and `archives` and `objects` (C code the
 * linker reads, docs/link.md §8), and `symbols` (the symbol files it
 * reads, docs/link.md §11). */
static const char *const blob_keys[] = {"blobs", "archives", "objects", "symbols"};

/* Which of blob_keys s starts with, followed by blanks or '=': its
 * length, or 0. */
static size_t blob_key(const char *s, const char **key)
{
	for (size_t k = 0; k < sizeof blob_keys / sizeof blob_keys[0]; k++) {
		size_t n = strlen(blob_keys[k]);
		if (!strncmp(s, blob_keys[k], n) && (s[n] == ' ' || s[n] == '\t' || s[n] == '=')) {
			*key = blob_keys[k];
			return n;
		}
	}
	return 0;
}

/* The strings of `blobs = [ ... ]`, `archives = [ ... ]` and `objects =
 * [ ... ]` under [c] or a mobile [c.OS] section may run over lines.
 * Returns the number of errors reported. */
static int toml_blobs(const char *prefix, struct blobs *bs, uint8_t mobile_os)
{
	char path[BLOBS_MAX_PATH + 16], line[BLOBS_MAX_PATH + 256];
	snprintf(path, sizeof path, "%sgyr.toml", prefix);
	FILE *f = fopen(path, "r");
	if (!f)
		return 0;
	int in_c = 0, in_list = 0, errors = 0, lineno = 0;
	uint8_t os = 0;
	const char *key = "blobs";
	size_t kn;
	while (fgets(line, sizeof line, f) && !errors) {
		char *s = line + strspn(line, " \t");
		lineno++;
		if (!in_list) {
			if (*s == '[') {
				char *e = strchr(s, ']');
				in_c = e && cabi_section(s + 1, (uint32_t)(e - s - 1), &os) &&
				       (!os || os == HOST_OS_ANDROID + 1 || os == HOST_OS_IOS + 1);
				continue;
			}
			if (!in_c || !(kn = blob_key(s, &key)) ||
			    (os && strcmp(key, "objects") && strcmp(key, "archives")))
				continue;
			s += kn;
			s += strspn(s, " \t");
			if (*s != '=' || s[1 + strspn(s + 1, " \t")] != '[') {
				error_plain("%s:%d: [c] %s must be a list of paths, as in %s = "
					    "[\"vendor/esp32c3/bootloader.bin\"]", path, lineno, key, key);
				errors++;
				break;
			}
			s = strchr(s, '[') + 1;
			in_list = 1;
		}
		for (;;) {
			s += strspn(s, " \t,\r\n");
			if (!*s || *s == '#')
				break;
			if (*s == ']') {
				in_list = 0;
				break;
			}
			char *e = *s == '"' ? strchr(s + 1, '"') : NULL;
			if (!e || e == s + 1) {
				error_plain("%s:%d: [c] %s must be a list of paths, as in %s = "
					    "[\"vendor/esp32c3/bootloader.bin\"]", path, lineno, key, key);
				errors++;
				break;
			}
			if (bs->n == BLOBS_MAX) {
				error_plain("%s:%d: [c] blobs, archives and objects list more than BLOBS_MAX = "
					    "%d files", path, lineno, BLOBS_MAX);
				errors++;
				break;
			}
			if (s[1] == '/') {
				error_plain("%s:%d: blob '%.*s' is an absolute path: a blob is named relative to "
					    "the project, so that gyr.lock reads the same on every machine", path,
					    lineno, (int)(e - s - 1), s + 1);
				errors++;
				break;
			}
			/* Pin both variants of each mobile input, even while
			 * linking for a different platform or architecture. */
			static const char *const abis[] = {"arm64-v8a", "x86_64"};
			static const char *const ios[] = {"ios-aarch64", "ios-sim-aarch64"};
			uint8_t platform = os ? os : mobile_os;
			int apple = platform == HOST_OS_IOS + 1;
			const char *token = apple ? "{target}" : "{abi}";
			int expand = platform && (!strcmp(key, "objects") || !strcmp(key, "archives"));
			const char *slot = expand ? strstr(s + 1, token) : NULL;
			int variants = slot && slot < e ? 2 : 1;
			if (variants == 2) {
				const char *next = strstr(slot + strlen(token), token);
				if (next && next < e) {
					error_plain("%s:%d: only one %s per native input path", path, lineno, token);
					errors++;
					break;
				}
			}
			if (bs->n + variants > BLOBS_MAX) {
				error_plain("%s:%d: native inputs exceed BLOBS_MAX = %d", path, lineno, BLOBS_MAX);
				errors++;
				break;
			}
			for (int i = 0; i < variants; i++) {
				char *dest = bs->b[bs->n].path;
				int len = variants == 1 ?
					snprintf(dest, BLOBS_MAX_PATH, "%.*s", (int)(e - s - 1), s + 1) :
					snprintf(dest, BLOBS_MAX_PATH, "%.*s%s%.*s", (int)(slot - s - 1), s + 1,
						 apple ? ios[i] : abis[i], (int)(e - slot - strlen(token)), slot + strlen(token));
				if (len < 0 || len >= BLOBS_MAX_PATH) {
					error_plain("%s:%d: native input exceeds BLOBS_MAX_PATH = %d", path, lineno, BLOBS_MAX_PATH);
					errors++;
					break;
				}
				bs->n++;
			}
			s = e + 1;
		}
	}
	if (in_list && !errors) {
		error_plain("%s: [c] %s has no closing ']'", path, key);
		errors++;
	}
	fclose(f);
	return errors;
}

/* ---- gyr.lock's [[blob]] entries ---------------------------------------------------- */

static void hex32(char out[65], const uint8_t *d)
{
	for (int i = 0; i < 32; i++)
		snprintf(out + 2 * i, 3, "%02x", d[i]);
}

struct lock_blob {
	char path[BLOBS_MAX_PATH];
	char sha[65];
	uint64_t size;
};

/* The [[blob]] entries of the lock, at most max; what does not parse is
 * left out. */
static int lock_read(const char *prefix, struct lock_blob *lb, int max)
{
	char path[BLOBS_MAX_PATH + 16], line[BLOBS_MAX_PATH + 64];
	snprintf(path, sizeof path, "%sgyr.lock", prefix);
	FILE *f = fopen(path, "r");
	int n = 0;
	struct lock_blob *cur = NULL;
	while (f && fgets(line, sizeof line, f)) {
		line[strcspn(line, "\r\n")] = 0;
		if (line[0] == '[') {
			cur = NULL;
			if (!strcmp(line, "[[blob]]") && n < max) {
				cur = &lb[n++];
				memset(cur, 0, sizeof *cur);
			}
			continue;
		}
		size_t len = strlen(line);
		if (!cur)
			continue;
		if (!strncmp(line, "path = \"", 8) && len > 9 && line[len - 1] == '"')
			snprintf(cur->path, sizeof cur->path, "%.*s", (int)(len - 9), line + 8);
		else if (!strncmp(line, "sha256 = \"", 10) && len == 75 && line[len - 1] == '"')
			snprintf(cur->sha, sizeof cur->sha, "%.64s", line + 10);
		else if (!strncmp(line, "size = ", 7))
			cur->size = strtoull(line + 7, NULL, 10);
	}
	if (f)
		fclose(f);
	return n;
}

static int hash_file(const char *path, struct blob *b)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return -1;
	struct sha256 s;
	uint8_t buf[4096];
	size_t k;
	sha256_init(&s);
	b->size = 0;
	while ((k = fread(buf, 1, sizeof buf, f)) > 0) {
		sha256_update(&s, buf, k);
		b->size += k;
	}
	int bad = ferror(f);
	fclose(f);
	sha256_final(&s, b->sha256);
	return bad ? -1 : 0;
}

static int check_files(const char *prefix, int locked, struct blobs *bs, uint8_t mobile_os)
{
	static struct lock_blob lb[BLOBS_MAX];   /* 17 KB: not on the stack */
	bs->n = 0;
	int errors = toml_blobs(prefix, bs, mobile_os);
	if (errors || !bs->n)
		return errors;
	int nl = lock_read(prefix, lb, BLOBS_MAX);
	for (int i = 0; i < bs->n; i++) {
		struct blob *b = &bs->b[i];
		char path[2 * BLOBS_MAX_PATH + 8], sha[65];
		snprintf(path, sizeof path, "%s%s", prefix, b->path);
		for (int k = 0; k < i; k++)
			if (!strcmp(bs->b[k].path, b->path)) {
				error_plain("blob '%s' is listed twice in [c]", b->path);
				errors++;
			}
		if (hash_file(path, b) != 0) {
			error_plain("cannot read blob '%s' ([c] blobs of %sgyr.toml): %s", b->path, prefix,
				    errno ? strerror(errno) : "read error");
			errors++;
			continue;
		}
		hex32(sha, b->sha256);
		const struct lock_blob *l = NULL;
		for (int k = 0; k < nl && !l; k++)
			if (!strcmp(lb[k].path, b->path))
				l = &lb[k];
		if (l && strcmp(l->sha, sha)) {
			error_plain("blob '%s' is not the file gyr.lock records: its sha256 is %s (%" PRIu64
				    " bytes), gyr.lock has %s (%" PRIu64 " bytes); if it was replaced on "
				    "purpose, delete its [[blob]] entry from gyr.lock", b->path, sha, b->size,
				    l->sha, l->size);
			errors++;
		} else if (!l && locked) {
			error_plain("--locked: blob '%s' is not in gyr.lock; run once without --locked to "
				    "record it", b->path);
			errors++;
		}
		b->recorded = l != NULL;
	}
	return errors;
}

int blobs_check(const char *prefix, int locked, struct blobs *bs)
{
	return check_files(prefix, locked, bs, 0);
}

static int by_path(const void *a, const void *b)
{
	return strcmp((*(const struct blob *const *)a)->path, (*(const struct blob *const *)b)->path);
}

size_t blobs_lock_text(const struct blobs *bs, char *buf, size_t cap)
{
	const struct blob *sorted[BLOBS_MAX];
	size_t n = 0;
	for (int i = 0; i < bs->n; i++)
		sorted[i] = &bs->b[i];
	qsort(sorted, (size_t)bs->n, sizeof *sorted, by_path);
	buf[0] = 0;
	for (int i = 0; i < bs->n && n < cap; i++) {
		char sha[65];
		hex32(sha, sorted[i]->sha256);
		n += (size_t)snprintf(buf + n, cap - n, "\n[[blob]]\npath = \"%s\"\nsize = %" PRIu64
				      "\nsha256 = \"%s\"\n", sorted[i]->path, sorted[i]->size, sha);
	}
	return n < cap ? n : cap - 1;
}

#define BLOB_TEXT_MAX (BLOBS_MAX * (BLOBS_MAX_PATH + 160))

int blobs_resolve(struct program *p, int locked)
{
	static struct blobs bs;   /* 17 KB */
	int errors = check_files(p->proj ? p->proj : "", locked, &bs, cabi_mobile_os(p));
	if (errors || !bs.n)
		return errors;
	size_t have = p->lock_deps ? strlen(p->lock_deps) : 0;
	char *text = arena_alloc(&p->a, have + BLOB_TEXT_MAX);
	memcpy(text, p->lock_deps ? p->lock_deps : "", have);
	blobs_lock_text(&bs, text + have, BLOB_TEXT_MAX);
	p->lock_deps = text;
	return 0;
}

int blobs_write_lock(const char *prefix, const struct blobs *bs, char *err, size_t errlen)
{
	char path[BLOBS_MAX_PATH + 16], tmp[BLOBS_MAX_PATH + 32];
	snprintf(path, sizeof path, "%sgyr.lock", prefix);
	arena a = {0};
	char *old = NULL;
	size_t oldn = 0;
	FILE *f = fopen(path, "rb");
	int existed = f != NULL;
	if (f) {
		fseek(f, 0, SEEK_END);
		long sz = ftell(f);
		fseek(f, 0, SEEK_SET);
		old = arena_alloc(&a, (size_t)(sz > 0 ? sz : 0) + 1);
		oldn = fread(old, 1, (size_t)(sz > 0 ? sz : 0), f);
		old[oldn] = 0;
		fclose(f);
	} else if (!bs->n) {
		return 0;
	}
	if (!old) {
		old = arena_alloc(&a, sizeof BLOBS_LOCK_HEADER);
		memcpy(old, BLOBS_LOCK_HEADER, sizeof BLOBS_LOCK_HEADER);
		oldn = sizeof BLOBS_LOCK_HEADER - 1;
	}
	/* the old text without its [[blob]] sections, the new entries before
	 * the first [[read]] (docs/esp.md §6) */
	char *text = arena_alloc(&a, oldn + BLOB_TEXT_MAX + 1);
	size_t n = 0;
	int skipping = 0, placed = 0;
	for (const char *s = old; *s;) {
		const char *e = strchr(s, '\n');
		size_t len = e ? (size_t)(e - s) + 1 : strlen(s);
		/* a section starts at the blank line before its header */
		const char *h = *s == '\n' ? s + 1 : s;
		if (*h == '[') {
			skipping = !strncmp(h, "[[blob]]", 8);
			if (!placed && !strncmp(h, "[[read]]", 8)) {
				n += blobs_lock_text(bs, text + n, BLOB_TEXT_MAX);
				placed = 1;
			}
		}
		if (!skipping) {
			memcpy(text + n, s, len);
			n += len;
		}
		s += len;
	}
	if (!placed)
		n += blobs_lock_text(bs, text + n, BLOB_TEXT_MAX);
	int rc = 0;
	if (n != oldn || memcmp(text, old, n) || !existed) {
		snprintf(tmp, sizeof tmp, "%sgyr.lock.tmp", prefix);
		FILE *o = fopen(tmp, "wb");
		int ok = o && fwrite(text, 1, n, o) == n;
		if (o && fclose(o) != 0)
			ok = 0;
		if (!ok || rename(tmp, path) != 0) {
			snprintf(err, errlen, "cannot write %s: %s", path, strerror(errno));
			remove(tmp);
			rc = -1;
		}
	}
	arena_free(&a);
	return rc;
}
