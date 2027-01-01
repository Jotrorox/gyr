#ifndef GYR_ELF64_OBJ_H
#define GYR_ELF64_OBJ_H

#include <stdint.h>

struct a64_image;

/* Local symbols for the sections always precede the functions. The
 * section ordinals here are zero-based, unlike ELF section indexes. */
enum { SEC_TEXT, SEC_RODATA, SEC_DATA, SEC_BSS, SEC__COUNT };

struct elf64_obj_rel {
	uint32_t off;      /* in .text */
	uint16_t kind;     /* machine-specific ELF relocation */
	uint8_t sect;      /* SEC_*, when imp is UINT32_MAX */
	uint32_t imp;      /* import index, or UINT32_MAX */
	int64_t addend;
};

int elf64_obj_write(struct a64_image *img, const struct elf64_obj_rel *rels, uint32_t nrels,
		  const uint64_t *refs, const uint8_t *sections, uint32_t nrefs, const char *file);

#endif
