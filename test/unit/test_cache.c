/* The cache's store and byte coding (src/cache.h, docs/cache.md §2, §4,
 * §5): the coding round trip and its refusals, keys and what they depend
 * on, lookup and store, the atomic write, every way an entry can fail its
 * check and the recovery, the report's lines, and keeping the directory
 * small (prune, clear, the limits from the environment). The root pass's use of
 * it is tested end to end by test/cache/run.sh. */

#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE

#include "cache.h"
#include "check.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef _WIN32
#include <sys/utime.h>
#endif

static char root[512];

static void rm_rf(const char *path)
{
	struct stat st;
	if (lstat(path, &st) != 0)
		return;
	if (S_ISDIR(st.st_mode)) {
		DIR *d = opendir(path);
		struct dirent *e;
		while (d && (e = readdir(d)) != NULL) {
			if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
				continue;
			char child[1024];
			if (snprintf(child, sizeof child, "%s/%s", path, e->d_name) >= (int)sizeof child)
				continue;
			rm_rf(child);
		}
		if (d)
			closedir(d);
		rmdir(path);
	} else {
		unlink(path);
	}
}

/* Files under dir whose name starts with prefix. */
static int count_named(const char *dir, const char *prefix)
{
	int n = 0;
	DIR *d = opendir(dir);
	struct dirent *e;
	while (d && (e = readdir(d)) != NULL) {
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		char child[1024];
		struct stat st;
		if (snprintf(child, sizeof child, "%s/%s", dir, e->d_name) >= (int)sizeof child)
			continue;
		if (stat(child, &st) == 0 && S_ISDIR(st.st_mode))
			n += count_named(child, prefix);
		else if (!strncmp(e->d_name, prefix, strlen(prefix)))
			n++;
	}
	if (d)
		closedir(d);
	return n;
}

static void test_coding(void)
{
	arena a = {0};
	struct cache_buf w = {.a = &a};
	static const uint64_t us[] = {0, 1, 127, 128, 300, 0xffffffffu, UINT64_MAX};
	static const int64_t is[] = {0, -1, 1, -64, 64, INT64_MIN, INT64_MAX};
	for (size_t i = 0; i < sizeof us / sizeof *us; i++)
		cache_put_u(&w, us[i]);
	for (size_t i = 0; i < sizeof is / sizeof *is; i++)
		cache_put_i(&w, is[i]);
	cache_put_str(&w, NULL);
	cache_put_str(&w, "");
	cache_put_str(&w, "std.fmt");
	cache_put_bytes(&w, "\x01\x02\x03", 3);
	for (int i = 0; i < 1000; i++)   /* grows past its first block */
		cache_put_u(&w, (uint64_t)i * 977);

	struct cache_rd r = {w.b, w.n, 0, 0};
	for (size_t i = 0; i < sizeof us / sizeof *us; i++)
		CHECK(cache_get_u(&r) == us[i]);
	for (size_t i = 0; i < sizeof is / sizeof *is; i++)
		CHECK(cache_get_i(&r) == is[i]);
	CHECK(cache_get_str(&r, &a) == NULL);
	const char *e = cache_get_str(&r, &a);
	CHECK(e && *e == 0);
	const char *s = cache_get_str(&r, &a);
	CHECK(s && !strcmp(s, "std.fmt"));
	uint8_t b3[3];
	cache_get_bytes(&r, b3, 3);
	CHECK(!memcmp(b3, "\x01\x02\x03", 3));
	int same = 1;
	for (int i = 0; i < 1000; i++)
		same &= cache_get_u(&r) == (uint64_t)i * 977;
	CHECK(same);
	CHECK(!r.bad && r.i == r.n);

	/* reads past the end, an unterminated varint, a string longer than
	 * what is left: bad, and zeros */
	CHECK(cache_get_u(&r) == 0 && r.bad);
	uint8_t cont[12];
	memset(cont, 0x80, sizeof cont);
	struct cache_rd r2 = {cont, sizeof cont, 0, 0};
	CHECK(cache_get_u(&r2) == 0 && r2.bad);
	uint8_t longstr[] = {50, 'a', 'b'};
	struct cache_rd r3 = {longstr, sizeof longstr, 0, 0};
	CHECK(cache_get_str(&r3, &a) == NULL && r3.bad);
	struct cache_rd r4 = {longstr, 1, 0, 0};
	cache_get_bytes(&r4, b3, 2);
	CHECK(r4.bad);
	arena_free(&a);
}

static void test_keys(void)
{
	char dir[600];
	snprintf(dir, sizeof dir, "%s/keys", root);
	struct ir_cache c1, c2;
	CHECK(cache_open(&c1, dir, "/nonexistent/gyr") == 0);
	CHECK(cache_open(&c2, dir, "/nonexistent/gyr") == 0);
	uint8_t k1[SHA256_LEN], k2[SHA256_LEN], k3[SHA256_LEN];
	cache_key(&c1, CACHE_KIND_ROOTS, "abc", 3, k1);
	cache_key(&c2, CACHE_KIND_ROOTS, "abc", 3, k2);
	CHECK(!memcmp(k1, k2, SHA256_LEN));   /* the same compiler, the same key */
	cache_key(&c1, CACHE_KIND_ROOTS, "abd", 3, k3);
	CHECK(memcmp(k1, k3, SHA256_LEN) != 0);
	cache_key(&c1, CACHE_KIND_ROOTS, "ab", 2, k3);
	CHECK(memcmp(k1, k3, SHA256_LEN) != 0);
	cache_key(&c1, (enum cache_kind)2, "abc", 3, k3);
	CHECK(memcmp(k1, k3, SHA256_LEN) != 0);
	/* another compiler: an executable found has its size and times in the tag */
	struct ir_cache c3;
	char self[600];
	snprintf(self, sizeof self, "%s/keys/exe", root);
	FILE *f = fopen(self, "w");
	CHECK(f != NULL);
	if (f) {
		fputs("one", f);
		fclose(f);
	}
	CHECK(cache_open(&c3, dir, self) == 0);
	cache_key(&c3, CACHE_KIND_ROOTS, "abc", 3, k3);
	CHECK(memcmp(k1, k3, SHA256_LEN) != 0);
	f = fopen(self, "w");
	if (f) {
		fputs("other", f);
		fclose(f);
	}
	struct ir_cache c4;
	CHECK(cache_open(&c4, dir, self) == 0);
	uint8_t k4[SHA256_LEN];
	cache_key(&c4, CACHE_KIND_ROOTS, "abc", 3, k4);
	CHECK(memcmp(k3, k4, SHA256_LEN) != 0);
	char hex[65];
	cache_key_hex(k1, hex);
	CHECK(strlen(hex) == 64 && strspn(hex, "0123456789abcdef") == 64);
	char path[CACHE_PATH_MAX];
	CHECK(cache_entry_path(&c1, k1, path, sizeof path) == 0);
	CHECK(strstr(path, hex) != NULL && strstr(path, ".mcache") != NULL);
	CHECK(cache_entry_path(&c1, k1, path, 10) == -1);
	cache_close(&c1);
	cache_close(&c2);
	cache_close(&c3);
	cache_close(&c4);
	/* a directory that cannot be made: a file in the way */
	struct ir_cache c5;
	char bad[700];
	snprintf(bad, sizeof bad, "%s/sub", self);
	CHECK(cache_open(&c5, bad, NULL) == -1 && c5.last_error[0]);
	CHECK(cache_open(&c5, "", NULL) == -1);
	cache_close(&c5);
}

static int file_bytes(const char *path, uint8_t *b, size_t cap)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return -1;
	int n = (int)fread(b, 1, cap, f);
	fclose(f);
	return n;
}

static void put_file(const char *path, const uint8_t *b, size_t n)
{
	FILE *f = fopen(path, "wb");
	if (!f)
		return;
	fwrite(b, 1, n, f);
	fclose(f);
}

static void test_store(void)
{
	char dir[600];
	snprintf(dir, sizeof dir, "%s/store", root);
	struct ir_cache c;
	CHECK(cache_open(&c, dir, NULL) == 0);
	arena a = {0};
	uint8_t key[SHA256_LEN], other[SHA256_LEN];
	cache_key(&c, CACHE_KIND_ROOTS, "unit m0", 7, key);
	cache_key(&c, CACHE_KIND_ROOTS, "unit m1", 7, other);
	const uint8_t *b;
	size_t n;
	CHECK(cache_lookup(&c, &a, CACHE_KIND_ROOTS, key, &b, &n) == CACHE_MISS);
	static const uint8_t payload[] = "summaries, events, specialisations";
	CHECK(cache_store(&c, CACHE_KIND_ROOTS, key, payload, sizeof payload) == 0);
	CHECK(cache_lookup(&c, &a, CACHE_KIND_ROOTS, key, &b, &n) == CACHE_HIT);
	CHECK(n == sizeof payload && !memcmp(b, payload, n));
	/* an empty payload, and an entry written again over itself */
	CHECK(cache_store(&c, CACHE_KIND_ROOTS, other, NULL, 0) == 0);
	CHECK(cache_lookup(&c, &a, CACHE_KIND_ROOTS, other, &b, &n) == CACHE_HIT && n == 0);
	CHECK(cache_store(&c, CACHE_KIND_ROOTS, key, payload, sizeof payload) == 0);
	CHECK(c.stats.writes == 3);
	CHECK(count_named(dir, ".tmp.") == 0);   /* the atomic write leaves nothing */
	/* the wrong kind */
	CHECK(cache_lookup(&c, &a, (enum cache_kind)2, key, &b, &n) == CACHE_POISONED);
	CHECK(cache_store(&c, CACHE_KIND_ROOTS, key, payload, CACHE_MAX_ENTRY) == -1);

	/* every way an entry can fail its check (§4) */
	char path[CACHE_PATH_MAX], opath[CACHE_PATH_MAX];
	cache_entry_path(&c, key, path, sizeof path);
	cache_entry_path(&c, other, opath, sizeof opath);
	uint8_t good[256], bad[256];
	int len = file_bytes(path, good, sizeof good);
	CHECK(len == (int)(CACHE_HEADER_LEN + sizeof payload));
	struct { const char *what; int at, cut, add; } poison[] = {
		{"a bit of the payload", CACHE_HEADER_LEN + 3, 0, 0},
		{"a bit of the digest", 60, 0, 0},
		{"the magic", 0, 0, 0},
		{"the version", 4, 0, 0},
		{"the flags", 12, 0, 0},
		{"the length", 48, 0, 0},
		{"the key", 20, 0, 0},
		{"the payload cut short", -1, 5, 0},
		{"the header cut short", -1, len - 40, 0},
		{"a byte added", -1, 0, 1},
	};
	for (size_t i = 0; i < sizeof poison / sizeof *poison; i++) {
		memcpy(bad, good, (size_t)len);
		int blen = len - poison[i].cut + poison[i].add;
		if (poison[i].at >= 0)
			bad[poison[i].at] ^= 0x10;
		if (poison[i].add)
			bad[len] = 0x5a;
		put_file(path, bad, (size_t)blen);
		c.last_error[0] = 0;
		enum cache_status st = cache_lookup(&c, &a, CACHE_KIND_ROOTS, key, &b, &n);
		if (st != CACHE_POISONED)
			fprintf(stderr, "poisoned entry (%s) read as %s\n", poison[i].what,
				cache_status_str(st));
		CHECK(st == CACHE_POISONED && c.last_error[0] && b == NULL);
	}
	/* another key's entry under this key's name */
	uint8_t ob[256];
	int olen = file_bytes(opath, ob, sizeof ob);
	put_file(path, ob, (size_t)olen);
	CHECK(cache_lookup(&c, &a, CACHE_KIND_ROOTS, key, &b, &n) == CACHE_POISONED);
	CHECK(strstr(c.last_error, "key") != NULL);
	/* not a regular file */
	unlink(path);
	mkdir(path, 0755);
	CHECK(cache_lookup(&c, &a, CACHE_KIND_ROOTS, key, &b, &n) == CACHE_POISONED);
	rmdir(path);
	/* written again, it is a hit */
	CHECK(cache_store(&c, CACHE_KIND_ROOTS, key, payload, sizeof payload) == 0);
	CHECK(cache_lookup(&c, &a, CACHE_KIND_ROOTS, key, &b, &n) == CACHE_HIT);
	CHECK(n == sizeof payload && !memcmp(b, payload, n));

	/* the report */
	cache_note(&c, "m0", CV_HIT, NULL);
	cache_note(&c, "m1", CV_MISS, NULL);
	cache_note(&c, "m2", CV_POISONED, "its SHA-256 does not match its contents");
	cache_note(&c, "std.fmt", CV_UNCACHED, "a call through a function value");
	CHECK(c.nlines == 4 && c.stats.hits == 1 && c.stats.misses == 1 &&
	      c.stats.poisoned == 1 && c.stats.uncached == 1);
	CHECK(!strcmp(c.lines[3].module, "std.fmt") && c.lines[3].v == CV_UNCACHED);
	for (uint32_t i = 0; i < CACHE_REPORT_MAX; i++)
		cache_note(&c, "m", CV_HIT, NULL);
	CHECK(c.nlines == CACHE_REPORT_MAX && c.dropped == 4);
	CHECK(!strcmp(cache_status_str(CACHE_IO_ERR), "io error"));
	arena_free(&a);
	cache_close(&c);
}

static int exists(const char *path)
{
	struct stat st;
	return lstat(path, &st) == 0;
}

/* path's modification time, set ago seconds back. */
static void age(const char *path, long ago)
{
#ifdef _WIN32
	struct _utimbuf t = {time(NULL) - ago, time(NULL) - ago};   /* <sys/utime.h> */
	CHECK(_utime(path, &t) == 0);
#else
	struct timespec t[2];
	t[0].tv_sec = t[1].tv_sec = time(NULL) - ago;
	t[0].tv_nsec = t[1].tv_nsec = 0;
	CHECK(utimensat(AT_FDCWD, path, t, 0) == 0);
#endif
}

static void touch_file(const char *path)
{
	FILE *f = fopen(path, "w");
	CHECK(f != NULL);
	if (f) {
		fputs("x", f);
		fclose(f);
	}
}

static void test_sweep(void)
{
	char dir[600];
	snprintf(dir, sizeof dir, "%s/sweep", root);
	struct ir_cache c;
	CHECK(cache_open(&c, dir, NULL) == 0);
	arena a = {0};
	uint8_t key[4][SHA256_LEN];
	char path[4][CACHE_PATH_MAX];
	static const uint8_t payload[100];
	const uint64_t one = CACHE_HEADER_LEN + sizeof payload;
	for (int i = 0; i < 4; i++) {
		char m[16];
		snprintf(m, sizeof m, "sweep m%d", i);
		cache_key(&c, CACHE_KIND_ROOTS, m, strlen(m), key[i]);
		CHECK(cache_store(&c, CACHE_KIND_ROOTS, key[i], payload, sizeof payload) == 0);
		cache_entry_path(&c, key[i], path[i], sizeof path[i]);
	}
	age(path[0], 40L * 86400);   /* past CACHE_DAYS_DEFAULT */
	age(path[1], 3 * 3600);
	age(path[2], 2 * 3600);
	age(path[3], 1 * 3600);
	/* a writer's leftovers, old and new, and files that are not the cache's */
	char old_tmp[CACHE_PATH_MAX + 32], new_tmp[CACHE_PATH_MAX + 32], notes[CACHE_PATH_MAX];
	char foreign[CACHE_PATH_MAX + 32];
	snprintf(old_tmp, sizeof old_tmp, "%.*s/.tmp.dead.1.1", (int)(strrchr(path[0], '/') - path[0]),
		 path[0]);
	snprintf(new_tmp, sizeof new_tmp, "%.*s/.tmp.live.1.1", (int)(strrchr(path[1], '/') - path[1]),
		 path[1]);
	snprintf(foreign, sizeof foreign, "%.*s/keep.txt", (int)(strrchr(path[2], '/') - path[2]),
		 path[2]);
	snprintf(notes, sizeof notes, "%s/notes.txt", dir);
	touch_file(old_tmp);
	touch_file(new_tmp);
	touch_file(foreign);
	touch_file(notes);
	age(old_tmp, 2 * CACHE_TMP_AGE);
	age(foreign, 400L * 86400);

	/* too old, then over the cap, the least recently used first */
	char err[256] = "";
	struct cache_sweep s;
	struct cache_policy pol = {.max_bytes = 2 * one, .max_days = 30};
	CHECK(cache_prune(dir, &pol, &s, err, sizeof err) == 0);
	CHECK(s.removed == 3 && s.kept == 2 && s.kept_bytes == 2 * one);   /* m0, m1, the old temporary */
	CHECK(!exists(path[0]) && !exists(path[1]) && exists(path[2]) && exists(path[3]));
	CHECK(!exists(old_tmp) && exists(new_tmp) && exists(foreign) && exists(notes));

	/* a hit is a use: m2 is now the most recent, so m3 goes first */
	const uint8_t *b;
	size_t n;
	CHECK(cache_lookup(&c, &a, CACHE_KIND_ROOTS, key[2], &b, &n) == CACHE_HIT);
	pol.max_bytes = one;
	CHECK(cache_prune(dir, &pol, &s, err, sizeof err) == 0);
	CHECK(s.removed == 1 && s.kept == 1 && exists(path[2]) && !exists(path[3]));
	/* no limits keep everything */
	pol = (struct cache_policy){0, 0};
	age(path[2], 1000L * 86400);
	CHECK(cache_prune(dir, &pol, &s, err, sizeof err) == 0 && s.removed == 0 && s.kept == 1);

	/* the automatic prune runs once in CACHE_PRUNE_EVERY seconds */
	pol.max_days = 30;
	CHECK(cache_prune_auto(dir, &pol, &s, err, sizeof err) == 1 && s.removed == 1);
	CHECK(cache_store(&c, CACHE_KIND_ROOTS, key[0], payload, sizeof payload) == 0);
	age(path[0], 40L * 86400);
	CHECK(cache_prune_auto(dir, &pol, &s, err, sizeof err) == 0 && s.removed == 0);
	CHECK(exists(path[0]));

	/* clear: the entries, temporaries, stamp and xx/ directories, never
	 * another file, and the directory itself once it is empty */
	CHECK(cache_clear(dir, &s, err, sizeof err) == 0);
	CHECK(s.removed == 2 && !exists(path[0]) && !exists(new_tmp));   /* m0 and the live temporary */
	CHECK(exists(foreign) && exists(notes) && exists(dir));
	unlink(foreign);
	unlink(notes);
	CHECK(cache_clear(dir, &s, err, sizeof err) == 0 && s.removed == 0 && !exists(dir));
	/* a directory that is not there: nothing to do */
	CHECK(cache_prune(dir, &pol, &s, err, sizeof err) == 0 && s.kept == 0 && s.removed == 0);
	arena_free(&a);
	cache_close(&c);
}

static void test_policy(void)
{
	struct cache_policy pol;
	char err[256];
	unsetenv("GYR_CACHE_MAX");
	unsetenv("GYR_CACHE_DAYS");
	CHECK(cache_policy_env(&pol, err, sizeof err) == 0);
	CHECK(pol.max_bytes == CACHE_SIZE_DEFAULT && pol.max_days == CACHE_DAYS_DEFAULT);
	static const struct { const char *v; uint64_t want; int ok; } sizes[] = {
		{"0", 0, 1}, {"1000", 1000, 1}, {"64K", 64u << 10, 1}, {"64kb", 64u << 10, 1},
		{"2M", 2u << 20, 1}, {"1g", 1ull << 30, 1}, {"12Q", 0, 0}, {"M", 0, 0},
		{"-1", 0, 0}, {"99999999999999999999", 0, 0}, {"17179869184G", 0, 0},
	};
	for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
		setenv("GYR_CACHE_MAX", sizes[i].v, 1);
		int rc = cache_policy_env(&pol, err, sizeof err);
		CHECK(rc == (sizes[i].ok ? 0 : -1));
		if (sizes[i].ok)
			CHECK(pol.max_bytes == sizes[i].want);
		else
			CHECK(strstr(err, "GYR_CACHE_MAX") != NULL);
	}
	unsetenv("GYR_CACHE_MAX");
	setenv("GYR_CACHE_DAYS", "7", 1);
	CHECK(cache_policy_env(&pol, err, sizeof err) == 0 && pol.max_days == 7);
	setenv("GYR_CACHE_DAYS", "7K", 1);
	CHECK(cache_policy_env(&pol, err, sizeof err) == -1 && strstr(err, "GYR_CACHE_DAYS"));
	unsetenv("GYR_CACHE_DAYS");
}

int main(void)
{
	if (snprintf(root, sizeof root, "%s/gyr-cache-test.XXXXXX", check_tmp()) >= (int)sizeof root) {
		fprintf(stderr, "test_cache: TMPDIR is too long\n");
		return 1;
	}
	if (!mkdtemp(root)) {
		perror("mkdtemp");
		return 1;
	}
	test_coding();
	test_keys();
	test_store();
	test_sweep();
	test_policy();
	rm_rf(root);
	return CHECK_DONE();
}
