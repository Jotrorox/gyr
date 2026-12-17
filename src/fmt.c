/* Deferred logging (std.fmt): the log table, its text form, and the one
 * decoder `gyr sim` and `gyr flash --monitor` share. The
 * specification is docs/fmt.md. */

#include "fmt.h"
#include "diag.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

const char *const fmt_kind_names[FK__COUNT] = {"u8", "u16", "u32", "u64", "i8", "i16", "i32",
						"i64", "bool", "q8", "q16", "q32"};
const char *const fmt_level_names[FL__COUNT] = {"trace", "debug", "info", "warn", "error"};

uint32_t fmt_kind_size(int kind)
{
	static const uint8_t size[FK__COUNT] = {1, 2, 4, 8, 1, 2, 4, 8, 1, 1, 2, 4};
	return kind >= 0 && kind < FK__COUNT ? size[kind] : 0;
}

/* ---- format strings ------------------------------------------------------------- */

/* The length of the escape at s (a backslash), as the lexer accepted it. */
static size_t escape_len(const char *s, const char *e)
{
	if (s + 1 >= e)
		return 1;
	if (s[1] == 'x')
		return s + 4 <= e ? 4 : (size_t)(e - s);
	if (s[1] == 'u') {
		const char *q = s + 2;
		while (q < e && *q != '}')
			q++;
		return (size_t)(q < e ? q + 1 - s : e - s);
	}
	return 2;
}

/* The placeholder at s ('{', not "{{"): its spec ('d', 'x', 'X', 'b') and
 * length, or 0 when it is not one. */
static size_t hole(const char *s, const char *e, char *spec)
{
	if (s + 1 < e && s[1] == '}') {
		*spec = 'd';
		return 2;
	}
	if (s + 3 < e && s[1] == ':' && (s[2] == 'x' || s[2] == 'X' || s[2] == 'b') && s[3] == '}') {
		*spec = s[2];
		return 4;
	}
	return 0;
}

int fmt_scan(const char *text, size_t len, char *err, size_t errlen)
{
	const char *s = text, *e = text + len;
	int holes = 0;
	while (s < e) {
		char spec;
		size_t k;
		if (*s == '\\') {
			s += escape_len(s, e);
		} else if (*s == '{' && s + 1 < e && s[1] == '{') {
			s += 2;
		} else if (*s == '}' && s + 1 < e && s[1] == '}') {
			s += 2;
		} else if (*s == '{') {
			if (!(k = hole(s, e, &spec))) {
				snprintf(err, errlen, "'{' at byte %zu of the format string starts no "
					 "placeholder: write {}, {:x}, {:X} or {:b}, and {{ for a brace",
					 (size_t)(s - text));
				return -1;
			}
			holes++;
			s += k;
		} else if (*s == '}') {
			snprintf(err, errlen, "a lone '}' at byte %zu of the format string: write }} for "
				 "a brace", (size_t)(s - text));
			return -1;
		} else {
			s++;
		}
	}
	return holes;
}

int fmt_piece(const char **sp, const char *e, char *out, size_t cap, size_t *n, char *spec)
{
	const char *s = *sp;
	size_t k, o = 0;
	if (s >= e)
		return 0;
	if (*s == '{' && !(s + 1 < e && s[1] == '{') && (k = hole(s, e, spec)) > 0) {
		*sp = s + k;
		return 2;
	}
	while (s < e) {
		if (*s == '\\') {
			k = escape_len(s, e);
		} else if ((*s == '{' || *s == '}') && s + 1 < e && s[1] == *s) {
			if (o < cap)
				out[o++] = *s;
			s += 2;
			continue;
		} else if (*s == '{' || *s == '}') {
			break;
		} else {
			k = 1;
		}
		for (size_t i = 0; i < k && o < cap; i++)
			out[o++] = s[i];
		s += k;
	}
	*sp = s;
	*n = o;
	return 1;
}

/* The placeholder at s ('{', not "{{") for buffer/sink format calls:
 * {} or {: [[FILL] <|>|^] [+] [0] [WIDTH] [.PREC] [x|X|b|e|E] [?] }. FILL
 * is one printable ASCII byte other than a brace or a backslash. Returns
 * length, or 0 if invalid. */
static int is_align(char ch) { return ch == '<' || ch == '>' || ch == '^'; }

static size_t hole_buf(const char *s, const char *e, struct fmt_spec *spec)
{
	spec->kind = 'd';
	spec->zero = 0;
	spec->width = 0;
	spec->prec = -1;
	spec->debug = 0;
	spec->align = 0;
	spec->fill = ' ';
	spec->plus = 0;
	if (s + 1 < e && s[1] == '}')
		return 2;
	if (s + 2 >= e || s[1] != ':')
		return 0;
	const char *p = s + 2;
	int any = 0;
	if (p + 1 < e && is_align(p[1]) && p[0] >= 32 && p[0] < 127 && p[0] != '{' &&
	    p[0] != '}' && p[0] != '\\') {
		spec->fill = p[0];
		spec->align = p[1];
		p += 2;
		any = 1;
	} else if (p < e && is_align(*p)) {
		spec->align = *p++;
		any = 1;
	}
	if (p < e && *p == '+') {
		spec->plus = 1;
		p++;
		any = 1;
	}
	if (p < e && *p == '0') {
		spec->zero = 1;
		p++;
		/* '0' must be followed by a non-zero width (e.g. {:08x} or {:04}). */
		if (p >= e || *p < '1' || *p > '9')
			return 0;
	}
	if (p < e && *p >= '1' && *p <= '9') {
		unsigned w = 0;
		while (p < e && *p >= '0' && *p <= '9') {
			w = w * 10 + (unsigned)(*p - '0');
			if (w > 64)
				return 0;
			p++;
		}
		spec->width = (uint8_t)w;
		any = 1;
	}
	if (p < e && *p == '.') {
		p++;
		if (p >= e || *p < '0' || *p > '9')
			return 0;
		unsigned pr = 0;
		while (p < e && *p >= '0' && *p <= '9') {
			pr = pr * 10 + (unsigned)(*p - '0');
			if (pr > 16)
				return 0;
			p++;
		}
		spec->prec = (int8_t)pr;
		any = 1;
	}
	if (p < e && (*p == 'x' || *p == 'X' || *p == 'b' || *p == 'e' || *p == 'E')) {
		spec->kind = *p++;
		any = 1;
	}
	if (p < e && *p == '?') {
		spec->debug = 1;
		p++;
		any = 1;
	}
	if (!any || p >= e || *p != '}')
		return 0;
	return (size_t)(p + 1 - s);
}

int fmt_scan_buf(const char *text, size_t len, char *err, size_t errlen)
{
	const char *s = text, *e = text + len;
	int holes = 0;
	while (s < e) {
		struct fmt_spec spec;
		size_t k;
		if (*s == '\\') {
			s += escape_len(s, e);
		} else if (*s == '{' && s + 1 < e && s[1] == '{') {
			s += 2;
		} else if (*s == '}' && s + 1 < e && s[1] == '}') {
			s += 2;
		} else if (*s == '{') {
			if (!(k = hole_buf(s, e, &spec))) {
				snprintf(err, errlen, "'{' at byte %zu of the format string starts no "
					 "placeholder: write {}, {:?}, {:x}, {:X}, {:b}, {:e}, {:0N}, {:.N}, {:+}, or an "
					 "alignment {:<N}, {:>N}, {:^N} (a fill byte before it: {:*^N}), and {{ for a brace",
					 (size_t)(s - text));
				return -1;
			}
			holes++;
			s += k;
		} else if (*s == '}') {
			snprintf(err, errlen, "a lone '}' at byte %zu of the format string: write }} for "
				 "a brace", (size_t)(s - text));
			return -1;
		} else {
			s++;
		}
	}
	return holes;
}

int fmt_piece_buf(const char **sp, const char *e, char *out, size_t cap, size_t *n,
		  struct fmt_spec *spec)
{
	const char *s = *sp;
	size_t k, o = 0;
	if (s >= e)
		return 0;
	if (*s == '{' && !(s + 1 < e && s[1] == '{') && (k = hole_buf(s, e, spec)) > 0) {
		*sp = s + k;
		return 2;
	}
	while (s < e) {
		if (*s == '\\') {
			k = escape_len(s, e);
		} else if ((*s == '{' || *s == '}') && s + 1 < e && s[1] == *s) {
			if (o < cap)
				out[o++] = *s;
			s += 2;
			continue;
		} else if (*s == '{' || *s == '}') {
			break;
		} else {
			k = 1;
		}
		for (size_t i = 0; i < k && o < cap; i++)
			out[o++] = s[i];
		s += k;
	}
	*sp = s;
	*n = o;
	return 1;
}

struct fmt_site *fmt_add(struct fmt_table *t, int level, const char *text, size_t len,
			 const char *loc)
{
	if (t->n == FMT_MAX_SITES)
		return NULL;
	if (t->n == t->cap) {
		uint32_t cap = t->cap ? t->cap * 2 : 16;
		struct fmt_site *s = arena_alloc(t->a, cap * sizeof *s);
		if (t->n)
			memcpy(s, t->sites, t->n * sizeof *s);
		t->sites = s;
		t->cap = cap;
	}
	struct fmt_site *s = &t->sites[t->n++];
	memset(s, 0, sizeof *s);
	s->id = (uint16_t)t->n;
	s->level = (uint8_t)level;
	s->text = arena_strndup(t->a, text, len);
	s->loc = arena_strndup(t->a, loc, strlen(loc));
	return s;
}

void fmt_copy(struct fmt_table *dst, const struct fmt_table *src)
{
	for (uint32_t i = 0; i < src->n; i++) {
		const struct fmt_site *s = &src->sites[i];
		struct fmt_site *d = fmt_add(dst, s->level, s->text, strlen(s->text), s->loc);
		d->nargs = s->nargs;
		memcpy(d->args, s->args, sizeof d->args);
		memcpy(d->frac, s->frac, sizeof d->frac);
	}
	memcpy(dst->pin, src->pin, sizeof dst->pin);
	dst->baud = src->baud;
	dst->nuarts = src->nuarts;
	memcpy(dst->console, src->console, sizeof dst->console);
	memcpy(dst->part, src->part, sizeof dst->part);
	dst->clock = src->clock;
	dst->micronucleus = src->micronucleus;
}

/* ---- the table as text ---------------------------------------------------------- */

void fmt_write(const struct fmt_table *t, FILE *out)
{
	fprintf(out, "# the image's record (docs/stdlib.md): its part and clock, the log UART, "
		"and the log table: ID, level, source, format, argument types\nfmt 1\n");
	if (t->part[0])
		fprintf(out, "part %s\n", t->part);
	if (t->clock)
		fprintf(out, "clock %" PRIu64 "\n", t->clock);
	if (t->micronucleus)
		fprintf(out, "bootloader micronucleus 0x%04" PRIx32 "\n", t->micronucleus);
	if (t->baud)
		fprintf(out, "uart %s %" PRIu32 "\n", t->pin[0] ? t->pin : "-", t->baud);
	if (t->console[0])
		fprintf(out, "console %s\n", t->console);
	for (uint32_t i = 0; i < t->n; i++) {
		const struct fmt_site *s = &t->sites[i];
		fprintf(out, "%u %s %s \"%s\"", s->id, fmt_level_names[s->level], s->loc, s->text);
		for (uint32_t k = 0; k < s->nargs; k++) {
			if (s->args[k] >= FK_Q8)   /* q<I,F> as qI.F */
				fprintf(out, " q%u.%u", 8 * fmt_kind_size(s->args[k]) - s->frac[k], s->frac[k]);
			else
				fprintf(out, " %s", fmt_kind_names[s->args[k]]);
		}
		fputc('\n', out);
	}
}

/* A word of the line at *p (up to a blank); returns its length. */
static size_t word(const char **p, const char *e, const char **w)
{
	while (*p < e && (**p == ' ' || **p == '\t'))
		(*p)++;
	*w = *p;
	while (*p < e && **p != ' ' && **p != '\t')
		(*p)++;
	return (size_t)(*p - *w);
}

static int is(const char *w, size_t n, const char *s)
{
	return strlen(s) == n && !strncmp(w, s, n);
}

static int number(const char *w, size_t n, uint64_t *v)
{
	*v = 0;
	if (!n)
		return -1;
	for (size_t i = 0; i < n; i++) {
		if (w[i] < '0' || w[i] > '9' || *v > UINT32_MAX)
			return -1;
		*v = *v * 10 + (uint64_t)(w[i] - '0');
	}
	return 0;
}

int fmt_read(struct fmt_table *t, uint32_t file)
{
	const struct source_file *f = diag_file(file);
	int before = diag_error_count(), version = 0;
	const char *p = f->text, *end = f->text + f->len;
	while (p < end) {
		const char *ln = p, *e = memchr(p, '\n', (size_t)(end - p));
		if (!e)
			e = end;
		p = e < end ? e + 1 : end;
		span sp = {file, (uint32_t)(ln - f->text), (uint32_t)(e - f->text)};
		const char *q = ln, *w;
		size_t n = word(&q, e, &w);
		if (!n || w[0] == '#')
			continue;
		uint64_t v;
		if (!version) {
			const char *w2;
			size_t n2 = word(&q, e, &w2);
			if (!is(w, n, "fmt") || !is(w2, n2, "1")) {
				error_at(sp, "this is not a log table of version 1 (its first line must be "
					 "'fmt 1')");
				return diag_error_count() - before;
			}
			version = 1;
			continue;
		}
		if (is(w, n, "part") || is(w, n, "clock")) {
			const char *vw;
			size_t vn = word(&q, e, &vw);
			if (w[0] == 'p' && vn && vn < sizeof t->part) {
				snprintf(t->part, sizeof t->part, "%.*s", (int)vn, vw);
			} else if (w[0] == 'c' && !number(vw, vn, &v) && v) {
				t->clock = v;
			} else {
				error_at(sp, "expected '%s %s'", w[0] == 'p' ? "part" : "clock",
					 w[0] == 'p' ? "NAME" : "HZ");
			}
			continue;
		}
		if (is(w, n, "bootloader")) {
			const char *kw, *aw;
			size_t kn = word(&q, e, &kw), an = word(&q, e, &aw);
			char *endp = NULL, num[16];
			snprintf(num, sizeof num, "%.*s", an < sizeof num ? (int)an : 0, aw);
			unsigned long a = strtoul(num, &endp, 16);
			if (!is(kw, kn, "micronucleus") || an < 3 || strncmp(aw, "0x", 2) || !endp ||
			    *endp || !a || a > 0xFFFF) {
				error_at(sp, "expected 'bootloader micronucleus ADDRESS' (an address in hex, "
					 "as in 0x1780)");
				continue;
			}
			t->micronucleus = (uint32_t)a;
			continue;
		}
		if (is(w, n, "console")) {
			const char *cw;
			size_t cn = word(&q, e, &cw);
			if (!cn || cn >= sizeof t->console) {
				error_at(sp, "expected 'console NAME' (the part's console, as usb-serial-jtag)");
				continue;
			}
			snprintf(t->console, sizeof t->console, "%.*s", (int)cn, cw);
			continue;
		}
		if (is(w, n, "uart")) {
			const char *pw, *bw;
			size_t pn = word(&q, e, &pw), bn = word(&q, e, &bw);
			if (!pn || pn >= sizeof t->pin || number(bw, bn, &v) || !v) {
				error_at(sp, "expected 'uart PIN BAUD'");
				continue;
			}
			snprintf(t->pin, sizeof t->pin, "%.*s", is(pw, pn, "-") ? 0 : (int)pn, pw);
			t->baud = (uint32_t)v;
			continue;
		}
		if (number(w, n, &v) || v != t->n + 1) {
			error_at(sp, "expected record %" PRIu32 " (the IDs count up from 1)", t->n + 1);
			continue;
		}
		const char *lw, *sw;
		size_t lnn = word(&q, e, &lw), sn = word(&q, e, &sw);
		int level = -1;
		for (int k = 0; k < FL__COUNT; k++)
			if (is(lw, lnn, fmt_level_names[k]))
				level = k;
		while (q < e && (*q == ' ' || *q == '\t'))
			q++;
		const char *ts = q + 1, *te = ts;
		while (q < e && *q == '"' && te < e && *te != '"')
			te += *te == '\\' ? escape_len(te, e) : 1;
		if (level < 0 || !sn || q >= e || *q != '"' || te >= e) {
			error_at(sp, "expected 'ID LEVEL FILE:LINE:COL \"FORMAT\" TYPES...'");
			continue;
		}
		char err[200], loc[256];
		snprintf(loc, sizeof loc, "%.*s", (int)sn, sw);
		int holes = fmt_scan(ts, (size_t)(te - ts), err, sizeof err);
		struct fmt_site *s = holes < 0 ? NULL : fmt_add(t, level, ts, (size_t)(te - ts), loc);
		if (!s) {
			error_at(sp, "%s", holes < 0 ? err : "more than FMT_MAX_SITES records");
			continue;
		}
		q = te + 1;
		const char *kw;
		size_t kn;
		while ((kn = word(&q, e, &kw)) > 0) {
			int kind = -1;
			unsigned qi = 0, qf = 0;
			for (int k = 0; k < FK_Q8; k++)
				if (is(kw, kn, fmt_kind_names[k]))
					kind = k;
			if (kind < 0 && kn < 16 && kw[0] == 'q') {   /* qI.F: q<I,F> */
				char buf[16], tail;
				snprintf(buf, sizeof buf, "%.*s", (int)kn, kw);
				if (sscanf(buf, "q%u.%u%c", &qi, &qf, &tail) == 2 && qi >= 1 &&
				    (qi + qf == 8 || qi + qf == 16 || qi + qf == 32))
					kind = qi + qf == 8 ? FK_Q8 : qi + qf == 16 ? FK_Q16 : FK_Q32;
			}
			if (kind < 0 || s->nargs == FMT_MAX_ARGS) {
				error_at(sp, "'%.*s' is not an argument type of a record (u8 .. u64, i8 .. "
					 "i64, bool, qI.F of 8, 16 or 32 bits; at most FMT_MAX_ARGS = %d)",
					 (int)kn, kw, FMT_MAX_ARGS);
				break;
			}
			s->frac[s->nargs] = (uint8_t)qf;
			s->args[s->nargs++] = (uint8_t)kind;
		}
		if (s->nargs != holes)
			error_at(sp, "record %u has %d placeholders and %u argument types", s->id, holes,
				 s->nargs);
	}
	if (!version)
		error_plain("%s: an empty log table (its first line must be 'fmt 1')", f->name);
	return diag_error_count() - before;
}

int fmt_uart_cycles(uint64_t hz, uint64_t baud, const char *part, uint64_t *cycles, char *err,
		    size_t errlen)
{
	uint64_t c = baud ? (hz + baud / 2) / baud : 0;
	uint64_t made = c * baud, off = made > hz ? made - hz : hz - made;
	*cycles = c;
	if (!baud || c < 9) {
		snprintf(err, errlen, "the soft UART cannot send %" PRIu64 " baud on the %s at %" PRIu64
			 " Hz: a bit would be %" PRIu64 " cycles, and the transmitter needs at least 9",
			 baud, part, hz, c);
		return -1;
	}
	if (off * 50 > hz) {
		snprintf(err, errlen, "the soft UART cannot send %" PRIu64 " baud on the %s at %" PRIu64
			 " Hz: the nearest bit time, %" PRIu64 " cycles, is %" PRIu64 ".%" PRIu64 " %% off "
			 "(at most 2 %%)", baud, part, hz, c, off * 100 / hz, off * 1000 / hz % 10);
		return -1;
	}
	return 0;
}

/* ---- the decoder ---------------------------------------------------------------- */

void fmt_time(uint64_t t_ns, char *buf, size_t n)
{
	snprintf(buf, n, "%" PRIu64 ".%06" PRIu64, t_ns / 1000000000u, t_ns / 1000u % 1000000u);
}

/* The table as std.fmt.decode reads it (docs/fmt.md §10.2): u32 N, N
 * offsets, then per site level, nargs, kinds, fraction bits, u16 the
 * format's length and the format as written; little-endian. */
const uint8_t *fmt_table_bytes(const struct fmt_table *t, size_t *n)
{
	static const uint8_t empty[4];
	if (!t || !t->n || !t->a) {
		*n = sizeof empty;
		return empty;
	}
	size_t len = 4 + 4 * (size_t)t->n;
	for (uint32_t i = 0; i < t->n; i++)
		len += 4 + 2 * (size_t)t->sites[i].nargs + strlen(t->sites[i].text);
	uint8_t *b = arena_alloc(t->a, len), *p = b + 4 + 4 * (size_t)t->n;
	for (int k = 0; k < 4; k++)
		b[k] = (uint8_t)(t->n >> (8 * k));
	for (uint32_t i = 0; i < t->n; i++) {
		const struct fmt_site *s = &t->sites[i];
		uint32_t off = (uint32_t)(p - b);
		size_t tl = strlen(s->text);
		for (int k = 0; k < 4; k++)
			b[4 + 4 * i + (uint32_t)k] = (uint8_t)(off >> (8 * k));
		*p++ = s->level;
		*p++ = s->nargs;
		memcpy(p, s->args, s->nargs);
		p += s->nargs;
		memcpy(p, s->frac, s->nargs);
		p += s->nargs;
		*p++ = (uint8_t)tl;
		*p++ = (uint8_t)(tl >> 8);
		memcpy(p, s->text, tl);
		p += tl;
	}
	*n = len;
	return b;
}

#ifdef GYR_DECODER
/* The decoder written in Gyr (docs/fmt.md §10.3): std/fmt/decode, built
 * by stage 0 of meson.build as a relocatable object for this machine and
 * linked in; decode.h is the header it wrote beside the object. */
#include "decode.h"

_Static_assert(sizeof(Decoder) <= FMT_GYR_STATE, "std.fmt.decode's Decoder fits FMT_GYR_STATE");

const char *fmt_decoder_impl(void)
{
	return "std.fmt.decode (Gyr, built by stage 0 for " GYR_DECODER_HOST ")";
}

static Decoder *gyr_state(struct fmt_decoder *d)
{
	return (Decoder *)(void *)d->gyr.bytes;
}

/* The totals live in the Gyr state while it runs, in d for the callers. */
static void gyr_out(struct fmt_decoder *d, const uint8_t *b, size_t n)
{
	if (n)
		fwrite(b, 1, n, d->out);
	d->records = gyr_state(d)->records;
	d->dropped = gyr_state(d)->dropped;
}

void fmt_decoder_init(struct fmt_decoder *d, const struct fmt_table *t, FILE *out,
		      const char *prefix)
{
	memset(d, 0, sizeof *d);
	d->t = t;
	d->out = out;
	d->prefix = prefix ? prefix : "";
	d->table = fmt_table_bytes(t, &d->table_len);
	gyr_fmt_start(gyr_state(d), (const uint8_t *)d->prefix, strlen(d->prefix), 0);
}

void fmt_decoder_frames(struct fmt_decoder *d)
{
	d->frames = 1;
	gyr_fmt_start(gyr_state(d), (const uint8_t *)d->prefix, strlen(d->prefix), 1);
}

void fmt_decoder_feed(struct fmt_decoder *d, uint8_t b, uint64_t t_ns)
{
	static uint8_t buf[FMT_GYR_OUT];
	Decoder *m = gyr_state(d);
	m->records = d->records;
	m->dropped = d->dropped;
	gyr_out(d, buf, gyr_fmt_feed(m, d->table, d->table_len, b, t_ns, buf, sizeof buf));
	while (m->more)
		gyr_out(d, buf, gyr_fmt_pump(m, d->table, d->table_len, buf, sizeof buf));
}

void fmt_decoder_finish(struct fmt_decoder *d, uint64_t t_ns)
{
	static uint8_t buf[FMT_GYR_OUT];
	Decoder *m = gyr_state(d);
	m->records = d->records;
	m->dropped = d->dropped;
	gyr_out(d, buf, gyr_fmt_finish(m, d->table, d->table_len, t_ns, buf, sizeof buf));
}

#else

const char *fmt_decoder_impl(void)
{
	return "src/fmt.c (C)";
}

void fmt_decoder_init(struct fmt_decoder *d, const struct fmt_table *t, FILE *out,
		      const char *prefix)
{
	memset(d, 0, sizeof *d);
	d->t = t;
	d->out = out;
	d->prefix = prefix ? prefix : "";
}

static int hexval(int c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
		: c >= 'A' && c <= 'F' ? c - 'A' + 10 : 0;
}

/* The code point of hex digits [s, e) as UTF-8. */
static void put_utf8(FILE *out, const char *s, const char *e)
{
	uint32_t cp = 0;
	for (; s < e; s++)
		cp = cp * 16 + (uint32_t)hexval(*s);
	if (cp < 0x80) {
		fputc((int)cp, out);
	} else if (cp < 0x800) {
		fputc((int)(0xC0 | cp >> 6), out);
		fputc((int)(0x80 | (cp & 0x3F)), out);
	} else if (cp < 0x10000) {
		fputc((int)(0xE0 | cp >> 12), out);
		fputc((int)(0x80 | (cp >> 6 & 0x3F)), out);
		fputc((int)(0x80 | (cp & 0x3F)), out);
	} else {
		fputc((int)(0xF0 | cp >> 18), out);
		fputc((int)(0x80 | (cp >> 12 & 0x3F)), out);
		fputc((int)(0x80 | (cp >> 6 & 0x3F)), out);
		fputc((int)(0x80 | (cp & 0x3F)), out);
	}
}

/* One argument, as its placeholder asks; frac: a q<I,F>'s F. */
static void put_value(FILE *out, int kind, uint32_t frac, const uint8_t *b, char spec)
{
	uint32_t size = fmt_kind_size(kind);
	uint64_t u = 0;
	for (uint32_t i = 0; i < size; i++)
		u |= (uint64_t)b[i] << (8 * i);
	if (kind == FK_BOOL && spec == 'd') {
		if (u <= 1)
			fputs(u ? "true" : "false", out);
		else
			fprintf(out, "?%" PRIu64, u);
		return;
	}
	if (spec == 'x' || spec == 'X') {
		fprintf(out, spec == 'x' ? "%" PRIx64 : "%" PRIX64, u);
		return;
	}
	if (spec == 'b') {
		int top = 63;
		while (top > 0 && !(u >> top & 1))
			top--;
		for (; top >= 0; top--)
			fputc('0' + (int)(u >> top & 1), out);
		return;
	}
	int sgn = (kind >= FK_I8 && kind <= FK_I64) || kind >= FK_Q8;
	if (sgn && size < 8 && (u >> (8 * size - 1) & 1))
		u |= ~0ull << (8 * size);
	if (kind >= FK_Q8) {
		/* raw / 2^F, rounded to the decimals that tell two steps apart:
		 * the fewest d with 10^d >= 2^F (q<8,8>: 3, 21.500) */
		int64_t v = (int64_t)u;
		uint64_t m = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v, p10 = 1;
		uint64_t one = 1ull << frac, whole = m >> frac, r = m & (one - 1), f = 0;
		uint32_t d = 0;
		while (p10 < one) {   /* a digit at a time: r < 2^31, so r x 10 fits */
			p10 *= 10;
			r *= 10;
			f = f * 10 + (r >> frac);
			r &= one - 1;
			d++;
		}
		/* half up; f stays below 10^d: the largest fraction, 1 - 2^-F, is
		 * at most 1 - 10^-d, more than half a step from 1 */
		if (2 * r >= one)
			f++;
		fprintf(out, "%s%" PRIu64, v < 0 ? "-" : "", whole);
		if (d)
			fprintf(out, ".%0*" PRIu64, (int)d, f);
		return;
	}
	if (kind >= FK_I8 && kind <= FK_I64)
		fprintf(out, "%" PRId64, (int64_t)u);
	else
		fprintf(out, "%" PRIu64, u);
}

/* The format string with its escapes decoded and its placeholders filled. */
static void render(FILE *out, const struct fmt_site *s, const uint8_t *args)
{
	const char *p = s->text, *e = p + strlen(p);
	uint32_t k = 0, off = 0;
	while (p < e) {
		char spec;
		size_t n;
		if (*p == '\\') {
			n = escape_len(p, e);
			char c = n > 1 ? p[1] : '\\';
			if (c == 'n')
				fputc('\n', out);
			else if (c == 't')
				fputc('\t', out);
			else if (c == 'r')
				fputc('\r', out);
			else if (c == '0')
				fputc(0, out);
			else if (c == 'x' && n == 4)
				fputc(hexval(p[2]) * 16 + hexval(p[3]), out);
			else if (c == 'u')
				put_utf8(out, p + 3, p + n - 1);
			else
				fputc(c, out);
			p += n;
		} else if ((*p == '{' || *p == '}') && p + 1 < e && p[1] == *p) {
			fputc(*p, out);
			p += 2;
		} else if (*p == '{' && (n = hole(p, e, &spec)) > 0 && k < s->nargs) {
			put_value(out, s->args[k], s->frac[k], args + off, spec);
			off += fmt_kind_size(s->args[k]);
			k++;
			p += n;
		} else {
			fputc(*p++, out);
		}
	}
}

static void flush_skipped(struct fmt_decoder *d)
{
	if (!d->skipped)
		return;
	char ts[32];
	fmt_time(d->skip_time, ts, sizeof ts);
	fprintf(d->out, "%s%s ?     skipped %" PRIu64 " byte%s that start%s no record\n", d->prefix, ts,
		d->skipped, d->skipped == 1 ? "" : "s", d->skipped == 1 ? "s" : "");
	d->dropped += d->skipped;
	d->skipped = 0;
}

/* Prints the record in the first d->need bytes and keeps the bytes after it. */
static void emit(struct fmt_decoder *d)
{
	flush_skipped(d);
	char ts[32];
	fmt_time(d->times[0], ts, sizeof ts);
	fprintf(d->out, "%s%s %-5s ", d->prefix, ts, fmt_level_names[d->site->level]);
	render(d->out, d->site, d->buf + 2);
	fputc('\n', d->out);
	d->records++;
	d->n -= d->need;
	memmove(d->buf, d->buf + d->need, d->n);
	memmove(d->times, d->times + d->need, d->n * sizeof *d->times);
	d->need = 0;
	d->site = NULL;
}

/* Does the record in buf hold a value its types allow (a bool is 0 or 1)? */
static int plausible(const struct fmt_decoder *d)
{
	uint32_t off = 2;
	for (uint32_t k = 0; k < d->site->nargs; k++) {
		if (d->site->args[k] == FK_BOOL && d->buf[off] > 1)
			return 0;
		off += fmt_kind_size(d->site->args[k]);
	}
	return 1;
}

void fmt_decoder_frames(struct fmt_decoder *d)
{
	d->frames = 1;
}

/* CRC-8/SMBUS (docs/bytes.md §7): polynomial 0x07, initial 0. */
static uint8_t crc8(const uint8_t *b, uint32_t n)
{
	uint8_t c = 0;
	for (uint32_t i = 0; i < n; i++) {
		c ^= b[i];
		for (int k = 0; k < 8; k++)
			c = (uint8_t)(c & 0x80 ? c << 1 ^ 0x07 : c << 1);
	}
	return c;
}

static void frame_drop(struct fmt_decoder *d, const char *why)
{
	char ts[32];
	fmt_time(d->ftime, ts, sizeof ts);
	fprintf(d->out, "%s%s ?     frame dropped (%" PRIu32 " byte%s): %s\n", d->prefix, ts, d->fn,
		d->fn == 1 ? "" : "s", why);
	d->dropped += d->fn + 1;   /* and its zero */
}

/* The frame in d->frame[0..fn) has ended at a zero. */
static void frame_end(struct fmt_decoder *d)
{
	uint8_t dec[FMT_FRAME_MAX];
	uint32_t i = 0, n = 0;
	if (d->fn > FMT_FRAME_MAX) {
		frame_drop(d, "longer than FMT_FRAME_MAX (256) bytes");
		return;
	}
	if (d->fn == 0) {
		frame_drop(d, "a lone zero");
		return;
	}
	while (i < d->fn) {
		uint32_t code = d->frame[i++];
		if (i + code - 1 > d->fn) {
			frame_drop(d, "a COBS run cut short");
			return;
		}
		for (uint32_t k = 1; k < code; k++)
			dec[n++] = d->frame[i++];
		if (code != 0xFF && i < d->fn)
			dec[n++] = 0;
	}
	if (n < 1 || crc8(dec, n) != 0) {
		frame_drop(d, n < 1 ? "no CRC byte" : "its CRC-8 does not check");
		return;
	}
	char ts[32];
	fmt_time(d->ftime, ts, sizeof ts);
	fprintf(d->out, "%s%s frame %" PRIu32 " byte%s:", d->prefix, ts, n - 1, n - 1 == 1 ? "" : "s");
	for (uint32_t k = 0; k + 1 < n; k++)
		fprintf(d->out, " %02x", dec[k]);
	fputc('\n', d->out);
	d->records++;
}

static void frame_feed(struct fmt_decoder *d, uint8_t b, uint64_t t_ns)
{
	if (d->fn == 0)
		d->ftime = t_ns;
	if (b == 0) {
		frame_end(d);
		d->fn = 0;
		return;
	}
	if (d->fn < sizeof d->frame)
		d->frame[d->fn] = b;
	if (d->fn < UINT32_MAX)
		d->fn++;
}

void fmt_decoder_feed(struct fmt_decoder *d, uint8_t b, uint64_t t_ns)
{
	if (d->frames) {
		frame_feed(d, b, t_ns);
		return;
	}
	d->times[d->n] = t_ns;
	d->buf[d->n++] = b;
	for (;;) {
		if (d->n >= 2 && !d->site) {
			uint32_t id = (uint32_t)d->buf[0] | (uint32_t)d->buf[1] << 8;
			if (id >= 1 && id <= d->t->n) {
				d->site = &d->t->sites[id - 1];
				d->need = 2;
				for (uint32_t k = 0; k < d->site->nargs; k++)
					d->need += fmt_kind_size(d->site->args[k]);
			}
		}
		if (d->n >= 2 && (!d->site || (d->n >= d->need && !plausible(d)))) {
			/* No record starts at the first byte: drop it, and look
			 * again from the next one with the bytes already read. */
			if (!d->skipped)
				d->skip_time = d->times[0];
			d->skipped++;
			d->n--;
			memmove(d->buf, d->buf + 1, d->n);
			memmove(d->times, d->times + 1, d->n * sizeof *d->times);
			d->site = NULL;
			d->need = 0;
			continue;
		}
		if (d->site && d->n >= d->need) {
			emit(d);
			continue;
		}
		return;
	}
}

void fmt_decoder_finish(struct fmt_decoder *d, uint64_t t_ns)
{
	if (d->frames) {
		if (d->fn) {
			char ts[32];
			fmt_time(d->ftime, ts, sizeof ts);
			fprintf(d->out, "%s%s ?     the stream ends inside a frame (%" PRIu32 " byte%s)\n",
				d->prefix, ts, d->fn, d->fn == 1 ? "" : "s");
			d->dropped += d->fn;
			d->fn = 0;
		}
		return;
	}
	flush_skipped(d);
	if (d->n && !d->site) {
		char ts[32];
		fmt_time(d->times[0], ts, sizeof ts);
		fprintf(d->out, "%s%s ?     the stream ends inside a record's ID (1 byte)\n", d->prefix,
			ts);
		d->dropped += d->n;
		d->n = 0;
	}
	if (d->site) {
		char ts[32];
		fmt_time(t_ns, ts, sizeof ts);
		fprintf(d->out, "%s%s ?     record %u cut short: %" PRIu32 " of its %" PRIu32 " bytes "
			"came\n", d->prefix, ts, d->site->id, d->n, d->need);
		d->dropped += d->n;
		d->n = d->need = 0;
		d->site = NULL;
	}
}

#endif
