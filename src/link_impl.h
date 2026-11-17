#ifndef MOTE_LINK_IMPL_H
#define MOTE_LINK_IMPL_H

/* Internals shared by link.c (the readers, the archive walk, placement),
 * link_reloc.c (the relocations of both ISAs) and link_dump.c (mote link
 * --dump and the map). Not for other passes; the interface is link.h. The
 * specification is docs/link.md. */

#include "link.h"

/* ---- ELF32 (the System V ABI, the Arm and RISC-V supplements) ---------------- */

enum {
	LK_EM_ARM = 40, LK_EM_RISCV = 243,
	LK_ET_REL = 1,
	LK_SHT_PROGBITS = 1, LK_SHT_SYMTAB = 2, LK_SHT_STRTAB = 3, LK_SHT_RELA = 4,
	LK_SHT_NOBITS = 8, LK_SHT_REL = 9, LK_SHT_INIT_ARRAY = 14, LK_SHT_FINI_ARRAY = 15,
	LK_SHT_PREINIT_ARRAY = 16, LK_SHT_GROUP = 17, LK_SHT_SYMTAB_SHNDX = 18,
	LK_SHT_ARM_EXIDX = 0x70000001,
	LK_SHF_WRITE = 1, LK_SHF_ALLOC = 2, LK_SHF_EXEC = 4, LK_SHF_TLS = 0x400,
	LK_SHN_UNDEF = 0, LK_SHN_ABS = 0xfff1, LK_SHN_COMMON = 0xfff2, LK_SHN_LORESERVE = 0xff00,
	LK_STB_LOCAL = 0, LK_STB_GLOBAL = 1, LK_STB_WEAK = 2,
	LK_STT_NOTYPE = 0, LK_STT_OBJECT = 1, LK_STT_FUNC = 2, LK_STT_SECTION = 3, LK_STT_FILE = 4,
	LK_STT_COMMON = 5, LK_STT_TLS = 6,
	LK_GRP_COMDAT = 1,
	LK_EF_RISCV_RVC = 1, LK_EF_RISCV_FLOAT_ABI = 6, LK_EF_RISCV_RVE = 8,
};

/* Relocation types (ELF for the Arm Architecture, IHI 0044; the RISC-V
 * ELF psABI). Those the linker applies; link_reloc_name knows more, so
 * that a refusal names what it refuses. */
enum {
	R_ARM_NONE = 0, R_ARM_ABS32 = 2, R_ARM_REL32 = 3, R_ARM_THM_CALL = 10,
	R_ARM_THM_JUMP24 = 30, R_ARM_TARGET1 = 38, R_ARM_V4BX = 40, R_ARM_PREL31 = 42,
	R_ARM_THM_MOVW_ABS_NC = 47, R_ARM_THM_MOVT_ABS = 48, R_ARM_THM_JUMP19 = 51,
	R_ARM_THM_JUMP11 = 102, R_ARM_THM_JUMP8 = 103,

	R_RISCV_NONE = 0, R_RISCV_32 = 1, R_RISCV_BRANCH = 16, R_RISCV_JAL = 17,
	R_RISCV_CALL = 18, R_RISCV_CALL_PLT = 19, R_RISCV_GOT_HI20 = 20,
	R_RISCV_PCREL_HI20 = 23, R_RISCV_PCREL_LO12_I = 24, R_RISCV_PCREL_LO12_S = 25,
	R_RISCV_HI20 = 26, R_RISCV_LO12_I = 27, R_RISCV_LO12_S = 28,
	R_RISCV_ADD8 = 33, R_RISCV_ADD16 = 34, R_RISCV_ADD32 = 35, R_RISCV_ADD64 = 36,
	R_RISCV_SUB8 = 37, R_RISCV_SUB16 = 38, R_RISCV_SUB32 = 39, R_RISCV_SUB64 = 40,
	R_RISCV_ALIGN = 43, R_RISCV_RVC_BRANCH = 44, R_RISCV_RVC_JUMP = 45,
	R_RISCV_RELAX = 51, R_RISCV_SUB6 = 52, R_RISCV_SET6 = 53, R_RISCV_SET8 = 54,
	R_RISCV_SET16 = 55, R_RISCV_SET32 = 56, R_RISCV_32_PCREL = 57,
};

#define LK_DISCARD 0xff     /* lk_sec.region: not part of the image */

struct lk_obj;
struct lk_global;

struct lk_sec {
	const char *name;
	uint32_t type, flags, size, align, link, info, entsize;
	const uint8_t *data;    /* its bytes in the file; NULL for NOBITS */
	uint8_t region;         /* enum link_region, or LK_DISCARD */
	uint8_t dropped;        /* a COMDAT group's section whose group was linked before */
	uint8_t owned;          /* data is a copy of the linker's (lk_riscv_align) */
	uint32_t off;           /* its offset in the region (link_resolve) */
	uint32_t addr;          /* its address (link_place) */
	uint32_t rel0, nrel;    /* its relocations in lk_obj.rels */
};

struct lk_sym {
	const char *name;
	uint32_t value, size;
	uint8_t type, bind;
	uint16_t shndx;
	struct lk_global *g;    /* a global or weak symbol's entry */
};

struct lk_rel {
	uint32_t sec;           /* the section it patches */
	uint32_t off;
	uint32_t sym;
	int32_t addend;         /* RELA: r_addend; REL: read from the place when applied */
	uint8_t type;
	uint8_t rela;
};

struct lk_obj {
	const char *name;       /* crc32.o, or libcrc.a(crc32.o) */
	const uint8_t *data;
	size_t size;
	uint16_t machine;
	uint32_t eflags;
	struct lk_sec *secs;
	uint32_t nsecs;
	struct lk_sym *syms;
	uint32_t nsyms;
	struct lk_rel *rels;
	uint32_t nrels;
	uint32_t symtab;        /* the section index of .symtab, 0: none */
	struct lk_rel **hi20;   /* RV32: its PCREL_HI20 relocations by (sec, off) */
	uint32_t nhi20;
};

enum { LG_UNDEF, LG_DEF, LG_COMMON, LG_PROVIDED, LG_ABS };

struct lk_global {
	const char *name;
	struct lk_global *next; /* hash chain */
	uint8_t state;          /* LG_* */
	uint8_t weak;           /* LG_DEF: by a weak symbol */
	uint8_t strong_ref;     /* a reference that is not weak */
	uint8_t comdat;         /* a COMDAT group of this signature is linked */
	uint8_t defined;        /* LG_PROVIDED: link_define gave its address */
	uint8_t thumb;          /* LG_PROVIDED: Thumb code */
	struct lk_obj *obj;     /* LG_DEF: where */
	uint32_t sym;           /* LG_DEF: its symbol there */
	uint32_t size, align;   /* LG_COMMON */
	uint32_t addr;          /* LG_COMMON: offset in LINK_BSS, then its address; LG_PROVIDED; LG_ABS */
	/* a symbol file's definition (docs/link.md §11): rom_file names the
	 * file, rom_alias the symbol its value is (else rom_addr is it);
	 * rom_provide: PROVIDE(...), which yields to every other definition */
	const char *rom_file, *rom_alias;
	uint32_t rom_addr;
	uint8_t rom, rom_provide, rom_set;
	uint8_t heap;           /* LG_COMMON: the [c] blob_heap */
	struct lk_obj *want[LINK_MAX_WANTERS];  /* the objects that reference it */
	uint32_t nwant;
	const char *who;        /* link_want's */
};

struct lk_member {
	const char *name;
	uint32_t off, size;     /* its bytes in the archive */
	uint8_t loaded;
};

struct lk_arsym {
	const char *name;
	uint32_t member;
};

struct lk_input {
	const char *name;
	const uint8_t *data;
	size_t size;
	uint8_t sha[32];
	uint8_t archive;
	struct lk_member *members;
	uint32_t nmembers;
	struct lk_arsym *syms;  /* sorted by name */
	uint32_t nsyms;
	uint8_t has_symtab;     /* the archive's own symbol table was read */
	uint8_t symbols;        /* a symbol file (docs/link.md §11) */
	uint32_t ndefs;         /* a symbol file: its definitions */
};

#define LK_HASH 4096

struct link {
	arena *a;
	uint8_t isa, rve, thumb2;
	int errors;
	struct lk_input in[LINK_MAX_INPUTS];
	uint32_t nin;
	struct lk_obj **objs;
	uint32_t nobjs, capobjs;
	struct lk_global *hash[LK_HASH];
	struct lk_global **globals;     /* in the order first seen */
	uint32_t nglobals, capglobals;
	const char *ram_pat[16];
	uint32_t nram_pat;
	uint8_t resolved, placed, relocated;
	uint32_t size[LINK__NREGIONS], align[LINK__NREGIONS], base[LINK__NREGIONS];
	uint8_t *bytes[LINK__NREGIONS];
	uint32_t heap_size;     /* [c] blob_heap: bytes (docs/link.md §12) */
};

/* ---- link.c ----------------------------------------------------------------- */

static inline uint32_t lk_rd16(const uint8_t *p)
{
	return (uint32_t)(p[0] | p[1] << 8);
}

static inline uint32_t lk_rd32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static inline void lk_wr16(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static inline void lk_wr32(uint8_t *p, uint32_t v)
{
	lk_wr16(p, v);
	lk_wr16(p + 2, v >> 16);
}

/* Reads an archive's member table (and its symbol table, when it has one)
 * into in. quiet: no message. 0, or -1. */
int lk_read_archive(arena *a, struct lk_input *in, int quiet);
/* Reads the object at data into a new lk_obj: sections, symbols,
 * relocations, every index and offset checked. machine: LK_EM_*, or 0 for
 * any (the dump). NULL after an error (reported unless quiet). */
struct lk_obj *lk_read_object(arena *a, const char *name, const uint8_t *data, size_t size,
			      int machine, int quiet);
/* The address symbol k of o stands for, with bit 0 clear, *thumb set for
 * a Thumb function and *weak for an undefined weak symbol (address 0).
 * 0, or -1 when it has none (reported with what names it). */
int lk_sym_value(struct link *L, struct lk_obj *o, uint32_t k, uint32_t *addr, int *thumb, int *weak);
struct lk_global *lk_global(struct link *L, const char *name, int make);
/* The bytes of file path in a, or NULL (reported). */
uint8_t *lk_read_file(arena *a, const char *path, size_t *size);

/* ---- link_reloc.c ----------------------------------------------------------- */

/* R_ARM_THM_CALL, R_RISCV_PCREL_HI20, …, or NULL for a number without a
 * name here. machine: LK_EM_*. */
const char *link_reloc_name(int machine, unsigned type);
/* Applies every relocation of every linked section. 0, or -1. */
int lk_apply_relocs(struct link *L);
/* RV32: removes the padding R_RISCV_ALIGN marks beyond what its alignment
 * needs (docs/link.md §6.3). 0, or -1. */
int lk_riscv_align(struct link *L, struct lk_obj *o);

void lk_error(struct link *L, const char *fmt, ...)
#if defined(__GNUC__)
	__attribute__((format(printf, 2, 3)))
#endif
	;

#endif
