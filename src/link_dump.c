/* The linker's text (docs/link.md §8): mote link --dump of an archive or
 * an object (members, sections, symbols, relocations), and the link map. */

#include "link_impl.h"

#include "diag.h"

#include <stdlib.h>
#include <string.h>

static const char *sec_type(uint32_t t)
{
	switch (t) {
	case 0: return "null";
	case LK_SHT_PROGBITS: return "progbits";
	case LK_SHT_SYMTAB: return "symtab";
	case LK_SHT_STRTAB: return "strtab";
	case LK_SHT_RELA: return "rela";
	case LK_SHT_NOBITS: return "nobits";
	case LK_SHT_REL: return "rel";
	case 7: return "note";
	case LK_SHT_INIT_ARRAY: return "init_array";
	case LK_SHT_FINI_ARRAY: return "fini_array";
	case LK_SHT_PREINIT_ARRAY: return "preinit_array";
	case LK_SHT_GROUP: return "group";
	case LK_SHT_ARM_EXIDX: return "arm_exidx";
	case 0x70000003: return "attributes";
	default: return "other";
	}
}

static void sec_flags(uint32_t f, char out[8])
{
	char *p = out;
	if (f & LK_SHF_ALLOC)
		*p++ = 'A';
	if (f & LK_SHF_WRITE)
		*p++ = 'W';
	if (f & LK_SHF_EXEC)
		*p++ = 'X';
	if (f & 0x10)
		*p++ = 'M';
	if (f & 0x20)
		*p++ = 'S';
	if (f & 0x200)
		*p++ = 'G';
	if (f & LK_SHF_TLS)
		*p++ = 'T';
	if (p == out)
		*p++ = '-';
	*p = 0;
}

static const char *sym_type(unsigned t)
{
	static const char *const n[] = {"notype", "object", "func", "section", "file", "common", "tls"};
	return t < sizeof n / sizeof n[0] ? n[t] : "other";
}

static const char *sym_where(const struct lk_obj *o, const struct lk_sym *s)
{
	if (s->shndx == LK_SHN_UNDEF)
		return "undefined";
	if (s->shndx == LK_SHN_ABS)
		return "absolute";
	if (s->shndx == LK_SHN_COMMON)
		return "common";
	return o->secs[s->shndx].name;
}

static const char *sym_label(const struct lk_obj *o, const struct lk_sym *s)
{
	if (s->name[0])
		return s->name;
	if (s->type == LK_STT_SECTION && s->shndx && s->shndx < o->nsecs)
		return o->secs[s->shndx].name;
	return "-";
}

static void dump_object(const struct lk_obj *o, FILE *out)
{
	const char *mach = o->machine == LK_EM_ARM ? "arm" : o->machine == LK_EM_RISCV ? "riscv" : "other";
	fprintf(out, "object %s: elf32 little-endian %s (machine %u), flags 0x%x, %zu bytes\n", o->name,
		mach, o->machine, o->eflags, o->size);
	fprintf(out, "  sections:\n");
	for (uint32_t k = 1; k < o->nsecs; k++) {
		const struct lk_sec *s = &o->secs[k];
		char fl[8];
		sec_flags(s->flags, fl);
		fprintf(out, "    %3u %-20s %-10s %-4s size 0x%x align %u", k, s->name, sec_type(s->type), fl,
			s->size, s->align);
		if (s->type == LK_SHT_REL || s->type == LK_SHT_RELA)
			fprintf(out, " of %s", s->info < o->nsecs ? o->secs[s->info].name : "?");
		fputc('\n', out);
	}
	fprintf(out, "  symbols:\n");
	for (uint32_t k = 1; k < o->nsyms; k++) {
		const struct lk_sym *s = &o->syms[k];
		if (s->type == LK_STT_FILE)
			continue;
		/* Arm's mapping symbols say what the bytes are, not what the linker links */
		if (o->machine == LK_EM_ARM && s->name[0] == '$' && s->bind == LK_STB_LOCAL)
			continue;
		fprintf(out, "    %3u %-24s 0x%08x size %-5u %-7s %-6s %s\n", k, sym_label(o, s), s->value,
			s->size, sym_type(s->type),
			s->bind == LK_STB_LOCAL ? "local" : s->bind == LK_STB_GLOBAL ? "global" : "weak",
			sym_where(o, s));
	}
	for (uint32_t k = 1; k < o->nsecs; k++) {
		const struct lk_sec *s = &o->secs[k];
		if (!s->nrel)
			continue;
		fprintf(out, "  relocations of %s:\n", s->name);
		for (uint32_t j = 0; j < s->nrel; j++) {
			const struct lk_rel *r = &o->rels[s->rel0 + j];
			const char *tn = link_reloc_name(o->machine, r->type);
			char num[24];
			snprintf(num, sizeof num, "type %u", r->type);
			fprintf(out, "    0x%08x %-24s %s", r->off, tn ? tn : num, sym_label(o, &o->syms[r->sym]));
			if (r->rela && r->addend)
				fprintf(out, " %c 0x%x", r->addend < 0 ? '-' : '+',
					r->addend < 0 ? (unsigned)-(int64_t)r->addend : (unsigned)r->addend);
			fputc('\n', out);
		}
	}
}

int link_dump_mem(const char *name, const uint8_t *data, size_t size, FILE *out)
{
	arena a = {0};
	int rc = 0;
	if (size >= 8 && (!memcmp(data, "!<arch>\n", 8) || !memcmp(data, "!<thin>\n", 8))) {
		struct lk_input in = {0};
		in.name = name;
		in.data = data;
		in.size = size;
		if (lk_read_archive(&a, &in, 0) != 0) {
			arena_free(&a);
			return -1;
		}
		fprintf(out, "archive %s: %u member%s, %u symbol%s (%s)\n", name, in.nmembers,
			in.nmembers == 1 ? "" : "s", in.nsyms, in.nsyms == 1 ? "" : "s",
			in.has_symtab ? "its symbol table" : "no symbol table: read from the members");
		for (uint32_t k = 0; k < in.nsyms; k++)
			fprintf(out, "  %-24s in %s\n", in.syms[k].name, in.members[in.syms[k].member].name);
		for (uint32_t m = 0; m < in.nmembers; m++) {
			const struct lk_member *mb = &in.members[m];
			if (mb->size < 4 || memcmp(data + mb->off, "\177ELF", 4)) {
				fprintf(out, "member %s: %u bytes, not an ELF object\n", mb->name, mb->size);
				continue;
			}
			struct lk_obj *o = lk_read_object(&a, mb->name, data + mb->off, mb->size, 0, 0);
			if (!o) {
				rc = -1;
				continue;
			}
			dump_object(o, out);
		}
	} else {
		struct lk_obj *o = lk_read_object(&a, name, data, size, 0, 0);
		if (o)
			dump_object(o, out);
		else
			rc = -1;
	}
	arena_free(&a);
	return rc;
}

int link_dump_file(const char *path, FILE *out)
{
	arena a = {0};
	size_t size = 0;
	uint8_t *b = lk_read_file(&a, path, &size);
	if (!b) {
		arena_free(&a);
		return -1;
	}
	const char *base = strrchr(path, '/');
	int rc = link_dump_mem(base ? base + 1 : path, b, size, out);
	arena_free(&a);
	return rc;
}

static int global_cmp(const void *x, const void *y)
{
	return strcmp((*(const struct lk_global *const *)x)->name, (*(const struct lk_global *const *)y)->name);
}

void link_print_map(const struct link *L, FILE *out)
{
	fprintf(out, "C objects: %u linked from %u file%s\n", L->nobjs, L->nin, L->nin == 1 ? "" : "s");
	for (uint32_t i = 0; i < L->nin; i++) {
		fprintf(out, "  %s  %zu bytes  ", L->in[i].name, L->in[i].size);
		if (L->in[i].symbols)
			fprintf(out, "%u symbols  ", L->in[i].ndefs);
		fprintf(out, "sha256 ");
		for (int k = 0; k < 32; k++)
			fprintf(out, "%02x", L->in[i].sha[k]);
		fputc('\n', out);
	}
	fprintf(out, "regions:\n");
	for (int r = 0; r < LINK__NREGIONS; r++)
		fprintf(out, "  %-5s 0x%08x  %6u bytes  align %u\n", link_region_name(r), L->base[r],
			L->size[r], L->align[r]);
	for (uint32_t i = 0; i < L->nobjs; i++) {
		const struct lk_obj *o = L->objs[i];
		fprintf(out, "%s\n", o->name);
		for (uint32_t k = 1; k < o->nsecs; k++) {
			const struct lk_sec *s = &o->secs[k];
			if (s->region == LK_DISCARD)
				continue;
			fprintf(out, "  %-5s 0x%08x  %6u  %s\n", link_region_name(s->region),
				L->base[s->region] + s->off, s->size, s->name);
		}
	}
	fprintf(out, "symbols:\n");   /* by name */
	arena a = {0};
	const struct lk_global **by = arena_alloc(&a, ((size_t)L->nglobals + 1) * sizeof *by);
	for (uint32_t i = 0; i < L->nglobals; i++)
		by[i] = L->globals[i];
	qsort(by, L->nglobals, sizeof *by, global_cmp);
	for (uint32_t i = 0; i < L->nglobals; i++) {
		const struct lk_global *g = by[i];
		uint32_t addr = 0;
		if (g->state == LG_DEF) {
			if (link_symbol(L, g->name, &addr) != 0)
				continue;
			fprintf(out, "  0x%08x  %s  %s%s\n", addr, g->name, g->obj->name, g->weak ? " (weak)" : "");
		} else if (g->state == LG_COMMON && g->heap) {
			fprintf(out, "  0x%08x  %s  [c] blob_heap, %u bytes\n", g->addr, g->name, g->size);
		} else if (g->state == LG_COMMON) {
			fprintf(out, "  0x%08x  %s  common, %u bytes\n", g->addr, g->name, g->size);
		} else if (g->state == LG_ABS && g->rom && (g->nwant || g->strong_ref || g->obj)) {
			fprintf(out, "  0x%08x  %s  %s", g->addr, g->name, g->rom_file);
			if (g->obj)
				fprintf(out, " (not %s's)", g->obj->name);
			fputc('\n', out);
		} else if (g->state == LG_ABS && !g->rom) {
			fprintf(out, "  0x%08x  %s  [c] blob_heap's size\n", g->addr, g->name);
		} else if (g->state == LG_PROVIDED && (g->nwant || g->strong_ref)) {
			fprintf(out, "  0x%08x  %s  the Mote image\n", g->addr | g->thumb, g->name);
		} else if (g->state == LG_UNDEF && g->nwant) {
			fprintf(out, "  0x%08x  %s  undefined (weak)\n", 0u, g->name);
		}
	}
	arena_free(&a);
}
