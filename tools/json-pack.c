/* Pack a JSON document or directory for encoding.json.packed. Children
 * precede parents, so identical subtrees share a single absolute offset. */
#define _POSIX_C_SOURCE 200809L
#include "json.h"

#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_FILES 4096
#define MAX_DEPTH 32
#define MAX_PATH_BYTES 4096
#define MAX_PACK_BYTES (1u << 24) /* comptime's CT_MAX_ELEMS */
/* For short arrays the extra index costs more than a short scan. */
#define INDEX_MIN 16
#define INDEX_MAX UINT16_MAX
#define BUCKETS 65536

enum tag { NIL = 1, FALSE_VALUE, TRUE_VALUE, INTEGER, REAL, STRING, ARRAY, OBJECT, INDEXED_ARRAY };

struct record {
	struct record *next;
	uint32_t off, size;
};

struct entry {
	const char *key;
	uint32_t len, index;
};

static arena permanent, scratch;
static struct record *buckets[BUCKETS];
static unsigned char image[MAX_PACK_BYTES];
static uint32_t used = 12; /* GJP1, image size, root offset */
static struct entry files[MAX_FILES];
static uint32_t nfiles;
static const char *input, *output;

static _Noreturn void fail(const char *why)
{
	fprintf(stderr, "gyr-json-pack: %s: %s\n", input, why);
	exit(1);
}

static void put32(unsigned char *p, uint32_t x)
{
	for (int i = 0; i < 4; i++)
		p[i] = (unsigned char)(x >> (8 * i));
}

/* One little-endian word holds the tag in its low byte and the element
 * count in its upper 24 bits. The remainder depends only on the tag. */
static uint32_t record(enum tag tag, uint32_t count, const void *payload, uint32_t size)
{
	if (count >= (1u << 24) || size > MAX_PACK_BYTES - 4)
		fail("record exceeds MAX_PACK_BYTES (16 MiB)");
	const unsigned char *p = payload;
	uint32_t header = (count << 8) | tag;
	uint32_t h = 2166136261u ^ header;
	for (uint32_t i = 0; i < size; i++)
		h = (h ^ p[i]) * 16777619u;
	struct record **bucket = &buckets[h % BUCKETS];
	unsigned char word[4];
	put32(word, header);
	for (struct record *r = *bucket; r; r = r->next)
		if (r->size == size && !memcmp(image + r->off, word, 4) &&
		    (!size || !memcmp(image + r->off + 4, p, size)))
			return r->off;
	if (used > MAX_PACK_BYTES - 4 - size)
		fail("output exceeds MAX_PACK_BYTES (16 MiB)");
	struct record *r = arena_alloc(&permanent, sizeof *r);
	*r = (struct record){*bucket, used, size};
	*bucket = r;
	memcpy(image + used, word, 4);
	if (size)
		memcpy(image + used + 4, p, size);
	used += 4 + size;
	return r->off;
}

static int compare(const void *a, const void *b)
{
	const struct entry *x = a, *y = b;
	int c = memcmp(x->key, y->key, x->len < y->len ? x->len : y->len);
	if (c)
		return c;
	return (x->len > y->len) - (x->len < y->len);
}

static int by_name(const void *a, const void *b)
{
	const struct entry *x = a, *y = b;
	int c = compare(a, b);
	return c ? c : (int)x->index - (int)y->index;
}

static uint32_t string(const struct entry *e)
{
	return record(STRING, e->len, e->key, e->len);
}

static uint32_t encode(const struct json *v);

static uint32_t object(const struct json *v)
{
	struct entry *keys = arena_alloc(&scratch, v->n * sizeof *keys);
	for (uint32_t i = 0; i < v->n; i++)
		keys[i] = (struct entry){v->k[i], v->v[i]->key_len, i};
	qsort(keys, v->n, sizeof *keys, compare);
	unsigned char *p = arena_alloc(&scratch, 8 * v->n);
	for (uint32_t i = 0; i < v->n; i++) {
		const struct entry *e = &keys[i];
		if (i && !compare(e - 1, e))
			fail("duplicate object key");
		put32(p + 8 * i, string(e));
		put32(p + 8 * i + 4, encode(v->v[e->index]));
	}
	return record(OBJECT, v->n, p, 8 * v->n);
}

/* Keep array order. For string arrays (possibly sparse), add the
 * non-null positions sorted by string, then by original position. */
static uint32_t array(const struct json *v)
{
	uint32_t n = 0;
	if (v->n >= INDEX_MIN && v->n <= INDEX_MAX) {
		for (uint32_t i = 0; i < v->n; i++) {
			if (v->v[i]->kind == JSON_STRING)
				n++;
			else if (v->v[i]->kind != JSON_NULL) {
				n = 0;
				break;
			}
		}
	}
	uint32_t size = 4 * v->n;
	int indexed = n >= INDEX_MIN;
	unsigned char *p = arena_alloc(&scratch, size + (indexed ? 4 + 2 * n : 0));
	for (uint32_t i = 0; i < v->n; i++)
		put32(p + 4 * i, encode(v->v[i]));
	if (!indexed)
		return record(ARRAY, v->n, p, size);

	struct entry *ids = arena_alloc(&scratch, n * sizeof *ids);
	uint32_t j = 0;
	for (uint32_t i = 0; i < v->n; i++) {
		const struct json *item = v->v[i];
		if (item->kind == JSON_STRING)
			ids[j++] = (struct entry){item->s, item->len, i};
	}
	qsort(ids, n, sizeof *ids, by_name);
	put32(p + size, n);
	for (uint32_t i = 0; i < n; i++) {
		p[size + 4 + 2 * i] = (unsigned char)ids[i].index;
		p[size + 5 + 2 * i] = (unsigned char)(ids[i].index >> 8);
	}
	return record(INDEXED_ARRAY, v->n, p, size + 4 + 2 * n);
}

static uint32_t encode(const struct json *v)
{
	switch (v->kind) {
	case JSON_NULL: return record(NIL, 0, NULL, 0);
	case JSON_FALSE: return record(FALSE_VALUE, 0, NULL, 0);
	case JSON_TRUE: return record(TRUE_VALUE, 0, NULL, 0);
	case JSON_NUMBER: {
		if (v->number_overflow || !isfinite(v->d))
			fail("number exceeds the JSON converter's range");
		uint64_t bits = (uint64_t)v->i;
		if (!v->is_int)
			memcpy(&bits, &v->d, sizeof bits);
		unsigned char b[8];
		put32(b, (uint32_t)bits);
		put32(b + 4, (uint32_t)(bits >> 32));
		return record(v->is_int ? INTEGER : REAL, 0, b, 8);
	}
	case JSON_STRING: return record(STRING, v->len, v->s, v->len);
	case JSON_ARRAY: return array(v);
	case JSON_OBJECT: return object(v);
	default: fail("invalid JSON value");
	}
}

static void collect(const char *dir, size_t prefix, int depth)
{
	input = dir;
	if (depth > MAX_DEPTH)
		fail("directory nesting exceeds MAX_DEPTH (32)");
	DIR *d = opendir(dir);
	if (!d)
		fail(strerror(errno));
	for (;;) {
		errno = 0;
		struct dirent *e = readdir(d);
		if (!e) {
			if (errno)
				fail(strerror(errno));
			break;
		}
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		char path[MAX_PATH_BYTES];
		int n = snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
		if (n < 0 || (size_t)n >= sizeof path)
			fail("path exceeds MAX_PATH_BYTES (4096)");
		struct stat st;
		input = path;
		if (lstat(path, &st))
			fail(strerror(errno));
		if (S_ISDIR(st.st_mode)) {
			collect(path, prefix, depth + 1);
		} else if (n >= 5 && !strcmp(path + n - 5, ".json")) {
			if (!S_ISREG(st.st_mode))
				fail("expected a regular JSON file");
			if (nfiles == MAX_FILES)
				fail("too many files (MAX_FILES = 4096)");
			uint32_t len = (uint32_t)(n - 5 - prefix);
			files[nfiles++] = (struct entry){arena_strndup(&permanent, path + prefix, len), len, 0};
		}
		input = dir;
	}
	closedir(d);
}

static uint32_t pack_file(const char *path)
{
	char err[256];
	input = path;
#ifdef _WIN32
	if (gyr_same_file(path, output))
#else
	struct stat src, dst;
	if (!stat(output, &dst) && !stat(path, &src) &&
	    src.st_dev == dst.st_dev && src.st_ino == dst.st_ino)
#endif
		fail("input and output must be different files");
	FILE *f = fopen(path, "rb");
	if (!f || fseek(f, 0, SEEK_END))
		fail(strerror(errno));
	long n = ftell(f);
	if (n < 0 || n > JSON_MAX_BYTES)
		fail("cannot determine size or input exceeds JSON_MAX_BYTES (16 MiB)");
	rewind(f);
	char *text = arena_alloc(&scratch, (size_t)n);
	if (fread(text, 1, (size_t)n, f) != (size_t)n || fgetc(f) != EOF || ferror(f))
		fail("cannot read complete file");
	fclose(f);
	const struct json *v = json_parse(&scratch, text, (size_t)n, err, sizeof err);
	if (!v)
		fail(err);
	uint32_t offset = encode(v);
	arena_reset(&scratch);
	return offset;
}

static uint32_t pack_dir(const char *dir)
{
	collect(dir, strlen(dir) + 1, 0);
	if (!nfiles)
		fail("no .json files found");
	qsort(files, nfiles, sizeof *files, compare);
	unsigned char *p = arena_alloc(&permanent, 8 * nfiles);
	for (uint32_t i = 0; i < nfiles; i++) {
		char path[MAX_PATH_BYTES];
		snprintf(path, sizeof path, "%s/%s.json", dir, files[i].key);
		put32(p + 8 * i, string(&files[i]));
		put32(p + 8 * i + 4, pack_file(path));
		input = dir;
	}
	return record(OBJECT, nfiles, p, 8 * nfiles);
}

static void save(const char *path)
{
	input = path;
	char *tmp = arena_alloc(&permanent, strlen(path) + 8);
	sprintf(tmp, "%s.XXXXXX", path);
	int fd = mkstemp(tmp);
	if (fd < 0)
		fail(strerror(errno));
	int ok = write(fd, image, used) == (long)used;
	if (close(fd) || !ok || rename(tmp, path)) {
		remove(tmp);
		fail("cannot write output");
	}
}

int main(int argc, char **argv)
{
	if (argc != 3) {
		fprintf(stderr, "usage: gyr-json-pack FILE_OR_DIR OUTPUT.jpack\n");
		return 2;
	}
	input = argv[1];
	output = argv[2];
	struct stat st;
	if (stat(input, &st))
		fail(strerror(errno));
	uint32_t root;
	if (S_ISDIR(st.st_mode)) {
		root = pack_dir(input);
	} else if (S_ISREG(st.st_mode)) {
		root = pack_file(input);
		nfiles = 1;
	} else {
		fail("expected a regular file or directory");
	}
	memcpy(image, "GJP1", 4);
	put32(image + 8, root);
	put32(image + 4, used);
	save(output);
	printf("gyr-json-pack: %u file%s, %u bytes\n", nfiles, nfiles == 1 ? "" : "s", used);
	arena_free(&scratch);
	arena_free(&permanent);
	return 0;
}
