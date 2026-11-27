/* Unit tests of the AVR simulator (docs/sim.md §11): the single-instruction
 * table test/sim/isa.txt, the decoder's cycle table against docs/sim.md
 * §3, and time parsing.
 *
 * usage: test_sim test/sim/isa.txt */

#include "check.h"
#include "diag.h"
#include "sim_avr.h"

#include <stdlib.h>
#include <string.h>

#define MAX_CODE 16
#define MAX_ASSIGN 32

struct assign {
	char what[16];  /* r16, X, sp, sreg, pc, cycles, stop, [ */
	uint32_t addr;  /* [ADDR] */
	uint64_t v;
};

struct isa_test {
	char name[64];
	int line;
	uint32_t org;
	uint16_t words[2 * MAX_CODE];
	uint32_t nwords;
	uint32_t code_at[MAX_CODE + 1];  /* byte address of each code line */
	char text[MAX_CODE][48];
	uint32_t ncode;
	struct assign set[MAX_ASSIGN], want[MAX_ASSIGN];
	int nset, nwant;
	int run;
};


/* The ATtiny85 as mote sim builds it from its manifest (docs/sim.md §2),
 * written out for the tests that run without one. */
static void tiny85(struct sim_device *d)
{
	memset(d, 0, sizeof *d);
	snprintf(d->name, sizeof d->name, "attiny85");
	d->clock_hz = 1000000;
	d->flash_size = 8192;
	d->vector_words = 1;
	d->sram_start = 0x60, d->sram_size = 512, d->reserved = 2;
	d->io_base = 0x20, d->io_bit_end = 0x40, d->io_end = 0x60;
	d->nports = 1;
	d->ports[0] = (struct sim_port){'B', 0x36, 0x37, 0x38, 0x3F};
	d->npins = 6;
	for (int p = 0; p < 6; p++)
		snprintf(d->pin_names[p], sizeof d->pin_names[p], "PB%d", p);
	static const uint16_t regs[SIM_REG__COUNT] = {0x4A, 0x53, 0x52, 0x49, 0x48, 0x4C,
						      0x55, 0x55, 0x55, 0x54, 0x41};
	memcpy(d->reg, regs, sizeof regs);
	d->se = 0x20, d->sm_lsb = 3, d->sm_mask = 0x18, d->pud = 0x40, d->porf = 0x01, d->wdrf = 0x08;
	d->wdif = 0x80, d->wdie = 0x40, d->wdp3 = 0x20, d->wdce = 0x10, d->wde = 0x08, d->wdp = 0x07;
	d->int0_pin = 2;
	static const struct { uint8_t src, vec; uint16_t en, fl; uint8_t em, fm; } q[] = {
		{SIM_INT0, 1, 0x5B, 0x5A, 0x40, 0x40}, {SIM_PCINT, 2, 0x5B, 0x5A, 0x20, 0x20},
		{SIM_T0OVF, 5, 0x59, 0x58, 0x02, 0x02}, {SIM_T0CMPA, 10, 0x59, 0x58, 0x10, 0x10},
		{SIM_T0CMPB, 11, 0x59, 0x58, 0x08, 0x08}, {SIM_WDTI, 12, 0x41, 0x41, 0x40, 0x80},
	};
	for (unsigned k = 0; k < sizeof q / sizeof q[0]; k++) {
		struct sim_irq *r = &d->irqs[d->nirqs++];
		memset(r, 0, sizeof *r);
		r->src = q[k].src, r->vec = q[k].vec, r->en = q[k].en, r->fl = q[k].fl;
		r->en_mask = q[k].em, r->fl_mask = q[k].fm;
		memset(r->pins, 0xFF, sizeof r->pins);
		snprintf(r->name, sizeof r->name, "vector %u", q[k].vec);
	}
	d->irqs[1].pcmsk = 0x35;
	for (int b = 0; b < 6; b++)
		d->irqs[1].pins[b] = (uint8_t)b;
	d->wake_cycles = 6;
	d->reset_delay = 14 + d->clock_hz * 64 / 1000;
}

static int sreg_of(const char *f, uint64_t *v)
{
	static const char letters[] = "CZNVSHTI";
	*v = 0;
	if (!strcmp(f, "-"))
		return 0;
	for (; *f; f++) {
		const char *p = strchr(letters, *f);
		if (!p)
			return -1;
		*v |= 1u << (p - letters);
	}
	return 0;
}

static int parse_assign(char *tok, struct assign *a)
{
	char *eq = strchr(tok, '=');
	if (!eq)
		return -1;
	*eq = '\0';
	memset(a, 0, sizeof *a);
	if (tok[0] == '[') {
		snprintf(a->what, sizeof a->what, "[");
		a->addr = (uint32_t)strtoul(tok + 1, NULL, 0);
	} else {
		snprintf(a->what, sizeof a->what, "%s", tok);
	}
	if (!strcmp(a->what, "sreg"))
		return sreg_of(eq + 1, &a->v);
	if (!strcmp(a->what, "stop")) {
		a->v = !strcmp(eq + 1, "break") ? SIM_STOP_BREAK : !strcmp(eq + 1, "error")
		     ? SIM_STOP_ERROR : 99;
		return a->v == 99 ? -1 : 0;
	}
	char *end;
	a->v = strtoull(eq + 1, &end, 0);
	return *end ? -1 : 0;
}

/* Applies an assignment to the data space (set and want alike). */
static int apply(uint8_t *d, const struct assign *a)
{
	const char *w = a->what;
	if (w[0] == 'r' && w[1] >= '0' && w[1] <= '9') {
		d[atoi(w + 1)] = (uint8_t)a->v;
	} else if (!strcmp(w, "X") || !strcmp(w, "Y") || !strcmp(w, "Z")) {
		int r = 26 + 2 * (w[0] - 'X');
		d[r] = (uint8_t)a->v;
		d[r + 1] = (uint8_t)(a->v >> 8);
	} else if (!strcmp(w, "sp")) {
		d[0x5D] = (uint8_t)a->v;
		d[0x5E] = (uint8_t)(a->v >> 8);
	} else if (!strcmp(w, "sreg")) {
		d[0x5F] = (uint8_t)a->v;
	} else if (!strcmp(w, "[")) {
		d[a->addr] = (uint8_t)a->v;
	} else {
		return 0;  /* pc, cycles, stop: not data */
	}
	return 1;
}

static const struct assign *find(const struct isa_test *t, const char *what)
{
	for (int k = 0; k < t->nwant; k++)
		if (!strcmp(t->want[k].what, what))
			return &t->want[k];
	return NULL;
}

/* The instruction text as the table writes it: mnemonic and operands. */
static void canonical(const struct avr_insn *i, uint32_t pc, char *buf, size_t n)
{
	struct avr_text t;
	avr_text(i, pc, &t);
	snprintf(buf, n, "%s%s%s", t.mnem, t.ops[0] ? " " : "", t.ops);
	for (size_t k = strlen(buf); k && buf[k - 1] == ' '; k--)
		buf[k - 1] = '\0';
}

static int run_test(const struct isa_test *t, const char *file)
{
	int fails = check_failures;
	diag_reset();  /* refused instructions report errors; keep each test's own */
#define FAIL(...) do { fprintf(stderr, "%s:%d: %s: ", file, t->line, t->name); \
	fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); check_failures++; } while (0)

	/* the words must disassemble to the text avr-objdump gave them */
	for (uint32_t c = 0, w = 0; c < t->ncode; c++) {
		struct avr_insn i;
		char got[64];
		uint16_t w1 = w + 1 < t->nwords ? t->words[w + 1] : 0;
		int n = avr_decode(t->words[w], w1, &i);
		canonical(&i, t->code_at[c], got, sizeof got);
		if (strcmp(got, t->text[c]))
			FAIL("code line %u disassembles to '%s', not '%s'", c + 1, got, t->text[c]);
		w += n ? (uint32_t)n : 1;
	}

	struct sim_device dev;
	tiny85(&dev);
	arena a = {0};
	struct sim *s = sim_new(&a, &dev);
	sim_load_words(s, t->org / 2, t->words, t->nwords);
	uint8_t *d = sim_data(s);
	for (int k = 0; k < t->nset; k++)
		if (!apply(d, &t->set[k]))
			FAIL("'%s' cannot be set", t->set[k].what);
	uint32_t size = sim_data_size(s);
	uint8_t *want = malloc(size);
	memcpy(want, d, size);
	for (int k = 0; k < t->nwant; k++)
		apply(want, &t->want[k]);
	sim_set_pc(s, t->org);
	for (int k = 0; k < t->run && sim_step(s) == SIM_RUNNING; k++)
		;

	const struct assign *stop = find(t, "stop"), *pc = find(t, "pc"), *cyc = find(t, "cycles");
	if (!find(t, "sreg") || !cyc)
		FAIL("a want must give sreg and cycles");
	enum sim_stop expect_stop = stop ? (enum sim_stop)stop->v : SIM_RUNNING;
	if (sim_stopped(s) != expect_stop)
		FAIL("stopped %d, expected %d", sim_stopped(s), expect_stop);
	/* straight-line code: the PC is after the run's last instruction (or on
	 * the instruction that stopped it) */
	uint32_t want_pc = pc ? (uint32_t)pc->v
		: t->code_at[(uint32_t)t->run - (stop ? 1u : 0u) < t->ncode
			     ? (uint32_t)t->run - (stop ? 1u : 0u) : t->ncode];
	if (sim_pc(s) != want_pc)
		FAIL("pc 0x%04x, expected 0x%04x", sim_pc(s), want_pc);
	if (cyc && sim_cycles(s) != cyc->v)
		FAIL("%llu cycles, expected %llu", (unsigned long long)sim_cycles(s),
		     (unsigned long long)cyc->v);
	int shown = 0;
	for (uint32_t k = 0; k < size; k++)
		if (d[k] != want[k] && shown++ < 4)
			FAIL("data 0x%04x is 0x%02x, expected 0x%02x", k, d[k], want[k]);
	free(want);
	arena_free(&a);
#undef FAIL
	return check_failures == fails;
}

static int run_table(const char *path)
{
	FILE *f = fopen(path, "r");
	if (!f) {
		fprintf(stderr, "test_sim: cannot open %s\n", path);
		return -1;
	}
	char line[512];
	int lineno = 0, ntests = 0, passed = 0;
	struct isa_test t;
	int have = 0;
	while (1) {
		char *got = fgets(line, sizeof line, f);
		if (got)
			lineno++;
		char *nl = got ? strchr(line, '\n') : NULL;
		if (nl)
			*nl = '\0';
		if (!got || !strncmp(line, "test ", 5)) {
			if (have) {
				ntests++;
				passed += run_test(&t, path);
			}
			if (!got)
				break;
			memset(&t, 0, sizeof t);
			if (snprintf(t.name, sizeof t.name, "%s", line + 5) >= (int)sizeof t.name) {
				fprintf(stderr, "%s:%d: a test name longer than %d bytes\n", path,
					lineno, (int)sizeof t.name - 1);
				check_failures++;
			}
			t.line = lineno;
			t.run = 1;
			have = 1;
			continue;
		}
		if (!line[0] || line[0] == '#')
			continue;
		if (!have) {
			fprintf(stderr, "%s:%d: outside a test\n", path, lineno);
			check_failures++;
			continue;
		}
		char *rest = strchr(line, ' ');
		if (!rest) {
			fprintf(stderr, "%s:%d: malformed line\n", path, lineno);
			check_failures++;
			continue;
		}
		*rest++ = '\0';
		if (!strcmp(line, "org")) {
			t.org = (uint32_t)strtoul(rest, NULL, 0);
		} else if (!strcmp(line, "run")) {
			t.run = atoi(rest);
		} else if (!strcmp(line, "code")) {
			if (t.ncode == MAX_CODE) {
				fprintf(stderr, "%s:%d: more than %d code lines\n", path, lineno, MAX_CODE);
				check_failures++;
				continue;
			}
			/* WORD [WORD] TEXT: as many words as the first decodes to */
			char *end;
			uint16_t w0 = (uint16_t)strtoul(rest, &end, 16);
			struct avr_insn i;
			int n = avr_decode(w0, 0, &i);
			t.code_at[t.ncode] = t.org + 2 * t.nwords;
			t.words[t.nwords++] = w0;
			if (n == 2)
				t.words[t.nwords++] = (uint16_t)strtoul(end, &end, 16);
			while (*end == ' ')
				end++;
			snprintf(t.text[t.ncode], sizeof t.text[0], "%s", end);
			t.ncode++;
			t.code_at[t.ncode] = t.org + 2 * t.nwords;
		} else if (!strcmp(line, "set") || !strcmp(line, "want")) {
			int isset = line[0] == 's';
			for (char *tok = strtok(rest, " "); tok; tok = strtok(NULL, " ")) {
				struct assign *a = isset ? &t.set[t.nset] : &t.want[t.nwant];
				if ((isset ? t.nset : t.nwant) == MAX_ASSIGN || parse_assign(tok, a) != 0) {
					fprintf(stderr, "%s:%d: bad assignment '%s'\n", path, lineno, tok);
					check_failures++;
					continue;
				}
				if (isset)
					t.nset++;
				else
					t.nwant++;
			}
		} else {
			fprintf(stderr, "%s:%d: unknown line '%s'\n", path, lineno, line);
			check_failures++;
		}
	}
	fclose(f);
	printf("isa: %d of %d tests passed\n", passed, ntests);
	return ntests;
}

/* docs/sim.md §3, restated: base cycles, branches and skips. */
static void test_cycle_table(void)
{
	static const struct { uint16_t w0, w1; unsigned base, taken, skip1, skip2; } c[] = {
		{0x0f01, 0, 1, 1, 1, 1},  /* add */
		{0x9601, 0, 2, 2, 2, 2},  /* adiw */
		{0x9701, 0, 2, 2, 2, 2},  /* sbiw */
		{0xc000, 0, 2, 2, 2, 2},  /* rjmp */
		{0x9409, 0, 2, 2, 2, 2},  /* ijmp */
		{0xd000, 0, 3, 3, 3, 3},  /* rcall */
		{0x9509, 0, 3, 3, 3, 3},  /* icall */
		{0x9508, 0, 4, 4, 4, 4},  /* ret */
		{0x9518, 0, 4, 4, 4, 4},  /* reti */
		{0x95c8, 0, 3, 3, 3, 3},  /* lpm */
		{0x9104, 0, 3, 3, 3, 3},  /* lpm r16, Z */
		{0x9105, 0, 3, 3, 3, 3},  /* lpm r16, Z+ */
		{0x910c, 0, 2, 2, 2, 2},  /* ld r16, X */
		{0x920f, 0, 2, 2, 2, 2},  /* push */
		{0x900f, 0, 2, 2, 2, 2},  /* pop */
		{0x9100, 0x60, 2, 2, 2, 2},  /* lds */
		{0x9300, 0x60, 2, 2, 2, 2},  /* sts */
		{0x9ac0, 0, 2, 2, 2, 2},  /* sbi */
		{0x98c0, 0, 2, 2, 2, 2},  /* cbi */
		{0xb70f, 0, 1, 1, 1, 1},  /* in */
		{0xf409, 0, 1, 2, 1, 1},  /* brne */
		{0xf009, 0, 1, 2, 1, 1},  /* breq */
		{0x1301, 0, 1, 1, 2, 3},  /* cpse */
		{0xfd07, 0, 1, 1, 2, 3},  /* sbrc */
		{0x99b2, 0, 1, 1, 2, 3},  /* sbic */
		{0x9588, 0, 1, 1, 1, 1},  /* sleep */
		{0x9598, 0, 1, 1, 1, 1},  /* break */
		{0x95a8, 0, 1, 1, 1, 1},  /* wdr */
		{0x0000, 0, 1, 1, 1, 1},  /* nop */
	};
	for (size_t k = 0; k < sizeof c / sizeof c[0]; k++) {
		struct avr_insn i;
		CHECK(avr_decode(c[k].w0, c[k].w1, &i) > 0);
		CHECK(avr_avr25(i.op));
		CHECK(avr_cycles(&i, 0, 0) == c[k].base);
		CHECK(avr_cycles(&i, 1, 0) == c[k].taken);
		CHECK(avr_cycles(&i, 0, 1) == c[k].skip1);
		CHECK(avr_cycles(&i, 0, 2) == c[k].skip2);
	}
	/* every word decodes to something of one or two words */
	unsigned undefined = 0, two = 0;
	for (uint32_t w = 0; w < 0x10000; w++) {
		struct avr_insn i;
		int n = avr_decode((uint16_t)w, 0, &i);
		CHECK(n >= 0 && n <= 2 && i.words >= 1 && i.words <= 2);
		CHECK((n == 0) == (i.op == AVR_UNDEF));
		CHECK(strcmp(avr_op_name(i.op), "") != 0);
		undefined += n == 0;
		two += n == 2;
	}
	/* lds, sts (32 registers each), jmp, call (64 encodings each) */
	CHECK(two == 32 + 32 + 64 + 64);
	CHECK(undefined > 0);
	struct avr_insn i;
	avr_decode(0x9c00, 0, &i);
	CHECK(i.op == AVR_MUL && !avr_avr25(i.op) && avr_cycles(&i, 0, 0) == 2);
	avr_decode(0x95e8, 0, &i);
	CHECK(i.op == AVR_SPM && avr_avr25(i.op));
}

static void test_time(void)
{
	struct sim_device dev;
	tiny85(&dev);
	arena a = {0};
	struct sim *s = sim_new(&a, &dev);
	static const struct { const char *t; uint64_t c; } ok[] = {
		{"1200us", 1200}, {"1.5ms", 1500}, {"2s", 2000000}, {"100cycles", 100},
		{"999ns", 0}, {"1000ns", 1}, {"0.000001s", 1}, {"10000s", 10000000000ull},
		{"50ms", 50000}, {"0us", 0},
	};
	for (size_t k = 0; k < sizeof ok / sizeof ok[0]; k++) {
		uint64_t c = 12345;
		CHECK(sim_parse_time(s, ok[k].t, &c) == 0 && c == ok[k].c);
	}
	static const char *const bad[] = {"12", "us", "1.5cycles", "1.us", "-1ms", "1 ms", "1msx",
					  "", "18446744073709551616s"};
	for (size_t k = 0; k < sizeof bad / sizeof bad[0]; k++) {
		uint64_t c;
		CHECK(sim_parse_time(s, bad[k], &c) != 0);
	}
	arena_free(&a);

	/* at 8 MHz a microsecond is 8 cycles and a nanosecond rounds down */
	dev.clock_hz = 8000000;
	s = sim_new(&a, &dev);
	uint64_t c;
	CHECK(sim_parse_time(s, "3us", &c) == 0 && c == 24);
	CHECK(sim_parse_time(s, "200ns", &c) == 0 && c == 1);
	CHECK(sim_parse_time(s, "86400s", &c) == 0 && c == 691200000000ull);
	arena_free(&a);
}

/* The state accessors later tasks use (mote test reads a result byte):
 * a program that pushes, sleeps in power-down with interrupts off, and
 * so sleeps until the end of the run. */
static void test_api(void)
{
	static const uint16_t prog[] = {
		0x920f,  /* push r0 */
		0xe300,  /* ldi r16, 0x30 */
		0xbf05,  /* out 0x35, r16: MCUCR = SE | power-down */
		0x9588,  /* sleep */
		0x9598,  /* break */
	};
	struct sim_device dev;
	tiny85(&dev);
	arena a = {0};
	struct sim *s = sim_new(&a, &dev);
	CHECK(sim_lowest_sp(s) == 0xFFFF);
	sim_load_words(s, 0, prog, sizeof prog / sizeof prog[0]);
	sim_set_until(s, 5000);
	CHECK(sim_run(s) == SIM_STOP_UNTIL);
	CHECK(sim_cycles(s) == 5);
	CHECK(sim_time(s) == 5000);
	CHECK(sim_asleep(s) == 4995);
	CHECK(sim_resets(s) == 0);
	CHECK(sim_lowest_sp(s) == 0x025e);
	CHECK(sim_pc(s) == 8);
	CHECK(sim_data(s)[0x025f] == 0);
	CHECK(sim_data_size(s) == 0x260);
	arena_free(&a);
}

/* The VCD timescale is the largest power of ten that divides the clock
 * period (docs/sim.md §9.6): 1 ns at 8 MHz, 1 fs when nothing does. */
static void test_vcd(uint64_t clock, const char *scale, const char *t2, const char *t4)
{
	static const uint16_t prog[] = {
		0x9ab8,  /* sbi 0x17, 0: PB0 an output, low at cycle 2 */
		0x9ac0,  /* sbi 0x18, 0: high at cycle 4 */
		0x9598,  /* break */
	};
	struct sim_device dev;
	tiny85(&dev);
	dev.clock_hz = clock;
	arena a = {0};
	struct sim *s = sim_new(&a, &dev);
	sim_load_words(s, 0, prog, sizeof prog / sizeof prog[0]);
	CHECK(sim_run(s) == SIM_STOP_BREAK);
	FILE *f = tmpfile();
	CHECK(f != NULL);
	if (f) {
		char buf[4096];
		sim_write_vcd(s, f);
		rewind(f);
		size_t n = fread(buf, 1, sizeof buf - 1, f);
		buf[n] = '\0';
		fclose(f);
		CHECK(strstr(buf, scale) != NULL);
		CHECK(strstr(buf, t2) != NULL);
		CHECK(strstr(buf, t4) != NULL);
	}
	arena_free(&a);
}

int main(int argc, char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: test_sim test/sim/isa.txt\n");
		return 2;
	}
	int n = run_table(argv[1]);
	CHECK(n >= 130);
	test_cycle_table();
	test_time();
	test_api();
	test_vcd(8000000, "$timescale 1 ns $end", "\n#250\n0!\n", "\n#500\n1!\n");
	test_vcd(3000000, "$timescale 1 fs $end", "\n#666666666\n0!\n", "\n#1333333333\n1!\n");
	test_vcd(1000000, "$timescale 1 us $end", "\n#2\n0!\n", "\n#4\n1!\n");
	return CHECK_DONE();
}
