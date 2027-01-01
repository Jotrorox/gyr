/* The comptime interpreter's contact with the file system: the [comptime]
 * table of gyr.toml, the policy for io.read*, SHA-256, and gyr.lock.
 * See docs/comptime.md §4 and §5. */

#define _XOPEN_SOURCE 700

#include "comptime.h"
#include "cores.h"
#include "host.h"
#include "path.h"
#include "sha256.h"
#include "stacks.h"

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
	size_t n = 0, root = path_root_len(in);
	const char *s = in;
	if (cap < root + 1 || !root)
		return -1;
	memcpy(out, s, root);
	if (root == 3)
		out[2] = '/';
	n = root;
	s += root - 1;   /* at the root's '/' */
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
			while (n > root && out[n - 1] != '/')
				n--;
			if (n > root)
				n--;
		} else {
			if (n + len + 2 > cap)
				return -1;
			if (n > root)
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
 * leaves dir, so gyr.lock reads the same on every machine. */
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

/* ---- gyr.toml ----------------------------------------------------------- */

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
		error_at(tspan(t, start, t->i), "unterminated string in gyr.toml");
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
	if (path_root_len(dir))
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

int ct_parse_clock(const char *s, uint32_t *hz)
{
	uint64_t whole = 0, frac = 0, fdiv = 1;
	int digits = 0;
	const char *q = s;
	for (; (*q >= '0' && *q <= '9') || *q == '_'; q++) {
		if (*q == '_')
			continue;
		if (whole > UINT32_MAX)
			return -1;
		whole = whole * 10 + (uint64_t)(*q - '0');
		digits++;
	}
	if (*q == '.') {
		for (q++; *q >= '0' && *q <= '9'; q++) {
			if (fdiv >= 1000000000u)
				return -1;
			frac = frac * 10 + (uint64_t)(*q - '0');
			fdiv *= 10;
		}
	}
	while (*q == ' ')
		q++;
	uint64_t unit = !strcmp(q, "Hz") ? 1 : !strcmp(q, "kHz") ? 1000 : !strcmp(q, "MHz") ? 1000000
		: 0;
	if (!digits || !unit || whole > UINT32_MAX || (frac * unit) % fdiv)
		return -1;
	uint64_t v = whole * unit + frac * unit / fdiv;
	if (v == 0 || v > UINT32_MAX)
		return -1;
	*hz = (uint32_t)v;
	return 0;
}

/* The key at t->i and its '='; *ka, *kb its span. Returns 0, or -1 (the
 * line skipped) when there is no 'key ='. */
static int toml_key(struct toml *t, char *key, size_t cap, uint32_t *ka, uint32_t *kb,
		    const char *table)
{
	*ka = t->i;
	while (t->i < t->len && (t->s[t->i] == '_' || t->s[t->i] == '-' ||
				 (t->s[t->i] >= 'a' && t->s[t->i] <= 'z') ||
				 (t->s[t->i] >= 'A' && t->s[t->i] <= 'Z') ||
				 (t->s[t->i] >= '0' && t->s[t->i] <= '9')))
		t->i++;
	*kb = t->i;
	snprintf(key, cap, "%.*s", (int)(*kb - *ka), t->s + *ka);
	skip_ws(t, 0);
	if (*kb == *ka || t->i >= t->len || t->s[t->i] != '=') {
		error_at(tspan(t, *ka, t->i), "expected 'key = value' in [%s]", table);
		t->errors++;
		skip_line(t);
		return -1;
	}
	t->i++;
	skip_ws(t, 0);
	return 0;
}

/* The rest of the line after a value: nothing but a comment. */
static void toml_eol(struct toml *t, const char *table)
{
	skip_ws(t, 0);
	if (t->i < t->len && t->s[t->i] != '\n') {
		error_at(tspan(t, t->i, t->i + 1), "unexpected text after the value in [%s]", table);
		t->errors++;
		skip_line(t);
	}
}

/* A string value for [table] key into v; reports what it should be. */
static int toml_str_value(struct toml *t, char *v, size_t cap, const char *table, const char *key,
			  const char *what)
{
	uint32_t va = t->i;
	if (t->i < t->len && t->s[t->i] == '"')
		return toml_string(t, v, cap);
	skip_line(t);
	error_at(tspan(t, va, t->i), "[%s] %s must be %s", table, key, what);
	t->errors++;
	return -1;
}

/* A clock value ("16.5MHz") for [table] clock. */
static void toml_clock(struct toml *t, const char *table, uint32_t *hz)
{
	char v[64];
	uint32_t va = t->i;
	static const char what[] = "a clock in Hz, kHz or MHz, as in clock = \"16.5MHz\"";
	if (toml_str_value(t, v, sizeof v, table, "clock", what) != 0)
		return;
	if (!strcmp(v, "dynamic")) {
		error_at(tspan(t, va, t->i), "[%s] clock = \"dynamic\" (a clock changed at run time) "
			 "is not in Phase 1", table);
		t->errors++;
		return;
	}
	if (ct_parse_clock(v, hz) != 0) {
		error_at(tspan(t, va, t->i), "[%s] clock must be %s, not \"%s\"", table, what, v);
		t->errors++;
		return;
	}
	toml_eol(t, table);
}

/* [target] (docs/manifest.md §13, docs/avr.md §1): opt ("size", "speed"
 * or "debug"), device (the part, as --target names it) and clock (the
 * system clock the part runs at). Other keys are left to the tasks that
 * own them. */
static void toml_target_key(struct toml *t, struct ct_project *pr)
{
	char key[64];
	uint32_t ka, kb;
	if (toml_key(t, key, sizeof key, &ka, &kb, "target") != 0)
		return;
	if (!strcmp(key, "clock")) {
		toml_clock(t, "target", &pr->cfg.clock);
		return;
	}
	if (!strcmp(key, "device")) {
		char v[64];
		uint32_t va = t->i;
		if (toml_str_value(t, v, sizeof v, "target", "device", "a part's name, as in device = "
				   "\"attiny85\"") != 0)
			return;
		if (!v[0] || strlen(v) >= sizeof pr->cfg.device || strchr(v, '.') || strchr(v, '/')) {
			error_at(tspan(t, va, t->i), "[target] device must be a part's name, as in "
				 "device = \"attiny85\" (or \"none\")");
			t->errors++;
			return;
		}
		if (!strcmp(v, "none")) {   /* no part, and not the native host either */
			toml_eol(t, "target");
			return;
		}
		snprintf(pr->cfg.device, sizeof pr->cfg.device, "%.*s", (int)sizeof pr->cfg.device - 1,
			 v);
		toml_eol(t, "target");
		return;
	}
	if (!strcmp(key, "arch")) {
		/* the part's core section (docs/manifest.md §24.10): the driver
		 * reads it before the program is loaded again */
		char v[16];
		uint32_t va = t->i;
		if (toml_str_value(t, v, sizeof v, "target", "arch", "\"arm\" or \"riscv\"") != 0)
			return;
		if (strcmp(v, "arm") && strcmp(v, "riscv")) {
			error_at(tspan(t, va, t->i), "[target] arch must be \"arm\" or \"riscv\" (the "
				 "core section of the part's manifest), not \"%s\"", v);
			t->errors++;
			return;
		}
		toml_eol(t, "target");
		return;
	}
	if (!strcmp(key, "boot2")) {
		/* the second-stage loader of the manifest's BOOT2 (docs/manifest.md
		 * §16.6); the manifest pass checks the name */
		char v[64];
		uint32_t va = t->i;
		if (toml_str_value(t, v, sizeof v, "target", "boot2", "a second-stage loader's name, as "
				   "in boot2 = \"w25q080\"") != 0)
			return;
		if (!v[0] || strlen(v) >= sizeof pr->cfg.boot2) {
			error_at(tspan(t, va, t->i), "[target] boot2 must name a second-stage loader of "
				 "the part's BOOT2, as in boot2 = \"w25q080\"");
			t->errors++;
			return;
		}
		snprintf(pr->cfg.boot2, sizeof pr->cfg.boot2, "%.*s", (int)sizeof pr->cfg.boot2 - 1,
			 v);
		toml_eol(t, "target");
		return;
	}
	if (!strcmp(key, "host")) {
		char v[64];
		uint32_t va = t->i;
		if (toml_str_value(t, v, sizeof v, "target", "host", "a host's name, as in host = "
				   "\"linux-aarch64\"") != 0)
			return;
		if (!v[0] || strlen(v) >= sizeof pr->cfg.host || strchr(v, '.') || strchr(v, '/')) {
			error_at(tspan(t, va, t->i), "[target] host must be a host's name, as in "
				 "host = \"linux-aarch64\"");
			t->errors++;
			return;
		}
		snprintf(pr->cfg.host, sizeof pr->cfg.host, "%.*s", (int)sizeof pr->cfg.host - 1, v);
		toml_eol(t, "target");
		return;
	}
	if (!strcmp(key, "link")) {
		char v[32];
		uint32_t va = t->i;
		if (toml_str_value(t, v, sizeof v, "target", "link", "\"static\" or \"dynamic\"") != 0)
			return;
		if (strcmp(v, "static") && strcmp(v, "dynamic")) {
			error_at(tspan(t, va, t->i), "[target] link must be \"static\" or \"dynamic\", "
				 "not \"%s\"", v);
			t->errors++;
			return;
		}
		snprintf(pr->cfg.link_mode, sizeof pr->cfg.link_mode, "%.*s",
			 (int)sizeof pr->cfg.link_mode - 1, v);   /* checked above */
		toml_eol(t, "target");
		return;
	}
	if (!strcmp(key, "wake")) {   /* docs/os.md §3.4: checked against the host's manifest */
		char v[32];
		uint32_t va = t->i;
		if (toml_str_value(t, v, sizeof v, "target", "wake", "\"io_uring\", \"epoll\", "
				   "\"kqueue\" or \"iocp\"") != 0)
			return;
		if (strcmp(v, "io_uring") && strcmp(v, "epoll") && strcmp(v, "kqueue") &&
		    strcmp(v, "iocp")) {
			error_at(tspan(t, va, t->i), "[target] wake must be \"io_uring\", \"epoll\", "
				 "\"kqueue\" or \"iocp\", not \"%s\"", v);
			t->errors++;
			return;
		}
		snprintf(pr->cfg.wake, sizeof pr->cfg.wake, "%.*s", (int)sizeof pr->cfg.wake - 1,
			 v);   /* checked above */
		pr->cfg.wake_sp = tspan(t, va, t->i);
		toml_eol(t, "target");
		return;
	}
	if (strcmp(key, "opt")) {
		skip_line(t);
		return;
	}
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
	toml_eol(t, "target");
}

/* [target.PART]: the overrides for one part; Phase 1 has clock. */
static void toml_part_key(struct toml *t, struct ct_project *pr, const char *part, const char *table)
{
	char key[64];
	uint32_t ka, kb;
	if (toml_key(t, key, sizeof key, &ka, &kb, table) != 0)
		return;
	if (strcmp(key, "clock")) {
		error_at(tspan(t, ka, kb), "unknown key '%s' in [%s]; Phase 1 overrides clock", key,
			 table);
		t->errors++;
		skip_line(t);
		return;
	}
	uint32_t i = 0;
	while (i < pr->cfg.nclocks && strcmp(pr->cfg.clocks[i].part, part))
		i++;
	if (i == CFG_MAX_CLOCKS) {
		error_at(tspan(t, ka, kb), "gyr.toml overrides the clock of more than CFG_MAX_CLOCKS "
			 "= %d parts", CFG_MAX_CLOCKS);
		t->errors++;
		skip_line(t);
		return;
	}
	uint32_t hz = 0;
	toml_clock(t, table, &hz);
	if (!hz)
		return;
	if (i == pr->cfg.nclocks)
		pr->cfg.nclocks++;
	snprintf(pr->cfg.clocks[i].part, sizeof pr->cfg.clocks[i].part, "%s", part);
	pr->cfg.clocks[i].hz = hz;
}

/* An integer (decimal, or 0x hexadecimal; underscores allowed). */
static int toml_uint(struct toml *t, uint64_t *out)
{
	uint64_t v = 0;
	int base = 10, digits = 0;
	if (t->i + 1 < t->len && t->s[t->i] == '0' && t->s[t->i + 1] == 'x') {
		base = 16;
		t->i += 2;
	}
	for (; t->i < t->len; t->i++) {
		char c = t->s[t->i];
		int d = c >= '0' && c <= '9' ? c - '0' : base == 16 && c >= 'a' && c <= 'f' ? c - 'a' + 10
			: base == 16 && c >= 'A' && c <= 'F' ? c - 'A' + 10 : c == '_' ? -2 : -1;
		if (d == -1)
			break;
		if (d == -2)
			continue;
		if (v > (UINT32_MAX - (uint64_t)d) / (uint64_t)base)
			return -1;
		v = v * (uint64_t)base + (uint64_t)d;
		digits++;
	}
	*out = v;
	return digits ? 0 : -1;
}

/* [flash] (docs/flash.md §2): programmer ("stk500v1" or "micronucleus")
 * and bootloader (where a resident bootloader starts). */
static void toml_flash_key(struct toml *t, struct ct_project *pr)
{
	char key[64];
	uint32_t ka, kb;
	if (toml_key(t, key, sizeof key, &ka, &kb, "flash") != 0)
		return;
	if (!strcmp(key, "programmer")) {
		char v[32];
		uint32_t va = t->i;
		static const char what[] = "\"stk500v1\" (an Arduino running ArduinoISP), "
			"\"arduino\" (a bootloader speaking STK500v1, as the Uno's optiboot), "
			"\"micronucleus\" (a USB bootloader, through avrdude), \"uf2\" (a UF2 file "
			"copied to the boot ROM's USB drive), \"cmsis-dap\" (a debug probe over SWD) or "
			"\"esp\" (an ESP part's ROM loader, docs/targets.md)";
		if (toml_str_value(t, v, sizeof v, "flash", "programmer", what) != 0)
			return;
		if (strcmp(v, "stk500v1") && strcmp(v, "arduino") && strcmp(v, "micronucleus") &&
		    strcmp(v, "uf2") && strcmp(v, "cmsis-dap") && strcmp(v, "esp")) {
			error_at(tspan(t, va, t->i), "[flash] programmer must be %s, not \"%s\"", what, v);
			t->errors++;
			return;
		}
		snprintf(pr->cfg.programmer, sizeof pr->cfg.programmer, "%.*s",
			 (int)sizeof pr->cfg.programmer - 1, v);   /* checked above */
		toml_eol(t, "flash");
		return;
	}
	if (!strcmp(key, "bootloader")) {
		uint32_t va = t->i;
		uint64_t v;
		if (toml_uint(t, &v) != 0 || v == 0) {
			skip_line(t);
			error_at(tspan(t, va, t->i), "[flash] bootloader must be the address where the "
				 "bootloader starts, as in bootloader = 0x1780");
			t->errors++;
			return;
		}
		pr->cfg.bootloader = (uint32_t)v;
		toml_eol(t, "flash");
		return;
	}
	if (!strcmp(key, "baud")) {
		uint32_t va = t->i;
		uint64_t v;
		if (toml_uint(t, &v) != 0 || v == 0 || v > 1000000) {
			skip_line(t);
			error_at(tspan(t, va, t->i), "[flash] baud must be the programmer's rate, as in "
				 "baud = 115200");
			t->errors++;
			return;
		}
		pr->cfg.baud = (uint32_t)v;
		toml_eol(t, "flash");
		return;
	}
	error_at(tspan(t, ka, kb), "unknown key '%s' in [flash]; expected programmer, bootloader "
		 "or baud", key);
	t->errors++;
	skip_line(t);
}

/* A size ("4 KB", "512 B", "1.5 KB"; KB is 1024 bytes) in bytes, 1 to
 * 65535; 0 when v is not one. */
static uint64_t mem_size_max(const char *v, uint64_t max);

/* A pinned stack's size: at most 65535 bytes ("N B", "N KB") on a part,
 * whose tops are u16 offsets; up to 1 GiB ("N MB") on a host, whose
 * pinned stack is a reservation (docs/stacks.md §11.1). The toml pass
 * knows the part only when the project names it; stacks_check refuses a
 * part's larger one otherwise. */
static uint32_t mem_size(const char *v, int part)
{
	return (uint32_t)mem_size_max(v, part ? 65535 : 1u << 30);
}

/* A size in B, KB, MB or GB (KiB, MiB, GiB; 1024 each; MB only when max
 * is above 65535, GB above 1 GiB), a decimal point allowed, from 1 byte to
 * max, or 0. */
static uint64_t mem_size_max(const char *v, uint64_t max)
{
	const char *q = v;
	uint64_t whole = 0, frac = 0, fdiv = 1;
	int digits = 0;
	for (; *q >= '0' && *q <= '9'; q++, digits++)
		if (whole < 1000000)
			whole = whole * 10 + (uint64_t)(*q - '0');
	if (*q == '.')
		for (q++; *q >= '0' && *q <= '9'; q++)
			if (fdiv < 1000000) {
				frac = frac * 10 + (uint64_t)(*q - '0');
				fdiv *= 10;
			}
	while (*q == ' ')
		q++;
	uint64_t unit = !strcmp(q, "B") ? 1 : !strcmp(q, "KB") || !strcmp(q, "KiB") ? 1024 :
		max > 65535 && (!strcmp(q, "MB") || !strcmp(q, "MiB")) ? 1024 * 1024 :
		max > (1u << 30) && (!strcmp(q, "GB") || !strcmp(q, "GiB")) ? 1024u * 1024 * 1024 : 0;
	uint64_t bytes = whole * unit + frac * unit / fdiv;
	if (!digits || !unit || (frac * unit) % fdiv || bytes == 0 || bytes > max)
		return 0;
	return bytes;
}

/* [memory] stacks = { clients = "4 KB", … }: the named stacks (docs/
 * stacks.md §11.1), at most CFG_MAX_PINNED. */
static void toml_stacks(struct toml *t, struct ct_project *pr)
{
	static const char what[] = "a table of named sizes, as in stacks = { clients = \"4 KB\" }";
	uint32_t va = t->i;
	if (t->i >= t->len || t->s[t->i] != '{') {
		skip_line(t);
		error_at(tspan(t, va, t->i), "[memory] stacks must be %s", what);
		t->errors++;
		return;
	}
	t->i++;
	for (;;) {
		skip_ws(t, 0);
		if (t->i < t->len && t->s[t->i] == '}') {
			t->i++;
			break;
		}
		uint32_t ka = t->i;
		while (t->i < t->len && (t->s[t->i] == '_' || (t->s[t->i] >= 'a' && t->s[t->i] <= 'z') ||
					 (t->s[t->i] >= 'A' && t->s[t->i] <= 'Z') ||
					 (t->s[t->i] >= '0' && t->s[t->i] <= '9')))
			t->i++;
		uint32_t kb = t->i;
		skip_ws(t, 0);
		char v[64];
		if (kb == ka || kb - ka >= sizeof pr->cfg.pinned[0].name || t->i >= t->len ||
		    t->s[t->i] != '=') {
			skip_line(t);
			error_at(tspan(t, va, t->i), "[memory] stacks must be %s", what);
			t->errors++;
			return;
		}
		t->i++;
		skip_ws(t, 0);
		uint32_t sa = t->i;
		if (t->i >= t->len || t->s[t->i] != '"' || toml_string(t, v, sizeof v) != 0) {
			skip_line(t);
			error_at(tspan(t, va, t->i), "[memory] stacks must be %s", what);
			t->errors++;
			return;
		}
		int part = pr->cfg.device[0] && !pr->cfg.host[0];
		uint32_t bytes = mem_size(v, part);
		if (!bytes) {
			if (part)
				error_at(tspan(t, sa, t->i), "the stack '%.*s' must have a size in B or KB, "
					 "at most 65535 bytes, not \"%s\"", (int)(kb - ka), t->s + ka, v);
			else
				error_at(tspan(t, sa, t->i), "the stack '%.*s' must have a size in B, KB or "
					 "MB, at most 65535 bytes on a part and 1 GB on a host, not \"%s\"",
					 (int)(kb - ka), t->s + ka, v);
			t->errors++;
		} else if (pr->cfg.npinned == CFG_MAX_PINNED) {
			error_at(tspan(t, ka, kb), "more than CFG_MAX_PINNED (%d) named stacks",
				 CFG_MAX_PINNED);
			t->errors++;
		} else {
			uint32_t k = pr->cfg.npinned++;
			snprintf(pr->cfg.pinned[k].name, sizeof pr->cfg.pinned[k].name, "%.*s",
				 (int)(kb - ka), t->s + ka);
			pr->cfg.pinned[k].bytes = bytes;
			pr->cfg.pinned[k].sp = tspan(t, ka, t->i);
		}
		skip_ws(t, 0);
		if (t->i < t->len && t->s[t->i] == ',')
			t->i++;
	}
	toml_eol(t, "memory");
}

/* [memory] net = { connections = 16, rx = "536 B", tx = "536 B", sockets =
 * 2, udp = "512 B" }: std.net's buffers (docs/net.md §3). connections and
 * sockets are counts, the others sizes; each has its range. */
static const struct {
	const char *key;
	int size;
	uint32_t min, max;
	const char *eg;
} net_keys[] = {
	{"connections", 0, 1, NET_MAX_CONNECTIONS, ""},
	{"rx", 1, NET_MIN_BUF, NET_MAX_BUF, "536 B"},
	{"tx", 1, NET_MIN_BUF, NET_MAX_BUF, "536 B"},
	{"sockets", 0, 1, NET_MAX_SOCKETS, ""},
	{"udp", 1, NET_MIN_BUF, NET_MAX_UDP, "512 B"},
};
#define NET_KEYS (sizeof net_keys / sizeof net_keys[0])

/* The value of key k written as v (a string when quoted): 0 when it is
 * not one of k's. */
static uint32_t net_value(uint32_t k, int quoted, const char *v)
{
	uint64_t n = 0;
	if (quoted != net_keys[k].size)
		return 0;
	if (quoted) {
		n = mem_size(v, 1);
	} else {
		for (const char *q = v; *q; q++) {
			if (*q < '0' || *q > '9' || n > 100000)
				return 0;
			n = n * 10 + (uint64_t)(*q - '0');
		}
	}
	return n >= net_keys[k].min && n <= net_keys[k].max ? (uint32_t)n : 0;
}

static uint32_t *net_slot(struct project_cfg *cfg, uint32_t k)
{
	uint32_t *slots[] = {&cfg->net.connections, &cfg->net.rx, &cfg->net.tx, &cfg->net.sockets,
			     &cfg->net.udp};
	return slots[k];
}

static void toml_net(struct toml *t, struct ct_project *pr)
{
	static const char what[] = "a table, as in net = { connections = 16, rx = \"536 B\", tx = "
				   "\"536 B\" }";
	uint32_t va = t->i;
	if (t->i >= t->len || t->s[t->i] != '{')
		goto shape;
	t->i++;
	for (;;) {
		skip_ws(t, 0);
		if (t->i < t->len && t->s[t->i] == '}') {
			t->i++;
			break;
		}
		uint32_t ka = t->i;
		while (t->i < t->len && t->s[t->i] >= 'a' && t->s[t->i] <= 'z')
			t->i++;
		uint32_t kb = t->i;
		skip_ws(t, 0);
		if (kb == ka || t->i >= t->len || t->s[t->i] != '=')
			goto shape;
		t->i++;
		skip_ws(t, 0);
		uint32_t k = 0;
		while (k < NET_KEYS && (strlen(net_keys[k].key) != kb - ka ||
					memcmp(net_keys[k].key, t->s + ka, kb - ka)))
			k++;
		uint32_t sa = t->i;
		char v[64] = "";
		int quoted = t->i < t->len && t->s[t->i] == '"';
		if (quoted) {
			if (toml_string(t, v, sizeof v) != 0)
				goto shape;
		} else {
			while (t->i < t->len && t->s[t->i] != ',' && t->s[t->i] != '}' &&
			       t->s[t->i] != ' ' && t->s[t->i] != '\n')
				t->i++;
			if (t->i == sa)
				goto shape;
			snprintf(v, sizeof v, "%.*s", (int)(t->i - sa), t->s + sa);
		}
		uint32_t n = k < NET_KEYS ? net_value(k, quoted, v) : 0;
		if (k == NET_KEYS) {
			error_at(tspan(t, ka, kb), "unknown key '%.*s' in [memory] net; expected "
				 "connections, rx, tx, sockets or udp", (int)(kb - ka), t->s + ka);
			t->errors++;
		} else if (!n && net_keys[k].size) {
			error_at(tspan(t, sa, t->i), "[memory] net: %s must be a size from %u B to %u B, "
				 "as in %s = \"%s\", not %s%s%s", net_keys[k].key, net_keys[k].min,
				 net_keys[k].max, net_keys[k].key, net_keys[k].eg, quoted ? "\"" : "", v,
				 quoted ? "\"" : "");
			t->errors++;
		} else if (!n) {
			error_at(tspan(t, sa, t->i), "[memory] net: %s must be a number from %u to %u, "
				 "not %s%s%s", net_keys[k].key, net_keys[k].min, net_keys[k].max,
				 quoted ? "\"" : "", v, quoted ? "\"" : "");
			t->errors++;
		} else {
			*net_slot(&pr->cfg, k) = n;
		}
		skip_ws(t, 0);
		if (t->i < t->len && t->s[t->i] == ',')
			t->i++;
	}
	toml_eol(t, "memory");
	return;
shape:
	skip_line(t);
	error_at(tspan(t, va, t->i), "[memory] net must be %s", what);
	t->errors++;
}

/* [memory] (docs/stacks.md §5): data, the region the data stacks are
 * split from, and stacks = { name = "N KB", … }, the named stacks pinned in
 * it, each holding one #[pool(dynamic, stack = name)] (§11.1). */
static void toml_tls(struct toml *t, struct ct_project *pr);

static void toml_memory_key(struct toml *t, struct ct_project *pr)
{
	char key[64];
	uint32_t ka, kb;
	if (toml_key(t, key, sizeof key, &ka, &kb, "memory") != 0)
		return;
	if (!strcmp(key, "stacks")) {
		toml_stacks(t, pr);
		return;
	}
	if (!strcmp(key, "net")) {
		toml_net(t, pr);
		return;
	}
	if (!strcmp(key, "tls")) {
		toml_tls(t, pr);
		return;
	}
	if (strcmp(key, "data")) {
		error_at(tspan(t, ka, kb), "unknown key '%s' in [memory]; expected data, stacks, net or tls",
			 key);
		t->errors++;
		skip_line(t);
		return;
	}
	char v[64];
	uint32_t va = t->i;
	static const char what[] = "a size in B, KB, MB or GB, at most 65535 bytes on a part and "
		"1024 GB on a host, as in data = \"4 KB\"";
	if (toml_str_value(t, v, sizeof v, "memory", "data", what) != 0)
		return;
	uint64_t bytes = mem_size_max(v, DS_HOST_RESERVE_MAX);
	if (!bytes) {
		error_at(tspan(t, va, t->i), "[memory] data must be %s, not \"%s\"", what, v);
		t->errors++;
		return;
	}
	pr->cfg.data = bytes;
	pr->cfg.data_sp = tspan(t, va, t->i);
	toml_eol(t, "memory");
}

static void toml_cfg_str_list(struct toml *t, const char *table, const char *key,
			  char *out, size_t stride, uint32_t max, uint32_t *count)
{
	skip_ws(t, 0);
	if (t->i >= t->len || t->s[t->i] != '[') {
		error_at(tspan(t, t->i, t->i + 1), "[%s] %s must be an array of strings", table, key);
		t->errors++;
		skip_line(t);
		return;
	}
	t->i++;
	for (;;) {
		skip_ws(t, 1);
		if (t->i < t->len && t->s[t->i] == ']') {
			t->i++;
			toml_eol(t, table);
			return;
		}
		if (t->i >= t->len || t->s[t->i] != '"') {
			error_at(tspan(t, t->i, t->i + 1), "expected a string in [%s] %s", table, key);
			t->errors++;
			skip_line(t);
			return;
		}
		char elem[128];
		uint32_t a = t->i;
		if (toml_string(t, elem, sizeof elem) != 0)
			return;
		if (memchr(t->s + a, 0, t->i - a)) {
			error_at(tspan(t, a, t->i), "NUL in [%s] %s entry", table, key);
			t->errors++;
		} else if (*count >= max) {
			error_at(tspan(t, a, t->i), "[%s] %s has more than %u entries",
				 table, key, max);
			t->errors++;
		} else if (strlen(elem) >= stride) {
			error_at(tspan(t, a, t->i), "[%s] %s entry '%s' is too long",
				 table, key, elem);
			t->errors++;
		} else {
			snprintf(out + (size_t)(*count) * stride, stride, "%s", elem);
			(*count)++;
		}
		skip_ws(t, 1);
		if (t->i < t->len && t->s[t->i] == ',')
			t->i++;
		else if (t->i < t->len && t->s[t->i] == '"') {
			error_at(tspan(t, t->i, t->i + 1), "missing comma in [%s] %s", table, key);
			t->errors++;
		}
	}
}

/* [std] (docs/exec.md §14.1): exec, the executor async fn main runs on
 * ("full" or "micro"; without it, full where the part's CAPS has
 * datastacks), and tick, the full executor's time resolution ("1us",
 * "250us", "1ms": a whole number of microseconds). */
/* [std] features as a table (docs/tls.md §1): `{ net = ["tls"] }`, a
 * module's features by its name, each kept as "net.tls". */
static void toml_std_feature_table(struct toml *t, struct ct_project *pr)
{
	uint32_t va = t->i;
	t->i++;   /* the '{' */
	for (;;) {
		skip_ws(t, 0);
		if (t->i < t->len && t->s[t->i] == '}') {
			t->i++;
			toml_eol(t, "std");
			return;
		}
		uint32_t ka = t->i;
		while (t->i < t->len && ((t->s[t->i] >= 'a' && t->s[t->i] <= 'z') ||
					 (t->s[t->i] >= '0' && t->s[t->i] <= '9') || t->s[t->i] == '_'))
			t->i++;
		uint32_t kb = t->i;
		skip_ws(t, 0);
		if (kb == ka || kb - ka > 15 || t->i >= t->len || t->s[t->i] != '=')
			goto shape;
		t->i++;
		skip_ws(t, 0);
		if (t->i >= t->len || t->s[t->i] != '[')
			goto shape;
		t->i++;
		for (;;) {
			skip_ws(t, 0);
			if (t->i < t->len && t->s[t->i] == ']') {
				t->i++;
				break;
			}
			char elem[32];
			uint32_t a = t->i;
			if (t->i >= t->len || t->s[t->i] != '"' || toml_string(t, elem, sizeof elem) != 0)
				goto shape;
			if (pr->cfg.nstd_features >= 16) {
				error_at(tspan(t, a, t->i), "[std] features has more than 16 entries");
				t->errors++;
			} else if ((size_t)(kb - ka) + 1 + strlen(elem) >= sizeof pr->cfg.std_features[0]) {
				error_at(tspan(t, a, t->i), "[std] features entry '%.*s.%s' is too long",
					 (int)(kb - ka), t->s + ka, elem);
				t->errors++;
			} else {
				/* "KEY.ELEM", its length checked above */
				char *d = pr->cfg.std_features[pr->cfg.nstd_features++];
				size_t kl = kb - ka;
				memcpy(d, t->s + ka, kl);
				d[kl] = '.';
				memcpy(d + kl + 1, elem, strlen(elem) + 1);
			}
			skip_ws(t, 0);
			if (t->i < t->len && t->s[t->i] == ',')
				t->i++;
		}
		skip_ws(t, 0);
		if (t->i < t->len && t->s[t->i] == ',')
			t->i++;
	}
shape:
	skip_line(t);
	error_at(tspan(t, va, t->i), "[std] features must be an array of strings or a table of them, as in "
		 "features = { net = [\"tls\"] }");
	t->errors++;
}

/* [memory] tls = { connections = N } (docs/tls.md §7). */
static void toml_tls(struct toml *t, struct ct_project *pr)
{
	uint32_t va = t->i;
	if (t->i >= t->len || t->s[t->i] != '{')
		goto shape;
	t->i++;
	for (;;) {
		skip_ws(t, 0);
		if (t->i < t->len && t->s[t->i] == '}') {
			t->i++;
			break;
		}
		uint32_t ka = t->i;
		while (t->i < t->len && t->s[t->i] >= 'a' && t->s[t->i] <= 'z')
			t->i++;
		uint32_t kb = t->i;
		skip_ws(t, 0);
		if (kb == ka || t->i >= t->len || t->s[t->i] != '=')
			goto shape;
		t->i++;
		skip_ws(t, 0);
		uint32_t sa = t->i;
		uint32_t n = 0;
		while (t->i < t->len && t->s[t->i] >= '0' && t->s[t->i] <= '9') {
			if (n < 100000)
				n = n * 10 + (uint32_t)(t->s[t->i] - '0');
			t->i++;
		}
		if (kb - ka != 11 || memcmp(t->s + ka, "connections", 11)) {
			error_at(tspan(t, ka, kb), "unknown key '%.*s' in [memory] tls; expected connections",
				 (int)(kb - ka), t->s + ka);
			t->errors++;
		} else if (t->i == sa || n < 1 || n > TLS_MAX_CONNECTIONS) {
			error_at(tspan(t, sa, t->i > sa ? t->i : sa + 1), "[memory] tls: connections must be a "
				 "number from 1 to %u", TLS_MAX_CONNECTIONS);
			t->errors++;
		} else {
			pr->cfg.tls_connections = n;
		}
		skip_ws(t, 0);
		if (t->i < t->len && t->s[t->i] == ',')
			t->i++;
	}
	toml_eol(t, "memory");
	return;
shape:
	skip_line(t);
	error_at(tspan(t, va, t->i), "[memory] tls must be a table, as in tls = { connections = 4 }");
	t->errors++;
}

static void toml_std_key(struct toml *t, struct ct_project *pr)
{
	char key[64], v[64];
	uint32_t ka, kb;
	if (toml_key(t, key, sizeof key, &ka, &kb, "std") != 0)
		return;
	uint32_t va = t->i;
	if (!strcmp(key, "exec")) {
		static const char what[] = "\"full\" or \"micro\", as in exec = \"full\"";
		if (toml_str_value(t, v, sizeof v, "std", "exec", what) != 0)
			return;
		if (strcmp(v, "full") && strcmp(v, "micro")) {
			error_at(tspan(t, va, t->i), "[std] exec must be %s, not \"%s\"", what, v);
			t->errors++;
			return;
		}
		pr->cfg.exec = v[0] == 'f' ? CFG_EXEC_FULL : CFG_EXEC_MICRO;
		pr->cfg.exec_sp = tspan(t, va, t->i);
		toml_eol(t, "std");
		return;
	}
	if (!strcmp(key, "tick")) {
		static const char what[] = "a whole number of microseconds, as in tick = \"1us\" or "
			"tick = \"1ms\"";
		if (toml_str_value(t, v, sizeof v, "std", "tick", what) != 0)
			return;
		const char *q = v;
		uint64_t n = 0;
		int digits = 0;
		for (; *q >= '0' && *q <= '9'; q++, digits++)
			if (n < 100000000)
				n = n * 10 + (uint64_t)(*q - '0');
		while (*q == ' ')
			q++;
		uint64_t us = !strcmp(q, "us") ? n : !strcmp(q, "ms") ? n * 1000 : !strcmp(q, "s")
			? n * 1000000 : 0;
		if (!digits || us == 0 || us > 1000000) {
			error_at(tspan(t, va, t->i), "[std] tick must be %s, from 1us to 1s, not \"%s\"",
				 what, v);
			t->errors++;
			return;
		}
		pr->cfg.tick_us = (uint32_t)us;
		pr->cfg.tick_sp = tspan(t, va, t->i);
		toml_eol(t, "std");
		return;
	}
	if (!strcmp(key, "features")) {
		skip_ws(t, 0);
		if (t->i < t->len && t->s[t->i] == '{') {
			toml_std_feature_table(t, pr);
			return;
		}
		toml_cfg_str_list(t, "std", "features", &pr->cfg.std_features[0][0],
			      sizeof pr->cfg.std_features[0], 16, &pr->cfg.nstd_features);
		return;
	}
	error_at(tspan(t, ka, kb), "unknown key '%s' in [std]; expected exec, tick or features", key);
	t->errors++;
	skip_line(t);
}

static void toml_run_key(struct toml *t, struct ct_project *pr)
{
	char key[64], v[CFG_CONTAINER_MAX + 1];
	uint32_t ka, kb;
	if (toml_key(t, key, sizeof key, &ka, &kb, "run") != 0)
		return;
	/* container_dynamic: the command a dynamic image runs in (docs/host.md §19.4) */
	int dyn = !strcmp(key, "container_dynamic");
	if (dyn || !strcmp(key, "container")) {
		uint32_t va = t->i;
		if (toml_str_value(t, v, sizeof v, "run", key, "a container image or runtime name") != 0)
			return;
		if (strlen(v) >= CFG_CONTAINER_MAX) {   /* never cut short */
			error_at(tspan(t, va, t->i), "[run] %s is longer than CFG_CONTAINER_MAX "
				 "(%d) bytes", key, CFG_CONTAINER_MAX - 1);
			t->errors++;
			return;
		}
		if (dyn)
			snprintf(pr->cfg.container_dyn, sizeof pr->cfg.container_dyn, "%.*s",
				 (int)sizeof pr->cfg.container_dyn - 1, v);
		else
			snprintf(pr->cfg.container, sizeof pr->cfg.container, "%.*s",
				 (int)sizeof pr->cfg.container - 1, v);
		toml_eol(t, "run");
		return;
	}
	error_at(tspan(t, ka, kb), "unknown key '%s' in [run]; expected container or container_dynamic", key);
	t->errors++;
	skip_line(t);
}

static void toml_threads_key(struct toml *t, struct ct_project *pr)
{
	char key[64];
	uint32_t ka, kb;
	if (toml_key(t, key, sizeof key, &ka, &kb, "threads") != 0)
		return;
	if (!strcmp(key, "max") || !strcmp(key, "workers") || !strcmp(key, "queue")) {
		uint64_t v = 0;
		/* workers = "cores": as many as the process's CPUs, which
		 * thread.workers() asks the OS (docs/threads.md §5.1) */
		if (key[0] == 'w' && t->i < t->len && t->s[t->i] == '"') {
			char w[16];
			uint32_t a = t->i;
			if (toml_string(t, w, sizeof w) != 0)
				return;
			if (strcmp(w, "cores")) {
				error_at(tspan(t, a, t->i), "[threads] workers must be a positive integer "
					 "or \"cores\", not \"%s\"", w);
				t->errors++;
				skip_line(t);
				return;
			}
			pr->cfg.threads_workers = 0;
			toml_eol(t, "threads");
			return;
		}
		uint32_t a = t->i;
		if (toml_positive(t, "threads", key, &v) != 0)
			return;
		uint64_t most = key[0] == 'm' ? THREADS_MAX_SLOTS : key[0] == 'q' ? THREADS_MAX_QUEUE
			: UINT32_MAX;
		if (v > most) {
			error_at(tspan(t, a, t->i), "[threads] %s is at most %" PRIu64 " (%s)", key, most,
				 key[0] == 'm' ? "THREADS_MAX_SLOTS" : key[0] == 'q' ? "THREADS_MAX_QUEUE"
				 : "a u32");
			t->errors++;
			skip_line(t);
			return;
		}
		if (key[0] == 'm')
			pr->cfg.threads_max = (uint32_t)v;
		else if (key[0] == 'q')
			pr->cfg.threads_queue = (uint32_t)v;
		else
			pr->cfg.threads_workers = (uint32_t)v;
		toml_eol(t, "threads");
		return;
	}
	error_at(tspan(t, ka, kb), "unknown key '%s' in [threads]; expected max, workers or queue", key);
	t->errors++;
	skip_line(t);
}

static void toml_cpu_key(struct toml *t, struct ct_project *pr)
{
	char key[64];
	uint32_t ka, kb;
	if (toml_key(t, key, sizeof key, &ka, &kb, "cpu") != 0)
		return;
	if (!strcmp(key, "require")) {
		toml_cfg_str_list(t, "cpu", "require", &pr->cfg.cpu_require[0][0],
			      sizeof pr->cfg.cpu_require[0], 16, &pr->cfg.ncpu_require);
		return;
	}
	error_at(tspan(t, ka, kb), "unknown key '%s' in [cpu]; expected require", key);
	t->errors++;
	skip_line(t);
}

static void toml_bench_key(struct toml *t, struct ct_project *pr)
{
	char key[64];
	uint32_t ka, kb;
	if (toml_key(t, key, sizeof key, &ka, &kb, "bench") != 0)
		return;
	if (!strcmp(key, "runs")) {
		uint64_t v = 0;
		if (toml_positive(t, "bench", "runs", &v) != 0)
			return;
		pr->cfg.bench_runs = (uint32_t)v;
		toml_eol(t, "bench");
		return;
	}
	if (!strcmp(key, "tolerance")) {
		skip_ws(t, 0);
		if (t->i < t->len && t->s[t->i] == '"') {
			char v[32];
			uint32_t va = t->i;
			if (toml_str_value(t, v, sizeof v, "bench", "tolerance",
					   "a percentage such as \"5%\"") != 0)
				return;
			char *end = NULL;
			unsigned long pct = strtoul(v, &end, 10);
			if (end == v || (end[0] != '\0' && strcmp(end, "%") != 0) || pct == 0 || pct > 100) {
				error_at(tspan(t, va, t->i), "[bench] tolerance must be 1%% to 100%%, not \"%s\"", v);
				t->errors++;
				return;
			}
			pr->cfg.bench_tolerance_pct = (uint32_t)pct;
		} else {
			uint64_t v = 0;
			if (toml_positive(t, "bench", "tolerance", &v) != 0)
				return;
			pr->cfg.bench_tolerance_pct = (uint32_t)v;
		}
		toml_eol(t, "bench");
		return;
	}
	error_at(tspan(t, ka, kb), "unknown key '%s' in [bench]; expected runs or tolerance", key);
	t->errors++;
	skip_line(t);
}

/* [shader] (docs/shader.md §11.1): engine, the shader engine of a host
 * whose manifest offers several (GPU's names), or "cpu_lanes"; checked
 * against the host's list when the program is loaded. */
static void toml_shader_key(struct toml *t, struct ct_project *pr)
{
	char key[64], v[64];
	uint32_t ka, kb;
	if (toml_key(t, key, sizeof key, &ka, &kb, "shader") != 0)
		return;
	uint32_t va = t->i;
	if (strcmp(key, "engine")) {
		error_at(tspan(t, ka, kb), "unknown key '%s' in [shader]; expected engine", key);
		t->errors++;
		skip_line(t);
		return;
	}
	static const char what[] = "an engine's name, as in engine = \"spirv\"";
	if (toml_str_value(t, v, sizeof v, "shader", "engine", what) != 0)
		return;
	if (!v[0] || strlen(v) >= sizeof pr->cfg.shader_engine) {
		error_at(tspan(t, va, t->i), "[shader] engine must be %s, not \"%s\"", what, v);
		t->errors++;
		return;
	}
	memcpy(pr->cfg.shader_engine, v, strlen(v) + 1);   /* shorter than it: checked above */
	pr->cfg.shader_engine_sp = tspan(t, va, t->i);
	toml_eol(t, "shader");
}

/* [core.N] (docs/cores.md §2): exec, the executor of core N's block
 * ("full" or "micro"; without it the image's, [std] exec). */
static void toml_core_key(struct toml *t, struct ct_project *pr, uint32_t core, const char *table)
{
	char key[64], v[64];
	uint32_t ka, kb;
	if (toml_key(t, key, sizeof key, &ka, &kb, table) != 0)
		return;
	uint32_t va = t->i;
	if (strcmp(key, "exec")) {
		error_at(tspan(t, ka, kb), "unknown key '%s' in [%s]; expected exec", key, table);
		t->errors++;
		skip_line(t);
		return;
	}
	static const char what[] = "\"full\" or \"micro\", as in exec = \"micro\"";
	if (toml_str_value(t, v, sizeof v, table, "exec", what) != 0)
		return;
	if (strcmp(v, "full") && strcmp(v, "micro")) {
		error_at(tspan(t, va, t->i), "[%s] exec must be %s, not \"%s\"", table, what, v);
		t->errors++;
		return;
	}
	pr->cfg.core_exec[core] = v[0] == 'f' ? CFG_EXEC_FULL : CFG_EXEC_MICRO;
	toml_eol(t, table);
}

/* [std] exec (core 0) or [core.N] exec, read before the program is
 * resolved (the front end loads the executors they name): CFG_EXEC_*.
 * The full read reports what is wrong with it. */
int ct_toml_exec(const struct program *p, uint32_t core)
{
	if (!p->toml)
		return CFG_EXEC_DEFAULT;
	char path[CT_MAX_PATH + 16];
	snprintf(path, sizeof path, "%sgyr.toml", p->proj ? p->proj : "");
	FILE *f = fopen(path, "r");
	if (!f)
		return CFG_EXEC_DEFAULT;
	char line[512];
	int in_std = 0, r = CFG_EXEC_DEFAULT;
	char want[48];
	if (core && core < 4 && p->core_names[core])   /* a named core's: [core.lp] */
		snprintf(want, sizeof want, "[core.%s]", p->core_names[core]);
	else if (core)
		snprintf(want, sizeof want, "[core.%u]", core);
	else
		snprintf(want, sizeof want, "[std]");
	while (fgets(line, sizeof line, f)) {
		char *s = line;
		while (*s == ' ' || *s == '\t')
			s++;
		if (*s == '[') {
			in_std = !strncmp(s, want, strlen(want));
			continue;
		}
		if (!in_std || strncmp(s, "exec", 4))
			continue;
		s += 4;
		while (*s == ' ' || *s == '\t')
			s++;
		if (*s++ != '=')
			continue;
		while (*s == ' ' || *s == '\t')
			s++;
		if (!strncmp(s, "\"full\"", 6))
			r = CFG_EXEC_FULL;
		else if (!strncmp(s, "\"micro\"", 7))
			r = CFG_EXEC_MICRO;
	}
	fclose(f);
	return r;
}

/* [memory] net, read before the program is resolved (net.mem's constants
 * are array lengths, docs/net.md §3): the values that are in range into
 * cfg->net, the others left 0. The full read reports what is wrong. */
void ct_toml_threads(const struct program *p, struct project_cfg *cfg)
{
	cfg->threads_max = cfg->threads_workers = cfg->threads_queue = 0;
	if (!p->toml)
		return;
	char path[CT_MAX_PATH + 16];
	snprintf(path, sizeof path, "%sgyr.toml", p->proj ? p->proj : "");
	FILE *f = fopen(path, "r");
	if (!f)
		return;
	char line[512];
	int in_threads = 0;
	while (fgets(line, sizeof line, f)) {
		char *s = line;
		while (*s == ' ' || *s == '\t')
			s++;
		if (*s == '[') {
			in_threads = !strncmp(s, "[threads]", 9);
			continue;
		}
		if (!in_threads)
			continue;
		uint32_t *at = !strncmp(s, "max", 3) ? &cfg->threads_max
			: !strncmp(s, "workers", 7) ? &cfg->threads_workers
			: !strncmp(s, "queue", 5) ? &cfg->threads_queue : NULL;
		char *eq = at ? strchr(s, '=') : NULL;
		if (!eq)
			continue;
		eq++;
		while (*eq == ' ' || *eq == '\t')
			eq++;
		unsigned long v = 0;
		int digits = 0;
		for (; (*eq >= '0' && *eq <= '9') || *eq == '_'; eq++)
			if (*eq != '_' && v < UINT32_MAX) {
				v = v * 10u + (unsigned long)(*eq - '0');
				digits++;
			}
		if (digits && v <= (at == &cfg->threads_max ? THREADS_MAX_SLOTS
				    : at == &cfg->threads_queue ? THREADS_MAX_QUEUE : UINT32_MAX))
			*at = (uint32_t)v;   /* "cores", or what the reader refuses: 0 */
	}
	fclose(f);
}

/* [std] features of the program's gyr.toml (docs/tls.md §1), both
 * forms: a list, `features = ["net", "fs"]`, each kept as it is, and a
 * table, `features = { net = ["tls"] }`, each kept as "net.tls". The
 * full reader (toml_std_key) has said what is wrong with one; this one
 * takes what it can. */
void ct_toml_features(const struct program *p, struct project_cfg *cfg)
{
	cfg->nstd_features = 0;
	if (!p->toml)
		return;
	char path[CT_MAX_PATH + 16];
	snprintf(path, sizeof path, "%sgyr.toml", p->proj ? p->proj : "");
	FILE *f = fopen(path, "r");
	if (!f)
		return;
	char line[512];
	int in_std = 0;
	while (fgets(line, sizeof line, f)) {
		char *s = line;
		while (*s == ' ' || *s == '\t')
			s++;
		if (*s == '[') {
			in_std = !strncmp(s, "[std]", 5);
			continue;
		}
		if (!in_std || strncmp(s, "features", 8) || (s[8] != ' ' && s[8] != '=' && s[8] != '\t'))
			continue;
		s = strchr(s, '=');
		if (!s)
			continue;
		char key[16] = "";
		for (s++; *s && *s != '\n' && *s != '#';) {
			if (*s == '"') {
				char *e = strchr(s + 1, '"');
				if (!e)
					break;
				if (cfg->nstd_features < 16) {
					char *o = cfg->std_features[cfg->nstd_features];
					int n = key[0] ? snprintf(o, sizeof cfg->std_features[0], "%s.%.*s", key,
								  (int)(e - s - 1), s + 1)
						       : snprintf(o, sizeof cfg->std_features[0], "%.*s",
								  (int)(e - s - 1), s + 1);
					if (n > 0 && (size_t)n < sizeof cfg->std_features[0])
						cfg->nstd_features++;
				}
				s = e + 1;
			} else if ((*s >= 'a' && *s <= 'z') || *s == '_') {
				char *k = s;
				while ((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') || *s == '_')
					s++;
				snprintf(key, sizeof key, "%.*s", (int)(s - k), k);
			} else if (*s == ']') {
				key[0] = '\0';
				s++;
			} else {
				s++;
			}
		}
	}
	fclose(f);
}

/* [memory] tls's connections (docs/tls.md §7), or 0. */
void ct_toml_tls(const struct program *p, struct project_cfg *cfg)
{
	cfg->tls_connections = 0;
	if (!p->toml)
		return;
	char path[CT_MAX_PATH + 16];
	snprintf(path, sizeof path, "%sgyr.toml", p->proj ? p->proj : "");
	FILE *f = fopen(path, "r");
	if (!f)
		return;
	char line[512];
	int in_memory = 0;
	while (fgets(line, sizeof line, f)) {
		char *s = line;
		while (*s == ' ' || *s == '\t')
			s++;
		if (*s == '[') {
			in_memory = !strncmp(s, "[memory]", 8);
			continue;
		}
		if (!in_memory || strncmp(s, "tls", 3) || (s[3] != ' ' && s[3] != '=' && s[3] != '\t'))
			continue;
		char *c = strstr(s, "connections");
		char *eq = c ? strchr(c, '=') : NULL;
		if (!eq)
			continue;
		unsigned long v = strtoul(eq + 1, NULL, 10);
		if (v >= 1 && v <= TLS_MAX_CONNECTIONS)
			cfg->tls_connections = (uint32_t)v;
	}
	fclose(f);
}

void ct_toml_net(const struct program *p, struct project_cfg *cfg)
{
	memset(&cfg->net, 0, sizeof cfg->net);
	if (!p->toml)
		return;
	char path[CT_MAX_PATH + 16];
	snprintf(path, sizeof path, "%sgyr.toml", p->proj ? p->proj : "");
	FILE *f = fopen(path, "r");
	if (!f)
		return;
	char line[512];
	int in_memory = 0;
	while (fgets(line, sizeof line, f)) {
		char *s = line;
		while (*s == ' ' || *s == '\t')
			s++;
		if (*s == '[') {
			in_memory = !strncmp(s, "[memory]", 8);
			continue;
		}
		if (!in_memory || strncmp(s, "net", 3) || (s[3] != ' ' && s[3] != '=' && s[3] != '\t'))
			continue;
		s = strchr(s, '{');
		while (s && *s && *s != '}') {
			s++;
			while (*s == ' ' || *s == '\t' || *s == ',')
				s++;
			char *k = s;
			while (*s >= 'a' && *s <= 'z')
				s++;
			size_t kl = (size_t)(s - k);
			while (*s == ' ' || *s == '\t')
				s++;
			if (!kl || *s != '=')
				break;
			s++;
			while (*s == ' ' || *s == '\t')
				s++;
			int quoted = *s == '"';
			char *v = quoted ? s + 1 : s;
			char *e = v;
			while (*e && (quoted ? *e != '"' : *e != ',' && *e != '}' && *e != ' ' && *e != '\n'))
				e++;
			if (!*e || e - v >= 64)
				break;
			char text[64];
			snprintf(text, sizeof text, "%.*s", (int)(e - v), v);
			for (uint32_t i = 0; i < NET_KEYS; i++)
				if (strlen(net_keys[i].key) == kl && !memcmp(net_keys[i].key, k, kl))
					*net_slot(cfg, i) = net_value(i, quoted, text);
			s = quoted ? e + 1 : e;
			while (*s == ' ' || *s == '\t')
				s++;
			if (*s != ',')
				break;
		}
	}
	fclose(f);
}

static void toml_table_str(const struct program *p, const char *table, const char *key, char *buf,
			   size_t cap);
#define toml_target_str(p, key, buf, cap) toml_table_str(p, "[target]", key, buf, cap)

/* [target] device: the part, or "" for none (device = "none" included). */
void ct_toml_device(const struct program *p, char *buf, size_t cap)
{
	toml_target_str(p, "device", buf, cap);
	if (!strcmp(buf, "none"))
		buf[0] = 0;
}

/* Does gyr.toml have a [project] table: an application, not a [package]? */
static int toml_is_project(const struct program *p)
{
	if (!p->toml)
		return 0;
	char path[CT_MAX_PATH + 16];
	snprintf(path, sizeof path, "%sgyr.toml", p->proj ? p->proj : "");
	FILE *f = fopen(path, "r");
	if (!f)
		return 0;
	char line[512];
	int found = 0;
	while (!found && fgets(line, sizeof line, f)) {
		char *s = line;
		while (*s == ' ' || *s == '\t')
			s++;
		found = !strncmp(s, "[project]", 9);
	}
	fclose(f);
	return found;
}

/* [target] host, "native" the machine gyr runs on; a [project] that names
 * neither a device nor a host is a program for that machine too, whatever
 * the command. A [package] (a library), and a project with device =
 * "none", are left to the caller's default: no part, or the ATtiny85 where
 * a simulator needs one. */
void ct_toml_host(const struct program *p, char *buf, size_t cap)
{
	toml_target_str(p, "host", buf, cap);
	const char *nat = host_native_name();
	if (!nat)
		return;
	if (!strcmp(buf, "native")) {
		snprintf(buf, cap, "%s", nat);
	} else if (!buf[0] && toml_is_project(p)) {
		char dev[64];
		toml_target_str(p, "device", dev, sizeof dev);
		if (!dev[0])
			snprintf(buf, cap, "%s", nat);
	}
}

/* [target] arch (docs/manifest.md §24.10): "riscv" or "arm", else "". */
void ct_toml_arch(const struct program *p, char *buf, size_t cap)
{
	toml_target_str(p, "arch", buf, cap);
	if (strcmp(buf, "riscv") && strcmp(buf, "arm"))
		buf[0] = 0;
}

/* [shader] engine (docs/shader.md §11.1), read quietly before the program
 * is resolved: the engine picks std.gpu's backend module. */
void ct_toml_shader_engine(const struct program *p, char *buf, size_t cap)
{
	toml_table_str(p, "[shader]", "engine", buf, cap);
}

/* A string key of a table ("[target]"), read quietly (the toml pass
 * reports what is wrong with it). */
static void toml_table_str(const struct program *p, const char *table, const char *key, char *buf,
			   size_t cap)
{
	size_t klen = strlen(key);
	buf[0] = 0;
	if (!p->toml)
		return;
	char path[CT_MAX_PATH + 16];
	snprintf(path, sizeof path, "%sgyr.toml", p->proj ? p->proj : "");
	FILE *f = fopen(path, "r");
	if (!f)
		return;
	char line[512];
	int in_target = 0;
	while (fgets(line, sizeof line, f)) {
		char *s = line;
		while (*s == ' ' || *s == '\t')
			s++;
		if (*s == '[') {
			in_target = !strncmp(s, table, strlen(table));
			continue;
		}
		if (!in_target || strncmp(s, key, klen) || (s[klen] != ' ' && s[klen] != '\t' && s[klen] != '='))
			continue;
		s += klen;
		while (*s == ' ' || *s == '\t')
			s++;
		if (*s++ != '=')
			continue;
		while (*s == ' ' || *s == '\t')
			s++;
		char *e = *s == '"' ? strchr(s + 1, '"') : NULL;
		if (e && (size_t)(e - s - 1) < cap)
			snprintf(buf, cap, "%.*s", (int)(e - s - 1), s + 1);
	}
	fclose(f);
}

/* [program.NAME] tables (docs/program.md §10.2): engine = "NAME" and
 * block = N. With report, the file goes through diag and what is wrong
 * is an error at it; without, it is read quietly (the driver's look
 * before the program is resolved). */
int ct_toml_programs(const struct program *p, struct ct_program_cfg *v, int max, int report)
{
	if (!p->toml)
		return 0;
	char path[CT_MAX_PATH + 16];
	snprintf(path, sizeof path, "%sgyr.toml", p->proj ? p->proj : "");
	struct toml t = {0, NULL, 0, 0, 0};
	char *own = NULL;
	if (report) {
		int file = diag_load_file(path);
		if (file < 0)
			return -1;
		const struct source_file *f = diag_file((uint32_t)file);
		t.file = (uint32_t)file;
		t.s = f->text;
		t.len = f->len;
	} else {
		FILE *f = fopen(path, "rb");
		if (!f)
			return 0;
		size_t cap = 4096, len = 0;
		own = malloc(cap);
		while (own && (len += fread(own + len, 1, cap - len, f)) == cap)
			own = realloc(own, cap *= 2);
		fclose(f);
		if (!own)
			return 0;
		t.s = own;
		t.len = (uint32_t)len;
	}
	int n = 0, cur = -1;
	while (t.i < t.len) {
		skip_ws(&t, 1);
		if (t.i >= t.len)
			break;
		if (t.s[t.i] == '[') {
			uint32_t a = ++t.i;
			while (t.i < t.len && t.s[t.i] != ']' && t.s[t.i] != '\n')
				t.i++;
			uint32_t b = t.i;
			skip_line(&t);
			cur = -1;
			if (b - a <= 8 || strncmp(t.s + a, "program.", 8))
				continue;
			if (n == max || b - a - 8 >= sizeof v[0].name) {
				if (report)
					error_at(tspan(&t, a, b), "gyr.toml has more than CT_MAX_PROGRAMS = %d "
						 "[program.NAME] tables, or a name longer than 31 bytes", max);
				t.errors++;
				continue;
			}
			cur = n++;
			memset(&v[cur], 0, sizeof v[cur]);
			snprintf(v[cur].name, sizeof v[cur].name, "%.*s", (int)(b - a - 8), t.s + a + 8);
			v[cur].block = -1;
			v[cur].sp = tspan(&t, a, b);
			continue;
		}
		if (cur < 0) {
			skip_line(&t);
			continue;
		}
		char key[32], table[48];
		uint32_t ka, kb;
		snprintf(table, sizeof table, "program.%s", v[cur].name);
		uint32_t at = t.i;
		while (t.i < t.len && t.s[t.i] != '=' && t.s[t.i] != '\n')
			t.i++;
		ka = at;
		kb = t.i;
		while (kb > ka && (t.s[kb - 1] == ' ' || t.s[kb - 1] == '\t'))
			kb--;
		snprintf(key, sizeof key, "%.*s", (int)(kb - ka), t.s + ka);
		if (t.i >= t.len || t.s[t.i] != '=') {
			if (report)
				error_at(tspan(&t, ka, t.i), "expected 'key = value' in [%s]", table);
			t.errors++;
			continue;
		}
		t.i++;
		skip_ws(&t, 0);
		uint32_t va = t.i;
		if (!strcmp(key, "engine") && t.i < t.len && t.s[t.i] == '"') {
			char e[64];
			if (toml_string(&t, e, sizeof e) == 0 &&
			    snprintf(v[cur].engine, sizeof v[cur].engine, "%s", e) >=
			    (int)sizeof v[cur].engine) {
				if (report)
					error_at(tspan(&t, va, t.i), "[%s] engine '%s' is longer than %d "
						 "bytes", table, e, (int)sizeof v[cur].engine - 1);
				t.errors++;
				v[cur].engine[0] = '\0';   /* not cut short to an engine's name */
			}
			v[cur].engine_sp = tspan(&t, va, t.i);
		} else if (!strcmp(key, "block") && t.i < t.len && t.s[t.i] >= '0' && t.s[t.i] <= '9') {
			uint64_t b;
			if (toml_uint(&t, &b) == 0 && b < 256)
				v[cur].block = (int)b;
		} else if (!strcmp(key, "mode") && t.i < t.len && t.s[t.i] == '"') {
			char e[16];
			int ok = toml_string(&t, e, sizeof e) == 0;
			v[cur].mode_sp = tspan(&t, va, t.i);
			if (ok && (!strcmp(e, "burst") || !strcmp(e, "isr"))) {
				v[cur].mode = !strcmp(e, "burst") ? 1 : 2;
			} else {
				if (report)
					error_at(v[cur].mode_sp, "[%s] mode is \"burst\" or \"isr\", the cpu "
						 "engine's two ways of running a body (docs/stdlib.md)",
						 table);
				t.errors++;
			}
		} else {
			if (report)
				error_at(tspan(&t, ka, t.i), !strcmp(key, "engine") ? "[%s] engine must be a "
					 "string, as in engine = \"pio\"" : !strcmp(key, "block") ? "[%s] block "
					 "must be a number, as in block = 0" : !strcmp(key, "mode") ? "[%s] mode "
					 "must be a string, as in mode = \"isr\"" : "unknown key '%s' in [%s]; "
					 "expected engine, block or mode", !strcmp(key, "engine") ||
					 !strcmp(key, "block") || !strcmp(key, "mode") ? table : key, table);
			t.errors++;
		}
		skip_line(&t);
	}
	free(own);
	return n;
}

/* [security] (docs/security.md §1): mpu, "guard" (the startup programs the
 * part's memory protection from the layout) or "off". */
static void toml_security_key(struct toml *t, struct ct_project *pr)
{
	char key[64], v[64];
	uint32_t ka, kb;
	if (toml_key(t, key, sizeof key, &ka, &kb, "security") != 0)
		return;
	uint32_t va = t->i;
	if (strcmp(key, "mpu")) {
		error_at(tspan(t, ka, kb), "unknown key '%s' in [security]; expected mpu", key);
		t->errors++;
		skip_line(t);
		return;
	}
	static const char what[] = "\"guard\" or \"off\", as in mpu = \"guard\"";
	if (toml_str_value(t, v, sizeof v, "security", "mpu", what) != 0)
		return;
	if (strcmp(v, "guard") && strcmp(v, "off")) {
		error_at(tspan(t, va, t->i), "[security] mpu must be %s, not \"%s\"", what, v);
		t->errors++;
		return;
	}
	pr->cfg.mpu = v[0] == 'g' ? CFG_MPU_GUARD : CFG_MPU_OFF;
	pr->cfg.mpu_sp = tspan(t, va, t->i);
	toml_eol(t, "security");
}

static void toml_app_key(struct toml *t, struct desktop_app *app, unsigned *seen)
{
	char key[64];
	uint32_t ka, kb;
	if (toml_key(t, key, sizeof key, &ka, &kb, "app") != 0)
		return;
	struct {
		const char *key;
		char *value;
		size_t cap;
		uint32_t *count;
	} fields[] = {
		{"name", app->name, sizeof app->name, NULL},
		{"identifier", app->id, sizeof app->id, NULL},
		{"version", app->version, sizeof app->version, NULL},
		{"icon", app->icon, sizeof app->icon, NULL},
		{"extensions", app->extensions[0], sizeof app->extensions[0], &app->nextensions},
		{"schemes", app->schemes[0], sizeof app->schemes[0], &app->nschemes},
	};
	for (unsigned i = 0; i < sizeof fields / sizeof *fields; i++) {
		if (strcmp(key, fields[i].key))
			continue;
		if (*seen & (1u << i)) {
			error_at(tspan(t, ka, kb), "duplicate [app] key '%s'", key);
			t->errors++;
			skip_line(t);
			return;
		}
		*seen |= 1u << i;
		if (fields[i].count) {
			toml_cfg_str_list(t, "app", key, fields[i].value, fields[i].cap,
					  APP_ASSOC_MAX, fields[i].count);
			return;
		}
		/* Read one extra byte so even a truncated TOML string fails the limit check. */
		char v[APP_ICON_PATH_MAX + 2];
		uint32_t start = t->i;
		if (toml_str_value(t, v, sizeof v, "app", key, "a string") != 0)
			return;
		size_t n = strlen(v);
		if (!n || n >= fields[i].cap || memchr(t->s + start, 0, t->i - start)) {
			error_at(tspan(t, start, t->i), "[app] %s needs 1 to %zu bytes", key, fields[i].cap - 1);
			t->errors++;
		} else {
			memcpy(fields[i].value, v, n + 1);
		}
		toml_eol(t, "app");
		return;
	}
	error_at(tspan(t, ka, kb), "unknown key '%s' in [app]", key);
	t->errors++;
	skip_line(t);
}

static void toml_ios_key(struct toml *t, struct ios_config *ios, unsigned *seen)
{
	char key[64];
	uint32_t ka, kb;
	if (toml_key(t, key, sizeof key, &ka, &kb, "ios") != 0)
		return;
	unsigned bit = !strcmp(key, "minimum_version") ? 1u : !strcmp(key, "orientations") ? 2u :
		       !strcmp(key, "microphone_usage") ? 4u : !strcmp(key, "motion_usage") ? 8u : 0;
	if (!bit || (*seen & bit)) {
		error_at(tspan(t, ka, kb), bit ? "duplicate [ios] key '%s'" : "unknown key '%s' in [ios]", key);
		t->errors++;
		skip_line(t);
		return;
	}
	*seen |= bit;
	uint32_t start = t->i;
	if (bit == 4 || bit == 8) {
		char v[IOS_USAGE_MAX + 2];
		if (toml_str_value(t, v, sizeof v, "ios", key, "a string") != 0)
			return;
		if (strlen(v) > IOS_USAGE_MAX || memchr(t->s + start, 0, t->i - start) || !ios_usage_valid(v)) {
			error_at(tspan(t, start, t->i), "[ios] %s needs nonblank text without "
				 "control characters (IOS_USAGE_MAX = %d bytes)", key, IOS_USAGE_MAX);
			t->errors++;
		} else {
			strcpy(bit == 4 ? ios->microphone_usage : ios->motion_usage, v);
		}
		toml_eol(t, "ios");
		return;
	}
	if (bit == 1) {
		char v[24];
		if (toml_str_value(t, v, sizeof v, "ios", key, "a string such as \"17.0\"") != 0)
			return;
		ios->minimum = ios_minimum(v);
		if (!ios->minimum || strlen(v) == sizeof v - 1 || memchr(t->s + start, 0, t->i - start)) {
			error_at(tspan(t, start, t->i), "[ios] minimum_version needs iOS 14.0 or later as "
				 "major[.minor[.patch]] (16, 8 and 8 bits)");
			t->errors++;
		}
		toml_eol(t, "ios");
		return;
	}

	static const char *const names[IOS_ORIENTATION_COUNT] = {
		"portrait", "portrait-upside-down", "landscape-left", "landscape-right",
	};
	char values[IOS_ORIENTATION_COUNT][32];
	uint32_t count = 0;
	int before = t->errors;
	toml_cfg_str_list(t, "ios", key, values[0], sizeof values[0], IOS_ORIENTATION_COUNT, &count);
	if (t->errors != before)
		return;
	span sp = tspan(t, start, t->i);
	if (!count) {
		error_at(sp, "[ios] orientations needs at least one orientation");
		t->errors++;
	}
	unsigned used = 0;
	for (uint32_t i = 0; i < count; i++) {
		unsigned k = 0;
		while (k < IOS_ORIENTATION_COUNT && strcmp(values[i], names[k]))
			k++;
		if (k == IOS_ORIENTATION_COUNT) {
			error_at(sp, "[ios] unknown orientation '%s' (portrait, portrait-upside-down, "
				 "landscape-left or landscape-right)", values[i]);
			t->errors++;
		} else if (used & (1u << k)) {
			error_at(sp, "[ios] duplicate orientation '%s'", values[i]);
			t->errors++;
		} else {
			used |= 1u << k;
			ios->orientations[ios->count++] = (enum ios_orientation)k;
		}
	}
}

static void toml_android_key(struct toml *t, struct android_config *cfg)
{
	char key[64];
	uint32_t ka, kb;
	if (toml_key(t, key, sizeof key, &ka, &kb, "android"))
		return;
	if (!strcmp(key, "abis")) {
		if (cfg->nabis) {
			error_at(tspan(t, ka, kb), "duplicate [android] key 'abis'");
			t->errors++;
			skip_line(t);
			return;
		}
		int before = t->errors;
		toml_cfg_str_list(t, "android", key, cfg->abis[0], sizeof cfg->abis[0], ANDROID_ABIS_MAX, &cfg->nabis);
		if (t->errors != before)
			return;
		span sp = tspan(t, ka, t->i);
		if (!cfg->nabis) {
			error_at(sp, "[android] abis needs at least one of arm64-v8a or x86_64");
			t->errors++;
		}
		for (uint32_t i = 0; i < cfg->nabis; i++) {
			const char *abi = cfg->abis[i];
			if (strcmp(abi, "arm64-v8a") && strcmp(abi, "x86_64")) {
				error_at(sp, "[android] unsupported ABI '%s' (arm64-v8a or x86_64)", abi);
				t->errors++;
			} else if (i && !strcmp(abi, cfg->abis[0])) {
				error_at(sp, "[android] duplicate ABI '%s'", abi);
				t->errors++;
			}
		}
		return;
	}
	struct {
		const char *name;
		char *value;
		size_t cap;
		int color;
	} fields[] = {
		{"icon_background", cfg->icon_background, sizeof cfg->icon_background, 1},
		{"splash_background", cfg->splash_background, sizeof cfg->splash_background, 1},
		{"splash_icon", cfg->splash_icon, sizeof cfg->splash_icon, 0},
		{"release_keystore", cfg->release_keystore, sizeof cfg->release_keystore, 0},
		{"release_key_alias", cfg->release_key_alias, sizeof cfg->release_key_alias, 0},
	};
	for (unsigned i = 0; i < sizeof fields / sizeof *fields; i++) {
		if (strcmp(key, fields[i].name))
			continue;
		if (fields[i].value[0]) {
			error_at(tspan(t, ka, kb), "duplicate [android] key '%s'", key);
			t->errors++;
			skip_line(t);
			return;
		}
		char v[APP_ICON_PATH_MAX + 2];
		if (toml_str_value(t, v, sizeof v, "android", key, "a string"))
			return;
		size_t n = strlen(v);
		if (fields[i].color && (n != 7 || *v != '#' || strspn(v + 1, "0123456789abcdefABCDEF") != 6)) {
			error_at(tspan(t, ka, t->i), "[android] %s needs an opaque #RRGGBB color", key);
			t->errors++;
		} else if (!n || n >= fields[i].cap || memchr(t->s + ka, 0, t->i - ka) || strpbrk(v, "\r\n")) {
			error_at(tspan(t, ka, t->i), "[android] %s needs 1 to %zu bytes on one line", key, fields[i].cap - 1);
			t->errors++;
		} else {
			memcpy(fields[i].value, v, n + 1);
		}
		toml_eol(t, "android");
		return;
	}
	if (!strcmp(key, "permissions")) {
		if (cfg->permissions_seen) {
			error_at(tspan(t, ka, kb), "duplicate [android] key 'permissions'");
			t->errors++;
			skip_line(t);
			return;
		}
		cfg->permissions_seen = 1;
		toml_cfg_str_list(t, "android", key, cfg->permissions[0], sizeof cfg->permissions[0],
				  ANDROID_PERMISSIONS_MAX, &cfg->npermissions);
		for (uint32_t i = 0; i < cfg->npermissions; i++) {
			const char *name = cfg->permissions[i];
			if (!*name || strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != strlen(name)) {
				error_at(tspan(t, ka, t->i), "[android] expected a permission name such as CAMERA, got '%s'", name);
				t->errors++;
			}
			for (uint32_t j = 0; j < i; j++)
				if (!strcmp(cfg->permissions[j], name)) {
					error_at(tspan(t, ka, t->i), "[android] duplicate permission '%s'", name);
					t->errors++;
					break;
				}
		}
		return;
	}
	if (!strcmp(key, "internet")) {
		int before = t->errors;
		if (cfg->internet) {
			error_at(tspan(t, ka, kb), "duplicate [android] key 'internet'");
			t->errors++;
		} else if (t->len - t->i >= 4 && !memcmp(t->s + t->i, "true", 4)) {
			cfg->internet = 2;
			t->i += 4;
		} else if (t->len - t->i >= 5 && !memcmp(t->s + t->i, "false", 5)) {
			cfg->internet = 1;
			t->i += 5;
		} else {
			error_at(tspan(t, ka, kb), "[android] internet must be true or false");
			t->errors++;
		}
		if (t->errors != before)
			skip_line(t);
		else
			toml_eol(t, "android");
		return;
	}
	uint32_t *field = !strcmp(key, "min_sdk") ? &cfg->min_sdk :
			  !strcmp(key, "target_sdk") ? &cfg->target_sdk :
			  !strcmp(key, "version_code") ? &cfg->version_code : NULL;
	if (!field || *field) {
		error_at(tspan(t, ka, kb), field ? "duplicate [android] key '%s'" : "unknown key '%s' in [android]", key);
		t->errors++;
		skip_line(t);
		return;
	}
	uint64_t v;
	if (toml_positive(t, "android", key, &v))
		return;
	int code = field == &cfg->version_code;
	uint32_t min = code ? 1 : ANDROID_MIN_SDK, max = code ? 2100000000 : 999;
	if (v < min || v > max) {
		error_at(tspan(t, ka, t->i), "[android] %s must be in %u..%u", key, min, max);
		t->errors++;
	} else {
		*field = (uint32_t)v;
	}
	toml_eol(t, "android");
}

static int toml_load(struct ct_project *pr, const char *path, int android)
{
	int file = diag_load_file(path);
	if (file < 0)
		return -1;
	const struct source_file *f = diag_file((uint32_t)file);
	struct toml t = {(uint32_t)file, f->text, 0, f->len, 0};
	int in_app = 0, in_ios = 0, in_android = 0;
	unsigned app_seen = 0, ios_seen = 0;
	int in_comptime = 0, in_build = 0, in_target = 0, in_flash = 0, in_memory = 0, in_std = 0;
	int in_security = 0, in_run = 0, in_threads = 0, in_cpu = 0, in_bench = 0, in_shader = 0;
	uint32_t in_core = 0;
	char part[40] = "", table[48] = "";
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
			in_app = b - a == 3 && !strncmp(t.s + a, "app", 3);
			in_ios = b - a == 3 && !strncmp(t.s + a, "ios", 3);
			in_android = b - a == 7 && !strncmp(t.s + a, "android", 7);
			if (in_app || in_ios || in_android) {
				span *where = in_app ? &pr->cfg.app.table : in_ios ? &pr->cfg.ios.table : &pr->cfg.android.table;
				const char *name = in_app ? "app" : in_ios ? "ios" : "android";
				if (where->end || t.i == t.len || t.s[t.i] != ']') {
					error_at(tspan(&t, a, b), "duplicate or incomplete [%s] table", name);
					t.errors++;
				} else {
					t.i++;
					toml_eol(&t, name);
				}
				*where = tspan(&t, a, b);
			}
			in_comptime = b - a == 8 && !strncmp(t.s + a, "comptime", 8);
			in_build = b - a == 5 && !strncmp(t.s + a, "build", 5);
			in_target = b - a == 6 && !strncmp(t.s + a, "target", 6);
			in_flash = b - a == 5 && !strncmp(t.s + a, "flash", 5);
			in_memory = b - a == 6 && !strncmp(t.s + a, "memory", 6);
			in_std = b - a == 3 && !strncmp(t.s + a, "std", 3);
			in_security = b - a == 8 && !strncmp(t.s + a, "security", 8);
			in_run = b - a == 3 && !strncmp(t.s + a, "run", 3);
			in_threads = b - a == 7 && !strncmp(t.s + a, "threads", 7);
			in_cpu = b - a == 3 && !strncmp(t.s + a, "cpu", 3);
			in_bench = b - a == 5 && !strncmp(t.s + a, "bench", 5);
			in_shader = b - a == 6 && !strncmp(t.s + a, "shader", 6);
			part[0] = 0;
			/* [core.N]: the block of core N, 1 to 3 (docs/cores.md §2) */
			in_core = 0;
			if (b - a > 5 && !strncmp(t.s + a, "core.", 5)) {
				/* a number, or the name of a core of a part that names them */
				int cn = cores_number(t.s + a + 5, b - a - 5);
				if (cn >= 1 && cn <= 3 && b - a < sizeof table) {
					in_core = (uint32_t)cn;
					snprintf(table, sizeof table, "%.*s", (int)(b - a), t.s + a);
				} else {
					error_at(tspan(&t, a, b), "[%.*s] names no core block: [core.N] is "
						 "the block of core N, 1 to 3 (core 0's executor is [std] "
						 "exec; docs/concept.md)", (int)(b - a), t.s + a);
					t.errors++;
				}
			}
			if (b - a > 7 && b - a < 7 + sizeof part && !strncmp(t.s + a, "target.", 7)) {
				snprintf(part, sizeof part, "%.*s", (int)(b - a - 7), t.s + a + 7);
				snprintf(table, sizeof table, "target.%s", part);
			}
			if (b - a > 9 && !strncmp(t.s + a, "comptime.", 9)) {
				error_at(tspan(&t, a, b), "[comptime] takes keys, not subtables: write "
					 "'allow = [...]' under [comptime]");
				t.errors++;
			}
			skip_line(&t);
			continue;
		}
		if (in_app) {
			toml_app_key(&t, &pr->cfg.app, &app_seen);
			continue;
		}
		if (in_android) {
			toml_android_key(&t, &pr->cfg.android);
			continue;
		}
		if (in_ios) {
			toml_ios_key(&t, &pr->cfg.ios, &ios_seen);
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
		if (in_flash) {
			toml_flash_key(&t, pr);
			continue;
		}
		if (in_memory) {
			toml_memory_key(&t, pr);
			continue;
		}
		if (in_std) {
			toml_std_key(&t, pr);
			continue;
		}
		if (in_core) {
			toml_core_key(&t, pr, in_core, table);
			continue;
		}
		if (in_security) {
			toml_security_key(&t, pr);
			continue;
		}
		if (in_run) {
			toml_run_key(&t, pr);
			continue;
		}
		if (in_threads) {
			toml_threads_key(&t, pr);
			continue;
		}
		if (in_cpu) {
			toml_cpu_key(&t, pr);
			continue;
		}
		if (in_bench) {
			toml_bench_key(&t, pr);
			continue;
		}
		if (in_shader) {
			toml_shader_key(&t, pr);
			continue;
		}
		if (part[0]) {
			toml_part_key(&t, pr, part, table);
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
	if (pr->cfg.android.icon_background[0] && !pr->cfg.app.icon[0]) {
		error_at(pr->cfg.android.table, "[android] icon_background needs an [app] icon as foreground");
		t.errors++;
	}
	if (pr->cfg.android.target_sdk && pr->cfg.android.target_sdk < pr->cfg.android.min_sdk) {
		error_at(pr->cfg.android.table, "[android] target_sdk must be at least min_sdk");
		t.errors++;
	}
	if (!t.errors && pr->cfg.app.table.end)
		return desktop_validate(&pr->cfg.app, android);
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
	pr->lock_deps = p->lock_deps;
	if (!p->toml)
		return 0;
	char path[CT_MAX_PATH + 16];
	snprintf(path, sizeof path, "%sgyr.toml", prefix);
	return toml_load(pr, path, p->family && !strcmp(p->family, "android"));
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
	"gyr.toml and the directories in [comptime] allow";

uint8_t *ct_read_file(struct ct_project *pr, arena *a, const char *path, size_t max,
		      size_t *len, char *err, size_t errlen)
{
	char joined[PATH_MAX + CT_MAX_PATH + 2], norm[PATH_MAX + CT_MAX_PATH + 2];
	if (!path[0]) {
		snprintf(err, errlen, "the path is empty");
		return NULL;
	}
	if (path_root_len(path))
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
	diag_input(norm);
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

	/* gyr.lock sorts and deduplicates canonical paths. The executable
	 * depends on which bytes each call saw, even when two symlinks
	 * exchange targets or a file is read more than once. */
	uint8_t digest[SHA256_LEN];
	ct_sha256(buf, n, digest);
	if (pr->read_hash)
		sha256_update(pr->read_hash, digest, sizeof digest);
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
	memcpy(r->sha256, digest, sizeof digest);
	char rel[PATH_MAX + CT_MAX_PATH];
	relative(pr->dir, real, rel, sizeof rel);
	r->path = xstrdup(rel);
	return buf;
}

/* ---- gyr.lock ----------------------------------------------------------- */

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
	size_t cap = 256 + (pr->lock_deps ? strlen(pr->lock_deps) : 0) +
		     (size_t)pr->nreads * (CT_MAX_PATH + PATH_MAX + 160), n = 0;
	char *s = malloc(cap);
	if (!s)
		abort();
	n += (size_t)snprintf(s + n, cap - n,
			      "# gyr.lock: the dependencies and the files read at compile time, written "
			      "by gyr. Do not edit.\n"
			      "version = 1\n%s", pr->lock_deps ? pr->lock_deps : "");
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
	snprintf(path, sizeof path, "%sgyr.lock", pr->prefix);
	struct stat st;
	int exists = stat(path, &st) == 0;
	if (!pr->nreads && !exists && !(pr->lock_deps && *pr->lock_deps))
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
	snprintf(tmp, sizeof tmp, "%sgyr.lock.tmp", pr->prefix);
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

/* ---- a package's gyr.toml (docs/drivers.md §1) ------------------------------- */

/* ["a", "b"] on one line into n slots of cap bytes; 0 or -1. */
static int toml_str_list(struct toml *t, char *slots, size_t cap, int max, int *n,
			 const char *table, const char *key)
{
	uint32_t a = t->i;
	if (t->i >= t->len || t->s[t->i] != '[') {
		skip_line(t);
		error_at(tspan(t, a, t->i), "[%s] %s must be a list of strings, as in [\"a\", \"b\"]",
			 table, key);
		t->errors++;
		return -1;
	}
	t->i++;
	for (;;) {
		skip_ws(t, 0);
		if (t->i < t->len && t->s[t->i] == ']') {
			t->i++;
			return 0;
		}
		char v[128];
		if (t->i >= t->len || t->s[t->i] != '"') {
			skip_line(t);
			error_at(tspan(t, a, t->i), "[%s] %s must be a list of strings, as in [\"a\", "
				 "\"b\"], on one line", table, key);
			t->errors++;
			return -1;
		}
		if (toml_string(t, v, sizeof v) != 0) {
			skip_line(t);
			return -1;
		}
		if (*n == max) {
			error_at(tspan(t, a, t->i), "[%s] %s lists more than CT_MAX_PKG = %d entries", table,
				 key, max);
			t->errors++;
			skip_line(t);
			return -1;
		}
		if (snprintf(slots + (size_t)*n * cap, cap, "%s", v) >= (int)cap) {
			error_at(tspan(t, a, t->i), "[%s] %s entry '%s' is longer than %d bytes", table,
				 key, v, (int)cap - 1);
			t->errors++;
			skip_line(t);
			return -1;
		}
		(*n)++;
		skip_ws(t, 0);
		if (t->i < t->len && t->s[t->i] == ',')
			t->i++;
	}
}

/* A size as doc.pdf writes one: "500 B", "1.5 KB", "1 KiB" (K = 1024),
 * into bytes (rounded down); 0, or -1. */
int ct_parse_size(const char *v, uint64_t *out)
{
	uint64_t whole = 0, frac = 0, scale = 1;
	const char *p = v;
	int digits = 0;
	while (*p >= '0' && *p <= '9' && whole < 1000000000) {
		whole = whole * 10 + (uint64_t)(*p++ - '0');
		digits++;
	}
	if (*p == '.') {
		p++;
		while (*p >= '0' && *p <= '9' && scale < 1000000) {
			frac = frac * 10 + (uint64_t)(*p++ - '0');
			scale *= 10;
		}
	}
	while (*p == ' ')
		p++;
	uint64_t unit = 0;
	if (!strcmp(p, "B"))
		unit = 1;
	else if (!strcmp(p, "KB") || !strcmp(p, "kB") || !strcmp(p, "KiB"))
		unit = 1024;
	if (!digits || !unit || (unit == 1 && frac))
		return -1;
	*out = whole * unit + frac * unit / scale;
	return 0;
}

int ct_package_load(const char *path, struct ct_package *pk)
{
	memset(pk, 0, sizeof *pk);
	pk->tier = -1;
	int file = diag_load_file(path);
	if (file < 0)
		return -1;
	const struct source_file *f = diag_file((uint32_t)file);
	struct toml t = {(uint32_t)file, f->text, 0, f->len, 0};
	char table[48] = "";
	while (t.i < t.len) {
		skip_ws(&t, 1);
		if (t.i >= t.len)
			break;
		if (t.s[t.i] == '[') {
			uint32_t a = ++t.i;
			while (t.i < t.len && t.s[t.i] != ']' && t.s[t.i] != '\n')
				t.i++;
			snprintf(table, sizeof table, "%.*s", (int)(t.i - a), t.s + a);
			skip_line(&t);
			continue;
		}
		int pkg = !strcmp(table, "package"), size = !strcmp(table, "size"),
		    hw = !strcmp(table, "hardware"), exs = !strcmp(table, "examples"),
		    proj = !strcmp(table, "project");
		if (!pkg && !size && !hw && !exs && !proj) {
			skip_line(&t);
			continue;
		}
		if (proj) {
			/* only requires: the project's other keys, and their errors,
			 * are the project reader's */
			uint32_t e = t.i + 8;
			while (e < t.len && (t.s[e] == ' ' || t.s[e] == '\t'))
				e++;
			if (t.len - t.i < 8 || strncmp(t.s + t.i, "requires", 8) || e >= t.len || t.s[e] != '=') {
				skip_line(&t);
				continue;
			}
			char key[16];
			uint32_t ka, kb;
			if (toml_key(&t, key, sizeof key, &ka, &kb, table) == 0)
				(void)toml_str_list(&t, &pk->proj_requires[0][0], sizeof pk->proj_requires[0],
						    CT_MAX_PKG, &pk->nproj_requires, table, key);
			continue;
		}
		char key[64], v[128];
		uint32_t ka, kb;
		if (toml_key(&t, key, sizeof key, &ka, &kb, table) != 0)
			continue;
		if (pkg && (!strcmp(key, "name") || !strcmp(key, "version"))) {
			char *dst = key[0] == 'n' ? pk->name : pk->version;
			if (toml_str_value(&t, v, sizeof v, table, key, "a string") != 0)
				continue;
			int cap = key[0] == 'n' ? (int)sizeof pk->name : (int)sizeof pk->version;
			if (snprintf(dst, (size_t)cap, "%s", v) >= cap) {
				error_at(tspan(&t, ka, t.i), "[package] %s is longer than %d bytes", key,
					 cap - 1);
				t.errors++;
				skip_line(&t);
				continue;
			}
		} else if (pkg && !strcmp(key, "tier")) {
			uint32_t a = t.i;
			pk->tier_sp = tspan(&t, ka, kb);
			if (t.i < t.len && t.s[t.i] >= '0' && t.s[t.i] <= '3' &&
			    (t.i + 1 >= t.len || t.s[t.i + 1] < '0' || t.s[t.i + 1] > '9')) {
				pk->tier = t.s[t.i++] - '0';
			} else {
				skip_line(&t);
				error_at(tspan(&t, a, t.i), "[package] tier is 0, 1, 2 or 3 (doc.pdf's tiers)");
				t.errors++;
				continue;
			}
		} else if (pkg && !strcmp(key, "requires")) {
			pk->requires_sp = tspan(&t, ka, kb);
			if (toml_str_list(&t, &pk->requires[0][0], sizeof pk->requires[0], CT_MAX_PKG,
					  &pk->nrequires, table, key) != 0)
				continue;
		} else if (pkg && !strcmp(key, "features")) {
			if (toml_str_list(&t, &pk->features[0][0], sizeof pk->features[0], CT_MAX_PKG,
					  &pk->nfeatures, table, key) != 0)
				continue;
		} else if (pkg && !strcmp(key, "device_test")) {
			if (toml_str_value(&t, pk->device_test, sizeof pk->device_test, table, key, "a file") != 0)
				continue;
			size_t n = strlen(pk->device_test);
			if (strpbrk(pk->device_test, "/\\") || n <= 4 || strcmp(pk->device_test + n - 4, ".gyr")) {
				error_at(tspan(&t, ka, t.i), "[package] device_test must name a .gyr file in tests/");
				t.errors++;
			}
		} else if (pkg && !strcmp(key, "test_fixtures")) {
			if (toml_str_list(&t, &pk->fixtures[0][0], sizeof pk->fixtures[0], CT_MAX_PKG,
					  &pk->nfixtures, table, key) != 0)
				continue;
		} else if (pkg && !strcmp(key, "description")) {
			if (toml_str_value(&t, pk->description, sizeof pk->description, table, key, "a string") != 0)
				continue;
		} else if (size) {
			uint64_t bytes;
			if (toml_str_value(&t, v, sizeof v, table, key, "a size, as in \"1.2 KB\"") != 0)
				continue;
			if (ct_parse_size(v, &bytes) != 0) {
				error_at(tspan(&t, ka, t.i), "[size] %s: '%s' is not a size (\"500 B\", "
					 "\"1.5 KB\"; K is 1024)", key, v);
				t.errors++;
				continue;
			}
			if (!strcmp(key, "ram")) {
				pk->ram = bytes;
			} else if (pk->nsize == CT_MAX_PKG) {
				error_at(tspan(&t, ka, kb), "[size] lists more than CT_MAX_PKG = %d budgets",
					 CT_MAX_PKG);
				t.errors++;
				continue;
			} else {
				struct ct_budget *b = &pk->size[pk->nsize];
				int k = snprintf(b->part, sizeof b->part, "%s", key);
				if (k >= (int)sizeof b->part) {
					error_at(tspan(&t, ka, kb), "[size] %s: a part's name is longer than "
						 "%d bytes", key, (int)sizeof b->part - 1);
					t.errors++;
					skip_line(&t);
					continue;
				}
				pk->nsize++;
				b->bytes = bytes;
				b->sp = tspan(&t, ka, kb);
			}
		} else if (hw && !strcmp(key, "tested_on")) {
			if (toml_str_list(&t, &pk->tested_on[0][0], sizeof pk->tested_on[0], CT_MAX_PKG,
					  &pk->ntested, table, key) != 0)
				continue;
		} else if (hw && !strcmp(key, "boards")) {
			if (toml_str_list(&t, &pk->boards[0][0], sizeof pk->boards[0], CT_MAX_PKG,
					  &pk->nboards, table, key) != 0)
				continue;
		} else if (exs) {
			if (pk->nexamples == CT_MAX_PKG) {
				error_at(tspan(&t, ka, kb), "[examples] lists more than CT_MAX_PKG = %d "
					 "examples", CT_MAX_PKG);
				t.errors++;
				skip_line(&t);
				continue;
			}
			struct ct_example *e = &pk->examples[pk->nexamples];
			snprintf(e->name, sizeof e->name, "%s", key);
			if (toml_str_list(&t, &e->parts[0][0], sizeof e->parts[0], CT_MAX_PKG, &e->nparts,
					  table, key) != 0)
				continue;
			pk->nexamples++;
		} else {
			error_at(tspan(&t, ka, kb), "unknown key '%s' in [%s]", key, table);
			t.errors++;
			skip_line(&t);
			continue;
		}
		toml_eol(&t, table);
	}
	return t.errors ? -1 : 0;
}

/* ---- [deps] (docs/deps.md §2) ----------------------------------------------- */

static int is_hex_id(const char *s)
{
	size_t n = strlen(s);
	if (n != 40 && n != 64)
		return 0;
	for (size_t i = 0; i < n; i++)
		if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f')))
			return 0;
	return 1;
}

/* The inline table `{ key = "value", ... }` of one entry at t->i into d.
 * Returns 0, or -1 after reporting (the line skipped). */
static int toml_dep_entry(struct toml *t, struct ct_dep *d, uint32_t ka, uint32_t kb)
{
	uint32_t a = t->i;
	if (t->i < t->len && t->s[t->i] == '"') {
		skip_line(t);
		error_at(tspan(t, a, t->i), "dependency '%s' is a version, which needs a registry, and "
			 "there is none in Phase 2: write { path = \"...\" } or { git = \"...\", tag = "
			 "\"...\" }", d->name);
		t->errors++;
		return -1;
	}
	if (t->i >= t->len || t->s[t->i] != '{') {
		skip_line(t);
		error_at(tspan(t, a, t->i), "dependency '%s' must be an inline table on one line, as in "
			 "{ path = \"../%s\" }", d->name, d->name);
		t->errors++;
		return -1;
	}
	t->i++;
	int path = 0;
	for (;;) {
		skip_ws(t, 0);
		if (t->i < t->len && t->s[t->i] == '}') {
			t->i++;
			break;
		}
		char key[64], v[CT_MAX_PATH];
		uint32_t ia, ib;
		if (toml_key(t, key, sizeof key, &ia, &ib, "deps") != 0)
			return -1;
		if (toml_str_value(t, v, sizeof v, "deps", key, "a string") != 0) {
			skip_line(t);
			return -1;
		}
		if (!strcmp(key, "path") || !strcmp(key, "git") || !strcmp(key, "lib")) {
			if (d->src[0]) {
				skip_line(t);
				error_at(tspan(t, ia, ib), "dependency '%s' has two of path, git and lib (or one "
					 "twice): it is one of them", d->name);
				t->errors++;
				return -1;
			}
			d->git = key[0] == 'g';
			d->lib = key[0] == 'l';
			path = !d->git;
			if (d->lib && (!v[0] || strchr(v, '/') || !strcmp(v, ".") || !strcmp(v, ".."))) {
				skip_line(t);
				error_at(tspan(t, ia, t->i), "dependency '%s': lib names a package of the "
					 "toolchain's lib/ directory, as in lib = \"gfx\", not '%s'", d->name, v);
				t->errors++;
				return -1;
			}
			snprintf(d->src, sizeof d->src, "%s", v);
			if (!v[0]) {
				skip_line(t);
				error_at(tspan(t, ia, ib), "dependency '%s': %s is empty", d->name, key);
				t->errors++;
				return -1;
			}
		} else if (!strcmp(key, "tag")) {
			if (snprintf(d->tag, sizeof d->tag, "%s", v) >= (int)sizeof d->tag) {
				skip_line(t);
				error_at(tspan(t, ia, t->i), "dependency '%s': tag is longer than %d "
					 "bytes", d->name, (int)sizeof d->tag - 1);
				t->errors++;
				return -1;
			}
		} else if (!strcmp(key, "rev")) {
			if (!is_hex_id(v)) {
				skip_line(t);
				error_at(tspan(t, ia, t->i), "dependency '%s': rev must be a full commit id (40 "
					 "hex digits), not '%s'", d->name, v);
				t->errors++;
				return -1;
			}
			snprintf(d->rev, sizeof d->rev, "%.*s", (int)sizeof d->rev - 1, v);   /* 40, 64 */
		} else if (!strcmp(key, "branch")) {
			skip_line(t);
			error_at(tspan(t, ia, ib), "dependency '%s' follows a branch, which moves, so the "
				 "build would not be reproducible: pin a tag = or a rev =", d->name);
			t->errors++;
			return -1;
		} else {
			skip_line(t);
			error_at(tspan(t, ia, ib), "unknown key '%s' in dependency '%s'; expected path, lib, "
				 "or git with tag or rev", key, d->name);
			t->errors++;
			return -1;
		}
		skip_ws(t, 0);
		if (t->i < t->len && t->s[t->i] == ',')
			t->i++;
	}
	const char *bad = !d->src[0] ? "needs path = \"...\", lib = \"...\" or git = \"...\""
		: d->lib && (d->tag[0] || d->rev[0]) ? "is a package of lib/, so it takes no tag or rev"
		: path && (d->tag[0] || d->rev[0]) ? "is a path, so it takes no tag or rev"
		: d->git && !d->tag[0] && !d->rev[0] ? "is a git repository and needs a tag = or a "
						       "rev = to pin it"
		: d->git && d->tag[0] && d->rev[0] ? "has both a tag and a rev: pin one" : NULL;
	if (bad) {
		error_at(tspan(t, ka, kb), "dependency '%s' %s", d->name, bad);
		t->errors++;
		skip_line(t);
		return -1;
	}
	toml_eol(t, "deps");
	return 0;
}

int ct_deps_load(const char *path, struct ct_dep *deps, int max, int *n)
{
	*n = 0;
	int file = diag_load_file(path);
	if (file < 0)
		return -1;
	const struct source_file *f = diag_file((uint32_t)file);
	struct toml t = {(uint32_t)file, f->text, 0, f->len, 0};
	int in_deps = 0, nseen = 0;
	struct {
		char name[64];
		span sp;
	} seen[2 * CT_MAX_DEPS];   /* every key, with errors or not, for "listed twice" */
	while (t.i < t.len) {
		skip_ws(&t, 1);
		if (t.i >= t.len)
			break;
		if (t.s[t.i] == '[') {
			uint32_t a = ++t.i;
			while (t.i < t.len && t.s[t.i] != ']' && t.s[t.i] != '\n')
				t.i++;
			in_deps = t.i - a == 4 && !strncmp(t.s + a, "deps", 4);
			if (t.i - a > 5 && !strncmp(t.s + a, "deps.", 5)) {
				error_at(tspan(&t, a, t.i), "[deps] takes one line per dependency, as in name = "
					 "{ path = \"...\" }, not subtables");
				t.errors++;
			}
			skip_line(&t);
			continue;
		}
		if (!in_deps) {
			skip_line(&t);
			continue;
		}
		char key[64];
		uint32_t ka, kb;
		if (toml_key(&t, key, sizeof key, &ka, &kb, "deps") != 0)
			continue;
		struct ct_dep d;
		memset(&d, 0, sizeof d);
		for (size_t i = 0; key[i]; i++)
			d.name[i] = key[i] == '-' ? '_' : key[i];
		d.sp = tspan(&t, ka, kb);
		int dup = -1;
		for (int i = 0; i < nseen && dup < 0; i++)
			if (!strcmp(seen[i].name, d.name))
				dup = i;
		if (dup >= 0) {
			error_at(d.sp, "dependency '%s' is listed twice in [deps]", d.name);
			note_at(seen[dup].sp, "'%s' is first listed here", d.name);
			t.errors++;
			skip_line(&t);
			continue;
		}
		if (nseen < 2 * CT_MAX_DEPS) {
			snprintf(seen[nseen].name, sizeof seen[nseen].name, "%s", d.name);
			seen[nseen++].sp = d.sp;
		}
		if (toml_dep_entry(&t, &d, ka, kb) != 0)
			continue;
		if (*n == max) {
			error_at(d.sp, "[deps] lists more than CT_MAX_DEPS = %d dependencies", max);
			t.errors++;
			continue;
		}
		deps[(*n)++] = d;
	}
	return t.errors ? -1 : 0;
}
