/* mote link (docs/link.md §8): the dump of an archive or object, and the
 * linker on its own: C objects linked at given addresses into a flat
 * image, with no Mote program around them. It is how the linker is
 * tested for an ISA no backend emits yet, and what shows a vendor
 * archive's unresolved symbols before any Mote code calls it. */

#include "diag.h"
#include "driver.h"
#include "link.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static int number(const char *s, uint32_t *out)
{
	char *end;
	errno = 0;
	unsigned long long v = strtoull(s, &end, 0);
	if (errno || end == s || *end || v > UINT32_MAX)
		return -1;
	*out = (uint32_t)v;
	return 0;
}

/* NAME=ADDRESS or ADDRESS=NAME: the name in a, the number in *v. */
static const char *pair(arena *a, const char *s, int name_first, uint32_t *v)
{
	const char *eq = strchr(s, '=');
	if (!eq || eq == s || !eq[1])
		return NULL;
	const char *num = name_first ? eq + 1 : arena_strndup(a, s, (size_t)(eq - s));
	const char *name = name_first ? arena_strndup(a, s, (size_t)(eq - s)) : eq + 1;
	return number(num, v) == 0 ? name : NULL;
}

struct defs {
	const char *name[OPTS_MAX_LINK];
	uint32_t addr[OPTS_MAX_LINK];
	int n;
};

static int lookup(void *ctx, const char *name, uint32_t *addr, int *thumb)
{
	const struct defs *d = ctx;
	for (int i = 0; i < d->n; i++)
		if (!strcmp(d->name[i], name)) {
			*addr = d->addr[i] & ~1u;
			*thumb = d->addr[i] & 1;
			return 0;
		}
	return -1;
}

static void hex_record(FILE *f, unsigned type, unsigned addr, const uint8_t *d, unsigned n)
{
	unsigned sum = n + (addr >> 8) + (addr & 0xff) + type;
	fprintf(f, ":%02X%04X%02X", n, addr & 0xffff, type);
	for (unsigned i = 0; i < n; i++) {
		fprintf(f, "%02X", d[i]);
		sum += d[i];
	}
	fprintf(f, "%02X\n", (0x100 - (sum & 0xff)) & 0xff);
}

static void hex_bytes(FILE *f, uint32_t addr, const uint8_t *d, uint32_t n)
{
	uint32_t upper = UINT32_MAX;
	for (uint32_t i = 0; i < n;) {
		uint32_t a = addr + i, k = n - i < 16 ? n - i : 16;
		if (k > 0x10000 - (a & 0xffff))
			k = 0x10000 - (a & 0xffff);
		if (a >> 16 != upper) {
			upper = a >> 16;
			uint8_t u[2] = {(uint8_t)(upper >> 8), (uint8_t)upper};
			hex_record(f, 4, 0, u, 2);
		}
		hex_record(f, 0, a & 0xffff, d + i, k);
		i += k;
	}
}

static int write_bin(const char *path, const uint8_t *d, uint32_t n)
{
	FILE *f = fopen(path, "wb");
	if (!f || (n && fwrite(d, 1, n, f) != n) || fclose(f) != 0) {
		error_plain("cannot write '%s': %s", path, strerror(errno));
		return -1;
	}
	return 0;
}

int cmd_link(const struct opts *o)
{
	if (o->ninputs == 0) {
		fprintf(stderr, "mote link: no input (mote link --dump FILE.a|FILE.o, or mote link --isa "
				"thumb|thumb2|rv32|rv32e --flash ADDR --data ADDR --bss ADDR FILE…)\n");
		return EXIT_USAGE;
	}
	if (o->dump) {
		int rc = 0;
		for (int i = 0; i < o->ninputs; i++)
			rc |= link_dump_file(o->inputs[i], stdout);
		diag_summary();
		return rc || diag_error_count() ? EXIT_ERRORS : EXIT_OK;
	}
	arena a = {0};
	const char *isa = NULL, *flash_out = NULL, *data_out = NULL;
	uint32_t base[LINK__NREGIONS] = {0x10000000, 0x20000000, 0x20000000};
	int have[LINK__NREGIONS] = {0};
	for (int i = 0; i < o->nlink; i++) {
		const char *k = o->link_key[i], *v = o->link_val[i];
		int r = !strcmp(k, "--flash") ? LINK_FLASH : !strcmp(k, "--data") ? LINK_DATA
			: !strcmp(k, "--bss") ? LINK_BSS : -1;
		if (!strcmp(k, "--isa")) {
			isa = v;
		} else if (!strcmp(k, "--flash-out")) {
			flash_out = v;
		} else if (!strcmp(k, "--data-out")) {
			data_out = v;
		} else if (r >= 0) {
			if (number(v, &base[r]) != 0) {
				fprintf(stderr, "mote link: %s takes an address, not '%s'\n", k, v);
				return EXIT_USAGE;
			}
			have[r] = 1;
		}
	}
	if (!isa || (strcmp(isa, "thumb") && strcmp(isa, "thumb2") && strcmp(isa, "rv32") &&
		     strcmp(isa, "rv32e"))) {
		fprintf(stderr, "mote link: --isa thumb (ARMv6-M), thumb2 (ARMv8-M Main), rv32 or rv32e says "
				"what the objects are for\n");
		return EXIT_USAGE;
	}
	struct link *L = link_new(&a, isa[0] == 't' ? LINK_THUMB : LINK_RV32,
				   !strcmp(isa, "rv32e") || !strcmp(isa, "thumb2"));
	struct defs d = {.n = 0};
	for (int i = 0; i < o->nlink; i++) {
		const char *k = o->link_key[i], *v = o->link_val[i];
		if (!strcmp(k, "--want")) {
			link_want(L, v, "the command line");
		} else if (!strcmp(k, "--ram-section")) {
			link_ram_sections(L, v);
		} else if (!strcmp(k, "--symbols")) {
			link_add_symbols(L, v);
		} else if (!strcmp(k, "--heap")) {
			uint32_t n;
			if (number(v, &n) != 0 || n == 0) {
				fprintf(stderr, "mote link: --heap takes a number of bytes, not '%s'\n", v);
				arena_free(&a);
				return EXIT_USAGE;
			}
			link_heap(L, n);
		} else if (!strcmp(k, "--define")) {
			const char *name = pair(&a, v, 1, &d.addr[d.n]);
			if (!name) {
				fprintf(stderr, "mote link: --define takes NAME=ADDRESS, not '%s'\n", v);
				arena_free(&a);
				return EXIT_USAGE;
			}
			d.name[d.n++] = name;
			link_provide(L, name);
		}
	}
	for (int i = 0; i < o->ninputs; i++)
		link_add_file(L, o->inputs[i]);
	int rc = link_resolve(L);
	if (rc == 0) {
		/* .bss follows .data when the command line does not place it */
		if (!have[LINK_BSS]) {
			uint32_t al = link_align(L, LINK_BSS);
			base[LINK_BSS] = (base[LINK_DATA] + link_size(L, LINK_DATA) + al - 1) & ~(al - 1);
		}
		rc = link_finish(L, base, lookup, &d);
	}
	if (rc == 0 && o->map)
		link_print_map(L, stdout);
	/* --word ADDRESS=SYMBOL: the symbol's address as a word of the image, where
	 * code that was not linked here finds it */
	uint32_t words[OPTS_MAX_LINK][2];
	int nwords = 0;
	for (int i = 0; rc == 0 && i < o->nlink; i++) {
		if (strcmp(o->link_key[i], "--word"))
			continue;
		uint32_t at, v;
		const char *name = pair(&a, o->link_val[i], 0, &at);
		if (!name) {
			fprintf(stderr, "mote link: --word takes ADDRESS=SYMBOL, not '%s'\n", o->link_val[i]);
			arena_free(&a);
			return EXIT_USAGE;
		}
		if (link_symbol(L, name, &v) != 0) {
			error_plain("--word %s: no object linked defines '%s'", o->link_val[i], name);
			rc = -1;
			break;
		}
		words[nwords][0] = at;
		words[nwords++][1] = v;
	}
	if (rc == 0 && flash_out)
		rc = write_bin(flash_out, link_bytes(L, LINK_FLASH), link_size(L, LINK_FLASH));
	if (rc == 0 && data_out)
		rc = write_bin(data_out, link_bytes(L, LINK_DATA), link_size(L, LINK_DATA));
	if (rc == 0 && o->output) {
		FILE *f = strcmp(o->output, "-") ? fopen(o->output, "w") : stdout;
		if (!f) {
			error_plain("cannot write '%s': %s", o->output, strerror(errno));
			rc = -1;
		} else {
			for (int i = 0; i < nwords; i++) {
				uint8_t w[4] = {(uint8_t)words[i][1], (uint8_t)(words[i][1] >> 8),
						(uint8_t)(words[i][1] >> 16), (uint8_t)(words[i][1] >> 24)};
				hex_bytes(f, words[i][0], w, 4);
			}
			hex_bytes(f, base[LINK_FLASH], link_bytes(L, LINK_FLASH), link_size(L, LINK_FLASH));
			hex_bytes(f, base[LINK_DATA], link_bytes(L, LINK_DATA), link_size(L, LINK_DATA));
			hex_record(f, 1, 0, NULL, 0);
			if (f != stdout && fclose(f) != 0) {
				error_plain("cannot write '%s': %s", o->output, strerror(errno));
				rc = -1;
			}
		}
	}
	if (rc == 0 && !o->map && !o->output && !flash_out && !data_out)
		link_print_map(L, stdout);
	arena_free(&a);
	diag_summary();
	return rc || diag_error_count() ? EXIT_ERRORS : EXIT_OK;
}
