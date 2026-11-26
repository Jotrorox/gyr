/* test/fmt/decoder/gen.c: a log table and captures for the decoder swap
 * (docs/fmt.md §10.4), the same for a seed.
 *
 *     gen SEED DIR
 *
 * writes DIR/gen.fmt, a table of 200 sites (every level, 0 to 16
 * arguments of every kind, q types of every width and fraction, every
 * placeholder, escapes of every kind, braces), DIR/records.capture, a
 * stream of 20 000 events (records with edge and random values, noise,
 * IDs out of the table, bools that are not 0 or 1, a record cut short at
 * the end), and DIR/frames.capture (frames good and bad of every kind
 * src/fmt.c names, runs of 254 bytes, frames too long, lone zeros, a
 * frame cut short at the end). mote with the C decoder and mote with the
 * Mote decoder must decode both alike: test/fmt/decoder/run.sh. */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SITES 200
#define EVENTS 20000

static uint64_t rng;

static uint32_t rnd(void)
{
	rng ^= rng << 13;
	rng ^= rng >> 7;
	rng ^= rng << 17;
	return (uint32_t)(rng >> 16);
}

static uint32_t below(uint32_t n)
{
	return n ? rnd() % n : 0;
}

static const char *const kinds[] = {"u8", "u16", "u32", "u64", "i8", "i16", "i32", "i64", "bool"};
static const unsigned ksize[] = {1, 2, 4, 8, 1, 2, 4, 8, 1, 1, 2, 4};
static const char *const levels[] = {"trace", "debug", "info", "warn", "error"};

struct site {
	unsigned n;
	unsigned kind[16];
};
static struct site sites[SITES];

static void put_text(FILE *f, unsigned holes, struct site *s)
{
	static const char *const pieces[] = {"x = ", "count", " ", ", ", "\\n", "\\t", "\\r", "\\0",
					     "\\x41", "\\x7e", "\\u{b5}", "\\u{20ac}", "\\u{1f600}",
					     "\\u{41}", "\\\\", "\\\"", "{{", "}}", "{{}}", "µ", "é ü",
					     "/", "%", "%d", "?", ":", "{{:x}}", "\\u{10ffff}"};
	static const char *const specs[] = {"{}", "{:x}", "{:X}", "{:b}"};
	unsigned placed = 0;
	while (placed < holes || below(3)) {
		if (placed < holes && below(2)) {
			fputs(specs[below(4)], f);
			placed++;
		} else {
			fputs(pieces[below(sizeof pieces / sizeof *pieces)], f);
		}
	}
	s->n = holes;
}

static void put_value(FILE *f, unsigned kind)
{
	unsigned size = ksize[kind];
	if (kind == 8) {   /* bool */
		fputc(below(2), f);
		return;
	}
	uint64_t v;
	switch (below(6)) {
	case 0: v = 0; break;
	case 1: v = ~0ull; break;
	case 2: v = 1ull << (8 * size - 1); break;          /* the most negative */
	case 3: v = (1ull << (8 * size - 1)) - 1; break;    /* the most positive */
	case 4: v = 1; break;
	default: v = (uint64_t)rnd() << 32 | rnd(); break;
	}
	for (unsigned i = 0; i < size; i++)
		fputc((int)(v >> (8 * i) & 0xFF), f);
}

static void put_record(FILE *f, unsigned id)
{
	fputc((int)(id & 0xFF), f);
	fputc((int)(id >> 8), f);
	for (unsigned k = 0; k < sites[id - 1].n; k++)
		put_value(f, sites[id - 1].kind[k]);
}

static uint8_t crc8(const uint8_t *b, unsigned n)
{
	uint8_t c = 0;
	for (unsigned i = 0; i < n; i++) {
		c ^= b[i];
		for (int k = 0; k < 8; k++)
			c = (uint8_t)(c & 0x80 ? c << 1 ^ 0x07 : c << 1);
	}
	return c;
}

/* data with its CRC, COBS-encoded, then a zero */
static void put_frame(FILE *f, const uint8_t *data, unsigned n, int corrupt)
{
	uint8_t raw[1100], enc[1200];
	memcpy(raw, data, n);
	raw[n] = crc8(data, n);
	if (corrupt)
		raw[below(n + 1)] ^= (uint8_t)(1u << below(8));
	unsigned len = n + 1, o = 1, code_at = 0, code = 1;
	for (unsigned i = 0; i < len; i++) {
		if (raw[i] == 0) {
			enc[code_at] = (uint8_t)code;
			code_at = o++;
			code = 1;
		} else {
			enc[o++] = raw[i];
			if (++code == 0xFF) {
				enc[code_at] = (uint8_t)code;
				code_at = o++;
				code = 1;
			}
		}
	}
	enc[code_at] = (uint8_t)code;
	fwrite(enc, 1, o, f);
	fputc(0, f);
}

int main(int argc, char **argv)
{
	if (argc != 3) {
		fprintf(stderr, "usage: gen SEED DIR\n");
		return 2;
	}
	rng = strtoull(argv[1], NULL, 0) * 0x9E3779B97F4A7C15ull | 1;
	char path[4096];
	snprintf(path, sizeof path, "%s/gen.fmt", argv[2]);
	FILE *t = fopen(path, "w");
	if (!t)
		return 1;
	fputs("# made by test/fmt/decoder/gen.c (docs/fmt.md §10.4)\nfmt 1\nuart - 115200\n", t);
	for (unsigned i = 0; i < SITES; i++) {
		unsigned holes = i < 17 ? i : below(17);
		fprintf(t, "%u %s gen.c:%u:1 \"", i + 1, levels[below(5)], i + 1);
		put_text(t, holes, &sites[i]);
		fputc('"', t);
		for (unsigned k = 0; k < holes; k++) {
			unsigned kind = below(12);
			sites[i].kind[k] = kind;
			if (kind < 9) {
				fprintf(t, " %s", kinds[kind]);
			} else {
				unsigned w = kind == 9 ? 8 : kind == 10 ? 16 : 32, fr = below(w);
				fprintf(t, " q%u.%u", w - fr, fr);
			}
		}
		fputc('\n', t);
	}
	if (fclose(t))
		return 1;

	snprintf(path, sizeof path, "%s/records.capture", argv[2]);
	FILE *c = fopen(path, "wb");
	if (!c)
		return 1;
	fputs("a text line in front of the records, as a monitor sees one\n", c);
	for (unsigned e = 0; e < EVENTS; e++) {
		unsigned r = below(100);
		if (r < 80) {
			put_record(c, 1 + below(SITES));
		} else if (r < 88) {   /* noise */
			for (unsigned k = below(5); k > 0; k--)
				fputc((int)below(256), c);
		} else if (r < 92) {   /* an ID out of the table, or 0 */
			unsigned id = below(2) ? 0 : SITES + 1 + below(60000);
			fputc((int)(id & 0xFF), c);
			fputc((int)(id >> 8 & 0xFF), c);
		} else if (r < 96) {   /* a record with a bool of 2..255 */
			unsigned id = 1 + below(SITES);
			int has = 0;
			for (unsigned k = 0; k < sites[id - 1].n; k++)
				has |= sites[id - 1].kind[k] == 8;
			if (!has) {
				put_record(c, id);
				continue;
			}
			fputc((int)(id & 0xFF), c);
			fputc((int)(id >> 8), c);
			for (unsigned k = 0; k < sites[id - 1].n; k++) {
				if (sites[id - 1].kind[k] == 8)
					fputc((int)(2 + below(254)), c);
				else
					put_value(c, sites[id - 1].kind[k]);
			}
		} else {   /* a record with a byte lost */
			long at = ftell(c);
			put_record(c, 1 + below(SITES));
			long end = ftell(c);
			if (end - at > 2) {
				fseek(c, at + 2 + (long)below((uint32_t)(end - at - 2)), SEEK_SET);
				fputc((int)below(256), c);
				fseek(c, end, SEEK_SET);
			}
		}
	}
	/* cut short: an ID alone, then half of a long record */
	unsigned id = SITES;
	for (unsigned i = 0; i < SITES; i++)
		if (sites[i].n == 16)
			id = i + 1;
	fputc((int)(id & 0xFF), c);
	fputc((int)(id >> 8), c);
	fputc(0x01, c);
	if (fclose(c))
		return 1;

	snprintf(path, sizeof path, "%s/frames.capture", argv[2]);
	FILE *fr = fopen(path, "wb");
	if (!fr)
		return 1;
	fputs("a text line ended by a zero", fr);
	fputc(0, fr);
	for (unsigned e = 0; e < 3000; e++) {
		uint8_t data[1000];
		unsigned r = below(100), n;
		if (r < 60) {
			n = below(40);
		} else if (r < 75) {
			n = 250 + below(10);   /* across a 254-byte run, near FMT_FRAME_MAX */
		} else if (r < 80) {
			n = 300 + below(700);  /* too long */
		} else {
			n = below(20);
		}
		for (unsigned i = 0; i < n; i++)
			data[i] = below(4) ? (uint8_t)below(256) : 0;
		if (r >= 80 && r < 85) {
			fputc(0, fr);      /* a lone zero */
		} else if (r >= 85 && r < 90) {
			fputc(5, fr);      /* a run cut short */
			fputc(1, fr);
			fputc(0, fr);
		} else if (r >= 90 && r < 92) {
			fputc(1, fr);      /* no CRC byte: a code alone */
			fputc(0, fr);
		} else {
			put_frame(fr, data, n, r >= 92);
		}
	}
	fputc(3, fr);   /* the stream ends inside a frame */
	fputc(7, fr);
	return fclose(fr) ? 1 : 0;
}
