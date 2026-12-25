/* sim_common.c: what the AVR and the Cortex-M simulators share — text
 * files, the .sim script, the write hook's regions, the timeline and its
 * VCD, the report's common lines. The specification is docs/sim.md §7,
 * §9.1-§9.8 (and docs/sim_cm.md §9 for what the Cortex-M simulator adds). */

#include "sim_common.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

/* ---- numbers and text ------------------------------------------------------ */

uint64_t simc_muldiv(uint64_t a, uint64_t b, uint64_t c)
{
	uint64_t al = a & 0xFFFFFFFFu, ah = a >> 32, bl = b & 0xFFFFFFFFu, bh = b >> 32;
	uint64_t p0 = al * bl, p1 = al * bh, p2 = ah * bl, p3 = ah * bh;
	uint64_t mid = (p0 >> 32) + (p1 & 0xFFFFFFFFu) + (p2 & 0xFFFFFFFFu);
	uint64_t lo = (p0 & 0xFFFFFFFFu) | (mid << 32);
	uint64_t hi = p3 + (p1 >> 32) + (p2 >> 32) + (mid >> 32);
	if (hi == 0)
		return lo / c;
	/* 128 / 64 by shift and subtract */
	uint64_t q = 0, r = 0;
	for (int k = 127; k >= 0; k--) {
		int top = (int)(r >> 63);
		r = r << 1 | ((k >= 64 ? hi >> (k - 64) : lo >> k) & 1);
		q <<= 1;
		if (top || r >= c) {
			r -= c;
			q |= 1;
		}
	}
	return q;
}

span simc_span(const struct simc_line *l, uint32_t a, uint32_t b)
{
	return (span){l->file, a, b};
}

int simc_next_line(const struct source_file *f, uint32_t file, uint32_t *pos, struct simc_line *l)
{
	if (*pos >= f->len)
		return 0;
	uint32_t e = *pos;
	while (e < f->len && f->text[e] != '\n')
		e++;
	*l = (struct simc_line){f->text, file, *pos, e};
	*pos = e + 1;
	return 1;
}

int simc_token(struct simc_line *l, int hash, uint32_t *a, uint32_t *b)
{
	const char *t = l->text;
	while (l->pos < l->end && (t[l->pos] == ' ' || t[l->pos] == '\t' || t[l->pos] == '\r'))
		l->pos++;
	if (l->pos >= l->end || (hash && t[l->pos] == '#'))
		return 0;
	*a = l->pos;
	if (t[l->pos] == '"') {
		l->pos++;
		while (l->pos < l->end && t[l->pos] != '"') {
			if (t[l->pos] == '\\' && l->pos + 1 < l->end)
				l->pos++;
			l->pos++;
		}
		if (l->pos < l->end)
			l->pos++;
	} else {
		while (l->pos < l->end && t[l->pos] != ' ' && t[l->pos] != '\t' && t[l->pos] != '\r')
			l->pos++;
	}
	*b = l->pos;
	return 1;
}

int simc_tok_is(const struct simc_line *l, uint32_t a, uint32_t b, const char *w)
{
	size_t n = strlen(w);
	return b - a == n && memcmp(l->text + a, w, n) == 0;
}

int simc_parse_num(const char *t, uint32_t a, uint32_t b, uint64_t *out)
{
	uint64_t v = 0;
	int base = 10;
	if (b - a > 2 && t[a] == '0' && (t[a + 1] == 'x' || t[a + 1] == 'X')) {
		base = 16;
		a += 2;
	}
	if (a >= b)
		return -1;
	for (uint32_t k = a; k < b; k++) {
		int c = (unsigned char)t[k], dv;
		if (c >= '0' && c <= '9')
			dv = c - '0';
		else if (base == 16 && c >= 'a' && c <= 'f')
			dv = c - 'a' + 10;
		else if (base == 16 && c >= 'A' && c <= 'F')
			dv = c - 'A' + 10;
		else
			return -1;
		if (v > (UINT64_MAX - (uint64_t)dv) / (uint64_t)base)
			return -1;
		v = v * (uint64_t)base + (uint64_t)dv;
	}
	*out = v;
	return 0;
}

int simc_parse_time(uint64_t clock_hz, const char *t, uint32_t a, uint32_t b, uint64_t *out)
{
	static const struct { const char *u; uint64_t ps; } units[] = {
		{"ns", 1000ull}, {"us", 1000000ull}, {"ms", 1000000000ull}, {"s", 1000000000000ull},
		{"cycles", 0},
	};
	uint32_t p = a;
	while (p < b && t[p] >= '0' && t[p] <= '9')
		p++;
	if (p == a)
		return -1;
	uint64_t ip = 0, frac = 0, scale = 1;
	if (simc_parse_num(t, a, p, &ip) != 0)
		return -1;
	if (p < b && t[p] == '.') {
		uint32_t f = ++p;
		while (p < b && t[p] >= '0' && t[p] <= '9')
			p++;
		if (p == f || p - f > 12 || simc_parse_num(t, f, p, &frac) != 0)
			return -1;
		for (uint32_t k = f; k < p; k++)
			scale *= 10;
	}
	for (size_t u = 0; u < sizeof units / sizeof units[0]; u++) {
		if (b - p != strlen(units[u].u) || memcmp(t + p, units[u].u, b - p) != 0)
			continue;
		if (!units[u].ps) {
			if (scale != 1)
				return -1;
			*out = ip;
			return 0;
		}
		/* picoseconds, then cycles */
		uint64_t ps_hi = ip, ps_frac = simc_muldiv(frac, units[u].ps, scale);
		if (ps_hi > UINT64_MAX / units[u].ps)
			return -1;
		uint64_t ps = ps_hi * units[u].ps + ps_frac;
		*out = simc_muldiv(ps, clock_hz, 1000000000000ull);
		return 0;
	}
	return -1;
}

int simc_hexval(int c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
	     : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

int simc_unquote(arena *ar, const struct simc_line *l, uint32_t a, uint32_t b, uint8_t **out)
{
	const char *t = l->text;
	if (b - a < 2 || t[a] != '"' || t[b - 1] != '"')
		return -1;
	uint8_t *buf = arena_alloc(ar, b - a);
	int n = 0;
	for (uint32_t k = a + 1; k < b - 1; k++) {
		int c = (unsigned char)t[k];
		if (c == '\\') {
			if (++k >= b - 1)
				return -1;
			c = t[k];
			if (c == 'n')
				c = '\n';
			else if (c == 'r')
				c = '\r';
			else if (c == 't')
				c = '\t';
			else if (c == 'x') {
				if (k + 2 >= b || simc_hexval(t[k + 1]) < 0 || simc_hexval(t[k + 2]) < 0)
					return -1;
				c = simc_hexval(t[k + 1]) * 16 + simc_hexval(t[k + 2]);
				k += 2;
			} else if (c != '\\' && c != '"') {
				return -1;
			}
		}
		buf[n++] = (uint8_t)c;
	}
	*out = buf;
	return n;
}

void simc_fmt_time(uint64_t clock_hz, uint64_t cycles, char *buf, size_t n)
{
	uint64_t ns = simc_muldiv(cycles, UINT64_C(1000000000), clock_hz);
	if (ns >= UINT64_C(1000000000))
		snprintf(buf, n, "%" PRIu64 ".%03" PRIu64 " s", ns / UINT64_C(1000000000),
			 ns % UINT64_C(1000000000) / UINT64_C(1000000));
	else if (ns >= UINT64_C(1000000))
		snprintf(buf, n, "%" PRIu64 ".%03" PRIu64 " ms", ns / UINT64_C(1000000), ns % UINT64_C(1000000) / UINT64_C(1000));
	else
		snprintf(buf, n, "%" PRIu64 ".%03" PRIu64 " us", ns / UINT64_C(1000), ns % UINT64_C(1000));
}

void simc_put_string(FILE *out, const uint8_t *b, uint32_t n)
{
	fputc('"', out);
	for (uint32_t k = 0; k < n; k++) {
		int c = b[k];
		if (c == '\n')
			fputs("\\n", out);
		else if (c == '\r')
			fputs("\\r", out);
		else if (c == '\t')
			fputs("\\t", out);
		else if (c == '"' || c == '\\')
			fprintf(out, "\\%c", c);
		else if (c < 0x20 || c > 0x7E)
			fprintf(out, "\\x%02x", c);
		else
			fputc(c, out);
	}
	fputc('"', out);
}

/* ---- Intel HEX ----------------------------------------------------------------- */

int simc_read_hex(uint32_t file, int (*put)(void *ctx, uint32_t addr, uint8_t b, span sp), void *ctx)
{
	const struct source_file *f = diag_file(file);
	int before = diag_error_count(), eof = 0;
	uint32_t pos = 0, base = 0;
	struct simc_line l;
	while (!eof && simc_next_line(f, file, &pos, &l)) {
		uint32_t e = l.end;
		while (e > l.pos && (l.text[e - 1] == '\r' || l.text[e - 1] == ' '))
			e--;
		if (e == l.pos)
			continue;
		span sp = simc_span(&l, l.pos, e);
		if (l.text[l.pos] != ':' || (e - l.pos) % 2 != 1 || e - l.pos < 11) {
			error_at(sp, "not an Intel HEX record");
			continue;
		}
		uint8_t rec[262];
		uint32_t n = (e - l.pos - 1) / 2, sum = 0;
		int bad = n > sizeof rec;
		for (uint32_t k = 0; k < n && !bad; k++) {
			int h = simc_hexval(l.text[l.pos + 1 + 2 * k]), g = simc_hexval(l.text[l.pos + 2 + 2 * k]);
			if (h < 0 || g < 0)
				bad = 1;
			else
				rec[k] = (uint8_t)(h * 16 + g);
		}
		if (bad || rec[0] + 5u != n) {
			error_at(sp, "not an Intel HEX record");
			continue;
		}
		for (uint32_t k = 0; k < n; k++)
			sum += rec[k];
		if (sum & 0xFF) {
			error_at(sp, "bad checksum 0x%02x (the record's bytes must sum to 0)", rec[n - 1]);
			continue;
		}
		uint32_t addr = (uint32_t)(rec[1] << 8 | rec[2]), len = rec[0];
		switch (rec[3]) {
		case 0x00:
			for (uint32_t k = 0; k < len; k++)
				if (put(ctx, base + addr + k, rec[4 + k], sp) != 0)
					break;
			break;
		case 0x01:
			eof = 1;
			break;
		case 0x02:
			base = (uint32_t)(rec[4] << 8 | rec[5]) << 4;
			break;
		case 0x04:
			base = (uint32_t)(rec[4] << 8 | rec[5]) << 16;
			break;
		case 0x03: case 0x05:
			break;
		default:
			error_at(sp, "unknown Intel HEX record type 0x%02x", rec[3]);
			break;
		}
	}
	if (!eof && diag_error_count() == before)
		error_at((span){file, f->len, f->len}, "no end-of-file record");
	return diag_error_count() - before;
}

/* ---- the timeline ---------------------------------------------------------------- */

void simc_record(struct simc_timeline *tl, uint64_t t, int sig, int v)
{
	if (tl->full)
		return;
	if (tl->n == SIM_MAX_CHANGES) {
		tl->full = 1;
		if (!tl->keep)
			return;
		error_plain("the pin timeline is full (SIM_MAX_CHANGES = %d changes); later changes "
			    "are not recorded", SIM_MAX_CHANGES);
		tl->full = 1;
		return;
	}
	/* Changes are kept in time order (§7). One core records them in that
	 * order; two cores step instruction by instruction, the earliest
	 * first, so a change one makes at the end of a longer instruction can
	 * come before the other's at the end of a shorter one that started
	 * later (docs/sim_cm.md §3): it goes in its place, a few entries back
	 * at most. */
	uint32_t at = tl->n;
	while (at && tl->ch[at - 1].t > t && tl->n - at < 64)
		at--;
	if (at && tl->ch[at - 1].t > t) {
		fprintf(stderr, "gyr: internal error: pin change at %" PRIu64 " after %" PRIu64 "\n",
			t, tl->ch[at - 1].t);
		abort();
	}
	if (tl->n == tl->cap) {
		uint32_t cap = tl->cap ? 2 * tl->cap : 256;
		struct simc_change *n = arena_alloc(tl->a, cap * sizeof *n);
		if (tl->n)
			memcpy(n, tl->ch, tl->n * sizeof *n);
		tl->ch = n;
		tl->cap = cap;
	}
	memmove(&tl->ch[at + 1], &tl->ch[at], (tl->n - at) * sizeof *tl->ch);
	tl->ch[at] = (struct simc_change){t, (uint16_t)sig, (uint8_t)v};
	tl->n++;
}

uint64_t simc_toggles(const struct simc_timeline *tl, int sig, uint64_t *t, uint32_t max)
{
	uint64_t n = 0;
	int logic = 0;
	for (uint32_t k = 0; k < tl->n; k++) {
		if (tl->ch[k].sig != sig)
			continue;
		int l = tl->ch[k].v == SIMC_HIGH;
		if (l != logic) {
			if (n < max)
				t[n] = tl->ch[k].t;
			n++;
			logic = l;
		}
	}
	return n;
}

int simc_level_at(const struct simc_timeline *tl, int sig, uint64_t t, int dflt)
{
	int v = dflt;
	for (uint32_t k = 0; k < tl->n && tl->ch[k].t <= t; k++)
		if (tl->ch[k].sig == sig)
			v = tl->ch[k].v;
	return v;
}

#define VCD_MAX_SIGS 94     /* the identifiers '!' .. '~' */

void simc_write_vcd(FILE *out, const char *device, uint64_t clock_hz, const struct simc_vcd_sig *sigs,
		    int nsigs, const struct simc_timeline *tl, uint64_t now)
{
	static const char *const units[] = {"s", "ms", "us", "ns", "ps", "fs"};
	uint64_t fs = 1000000000000000ull, period = 0, unit = 1;
	int exact = fs % clock_hz == 0;
	if (nsigs > VCD_MAX_SIGS)
		nsigs = VCD_MAX_SIGS;
	if (exact)
		period = fs / clock_hz;
	/* the largest 10^k fs (k <= 15) dividing the period */
	if (exact)
		for (uint64_t u = fs; u >= 1; u /= 10)
			if (period % u == 0) {
				unit = u;
				break;
			}
	/* unit = m * 1000^e fs, m in {1, 10, 100} */
	int e = 0;
	uint64_t m = unit;
	while (m >= 1000) {
		m /= 1000;
		e++;
	}
	fprintf(out, "$version gyr sim $end\n");
	if (exact)
		fprintf(out, "$comment %s at %" PRIu64 " Hz; times are cycles x %" PRIu64 " $end\n",
			device, clock_hz, period / unit);
	else   /* a period that is no whole number of fs (150 MHz): fs, rounded down */
		fprintf(out, "$comment %s at %" PRIu64 " Hz; times are cycles x 10^15 / %" PRIu64
			" fs, rounded down $end\n", device, clock_hz, clock_hz);
	fprintf(out, "$timescale %" PRIu64 " %s $end\n", m, units[5 - e]);
	fprintf(out, "$scope module %s $end\n", device);
	for (int k = 0; k < nsigs; k++)
		fprintf(out, "$var wire 1 %c %s $end\n", '!' + k, sigs[k].name);
	fprintf(out, "$upscope $end\n$enddefinitions $end\n");
	static const char vch[3] = {'0', '1', 'z'};
	/* signal -> variable */
	int max_sig = 0;
	for (int k = 0; k < nsigs; k++)
		if (sigs[k].sig > max_sig)
			max_sig = sigs[k].sig;
	int idx[1024];
	int nidx = max_sig + 1 < 1024 ? max_sig + 1 : 1024;
	for (int g = 0; g < nidx; g++)
		idx[g] = -1;
	for (int k = 0; k < nsigs; k++)
		if (sigs[k].sig < nidx)
			idx[sigs[k].sig] = k;
	int init[VCD_MAX_SIGS], cur[VCD_MAX_SIGS];
	for (int k = 0; k < nsigs; k++)
		init[k] = sigs[k].init;
	uint32_t k0 = 0;
	while (k0 < tl->n && tl->ch[k0].t == 0) {
		int g = tl->ch[k0].sig < nidx ? idx[tl->ch[k0].sig] : -1;
		if (g >= 0)
			init[g] = tl->ch[k0].v;
		k0++;
	}
	fprintf(out, "#0\n$dumpvars\n");
	for (int k = 0; k < nsigs; k++)
		fprintf(out, "%c%c\n", vch[init[k]], '!' + k);
	fprintf(out, "$end\n");
	uint64_t last = 0;
	memcpy(cur, init, sizeof cur);
	for (uint32_t j = k0; j < tl->n; j++) {
		const struct simc_change *c = &tl->ch[j];
		int g = c->sig < nidx ? idx[c->sig] : -1;
		if (g < 0 || cur[g] == c->v)
			continue;
		cur[g] = c->v;
		uint64_t t = exact ? c->t * (period / unit) : simc_muldiv(c->t, fs, clock_hz);
		if (t != last) {
			fprintf(out, "#%" PRIu64 "\n", t);
			last = t;
		}
		fprintf(out, "%c%c\n", vch[c->v], '!' + g);
	}
	uint64_t tend = exact ? now * (period / unit) : simc_muldiv(now, fs, clock_hz);
	if (tend > last)
		fprintf(out, "#%" PRIu64 "\n", tend);
}

struct simc_ws2812;
static void ws_edge(const struct simc_script *sc, struct simc_ws2812 *w, uint64_t t, int level);
static void ws_finish(const struct simc_script *sc, struct simc_ws2812 *w, uint64_t now);
static struct simc_ws2812 *ws_add(struct simc_script *sc, int pin);
static void ws_report(const struct simc_script *sc, const struct simc_ws2812 *w, FILE *out);

/* ---- uart decoders (§9.7) ---------------------------------------------------------- */

static uint64_t uart_sample(const struct simc_script *sc, const struct simc_uart *u, unsigned i)
{
	return u->t0 + simc_muldiv(2 * (uint64_t)i + 1, sc->h->clock_hz, 2 * (uint64_t)u->baud);
}

/* Processes the decoder's samples before time t, at the level it holds. */
static void uart_advance(struct simc_script *sc, struct simc_uart *u, uint64_t t)
{
	while (u->busy) {
		uint64_t st = uart_sample(sc, u, u->nbit);
		if (st >= t)
			return;
		if (u->nbit == 0) {
			if (u->level) {
				u->busy = 0;  /* a glitch, not a start bit */
				return;
			}
		} else if (u->nbit <= 8) {
			u->shift = (uint8_t)(u->shift | (u->level << (u->nbit - 1)));
		} else {
			if (!u->level)
				u->framing++;
			if (u->n == SIM_MAX_UART_BYTES) {
				if (!u->full)
					error_plain("uart %s keeps at most SIM_MAX_UART_BYTES = %d bytes",
						    sc->h->pin_name(sc->h->ctx, u->pin), SIM_MAX_UART_BYTES);
				u->full = 1;
			} else {
				if (u->times)
					u->times[u->n] = u->t0;
				u->bytes[u->n++] = u->shift;
			}
			u->busy = 0;
			return;
		}
		u->nbit++;
	}
}

void simc_uart_pin(struct simc_script *sc, int pin, uint64_t t, int level)
{
	for (uint32_t k = 0; k < sc->nuart; k++) {
		struct simc_uart *u = &sc->uart[k];
		if (u->pin != pin)
			continue;
		uart_advance(sc, u, t);
		if (!u->busy && u->level && !level) {
			u->busy = 1;
			u->t0 = t;
			u->nbit = 0;
			u->shift = 0;
		}
		u->level = (uint8_t)level;
	}
	for (uint32_t k = 0; k < sc->nws; k++)
		if (sc->ws[k].pin == pin)
			ws_edge(sc, &sc->ws[k], t, level);
}

void simc_uart_finish(struct simc_script *sc, uint64_t now)
{
	for (uint32_t u = 0; u < sc->nuart; u++)
		uart_advance(sc, &sc->uart[u], now + 1);
	for (uint32_t k = 0; k < sc->nws; k++)
		ws_finish(sc, &sc->ws[k], now);
}

struct simc_uart *simc_add_uart(struct simc_script *sc, int pin, uint32_t baud, int quiet)
{
	struct simc_uart *u = &sc->uart[sc->nuart++];
	memset(u, 0, sizeof *u);
	u->pin = (uint8_t)pin;
	u->baud = baud;
	u->level = (uint8_t)sc->h->pin_logic(sc->h->ctx, pin);
	u->bytes = arena_alloc(sc->a, SIM_MAX_UART_BYTES);
	u->quiet = (uint8_t)quiet;
	return u;
}

int simc_log_uart(struct simc_script *sc, const char *pin, uint32_t baud)
{
	int p = -1;
	for (int k = 0; k < sc->h->npins; k++)
		if (!strcmp(sc->h->pin_name(sc->h->ctx, k), pin))
			p = k;
	if (p < 0 || !baud || baud > sc->h->clock_hz)
		return -1;
	uint32_t u = 0;
	while (u < sc->nuart && sc->uart[u].pin != p)
		u++;
	if (u == sc->nuart) {
		if (sc->nuart == SIM_MAX_UARTS)
			return -1;
		simc_add_uart(sc, p, baud, 1);
	}
	if (!sc->uart[u].times)
		sc->uart[u].times = arena_alloc(sc->a, SIM_MAX_UART_BYTES * sizeof *sc->uart[u].times);
	return (int)u;
}

int simc_frame_uart(struct simc_script *sc, char *pin, size_t cap, uint32_t *baud)
{
	if (!pin[0]) {
		if (sc->nuart != 1)
			return -1;
		const char *name = sc->h->pin_name(sc->h->ctx, sc->uart[0].pin);
		if (strlen(name) >= cap)
			return -1;
		strcpy(pin, name);
		*baud = sc->uart[0].baud;
	}
	int u = simc_log_uart(sc, pin, *baud);
	if (u >= 0)
		*baud = sc->uart[u].baud;
	return u;
}

uint32_t simc_uart_bytes(const struct simc_script *sc, int u, const uint8_t **bytes,
			 const uint64_t **times)
{
	if (u < 0 || (uint32_t)u >= sc->nuart)
		return 0;
	*bytes = sc->uart[u].bytes;
	*times = sc->uart[u].times;
	return sc->uart[u].n;
}

/* ---- WS2812 decoders (§9.10) --------------------------------------------------------- */

/* The datasheet's windows (Worldsemi's WS2812B: each time ±150 ns) and its
 * reset, in ns. */
enum {
	WS_T0H_LO = 250, WS_T0H_HI = 550, WS_T1H_LO = 650, WS_T1H_HI = 950,
	WS_T0L_LO = 700, WS_T0L_HI = 1000, WS_T1L_LO = 300, WS_T1L_HI = 600,
	WS_ONE = 600, WS_RESET = 50000,
};

/* cycles as ns, rounded to the nearest */
static uint64_t ws_ns(const struct simc_script *sc, uint64_t cycles)
{
	return (simc_muldiv(2 * cycles, 1000000000, sc->h->clock_hz) + 1) / 2;
}

static void ws_minmax(uint64_t *mm, uint64_t v)
{
	if (!mm[1] || v < mm[0])
		mm[0] = v;
	if (v > mm[1])
		mm[1] = v;
}

static void ws_bad(const struct simc_script *sc, struct simc_ws2812 *w, uint64_t t, const char *what,
		   uint64_t ns, const char *window)
{
	if (w->bad++)
		return;
	char at[32];
	simc_fmt_time(sc->h->clock_hz, t, at, sizeof at);
	snprintf(w->why, sizeof w->why, "at %s a %s of %" PRIu64 " ns (%s)", at, what, ns, window);
}

static void ws_end_frame(struct simc_ws2812 *w)
{
	uint32_t n = w->bits / 24, kept = n < SIM_WS2812_PIXELS ? n : SIM_WS2812_PIXELS;
	if (w->bits % 24)
		w->partial++;
	if (!w->frames || n < w->minpx)
		w->minpx = n;
	if (n > w->maxpx)
		w->maxpx = n;
	if (w->frames < SIM_WS2812_FRAMES) {
		memcpy(&w->px[(size_t)w->frames * SIM_WS2812_PIXELS], w->cur, kept * sizeof *w->cur);
		w->npx[w->frames] = (uint16_t)kept;
	}
	memcpy(w->last, w->cur, kept * sizeof *w->cur);
	w->nlast = (uint16_t)kept;
	w->frames++;
	w->bits = w->word = 0;
}

static void ws_edge(const struct simc_script *sc, struct simc_ws2812 *w, uint64_t t, int level)
{
	if (level == w->level)
		return;
	w->level = (uint8_t)level;
	if (level) {
		if (w->seen && w->bits) {
			uint64_t lo = ws_ns(sc, t - w->fall);
			uint64_t lo_min = w->lastbit ? WS_T1L_LO : WS_T0L_LO;
			uint64_t lo_max = w->lastbit ? WS_T1L_HI : WS_T0L_HI;
			if (lo >= WS_RESET) {
				ws_end_frame(w);
				if (!w->latch || lo < w->latch)
					w->latch = lo;
			} else if (lo < lo_min) {
				ws_bad(sc, w, w->fall, w->lastbit ? "low after a 1" : "low after a 0", lo,
				       w->lastbit ? "T1L 300 to 600 ns" : "T0L 700 to 1000 ns");
			} else if (lo > lo_max) {
				w->gaps++;
				if (lo > w->gap_max)
					w->gap_max = lo;
			} else {
				ws_minmax(w->per, ws_ns(sc, t - w->rise));
			}
		}
		w->rise = t;
		w->seen = 1;
	} else if (w->seen) {
		uint64_t h = ws_ns(sc, t - w->rise);
		int bit = h > WS_ONE;
		if (h >= WS_T0H_LO && h <= WS_T0H_HI)
			ws_minmax(w->h0, h);
		else if (h >= WS_T1H_LO && h <= WS_T1H_HI)
			ws_minmax(w->h1, h);
		else
			ws_bad(sc, w, w->rise, "high", h, "T0H 250 to 550 ns, T1H 650 to 950");
		w->lastbit = (uint8_t)bit;
		w->word = w->word << 1 | (uint32_t)bit;
		if (++w->bits % 24 == 0) {
			uint32_t k = w->bits / 24 - 1;
			if (k < SIM_WS2812_PIXELS)
				w->cur[k] = w->word & 0xFFFFFF;
			w->word = 0;
		}
		w->fall = t;
	}
}

static void ws_finish(const struct simc_script *sc, struct simc_ws2812 *w, uint64_t now)
{
	if (!w->bits)
		return;
	if (w->level || ws_ns(sc, now - w->fall) < WS_RESET)
		w->cut = 1;
	else
		ws_end_frame(w);
}

static struct simc_ws2812 *ws_add(struct simc_script *sc, int pin)
{
	struct simc_ws2812 *w = &sc->ws[sc->nws++];
	memset(w, 0, sizeof *w);
	w->pin = (uint8_t)pin;
	w->level = (uint8_t)sc->h->pin_logic(sc->h->ctx, pin);
	w->px = arena_alloc(sc->a, (size_t)SIM_WS2812_FRAMES * SIM_WS2812_PIXELS * sizeof *w->px);
	w->npx = arena_alloc(sc->a, SIM_WS2812_FRAMES * sizeof *w->npx);
	w->cur = arena_alloc(sc->a, SIM_WS2812_PIXELS * sizeof *w->cur);
	w->last = arena_alloc(sc->a, SIM_WS2812_PIXELS * sizeof *w->last);
	return w;
}

static void ws_put_pixels(FILE *out, const uint32_t *px, uint32_t n)
{
	for (uint32_t k = 0; k < n; k++)
		fprintf(out, " %02x%02x%02x", (unsigned)(px[k] >> 8 & 0xFF), (unsigned)(px[k] >> 16),
			(unsigned)(px[k] & 0xFF));
}

static void ws_report(const struct simc_script *sc, const struct simc_ws2812 *w, FILE *out)
{
	const char *pin = sc->h->pin_name(sc->h->ctx, w->pin);
	fprintf(out, "ws2812 %s: %" PRIu32 " frame%s", pin, w->frames, w->frames == 1 ? "" : "s");
	if (w->frames && w->minpx == w->maxpx)
		fprintf(out, " of %" PRIu32 " pixels", w->minpx);
	else if (w->frames)
		fprintf(out, " of %" PRIu32 " to %" PRIu32 " pixels", w->minpx, w->maxpx);
	if (w->partial)
		fprintf(out, " (%" PRIu32 " not of whole pixels)", w->partial);
	if (w->latch)
		fprintf(out, ", each latched by %" PRIu64 ".%" PRIu64 " us low at least", w->latch / 1000,
			w->latch % 1000 / 100);
	if (w->cut)
		fprintf(out, ", the last cut short by the end of the run");
	fprintf(out, "; highs ");
	if (w->h0[1])
		fprintf(out, "%" PRIu64 "..%" PRIu64 " ns (0)", w->h0[0], w->h0[1]);
	else
		fprintf(out, "- (0)");
	if (w->h1[1])
		fprintf(out, " and %" PRIu64 "..%" PRIu64 " ns (1)", w->h1[0], w->h1[1]);
	else
		fprintf(out, " and - (1)");
	if (w->per[1])
		fprintf(out, ", bits %" PRIu64 "..%" PRIu64 " ns", w->per[0], w->per[1]);
	if (w->gaps)
		fprintf(out, "; %" PRIu32 " low%s past the data window inside a frame, the longest "
			"%" PRIu64 ".%" PRIu64 " us", w->gaps, w->gaps == 1 ? "" : "s", w->gap_max / 1000,
			w->gap_max % 1000 / 100);
	if (w->bad)
		fprintf(out, "; %" PRIu32 " outside the datasheet's windows, the first %s\n", w->bad,
			w->why);
	else
		fprintf(out, "; all within the datasheet's windows\n");
	if (w->frames) {
		fprintf(out, "ws2812 %s frame 0:", pin);
		ws_put_pixels(out, w->px, w->npx[0]);
		fputc('\n', out);
	}
	if (w->frames > 1) {
		fprintf(out, "ws2812 %s frame %" PRIu32 ":", pin, w->frames - 1);
		ws_put_pixels(out, w->last, w->nlast);
		fputc('\n', out);
	}
}

/* ---- scripts (§9.1) ----------------------------------------------------------------- */

void simc_script_init(struct simc_script *sc, arena *a, const struct simc_host *h)
{
	memset(sc, 0, sizeof *sc);
	sc->a = a;
	sc->h = h;
	sc->tl.a = a;
}

static int pin_of(const struct simc_script *sc, const struct simc_line *l, uint32_t a, uint32_t b)
{
	for (int p = 0; p < sc->h->npins; p++) {
		const char *n = sc->h->pin_name(sc->h->ctx, p);
		if (n[0] && simc_tok_is(l, a, b, n))
			return p;
	}
	return -1;
}

static int level_of(const struct simc_line *l, uint32_t a, uint32_t b)
{
	return simc_tok_is(l, a, b, "low") ? SIMC_LOW : simc_tok_is(l, a, b, "high") ? SIMC_HIGH
	     : simc_tok_is(l, a, b, "z") ? SIMC_Z : -1;
}

static int mem_ok(const struct simc_script *sc, uint64_t addr)
{
	if (sc->h->mem_ok)
		return addr <= 0xFFFFFFFFu && sc->h->mem_ok(sc->h->ctx, (uint32_t)addr);
	return addr <= sc->h->mem_top;
}

struct simc_expect *simc_new_expect(struct simc_script *sc, span sp, int kind)
{
	if (sc->nex == SIM_MAX_EXPECTS) {
		error_at(sp, "too many expectations (SIM_MAX_EXPECTS = %d)", SIM_MAX_EXPECTS);
		return NULL;
	}
	if (!sc->ex)
		sc->ex = arena_alloc(sc->a, SIM_MAX_EXPECTS * sizeof *sc->ex);
	struct simc_expect *x = &sc->ex[sc->nex++];
	memset(x, 0, sizeof *x);
	x->sp = sp;
	x->kind = (uint8_t)kind;
	return x;
}

static void err_expect_mem(const struct simc_script *sc, span stmt)
{
	if (sc->h->mem_rule)
		error_at(stmt, "expect mem ADDR VALUE...: ADDR %s", sc->h->mem_rule);
	else
		error_at(stmt, "expect mem ADDR VALUE...: ADDR a data address up to 0x%04" PRIx32,
			 sc->h->mem_top);
}

/* expect ws2812 PIN frames N | frame K "RRGGBB ..." | timing (§9.10) */
static int parse_expect_ws2812(struct simc_script *sc, struct simc_line *l, span stmt)
{
	static const char *const form = "expect ws2812 PIN frames N, frame K \"RRGGBB ...\" or timing";
	const char *t = l->text;
	uint32_t c, e;
	uint64_t v = 0;
	int p;
	if (!simc_token(l, 1, &c, &e) || (p = pin_of(sc, l, c, e)) < 0) {
		error_at(stmt, "%s", form);
		return -1;
	}
	uint32_t k = 0;
	while (k < sc->nws && sc->ws[k].pin != p)
		k++;
	if (k == sc->nws) {
		error_at(simc_span(l, c, e), "no ws2812 decoder is declared on %.*s", (int)(e - c), t + c);
		return -1;
	}
	int what = !simc_token(l, 1, &c, &e) ? -1 : simc_tok_is(l, c, e, "frames") ? 0
		 : simc_tok_is(l, c, e, "frame") ? 1 : simc_tok_is(l, c, e, "timing") ? 2 : -1;
	if (what < 0) {
		error_at(stmt, "%s", form);
		return -1;
	}
	if (what < 2 && (!simc_token(l, 1, &c, &e) || simc_parse_num(t, c, e, &v) != 0)) {
		error_at(stmt, "%s", form);
		return -1;
	}
	if (what == 1 && v >= SIM_WS2812_FRAMES) {
		error_at(simc_span(l, c, e), "a ws2812 decoder keeps the pixels of its first "
			 "SIM_WS2812_FRAMES = %d frames", SIM_WS2812_FRAMES);
		return -1;
	}
	struct simc_expect *x = simc_new_expect(sc, stmt, SIMC_X_WS2812);
	if (!x)
		return -1;
	x->pin = (uint8_t)p;
	x->level = (uint8_t)what;
	x->n = v;
	if (what != 1)
		return 0;
	if (!simc_token(l, 1, &c, &e) || t[c] != '"' || e - c < 2 || t[e - 1] != '"') {
		error_at(stmt, "%s", form);
		return -1;
	}
	x->bytes = arena_alloc(sc->a, e - c);
	for (uint32_t i = c + 1; i < e - 1;) {
		if (t[i] == ' ') {
			i++;
			continue;
		}
		uint32_t j = i;
		while (j < e - 1 && t[j] != ' ')
			j++;
		int ok = j - i == 6;
		for (uint32_t q = i; ok && q < j; q++)
			ok = simc_hexval(t[q]) >= 0;
		if (!ok) {
			error_at(simc_span(l, i, j), "not a pixel: '%.*s' (six hex digits, RRGGBB)",
				 (int)(j - i), t + i);
			return -1;
		}
		for (uint32_t q = 0; q < 3; q++)
			x->bytes[x->nbytes++] = (uint8_t)(simc_hexval(t[i + 2 * q]) << 4 |
							  simc_hexval(t[i + 2 * q + 1]));
		i = j;
	}
	return 0;
}

/* Parses the rest of an `expect` line. Returns 0 or -1 (error reported). */
static int parse_expect(struct simc_script *sc, struct simc_line *l, span stmt)
{
	uint32_t a, b;
	uint64_t v;
	const char *t = l->text;
	uint64_t clock = sc->h->clock_hz;
	if (!simc_token(l, 1, &a, &b)) {
		error_at(stmt, "expect what? (%s)", sc->h->expects);
		return -1;
	}
	struct simc_expect *x;
	int p = pin_of(sc, l, a, b);
	if (p >= 0) {
		uint32_t pa = a, pb = b;
		if (!simc_token(l, 1, &a, &b)) {
			error_at(simc_span(l, pa, pb), "expect %.*s: toggles, high, low or z", (int)(pb - pa),
				 t + pa);
			return -1;
		}
		if (simc_tok_is(l, a, b, "toggles")) {
			uint32_t c, e;
			if (!simc_token(l, 1, &c, &e)) {
				error_at(simc_span(l, a, b), "toggles: a count or 'at' and times");
				return -1;
			}
			if (simc_tok_is(l, c, e, "at")) {
				if (!(x = simc_new_expect(sc, stmt, SIMC_X_TOGGLES_AT)))
					return -1;
				sc->tl.keep = 1;
				x->pin = (uint8_t)p;
				x->times = arena_alloc(sc->a, (l->end - l->pos + 1) * sizeof *x->times);
				while (simc_token(l, 1, &c, &e)) {
					if (simc_parse_time(clock, t, c, e, &x->times[x->ntimes]) != 0) {
						error_at(simc_span(l, c, e), "not a time: '%.*s'", (int)(e - c), t + c);
						return -1;
					}
					x->ntimes++;
				}
				if (!x->ntimes) {
					error_at(simc_span(l, a, b), "toggles at: at least one time");
					return -1;
				}
				return 0;
			}
			if (simc_parse_num(t, c, e, &v) != 0) {
				error_at(simc_span(l, c, e), "not a count: '%.*s'", (int)(e - c), t + c);
				return -1;
			}
			if (!(x = simc_new_expect(sc, stmt, SIMC_X_TOGGLES)))
				return -1;
			sc->tl.keep = 1;
			x->pin = (uint8_t)p;
			x->n = v;
		} else {
			int lv = level_of(l, a, b);
			uint32_t c, e;
			if (lv < 0) {
				error_at(simc_span(l, a, b), "expect a pin to toggle or to be high, low or z");
				return -1;
			}
			if (!simc_token(l, 1, &c, &e) || !simc_tok_is(l, c, e, "at") ||
			    !simc_token(l, 1, &c, &e) || simc_parse_time(clock, t, c, e, &v) != 0) {
				error_at(stmt, "expect %.*s %.*s at TIME", (int)(pb - pa), t + pa,
					 (int)(b - a), t + a);
				return -1;
			}
			if (!(x = simc_new_expect(sc, stmt, SIMC_X_LEVEL)))
				return -1;
			sc->tl.keep = 1;
			x->pin = (uint8_t)p;
			x->level = (uint8_t)lv;
			x->n = v;
		}
	} else if (simc_tok_is(l, a, b, "uart")) {
		uint32_t c, e;
		if (!simc_token(l, 1, &c, &e) || (p = pin_of(sc, l, c, e)) < 0) {
			error_at(stmt, "expect uart PIN \"TEXT\"");
			return -1;
		}
		uint32_t u = 0;
		while (u < sc->nuart && sc->uart[u].pin != p)
			u++;
		if (u == sc->nuart) {
			error_at(simc_span(l, c, e), "no uart is declared on %.*s", (int)(e - c), t + c);
			return -1;
		}
		uint8_t *bytes;
		int n;
		if (!simc_token(l, 1, &c, &e) || (n = simc_unquote(sc->a, l, c, e, &bytes)) < 0) {
			error_at(stmt, "expect uart PIN \"TEXT\": a quoted string (escapes \\n \\r \\t "
				 "\\\\ \\\" \\xNN)");
			return -1;
		}
		if (!(x = simc_new_expect(sc, stmt, SIMC_X_UART)))
			return -1;
		x->pin = (uint8_t)p;
		x->bytes = bytes;
		x->nbytes = (uint32_t)n;
	} else if (simc_tok_is(l, a, b, "ws2812")) {
		return parse_expect_ws2812(sc, l, stmt);
	} else if (simc_tok_is(l, a, b, "mem")) {
		uint32_t c, e;
		if (!simc_token(l, 1, &c, &e) || simc_parse_num(t, c, e, &v) != 0 || !mem_ok(sc, v)) {
			err_expect_mem(sc, stmt);
			return -1;
		}
		if (!(x = simc_new_expect(sc, stmt, SIMC_X_MEM)))
			return -1;
		x->addr = (uint32_t)v;
		x->bytes = arena_alloc(sc->a, l->end - l->pos + 1);
		while (simc_token(l, 1, &c, &e)) {
			if (simc_parse_num(t, c, e, &v) != 0 || v > 255 ||
			    !mem_ok(sc, (uint64_t)x->addr + x->nbytes)) {
				error_at(simc_span(l, c, e), "not a byte at a data address: '%.*s'",
					 (int)(e - c), t + c);
				return -1;
			}
			x->bytes[x->nbytes++] = (uint8_t)v;
		}
		if (!x->nbytes) {
			error_at(stmt, "expect mem ADDR VALUE...: at least one value");
			return -1;
		}
	} else if (simc_tok_is(l, a, b, "cycles") || simc_tok_is(l, a, b, "resets")) {
		int cyc = simc_tok_is(l, a, b, "cycles");
		uint32_t c, e;
		if (!simc_token(l, 1, &c, &e) || simc_parse_num(t, c, e, &v) != 0) {
			error_at(stmt, "expect %s N", cyc ? "cycles" : "resets");
			return -1;
		}
		if (!(x = simc_new_expect(sc, stmt, cyc ? SIMC_X_CYCLES : SIMC_X_RESETS)))
			return -1;
		x->n = v;
	} else if (simc_tok_is(l, a, b, "stop")) {
		static const char *const why[] = {"until", "break", "error", "sleep", "bootsel", "radio"};
		uint32_t c, e;
		int w = -1;
		if (simc_token(l, 1, &c, &e))
			for (int k = 0; k < 6; k++)
				if (simc_tok_is(l, c, e, why[k]))
					w = k;
		if (w < 0) {
			error_at(stmt, "expect stop break, until, sleep, error, bootsel or radio");
			return -1;
		}
		if (!(x = simc_new_expect(sc, stmt, SIMC_X_STOP)))
			return -1;
		x->n = (uint64_t)w;
	} else {
		int r = sc->h->expect_ext ? sc->h->expect_ext(sc->h->ctx, sc, l, a, b, stmt) : 0;
		if (r < 0)
			return -1;
		if (r == 0) {
			error_at(simc_span(l, a, b), "expect what? '%.*s' is not %s", (int)(b - a), t + a,
				 sc->h->expects);
			return -1;
		}
	}
	if (simc_token(l, 1, &a, &b)) {
		error_at(simc_span(l, a, b), "unexpected '%.*s' at the end of the expectation",
			 (int)(b - a), t + a);
		return -1;
	}
	return 0;
}

static int ev_cmp(const void *pa, const void *pb)
{
	const struct simc_ev *a = pa, *b = pb;
	if (a->t != b->t)
		return a->t < b->t ? -1 : 1;
	return a->order < b->order ? -1 : a->order > b->order;
}

static int add_event(struct simc_script *sc, span stmt, const struct simc_ev *e)
{
	if (sc->nev == SIM_MAX_EVENTS) {
		error_at(stmt, "too many 'at' statements (SIM_MAX_EVENTS = %d)", SIM_MAX_EVENTS);
		return -1;
	}
	sc->ev[sc->nev++] = *e;
	return 0;
}

static void err_at_mem(const struct simc_script *sc, span stmt)
{
	if (sc->h->mem_rule)
		error_at(stmt, "at TIME: mem ADDR VALUE... (ADDR %s)", sc->h->mem_rule);
	else
		error_at(stmt, "at TIME: mem ADDR VALUE... (ADDR up to RAMEND 0x%04x)",
			 (unsigned)sc->h->mem_top);
}

int simc_load_script(struct simc_script *sc, uint32_t file)
{
	const struct source_file *f = diag_file(file);
	int before = diag_error_count();
	uint32_t pos = 0;
	struct simc_line l;
	const struct simc_host *h = sc->h;
	if (!sc->ev)
		sc->ev = arena_alloc(sc->a, SIM_MAX_EVENTS * sizeof *sc->ev);
	while (simc_next_line(f, file, &pos, &l)) {
		uint32_t a, b, c, e;
		uint64_t v;
		const char *t = l.text;
		if (!simc_token(&l, 1, &a, &b))
			continue;
		struct simc_line rest = l;
		uint32_t lend = b;
		while (simc_token(&rest, 1, &c, &e))
			lend = e;
		span stmt = simc_span(&l, a, lend);  /* the statement without its comment */
		if (simc_tok_is(&l, a, b, "until")) {
			if (!simc_token(&l, 1, &c, &e) || simc_parse_time(h->clock_hz, t, c, e, &v) != 0) {
				error_at(stmt, "until TIME (a number and ns, us, ms, s or cycles)");
				continue;
			}
			if (!sc->until_set)
				sc->until = v;
		} else if (simc_tok_is(&l, a, b, "at")) {
			if (!simc_token(&l, 1, &c, &e) || e - c < 2 || t[e - 1] != ':' ||
			    simc_parse_time(h->clock_hz, t, c, e - 1, &v) != 0) {
				error_at(stmt, "at TIME: PIN high|low|z (the time ends with ':')");
				continue;
			}
			int p, lv;
			rest = l;
			if (simc_token(&rest, 1, &c, &e) && simc_tok_is(&rest, c, e, "mem")) {
				/* at TIME: mem ADDR VALUE...: bytes into memory */
				struct simc_ev m;
				memset(&m, 0, sizeof m);
				m.t = v, m.order = sc->nev, m.sp = stmt, m.kind = SIMC_EV_MEM;
				l = rest;
				uint64_t ad, x;
				if (!simc_token(&l, 1, &c, &e) || simc_parse_num(t, c, e, &ad) != 0 ||
				    !mem_ok(sc, ad)) {
					err_at_mem(sc, stmt);
					continue;
				}
				int bad = 0;
				while (simc_token(&l, 1, &c, &e)) {
					if (simc_parse_num(t, c, e, &x) != 0 || x > 255 || m.n == 16 ||
					    !mem_ok(sc, ad + m.n)) {
						bad = 1;
						break;
					}
					m.val[m.n++] = (uint8_t)x;
				}
				if (bad || !m.n) {
					error_at(stmt, "at TIME: mem ADDR VALUE... (1 to 16 bytes, each up to "
						 "255, within the data space)");
					continue;
				}
				m.addr = (uint32_t)ad;
				add_event(sc, stmt, &m);
				continue;
			}
			rest = l;
			if (simc_token(&rest, 1, &c, &e) && simc_tok_is(&rest, c, e, "uart")) {
				/* at TIME: uart PIN BAUD "TEXT": the bytes as 8N1 frames on PIN,
				 * the first start bit at TIME, each bit clock / BAUD cycles */
				int up;
				uint64_t baud;
				uint8_t *bytes = NULL;
				int nb = -1;
				l = rest;
				if (simc_token(&l, 1, &c, &e) && (up = pin_of(sc, &l, c, e)) >= 0 &&
				    simc_token(&l, 1, &c, &e) && simc_parse_num(t, c, e, &baud) == 0 && baud &&
				    baud <= h->clock_hz && simc_token(&l, 1, &c, &e))
					nb = simc_unquote(sc->a, &l, c, e, &bytes);
				if (nb <= 0) {
					error_at(stmt, "at TIME: uart PIN BAUD \"TEXT\" (8N1 frames on PIN, a baud "
						 "rate up to the clock, one byte or more)");
					continue;
				}
				int level = SIMC_HIGH, bad = 0;
				for (int k = 0; k < nb && !bad; k++)
					for (int j = 0; j < 10 && !bad; j++) {
						int bit = j == 0 ? SIMC_LOW : j == 9 ? SIMC_HIGH
							: (bytes[k] >> (j - 1)) & 1 ? SIMC_HIGH : SIMC_LOW;
						if (bit == level)
							continue;
						level = bit;
						struct simc_ev m;
						memset(&m, 0, sizeof m);
						m.t = v + simc_muldiv((uint64_t)(10 * k + j), h->clock_hz, baud);
						m.order = sc->nev, m.sp = stmt, m.kind = SIMC_EV_PIN;
						m.pin = (uint8_t)up, m.level = (uint8_t)bit;
						bad = add_event(sc, stmt, &m) != 0;
					}
				continue;
			}
			rest = l;
			if (h->at_ext && simc_token(&rest, 1, &c, &e)) {
				struct simc_ev m;
				memset(&m, 0, sizeof m);
				m.t = v, m.order = sc->nev, m.sp = stmt, m.kind = SIMC_EV_EXT;
				struct simc_line l2 = rest;
				int r = h->at_ext(h->ctx, sc, &l2, c, e, stmt, &m);
				if (r < 0)
					continue;
				if (r > 0) {
					add_event(sc, stmt, &m);
					continue;
				}
			}
			if (!simc_token(&l, 1, &c, &e) || (p = pin_of(sc, &l, c, e)) < 0) {
				error_at(stmt, "at TIME: PIN high|low|z, with PIN a pin of the %s", h->name);
				continue;
			}
			if (!simc_token(&l, 1, &c, &e) || (lv = level_of(&l, c, e)) < 0) {
				error_at(stmt, "at TIME: PIN high|low|z");
				continue;
			}
			struct simc_ev m;
			memset(&m, 0, sizeof m);
			m.t = v, m.order = sc->nev, m.sp = stmt, m.kind = SIMC_EV_PIN;
			m.pin = (uint8_t)p, m.level = (uint8_t)lv;
			if (add_event(sc, stmt, &m) != 0)
				continue;
		} else if (simc_tok_is(&l, a, b, "uart")) {
			int p;
			if (!simc_token(&l, 1, &c, &e) || (p = pin_of(sc, &l, c, e)) < 0 ||
			    !simc_token(&l, 1, &c, &e) || simc_parse_num(t, c, e, &v) != 0 || v == 0 ||
			    v > h->clock_hz) {
				error_at(stmt, "uart PIN BAUD (a baud rate up to the clock)");
				continue;
			}
			if (sc->nuart == SIM_MAX_UARTS) {
				error_at(stmt, "too many uart decoders (SIM_MAX_UARTS = %d)", SIM_MAX_UARTS);
				continue;
			}
			int dup = 0;
			for (uint32_t u = 0; u < sc->nuart; u++)
				dup |= sc->uart[u].pin == p;
			if (dup) {
				error_at(stmt, "a uart is already declared on %s", h->pin_name(h->ctx, p));
				continue;
			}
			simc_add_uart(sc, p, (uint32_t)v, 0);
		} else if (simc_tok_is(&l, a, b, "ws2812")) {
			int p;
			if (!simc_token(&l, 1, &c, &e) || (p = pin_of(sc, &l, c, e)) < 0) {
				error_at(stmt, "ws2812 PIN (a pin of the %s)", h->name);
				continue;
			}
			if (sc->nws == SIM_MAX_WS2812) {
				error_at(stmt, "too many ws2812 decoders (SIM_MAX_WS2812 = %d)", SIM_MAX_WS2812);
				continue;
			}
			int dup = 0;
			for (uint32_t k = 0; k < sc->nws; k++)
				dup |= sc->ws[k].pin == p;
			if (dup) {
				error_at(stmt, "a ws2812 decoder is already declared on %s", h->pin_name(h->ctx, p));
				continue;
			}
			ws_add(sc, p);
		} else if (simc_tok_is(&l, a, b, "print")) {
			uint64_t n = 1;
			int ok = simc_token(&l, 1, &c, &e) && simc_tok_is(&l, c, e, "mem") &&
				 simc_token(&l, 1, &c, &e) && simc_parse_num(t, c, e, &v) == 0 && mem_ok(sc, v);
			if (ok && simc_token(&l, 1, &c, &e)) {
				ok = simc_parse_num(t, c, e, &n) == 0 && n != 0 && n <= 256;
				if (ok && h->mem_ok)
					ok = mem_ok(sc, v + n - 1);
				else if (ok)
					ok = v + n <= (uint64_t)h->mem_top + 1;
			}
			if (!ok) {
				if (h->mem_rule)
					error_at(stmt, "print mem ADDR [COUNT] (ADDR %s, at most 256 bytes)",
						 h->mem_rule);
				else
					error_at(stmt, "print mem ADDR [COUNT] (data addresses up to 0x%04" PRIx32
						 ", at most 256 bytes)", h->mem_top);
				continue;
			}
			if (sc->nprint == SIM_MAX_PRINTS) {
				error_at(stmt, "too many print statements (SIM_MAX_PRINTS = %d)",
					 SIM_MAX_PRINTS);
				continue;
			}
			sc->print[sc->nprint].addr = (uint32_t)v;
			sc->print[sc->nprint].count = (uint16_t)n;
			sc->nprint++;
		} else if (simc_tok_is(&l, a, b, "expect")) {
			if (parse_expect(sc, &l, stmt) != 0)
				continue;
		} else {
			int r = h->statement ? h->statement(h->ctx, sc, &l, a, b, stmt) : 0;
			if (r < 0)
				continue;
			if (r == 0) {
				error_at(simc_span(&l, a, b), "unknown statement '%.*s' (%s)", (int)(b - a), t + a,
					 h->statements);
				continue;
			}
		}
		if (simc_token(&l, 1, &c, &e))
			error_at(simc_span(&l, c, e), "unexpected '%.*s' at the end of the statement",
				 (int)(e - c), t + c);
	}
	qsort(sc->ev, sc->nev, sizeof *sc->ev, ev_cmp);
	return diag_error_count() - before;
}

/* ---- after the run ---------------------------------------------------------------- */

static const char *const level_names[3] = {"low", "high", "z"};
static const char *const stop_names[] = {"until", "break", "error", "sleep", "bootsel", "radio"};

/* An `expect ws2812` after the run (§9.10). */
static void ws_check(const struct simc_script *sc, const struct simc_expect *x, const char *pin)
{
	const struct simc_ws2812 *w = sc->ws;
	while (w->pin != x->pin)
		w++;
	if (x->level == 0) {
		if (w->frames != x->n)
			error_at(x->sp, "expectation failed: ws2812 %s decoded %" PRIu32 " frames", pin,
				 w->frames);
		return;
	}
	if (x->level == 2) {
		if (!w->frames)
			error_at(x->sp, "expectation failed: ws2812 %s decoded no frame", pin);
		else if (w->bad)
			error_at(x->sp, "expectation failed: ws2812 %s: %" PRIu32 " outside the datasheet's "
				 "windows, the first %s", pin, w->bad, w->why);
		else if (w->partial)
			error_at(x->sp, "expectation failed: ws2812 %s: %" PRIu32 " frames not of whole "
				 "pixels", pin, w->partial);
		return;
	}
	if (x->n >= w->frames) {
		error_at(x->sp, "expectation failed: ws2812 %s decoded %" PRIu32 " frames, so no frame "
			 "%" PRIu64, pin, w->frames, x->n);
		return;
	}
	const uint32_t *px = &w->px[(size_t)x->n * SIM_WS2812_PIXELS];
	uint32_t n = w->npx[x->n], want = x->nbytes / 3;
	for (uint32_t k = 0; k < n || k < want; k++) {
		uint32_t got = k < n ? (px[k] >> 8 & 0xFF) << 16 | (px[k] >> 16) << 8 | (px[k] & 0xFF) : 0;
		uint32_t exp = k < want ? (uint32_t)x->bytes[3 * k] << 16 |
			(uint32_t)x->bytes[3 * k + 1] << 8 | x->bytes[3 * k + 2] : 0;
		if (k >= n || k >= want || got != exp) {
			if (k >= n || k >= want)
				error_at(x->sp, "expectation failed: ws2812 %s frame %" PRIu64 " has %" PRIu32
					 " pixels", pin, x->n, n);
			else
				error_at(x->sp, "expectation failed: ws2812 %s frame %" PRIu64 " pixel %" PRIu32
					 " is %06" PRIx32, pin, x->n, k, got);
			return;
		}
	}
}

int simc_check(struct simc_script *sc, uint64_t cycles, uint64_t resets, int stop)
{
	int failed = 0;
	const struct simc_host *h = sc->h;
	for (uint32_t k = 0; k < sc->nex; k++) {
		const struct simc_expect *x = &sc->ex[k];
		const char *pin = x->pin < h->npins ? h->pin_name(h->ctx, x->pin) : "";
		int before = diag_error_count();
		switch (x->kind) {
		case SIMC_X_TOGGLES: {
			uint64_t n = simc_toggles(&sc->tl, x->pin, NULL, 0);
			if (n != x->n)
				error_at(x->sp, "expectation failed: %s toggled %" PRIu64 " times", pin, n);
			break;
		}
		case SIMC_X_TOGGLES_AT: {
			uint64_t got[16];
			uint64_t n = simc_toggles(&sc->tl, x->pin, got, 16);
			int ok = n == x->ntimes;
			for (uint32_t j = 0; ok && j < x->ntimes; j++)
				ok = j >= 16 || got[j] == x->times[j];
			if (!ok) {
				char list[256];
				size_t m = 0;
				list[0] = '\0';
				for (uint64_t j = 0; j < n && j < 16 && m < sizeof list; j++)
					m += (size_t)snprintf(list + m, sizeof list - m, " %" PRIu64, got[j]);
				error_at(x->sp, "expectation failed: %s toggled %" PRIu64 " times, at cycles%s%s",
					 pin, n, n ? list : " (none)", n > 16 ? " ..." : "");
			}
			break;
		}
		case SIMC_X_LEVEL: {
			int v = simc_level_at(&sc->tl, x->pin, x->n, SIMC_Z);
			if (v != x->level)
				error_at(x->sp, "expectation failed: %s is %s at cycle %" PRIu64, pin,
					 level_names[v], x->n);
			break;
		}
		case SIMC_X_UART: {
			const struct simc_uart *u = sc->uart;
			while (u->pin != x->pin)
				u++;
			if (u->n != x->nbytes || memcmp(u->bytes, x->bytes, u->n) != 0)
				error_at(x->sp, "expectation failed: uart %s decoded %" PRIu32 " bytes", pin,
					 u->n);
			break;
		}
		case SIMC_X_MEM:
			for (uint32_t j = 0; j < x->nbytes; j++) {
				uint8_t got = h->peek(h->ctx, x->addr + j);
				if (got != x->bytes[j]) {
					error_at(x->sp, "expectation failed: mem 0x%04x is 0x%02x",
						 (unsigned)(x->addr + j), got);
					break;
				}
			}
			break;
		case SIMC_X_CYCLES:
			if (cycles != x->n)
				error_at(x->sp, "expectation failed: %" PRIu64 " cycles executed", cycles);
			break;
		case SIMC_X_RESETS:
			if (resets != x->n)
				error_at(x->sp, "expectation failed: %" PRIu64 " resets", resets);
			break;
		case SIMC_X_EXT:
			h->check_ext(h->ctx, x);
			break;
		case SIMC_X_WS2812:
			ws_check(sc, x, pin);
			break;
		default: /* SIMC_X_STOP */
			if ((uint64_t)stop != x->n)
				error_at(x->sp, "expectation failed: the run stopped by %s", stop_names[stop]);
			break;
		}
		failed += diag_error_count() != before;
	}
	sc->failed = failed;
	return failed;
}

void simc_report_uarts(const struct simc_script *sc, FILE *out)
{
	for (uint32_t u = 0; u < sc->nuart; u++) {
		const struct simc_uart *d = &sc->uart[u];
		if (d->quiet)
			continue;
		fprintf(out, "uart %-4s ", sc->h->pin_name(sc->h->ctx, d->pin));
		simc_put_string(out, d->bytes, d->n);
		fprintf(out, " (%" PRIu32 " byte%s at %" PRIu32 " baud", d->n, d->n == 1 ? "" : "s",
			d->baud);
		if (d->framing)
			fprintf(out, ", %" PRIu32 " framing error%s", d->framing,
				d->framing == 1 ? "" : "s");
		fprintf(out, ")\n");
	}
	for (uint32_t k = 0; k < sc->nws; k++)
		ws_report(sc, &sc->ws[k], out);
}

void simc_report_mems(const struct simc_script *sc, FILE *out)
{
	for (uint32_t k = 0; k < sc->nprint; k++) {
		fprintf(out, "mem       0x%04" PRIx32 ":", sc->print[k].addr);
		for (unsigned j = 0; j < sc->print[k].count; j++)
			fprintf(out, " %02x", sc->h->peek(sc->h->ctx, sc->print[k].addr + j));
		fputc('\n', out);
	}
}

void simc_report_expect(const struct simc_script *sc, FILE *out)
{
	if (sc->nex && !sc->failed)
		fprintf(out, "expect    %" PRIu32 " met\n", sc->nex);
	else if (sc->nex)
		fprintf(out, "expect    %" PRIu32 " met, %d failed\n", sc->nex - (uint32_t)sc->failed,
			sc->failed);
}

/* ---- regions (§9.3) ------------------------------------------------------------------ */

int simc_load_regions(struct simc_script *sc, uint32_t file, uint32_t code_end, uint32_t data_end)
{
	const struct source_file *f = diag_file(file);
	int before = diag_error_count(), version = 0;
	uint32_t pos = 0;
	struct simc_line l;
	if (!sc->regions)
		sc->regions = arena_alloc(sc->a, SIM_MAX_REGIONS * sizeof *sc->regions);
	while (simc_next_line(f, file, &pos, &l)) {
		uint32_t a, b, c, e;
		uint64_t v[4];
		const char *t = l.text;
		if (!simc_token(&l, 1, &a, &b))
			continue;
		uint32_t lend = l.end;
		while (lend > a && (t[lend - 1] == '\r' || t[lend - 1] == ' '))
			lend--;
		span stmt = simc_span(&l, a, lend);
		if (simc_tok_is(&l, a, b, "version")) {
			uint64_t n;
			if (version || !simc_token(&l, 1, &c, &e) || simc_parse_num(t, c, e, &n) != 0 || n != 1 ||
			    simc_token(&l, 1, &c, &e)) {
				error_at(stmt, "a regions file starts with 'version 1', once");
				return diag_error_count() - before;
			}
			version = 1;
			continue;
		}
		if (!version) {
			error_at(stmt, "a regions file starts with 'version 1'");
			return diag_error_count() - before;
		}
		int tail = simc_tok_is(&l, a, b, "tail");
		if (!tail && !simc_tok_is(&l, a, b, "region")) {
			error_at(simc_span(&l, a, b), "unknown statement '%.*s' (version, region, tail)",
				 (int)(b - a), t + a);
			continue;
		}
		int ok = 1, nv = tail ? 7 : 4;
		uint64_t w[7];
		for (int k = 0; k < nv && ok; k++)
			ok = simc_token(&l, 0, &c, &e) && simc_parse_num(t, c, e, &w[k]) == 0;
		while (ok && l.pos < lend && (t[l.pos] == ' ' || t[l.pos] == '\t'))
			l.pos++;
		if (!ok || l.pos >= lend) {
			error_at(stmt, tail ? "tail PC_LO PC_HI LEN_ADDR LEN_BYTES ELEM0 ELEM_SIZE ADDR_HI NAME"
				 : "region PC_LO PC_HI ADDR_LO ADDR_HI NAME");
			continue;
		}
		v[0] = w[0];
		v[1] = w[1];
		v[2] = tail ? w[4] : w[2];
		v[3] = tail ? w[6] : w[3];
		if (v[0] >= v[1] || v[1] > code_end || v[2] >= v[3] || v[3] > data_end) {
			error_at(stmt, "a region's ranges [PC_LO, PC_HI) and [ADDR_LO, ADDR_HI) must be "
				 "non-empty, within the flash (0x%04" PRIx32 ") and the data space "
				 "(0x%04" PRIx32 ")", code_end, data_end);
			continue;
		}
		if (tail && (w[3] < 1 || w[3] > 2 || w[2] + w[3] > data_end || !w[5] || w[5] > 0xFFFF)) {
			error_at(stmt, "a tail's length is 1 or 2 bytes within the data space and its "
				 "elements have a size");
			continue;
		}
		if (sc->nregions == SIM_MAX_REGIONS) {
			error_at(stmt, "too many regions (SIM_MAX_REGIONS = %d)", SIM_MAX_REGIONS);
			return diag_error_count() - before;
		}
		struct simc_region *r = &sc->regions[sc->nregions++];
		memset(r, 0, sizeof *r);
		r->pc_lo = (uint32_t)v[0];
		r->pc_hi = (uint32_t)v[1];
		r->lo = (uint32_t)v[2];
		r->hi = (uint32_t)v[3];
		r->tail = (uint8_t)tail;
		if (tail) {
			r->len_addr = (uint32_t)w[2];
			r->len_bytes = (uint8_t)w[3];
			r->elem0 = (uint32_t)w[4];
			r->esize = (uint32_t)w[5];
		}
		r->name = arena_strndup(sc->a, t + l.pos, lend - l.pos);
	}
	if (!version && diag_error_count() == before)
		error_at((span){file, 0, 0}, "a regions file starts with 'version 1'");
	return diag_error_count() - before;
}

int simc_check_regions(const struct simc_script *sc, uint32_t pc, uint32_t addr, uint64_t cycles)
{
	int hits = 0;
	for (uint32_t k = 0; k < sc->nregions; k++) {
		const struct simc_region *r = &sc->regions[k];
		if (pc < r->pc_lo || pc >= r->pc_hi)
			continue;
		uint32_t lo = r->lo;
		if (r->tail) {
			uint32_t len = 0;
			for (uint32_t i = r->len_bytes; i-- > 0;)
				len = len << 8 | (sc->h->mem_ok ? (sc->h->mem_ok(sc->h->ctx, r->len_addr + i)
							      ? sc->h->peek(sc->h->ctx, r->len_addr + i) : 0)
						  : r->len_addr + i <= sc->h->mem_top
						  ? sc->h->peek(sc->h->ctx, r->len_addr + i) : 0);
			lo = r->elem0 + len * r->esize;
		}
		if (addr >= lo && addr < r->hi) {
			hits++;
			error_plain("at 0x%04" PRIx32 " (cycle %" PRIu64 "): store to 0x%04" PRIx32
				    " hits region '%s' [0x%04" PRIx32 ", 0x%04" PRIx32 ") at PC [0x%04"
				    PRIx32 ", 0x%04" PRIx32 ")", pc, cycles, addr, r->name, lo,
				    r->hi, r->pc_lo, r->pc_hi);
		}
	}
	return hits;
}
