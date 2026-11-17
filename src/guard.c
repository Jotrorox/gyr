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
	return m->protect.kind == MF_PROT_PMSAV8 || m->protect.kind == MF_PROT_PMP ? m->protect.granule : 0;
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
		uint32_t top = l->cores[i].top, floor = up(l->statics_end, g);
		for (uint32_t j = 0; j < l->ncores; j++)
			if (j != i && l->cores[j].top < top && up(l->cores[j].top, g) > floor)
				floor = up(l->cores[j].top, g);
		struct guard_row *r = row(t, GUARD_STACK, floor, floor + g, "---");
		r->index = l->cores[i].core;
		if (t->single)
			snprintf(r->name, sizeof r->name, "guard: main stack");
		else
			snprintf(r->name, sizeof r->name, "guard: core %u stack", r->index);
		if (floor < l->ram_start || floor + g > top || top > ram_end) {
			error_plain("[security] mpu = \"guard\": no room for the %u-byte guard under %s: the "
				    "stack's top is 0x%08x and what lies below it ends at 0x%08x", g,
				    t->single ? "the main stack" : r->name + 7, top, floor);
			errors++;
		}
		if (r->index < GUARD_MAX_CORES)
			t->limit[r->index] = floor + g;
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

void guard_print(const struct guard_table *t, const struct guard_pmsav8 *e, uint32_t regions, FILE *out)
{
	uint32_t guards = 0, bytes = 0;
	for (uint32_t i = 0; i < t->n; i++)
		if (t->rows[i].kind <= GUARD_DATA) {
			guards++;
			bytes += t->rows[i].end - t->rows[i].start;
		}
	fprintf(out, "mpu      guard on the %s: %u guard%s of %u bytes (%u bytes of RAM)", t->part, guards,
		guards == 1 ? "" : "s", t->granule, bytes);
	if (e)
		fprintf(out, ", %u of %u regions", e->n, regions);
	fprintf(out, "\n row  region                 start       end         access       bytes\n");
	for (uint32_t i = 0; i < t->n; i++) {
		const struct guard_row *r = &t->rows[i];
		fprintf(out, " %3u  %-21s  0x%08x  0x%08x  %c%c%c     %10" PRIu32 "\n", i, r->name, r->start,
			r->end, r->r ? 'r' : '-', r->w ? 'w' : '-', r->x ? 'x' : '-', r->end - r->start);
	}
	fprintf(out, " %3u  outside every region\n", t->n);
	for (uint32_t c = 0; c < GUARD_MAX_CORES; c++)
		if (t->limit[c])
			fprintf(out, "limit    core %u: the stack pointer stays at or above 0x%08x\n", c, t->limit[c]);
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
