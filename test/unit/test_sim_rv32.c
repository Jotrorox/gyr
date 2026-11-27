/* Unit tests of the RV32 simulator (docs/sim_rv32.md §11): the
 * single-instruction table test/sim/rv32/isa.txt, the decoder against the
 * cycle tables of §3.3 and every compressed encoding against its base
 * form, the machine record's RV32 statements, the memory's costs, the API
 * later tasks use, and one Hazard3 beside one Cortex-M33 over one bus.
 *
 * usage: test_sim_rv32 test/sim/rv32/isa.txt */

#include "check.h"
#include "diag.h"
#include "sim_rv32.h"

#include <stdlib.h>
#include <string.h>

#define MAX_CODE 8
#define MAX_ASSIGN 24
#define ORG 0x10000100u
#define SRAM 0x20000000u
#define SRAM_SIZE 0x8000u
#define HANDLER 0x10000800u
#define MATRIX 0x600C2000u

struct assign {
	char what[16];   /* a register, pc, a CSR's name, resv, csr[, irq, pulse, io[, [, h[, b[,
			    cycles, traps, stop, asleep */
	uint32_t addr;
	uint64_t v;
};

struct isa_test {
	char name[64];
	int line;
	uint32_t org;
	uint8_t code[4 * MAX_CODE];
	uint32_t nbytes;
	uint32_t code_at[MAX_CODE + 1];
	uint32_t enc[MAX_CODE];
	char text[MAX_CODE][48];
	uint32_t ncode;
	struct assign set[MAX_ASSIGN], want[MAX_ASSIGN];
	int nset, nwant;
	int run;
	unsigned flags;
	int irqc, timing;
	int pmp, grain, napot, mtval;   /* the PMP and mtval (docs/sim_rv32.md §5.1) */
};

/* The test machine of test/sim/rv32/hazard3.machine, written out, with
 * the core's flags, controller and cycle table a test names; the
 * ESP32-C3's has its interrupt matrix. */
static void machine(struct cm_machine *m, unsigned flags, int irqc, int timing)
{
	memset(m, 0, sizeof *m);
	snprintf(m->name, sizeof m->name, "rv32-test");
	m->ncores = 1;
	m->rv[0] = (uint8_t)flags;
	m->rv_irqc = (uint8_t)irqc;
	m->rv_timing = (uint8_t)timing;
	m->nirqs = irqc == RV_IRQC_C3 ? 62 : 52;
	m->prio_bits = 2;
	m->clock_hz = 1000000;
	m->boot = 0x10000000;
	m->nregions = 3;
	m->regions[0] = (struct cm_region){"flash", 0x10000000, 0x10000, CM_MEM_ROM, 1, 2, 0, 0, 0, 0, 0};
	m->regions[1] = (struct cm_region){"sram", SRAM, SRAM_SIZE, CM_MEM_RAM, 1, 2, 0, 0, 0, 0, 0};
	m->regions[2] = (struct cm_region){"io", 0x40000000, 0x100, CM_MEM_PERIPH, 0, 2, 0, 0, 0, 0, 0};
	m->nperiphs = 1;
	snprintf(m->periphs[0].kind, sizeof m->periphs[0].kind, "testio");
	snprintf(m->periphs[0].name, sizeof m->periphs[0].name, "io");
	m->periphs[0].base = 0x40000000;
	m->periphs[0].size = 0x100;
	m->periphs[0].nparams = 1;
	snprintf(m->periphs[0].params[0].key, sizeof m->periphs[0].params[0].key, "irq");
	m->periphs[0].params[0].value = 5;
	if (irqc == RV_IRQC_C3) {
		m->regions[3] = (struct cm_region){"intmatrix", MATRIX, 0x800, CM_MEM_PERIPH, 0, 2, 0, 0, 0, 1, 0};
		m->nregions = 4;
		m->nperiphs = 2;
		snprintf(m->periphs[1].kind, sizeof m->periphs[1].kind, "intmatrix");
		snprintf(m->periphs[1].name, sizeof m->periphs[1].name, "intmatrix");
		m->periphs[1].base = MATRIX;
		m->periphs[1].size = 0x800;
	}
	m->npins = 8;
	for (int p = 0; p < 8; p++)
		snprintf(m->pin_names[p], sizeof m->pin_names[p], "P%d", p);
}

static void hazard3(struct cm_machine *m)
{
	machine(m, RV_ON | RV_ZB, RV_IRQC_XH3IRQ, RV_TIMING_HAZARD3);
}

static int parse_assign(char *tok, struct assign *a)
{
	char *eq = strchr(tok, '=');
	if (!eq)
		return -1;
	*eq = '\0';
	memset(a, 0, sizeof *a);
	char *br = strchr(tok, '[');
	if (br) {
		snprintf(a->what, sizeof a->what, "%.*s[", (int)(br - tok), tok);
		a->addr = (uint32_t)strtoul(br + 1, NULL, 0);
	} else {
		snprintf(a->what, sizeof a->what, "%s", tok);
	}
	if (!strcmp(a->what, "stop")) {
		a->v = !strcmp(eq + 1, "break") ? CMS_STOP_BREAK : !strcmp(eq + 1, "error")
		     ? CMS_STOP_ERROR : 99;
		return a->v == 99 ? -1 : 0;
	}
	char *end;
	a->v = strtoull(eq + 1, &end, 0);
	return *end ? -1 : 0;
}

/* The registers a test sets and compares by name: x1..x31 by number or
 * ABI name, then these, in the order of the comparison array. */
static const struct { const char *n; int r; } reg_tab[] = {
	{"mstatus", RVS_R_MSTATUS}, {"mie", RVS_R_MIE}, {"mtvec", RVS_R_MTVEC},
	{"mscratch", RVS_R_MSCRATCH}, {"mepc", RVS_R_MEPC}, {"mcause", RVS_R_MCAUSE},
	{"meicontext", RVS_R_MEICONTEXT}, {"resv", RVS_R_RESERVATION},
};
#define NREGS (sizeof reg_tab / sizeof reg_tab[0])
enum { V_TRAPS = 32 + (int)NREGS, V__N };

/* A name's RVS_R_* number (also pc and mip, which are set only), or -1. */
static int reg_index(const char *w)
{
	if (w[0] == 'x' && w[1] >= '0' && w[1] <= '9')
		return atoi(w + 1) < 32 ? atoi(w + 1) : -1;
	for (unsigned k = 0; k < 32; k++)
		if (!strcmp(w, rv_reg_name(k)))
			return (int)k;
	if (!strcmp(w, "pc"))
		return RVS_R_PC;
	if (!strcmp(w, "mip"))
		return RVS_R_MIP;
	for (size_t k = 0; k < NREGS; k++)
		if (!strcmp(w, reg_tab[k].n))
			return reg_tab[k].r;
	return -1;
}

/* The index of a name in the comparison array, or -1. */
static int v_index(const char *w)
{
	int r = reg_index(w);
	if (r >= 0 && r < 32)
		return r;
	for (size_t k = 0; k < NREGS; k++)
		if (!strcmp(w, reg_tab[k].n))
			return 32 + (int)k;
	return !strcmp(w, "traps") ? V_TRAPS : -1;
}

static const char *v_name(int k)
{
	return k < 32 ? rv_reg_name((unsigned)k) : k == V_TRAPS ? "traps" : reg_tab[k - 32].n;
}

static void read_regs(const struct cms *s, uint32_t *v)
{
	for (int k = 0; k < 32; k++)
		v[k] = rvs_reg(s, 0, k);
	for (size_t k = 0; k < NREGS; k++)
		v[32 + k] = rvs_reg(s, 0, reg_tab[k].r);
	v[V_TRAPS] = (uint32_t)rvs_traps(s, 0);
}

static void put(uint8_t *mem, const struct assign *a)
{
	unsigned n = a->what[0] == 'b' ? 1 : a->what[0] == 'h' ? 2 : 4;
	for (unsigned k = 0; k < n; k++)
		mem[a->addr - SRAM + k] = (uint8_t)(a->v >> (8 * k));
}

static const struct assign *find(const struct isa_test *t, const char *what)
{
	for (int k = 0; k < t->nwant; k++)
		if (!strcmp(t->want[k].what, what))
			return &t->want[k];
	return NULL;
}

static int is_mem(const char *what)
{
	return !strcmp(what, "[") || !strcmp(what, "h[") || !strcmp(what, "b[");
}

static int run_test(const struct isa_test *t, const char *file)
{
	int fails = check_failures;
	diag_reset();
#define FAIL(...) do { fprintf(stderr, "%s:%d: %s: ", file, t->line, t->name); \
	fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); check_failures++; } while (0)
	for (uint32_t c = 0; c < t->ncode; c++) {
		struct rv_insn i;
		char got[80];
		rv_decode(t->enc[c], &i);
		rv_text_line(&i, t->code_at[c], got, sizeof got);
		if (strcmp(got, t->text[c]))
			FAIL("code line %u disassembles to '%s', not '%s'", c + 1, got, t->text[c]);
		if (i.size != t->code_at[c + 1] - t->code_at[c])
			FAIL("code line %u decodes to %u bytes", c + 1, i.size);
	}
	struct cm_machine m;
	machine(&m, t->flags, t->irqc, t->timing);
	m.rv_pmp = (uint8_t)t->pmp;
	m.rv_pmp_grain = (uint8_t)t->grain;
	m.rv_pmp_napot = (uint8_t)t->napot;
	m.rv_mtval = (uint8_t)t->mtval;
	arena a = {0};
	struct cms *s = cms_new(&a, &m);
	CHECK(s != NULL);
	if (!s)
		return 0;
	CHECK(cms_load_bytes(s, t->org, t->code, t->nbytes) == 0);
	CHECK(cms_reset(s) == 0);
	rvs_set_reg(s, 0, RVS_R_PC, ORG);
	rvs_set_reg(s, 0, RVS_R_MTVEC, HANDLER | (t->irqc == RV_IRQC_C3 ? 1u : 0u));
	for (int k = 0; k < t->nset; k++) {
		const struct assign *x = &t->set[k];
		int r = reg_index(x->what);
		uint32_t v = (uint32_t)x->v;
		char why[128];
		if (r >= 0)
			rvs_set_reg(s, 0, r, v);
		else if (!strcmp(x->what, "csr[")) {
			if (rvs_csr_write(s, 0, x->addr, v) != 0)
				FAIL("csr[0x%x] cannot be written", (unsigned)x->addr);
		} else if (!strcmp(x->what, "irq"))
			cms_irq_level(s, (int)v, 1);
		else if (!strcmp(x->what, "pulse"))
			cms_irq_pulse(s, (int)v);
		else if (!strcmp(x->what, "io[")) {
			if (cms_bus_access(s, 1, x->addr, 4, &v, why, sizeof why) != 0)
				FAIL("io[0x%08x]: %s", (unsigned)x->addr, why);
		} else if (is_mem(x->what)) {
			unsigned n = x->what[0] == 'b' ? 1 : x->what[0] == 'h' ? 2 : 4;
			for (unsigned b = 0; b < n; b++)
				CHECK(cms_poke(s, x->addr + b, (uint8_t)(x->v >> (8 * b))) == 0);
		} else
			FAIL("'%s' cannot be set", x->what);
	}
	uint32_t want[V__N], got[V__N];
	read_regs(s, want);
	uint8_t *wmem = malloc(SRAM_SIZE);
	for (uint32_t k = 0; k < SRAM_SIZE; k++)
		wmem[k] = cms_peek(s, SRAM + k);
	for (int k = 0; k < t->nwant; k++) {
		const struct assign *x = &t->want[k];
		int vi = v_index(x->what);
		if (vi >= 0)
			want[vi] = (uint32_t)x->v;
		else if (is_mem(x->what)) {
			if (x->addr >= SRAM && x->addr < SRAM + SRAM_SIZE)
				put(wmem, x);
			else
				FAIL("want %s0x%08x: not in the SRAM", x->what, (unsigned)x->addr);
		} else if (strcmp(x->what, "pc") && strcmp(x->what, "cycles") && strcmp(x->what, "stop") &&
			   strcmp(x->what, "asleep") && strcmp(x->what, "csr[")) {
			FAIL("'%s' cannot be wanted", x->what);
		}
	}
	for (int k = 0; k < t->run && cms_step(s) == CMS_RUNNING; k++)
		;
	const struct assign *stop = find(t, "stop"), *pc = find(t, "pc"), *cyc = find(t, "cycles"),
			    *sl = find(t, "asleep");
	if (!cyc)
		FAIL("a want must give cycles");
	enum cms_stop expect_stop = stop ? (enum cms_stop)stop->v : CMS_RUNNING;
	if (cms_stopped(s) != expect_stop)
		FAIL("stopped %d, expected %d", cms_stopped(s), expect_stop);
	uint32_t idx = (uint32_t)t->run - (stop ? 1u : 0u);
	uint32_t want_pc = pc ? (uint32_t)pc->v : t->code_at[idx < t->ncode ? idx : t->ncode];
	if (rvs_reg(s, 0, RVS_R_PC) != want_pc)
		FAIL("pc 0x%08x, expected 0x%08x", rvs_reg(s, 0, RVS_R_PC), want_pc);
	if (cyc && cms_cycles(s, 0) != cyc->v)
		FAIL("%llu cycles, expected %llu", (unsigned long long)cms_cycles(s, 0),
		     (unsigned long long)cyc->v);
	if (cms_asleep_now(s, 0) != (sl ? (int)sl->v : 0))
		FAIL("%s, expected %s", cms_asleep_now(s, 0) ? "asleep" : "awake",
		     sl && sl->v ? "asleep" : "awake");
	read_regs(s, got);
	for (int k = 0; k < V__N; k++)
		if (got[k] != want[k])
			FAIL("%s is 0x%08x, expected 0x%08x", v_name(k), got[k], want[k]);
	for (int k = 0; k < t->nwant; k++) {
		uint32_t v = 0;
		if (strcmp(t->want[k].what, "csr["))
			continue;
		if (rvs_csr_read(s, 0, t->want[k].addr, &v) != 0 || v != (uint32_t)t->want[k].v)
			FAIL("csr[0x%x] is 0x%08x, expected 0x%08x", (unsigned)t->want[k].addr, v,
			     (uint32_t)t->want[k].v);
	}
	int shown = 0;
	for (uint32_t k = 0; k < SRAM_SIZE; k++) {
		uint8_t b = cms_peek(s, SRAM + k);
		if (b != wmem[k] && shown++ < 4)
			FAIL("byte 0x%08x is 0x%02x, expected 0x%02x", SRAM + k, b, wmem[k]);
	}
	free(wmem);
	arena_free(&a);
#undef FAIL
	return check_failures == fails;
}

static void set_machine(struct isa_test *t, char *words)
{
	for (char *w = strtok(words, " "); w; w = strtok(NULL, " ")) {
		if (!strcmp(w, "e"))
			t->flags |= RV_E;
		else if (!strcmp(w, "no_a"))
			t->flags |= RV_NO_A;
		else if (!strcmp(w, "no_m"))
			t->flags |= RV_NO_M;
		else if (!strcmp(w, "nozb"))
			t->flags &= ~(unsigned)RV_ZB;
		else if (!strcmp(w, "none"))
			t->irqc = RV_IRQC_NONE;
		else if (!strcmp(w, "pmp16"))   /* the C3's PMP: 16 entries, granule 4, TOR */
			t->pmp = 16, t->grain = 0, t->napot = 0;
		else if (!strcmp(w, "pmp8"))    /* the RP2350's Hazard3: 8 entries, granule 32, NAPOT only */
			t->pmp = 8, t->grain = 3, t->napot = 1;
		else if (!strcmp(w, "mtval"))
			t->mtval = 1;
		else if (!strcmp(w, "c3")) {
			t->flags = RV_ON | RV_NO_A;
			t->irqc = RV_IRQC_C3;
			t->timing = RV_TIMING_C3;
		} else {
			fprintf(stderr, "line %d: unknown machine word '%s'\n", t->line, w);
			check_failures++;
		}
	}
}

static int run_table(const char *path)
{
	FILE *f = fopen(path, "r");
	if (!f) {
		fprintf(stderr, "test_sim_rv32: cannot open %s\n", path);
		return -1;
	}
	char line[512];
	int lineno = 0, ntests = 0, passed = 0, have = 0;
	static struct isa_test t;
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
			t.org = ORG;
			t.code_at[0] = ORG;
			t.flags = RV_ON | RV_ZB;
			t.irqc = RV_IRQC_XH3IRQ;
			t.timing = RV_TIMING_HAZARD3;
			have = 1;
			continue;
		}
		if (!line[0] || line[0] == '#')
			continue;
		char *rest = strchr(line, ' ');
		if (!have || !rest) {
			fprintf(stderr, "%s:%d: malformed line\n", path, lineno);
			check_failures++;
			continue;
		}
		*rest++ = '\0';
		if (!strcmp(line, "org")) {
			t.org = (uint32_t)strtoul(rest, NULL, 0);
			t.code_at[0] = t.org;
		} else if (!strcmp(line, "machine")) {
			set_machine(&t, rest);
		} else if (!strcmp(line, "run")) {
			t.run = atoi(rest);
		} else if (!strcmp(line, "code")) {
			if (t.ncode == MAX_CODE) {
				fprintf(stderr, "%s:%d: more than %d code lines\n", path, lineno, MAX_CODE);
				check_failures++;
				continue;
			}
			/* ENC TEXT: four hex digits are a compressed instruction */
			char *end;
			uint32_t enc = (uint32_t)strtoul(rest, &end, 16);
			unsigned size = end - rest == 4 ? 2 : 4;
			t.enc[t.ncode] = enc;
			for (unsigned b = 0; b < size; b++)
				t.code[t.nbytes++] = (uint8_t)(enc >> (8 * b));
			while (*end == ' ')
				end++;
			snprintf(t.text[t.ncode], sizeof t.text[0], "%s", end);
			t.ncode++;
			t.code_at[t.ncode] = t.org + t.nbytes;
		} else if (!strcmp(line, "set") || !strcmp(line, "want")) {
			int isset = line[0] == 's';
			for (char *tok = strtok(rest, " "); tok; tok = strtok(NULL, " ")) {
				struct assign *x = isset ? &t.set[t.nset] : &t.want[t.nwant];
				if ((isset ? t.nset : t.nwant) == MAX_ASSIGN || parse_assign(tok, x) != 0) {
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

/* docs/sim_rv32.md §3.3, restated: the least and most cycles of each kind
 * on Hazard3 and on the ESP32-C3's core. */
static void test_cycle_table(void)
{
	static const struct { uint32_t enc; unsigned h3, h3max, c3, c3max; } c[] = {
		{0x00158513, 1, 1, 1, 1},     /* addi */
		{0x00c58533, 1, 1, 1, 1},     /* add */
		{0xfffff537, 1, 1, 1, 1},     /* lui */
		{0x0005a503, 1, 1, 2, 2},     /* lw: the bubble is its user's */
		{0x00a5a023, 1, 1, 1, 1},     /* sw */
		{0x010000ef, 2, 3, 3, 3},     /* jal */
		{0x00008067, 2, 3, 3, 3},     /* jalr */
		{0x00b50463, 1, 3, 1, 3},     /* beq: predicted; mispredicted to 4n + 2 */
		{0x02c58533, 1, 1, 2, 2},     /* mul */
		{0x02c59533, 1, 1, 2, 2},     /* mulh */
		{0x02c5c533, 18, 19, 34, 34}, /* div */
		{0x02c5d533, 18, 18, 34, 34}, /* divu */
		{0x02c5e533, 18, 19, 34, 34}, /* rem */
		{0x02c5f533, 18, 18, 34, 34}, /* remu */
		{0x1005a52f, 1, 1, 1, 1},     /* lr.w */
		{0x18c5a52f, 1, 1, 1, 1},     /* sc.w */
		{0x08c5a52f, 4, 4, 1, 1},     /* amoswap.w (the C3 has none) */
		{0x20c5a533, 1, 1, 1, 1},     /* sh1add */
		{0x60059513, 1, 1, 1, 1},     /* clz */
		{0x30059573, 1, 1, 1, 1},     /* csrrw */
		{0x30200073, 2, 3, 3, 3},     /* mret */
		{0x10500073, 1, 1, 1, 1},     /* wfi */
		{0x00000073, 0, 0, 0, 0},     /* ecall: its entry is counted */
		{0x8082, 2, 3, 3, 3},         /* c.jr ra */
		{0x4515, 1, 1, 1, 1},         /* c.li */
		{0x41c8, 1, 1, 2, 2},         /* c.lw */
	};
	struct rv_insn i;
	for (size_t k = 0; k < sizeof c / sizeof c[0]; k++) {
		CHECK(rv_decode(c[k].enc, &i) > 0);
		CHECK(rv_cycles(&i, RV_TIMING_HAZARD3) == c[k].h3);
		CHECK(rv_cycles_max(&i, RV_TIMING_HAZARD3) == c[k].h3max);
		CHECK(rv_cycles(&i, RV_TIMING_C3) == c[k].c3);
		CHECK(rv_cycles_max(&i, RV_TIMING_C3) == c[k].c3max);
	}
	CHECK(rv_trap_cycles(RV_TIMING_HAZARD3) == 3 && rv_trap_cycles(RV_TIMING_C3) == 4);
	/* a store's data is no early use; its address is */
	CHECK(rv_decode(0x00a5a023, &i) == 4);   /* sw a0, 0(a1) */
	CHECK(!rv_uses_early(&i, 10) && rv_uses_early(&i, 11) && !rv_uses_early(&i, 0));
	CHECK(rv_decode(0x00c58533, &i) == 4);   /* add a0, a1, a2 */
	CHECK(rv_uses_early(&i, 11) && rv_uses_early(&i, 12) && !rv_uses_early(&i, 10));
	CHECK(!strcmp(rv_op_name(RV_AMOMAXU), "amomaxu.w") && !strcmp(rv_op_name(-1), "?"));
	CHECK(rv_csr_name(RV_CSR_MEPC) != NULL && rv_csr_name(0x7C0) == NULL);
}

/* Every compressed encoding: one RV32C defines decodes to the same
 * instruction as its base form (§3.1), the others to nothing. */
static void test_compressed(void)
{
	unsigned legal = 0, forms[RVC__COUNT] = {0};
	for (uint32_t c = 0; c < 0x10000; c++) {
		struct rv_insn i, b;
		int cop = 0;
		if (rv_is32((uint16_t)c))
			continue;
		uint32_t base = rv_expand((uint16_t)c, &cop);
		int size = rv_decode(c, &i);
		if (!base) {
			CHECK(size == 0 && i.op == RV_UNDEF && i.size == 2);
			continue;
		}
		legal++;
		forms[cop]++;
		CHECK(size == 2 && i.size == 2 && i.cop == cop && i.enc == c && i.base == base);
		CHECK(rv_decode(base, &b) == 4);
		CHECK(b.op == i.op && b.rd == i.rd && b.rs1 == i.rs1 && b.rs2 == i.rs2 && b.imm == i.imm);
		CHECK(b.cop == RVC_NONE && rv_expand((uint16_t)c, NULL) == base);
		struct rv_text t;
		rv_text(&i, 0x10000000, &t);
		CHECK(t.mnem[0] == 'c' && t.mnem[1] == '.');
	}
	for (int k = 1; k < RVC__COUNT; k++)
		CHECK(forms[k] > 0);
	/* of the 2048 encodings of each quadrant's funct3: quadrant 0 has
	 * c.addi4spn but of 0 (255 x 8), c.lw and c.sw; quadrant 1 everything
	 * but c.addi16sp of 0 (1), c.lui of 0 (31 registers), the shifts by 32
	 * or more (2 x 256) and the RV64 half of the register forms (256);
	 * quadrant 2 c.slli below 32, c.lwsp to x1-x31 (31 x 64), all of 100
	 * but c.jr x0, and c.swsp */
	CHECK(legal == 255 * 8 + 2 * 2048 + (8 * 2048 - 1 - 31 - 512 - 256) + (1024 + 31 * 64 + 2047 + 2048));
	/* every 32-bit encoding decodes to something with a name or to nothing */
	for (uint32_t w = 3; w < 0x10000; w += 4)
		for (uint32_t h = 0; h < 0x10000; h += 0x0101) {
			struct rv_insn i;
			int size = rv_decode(h << 16 | w, &i);
			CHECK(i.size == 4 && (size == 4) == (i.op != RV_UNDEF));
			CHECK(strcmp(rv_op_name(i.op), "?") != 0);
		}
}

static struct cms *boot(arena *a, const struct cm_machine *m, const uint8_t *prog, uint32_t n)
{
	struct cms *s = cms_new(a, m);
	CHECK(s != NULL);
	if (!s)
		return NULL;
	CHECK(cms_load_bytes(s, ORG, prog, n) == 0);
	CHECK(cms_reset(s) == 0);
	rvs_set_reg(s, 0, RVS_R_PC, ORG);
	rvs_set_reg(s, 0, RVS_R_MTVEC, HANDLER);
	return s;
}

/* The memory's costs (§7): a cache line's first access costs its miss,
 * fetches included and each parcel in its own line; wait states add to
 * every access; a region's cost is the Cortex-M's and adds nothing. */
static void test_memory_costs(void)
{
	static const uint8_t prog[] = {
		0x01, 0x00,               /* 0x1000010c  c.nop */
		0x03, 0xa5, 0x05, 0x00,   /* 0x1000010e  lw a0, 0(a1): across two lines */
		0x23, 0xa2, 0xa5, 0x00,   /* 0x10000112  sw a0, 4(a1) */
		0x88, 0x41,               /* 0x10000116  c.lw a0, 0(a1) */
	};
	struct cm_machine m;
	hazard3(&m);
	m.regions[0].miss = 10;
	m.regions[0].line = 16;
	m.regions[1].wait = 2;
	m.regions[1].cost = 1;
	arena a = {0};
	struct cms *s = cms_new(&a, &m);
	CHECK(s != NULL);
	CHECK(cms_load_bytes(s, ORG + 0xc, prog, sizeof prog) == 0);
	CHECK(cms_reset(s) == 0);
	rvs_set_reg(s, 0, RVS_R_PC, ORG + 0xc);
	rvs_set_reg(s, 0, 11, SRAM + 0x100);
	cms_step(s);
	CHECK(cms_cycles(s, 0) == 1 + 10);                 /* the line at 0x10000100 */
	cms_step(s);
	CHECK(cms_cycles(s, 0) == 11 + 1 + 10 + 2);        /* the line at 0x10000110, the SRAM's waits */
	cms_step(s);
	CHECK(cms_cycles(s, 0) == 24 + 1 + 2);
	cms_step(s);
	CHECK(cms_cycles(s, 0) == 27 + 1 + 2);
	arena_free(&a);
}

/* The calls of sim_rv32.h (§10): the timer and software lines a model
 * holds, a CSR by its address, the watermark, a held second core started
 * with its stack, the trace, and a trap at the vector itself. */
static void test_api(void)
{
	static const uint8_t prog[] = {
		0x13, 0x01, 0x01, 0xff,   /* addi sp, sp, -16 */
		0x41, 0x01,               /* c.addi sp, 16 */
		0x23, 0x20, 0xa1, 0x00,   /* sw a0, 0(sp)   to 0x40000000: io.OUT */
		0x01, 0x00,               /* c.nop */
		0x73, 0x00, 0x00, 0x00,   /* ecall */
		0x01, 0xa0,               /* c.j . */
	};
	struct cm_machine m;
	hazard3(&m);
	m.ncores = 2;
	m.rv[1] = RV_ON | RV_E;
	arena a = {0};
	struct cms *s = boot(&a, &m, prog, sizeof prog);
	CHECK(rvs_flags(s, 0) == (RV_ON | RV_ZB) && rvs_flags(s, 1) == (RV_ON | RV_E));
	CHECK(cms_core_held(s, 1) && rvs_sp_top(s, 0) == 0xFFFFFFFFu);
	uint32_t v = 0;
	CHECK(rvs_csr_read(s, 0, RV_CSR_MHARTID, &v) == 0 && v == 0);
	CHECK(rvs_csr_read(s, 1, RV_CSR_MHARTID, &v) == 0 && v == 1);
	CHECK(rvs_csr_read(s, 0, 0x7C0, &v) != 0 && rvs_csr_write(s, 0, 0x7C0, 1) != 0);
	CHECK(rvs_csr_write(s, 0, RV_CSR_MVENDORID, 1) != 0);
	CHECK(rvs_csr_write(s, 0, RV_CSR_MSCRATCH, 0x1234) == 0 && rvs_reg(s, 0, RVS_R_MSCRATCH) == 0x1234);
	CHECK(rvs_csr_read(s, 0, RV_CSR_MISA, &v) == 0 && v == 0x40801107u);
	CHECK(rvs_csr_read(s, 1, RV_CSR_MISA, &v) == 0 && v == 0x40801015u);
	/* the lines of mip */
	rvs_irq_line(s, 0, RV_MIP_MTIP, 1);
	rvs_irq_line(s, 0, RV_MIP_MSIP | RV_MIP_MEIP, 1);
	CHECK(rvs_reg(s, 0, RVS_R_MIP) == (RV_MIP_MTIP | RV_MIP_MSIP));
	rvs_irq_line(s, 0, RV_MIP_MTIP | RV_MIP_MSIP, 0);
	rvs_irq_line(s, 5, RV_MIP_MTIP, 1);
	CHECK(rvs_reg(s, 0, RVS_R_MIP) == 0 && rvs_reg(s, 1, RVS_R_MIP) == 0);
	/* the watermark, the trace */
	rvs_set_reg(s, 0, 2, 0x20001000);
	FILE *f = tmpfile();
	CHECK(f != NULL);
	cms_set_trace(s, f);
	cms_step(s);
	cms_step(s);
	CHECK(rvs_sp_top(s, 0) == 0x20001000 && rvs_lowest_sp(s, 0) == 0x20000ff0);
	rvs_set_reg(s, 0, 2, 0x40000000);
	rvs_set_reg(s, 0, 10, 1);
	cms_step(s);
	cms_core_start(s, 1, ORG + 16, 0x20002000);
	CHECK(!cms_core_held(s, 1) && rvs_reg(s, 1, 2) == 0x20002000 && rvs_reg(s, 1, RVS_R_PC) == ORG + 16);
	CHECK(rvs_sp_top(s, 1) == 0x20002000);
	/* ecall with mtvec at the ecall itself: the core would trap forever */
	rvs_set_reg(s, 0, RVS_R_MTVEC, ORG + 12);
	while (cms_step(s) == CMS_RUNNING && cms_cycles(s, 0) < 100)
		;
	CHECK(cms_stopped(s) == CMS_STOP_ERROR);
	CHECK(rvs_traps(s, 0) == 0 && cms_cycles(s, 1) > 0);
	if (f) {
		char buf[4096];
		rewind(f);
		size_t n = fread(buf, 1, sizeof buf - 1, f);
		buf[n] = '\0';
		fclose(f);
		CHECK(strstr(buf, "addi sp, sp, -0x10") != NULL && strstr(buf, "sp=20000ff0") != NULL);
		CHECK(strstr(buf, "c.addi sp, 0x10") != NULL);
		CHECK(strstr(buf, "io.OUT=00000001") != NULL);
	}
	arena_free(&a);
	diag_reset();
}

/* The interrupt matrix's registers (§6.2): each read back, the read-only
 * ones, the offsets it has no register at, and an edge line's latch. */
static void test_matrix(void)
{
	struct cm_machine m;
	machine(&m, RV_ON | RV_NO_A, RV_IRQC_C3, RV_TIMING_C3);
	arena a = {0};
	struct cms *s = cms_new(&a, &m);
	CHECK(s != NULL);
	CHECK(cms_reset(s) == 0);
	char why[128];
	uint32_t v;
#define RD(off) (v = 0xdeadbeef, cms_bus_access(s, 0, MATRIX + (off), 4, &v, why, sizeof why) == 0 ? v : 0xbad)
#define WR(off, x) (v = (x), cms_bus_access(s, 1, MATRIX + (off), 4, &v, why, sizeof why))
	CHECK(RD(0x100) == 1 && RD(0x7fc) == 0x02007210u);        /* the clock gate, the date */
	CHECK(WR(0x0f4, 0xff) == 0 && RD(0x0f4) == 31);            /* the last source's map: 5 bits */
	CHECK(WR(0x190, 0xff) == 0 && RD(0x190) == 15);            /* CPU_INT_PRI_31: 4 bits */
	CHECK(WR(0x194, 0x17) == 0 && RD(0x194) == 7);
	CHECK(WR(0x104, 0x80000002u) == 0 && RD(0x104) == 0x80000002u);
	CHECK(WR(0x100, 0) == 0 && RD(0x100) == 0);
	CHECK(WR(0x0f8, 1) == 0 && WR(0x0fc, 1) == 0 && WR(0x110, 1) == 0 && WR(0x7fc, 1) == 0);
	CHECK(RD(0x0f8) == 0 && RD(0x0fc) == 0 && RD(0x110) == 0);
	CHECK(WR(0x198, 0) != 0 && WR(0x700, 0) != 0);            /* no register there */
	v = 0;
	CHECK(cms_bus_access(s, 0, MATRIX + 0x198, 4, &v, why, sizeof why) != 0);
	CHECK(cms_bus_access(s, 0, MATRIX + 0x104, 2, &v, why, sizeof why) != 0);   /* words only */
	CHECK(cms_bus_access(s, 1, MATRIX + 0x104, 1, &v, why, sizeof why) != 0);
	/* sources 33 and 61 on line 31, an edge line: the status words, the
	 * latch that outlives the request, and its clearing */
	CHECK(WR(4 * 33, 31) == 0 && WR(4 * 61, 31) == 0 && WR(0x108, 0x80000000u) == 0);
	CHECK(RD(0x108) == 0x80000000u);
	cms_irq_level(s, 33, 1);
	cms_irq_level(s, 2, 1);
	CHECK(RD(0x0f8) == 4 && RD(0x0fc) == 2 && RD(0x110) == 0x80000000u);
	cms_irq_level(s, 33, 0);
	CHECK(RD(0x0fc) == 0 && RD(0x110) == 0x80000000u);
	CHECK(WR(0x10c, 0x80000000u) == 0 && RD(0x10c) == 0x80000000u && RD(0x110) == 0);
	cms_irq_level(s, 61, 1);
	CHECK(RD(0x0fc) == 0x20000000u && RD(0x110) == 0x80000000u);
	/* line 31 at priority 15 is taken over the threshold 7 */
	rvs_set_reg(s, 0, RVS_R_MTVEC, HANDLER | 1);
	rvs_set_reg(s, 0, RVS_R_MSTATUS, RV_MSTATUS_MIE);
	rvs_set_reg(s, 0, RVS_R_PC, ORG);
	cms_step(s);
	CHECK(rvs_reg(s, 0, RVS_R_MCAUSE) == (RV_CAUSE_IRQ | 31) && rvs_reg(s, 0, RVS_R_PC) == HANDLER + 4 * 31);
	CHECK(rvs_reg(s, 0, RVS_R_MTVAL) == 0 && rvs_reg(s, 0, RVS_R_MIP) == 0);
#undef RD
#undef WR
	arena_free(&a);
	diag_reset();
}

/* One Hazard3 and one Cortex-M33 at once (§8), which the RP2350 allows:
 * core 0, the M33, adds 1 to a word ten times with LDREX/STREX while core
 * 1, the Hazard3, adds 1 to it ten times with AMOADD.W. The Hazard3's
 * store between the M33's LDREX and STREX opens the M33's monitor, so the
 * STREX fails and is tried again: no addition is lost. */
static void test_mixed(void)
{
	static const uint8_t m33[] = {
		0x0a, 0x22,               /*     movs r2, #10 */
		0x51, 0xe8, 0x00, 0x0f,   /* 1:  ldrex r0, [r1] */
		0x01, 0x30,               /*     adds r0, #1 */
		0x41, 0xe8, 0x00, 0x03,   /*     strex r3, r0, [r1] */
		0x0b, 0xb1,               /*     cbz r3, 2f */
		0x01, 0x34,               /*     adds r4, #1       a STREX that failed */
		0xf7, 0xe7,               /*     b 1b */
		0x01, 0x3a,               /* 2:  subs r2, #1 */
		0xf5, 0xd1,               /*     bne 1b */
		0x48, 0x68,               /* 3:  ldr r0, [r1, #4]  until the Hazard3 is done */
		0x00, 0x28,               /*     cmp r0, #0 */
		0xfc, 0xd0,               /*     beq 3b */
		0x00, 0xbe,               /*     bkpt 0 */
	};
	static const uint8_t h3[] = {
		0x29, 0x46,               /*     c.li a2, 10 */
		0x85, 0x46,               /*     c.li a3, 1 */
		0x2f, 0xa5, 0xd5, 0x00,   /* 1:  amoadd.w a0, a3, (a1) */
		0x7d, 0x16,               /*     c.addi a2, -1 */
		0x6d, 0xfe,               /*     c.bnez a2, 1b */
		0xd4, 0xc1,               /*     c.sw a3, 4(a1) */
		0x01, 0xa0,               /* 2:  c.j 2b */
	};
	struct cm_machine m;
	hazard3(&m);
	snprintf(m.name, sizeof m.name, "mixed-test");
	m.arch = CM_V8M_MAIN;
	m.prio_bits = 4;
	m.cpuid = 0x411FD210;
	m.ncores = 2;
	m.rv[0] = 0;
	m.rv[1] = RV_ON | RV_ZB;
	arena a = {0};
	struct cms *s = cms_new(&a, &m);
	CHECK(s != NULL);
	/* the M33's vector table: its MSP and reset vector */
	static const uint8_t vt[8] = {0x00, 0x10, 0x00, 0x20, 0x01, 0x01, 0x00, 0x10};
	CHECK(cms_load_bytes(s, 0x10000000, vt, sizeof vt) == 0);
	CHECK(cms_load_bytes(s, ORG, m33, sizeof m33) == 0);
	CHECK(cms_load_bytes(s, ORG + 0x100, h3, sizeof h3) == 0);
	CHECK(cms_reset(s) == 0);
	CHECK(rvs_flags(s, 0) == 0 && rvs_flags(s, 1) == (RV_ON | RV_ZB));
	CHECK(cms_reg(s, 0, CMS_R_PC) == ORG && cms_core_held(s, 1));
	cms_set_reg(s, 0, 1, SRAM + 0x100);
	cms_core_start(s, 1, ORG + 0x100, 0x20002000);
	rvs_set_reg(s, 1, 11, SRAM + 0x100);
	cms_set_until(s, 2000);
	CHECK(cms_run(s) == CMS_STOP_BREAK);
	uint32_t word = (uint32_t)cms_peek(s, SRAM + 0x100) | (uint32_t)cms_peek(s, SRAM + 0x101) << 8;
	CHECK(word == 20);
	CHECK(cms_reg(s, 0, 4) > 0);                  /* the M33 lost its reservation at least once */
	CHECK(cms_reg(s, 0, 2) == 0 && rvs_reg(s, 1, 12) == 0);
	CHECK(rvs_reg(s, 1, RVS_R_PC) == ORG + 0x10e);  /* the Hazard3 in its last loop */
	/* each core counts its own cycles on its own table: the Hazard3's 2
	 * c.li, then ten times amoadd 4, c.addi 1, c.bnez (2, 1 x 8, 2), c.sw 1 */
	CHECK(cms_cycles(s, 1) >= 2 + 10 * 5 + 12 + 1);
	CHECK(cms_cycles(s, 0) > 100 && cms_exceptions(s, 0) == 0 && rvs_traps(s, 1) == 0);
	CHECK(cms_reg(s, 0, CMS_R_MSP) == 0x20001000 && rvs_sp_top(s, 1) == 0x20002000);
	arena_free(&a);
	diag_reset();
}

/* The machine record's RV32 statements (§2), and their errors. */
static void test_machine_record(void)
{
	static const char good[] =
		"version 1\nmachine x\narch v8m-main\ncores 2\ncore 1 rv32 e no_a zb\nirqc xh3irq\n"
		"timing c3\nirqs 52\nentry 1 0x10000200 0x20002000\nclock 1000\nboot 0x10000000\n"
		"pmp 8 32 napot\nmtval\n"
		"region flash 0x10000000 0x1000 rx\n";
	struct cm_machine m;
	diag_reset();
	uint32_t f = diag_add_file("good.machine", good, (uint32_t)strlen(good));
	CHECK(cm_machine_load(f, &m) == 0);
	CHECK(m.arch == CM_V8M_MAIN && m.rv[0] == 0 && m.rv[1] == (RV_ON | RV_E | RV_NO_A | RV_ZB));
	CHECK(m.rv_irqc == RV_IRQC_XH3IRQ && m.rv_timing == RV_TIMING_C3 && m.nirqs == 52);
	CHECK(m.entry[1] && m.entry_pc[1] == 0x10000200 && m.entry_sp[1] == 0x20002000);
	CHECK(m.rv_pmp == 8 && m.rv_pmp_grain == 3 && m.rv_pmp_napot && m.rv_mtval);
	FILE *out = tmpfile();
	CHECK(out != NULL);
	if (out) {
		char buf[2048];
		cm_machine_print(out, &m);
		rewind(out);
		size_t n = fread(buf, 1, sizeof buf - 1, out);
		buf[n] = '\0';
		fclose(out);
		CHECK(strstr(buf, "(mixed, 2 cores") != NULL);
		CHECK(strstr(buf, "core 1    rv32emc_zicsr_zba_zbb_zbs_zbkb") != NULL);
		CHECK(strstr(buf, "core 0    ARMv8-M Main") != NULL && strstr(buf, "nvic ") != NULL);
		CHECK(strstr(buf, "pmp       8 entries, granule 32 bytes, NA4 and NAPOT only") != NULL);
		CHECK(strstr(buf, "mtval     an access fault's address") != NULL);
	}
	static const char *const bad[] = {
		"version 1\nmachine x\narch rv64\n",
		"version 1\nmachine x\narch rv32 q\nclock 1000\nboot 0\nregion a 0 16 rx\n",
		"version 1\nmachine x\ncore 2 rv32\n",
		"version 1\nmachine x\ncore 0 riscv\n",
		"version 1\nmachine x\nirqc plic\n",
		"version 1\nmachine x\ntiming fast\n",
		"version 1\nmachine x\nirqs 65\n",
		"version 1\nmachine x\narch rv32\npmp 17 4\nclock 1000\nboot 0\nregion a 0 16 rx\n",
		"version 1\nmachine x\narch rv32\npmp 8 12\nclock 1000\nboot 0\nregion a 0 16 rx\n",
		"version 1\nmachine x\narch rv32\npmp 8 32 tor\nclock 1000\nboot 0\nregion a 0 16 rx\n",
		"version 1\nmachine x\npmp 8 32\nclock 1000\nboot 0\nregion a 0 16 rx\n",
		"version 1\nmachine x\nirqs 0\n",
		"version 1\nmachine x\nentry 0 0x100 0x200\n",
		"version 1\nmachine x\nentry 1 0x100\n",
		"version 1\nmachine x\narch rv32\nentry 1 0x100 0x200\nclock 1000\nboot 0\nregion a 0 16 rx\n",
		"version 1\nmachine x\narch rv32\nnvic 32 2\nclock 1000\nboot 0\nregion a 0 16 rx\n",
		"version 1\nmachine x\nirqc xh3irq\nclock 1000\nboot 0\nregion a 0 16 rx\n",
		"version 1\nmachine x\narch rv32\nirqc c3\nclock 1000\nboot 0\nregion a 0 16 rx\n",
	};
	for (size_t k = 0; k < sizeof bad / sizeof bad[0]; k++) {
		diag_reset();
		f = diag_add_file("bad.machine", bad[k], (uint32_t)strlen(bad[k]));
		int before = diag_error_count();
		CHECK(cm_machine_load(f, &m) > 0);
		CHECK(diag_error_count() > before);
	}
	diag_reset();
}

int main(int argc, char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: test_sim_rv32 test/sim/rv32/isa.txt\n");
		return 2;
	}
	int n = run_table(argv[1]);
	CHECK(n >= 220);   /* Phase 3 task 47: at least 220 single-instruction tests */
	test_cycle_table();
	test_compressed();
	test_memory_costs();
	test_api();
	test_matrix();
	test_mixed();
	test_machine_record();
	return CHECK_DONE();
}
