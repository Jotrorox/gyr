/* loaded.c: a core another core loads (Phase 3 task 59) — its block's
 * program built by the RV32 backend as an image of its own, linked in its
 * code region under its CORES section (the ESP32-C6's LP core: lp_sram,
 * 16 KB for code, data, stack and the shared statics together), and put
 * into core 0's image as the flash constant @core.NAME.image that
 * core.NAME.start() hands to the manifest's core_start. The specification
 * is docs/cores.md §11 and docs/rv32.md §16. */

#include "loaded.h"

#include "diag.h"
#include "manifest.h"
#include "power.h"
#include "rv32.h"
#include "thumb.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define LOADED_TABLE 0x80         /* a loaded core's vector table: 32 entries of 4 bytes */
#define LOADED_SLACK 64           /* room left between its image and its statics for the second layout */

static uint32_t align16(uint32_t a)
{
	return (a + 15) & ~15u;
}

/* The core's program as an image of its own: core 0's flags (its entry is
 * its image's main), the statics of its own region its own. */
static int prepare(struct program *p, struct ir_program *lp, int region)
{
	int errors = 0;
	for (uint32_t i = 0; i < lp->nfuncs; i++) {
		struct ir_func *f = lp->funcs[i];
		f->core = 0;
		if (f->flags & IRF_CORE) {
			f->flags &= ~(uint32_t)IRF_CORE;
			if (!(f->flags & (IRF_START | IRF_MAIN)))
				f->flags |= IRF_MAIN;
		}
	}
	for (uint32_t i = 0; i < lp->nstatics; i++) {
		struct ir_static *s = lp->statics[i];
		if (!s->region || s->ext)
			continue;
		if ((int)s->region - 1 == region) {
			s->region = 0;   /* its own region: where its statics are anyway */
			continue;
		}
		error_at(s->sp, "static %s is in %s, which core %s does not reach (docs/cores.md §11)", s->name,
			 p->manifest->regions[s->region - 1].name, p->manifest->cores[lp->core].name);
		errors++;
	}
	return errors;
}

/* The part as core k sees it (docs/rv32.md §16). */
static struct manifest *view_of(struct program *p, int k, uint32_t top)
{
	const struct manifest *m = p->manifest;
	const struct mf_core *c = &m->cores[k];
	const struct mf_region *r = &m->regions[c->code];
	struct manifest *v = arena_alloc(&p->a, sizeof *v);
	*v = *m;
	v->view_core = c;
	v->flash.start = r->start, v->flash.size = r->size, v->flash.page = 0;
	v->sram.start = r->start, v->sram.size = r->size;
	v->reserved = 0;
	v->riscv.boot = c->vectors ? c->vectors : r->start;
	v->riscv.stack = top;
	v->riscv.vector_align = 4;
	v->riscv.irqc = "lp";
	v->riscv.matrix = 0;
	v->riscv.lines = 0;
	v->riscv.isa = c->isa;
	v->imagedef.present = 0;
	v->rvlaunch.method = NULL;
	v->rvlaunch.nstacks = 0;
	v->ncores = 0;
	v->wake_reset.reg = 0;
	return v;
}

/* The image's end in its region (its last byte + 1). */
static uint32_t image_end(const struct thumb_image *img)
{
	return img->base + img->size;
}

int loaded_build(struct program *p, struct ir_program *ir, int opt, struct thumb_image *li[4])
{
	const struct manifest *m = p->manifest;
	int k = 0;
	for (int c = 1; c < 4 && !k; c++)
		if (ir->loaded[c])
			k = c;
	struct ir_program *lp = k ? ir->loaded[k] : NULL;
	int region = lp ? (int)m->cores[k].code : -1;
	uint32_t low = power_place(p, ir, lp, region);
	if (diag_error_count())
		return 1;
	if (!lp)
		return 0;
	ir_select_variants(lp);
	if (prepare(p, lp, region))
		return 1;
	const struct mf_core *c = &m->cores[k];
	/* its tier's preset (docs/deps.md §7): below tier 1 there are no data
	 * stacks */
	if (c->tier < 1 && lp->ds_region) {
		error_at(p->cores[k]->nsp, "core %s's program is compiled under tier %u, which has no data stacks "
			 "(datastacks), and it uses one (a growing array, docs/stacks.md): keep it to fixed sizes "
			 "(docs/cores.md §11)", c->name, c->tier);
		return 1;
	}
	const struct mf_region *r = &m->regions[c->code];
	if (!c->load.present) {
		error_at(p->cores[k]->nsp, "core %s is loaded by core %s, and the %s's manifest gives no "
			 "LOADED_CORES row for it: where it starts and how its interrupts arrive "
			 "(docs/manifest.md §25.1)", c->name, m->cores[c->loaded_by].name, m->name);
		return 1;
	}
	uint32_t base = c->vectors ? c->vectors : r->start;
	if (c->load.entry != base + LOADED_TABLE) {
		error_at(p->cores[k]->nsp, "core %s starts at 0x%08" PRIx32 " (LOADED_CORES), and its image's "
			 "startup follows its vector table, at 0x%08" PRIx32 " (docs/rv32.md §16)", c->name,
			 c->load.entry, base + LOADED_TABLE);
		return 1;
	}
	uint32_t top = low ? low & ~15u : r->start + r->size;
	struct manifest *v = view_of(p, k, top);
	/* Two layouts: the first finds the image's size with the statics over
	 * it (only its size counts), the next puts them right after it (their
	 * addresses barely change the code's size; a third if they did). */
	uint32_t sb = align16(base + LOADED_TABLE);
	struct thumb_image *img = NULL;
	for (int pass = 0; pass < 3; pass++) {
		thumb_free(img);
		img = rv32_build_view(lp, opt, v, sb);
		if (!img)
			return 1;
		if (pass && image_end(img) <= sb)
			break;
		sb = align16(image_end(img) + LOADED_SLACK);
	}
	uint32_t statics_end = img->bss_start + img->bss_size;
	uint64_t stack = img->stack ? img->stack_bound : 0;
	if (image_end(img) > sb || statics_end > img->stack_top || img->stack_top - statics_end < stack) {
		error_at(p->cores[k]->nsp, "core %s's program does not fit its %" PRIu32 " bytes of %s: its image "
			 "%" PRIu32 " bytes, its statics %" PRIu32 ", its stack %" PRIu64 " (mote stack), the shared "
			 "statics %" PRIu32 " (docs/cores.md §11)", c->name, r->size, r->name, img->size,
			 img->data_size + img->bss_size, stack, r->start + r->size - top);
		thumb_free(img);
		return 1;
	}
	/* the bytes core_start copies: their address, their words, the image */
	char name[64];
	snprintf(name, sizeof name, "core.%s.image", c->name);
	struct ir_static *s = NULL;
	for (uint32_t i = 0; i < ir->nstatics && !s; i++)
		if (!strcmp(ir->statics[i]->name, name))
			s = ir->statics[i];
	if (s) {
		uint32_t words = (img->size + 3) / 4;
		uint8_t *b = arena_alloc(&ir->a, 8 + 4 * words);
		memset(b, 0, 8 + 4 * words);
		for (int i = 0; i < 4; i++) {
			b[i] = (uint8_t)(img->base >> 8 * i);
			b[4 + i] = (uint8_t)(words >> 8 * i);
		}
		memcpy(b + 8, img->bytes, img->size);
		s->blob = b;
		s->blob_len = 8 + 4 * words;
	} else {
		warning_at(p->cores[k]->nsp, "core %s { … } is never started: core.%s.start() in core %s's program "
			   "copies its image into %s and starts it (docs/cores.md §11)", c->name, c->name,
			   m->cores[c->loaded_by].name, r->name);
	}
	li[k] = img;
	return 0;
}

void loaded_attach(struct thumb_image *img, struct thumb_image *lk, int k)
{
	img->loaded_img[k] = lk;
	const struct manifest *v = lk->m;
	const struct mf_core *c = v->view_core;
	const struct manifest *m = img->m;
	const struct mf_region *r = &m->regions[c->code];
	uint32_t code = lk->code_end - lk->base, shared = r->start + r->size - v->riscv.stack;
	uint32_t statics = lk->data_size + lk->bss_size;
	uint64_t stack = lk->stack ? lk->stack_bound : 0;
	uint64_t total = lk->size + statics + stack + lk->reserved + shared;
	snprintf(img->core_line[k], sizeof img->core_line[k], "core %-4s image %" PRIu32 " bytes at 0x%08" PRIx32
		 " (code %" PRIu32 "), statics %" PRIu32 ", stack %" PRIu64 " from 0x%08" PRIx32 ", shared %" PRIu32
		 ": %" PRIu64 " of %s's %" PRIu32 " bytes; loaded by %s via %s, %" PRIu64 " Hz, tier %u, the %s "
		 "executor", c->name, lk->size, lk->base, code, statics, stack, lk->stack_top, shared, total, r->name,
		 r->size, m->cores[c->loaded_by].name, c->via, c->clock_hz, c->tier, c->exec_full ? "full" : "micro");
}
