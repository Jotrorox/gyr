/* Unit tests of the PIO engine (docs/sim_pio.md §10): the
 * single-instruction table test/sim/pio/pio.txt, whose expected states are
 * worked out from the RP2040 datasheet's chapter 3, the disassembler
 * against the table's pioasm text, and the clock-divider arithmetic.
 *
 * usage: test_sim_pio test/sim/pio/pio.txt */

#include "check.h"
#include "diag.h"
#include "sim_pio.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define MAX_RUN 64

/* A configuration field a test names: register 0 EXECCTRL, 1 SHIFTCTRL,
 * 2 PINCTRL, 3 CLKDIV. */
struct cfg_field {
	const char *name;
	int reg;
	unsigned lo, bits;
};

static const struct cfg_field fields[] = {
	{"side_en", 0, 30, 1}, {"side_pindir", 0, 29, 1}, {"jmp_pin", 0, 24, 5},
	{"out_en_sel", 0, 19, 5}, {"inline_en", 0, 18, 1}, {"sticky", 0, 17, 1},
	{"wrap_top", 0, 12, 5}, {"wrap_bottom", 0, 7, 5}, {"status_sel", 0, 4, 1},
	{"status_n", 0, 0, 4}, {"fjoin_rx", 1, 31, 1}, {"fjoin_tx", 1, 30, 1},
	{"pull_thresh", 1, 25, 5}, {"push_thresh", 1, 20, 5}, {"out_right", 1, 19, 1},
	{"in_right", 1, 18, 1}, {"autopull", 1, 17, 1}, {"autopush", 1, 16, 1},
	{"sideset", 2, 29, 3}, {"set_count", 2, 26, 3}, {"out_count", 2, 20, 6},
	{"in_base", 2, 15, 5}, {"sideset_base", 2, 10, 5}, {"set_base", 2, 5, 5},
	{"out_base", 2, 0, 5}, {NULL, 0, 0, 0},
};

static uint32_t *cfg_reg(struct pio_sm *m, int reg)
{
	return reg == 0 ? &m->execctrl : reg == 1 ? &m->shiftctrl : &m->pinctrl;
}

struct state {
	struct pio_core c;
};

static int parse_list(const char *v, uint32_t *w, int max)
{
	int n = 0;
	if (!strcmp(v, "-"))
		return 0;
	while (*v && n < max) {
		char *end;
		w[n++] = (uint32_t)strtoul(v, &end, 0);
		if (*end == ',')
			end++;
		else if (*end)
			return -1;
		v = end;
	}
	return n;
}

static void fifo_set_tx(struct pio_sm *m, const uint32_t *w, int n)
{
	m->txh = 0;
	m->txn = (uint8_t)n;
	for (int k = 0; k < n; k++)
		m->tx[k] = w[k];
}

static void fifo_set_rx(struct pio_sm *m, const uint32_t *w, int n)
{
	m->rxh = 0;
	m->rxn = (uint8_t)n;
	for (int k = 0; k < n; k++)
		m->rx[k] = w[k];
}

static int fifo_eq(const uint32_t *ring, int h, int n, const uint32_t *w, int wn)
{
	if (n != wn)
		return 0;
	for (int k = 0; k < n; k++)
		if (ring[(h + k) % (2 * PIO_FIFO)] != w[k])
			return 0;
	return 1;
}

struct test {
	const char *file;
	int line;
	char name[64];
	struct pio_core c, base;
	int sm;                  /* the machine the code runs on */
	unsigned mask;           /* the machines clocked (0: the test's machine) */
	uint32_t in;
	int ran, cycles, failed;
	char word_text[64];
};

static void fail(struct test *t, int line, const char *fmt, ...) DIAG_PRINTF(3, 4);
static void fail(struct test *t, int line, const char *fmt, ...)
{
	va_list ap;
	fprintf(stderr, "%s:%d: test %s: ", t->file, line, t->name);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fprintf(stderr, "\n");
	t->failed = 1;
	check_failures++;
}

/* name, or smN.name: the machine and the bare name */
static struct pio_sm *machine_of(struct test *t, struct pio_core *c, char **name)
{
	if (!strncmp(*name, "sm", 2) && (*name)[2] >= '0' && (*name)[2] <= '3' && (*name)[3] == '.') {
		int n = (*name)[2] - '0';
		*name += 4;
		return &c->sm[n];
	}
	return &c->sm[t->sm];
}

static int apply_set(struct test *t, int line, char *tok)
{
	char *eq = strchr(tok, '=');
	if (!eq)
		return -1;
	*eq = '\0';
	char *name = tok, *v = eq + 1;
	if (!strcmp(name, "sm")) {
		t->sm = atoi(v);
		return 0;
	}
	if (!strcmp(name, "mask")) {
		t->mask = (unsigned)strtoul(v, NULL, 0);
		return 0;
	}
	if (!strcmp(name, "in")) {
		t->in = (uint32_t)strtoul(v, NULL, 0);
		return 0;
	}
	if (!strcmp(name, "en")) {
		t->c.en = (uint8_t)strtoul(v, NULL, 0);
		return 0;
	}
	if (!strcmp(name, "irq")) {
		t->c.irq = (uint8_t)strtoul(v, NULL, 0);
		return 0;
	}
	if (!strcmp(name, "padout")) {
		t->c.padout = (uint32_t)strtoul(v, NULL, 0);
		return 0;
	}
	if (!strcmp(name, "padoe")) {
		t->c.padoe = (uint32_t)strtoul(v, NULL, 0);
		return 0;
	}
	struct pio_sm *m = machine_of(t, &t->c, &name);
	uint32_t w[2 * PIO_FIFO];
	unsigned long long x = strtoull(v, NULL, 0);
	if (!strcmp(name, "tx") || !strcmp(name, "rx")) {
		int n = parse_list(v, w, 2 * PIO_FIFO);
		if (n < 0)
			return -1;
		if (name[0] == 't')
			fifo_set_tx(m, w, n);
		else
			fifo_set_rx(m, w, n);
		return 0;
	}
	if (!strcmp(name, "x"))
		m->x = (uint32_t)x;
	else if (!strcmp(name, "y"))
		m->y = (uint32_t)x;
	else if (!strcmp(name, "isr"))
		m->isr = (uint32_t)x;
	else if (!strcmp(name, "osr"))
		m->osr = (uint32_t)x;
	else if (!strcmp(name, "isr_n"))
		m->isr_n = (uint8_t)x;
	else if (!strcmp(name, "osr_n"))
		m->osr_n = (uint8_t)x;
	else if (!strcmp(name, "pc"))
		m->pc = (uint8_t)x;
	else if (!strcmp(name, "delay"))
		m->delay = (uint8_t)x;
	else if (!strcmp(name, "exec"))
		m->has_exec = 1, m->exec = (uint16_t)x;
	else {
		for (const struct cfg_field *f = fields; f->name; f++)
			if (!strcmp(f->name, name)) {
				uint32_t *r = cfg_reg(m, f->reg), mk = ((1u << f->bits) - 1) << f->lo;
				*r = (*r & ~mk) | (((uint32_t)x << f->lo) & mk);
				return 0;
			}
		fail(t, line, "unknown name %s", name);
		return 0;
	}
	return 0;
}

/* Runs the code until the instruction and its delay are done (no stall,
 * no delay left), at most MAX_RUN cycles. */
static void run(struct test *t, int n)
{
	unsigned mask = t->mask ? t->mask : 1u << t->sm;
	t->base = t->c;
	if (!t->c.en)
		t->c.en = (uint8_t)mask;
	t->cycles = 0;
	if (n > 0) {
		for (int k = 0; k < n; k++, t->cycles++)
			pio_core_cycle(&t->c, mask, t->in);
	} else {
		do {
			pio_core_cycle(&t->c, mask, t->in);
			t->cycles++;
		} while ((t->c.sm[t->sm].stalled || t->c.sm[t->sm].delay) && t->cycles < MAX_RUN && !t->c.bad);
	}
	t->ran = 1;
}

/* The named field of the state against the want, or (named 0) against the base. */
static void check_want(struct test *t, int line, char **toks, int ntoks)
{
	if (!t->ran)
		run(t, 0);
	t->ran = 0;
	struct pio_core want = t->base;
	/* What the run may have changed without the test saying: the per-cycle
	 * scratch, the counters and the core's own bookkeeping. */
	int named_cycles = 0, named_stalled = 0, named_delay = 0, named_exec = 0, named_bad = 0;
	int want_cycles = 0, want_stalled = 0, want_delay = 0, want_bad = 0;
	uint8_t named_sm_tx[PIO_NSM] = {0}, named_sm_rx[PIO_NSM] = {0};
	uint32_t wtx[PIO_NSM][2 * PIO_FIFO], wrx[PIO_NSM][2 * PIO_FIFO];
	int ntx[PIO_NSM] = {0}, nrx[PIO_NSM] = {0};
	int named_pc = 0;
	for (int k = 0; k < ntoks; k++) {
		char *tok = toks[k], *eq = strchr(tok, '=');
		if (!eq) {
			fail(t, line, "bad want %s", tok);
			continue;
		}
		*eq = '\0';
		char *name = tok, *v = eq + 1;
		unsigned long long x = strtoull(v, NULL, 0);
		if (!strcmp(name, "cycles")) {
			named_cycles = 1, want_cycles = (int)x;
			continue;
		}
		if (!strcmp(name, "irq")) {
			want.irq = (uint8_t)x;
			continue;
		}
		if (!strcmp(name, "padout")) {
			want.padout = (uint32_t)x;
			continue;
		}
		if (!strcmp(name, "padoe")) {
			want.padoe = (uint32_t)x;
			continue;
		}
		if (!strcmp(name, "fdebug")) {
			want.fdebug = (uint32_t)x;
			continue;
		}
		if (!strcmp(name, "bad")) {
			named_bad = 1, want_bad = (int)x;
			continue;
		}
		char *bare = name;
		struct pio_sm *m = machine_of(t, &want, &bare);
		int n = (int)(m - want.sm);
		if (!strcmp(bare, "tx") || !strcmp(bare, "rx")) {
			int c = parse_list(v, bare[0] == 't' ? wtx[n] : wrx[n], 2 * PIO_FIFO);
			if (bare[0] == 't')
				named_sm_tx[n] = 1, ntx[n] = c;
			else
				named_sm_rx[n] = 1, nrx[n] = c;
		} else if (!strcmp(bare, "x"))
			m->x = (uint32_t)x;
		else if (!strcmp(bare, "y"))
			m->y = (uint32_t)x;
		else if (!strcmp(bare, "isr"))
			m->isr = (uint32_t)x;
		else if (!strcmp(bare, "osr"))
			m->osr = (uint32_t)x;
		else if (!strcmp(bare, "isr_n"))
			m->isr_n = (uint8_t)x;
		else if (!strcmp(bare, "osr_n"))
			m->osr_n = (uint8_t)x;
		else if (!strcmp(bare, "pc")) {
			m->pc = (uint8_t)x;
			named_pc |= 1 << n;
		}
		else if (!strcmp(bare, "stalled"))
			named_stalled = 1, want_stalled = (int)x;
		else if (!strcmp(bare, "delay"))
			named_delay = 1, want_delay = (int)x;
		else if (!strcmp(bare, "exec")) {
			named_exec = 1;
			m->has_exec = !!strcmp(v, "-");
			m->exec = (uint16_t)x;
		} else {
			fail(t, line, "unknown want %s", bare);
		}
	}
	/* Without pc=, the test's machine is at the instruction after its own,
	 * unless it stalled, ran an EXEC'd word or hit a reserved encoding. */
	const struct pio_sm *b0 = &t->base.sm[t->sm];
	if (!(named_pc >> t->sm & 1) && !named_stalled && !named_bad && !b0->has_exec) {
		unsigned top = b0->execctrl >> 12 & 31, bot = b0->execctrl >> 7 & 31;
		want.sm[t->sm].pc = (uint8_t)(b0->pc == top ? bot : (b0->pc + 1) & 31);
	}
	const struct pio_core *g = &t->c;
	if (named_cycles && t->cycles != want_cycles)
		fail(t, line, "cycles %d, want %d", t->cycles, want_cycles);
	if (named_stalled && g->sm[t->sm].stalled != want_stalled)
		fail(t, line, "stalled %d, want %d", g->sm[t->sm].stalled, want_stalled);
	if (!named_stalled && g->sm[t->sm].stalled)
		fail(t, line, "the instruction is stalled");
	if (named_delay && g->sm[t->sm].delay != want_delay)
		fail(t, line, "delay %d, want %d", g->sm[t->sm].delay, want_delay);
	if (!named_delay && g->sm[t->sm].delay)
		fail(t, line, "delay left: %d", g->sm[t->sm].delay);
	if ((named_bad ? want_bad : 0) != (g->bad != 0))
		fail(t, line, "bad %d, want %d", g->bad != 0, want_bad);
	if (g->irq != want.irq)
		fail(t, line, "irq 0x%llx, want 0x%llx", (unsigned long long)g->irq, (unsigned long long)want.irq);
	if (g->padout != want.padout)
		fail(t, line, "padout 0x%llx, want 0x%llx", (unsigned long long)g->padout, (unsigned long long)want.padout);
	if (g->padoe != want.padoe)
		fail(t, line, "padoe 0x%llx, want 0x%llx", (unsigned long long)g->padoe, (unsigned long long)want.padoe);
	if (g->fdebug != want.fdebug)
		fail(t, line, "fdebug 0x%llx, want 0x%llx", (unsigned long long)g->fdebug, (unsigned long long)want.fdebug);
	for (int n = 0; n < PIO_NSM; n++) {
		const struct pio_sm *a = &g->sm[n], *w = &want.sm[n];
		char p[8];
		snprintf(p, sizeof p, "sm%d.", n);
#define CMPF(f)                                                                                    \
	if (a->f != w->f)                                                                          \
	fail(t, line, "%s" #f " 0x%llx, want 0x%llx", p, (unsigned long long)a->f, (unsigned long long)w->f)
		CMPF(x);
		CMPF(y);
		CMPF(isr);
		CMPF(osr);
		CMPF(isr_n);
		CMPF(osr_n);
		CMPF(pc);
		if (named_exec || n != t->sm || !g->sm[n].stalled) {
			CMPF(has_exec);
			if (a->has_exec)
				CMPF(exec);
		}
#undef CMPF
		if (!named_sm_tx[n])
			for (ntx[n] = 0; ntx[n] < w->txn; ntx[n]++)
				wtx[n][ntx[n]] = w->tx[(w->txh + ntx[n]) % (2 * PIO_FIFO)];
		if (!named_sm_rx[n])
			for (nrx[n] = 0; nrx[n] < w->rxn; nrx[n]++)
				wrx[n][nrx[n]] = w->rx[(w->rxh + nrx[n]) % (2 * PIO_FIFO)];
		if (!fifo_eq(a->tx, a->txh, a->txn, wtx[n], ntx[n]))
			fail(t, line, "%stx differs (%d words, want %d)", p, a->txn, ntx[n]);
		if (!fifo_eq(a->rx, a->rxh, a->rxn, wrx[n], nrx[n]))
			fail(t, line, "%srx differs (%d words, want %d)", p, a->rxn, nrx[n]);
	}
	t->base = t->c;
}

static int run_table(const char *path)
{
	FILE *f = fopen(path, "r");
	if (!f) {
		fprintf(stderr, "cannot open %s\n", path);
		check_failures++;
		return 0;
	}
	char line[512];
	int lineno = 0, count = 0;
	struct test t;
	memset(&t, 0, sizeof t);
	t.file = path;
	int open = 0;
	while (fgets(line, sizeof line, f)) {
		lineno++;
		char *nl = strchr(line, '\n');
		if (nl)
			*nl = '\0';
		char *p = line;
		while (*p == ' ' || *p == '\t')
			p++;
		if (!*p || *p == '#')
			continue;
		char *toks[48] = {0};
		int ntoks = 0;
		char copy[512];
		snprintf(copy, sizeof copy, "%s", p);
		for (char *tk = strtok(p, " \t"); tk && ntoks < 48; tk = strtok(NULL, " \t"))
			toks[ntoks++] = tk;
		if (!strcmp(toks[0], "test")) {
			memset(&t, 0, sizeof t);
			t.file = path;
			t.line = lineno;
			snprintf(t.name, sizeof t.name, "%s", ntoks > 1 ? toks[1] : "?");
			pio_core_reset(&t.c);
			open = 1;
			count++;
		} else if (!open) {
			fprintf(stderr, "%s:%d: a statement before any test\n", path, lineno);
			check_failures++;
		} else if (!strcmp(toks[0], "code") || !strcmp(toks[0], "mem")) {
			int at = !strcmp(toks[0], "mem");
			if (ntoks < 2 + at) {
				fail(&t, lineno, "%s needs a word", toks[0]);
				continue;
			}
			unsigned addr = at ? (unsigned)strtoul(toks[1], NULL, 0) : t.c.sm[t.sm].pc;
			uint16_t w = (uint16_t)strtoul(toks[1 + at], NULL, 16);
			t.c.imem[addr & 31] = w;
			/* the rest of the line: the text the disassembler must print */
			const char *text = copy;
			for (int k = 0; k < 2 + at; k++) {
				text += strcspn(text, " \t");
				text += strspn(text, " \t");
			}
			if (*text) {
				char buf[64];
				const struct pio_sm *m = &t.c.sm[t.sm];
				pio_disasm(w, m->pinctrl, m->execctrl, buf, sizeof buf);
				if (strcmp(buf, text))
					fail(&t, lineno, "the disassembler prints \"%s\"", buf);
			}
		} else if (!strcmp(toks[0], "set")) {
			for (int k = 1; k < ntoks; k++)
				if (apply_set(&t, lineno, toks[k]) != 0)
					fail(&t, lineno, "bad set %s", toks[k]);
		} else if (!strcmp(toks[0], "run")) {
			run(&t, ntoks > 1 ? atoi(toks[1]) : 0);
		} else if (!strcmp(toks[0], "want")) {
			check_want(&t, lineno, toks + 1, ntoks - 1);
		} else {
			fprintf(stderr, "%s:%d: unknown statement %s\n", path, lineno, toks[0]);
			check_failures++;
		}
	}
	fclose(f);
	return count;
}

/* The divider arithmetic of docs/sim_pio.md §6, without the simulator:
 * tick j of 15.625 at floor(15.625 j), and the disassembler's corners. */
static void test_misc(void)
{
	char buf[64];
	pio_disasm(0x6221, 1u << 29, 0, buf, sizeof buf);
	CHECK(!strcmp(buf, "out x, 1 side 0 [2]"));
	pio_disasm(0x1123, 1u << 29, 0, buf, sizeof buf);
	CHECK(!strcmp(buf, "jmp !x, 3 side 1 [1]"));
	pio_disasm(0x1400, 1u << 29, 0, buf, sizeof buf);
	CHECK(!strcmp(buf, "jmp 0 side 1 [4]"));
	pio_disasm(0xa442, 1u << 29, 0, buf, sizeof buf);
	CHECK(!strcmp(buf, "nop side 0 [4]"));
	pio_disasm(0x8001, 0, 0, buf, sizeof buf);
	CHECK(!strcmp(buf, ".word 0x8001"));
	CHECK(pio_irq_index(0x10, 3) == 3);
	CHECK(pio_irq_index(0x16, 3) == 5);   /* 4 | (2 + 3) % 4 */
	CHECK(pio_irq_index(0x07, 2) == 7);
	struct pio_core c;
	pio_core_reset(&c);
	CHECK(pio_core_fstat(&c) == 0x0F000F00u);
	CHECK(pio_core_dreq(&c) == 0x0F);
	CHECK(pio_core_intr(&c) == 0xF0);
	for (int k = 0; k < 4; k++)
		CHECK(pio_tx_push(&c, 1, (uint32_t)k) == 0);
	CHECK(pio_tx_push(&c, 1, 9) == -1);
	CHECK(c.fdebug == 1u << 17);
	CHECK(pio_core_flevel(&c) == 4u << 8);
	uint32_t v;
	CHECK(pio_rx_pop(&c, 2, &v) == -1 && v == 0 && (c.fdebug & 1u << 10));
	CHECK(pio_core_fstat(&c) == 0x0D020F00u);
}

/* ---- the model on a machine of its own (docs/sim_pio.md §2, §6, §8) ---- */

static int dreq_seen[16], dreq_calls;

static void on_dreq(void *ctx, int dreq, int level)
{
	(void)ctx;
	if (dreq >= 0 && dreq < 16)
		dreq_seen[dreq] = level;
	dreq_calls++;
}

static uint32_t rd(struct cms_periph *p, uint32_t off)
{
	uint32_t v = 0xDEADBEEF;
	CHECK(p->ops->read(p, off, 4, &v) == 0);
	return v;
}

static void wr(struct cms_periph *p, uint32_t off, uint32_t v)
{
	CHECK(p->ops->write(p, off, 4, v) == 0);
}

/* A 1 MHz machine with one PIO block (no clocks: clk_sys is the time
 * base) and a core spinning in `b .`. */
static struct cms *pio_machine(arena *a, struct cms_periph **pio)
{
	struct cm_machine m;
	memset(&m, 0, sizeof m);
	snprintf(m.name, sizeof m.name, "pio-test");
	m.arch = CM_V6M;
	m.ncores = 1;
	m.prio_bits = 2;
	m.nirqs = 32;
	m.clock_hz = 1000000;
	m.boot = 0x10000000;
	m.cpuid = 0x410CC601;
	m.nregions = 3;
	m.regions[0] = (struct cm_region){"flash", 0x10000000, 0x10000, CM_MEM_ROM, 1, 2, 0, 0, 0, 0, 0};
	m.regions[1] = (struct cm_region){"sram", 0x20000000, 0x8000, CM_MEM_RAM, 1, 2, 0, 0, 0, 0, 0};
	m.regions[2] = (struct cm_region){"pio", 0x50200000, 0x4000, CM_MEM_PERIPH, 0, 2, 0, 0, 0, 0, 0};
	m.nperiphs = 1;
	struct cm_periph_cfg *c = &m.periphs[0];
	snprintf(c->kind, sizeof c->kind, "pio");
	snprintf(c->name, sizeof c->name, "PIO0");
	c->base = 0x50200000;
	c->size = 0x4000;
	c->nparams = 2;
	c->params[0] = (struct cm_param){"irq", 7};
	c->params[1] = (struct cm_param){"dreq", 8};
	m.npins = 8;
	for (int p = 0; p < 8; p++)
		snprintf(m.pin_names[p], sizeof m.pin_names[p], "P%d", p);
	struct cms *s = cms_new(a, &m);
	CHECK(s != NULL);
	if (!s)
		return NULL;
	static const uint8_t vec[8] = {0x00, 0x10, 0x00, 0x20, 0x01, 0x01, 0x00, 0x10};
	static const uint8_t spin[2] = {0xFE, 0xE7};   /* b . */
	CHECK(cms_load_bytes(s, 0x10000000, vec, sizeof vec) == 0);
	CHECK(cms_load_bytes(s, 0x10000100, spin, sizeof spin) == 0);
	CHECK(cms_reset(s) == 0);
	*pio = cms_find_periph(s, "pio", 0);
	CHECK(*pio != NULL);
	return s;
}

static void test_model(void)
{
	arena a0 = {0}, *a = &a0;
	struct cms_periph *p = NULL;
	struct cms *s = pio_machine(a, &p);
	if (!s || !p) {
		arena_free(a);
		return;
	}
	/* the DREQ lines: TX0..3 then RX0..3 from the block's dreq, 8 */
	cms_pio_on_dreq(p, on_dreq, NULL);
	CHECK(cms_pio_dreq(p) == 0x0F);
	CHECK(rd(p, 0x044) == 0x00200404);   /* DBG_CFGINFO */
	/* pull block; mov isr, ~osr; push block (wrap 2 -> 0) */
	wr(p, 0x048, 0x80a0);
	wr(p, 0x04c, 0xa0cf);
	wr(p, 0x050, 0x8020);
	wr(p, 0x0cc, 2u << 12);
	CHECK(rd(p, 0x0d8) == 0x80a0);       /* SM0_INSTR reads INSTR_MEM[PC] */
	wr(p, 0x000, 0x101);                 /* enable 0, restart its divider */
	CHECK(rd(p, 0x000) == 1);
	CHECK(cms_pio_core(p)->en == 1);
	for (int k = 0; k < 4; k++)
		wr(p, 0x010, 0x0F0F0F00u + (uint32_t)k);
	CHECK(dreq_seen[8] == 0);            /* TX0 full: its line low */
	CHECK((rd(p, 0x004) >> 16 & 1) == 1);
	cms_set_until(s, 20);
	cms_run(s);
	/* 3 ticks a word at CLKDIV 1, the RX FIFO 4 deep: all four through */
	CHECK(dreq_seen[8] == 1 && dreq_seen[12] == 1);
	CHECK(rd(p, 0x00c) == 0x40);         /* FLEVEL: RX0 4 */
	CHECK(rd(p, 0x020) == 0xF0F0F0FFu);
	CHECK(rd(p, 0x128) == 0xF1);         /* INTR: RX0 not empty, all TX not full */
	wr(p, 0x12c, 1);                     /* IRQ0_INTE: SM0_RXNEMPTY */
	CHECK(rd(p, 0x134) == 1);
	CHECK(dreq_calls == 3);   /* TX0 down at the fourth word, up at the first pull; RX0 up */
	arena_free(a);
	/* A fresh machine (a run ends for good): CLKDIV 2.5 restarted at time 0,
	 * the j-th tick at floor(2.5 j); the run takes those before 100:
	 * floor(2.5 j) < 100, j <= 39. */
	s = pio_machine(a, &p);
	if (!s || !p) {
		arena_free(a);
		return;
	}
	wr(p, 0x048, 0x0000);                /* jmp 0 */
	wr(p, 0x0c8, (2u << 16) | (128u << 8));
	wr(p, 0x000, 0x101);
	cms_set_until(s, 100);
	cms_run(s);
	CHECK(cms_pio_core(p)->sm[0].executed == 39);
	CHECK(rd(p, 0x0c8) == 0x00028000u);
	/* SMn regs and the aliases: set SIDE_EN through +0x2000, clear it through +0x3000 */
	CHECK(p->ops->write(p, 0x20cc, 4, 1u << 30) == 0);
	CHECK(rd(p, 0x0cc) == (0x0001f000u | 1u << 30));
	CHECK(p->ops->write(p, 0x30cc, 4, 1u << 30) == 0);
	CHECK(rd(p, 0x0cc) == 0x0001f000u);
	CHECK(p->ops->write(p, 0x0d0, 1, 0x00) == 0);   /* a byte store is replicated */
	CHECK(rd(p, 0x0d0) == 0);
	uint32_t v = 0;
	CHECK(p->ops->read(p, 0x0c9, 1, &v) == 0 && v == 0x80);   /* a narrow load: its lane */
	CHECK(p->ops->reg_name(p, 0x0f4) != NULL && !strcmp(p->ops->reg_name(p, 0x0f4), "SM1_PINCTRL"));
	CHECK(!strcmp(p->ops->reg_name(p, 0x13c), "IRQ1_INTF"));
	arena_free(a);
}

/* The PIO engine's dumps (docs/program.md §12.5) against pio_disasm: in a
 * `mote check --programs` golden, each word line under a `  pio:` line
 * (`    NN  hhhh  TEXT`, a `    ; wrap` comment after it) must be the
 * text pio_disasm gives for the word, with the side-set the `pio:` line
 * states. Returns the number of words compared. */
static int check_dump(const char *path)
{
	FILE *f = fopen(path, "r");
	if (!f) {
		fprintf(stderr, "%s: cannot open\n", path);
		check_failures++;
		return 0;
	}
	char line[512];
	int n = 0, in = 0, lineno = 0;
	uint32_t pinctrl = 0, execctrl = 0;
	while (fgets(line, sizeof line, f)) {
		lineno++;
		line[strcspn(line, "\n")] = 0;
		if (!strncmp(line, "  pio: ", 7)) {
			const char *ss = strstr(line, "side-set ");
			unsigned cnt = ss ? (unsigned)atoi(ss + 9) : 0;
			int opt = ss && strstr(ss, " opt") != NULL;
			pinctrl = (uint32_t)(cnt + (unsigned)opt) << 29;
			execctrl = opt ? 1u << 30 : 0;
			in = 1;
			continue;
		}
		unsigned idx, w;
		char text[256];
		if (in && strlen(line) > 14 && !strncmp(line, "    ", 4) && line[6] == ' ' &&
		    line[7] == ' ' && line[12] == ' ' && line[13] == ' ' &&
		    sscanf(line, " %u %4x %255[^\n]", &idx, &w, text) == 3) {
			char *c = strstr(text, "    ; wrap");
			if (c)
				*c = 0;
			char want[64];
			pio_disasm((uint16_t)w, pinctrl, execctrl, want, sizeof want);
			if (strcmp(want, text)) {
				fprintf(stderr, "%s:%d: word %04x is '%s' in the dump, pio_disasm says '%s'\n",
					path, lineno, w, text, want);
				check_failures++;
			}
			n++;
			continue;
		}
		in = 0;
	}
	fclose(f);
	return n;
}

int main(int argc, char **argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: test_sim_pio test/sim/pio/pio.txt [GOLDEN.expected...]\n");
		return 2;
	}
	int n = run_table(argv[1]);
	CHECK(n >= 40);
	int words = 0;
	for (int i = 2; i < argc; i++)
		words += check_dump(argv[i]);
	CHECK(argc == 2 || words >= 50);
	test_misc();
	test_model();
	return CHECK_DONE();
}
