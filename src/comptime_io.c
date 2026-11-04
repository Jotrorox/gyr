/* The comptime interpreter's contact with the file system: the [comptime]
 * table of mote.toml, the policy for io.read*, SHA-256, and mote.lock.
 * See docs/comptime.md §4 and §5. */

#define _XOPEN_SOURCE 700

#include "comptime.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* ---- SHA-256 (FIPS 180-4) ------------------------------------------------ */

static const uint32_t K[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4,
	0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe,
	0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f,
	0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
	0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc,
	0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
	0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116,
	0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
	0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
	0xc67178f2,
};

static uint32_t ror(uint32_t x, int n)
{
	return x >> n | x << (32 - n);
}

static void sha_block(uint32_t h[8], const uint8_t *p)
{
	uint32_t w[64], v[8];
	for (int i = 0; i < 16; i++)
		w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 |
		       (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
	for (int i = 16; i < 64; i++) {
		uint32_t s0 = ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ w[i - 15] >> 3;
		uint32_t s1 = ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ w[i - 2] >> 10;
		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}
	memcpy(v, h, sizeof v);
	for (int i = 0; i < 64; i++) {
		uint32_t s1 = ror(v[4], 6) ^ ror(v[4], 11) ^ ror(v[4], 25);
		uint32_t ch = (v[4] & v[5]) ^ (~v[4] & v[6]);
		uint32_t t1 = v[7] + s1 + ch + K[i] + w[i];
		uint32_t s0 = ror(v[0], 2) ^ ror(v[0], 13) ^ ror(v[0], 22);
		uint32_t mj = (v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]);
		memmove(v + 1, v, 7 * sizeof *v);
		v[4] += t1;
		v[0] = t1 + s0 + mj;
	}
	for (int i = 0; i < 8; i++)
		h[i] += v[i];
}

void ct_sha256(const uint8_t *data, size_t len, uint8_t out[32])
{
	uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
			 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
	uint8_t tail[128] = {0};
	size_t full = len / 64 * 64, rest = len - full;
	for (size_t i = 0; i < full; i += 64)
		sha_block(h, data + i);
	if (rest)
		memcpy(tail, data + full, rest);
	tail[rest] = 0x80;
	size_t tl = rest < 56 ? 64 : 128;
	uint64_t bits = (uint64_t)len * 8;
	for (int i = 0; i < 8; i++)
		tail[tl - 1 - i] = (uint8_t)(bits >> (8 * i));
	for (size_t i = 0; i < tl; i += 64)
		sha_block(h, tail + i);
	for (int i = 0; i < 8; i++)
		for (int j = 0; j < 4; j++)
			out[4 * i + j] = (uint8_t)(h[i] >> (24 - 8 * j));
}

/* ---- paths --------------------------------------------------------------- */

static char *xstrdup(const char *s)
{
	size_t n = strlen(s) + 1;
	char *r = malloc(n);
	if (!r)
		abort();
	return memcpy(r, s, n);
}

/* Lexically normalises an absolute path: no ., no .., no // and no
 * trailing slash. Returns 0, or -1 if it does not fit. */
static int normalize(const char *in, char *out, size_t cap)
{
	size_t n = 0;
	const char *s = in;
	if (cap < 2 || *s != '/')
		return -1;
	out[n++] = '/';
	while (*s) {
		while (*s == '/')
			s++;
		const char *e = s;
		while (*e && *e != '/')
			e++;
		size_t len = (size_t)(e - s);
		if (len == 0) {
			break;
		} else if (len == 1 && s[0] == '.') {
			/* nothing */
		} else if (len == 2 && s[0] == '.' && s[1] == '.') {
			while (n > 1 && out[n - 1] != '/')
				n--;
			if (n > 1)
				n--;
		} else {
			if (n + len + 2 > cap)
				return -1;
			if (n > 1)
				out[n++] = '/';
			memcpy(out + n, s, len);
			n += len;
		}
		s = e;
	}
	out[n] = 0;
	return 0;
}

/* Is path dir itself or inside it? Both are normalised. */
static int under(const char *path, const char *dir)
{
	size_t n = strlen(dir);
	if (n == 1 && dir[0] == '/')
		return 1;
	return !strncmp(path, dir, n) && (path[n] == 0 || path[n] == '/');
}

/* path relative to directory dir (both canonical), with ../ where it
 * leaves dir, so mote.lock reads the same on every machine. */
static void relative(const char *dir, const char *path, char *out, size_t cap)
{
	size_t common = 0, i = 0, n = 0;
	/* The longest common prefix that ends at a component boundary. */
	while (dir[i] && dir[i] == path[i]) {
		i++;
		if ((dir[i] == '/' || dir[i] == 0) && (path[i] == '/' || path[i] == 0))
			common = i;
	}
	if (dir[1] == 0)  /* dir is the root */
		common = 0;
	for (const char *s = dir + common; *s; s++)
		if (*s == '/' && n + 4 < cap) {
			memcpy(out + n, "../", 3);
			n += 3;
		}
	const char *rest = path + common;
	if (*rest == '/')
		rest++;
	snprintf(out + n, cap - n, "%s", *rest ? rest : n ? "" : ".");
	if (n && !*rest)
		out[n - 1] = 0;  /* "../" alone is ".." */
}

static int allowed(const struct ct_project *pr, const char *path)
{
	if (under(path, pr->dir))
		return 1;
	for (int i = 0; i < pr->nallow; i++)
		if (under(path, pr->allow[i]))
			return 1;
	return 0;
}

/* ---- mote.toml ----------------------------------------------------------- */

/* Just enough TOML for [comptime] and the [build] keys read so far:
 * tables, `key = value` with integers (underscores allowed), basic
 * strings and arrays of strings, which may span lines; comments. Other
 * tables are skipped: later tasks own them. */

struct toml {
	uint32_t file;
	const char *s;
	uint32_t i, len;
	int errors;
};

static span tspan(struct toml *t, uint32_t a, uint32_t b)
{
	return (span){t->file, a, b > a ? b : a + 1};
}

static void skip_ws(struct toml *t, int newlines)
{
	for (;;) {
		while (t->i < t->len && (t->s[t->i] == ' ' || t->s[t->i] == '\t' || t->s[t->i] == '\r' ||
					 (newlines && t->s[t->i] == '\n')))
			t->i++;
		if (t->i < t->len && t->s[t->i] == '#') {
			while (t->i < t->len && t->s[t->i] != '\n')
				t->i++;
			continue;
		}
		return;
	}
}

static void skip_line(struct toml *t)
{
	while (t->i < t->len && t->s[t->i] != '\n')
		t->i++;
}

/* A basic string at t->i into buf. */
static int toml_string(struct toml *t, char *buf, size_t cap)
{
	uint32_t start = t->i++;
	size_t n = 0;
	while (t->i < t->len && t->s[t->i] != '"' && t->s[t->i] != '\n') {
		char c = t->s[t->i++];
		if (c == '\\' && t->i < t->len) {
			c = t->s[t->i++];
			c = c == 'n' ? '\n' : c == 't' ? '\t' : c;
		}
		if (n + 1 < cap)
			buf[n++] = c;
	}
	if (t->i >= t->len || t->s[t->i] != '"') {
		error_at(tspan(t, start, t->i), "unterminated string in mote.toml");
		t->errors++;
		return -1;
	}
	t->i++;
	buf[n] = 0;
	return 0;
}

static int add_allow(struct toml *t, struct ct_project *pr, const char *dir, uint32_t a,
		     uint32_t b)
{
	char path[PATH_MAX + CT_MAX_PATH];
	if (dir[0] == '/')
		snprintf(path, sizeof path, "%s", dir);
	else
		snprintf(path, sizeof path, "%s/%s", pr->dir, dir);
	char *real = realpath(path, NULL);
	struct stat st;
	if (!real || stat(real, &st) != 0 || !S_ISDIR(st.st_mode)) {
		error_at(tspan(t, a, b), "[comptime] allow: '%s' is not a directory", dir);
		t->errors++;
		free(real);
		return -1;
	}
	if (pr->nallow == CT_MAX_ALLOW) {
		error_at(tspan(t, a, b), "[comptime] allow lists more than %d directories",
			 CT_MAX_ALLOW);
		t->errors++;
		free(real);
		return -1;
	}
	pr->allow[pr->nallow++] = real;
	return 0;
}

/* A positive integer at t->i (underscores allowed) for [table] key. */
static int toml_positive(struct toml *t, const char *table, const char *key, uint64_t *out)
{
	uint32_t a = t->i;
	uint64_t v = 0;
	int digits = 0, bad = 0;
	while (t->i < t->len && ((t->s[t->i] >= '0' && t->s[t->i] <= '9') || t->s[t->i] == '_')) {
		if (t->s[t->i] != '_') {
			unsigned d = (unsigned)(t->s[t->i] - '0');
			bad |= v > (UINT64_MAX - d) / 10;
			v = v * 10 + d;
			digits++;
		}
		t->i++;
	}
	if (!digits || bad || v == 0) {
		error_at(tspan(t, a, t->i), "[%s] %s must be a positive integer", table, key);
		t->errors++;
		skip_line(t);
		return -1;
	}
	*out = v;
	return 0;
}

static void toml_comptime_key(struct toml *t, struct ct_project *pr, const char *key,
			      uint32_t ka, uint32_t kb)
{
	skip_ws(t, 0);
	if (!strcmp(key, "allow")) {
		if (t->i >= t->len || t->s[t->i] != '[') {
			error_at(tspan(t, t->i, t->i + 1), "[comptime] allow must be an array of "
				 "directory names, as in allow = [\"../assets\"]");
			t->errors++;
			skip_line(t);
			return;
		}
		t->i++;
		for (;;) {
			skip_ws(t, 1);
			if (t->i < t->len && t->s[t->i] == ']') {
				t->i++;
				return;
			}
			if (t->i >= t->len || t->s[t->i] != '"') {
				error_at(tspan(t, t->i, t->i + 1), "expected a string in [comptime] allow");
				t->errors++;
				skip_line(t);
				return;
			}
			char dir[CT_MAX_PATH];
			uint32_t a = t->i;
			if (toml_string(t, dir, sizeof dir) != 0)
				return;
			add_allow(t, pr, dir, a, t->i);
			skip_ws(t, 1);
			if (t->i < t->len && t->s[t->i] == ',')
				t->i++;
		}
	}
	if (!strcmp(key, "budget") || !strcmp(key, "memory")) {
		uint64_t v;
		if (toml_positive(t, "comptime", key, &v) != 0)
			return;
		if (key[0] == 'b')
			pr->budget = v;
		else
			pr->memory = v;
		return;
	}
	error_at(tspan(t, ka, kb), "unknown key '%s' in [comptime]; expected allow, budget or "
		 "memory", key);
	t->errors++;
	skip_line(t);
}

/* [build] belongs to the passes after comptime; the key read so far is
 * mono_budget (docs/passes.md §3). Other keys are left to the tasks that
 * own them. */
static void toml_build_key(struct toml *t, struct ct_project *pr)
{
	uint32_t ka = t->i;
	while (t->i < t->len && (t->s[t->i] == '_' || (t->s[t->i] >= 'a' && t->s[t->i] <= 'z')))
		t->i++;
	uint32_t kb = t->i;
	skip_ws(t, 0);
	if (kb - ka != 11 || strncmp(t->s + ka, "mono_budget", 11) || t->i >= t->len ||
	    t->s[t->i] != '=') {
		skip_line(t);
		return;
	}
	t->i++;
	skip_ws(t, 0);
	if (toml_positive(t, "build", "mono_budget", &pr->mono_budget) != 0)
		return;
	skip_ws(t, 0);
	if (t->i < t->len && t->s[t->i] != '\n') {
		error_at(tspan(t, t->i, t->i + 1), "unexpected text after the value in [build]");
		t->errors++;
		skip_line(t);
	}
}

/* [target] belongs to the backend; the key read so far is opt (docs/avr.md
 * §1): "size", "speed" or "debug". device and clock are left to later
 * tasks (--target gives the device). */
static void toml_target_key(struct toml *t, struct ct_project *pr)
{
	uint32_t ka = t->i;
	while (t->i < t->len && (t->s[t->i] == '_' || (t->s[t->i] >= 'a' && t->s[t->i] <= 'z')))
		t->i++;
	uint32_t kb = t->i;
	skip_ws(t, 0);
	if (kb - ka != 3 || strncmp(t->s + ka, "opt", 3) || t->i >= t->len || t->s[t->i] != '=') {
		skip_line(t);
		return;
	}
	t->i++;
	skip_ws(t, 0);
	char v[16];
	uint32_t va = t->i;
	if (t->i >= t->len || t->s[t->i] != '"' || toml_string(t, v, sizeof v) != 0 ||
	    (strcmp(v, "size") && strcmp(v, "speed") && strcmp(v, "debug"))) {
		if (!t->errors) {
			error_at(tspan(t, va, t->i), "[target] opt must be \"size\", \"speed\" or "
				 "\"debug\"");
			t->errors++;
		}
		skip_line(t);
		return;
	}
	pr->opt = v[0] == 's' ? (v[1] == 'i' ? 1 : 2) : 3;
	skip_ws(t, 0);
	if (t->i < t->len && t->s[t->i] != '\n') {
		error_at(tspan(t, t->i, t->i + 1), "unexpected text after the value in [target]");
		t->errors++;
		skip_line(t);
	}
}

static int toml_load(struct ct_project *pr, const char *path)
{
	int file = diag_load_file(path);
	if (file < 0)
		return -1;
	const struct source_file *f = diag_file((uint32_t)file);
	struct toml t = {(uint32_t)file, f->text, 0, f->len, 0};
	int in_comptime = 0, in_build = 0, in_target = 0;
	while (t.i < t.len) {
		skip_ws(&t, 1);
		if (t.i >= t.len)
			break;
		if (t.s[t.i] == '[') {
			uint32_t a = ++t.i;
			while (t.i < t.len && t.s[t.i] != ']' && t.s[t.i] != '\n')
				t.i++;
			uint32_t b = t.i;
			while (b > a && (t.s[b - 1] == ' ' || t.s[b - 1] == '\t'))
				b--;
			while (a < b && (t.s[a] == ' ' || t.s[a] == '\t'))
				a++;
			in_comptime = b - a == 8 && !strncmp(t.s + a, "comptime", 8);
			in_build = b - a == 5 && !strncmp(t.s + a, "build", 5);
			in_target = b - a == 6 && !strncmp(t.s + a, "target", 6);
			if (b - a > 9 && !strncmp(t.s + a, "comptime.", 9)) {
				error_at(tspan(&t, a, b), "[comptime] takes keys, not subtables: write "
					 "'allow = [...]' under [comptime]");
				t.errors++;
			}
			skip_line(&t);
			continue;
		}
		if (in_build) {
			toml_build_key(&t, pr);
			continue;
		}
		if (in_target) {
			toml_target_key(&t, pr);
			continue;
		}
		if (!in_comptime) {
			skip_line(&t);
			continue;
		}
		uint32_t ka = t.i;
		while (t.i < t.len && (t.s[t.i] == '_' || t.s[t.i] == '-' ||
				       (t.s[t.i] >= 'a' && t.s[t.i] <= 'z') ||
				       (t.s[t.i] >= 'A' && t.s[t.i] <= 'Z') ||
				       (t.s[t.i] >= '0' && t.s[t.i] <= '9')))
			t.i++;
		uint32_t kb = t.i;
		char key[64];
		snprintf(key, sizeof key, "%.*s", (int)(kb - ka), t.s + ka);
		skip_ws(&t, 0);
		if (kb == ka || t.i >= t.len || t.s[t.i] != '=') {
			error_at(tspan(&t, ka, t.i), "expected 'key = value' in [comptime]");
			t.errors++;
			skip_line(&t);
			continue;
		}
		t.i++;
		toml_comptime_key(&t, pr, key, ka, kb);
		skip_ws(&t, 0);
		if (t.i < t.len && t.s[t.i] != '\n') {
			error_at(tspan(&t, t.i, t.i + 1), "unexpected text after the value in "
				 "[comptime]");
			t.errors++;
			skip_line(&t);
		}
	}
	return t.errors ? -1 : 0;
}

int ct_project_load(struct ct_project *pr, const struct program *p)
{
	const char *prefix = p->proj ? p->proj : "";
	char *dir = realpath(prefix[0] ? prefix : ".", NULL);
	if (!dir) {
		error_plain("cannot resolve the project directory '%s': %s", prefix, strerror(errno));
		return -1;
	}
	pr->dir = dir;
	pr->prefix = prefix;
	if (!p->toml)
		return 0;
	char path[CT_MAX_PATH + 16];
	snprintf(path, sizeof path, "%smote.toml", prefix);
	return toml_load(pr, path);
}

void ct_project_free(struct ct_project *pr)
{
	free(pr->dir);
	for (int i = 0; i < pr->nallow; i++)
		free(pr->allow[i]);
	for (int i = 0; i < pr->nreads; i++) {
		free(pr->reads[i].path);
		free(pr->reads[i].real);
	}
	memset(pr, 0, sizeof *pr);
}

/* ---- reads --------------------------------------------------------------- */

static const char outside_msg[] =
	"'%s' is outside the project; comptime reads only files under the directory of "
	"mote.toml and the directories in [comptime] allow";

uint8_t *ct_read_file(struct ct_project *pr, arena *a, const char *path, size_t max,
		      size_t *len, char *err, size_t errlen)
{
	char joined[PATH_MAX + CT_MAX_PATH + 2], norm[PATH_MAX + CT_MAX_PATH + 2];
	if (!path[0]) {
		snprintf(err, errlen, "the path is empty");
		return NULL;
	}
	if (path[0] == '/')
		snprintf(joined, sizeof joined, "%s", path);
	else
		snprintf(joined, sizeof joined, "%s/%s", pr->dir, path);
	if (normalize(joined, norm, sizeof norm) != 0) {
		snprintf(err, errlen, "the path '%s' is too long", path);
		return NULL;
	}
	/* First by name, so a path outside is refused whether or not it
	 * exists; then by the file it resolves to, so a symbolic link cannot
	 * lead out either. */
	char *real = realpath(norm, NULL);
	if (!allowed(pr, norm) && !(real && allowed(pr, real))) {
		snprintf(err, errlen, outside_msg, path);
		free(real);
		return NULL;
	}
	if (!real) {
		snprintf(err, errlen, "cannot read '%s': %s", path, strerror(errno));
		return NULL;
	}
	if (!allowed(pr, real)) {
		snprintf(err, errlen, outside_msg, path);
		free(real);
		return NULL;
	}
	struct stat st;
	FILE *f = NULL;
	if (stat(real, &st) != 0 || !S_ISREG(st.st_mode) || !(f = fopen(real, "rb"))) {
		snprintf(err, errlen, "cannot read '%s': %s", path,
			 errno && !(stat(real, &st) == 0 && !S_ISREG(st.st_mode)) ? strerror(errno)
			 : "not a regular file");
		free(real);
		return NULL;
	}
	if ((uint64_t)st.st_size > max) {
		snprintf(err, errlen, "'%s' is %" PRIu64 " bytes, more than the comptime memory "
			 "budget leaves", path, (uint64_t)st.st_size);
		fclose(f);
		free(real);
		return NULL;
	}
	size_t n = (size_t)st.st_size;
	uint8_t *buf = arena_alloc(a, n ? n : 1);
	if (fread(buf, 1, n, f) != n) {
		snprintf(err, errlen, "cannot read '%s': short read", path);
		fclose(f);
		free(real);
		return NULL;
	}
	fclose(f);
	*len = n;

	for (int i = 0; i < pr->nreads; i++)
		if (!strcmp(pr->reads[i].real, real)) {
			free(real);
			return buf;
		}
	if (pr->nreads == CT_MAX_READS) {
		snprintf(err, errlen, "comptime reads more than %d files", CT_MAX_READS);
		free(real);
		return NULL;
	}
	struct ct_read *r = &pr->reads[pr->nreads++];
	r->real = real;
	r->size = n;
	ct_sha256(buf, n, r->sha256);
	char rel[PATH_MAX + CT_MAX_PATH];
	relative(pr->dir, real, rel, sizeof rel);
	r->path = xstrdup(rel);
	return buf;
}

/* ---- mote.lock ----------------------------------------------------------- */

static int read_cmp(const void *a, const void *b)
{
	return strcmp(((const struct ct_read *)a)->path, ((const struct ct_read *)b)->path);
}

char *ct_lock_text(const struct ct_project *pr, size_t *len)
{
	struct ct_read *sorted = malloc(((size_t)pr->nreads + 1) * sizeof *sorted);
	if (!sorted)
		abort();
	memcpy(sorted, pr->reads, (size_t)pr->nreads * sizeof *sorted);
	qsort(sorted, (size_t)pr->nreads, sizeof *sorted, read_cmp);
	size_t cap = 256 + (size_t)pr->nreads * (CT_MAX_PATH + PATH_MAX + 160), n = 0;
	char *s = malloc(cap);
	if (!s)
		abort();
	n += (size_t)snprintf(s + n, cap - n,
			      "# mote.lock: files read at compile time, written by mote. Do not edit.\n"
			      "version = 1\n");
	for (int i = 0; i < pr->nreads; i++) {
		char hex[65];
		for (int j = 0; j < 32; j++)
			snprintf(hex + 2 * j, 3, "%02x", sorted[i].sha256[j]);
		n += (size_t)snprintf(s + n, cap - n, "\n[[read]]\npath = \"%s\"\nsize = %" PRIu64
				      "\nsha256 = \"%s\"\n", sorted[i].path, sorted[i].size, hex);
	}
	free(sorted);
	*len = n;
	return s;
}

int ct_write_lock(struct ct_project *pr)
{
	char path[CT_MAX_PATH + 16], tmp[CT_MAX_PATH + 32];
	snprintf(path, sizeof path, "%smote.lock", pr->prefix);
	struct stat st;
	int exists = stat(path, &st) == 0;
	if (!pr->nreads && !exists)
		return 0;
	size_t len;
	char *text = ct_lock_text(pr, &len);
	/* Unchanged: leave the file (and its timestamp) alone. */
	if (exists && (size_t)st.st_size == len) {
		FILE *f = fopen(path, "rb");
		char *old = malloc(len + 1);
		if (!old)
			abort();
		int same = f && fread(old, 1, len, f) == len && !memcmp(old, text, len);
		if (f)
			fclose(f);
		free(old);
		if (same) {
			free(text);
			return 0;
		}
	}
	snprintf(tmp, sizeof tmp, "%smote.lock.tmp", pr->prefix);
	FILE *f = fopen(tmp, "wb");
	int ok = f && fwrite(text, 1, len, f) == len;
	if (f && fclose(f) != 0)
		ok = 0;
	if (!ok || rename(tmp, path) != 0) {
		error_plain("cannot write %s: %s", path, strerror(errno));
		remove(tmp);
		free(text);
		return -1;
	}
	free(text);
	return 0;
}
