/* The log table and its decoder (docs/fmt.md §2, §5, §6): format strings,
 * the table's text form read back, each value format, resynchronisation
 * after noise, a dropped byte, a bad bool and a cut record, and the soft
 * UART's bit time. */

#define _XOPEN_SOURCE 700

#include "check.h"
#include "arena.h"
#include "diag.h"
#include "fmt.h"

#include <stdlib.h>
#include <string.h>

static int scan(const char *s)
{
	char err[200];
	return fmt_scan(s, strlen(s), err, sizeof err);
}

static void test_scan(void)
{
	CHECK(scan("") == 0);
	CHECK(scan("plain") == 0);
	CHECK(scan("{} {:x} {:X} {:b}") == 4);
	CHECK(scan("{{}} {{x}}") == 0);
	CHECK(scan("\\u{7b} \\x7b \\\" {}") == 1);
	CHECK(scan("{") == -1);
	CHECK(scan("{:d}") == -1);
	CHECK(scan("a } b") == -1);
	char err[200];
	CHECK(fmt_scan("ab{x", 4, err, sizeof err) == -1);
	CHECK(strstr(err, "byte 2") != NULL);
}

/* The pieces of a format string, as the buffer formatter's calls take
 * them (docs/fmt.md §9.3): text with "{{" and "}}" as one brace and
 * escapes left as written, and placeholders. Written as "T<text>" and
 * "H<spec>", joined by '|'. */
static const char *pieces(const char *s)
{
	static char out[256];
	char text[64], spec = 0;
	const char *q = s, *e = s + strlen(s);
	size_t n = 0, o = 0;
	int k;
	out[0] = '\0';
	while ((k = fmt_piece(&q, e, text, sizeof text, &n, &spec)) != 0) {
		if (k == 1)
			o += (size_t)snprintf(out + o, sizeof out - o, "%sT%.*s", o ? "|" : "", (int)n, text);
		else
			o += (size_t)snprintf(out + o, sizeof out - o, "%sH%c", o ? "|" : "", spec);
	}
	return out;
}

static void test_pieces(void)
{
	CHECK(!strcmp(pieces(""), ""));
	CHECK(!strcmp(pieces("plain"), "Tplain"));
	CHECK(!strcmp(pieces("{}"), "Hd"));
	CHECK(!strcmp(pieces("a {} b {:x}{:b}"), "Ta |Hd|T b |Hx|Hb"));
	/* doc.pdf's JSON: the doubled braces are one each, in the text */
	CHECK(!strcmp(pieces("{{\\\"seq\\\": {}, \\\"c\\\": {}}}"),
		      "T{\\\"seq\\\": |Hd|T, \\\"c\\\": |Hd|T}"));
	CHECK(!strcmp(pieces("{{}}"), "T{}"));
	CHECK(!strcmp(pieces("{{{}}}"), "T{|Hd|T}"));
	/* an escape with braces of its own is text, as written */
	CHECK(!strcmp(pieces("\\u{b5}s {}"), "T\\u{b5}s |Hd"));
	/* text longer than the buffer is cut, and the scan goes on behind it */
	char small[4], spec;
	const char *q = "abcdef{}", *e = q + 8;
	size_t n;
	CHECK(fmt_piece(&q, e, small, sizeof small, &n, &spec) == 1 && n == 4 && !memcmp(small, "abcd", 4));
	CHECK(fmt_piece(&q, e, small, sizeof small, &n, &spec) == 2 && spec == 'd');
	CHECK(fmt_piece(&q, e, small, sizeof small, &n, &spec) == 0);
}

static uint32_t load(const char *name, const char *text)
{
	return diag_add_file(name, text, strlen(text));
}

static const char table_text[] =
	"# a comment\n"
	"fmt 1\n"
	"uart PB2 9600\n"
	"1 info a.mt:1:1 \"hello\"\n"
	"2 warn a.mt:2:1 \"u {} {:x} i {} {} {} {} b {} {:b}\" u16 u32 i8 i16 i32 i64 bool u8\n"
	"3 debug a.mt:3:1 \"{{t}} \\t\\x41\\u{b5}\\u{20ac}\\u{1f600}\\n\\\\{}\" u64\n"
	"4 error a.mt:4:1 \"ok {}\" bool\n"
	"5 info a.mt:5:1 \"t {} C, {} {} {:x}\" q8.8 q4.12 q1.7 q16.16\n"
	"6 info a.mt:6:1 \"{} {} {}\" q1.31 q1.31 q4.4\n";

static char *decode(const struct fmt_table *t, const uint8_t *b, size_t n, int finish)
{
	char *text = NULL;
	size_t len = 0;
	FILE *f = open_memstream(&text, &len);
	struct fmt_decoder d;
	fmt_decoder_init(&d, t, f, "> ");
	for (size_t i = 0; i < n; i++)
		fmt_decoder_feed(&d, b[i], (uint64_t)i * 1000000u);
	if (finish)
		fmt_decoder_finish(&d, (uint64_t)n * 1000000u);
	fclose(f);
	return text;
}

static void test_read_and_decode(void)
{
	arena a = {0};
	struct fmt_table t = {.a = &a};
	CHECK(fmt_read(&t, load("t.fmt", table_text)) == 0);
	CHECK(t.n == 6);
	CHECK(t.baud == 9600 && !strcmp(t.pin, "PB2"));
	CHECK(t.sites[4].args[0] == FK_Q16 && t.sites[4].frac[0] == 8);
	CHECK(t.sites[4].args[2] == FK_Q8 && t.sites[4].frac[2] == 7);
	CHECK(t.sites[1].nargs == 8);

	/* The table written is the table read. */
	char *w = NULL;
	size_t wl = 0;
	FILE *f = open_memstream(&w, &wl);
	fmt_write(&t, f);
	fclose(f);
	struct fmt_table t2 = {.a = &a};
	CHECK(fmt_read(&t2, load("t2.fmt", w)) == 0);
	CHECK(t2.n == 6 && t2.baud == 9600);
	CHECK(t2.sites[4].args[3] == FK_Q32 && t2.sites[4].frac[3] == 16);
	free(w);

	/* The bootloader line (docs/fmt.md §5), written and read back. */
	struct fmt_table t3 = {.a = &a};
	CHECK(fmt_read(&t3, load("t3.fmt", "fmt 1\nbootloader micronucleus 0x1780\n")) == 0);
	CHECK(t3.micronucleus == 0x1780);
	f = open_memstream(&w, &wl);
	fmt_write(&t3, f);
	fclose(f);
	CHECK(strstr(w, "\nbootloader micronucleus 0x1780\n") != NULL);
	free(w);

	static const uint8_t rec[] = {
		0x99, 0xFF, 0x00,                       /* noise */
		0x01, 0x00,                             /* hello */
		0x02, 0x00, 0xD2, 0x04, 0xEF, 0xBE, 0xAD, 0xDE, 0xFB, 0xD4, 0xFE,
		0xFE, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x05,
		0x03, 0x00, 0x2A, 0, 0, 0, 0, 0, 0, 0,
		0x04, 0x00, 0x07,                       /* a bool of 7: no record */
		0x04, 0x00, 0x01,
		/* q8.8 -10.25, q4.12 1.5, q1.7 -1, q16.16 raw 0x00018000 */
		0x05, 0x00, 0xC0, 0xF5, 0x00, 0x18, 0x80, 0x00, 0x80, 0x01, 0x00,
		/* q1.31 -1 and 1 - 2^-31, q4.4 15/16 (0.9375 to two decimals) */
		0x06, 0x00, 0x00, 0x00, 0x00, 0x80, 0xFF, 0xFF, 0xFF, 0x7F, 0x0F,
		0x02, 0x00, 0x01,                       /* cut short */
	};
	char *out = decode(&t, rec, sizeof rec, 1);
	CHECK(strstr(out, "> 0.000000 ?     skipped 3 bytes that start no record\n") != NULL);
	CHECK(strstr(out, "> 0.003000 info  hello\n") != NULL);
	CHECK(strstr(out, "warn  u 1234 deadbeef i -5 -300 -2 -1 b false 101\n") != NULL);
	CHECK(strstr(out, "debug {t} \tA\xC2\xB5\xE2\x82\xAC\xF0\x9F\x98\x80\n\\42\n") != NULL);
	CHECK(strstr(out, "?     skipped 3 bytes that start no record\n") != NULL);
	CHECK(strstr(out, "error ok true\n") != NULL);
	CHECK(strstr(out, "info  t -10.250 C, 1.5000 -1.000 18000\n") != NULL);
	CHECK(strstr(out, "info  -1.0000000000 0.9999999995 0.94\n") != NULL);
	CHECK(strstr(out, "?     record 2 cut short: 3 of its 25 bytes came\n") != NULL);
	free(out);

	/* An ID's first byte at the very end. */
	static const uint8_t tail[] = {0x01, 0x00, 0x09};
	out = decode(&t, tail, sizeof tail, 1);
	CHECK(strstr(out, "info  hello\n") != NULL);
	CHECK(strstr(out, "?     the stream ends inside a record's ID (1 byte)\n") != NULL);
	free(out);
	arena_free(&a);
}

static void test_bad_tables(void)
{
	static const char *const bad[] = {
		"",
		"fmt 2\n",
		"fmt 1\nuart PB2\n",
		"fmt 1\n2 info a:1:1 \"x\"\n",
		"fmt 1\n1 loud a:1:1 \"x\"\n",
		"fmt 1\n1 info a:1:1 \"{\"\n",
		"fmt 1\n1 info a:1:1 \"{}\" f32\n",
		"fmt 1\n1 info a:1:1 \"{}\" q9.9\n",
		"fmt 1\n1 info a:1:1 \"{}\" q0.8\n",
		"fmt 1\n1 info a:1:1 \"{}\" q8.8x\n",
		"fmt 1\n1 info a:1:1 \"{}\"\n",
		"fmt 1\n1 info a:1:1 x\n",
		"fmt 1\nbootloader optiboot 0x7e00\n",
		"fmt 1\nbootloader micronucleus 1780\n",
		"fmt 1\nbootloader micronucleus 0x\n",
		"fmt 1\nbootloader micronucleus 0x10000\n",
		"fmt 1\nbootloader micronucleus 0x17g0\n",
	};
	for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
		arena a = {0};
		struct fmt_table t = {.a = &a};
		int before = diag_error_count();
		fmt_read(&t, load("bad.fmt", bad[i]));
		if (diag_error_count() == before)
			fprintf(stderr, "bad table %zu was read without an error\n", i);
		CHECK(diag_error_count() > before);
		arena_free(&a);
	}
}

static void test_uart_cycles(void)
{
	uint64_t c;
	char err[300];
	CHECK(fmt_uart_cycles(1000000, 9600, "attiny85", &c, err, sizeof err) == 0 && c == 104);
	CHECK(fmt_uart_cycles(16500000, 115200, "attiny85", &c, err, sizeof err) == 0 && c == 143);
	CHECK(fmt_uart_cycles(1000000, 115200, "attiny85", &c, err, sizeof err) != 0);
	CHECK(strstr(err, "3.6 % off") != NULL);
	CHECK(fmt_uart_cycles(1000000, 250000, "attiny85", &c, err, sizeof err) != 0);
	CHECK(strstr(err, "at least 9") != NULL);
	CHECK(fmt_uart_cycles(1000000, 0, "attiny85", &c, err, sizeof err) != 0);
	char ts[32];
	fmt_time(1234567891ull, ts, sizeof ts);
	CHECK(!strcmp(ts, "1.234567"));
	CHECK(fmt_kind_size(FK__COUNT) == 0);
}

static void test_limits(void)
{
	arena a = {0};
	struct fmt_table t = {.a = &a};
	for (int i = 0; i < FMT_MAX_SITES; i++)
		CHECK(fmt_add(&t, FL_INFO, "x", 1, "a:1:1") != NULL);
	CHECK(fmt_add(&t, FL_INFO, "x", 1, "a:1:1") == NULL);
	struct fmt_table c = {.a = &a};
	fmt_copy(&c, &t);
	CHECK(c.n == FMT_MAX_SITES);
	arena_free(&a);
}

int main(void)
{
	test_scan();
	test_pieces();
	test_read_and_decode();
	int before = diag_error_count();
	test_bad_tables();
	(void)before;
	test_uart_cycles();
	test_limits();
	return CHECK_DONE();
}
