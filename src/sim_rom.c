#define _POSIX_C_SOURCE 200809L   /* strnlen, fileno */
/* sim_rom.c: a part's mask ROM on the machine of the Cortex-M and RV32
 * simulator (docs/sim_esp.md §14, Phase 3 task 60): Espressif's ELF file of
 * the ROM checked against the SHA-256 its manifest's MASK_ROM records, its
 * sections placed at their addresses (code and constants in the ROM's
 * regions, the initial values of its data in SRAM), its function symbols
 * kept, and the calls a run makes into it counted for the report.
 *
 * The file's bytes come from the driver (file I/O is the driver's); this
 * reads them within fixed limits and allocates from the simulator's arena. */

#include "sim_cm_impl.h"
#include "sha256.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#define MASKROM_MAX_SECTIONS 512     /* section headers of the ELF file */
#define MASKROM_MAX_SYMS 16384       /* function symbols kept */
#define MASKROM_MAX_CALLED 512       /* distinct functions the report counts calls of */
#define MASKROM_LISTED 24            /* functions the report lists, most called first */

struct rom_sym {
	uint32_t addr, size;
	const char *name;
	uint8_t jt;                  /* an entry of the fixed jump table */
};

struct cms_maskrom {
	struct rom_sym *syms;        /* by address */
	uint32_t nsyms;
	uint32_t sections;           /* sections placed */
	uint64_t bytes;              /* their bytes */
	uint64_t calls, insns;       /* entries into the ROM from outside it; instructions in it */
	struct { uint32_t sym; uint64_t n; } called[MASKROM_MAX_CALLED];
	uint32_t ncalled;
	uint64_t other;              /* entries past MASKROM_MAX_CALLED functions, or at no symbol */
};

int cms_maskrom_sha(const char *hex, uint8_t out[32])
{
	if (strlen(hex) != 64)
		return -1;
	for (int k = 0; k < 64; k++) {
		char ch = hex[k];
		int v = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10
			: ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
		if (v < 0)
			return -1;
		out[k / 2] = (uint8_t)(k & 1 ? out[k / 2] | v : v << 4);
	}
	return 0;
}

static uint32_t rd16(const uint8_t *b) { return (uint32_t)b[0] | (uint32_t)b[1] << 8; }
static uint32_t rd32(const uint8_t *b) { return rd16(b) | rd16(b + 2) << 16; }

/* Does region r hold the mask ROM's bytes (a mirror of it included)? */
static int rom_region(const struct cms *s, int r)
{
	return r >= 0 && r < 32 && (s->m.maskrom_regions >> r & 1);
}

static int by_addr(const void *x, const void *y)
{
	const struct rom_sym *a = x, *b = y;
	return a->addr < b->addr ? -1 : a->addr > b->addr ? 1 : strcmp(a->name, b->name);
}

/* The bytes of one section at its address: in the ROM's regions, or in a
 * region of RAM (the data's initial values, as the ROM's startup leaves
 * them); a section may run on from one region into the next (the C3's
 * code from rom0 into rom1). 0, or -1 when a byte is in no such region. */
static int place(struct cms *s, uint32_t addr, const uint8_t *b, uint32_t n)
{
	while (n) {
		int r = cms_region_of(s, addr);
		if (r < 0 || !s->mem[r] || (s->m.regions[r].kind != CM_MEM_RAM && !rom_region(s, r)))
			return -1;
		const struct cm_region *g = &s->m.regions[r];
		uint32_t k = g->size - (addr - g->base);
		if (k > n)
			k = n;
		memcpy(s->mem[r] + (addr - g->base), b, k);
		addr += k, b += k, n -= k;
	}
	return 0;
}

/* A symbol table entry the report names: 1 a function (STT_FUNC), 2 a
 * jump table entry __call_NAME (STT_NOTYPE), 0 neither. */
static int is_fn(const uint8_t *e, const uint8_t *strs, uint32_t ssz)
{
	uint32_t nm = rd32(e);
	if (nm >= ssz)
		return 0;
	if ((e[12] & 15) == 2)
		return 1;
	return (e[12] & 15) == 0 && ssz - nm > 8 && !memcmp(strs + nm, "__call_", 7) && strs[nm + 7] ? 2 : 0;
}

int cms_load_maskrom(struct cms *s, const char *path, const uint8_t *b, size_t n)
{
	const char *file = s->m.maskrom_file;
	if (!file[0] || !s->m.maskrom_regions) {
		error_plain("%s: the %s has no mask ROM for the simulator to load (no MASK_ROM in its "
			    "manifest, no maskrom in its machine record)", path, s->m.name);
		return -1;
	}
	uint8_t dg[SHA256_LEN];
	sha256(b, n, dg);
	if (memcmp(dg, s->m.maskrom_sha, SHA256_LEN)) {
		char got[65], want[65];
		for (int k = 0; k < SHA256_LEN; k++) {
			snprintf(got + 2 * k, 3, "%02x", dg[k]);
			snprintf(want + 2 * k, 3, "%02x", s->m.maskrom_sha[k]);
		}
		error_plain("%s is not the %s's mask ROM, %s: its SHA-256 is %s (%zu bytes), MASK_ROM.sha256 "
			    "is %s", path, s->m.name, file, got, n, want);
		return -1;
	}
	/* an ELF32 executable for RISC-V, little-endian (the ELF specification;
	 * EM_RISCV 243) */
	if (n < 52 || memcmp(b, "\177ELF", 4) || b[4] != 1 || b[5] != 1 || rd16(b + 16) != 2 ||
	    rd16(b + 18) != 243) {
		error_plain("%s: not an ELF32 executable for RISC-V, little-endian", path);
		return -1;
	}
	uint32_t shoff = rd32(b + 32), shentsize = rd16(b + 46), shnum = rd16(b + 48), shstrndx = rd16(b + 50);
	if (shentsize != 40 || shnum > MASKROM_MAX_SECTIONS || shstrndx >= shnum ||
	    (uint64_t)shoff + (uint64_t)shnum * 40 > n) {
		error_plain("%s: its section headers are not within the file (at most MASKROM_MAX_SECTIONS = "
			    "%d)", path, MASKROM_MAX_SECTIONS);
		return -1;
	}
	struct cms_maskrom *mr = arena_alloc(s->a, sizeof *mr);
	memset(mr, 0, sizeof *mr);
	const uint8_t *strs = b + shoff + 40 * shstrndx;
	uint32_t stroff = rd32(strs + 16), strsz = rd32(strs + 20);
	if ((uint64_t)stroff + strsz > n) {
		error_plain("%s: its section names are not within the file", path);
		return -1;
	}
	uint32_t symtab = 0, symlink = 0;
	for (uint32_t i = 1; i < shnum; i++) {
		const uint8_t *h = b + shoff + 40 * i;
		uint32_t name = rd32(h), type = rd32(h + 4), flags = rd32(h + 8), addr = rd32(h + 12);
		uint32_t off = rd32(h + 16), size = rd32(h + 20);
		const char *nm = name < strsz ? (const char *)b + stroff + name : "?";
		if (type == 2) {   /* SHT_SYMTAB */
			symtab = i;
			symlink = rd32(h + 24);
		}
		/* SHT_PROGBITS written, allocated or executed: the ROM's code,
		 * constants and its data's initial values (Espressif's data
		 * sections are written but not allocated) */
		if (type != 1 || !size || !(flags & 7))
			continue;
		if ((uint64_t)off + size > n) {
			error_plain("%s: section %.40s is not within the file", path, nm);
			return -1;
		}
		if (place(s, addr, b + off, size) != 0) {
			error_plain("%s: section %.40s, %" PRIu32 " bytes at 0x%08" PRIx32 ", is in neither the "
				    "mask ROM's regions nor a region of RAM of the %s", path, nm, size, addr,
				    s->m.name);
			return -1;
		}
		mr->sections++;
		mr->bytes += size;
	}
	/* the function symbols (STT_FUNC), and the fixed jump table's entries,
	 * __call_NAME (STT_NOTYPE, 4 bytes each, named NAME): the report's
	 * names */
	if (symtab && symlink < shnum) {
		const uint8_t *h = b + shoff + 40 * symtab, *l = b + shoff + 40 * symlink;
		uint32_t off = rd32(h + 16), size = rd32(h + 20), soff = rd32(l + 16), ssz = rd32(l + 20);
		if ((uint64_t)off + size <= n && (uint64_t)soff + ssz <= n && ssz) {
			uint32_t cnt = size / 16, keep = 0;
			for (uint32_t k = 0; k < cnt; k++)
				keep += is_fn(b + off + 16 * k, b + soff, ssz) != 0;
			if (keep > MASKROM_MAX_SYMS) {
				error_plain("%s: %" PRIu32 " function symbols, more than MASKROM_MAX_SYMS = %d", path,
					    keep, MASKROM_MAX_SYMS);
				return -1;
			}
			mr->syms = arena_alloc(s->a, (keep + 1) * sizeof *mr->syms);
			for (uint32_t k = 0; k < cnt; k++) {
				const uint8_t *e = b + off + 16 * k;
				uint32_t nm = rd32(e);
				int kind = is_fn(e, b + soff, ssz);
				if (!kind)
					continue;
				const char *t = (const char *)b + soff + nm + (kind == 2 ? 7 : 0);
				size_t len = strnlen(t, ssz - nm - (kind == 2 ? 7 : 0));
				struct rom_sym *y = &mr->syms[mr->nsyms++];
				y->addr = rd32(e + 4) & ~1u;
				y->size = kind == 2 ? 4 : rd32(e + 8);
				y->jt = kind == 2;
				y->name = arena_strndup(s->a, t, len);
			}
			qsort(mr->syms, mr->nsyms, sizeof *mr->syms, by_addr);
		}
	}
	s->maskrom = mr;
	return 0;
}

/* The function at addr: its index, or -1. */
static int64_t sym_at(const struct cms_maskrom *mr, uint32_t addr)
{
	uint32_t lo = 0, hi = mr->nsyms;
	while (lo < hi) {
		uint32_t mid = lo + (hi - lo) / 2;
		if (mr->syms[mid].addr <= addr)
			lo = mid + 1;
		else
			hi = mid;
	}
	if (!lo)
		return -1;
	const struct rom_sym *y = &mr->syms[lo - 1];
	return addr - y->addr < (y->size ? y->size : 1) ? (int64_t)(lo - 1) : -1;
}

static int in_rom(const struct cms *s, uint32_t pc)
{
	return rom_region(s, cms_region_of(s, pc));
}

void cms_maskrom_step(struct cms *s, uint32_t from, uint32_t to)
{
	struct cms_maskrom *mr = s->maskrom;
	int was = in_rom(s, from);
	mr->insns += was;
	if (was || !in_rom(s, to))
		return;
	mr->calls++;
	int64_t y = sym_at(mr, to);
	uint32_t k = 0;
	while (y >= 0 && k < mr->ncalled && mr->called[k].sym != (uint32_t)y)
		k++;
	if (y < 0 || (k == mr->ncalled && k == MASKROM_MAX_CALLED)) {
		mr->other++;
		return;
	}
	if (k == mr->ncalled) {
		mr->called[k].sym = (uint32_t)y;
		mr->called[k].n = 0;
		mr->ncalled++;
	}
	mr->called[k].n++;
}

int cms_maskrom_missing(const struct cms *s, int r)
{
	return !s->maskrom && rom_region(s, r);
}

void cms_maskrom_report(const struct cms *s, FILE *out)
{
	const struct cms_maskrom *mr = s->maskrom;
	if (!mr)
		return;
	fprintf(out, "maskrom   %s: %" PRIu32 " sections, %" PRIu64 " bytes; %" PRIu64 " calls into it, %" PRIu64
		" instructions executed there\n", s->m.maskrom_file, mr->sections, mr->bytes, mr->calls, mr->insns);
	/* the functions called, most often first, then by name */
	uint32_t order[MASKROM_MAX_CALLED];
	for (uint32_t k = 0; k < mr->ncalled; k++)
		order[k] = k;
	for (uint32_t i = 1; i < mr->ncalled; i++)
		for (uint32_t j = i; j > 0; j--) {
			uint32_t a = order[j - 1], b = order[j];
			int swap = mr->called[b].n > mr->called[a].n ||
				   (mr->called[b].n == mr->called[a].n &&
				    strcmp(mr->syms[mr->called[b].sym].name, mr->syms[mr->called[a].sym].name) < 0);
			if (!swap)
				break;
			order[j - 1] = b;
			order[j] = a;
		}
	uint64_t rest = 0;
	for (uint32_t k = 0; k < mr->ncalled; k++) {
		const struct rom_sym *y = &mr->syms[mr->called[order[k]].sym];
		if (k < MASKROM_LISTED)
			fprintf(out, "  rom     %-32s 0x%08" PRIx32 " %-12s %" PRIu64 "\n", y->name, y->addr,
				y->jt ? "(jump table)" : "", mr->called[order[k]].n);
		else
			rest += mr->called[order[k]].n;
	}
	if (rest)
		fprintf(out, "  rom     %" PRIu64 " calls more, to %" PRIu32 " functions not listed\n", rest,
			mr->ncalled - MASKROM_LISTED);
	if (mr->other)
		fprintf(out, "  rom     %" PRIu64 " calls to no function symbol%s\n", mr->other,
			mr->ncalled == MASKROM_MAX_CALLED ? " or past MASKROM_MAX_CALLED = 512 functions" : "");
}
