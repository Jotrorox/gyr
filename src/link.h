#ifndef MOTE_LINK_H
#define MOTE_LINK_H

/* The archive reader and relocation linker (docs/link.md): `ar` archives
 * and ELF32 little-endian relocatable objects of C code, the members that
 * resolve undefined symbols pulled in, their sections placed in three
 * regions of a Mote image and their relocations applied, for Thumb
 * (ARMv6-M, ARMv8-M Main) and RV32. Mote's own code needs no relocation:
 * this linker only ever touches C objects, and what it exchanges with a
 * backend is symbols, by name.
 *
 * A link goes through four steps, each of which reports its errors through
 * diag and returns 0 or -1:
 *
 *   link_new, link_add_file (or link_add_mem), link_want, link_provide
 *   link_resolve       the archive walk; the sizes of the regions
 *   link_place         the address of each region; then link_define
 *   link_relocate      the bytes
 *
 * and a backend's image step, which knows its layout only after
 * link_resolve gave it the sizes, calls link_finish for the last two
 * (docs/link.md §7). Everything is allocated in the arena given to
 * link_new and is bounded by the limits below; the input is any file. */

#include "arena.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define LINK_MAX_FILE (64u << 20)      /* bytes of one archive or object file */
#define LINK_MAX_INPUTS 64             /* archives and objects named */
#define LINK_MAX_MEMBERS 8192          /* members of one archive */
#define LINK_MAX_OBJECTS 4096          /* objects linked */
#define LINK_MAX_SECTIONS 8192         /* sections of one object */
#define LINK_MAX_SYMBOLS (1u << 18)    /* symbols of one object */
#define LINK_MAX_RELOCS (1u << 22)     /* relocations of one object */
#define LINK_MAX_GLOBALS (1u << 18)    /* global symbols of a link */
#define LINK_MAX_REGION (64u << 20)    /* bytes of one region */
#define LINK_MAX_ALIGN 4096            /* a section's alignment */
#define LINK_MAX_NAME 1024             /* bytes of a symbol's or section's name */
#define LINK_MAX_UNRESOLVED 256        /* unresolved symbols listed; the rest are counted */
#define LINK_MAX_WANTERS 4             /* objects named per unresolved symbol; the rest are counted */

enum link_isa {
	LINK_THUMB,            /* EM_ARM, Thumb code only (ARMv6-M, ARMv8-M Main) */
	LINK_RV32,             /* EM_RISCV, ELFCLASS32, the soft-float ABIs ilp32 and ilp32e */
};

/* Where a section goes (docs/link.md §4). */
enum link_region {
	LINK_FLASH,            /* code and read-only data */
	LINK_DATA,             /* initialised data: bytes in the image, copied to RAM */
	LINK_BSS,              /* zeroed data, common symbols */
	LINK__NREGIONS
};

struct link;

/* An empty link for isa in a (which outlives it). sub: for LINK_RV32, an
 * RV32E target, whose objects must be RV32E too; for LINK_THUMB, an
 * ARMv8-M Main target (Thumb-2: a call of an undefined weak function
 * becomes NOP.W there, and B.N +0 ; NOP on ARMv6-M, docs/link.md §6.1). */
struct link *link_new(arena *a, int isa, int sub);

/* An archive or an object, told apart by its magic. An object is linked
 * whole; an archive gives the members that resolve undefined symbols.
 * name is what messages and the map call it. */
int link_add_file(struct link *L, const char *path);
int link_add_mem(struct link *L, const char *name, const uint8_t *data, size_t size);

/* A symbol file (docs/link.md §11): `NAME = ADDRESS;` and
 * `PROVIDE(NAME = ADDRESS);` statements, as Espressif's ROM linker
 * scripts state the mask ROM's functions and data. An assignment defines
 * its symbol at that address whatever the objects define; a PROVIDE only
 * when nothing else does. Counts as an input (the map, LINK_MAX_INPUTS). */
int link_add_symbols(struct link *L, const char *path);
int link_add_symbols_mem(struct link *L, const char *name, const uint8_t *data, size_t size);

/* The [c] blob_heap (docs/link.md §12): size bytes of LINK_BSS, 16-byte
 * aligned, at symbol LINK_HEAP_SYM, with its size the absolute symbol
 * LINK_HEAP_SIZE_SYM. link_heap_size gives the size, and the address once
 * placed. */
#define LINK_HEAP_SYM "mote_blob_heap"
#define LINK_HEAP_SIZE_SYM "mote_blob_heap_size"
void link_heap(struct link *L, uint32_t size);
uint32_t link_heap_size(const struct link *L, uint32_t *addr);

/* A section whose name matches pattern (a name, or a prefix ending in
 * '*') goes to LINK_DATA although it holds code or constants: what must
 * be in RAM (Espressif's .iram1.*, docs/link.md §4). pattern must outlive
 * the link. */
void link_ram_sections(struct link *L, const char *pattern);

/* The image wants symbol name (a C function Mote calls): who is what
 * the unresolved listing names beside it. */
void link_want(struct link *L, const char *name, const char *who);
/* The image defines symbol name (a #[c_callback] function): its address
 * comes with link_define, after link_place. An object that defines it too
 * is an error. */
void link_provide(struct link *L, const char *name);

int link_resolve(struct link *L);
uint32_t link_size(const struct link *L, int region);
uint32_t link_align(const struct link *L, int region);

/* The regions' addresses: base[r] a multiple of link_align(L, r). */
int link_place(struct link *L, const uint32_t base[LINK__NREGIONS]);
/* The address of a provided symbol; thumb: it is Thumb code (bit 0 of
 * what a pointer to it holds). */
int link_define(struct link *L, const char *name, uint32_t addr, int thumb);
int link_relocate(struct link *L);

/* link_place, link_define for every provided symbol (lookup gives its
 * address and whether it is Thumb code, or returns -1) and
 * link_relocate: what a backend's image step calls once its layout is
 * known (docs/link.md §7). */
int link_finish(struct link *L, const uint32_t base[LINK__NREGIONS],
		int (*lookup)(void *ctx, const char *name, uint32_t *addr, int *thumb), void *ctx);

/* The bytes of LINK_FLASH or LINK_DATA after link_relocate (link_size of
 * them; NULL for an empty region). */
const uint8_t *link_bytes(const struct link *L, int region);
/* The address of global symbol name as code would call or load it (bit 0
 * set for a Thumb function): 0, or -1 when no object defines it. */
int link_symbol(const struct link *L, const char *name, uint32_t *addr);

/* The global symbols of the link, by index k < link_nglobals(L): global
 * k's name, the object that defines it and its address (the Thumb bit
 * apart) when it is a function an object defines, 0; else -1. What
 * mote sim --profile names C code by (docs/link.md §7). */
uint32_t link_nglobals(const struct link *L);
int link_function(const struct link *L, uint32_t k, const char **name, const char **obj,
		  uint32_t *addr);

/* Does a linked object reference the provided symbol name? */
int link_referenced(const struct link *L, const char *name);
/* The objects that reference symbol name, at most max of them into out
 * (their names); returns how many there are. */
uint32_t link_wanters(const struct link *L, const char *name, const char **out, uint32_t max);

/* The linked objects, in link order: `libcrc.a(crc32.o)`, and its bytes
 * and address in each region. */
struct link_object_info {
	const char *name;
	uint32_t size[LINK__NREGIONS];
	uint32_t addr[LINK__NREGIONS];
};
uint32_t link_nobjects(const struct link *L);
void link_object_info(const struct link *L, uint32_t k, struct link_object_info *out);
/* The files given, with the SHA-256 of each (docs/link.md §8). */
uint32_t link_ninputs(const struct link *L);
const char *link_input(const struct link *L, uint32_t k, const uint8_t **sha256, uint32_t *size);

/* The link map (mote build --map, docs/link.md §8): the regions, every
 * object's sections and every global symbol. */
void link_print_map(const struct link *L, FILE *out);

/* mote link --dump (docs/link.md §8): the members, sections, symbols and
 * relocations of an archive or an object. 0, or -1 after an error. */
int link_dump_file(const char *path, FILE *out);
int link_dump_mem(const char *name, const uint8_t *data, size_t size, FILE *out);

const char *link_region_name(int region);

#endif
