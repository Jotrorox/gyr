/* Unit tests of the Cortex-M simulator (docs/sim_cm.md §11): the
 * single-instruction table test/sim/cm/isa.txt, the decoder against the
 * cycle table of docs/sim_cm.md §3, the machine record, two cores with
 * their own cycle counters and watermarks, and the API later tasks use.
 *
 * usage: test_sim_cm test/sim/cm/isa.txt */

#include "check.h"
#include "diag.h"
#include "sim_cm.h"

#include <stdlib.h>
#include <string.h>

#define MAX_CODE 16
#define MAX_ASSIGN 40
#define ORG 0x10000100u
#define SRAM 0x20000000u
#define SRAM_SIZE 0x8000u
#define MSP0 0x20001000u
#define HANDLERS 0x10000800u   /* exception k's handler: HANDLERS + 16 k */

struct assign {
	char what[16];   /* r0..r12, sp, lr, pc, msp, psp, apsr, primask, control, ipsr, event,
			    enable, pend, cycles, stop, asleep, [ (word), h[, b[ */
	uint32_t addr;
	uint64_t v;
};

struct isa_test {
	char name[64];
	int line;
	uint32_t org;
	uint16_t hw[2 * MAX_CODE];
	uint32_t nhw;
	uint32_t code_at[MAX_CODE + 1];
	char text[MAX_CODE][48];
	uint32_t ncode;
	struct assign set[MAX_ASSIGN], want[MAX_ASSIGN];
	int nset, nwant;
	int run;
	int v8;          /* arch v8m: the ARMv8-M Main test machine */
};

/* The test machine of test/sim/cm/m0plus.machine, written out; with v8 the
 * same as an ARMv8-M Main core with the FPU, three priority bits (m33.machine). */
static void machine_arch(struct cm_machine *m, int v8)
{
	memset(m, 0, sizeof *m);
	snprintf(m->name, sizeof m->name, "m0plus-test");
	m->arch = v8 ? CM_V8M_MAIN : CM_V6M;
	m->fpu = (uint8_t)v8;
	m->mpu = v8 ? 8 : 0;
	m->ncores = 1;
	m->prio_bits = v8 ? 3 : 2;
	m->nirqs = 32;
	m->clock_hz = 1000000;
	m->boot = 0x10000000;
	m->cpuid = v8 ? 0x411FD210 : 0x410CC601;
	m->nregions = 3;
	m->regions[0] = (struct cm_region){"flash", 0x10000000, 0x10000, CM_MEM_ROM, 1, 2, 0, 0, 0, 0, 0};
	m->regions[1] = (struct cm_region){"sram", SRAM, SRAM_SIZE, CM_MEM_RAM, 1, 2, 0, 0, 0, 0, 0};
	m->regions[2] = (struct cm_region){"io", 0x40000000, 0x100, CM_MEM_PERIPH, 0, 2, 0, 0, 0, 0, 0};
	m->nperiphs = 1;
	snprintf(m->periphs[0].kind, sizeof m->periphs[0].kind, "testio");
	snprintf(m->periphs[0].name, sizeof m->periphs[0].name, "io");
	m->periphs[0].base = 0x40000000;
	m->periphs[0].size = 0x100;
	m->npins = 8;
	for (int p = 0; p < 8; p++)
		snprintf(m->pin_names[p], sizeof m->pin_names[p], "P%d", p);
}

static void machine(struct cm_machine *m)
{
	machine_arch(m, 0);
}

/* The vector table at the boot address: MSP0, and exception k at HANDLERS + 16 k. */
static void vectors(struct cms *s)
{
	uint8_t v[48 * 4];
	for (unsigned k = 0; k < 48; k++) {
		uint32_t w = k == 0 ? MSP0 : (HANDLERS + 16 * k) | 1;
		for (unsigned b = 0; b < 4; b++)
			v[4 * k + b] = (uint8_t)(w >> (8 * b));
	}
	CHECK(cms_load_bytes(s, 0x10000000, v, sizeof v) == 0);
}

static int flags_of(const char *f, uint64_t *v)
{
	static const char letters[] = "NZCVQ";
	*v = 0;
	if (!strcmp(f, "-"))
		return 0;
	for (; *f; f++) {
		const char *p = strchr(letters, *f);
		if (!p)
			return -1;
		*v |= 0x80000000u >> (p - letters);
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
	char *br = strchr(tok, '[');
	if (br) {
		snprintf(a->what, sizeof a->what, "%.*s[", (int)(br - tok), tok);
		a->addr = (uint32_t)strtoul(br + 1, NULL, 0);
	} else {
		snprintf(a->what, sizeof a->what, "%s", tok);
	}
	if (!strcmp(a->what, "apsr"))
		return flags_of(eq + 1, &a->v);
	if (!strcmp(a->what, "stop")) {
		a->v = !strcmp(eq + 1, "break") ? CMS_STOP_BREAK : !strcmp(eq + 1, "error")
		     ? CMS_STOP_ERROR : 99;
		return a->v == 99 ? -1 : 0;
	}
	char *end;
	a->v = strtoull(eq + 1, &end, 0);
	return *end ? -1 : 0;
}

/* The registers a test sets and compares by name, in the order of the
 * comparison array (after r0..r12): their CMS_R_* (-1: from the xPSR). */
static const struct { const char *n; int r; } reg_tab[] = {
	{"lr", CMS_R_LR}, {"msp", CMS_R_MSP}, {"psp", CMS_R_PSP}, {"primask", CMS_R_PRIMASK},
	{"control", CMS_R_CONTROL}, {"event", CMS_R_EVENT}, {"apsr", -1}, {"ipsr", -1}, {"it", -1},
	{"basepri", CMS_R_BASEPRI}, {"faultmask", CMS_R_FAULTMASK}, {"msplim", CMS_R_MSPLIM},
	{"psplim", CMS_R_PSPLIM}, {"fpscr", CMS_R_FPSCR}, {"cpacr", CMS_R_CPACR}, {"fpccr", CMS_R_FPCCR},
	{"fpcar", CMS_R_FPCAR}, {"cfsr", CMS_R_CFSR}, {"hfsr", CMS_R_HFSR}, {"shcsr", CMS_R_SHCSR},
	{"ccr", CMS_R_CCR}, {"monitor", CMS_R_MONITOR},
	/* the MPU (docs/sim_cm.md §5.1) */
	{"mmfar", CMS_R_MMFAR}, {"mpu_ctrl", CMS_R_MPU_CTRL}, {"mpu_rnr", CMS_R_MPU_RNR},
	{"mair0", CMS_R_MPU_MAIR0},
	{"rbar0", CMS_R_MPU_RBAR0}, {"rbar1", CMS_R_MPU_RBAR0 + 1}, {"rbar2", CMS_R_MPU_RBAR0 + 2},
	{"rbar3", CMS_R_MPU_RBAR0 + 3}, {"rbar4", CMS_R_MPU_RBAR0 + 4}, {"rbar5", CMS_R_MPU_RBAR0 + 5},
	{"rbar6", CMS_R_MPU_RBAR0 + 6}, {"rbar7", CMS_R_MPU_RBAR0 + 7},
	{"rlar0", CMS_R_MPU_RLAR0}, {"rlar1", CMS_R_MPU_RLAR0 + 1}, {"rlar2", CMS_R_MPU_RLAR0 + 2},
	{"rlar3", CMS_R_MPU_RLAR0 + 3}, {"rlar4", CMS_R_MPU_RLAR0 + 4}, {"rlar5", CMS_R_MPU_RLAR0 + 5},
	{"rlar6", CMS_R_MPU_RLAR0 + 6}, {"rlar7", CMS_R_MPU_RLAR0 + 7},
};
#define NREGS (sizeof reg_tab / sizeof reg_tab[0])
enum { V_APSR = 13 + 6, V_IPSR, V_IT, V_S0 = 13 + (int)NREGS, V__N = V_S0 + 32 };

static int reg_index(const char *w)
{
	if (w[0] == 'r' && w[1] >= '0' && w[1] <= '9')
		return atoi(w + 1);
	if (w[0] == 's' && w[1] >= '0' && w[1] <= '9')
		return CMS_R_S0 + atoi(w + 1);
	if (!strcmp(w, "sp"))
		return CMS_R_MSP;
	for (size_t k = 0; k < NREGS; k++)
		if (!strcmp(w, reg_tab[k].n))
			return reg_tab[k].r;
	return -1;
}

/* The index of a name in the comparison array, or -1. */
static int v_index(const char *w)
{
	if (w[0] == 'r' && w[1] >= '0' && w[1] <= '9')
		return atoi(w + 1);
	if (w[0] == 's' && w[1] >= '0' && w[1] <= '9')
		return V_S0 + atoi(w + 1);
	if (!strcmp(w, "sp"))
		w = "msp";
	for (size_t k = 0; k < NREGS; k++)
		if (!strcmp(w, reg_tab[k].n))
			return 13 + (int)k;
	return -1;
}

static void v_name(int k, char *buf, size_t n)
{
	if (k < 13)
		snprintf(buf, n, "r%d", k);
	else if (k < V_S0)
		snprintf(buf, n, "%s", reg_tab[k - 13].n);
	else
		snprintf(buf, n, "s%d", k - V_S0);
}

static void read_regs(const struct cms *s, uint32_t *v)
{
	for (int k = 0; k < 13; k++)
		v[k] = cms_reg(s, 0, k);
	for (size_t k = 0; k < NREGS; k++)
		if (reg_tab[k].r >= 0)
			v[13 + k] = cms_reg(s, 0, reg_tab[k].r);
	uint32_t x = cms_reg(s, 0, CMS_R_XPSR);
	v[V_APSR] = x & 0xF8000000u;
	v[V_IPSR] = x & 0x3F;
	v[V_IT] = ((x >> 25) & 3) | ((x >> 10) & 0x3F) << 2;
	for (int k = 0; k < 32; k++)
		v[V_S0 + k] = cms_reg(s, 0, CMS_R_S0 + k);
}

/* A want's register into the array; 1 if it was one. */
static int want_reg(uint32_t *v, const struct assign *a)
{
	int k = v_index(a->what);
	if (k < 0)
		return 0;
	v[k] = (uint32_t)a->v;
	return 1;
}

static void put(uint8_t *mem, const struct assign *a)
{
	unsigned n = a->what[0] == 'b' ? 1 : a->what[0] == 'h' ? 2 : 4;
	for (unsigned k = 0; k < n; k++)
		mem[a->addr - SRAM + k] = (uint8_t)(a->v >> (8 * k));
}

static int in_sram(const struct assign *a)
{
	return a->addr >= SRAM && a->addr < SRAM + SRAM_SIZE;
}

static const struct assign *find(const struct isa_test *t, const char *what)
{
	for (int k = 0; k < t->nwant; k++)
		if (!strcmp(t->want[k].what, what))
			return &t->want[k];
	return NULL;
}

static int run_test(const struct isa_test *t, const char *file)
{
	int fails = check_failures;
	diag_reset();
#define FAIL(...) do { fprintf(stderr, "%s:%d: %s: ", file, t->line, t->name); \
	fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); check_failures++; } while (0)
	uint8_t it = 0;   /* an IT block across the code lines, as objdump tracks it */
	for (uint32_t c = 0, w = 0; c < t->ncode; c++) {
		struct cm_insn i;
		char got[64];
		uint16_t hw2 = w + 1 < t->nhw ? t->hw[w + 1] : 0;
		cm_decode(t->hw[w], hw2, &i);
		int itc = t->v8 ? cm_it_text_cond(it) : -1;
		cm_text_line_it(&i, t->code_at[c], itc, got, sizeof got);
		if (itc >= 0)
			cm_it_advance(&it);
		if (t->v8 && i.op == CM_IT)
			cm_it_start(&it, &i);
		if (strcmp(got, t->text[c]))
			FAIL("code line %u disassembles to '%s', not '%s'", c + 1, got, t->text[c]);
		w += i.size / 2;
	}
	struct cm_machine m;
	machine_arch(&m, t->v8);
	arena a = {0};
	struct cms *s = cms_new(&a, &m);
	CHECK(s != NULL);
	if (!s)
		return 0;
	vectors(s);
	uint8_t code[4 * MAX_CODE];
	for (uint32_t k = 0; k < t->nhw; k++) {
		code[2 * k] = (uint8_t)t->hw[k];
		code[2 * k + 1] = (uint8_t)(t->hw[k] >> 8);
	}
	CHECK(cms_load_bytes(s, t->org, code, 2 * t->nhw) == 0);
	CHECK(cms_reset(s) == 0);
	cms_set_reg(s, 0, CMS_R_PC, t->org);
	cms_set_reg(s, 0, CMS_R_LR, 0);   /* the table's reset state (the core's is 0xffffffff) */
	uint32_t apsr = 0, ipsr = 0, itset = 0;
	if (t->v8)
		cms_set_reg(s, 0, CMS_R_CPACR, 0x00F00000u);   /* the v8m tests' FPU is on */
	for (int k = 0; k < t->nset; k++) {
		const struct assign *x = &t->set[k];
		int r = reg_index(x->what);
		if (r >= 0)
			cms_set_reg(s, 0, r, (uint32_t)x->v);
		else if (!strcmp(x->what, "apsr"))
			apsr = (uint32_t)x->v;
		else if (!strcmp(x->what, "ipsr"))
			ipsr = (uint32_t)x->v;
		else if (!strcmp(x->what, "it"))
			itset = (uint32_t)x->v;
		else if (!strcmp(x->what, "shpr1"))
			CHECK(cms_store(s, 0, 0xE000ED18u, (uint32_t)x->v) == 0);
		else if (!strcmp(x->what, "enable"))
			CHECK(cms_store(s, 0, 0xE000E100u, (uint32_t)x->v) == 0);
		else if (!strcmp(x->what, "pend"))
			CHECK(cms_store(s, 0, 0xE000E200u, (uint32_t)x->v) == 0);
		else if (!strcmp(x->what, "prio0"))
			CHECK(cms_store(s, 0, 0xE000E400u, (uint32_t)x->v) == 0);
		else if (x->what[strlen(x->what) - 1] == '[') {
			unsigned n = x->what[0] == 'b' ? 1 : x->what[0] == 'h' ? 2 : 4;
			for (unsigned b = 0; b < n; b++)
				CHECK(cms_poke(s, x->addr + b, (uint8_t)(x->v >> (8 * b))) == 0);
		} else
			FAIL("'%s' cannot be set", x->what);
	}
	cms_set_reg(s, 0, CMS_R_XPSR, apsr | 1u << 24 | ipsr | (itset & 3) << 25 | (itset >> 2) << 10);
	uint32_t regs[V__N], want[V__N];
	read_regs(s, regs);
	memcpy(want, regs, sizeof want);
	uint8_t *mem = malloc(SRAM_SIZE), *wmem = malloc(SRAM_SIZE);
	for (uint32_t k = 0; k < SRAM_SIZE; k++)
		mem[k] = cms_peek(s, SRAM + k);
	memcpy(wmem, mem, SRAM_SIZE);
	for (int k = 0; k < t->nwant; k++) {
		const struct assign *x = &t->want[k];
		if (want_reg(want, x))
			continue;
		if (x->what[strlen(x->what) - 1] == '[') {
			if (in_sram(x))
				put(wmem, x);
			else
				FAIL("want %s0x%08x: not in the SRAM", x->what, (unsigned)x->addr);
		} else if (strcmp(x->what, "pc") && strcmp(x->what, "cycles") && strcmp(x->what, "stop") &&
			   strcmp(x->what, "asleep")) {
			FAIL("'%s' cannot be wanted", x->what);
		}
	}
	for (int k = 0; k < t->run && cms_step(s) == CMS_RUNNING; k++)
		;
	const struct assign *stop = find(t, "stop"), *pc = find(t, "pc"), *cyc = find(t, "cycles"),
			    *sl = find(t, "asleep");
	if (!find(t, "apsr") || !cyc)
		FAIL("a want must give apsr and cycles");
	enum cms_stop expect_stop = stop ? (enum cms_stop)stop->v : CMS_RUNNING;
	if (cms_stopped(s) != expect_stop)
		FAIL("stopped %d, expected %d", cms_stopped(s), expect_stop);
	uint32_t idx = (uint32_t)t->run - (stop ? 1u : 0u);
	uint32_t want_pc = pc ? (uint32_t)pc->v : t->code_at[idx < t->ncode ? idx : t->ncode];
	if (cms_reg(s, 0, CMS_R_PC) != want_pc)
		FAIL("pc 0x%08x, expected 0x%08x", cms_reg(s, 0, CMS_R_PC), want_pc);
	if (cyc && cms_cycles(s, 0) != cyc->v)
		FAIL("%llu cycles, expected %llu", (unsigned long long)cms_cycles(s, 0),
		     (unsigned long long)cyc->v);
	if (cms_asleep_now(s, 0) != (sl ? (int)sl->v : 0))
		FAIL("%s, expected %s", cms_asleep_now(s, 0) ? "asleep" : "awake",
		     sl && sl->v ? "asleep" : "awake");
	uint32_t got[V__N];
	read_regs(s, got);
	for (int k = 0; k < V__N; k++)
		if (got[k] != want[k]) {
			char nm[16];
			v_name(k, nm, sizeof nm);
			FAIL("%s is 0x%08x, expected 0x%08x", nm, got[k], want[k]);
		}
	int shown = 0;
	for (uint32_t k = 0; k < SRAM_SIZE; k++) {
		uint8_t b = cms_peek(s, SRAM + k);
		if (b != wmem[k] && shown++ < 4)
			FAIL("byte 0x%08x is 0x%02x, expected 0x%02x", SRAM + k, b, wmem[k]);
	}
	free(mem);
	free(wmem);
	arena_free(&a);
#undef FAIL
	return check_failures == fails;
}

static int run_table(const char *path)
{
	FILE *f = fopen(path, "r");
	if (!f) {
		fprintf(stderr, "test_sim_cm: cannot open %s\n", path);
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
		} else if (!strcmp(line, "arch")) {
			t.v8 = !strcmp(rest, "v8m");
		} else if (!strcmp(line, "run")) {
			t.run = atoi(rest);
		} else if (!strcmp(line, "code")) {
			if (t.ncode == MAX_CODE) {
				fprintf(stderr, "%s:%d: more than %d code lines\n", path, lineno, MAX_CODE);
				check_failures++;
				continue;
			}
			/* HW [HW] TEXT: as many halfwords as the first says */
			char *end;
			uint16_t hw = (uint16_t)strtoul(rest, &end, 16);
			t.code_at[t.ncode] = t.org + 2 * t.nhw;
			t.hw[t.nhw++] = hw;
			if (cm_is32(hw))
				t.hw[t.nhw++] = (uint16_t)strtoul(end, &end, 16);
			while (*end == ' ')
				end++;
			snprintf(t.text[t.ncode], sizeof t.text[0], "%s", end);
			t.ncode++;
			t.code_at[t.ncode] = t.org + 2 * t.nhw;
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

/* docs/sim_cm.md §3, restated: the base cycles of each kind. */
static void test_cycle_table(void)
{
	static const struct { uint16_t hw1, hw2; unsigned base, taken; } c[] = {
		{0x2005, 0, 1, 1},      /* movs r0, #5 */
		{0x4348, 0, 1, 1},      /* muls (the single-cycle multiplier) */
		{0x4440, 0, 1, 1},      /* add r0, r8 */
		{0x448f, 0, 2, 2},      /* add pc, r1 */
		{0x46f7, 0, 2, 2},      /* mov pc, lr */
		{0x4802, 0, 2, 2},      /* ldr r0, [pc, #8] */
		{0x5088, 0, 2, 2},      /* str r0, [r1, r2] */
		{0x9801, 0, 2, 2},      /* ldr r0, [sp, #4] */
		{0xb513, 0, 5, 5},      /* push {r0, r1, r4, lr} */
		{0xbd81, 0, 6, 6},      /* pop {r0, r7, pc}: 3 + N */
		{0xbc10, 0, 2, 2},      /* pop {r4} */
		{0xc006, 0, 3, 3},      /* stmia r0!, {r1, r2} */
		{0xc8ff, 0, 9, 9},      /* ldmia r0, {r0-r7} */
		{0xd0ab, 0, 1, 2},      /* beq */
		{0xe7ff, 0, 2, 2},      /* b */
		{0xf7ff, 0xffa4, 3, 3}, /* bl */
		{0x4770, 0, 2, 2},      /* bx lr */
		{0x4798, 0, 2, 2},      /* blx r3 */
		{0xf3ef, 0x8003, 3, 3}, /* mrs */
		{0xf380, 0x8810, 3, 3}, /* msr */
		{0xf3bf, 0x8f4f, 3, 3}, /* dsb */
		{0xf3bf, 0x8f5f, 3, 3}, /* dmb */
		{0xf3bf, 0x8f6f, 3, 3}, /* isb */
		{0xb662, 0, 1, 1},      /* cpsie i */
		{0xbf20, 0, 2, 2},      /* wfe */
		{0xbf30, 0, 2, 2},      /* wfi */
		{0xbf40, 0, 1, 1},      /* sev */
		{0xbf10, 0, 1, 1},      /* yield */
		{0xdf0a, 0, 0, 0},      /* svc: its entry is counted */
	};
	for (size_t k = 0; k < sizeof c / sizeof c[0]; k++) {
		struct cm_insn i;
		CHECK(cm_decode(c[k].hw1, c[k].hw2, &i) > 0);
		CHECK(cm_cycles(&i, 0) == c[k].base);
		CHECK(cm_cycles(&i, 1) == c[k].taken);
		CHECK(i.arch == CM_V6M);
	}
	/* every halfword decodes to something of 2 or 4 bytes with a name */
	unsigned undefined = 0, wide = 0;
	for (uint32_t w = 0; w < 0x10000; w++) {
		struct cm_insn i;
		int n = cm_decode((uint16_t)w, 0xD000, &i);
		CHECK(i.size == 2 || i.size == 4);
		CHECK((n == 0) == (i.op == CM_UNDEF));
		CHECK(strcmp(cm_op_name(i.op), "?") != 0);
		undefined += n == 0;
		wide += i.size == 4;
	}
	CHECK(wide == 3 * 0x800);   /* 0xe800..0xffff start a 32-bit encoding */
	CHECK(undefined > 0);
	struct cm_insn i;
	/* an instruction's arch is the least that has it: Thumb-2's is
	 * ARMv7E-M's (the Cortex-M4F), what ARMv8-M Main adds its own */
	cm_decode(0xb100, 0, &i);
	CHECK(i.op == CM_CBZ && i.arch == CM_V7EM);
	cm_decode(0xbf08, 0, &i);
	CHECK(i.op == CM_IT && i.arch == CM_V7EM);
	cm_decode(0xe8d1, 0x0faf, &i);   /* lda r0, [r1] */
	CHECK(i.op == CM_LDA && i.arch == CM_V8M_MAIN);
	cm_decode(0xe8c1, 0x0faf, &i);   /* stl r0, [r1] */
	CHECK(i.op == CM_STL && i.arch == CM_V8M_MAIN);
	cm_decode(0xe851, 0x0f00, &i);   /* ldrex r0, [r1]: ARMv7-M */
	CHECK(i.op == CM_LDREX && i.arch == CM_V7EM);
	cm_decode(0xfe40, 0x1a81, &i);   /* vseleq.f32 s3, s1, s2: FPv5 */
	CHECK(i.op == CM_VSEL && i.arch == CM_V8M_MAIN);
	cm_decode(0xf380, 0x880a, &i);   /* msr msplim, r0 */
	CHECK(i.op == CM_MSR && i.arch == CM_V8M_MAIN);
	cm_decode(0xf380, 0x8811, &i);   /* msr basepri, r0: ARMv7-M */
	CHECK(i.op == CM_MSR && i.arch == CM_V7EM);
	CHECK(cm_exc_cycles(CM_V7EM, 0) == cm_exc_cycles(CM_V8M_MAIN, 0));
	/* Thumb-2 and FPv4-SP (docs/sim_cm.md §3.2), ARMv7E-M's */
	static const struct { uint16_t hw1, hw2; unsigned base, taken, max; int op; } v8[] = {
		{0xf501, 0x7080, 1, 1, 1, CM_ADD_W},    /* add.w r0, r1, #256 */
		{0xf241, 0x2034, 1, 1, 1, CM_MOVW},     /* movw */
		{0xf8d1, 0x0100, 2, 2, 2, CM_LDR_W},    /* ldr.w r0, [r1, #256] */
		{0xf8d0, 0xf004, 4, 4, 4, CM_LDR_W},    /* ldr.w pc, [r0, #4] */
		{0xe9d2, 0x0102, 3, 3, 3, CM_LDRD},     /* ldrd */
		{0xe92d, 0x41f0, 7, 7, 7, CM_STM_W},    /* push.w {r4-r8, lr} */
		{0xe8bd, 0x81f0, 9, 9, 9, CM_LDM_W},    /* pop.w {r4-r8, pc}: 1 + 6 + 2 */
		{0xf000, 0xbffe, 2, 2, 2, CM_B_W},      /* b.w */
		{0xf000, 0x87fe, 1, 2, 2, CM_BCOND_W},  /* beq.w */
		{0xb140, 0, 1, 2, 2, CM_CBZ},           /* cbz */
		{0xe8df, 0xf000, 4, 4, 4, CM_TBB},      /* tbb */
		{0xfb01, 0x3002, 2, 2, 2, CM_MLA},      /* mla */
		{0xfba2, 0x0103, 1, 1, 1, CM_UMULL},    /* umull */
		{0xfbb1, 0xf0f2, 2, 2, 11, CM_UDIV},    /* udiv: 2..11 */
		{0xe851, 0x0f01, 2, 2, 2, CM_LDREX},    /* ldrex */
		{0xee30, 0x0a81, 1, 1, 1, CM_VADD},     /* vadd.f32 */
		{0xee80, 0x0a81, 14, 14, 14, CM_VDIV},  /* vdiv.f32 */
		{0xeea0, 0x0a81, 3, 3, 3, CM_VFMA},     /* vfma.f32 */
		{0xed2d, 0x8a04, 5, 5, 5, CM_VSTM},     /* vpush {s16-s19} */
	};
	for (size_t k = 0; k < sizeof v8 / sizeof v8[0]; k++) {
		CHECK(cm_decode(v8[k].hw1, v8[k].hw2, &i) > 0);
		CHECK(i.op == v8[k].op && i.arch == CM_V7EM && !i.unpred);
		CHECK(cm_cycles(&i, 0) == v8[k].base);
		CHECK(cm_cycles(&i, 1) == v8[k].taken);
		CHECK(cm_cycles_max(&i) == v8[k].max);
	}
	CHECK(cm_div_cycles(100, 7, 0) == 4);
	CHECK(cm_div_cycles(0xffffffffu, 1, 0) == 11);
	CHECK(cm_div_cycles(3, 7, 0) == 2 && cm_div_cycles(3, 0, 0) == 2);
	CHECK(cm_div_cycles(0xfffffff9u, 2, 1) == 4);
	CHECK(cm_exc_cycles(CM_V6M, 0) == 15 && cm_exc_cycles(CM_V8M_MAIN, 0) == 12);
	CHECK(cm_exc_cycles(CM_V8M_MAIN, 1) == 10 && cm_exc_cycles(CM_V8M_MAIN, 2) == 6);
	/* every 32-bit encoding decodes to something with a name; a sample
	 * of the second halfwords */
	for (uint32_t w = 0xE800; w < 0x10000; w++)
		for (uint32_t h = 0; h < 0x10000; h += 0x1111) {
			cm_decode((uint16_t)w, (uint16_t)h, &i);
			CHECK(i.size == 4 && strcmp(cm_op_name(i.op), "?") != 0);
		}
}

/* Two cores over one bus (docs/sim_cm.md §3, §9.5): core 1 held at reset,
 * then started by the API a launch protocol will use; each counts its own
 * cycles and keeps its own watermark. */
static void test_two_cores(void)
{
	static const uint8_t prog0[] = {
		0x01, 0xb4,   /* push {r0} */
		0x01, 0xbc,   /* pop {r0} */
		0x00, 0xbe,   /* bkpt 0 */
	};
	static const uint8_t prog1[] = {
		0x03, 0xb4,   /* push {r0, r1} */
		0xfe, 0xe7,   /* b . */
	};
	struct cm_machine m;
	machine(&m);
	m.ncores = 2;
	arena a = {0};
	struct cms *s = cms_new(&a, &m);
	vectors(s);
	CHECK(cms_load_bytes(s, ORG, prog0, sizeof prog0) == 0);
	CHECK(cms_load_bytes(s, ORG + 0x40, prog1, sizeof prog1) == 0);
	CHECK(cms_reset(s) == 0);
	cms_set_reg(s, 0, CMS_R_PC, ORG);
	cms_core_start(s, 1, ORG + 0x40, 0x20002000);
	CHECK(cms_run(s) == CMS_STOP_BREAK);
	/* core 0: push 2, pop 2; core 1: push 3, then b . (2) as long as core
	 * 0 runs: both started at 0, core 0 stops at 4 */
	CHECK(cms_cycles(s, 0) == 4);
	CHECK(cms_cycles(s, 1) >= 3);
	CHECK(cms_lowest_msp(s, 0) == MSP0 - 4);
	CHECK(cms_lowest_msp(s, 1) == 0x20002000 - 8);
	CHECK(cms_lowest_psp(s, 0) == 0xFFFFFFFFu);
	arena_free(&a);
}

/* WFI stops the executed cycles while time runs (docs/sim_cm.md §7), and
 * SysTick wakes it: RVR 99, enabled with TICKINT at the store that ends at
 * cycle 7; its count from 1 to 0 comes 100 ticks after that store's first
 * cycle (5): at 105, and the entry takes 15. */
static void test_systick_wfi(void)
{
	static const uint8_t prog[] = {
		0x03, 0x49,   /* ldr r1, [pc, #12]  r1 = 0xe000e010 */
		0x63, 0x20,   /* movs r0, #99 */
		0x48, 0x60,   /* str r0, [r1, #4]   SYST_RVR = 99 */
		0x03, 0x20,   /* movs r0, #3 */
		0x08, 0x60,   /* str r0, [r1, #0]   SYST_CSR = ENABLE | TICKINT */
		0x30, 0xbf,   /* wfi */
		0x00, 0xbe,   /* bkpt 0 */
		0x00, 0xbf,   /* nop */
		0x10, 0xe0, 0x00, 0xe0,   /* 0xe000e010 */
	};
	struct cm_machine m;
	machine(&m);
	arena a = {0};
	struct cms *s = cms_new(&a, &m);
	vectors(s);
	CHECK(cms_load_bytes(s, ORG, prog, sizeof prog) == 0);
	static const uint8_t handler[] = {0x00, 0xbe};   /* SysTick: bkpt */
	CHECK(cms_load_bytes(s, HANDLERS + 16 * 15, handler, 2) == 0);
	CHECK(cms_reset(s) == 0);
	cms_set_reg(s, 0, CMS_R_PC, ORG);
	CHECK(cms_run(s) == CMS_STOP_BREAK);
	/* ldr 2, movs 1, str 2 (ends at 5), movs 1, str 2 (6..8), wfi 2 (to 10) */
	CHECK(cms_reg(s, 0, CMS_R_PC) == HANDLERS + 16 * 15);
	CHECK(cms_time(s) == 106 + 15);
	CHECK(cms_cycles(s, 0) == 10 + 15);
	CHECK(cms_asleep(s, 0) == 96);
	CHECK(cms_exceptions(s, 0) == 1);
	arena_free(&a);
}

/* The test I/O block (docs/sim_cm.md §8.1): its parameters, every
 * register read and written, a refused offset, and the trace's names. */
static void test_testio(void)
{
	struct cm_machine m;
	arena a = {0};
	machine(&m);
	m.periphs[0].nparams = 1;
	snprintf(m.periphs[0].params[0].key, sizeof m.periphs[0].params[0].key, "irq");
	m.periphs[0].params[0].value = 70;
	diag_reset();
	CHECK(cms_new(&a, &m) == NULL);           /* irq 70 is no interrupt */
	snprintf(m.periphs[0].params[0].key, sizeof m.periphs[0].params[0].key, "bogus");
	CHECK(cms_new(&a, &m) == NULL);           /* an unknown parameter */
	snprintf(m.periphs[0].kind, sizeof m.periphs[0].kind, "nosuch");
	CHECK(cms_new(&a, &m) == NULL);           /* an unknown kind */
	arena_free(&a);
	diag_reset();
	static const uint8_t prog[] = {
		0x03, 0x22,   /* movs r2, #3 */
		0x4a, 0x60,   /* str r2, [r1, #4]    OE: P0, P1 driven */
		0x0a, 0x60,   /* str r2, [r1, #0]    OUT: both high */
		0x0a, 0x61,   /* str r2, [r1, #16]   IRQEN */
		0x8a, 0x60,   /* str r2, [r1, #8]    IN: ignored */
		0x08, 0x68,   /* ldr r0, [r1, #0] */
		0x4b, 0x68,   /* ldr r3, [r1, #4] */
		0x8c, 0x68,   /* ldr r4, [r1, #8]    the levels */
		0xcd, 0x68,   /* ldr r5, [r1, #12]   EDGE: P0, P1 rose */
		0x0e, 0x69,   /* ldr r6, [r1, #16] */
		0xca, 0x60,   /* str r2, [r1, #12]   EDGE cleared */
		0xcf, 0x68,   /* ldr r7, [r1, #12] */
		0x48, 0x69,   /* ldr r0, [r1, #20]   no register: a HardFault */
	};
	machine(&m);
	m.periphs[0].nparams = 1;
	snprintf(m.periphs[0].params[0].key, sizeof m.periphs[0].params[0].key, "irq");
	m.periphs[0].params[0].value = 5;
	struct cms *s = cms_new(&a, &m);
	CHECK(s != NULL);
	vectors(s);
	CHECK(cms_load_bytes(s, ORG, prog, sizeof prog) == 0);
	CHECK(cms_reset(s) == 0);
	cms_set_reg(s, 0, CMS_R_PC, ORG);
	cms_set_reg(s, 0, 1, 0x40000000);
	FILE *f = tmpfile();
	CHECK(f != NULL);
	cms_set_trace(s, f);
	for (int k = 0; k < 13; k++)
		cms_step(s);
	CHECK(cms_reg(s, 0, 0) == 3 && cms_reg(s, 0, 3) == 3 && cms_reg(s, 0, 4) == 3);
	CHECK(cms_reg(s, 0, 5) == 3 && cms_reg(s, 0, 6) == 3 && cms_reg(s, 0, 7) == 0);
	CHECK(cms_reg(s, 0, CMS_R_PC) == HANDLERS + 16 * 3);   /* the HardFault */
	CHECK(cms_pin_logic(s, 0) && cms_pin_logic(s, 1) && !cms_pin_logic(s, 2));
	if (f) {
		char buf[8192];
		rewind(f);
		size_t n = fread(buf, 1, sizeof buf - 1, f);
		buf[n] = '\0';
		fclose(f);
		CHECK(strstr(buf, "io.OE=00000003") != NULL);
		CHECK(strstr(buf, "io.OUT=00000003") != NULL);
		CHECK(strstr(buf, "io.IRQEN=00000003") != NULL);
		CHECK(strstr(buf, "io.IN=00000003") != NULL);
		CHECK(strstr(buf, "io.EDGE=00000003") != NULL);
		CHECK(strstr(buf, "refuses it") != NULL);
	}
	arena_free(&a);
	diag_reset();
}

/* The machine record's errors (docs/sim_cm.md §2) at their lines. */
static void test_machine_errors(void)
{
	static const char *const bad[] = {
		"machine x\n",
		"version 1\nmachine x\nclock 1000\nboot 0x10000000\n",
		("version 1\nmachine x\nclock 1000\nboot 0x10000000\nregion a 0 0x100 rwx\n"
		 "region b 0x80 0x100 rw\n"),
		"version 1\nmachine x\narch v8m-main\n",
		"version 1\nmachine x\nnvic 33 2\n",
		"version 1\nmachine x\nclock 1000\nboot 0x10000001\nregion a 0 16 rx\n",
		"version 1\nmachine x\nclock 1000\nboot 0\nregion a 0 16 rx miss 4\n",
		"version 1\nmachine x\nclock 1000\nboot 0\nregion a 0xe0000000 16 rx\n",
		"version 1\nfrobnicate\n",
	};
	for (size_t k = 0; k < sizeof bad / sizeof bad[0]; k++) {
		diag_reset();
		uint32_t f = diag_add_file("bad.machine", bad[k], (uint32_t)strlen(bad[k]));
		struct cm_machine m;
		int before = diag_error_count();
		CHECK(cm_machine_load(f, &m) > 0);
		CHECK(diag_error_count() > before);
	}
	diag_reset();
}

int main(int argc, char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: test_sim_cm test/sim/cm/isa.txt\n");
		return 2;
	}
	int n = run_table(argv[1]);
	CHECK(n >= 260);   /* Phase 2 task 27: the suite grows to at least 260 cases */
	test_cycle_table();
	test_two_cores();
	test_systick_wfi();
	test_machine_errors();
	test_testio();
	return CHECK_DONE();
}
