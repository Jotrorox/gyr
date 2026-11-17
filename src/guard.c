/* Memory-protection guards from the layout (docs/security.md): the region
 * table of an image, its encoding for ARMv8-M's MPU, and the dump of both
 * (`mote size --mpu`). Nothing here names a part or an instruction set:
 * the backend states the layout (struct guard_layout), the manifest's
 * PROTECT the unit. */

#include "guard.h"
#include "diag.h"
#include "manifest.h"

#include <inttypes.h>
#include <string.h>

uint32_t guard_granule(const struct program *p)
{
	const struct manifest *m = p ? p->manifest : NULL;
	if (!m || p->cfg.mpu != CFG_MPU_GUARD)
		return 0;
	return m->protect.kind == MF_PROT_PMSAV8 || m->protect.kind == MF_PROT_PMP ||
	       m->protect.kind == MF_PROT_PMP_NAPOT ? m->protect.granule : 0;
}

static uint32_t up(uint32_t v, uint32_t g)
{
	return (v + g - 1) / g * g;
}

static struct guard_row *row(struct guard_table *t, int kind, uint32_t start, uint32_t end, const char *perm)
{
	struct guard_row *r = &t->rows[t->n++];
	memset(r, 0, sizeof *r);
	r->kind = (uint8_t)kind;
	r->start = start;
	r->end = end;
	r->r = perm[0] == 'r';
	r->w = perm[1] == 'w';
	r->x = perm[2] == 'x';
	return r;
}

int guard_build(const struct guard_layout *l, struct guard_table *t)
{
	uint32_t g = l->granule;
	int errors = 0;
	memset(t, 0, sizeof *t);
	t->part = l->part;
	t->granule = g;
	t->single = l->ncores == 1;
	uint32_t ram_end = l->ram_start + l->ram_size;
	uint32_t sg = l->stack_guard ? l->stack_guard : g;   /* a stack's guard: size and alignment */
	if (!g || l->flash_start % g || l->flash_size % g || l->ram_start % g || l->ram_size % g ||
	    l->rom_start % g || l->rom_size % g || l->io_start % g || l->io_end % g ||
	    l->ramtext_start % g || l->ramtext_size % g) {
		error_plain("[security] mpu = \"guard\": the %s's flash, RAM, boot ROM, peripherals and code in "
			    "SRAM do not all start and end on its granule of %u bytes", l->part, g);
		return 1;
	}
	/* a guard under each stack: above the next stack below it, else above
	 * the statics */
	for (uint32_t i = 0; i < l->ncores && i < GUARD_MAX_CORES; i++) {
		uint32_t top = l->cores[i].top, floor = up(l->statics_end, sg);
		for (uint32_t j = 0; j < l->ncores; j++)
			if (j != i && l->cores[j].top < top && up(l->cores[j].top, sg) > floor)
				floor = up(l->cores[j].top, sg);
		struct guard_row *r = row(t, GUARD_STACK, floor, floor + sg, "---");
		r->index = l->cores[i].core;
		if (t->single)
			snprintf(r->name, sizeof r->name, "guard: main stack");
		else
			snprintf(r->name, sizeof r->name, "guard: core %u stack", r->index);
		if (floor < l->ram_start || floor + sg > top || top > ram_end) {
			error_plain("[security] mpu = \"guard\": no room for the %u-byte guard under %s: the "
				    "stack's top is 0x%08x and what lies below it ends at 0x%08x", sg,
				    t->single ? "the main stack" : r->name + 7, top, floor);
			errors++;
		}
		if (r->index < GUARD_MAX_CORES)
			t->limit[r->index] = floor + sg;
	}
	for (uint32_t i = 0; i < l->ndata && i < GUARD_MAX_DATA; i++) {
		struct guard_row *r = row(t, GUARD_DATA, l->data[i].at, l->data[i].at + g, "---");
		r->index = l->data[i].stack;
		snprintf(r->name, sizeof r->name, "guard: data stack %u", r->index);
		if (r->start % g || r->start < l->ram_start || r->end > ram_end) {
			error_plain("[security] mpu = \"guard\": the guard of data stack %u at 0x%08x is not on "
				    "the granule of %u bytes inside the RAM", r->index, r->start, g);
			errors++;
		}
	}
	if (l->ramtext_size)
		snprintf(row(t, GUARD_RAMTEXT, l->ramtext_start, l->ramtext_start + l->ramtext_size, "r-x")->name,
			 sizeof t->rows[0].name, ".ramtext");
	if (l->flash_size)
		snprintf(row(t, GUARD_FLASH, l->flash_start, l->flash_start + l->flash_size, "r-x")->name,
			 sizeof t->rows[0].name, "flash");
	if (l->rom_size)
		snprintf(row(t, GUARD_ROM, l->rom_start, l->rom_start + l->rom_size, "r-x")->name,
			 sizeof t->rows[0].name, "boot rom");
	if (l->ram_size)
		snprintf(row(t, GUARD_RAM, l->ram_start, ram_end, "rw-")->name, sizeof t->rows[0].name, "ram");
	if (l->io_end > l->io_start)
		snprintf(row(t, GUARD_PERIPH, l->io_start, l->io_end, "rw-")->name, sizeof t->rows[0].name,
			 "peripherals");
	/* two guards never share bytes: each names one thing */
	for (uint32_t i = 0; i < t->n; i++)
		for (uint32_t j = i + 1; j < t->n; j++) {
			const struct guard_row *a = &t->rows[i], *b = &t->rows[j];
			if (a->kind > GUARD_DATA || b->kind > GUARD_DATA || a->end <= b->start || b->end <= a->start)
				continue;
			error_plain("[security] mpu = \"guard\": '%s' and '%s' would share bytes at 0x%08x",
				    a->name, b->name, a->start > b->start ? a->start : b->start);
			errors++;
		}
	return errors;
}

uint32_t guard_row_of(const struct guard_table *t, uint32_t addr)
{
	for (uint32_t i = 0; i < t->n; i++)
		if (addr >= t->rows[i].start && addr < t->rows[i].end)
			return i;
	return t->n;
}

/* ---- ARMv8-M's MPU (docs/security.md §4) ------------------------------------- */

int guard_encode_pmsav8(const struct guard_table *t, uint32_t regions, struct guard_pmsav8 *e)
{
	/* every row's start and end, in order: between two of them one row
	 * rules, the first that holds the bytes */
	uint32_t cut[2 * GUARD_MAX_ROWS], nc = 0;
	for (uint32_t i = 0; i < t->n; i++) {
		cut[nc++] = t->rows[i].start;
		cut[nc++] = t->rows[i].end;
	}
	for (uint32_t i = 1; i < nc; i++)
		for (uint32_t j = i; j > 0 && cut[j - 1] > cut[j]; j--) {
			uint32_t x = cut[j];
			cut[j] = cut[j - 1];
			cut[j - 1] = x;
		}
	memset(e, 0, sizeof *e);
	/* attribute 0: normal memory, not cached; attribute 1: Device-nGnRE, the
	 * default map's for the peripherals, so they behave as without guards */
	e->mair0 = 0x00000444u;
	/* a run of bytes one row rules is a region; it joins the region before
	 * it when their attributes agree and what lies between them is
	 * nothing (no row, no guard): the boot ROM and flash are one region */
	uint32_t n = 0, joinable = 0, starts[2 * GUARD_MAX_ROWS], ends[2 * GUARD_MAX_ROWS];
	uint32_t rows[2 * GUARD_MAX_ROWS], lasts[2 * GUARD_MAX_ROWS];
	for (uint32_t i = 0; i + 1 < nc; i++) {
		if (cut[i] == cut[i + 1])
			continue;
		uint32_t k = guard_row_of(t, cut[i]);
		if (k == t->n)
			continue;   /* nothing: a hole that may be joined over */
		if (t->rows[k].kind <= GUARD_DATA) {
			joinable = 0;   /* a guard: a hole that stays one */
			continue;
		}
		const struct guard_row *r = &t->rows[k];
		if (n && joinable) {
			const struct guard_row *p = &t->rows[rows[n - 1]];
			if (p->w == r->w && p->x == r->x && (p->kind == GUARD_PERIPH) == (r->kind == GUARD_PERIPH)) {
				ends[n - 1] = cut[i + 1];
				lasts[n - 1] = k;
				continue;
			}
		}
		starts[n] = cut[i];
		ends[n] = cut[i + 1];
		rows[n] = lasts[n] = k;
		n++;
		joinable = 1;
	}
	if (n > regions || n > GUARD_MAX_REGIONS) {
		char buf[1200];
		size_t o = 0;
		for (uint32_t i = 0; i < n && o < sizeof buf; i++)
			o += (size_t)snprintf(buf + o, sizeof buf - o, "%s%s%s%s 0x%08x..0x%08x", i ? ", " : "",
					      t->rows[rows[i]].name, lasts[i] != rows[i] ? " .. " : "",
					      lasts[i] != rows[i] ? t->rows[lasts[i]].name : "", starts[i], ends[i]);
		error_plain("[security] mpu = \"guard\": the layout needs %u regions and the %s's MPU has %u "
			    "(PROTECT.regions): %s; each guard inside the RAM splits it once more, so fewer "
			    "data stacks, no #[ram] code or no core block makes it fit", n, t->part, regions, buf);
		return 1;
	}
	for (uint32_t i = 0; i < n; i++) {
		const struct guard_row *r = &t->rows[rows[i]];
		/* RBAR: BASE, SH 0, AP 00 (read and write, privileged) or 10
		 * (read-only, privileged), XN; RLAR: LIMIT, AttrIndx, EN */
		e->rbar[i] = starts[i] | (r->w ? 0u : 2u) << 1 | (r->x ? 0u : 1u);
		e->rlar[i] = (ends[i] - 32) | (r->kind == GUARD_PERIPH ? 1u : 0u) << 1 | 1u;
		e->row[i] = (uint8_t)rows[i];
		e->last[i] = (uint8_t)lasts[i];
	}
	e->n = n;
	return 0;
}

/* ---- the dump (docs/security.md §7) ------------------------------------------ */

/* The rows and the limits, after the header line. */
static void print_rows(const struct guard_table *t, FILE *out)
{
	fprintf(out, " row  region                 start       end         access       bytes\n");
	for (uint32_t i = 0; i < t->n; i++) {
		const struct guard_row *r = &t->rows[i];
		fprintf(out, " %3u  %-21s  0x%08x  0x%08x  %c%c%c     %10" PRIu32 "\n", i, r->name, r->start,
			r->end, r->r ? 'r' : '-', r->w ? 'w' : '-', r->x ? 'x' : '-', r->end - r->start);
	}
	fprintf(out, " %3u  outside every region\n", t->n);
	for (uint32_t c = 0; c < GUARD_MAX_CORES; c++)
		if (t->limit[c])
			fprintf(out, "limit    core %u: the stack pointer stays at or above 0x%08x\n", c, t->limit[c]);
}

static uint32_t guards_of(const struct guard_table *t, uint32_t *bytes)
{
	uint32_t guards = 0;
	*bytes = 0;
	for (uint32_t i = 0; i < t->n; i++)
		if (t->rows[i].kind <= GUARD_DATA) {
			guards++;
			*bytes += t->rows[i].end - t->rows[i].start;
		}
	return guards;
}

void guard_print(const struct guard_table *t, const struct guard_pmsav8 *e, uint32_t regions, FILE *out)
{
	uint32_t bytes, guards = guards_of(t, &bytes);
	fprintf(out, "mpu      guard on the %s: %u guard%s of %u bytes (%u bytes of RAM)", t->part, guards,
		guards == 1 ? "" : "s", t->granule, bytes);
	if (e)
		fprintf(out, ", %u of %u regions", e->n, regions);
	fputc('\n', out);
	print_rows(t, out);
	if (!e)
		return;
	for (uint32_t i = 0; i < e->n; i++) {
		fprintf(out, "pmsav8   region %u  RBAR 0x%08x  RLAR 0x%08x  0x%08x..0x%08x  %s", i, e->rbar[i],
			e->rlar[i], e->rbar[i] & ~31u, (e->rlar[i] | 31u) + 1, t->rows[e->row[i]].name);
		if (e->last[i] != e->row[i])
			fprintf(out, " .. %s", t->rows[e->last[i]].name);
		fputc('\n', out);
	}
	fprintf(out, "pmsav8   MAIR0 0x%08x, CTRL 0x00000001 (ENABLE; no PRIVDEFENA: a guard is a hole)\n",
		e->mair0);
}

/* ---- RISC-V's PMP (docs/security.md §10) ---------------------------------------- */

static int perms(const struct guard_row *r)
{
	return r->r | r->w << 1 | r->x << 2;
}

/* Do rows 0..upto cover every byte of [lo, hi)? */
static int covered(const struct guard_table *t, uint32_t upto, uint64_t lo, uint64_t hi)
{
	while (lo < hi) {
		uint64_t next = lo;
		for (uint32_t k = 0; k <= upto && k < t->n; k++)
			if (t->rows[k].start <= lo && lo < t->rows[k].end && t->rows[k].end > next)
				next = t->rows[k].end;
		if (next == lo)
			return 0;
		lo = next;
	}
	return 1;
}

/* May row i's entry match all of [lo, hi)? Its bytes beyond the row are
 * an earlier row's (decided by an earlier entry), or no later row's that
 * allows something else: a gap, where machine mode without an entry would
 * be allowed everything, gets the row's permissions, which is no more. */
static int widen_ok(const struct guard_table *t, uint32_t i, uint64_t lo, uint64_t hi)
{
	for (uint32_t j = i + 1; j < t->n; j++) {
		const struct guard_row *r = &t->rows[j];
		if (perms(r) == perms(&t->rows[i]))
			continue;
		uint64_t a = r->start > lo ? r->start : lo, b = r->end < hi ? r->end : hi;
		if (a < b && !covered(t, i, a, b))
			return 0;
	}
	return 1;
}

static void entry(struct guard_pmp *e, uint32_t *n, uint32_t row, uint8_t cfg, uint32_t addr, uint32_t lo,
		  uint64_t hi)
{
	if (*n < GUARD_MAX_REGIONS) {
		e->addr[*n] = addr;
		e->cfg[*n] = cfg;
		e->row[*n] = (uint8_t)row;
		e->lo[*n] = lo;
		e->hi[*n] = hi;
	}
	(*n)++;
}

static void napot(struct guard_pmp *e, uint32_t *n, uint32_t row, uint8_t perm, uint32_t base, uint64_t size)
{
	if (size == 4)
		entry(e, n, row, GUARD_PMP_L | GUARD_PMP_NA4 | perm, base >> 2, base, base + 4);
	else
		entry(e, n, row, GUARD_PMP_L | GUARD_PMP_NAPOT | perm, (uint32_t)((base >> 2) | ((size >> 3) - 1)),
		      base, base + size);
}

int guard_encode_pmp(const struct guard_table *t, uint32_t entries, int tor, struct guard_pmp *e)
{
	memset(e, 0, sizeof *e);
	uint32_t n = 0;
	for (uint32_t i = 0; i < t->n; i++) {
		const struct guard_row *r = &t->rows[i];
		uint8_t perm = (uint8_t)perms(r);
		uint64_t s = r->start, end = r->end, size = 4;
		/* the smallest aligned power of two that holds the row */
		while ((s & ~(size - 1)) + size < end)
			size <<= 1;
		uint64_t base = s & ~(size - 1);
		if (base == s && size == end - s) {
			napot(e, &n, i, perm, (uint32_t)s, size);   /* the row is one */
		} else if (widen_ok(t, i, base, base + size)) {
			napot(e, &n, i, perm, (uint32_t)base, size);
		} else if (tor) {
			entry(e, &n, i, GUARD_PMP_L, (uint32_t)(s >> 2), (uint32_t)s, s);
			entry(e, &n, i, GUARD_PMP_L | GUARD_PMP_TOR | perm, (uint32_t)(end >> 2), (uint32_t)s, end);
		} else {
			/* no TOR: the row in aligned powers of two, largest first */
			for (uint64_t x = s; x < end;) {
				uint64_t z = 4;
				while (!(x & z) && z < (1ull << 32) && x + 2 * z <= end)
					z <<= 1;
				napot(e, &n, i, perm, (uint32_t)x, z);
				x += z;
			}
		}
	}
	if (n > entries || n > GUARD_MAX_REGIONS) {
		char buf[1200];
		size_t o = 0;
		for (uint32_t i = 0; i < t->n && o < sizeof buf; i++) {
			uint32_t k = 0;
			for (uint32_t j = 0; j < n && j < GUARD_MAX_REGIONS; j++)
				k += e->row[j] == i;
			o += (size_t)snprintf(buf + o, sizeof buf - o, "%s%s %u", i ? ", " : "", t->rows[i].name, k);
		}
		error_plain("[security] mpu = \"guard\": the layout needs %u PMP entries and the %s has %u "
			    "(PROTECT.regions): %s; a row that is not an aligned power of two takes %s, so fewer "
			    "data stacks or no #[ram] code makes it fit", n, t->part, entries, buf,
			    tor ? "two (TOR)" : "one per aligned power of two in it (the unit has no TOR)");
		return 1;
	}
	e->n = n;
	return 0;
}

uint32_t guard_pmpcfg(const struct guard_pmp *e, uint32_t k)
{
	uint32_t w = 0;
	for (uint32_t j = 0; j < 4; j++)
		if (4 * k + j < e->n)
			w |= (uint32_t)e->cfg[4 * k + j] << (8 * j);
	return w;
}

void guard_print_pmp(const struct guard_table *t, const struct guard_pmp *e, uint32_t entries, FILE *out)
{
	static const char *const modes[4] = {"OFF", "TOR", "NA4", "NAPOT"};
	uint32_t bytes, guards = guards_of(t, &bytes);
	fprintf(out, "mpu      guard on the %s: %u guard%s (%u bytes of RAM), %u of %u PMP entries\n", t->part,
		guards, guards == 1 ? "" : "s", bytes, e->n, entries);
	print_rows(t, out);
	for (uint32_t i = 0; i < e->n; i++) {
		uint8_t c = e->cfg[i];
		fprintf(out, "pmp      entry %2u  pmpaddr 0x%08x  cfg 0x%02x  L %-5s %c%c%c", i, e->addr[i], c,
			modes[(c >> 3) & 3], c & 1 ? 'r' : '-', c & 2 ? 'w' : '-', c & 4 ? 'x' : '-');
		if ((c & GUARD_PMP_NAPOT) == 0)
			fprintf(out, "  (the base of the TOR entry after it)  %s\n", t->rows[e->row[i]].name);
		else
			fprintf(out, "  0x%08x..0x%08" PRIx64 "  %s\n", e->lo[i], e->hi[i], t->rows[e->row[i]].name);
	}
	fprintf(out, "pmp      pmpcfg");
	for (uint32_t k = 0; k < (entries + 3) / 4; k++)
		fprintf(out, "%s%u 0x%08x", k ? ", pmpcfg" : "", k, guard_pmpcfg(e, k));
	fprintf(out, " (every entry locked: it binds machine mode; an address no entry matches is allowed)\n");
}

int guard_trap_of(const struct guard_table *t, uint16_t w, uint32_t beside, char *buf, size_t n)
{
	static const char *const kinds[5] = {"", "data access", "instruction fetch", "stack overflow",
					     "fault"};
	unsigned kind = (w >> 8) & 15, k = w & 0xFF;
	uint32_t a = ~beside;
	if (((w >> 12) & 7) != 4 || kind < GUARD_TRAP_DATA || kind > GUARD_TRAP_OTHER || k != guard_row_of(t, a))
		return 0;
	if (k < t->n)
		snprintf(buf, n, "%s in '%s' (row %u) at 0x%08x", kinds[kind], t->rows[k].name, k, a);
	else
		snprintf(buf, n, "%s outside every region (row %u) at 0x%08x", kinds[kind], k, a);
	return 1;
}
