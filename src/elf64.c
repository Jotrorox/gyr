/* 64-bit little-endian ELF writer for Linux AArch64 and x86-64 targets
 * (Phase 4 Tasks 70 & 83). See src/elf64.h for the public interface. */

#include "elf64.h"

#include <assert.h>
#include <inttypes.h>
#include <string.h>

enum elf64_mode {
	MODE_STATIC = 0,
	MODE_DYNAMIC = 1,
	MODE_SHARED = 2,
};

#define EHDR_SIZE 64u
#define PHDR_SIZE 56u
#define SHDR_SIZE 64u
#define SYM64_SIZE 24u
#define RELA64_SIZE 24u
#define DYN64_SIZE 16u

/* ---- arena-backed byte buffer ---- */

struct e64buf {
	arena *a;
	uint8_t *b;
	size_t n;
	size_t cap;
};

static void e64_reserve(struct e64buf *buf, size_t extra)
{
	if (buf->n + extra <= buf->cap)
		return;
	size_t ncap = buf->cap ? buf->cap : 512;
	while (ncap < buf->n + extra)
		ncap *= 2;
	uint8_t *nb = arena_alloc(buf->a, ncap);
	if (buf->n)
		memcpy(nb, buf->b, buf->n);
	buf->b = nb;
	buf->cap = ncap;
}

static void e64_u8(struct e64buf *buf, uint8_t v)
{
	e64_reserve(buf, 1);
	buf->b[buf->n++] = v;
}

static void e64_u16(struct e64buf *buf, uint16_t v)
{
	e64_reserve(buf, 2);
	buf->b[buf->n++] = (uint8_t)(v & 0xffu);
	buf->b[buf->n++] = (uint8_t)((v >> 8) & 0xffu);
}

static void e64_u32(struct e64buf *buf, uint32_t v)
{
	e64_reserve(buf, 4);
	buf->b[buf->n++] = (uint8_t)(v & 0xffu);
	buf->b[buf->n++] = (uint8_t)((v >> 8) & 0xffu);
	buf->b[buf->n++] = (uint8_t)((v >> 16) & 0xffu);
	buf->b[buf->n++] = (uint8_t)((v >> 24) & 0xffu);
}

static void e64_u64(struct e64buf *buf, uint64_t v)
{
	e64_u32(buf, (uint32_t)(v & 0xffffffffu));
	e64_u32(buf, (uint32_t)(v >> 32));
}

static void e64_bytes(struct e64buf *buf, const void *src, size_t len)
{
	if (!len)
		return;
	e64_reserve(buf, len);
	memcpy(buf->b + buf->n, src, len);
	buf->n += len;
}

static void e64_zeros(struct e64buf *buf, size_t len)
{
	if (!len)
		return;
	e64_reserve(buf, len);
	memset(buf->b + buf->n, 0, len);
	buf->n += len;
}

static void e64_pad_to(struct e64buf *buf, uint64_t off)
{
	assert(off >= buf->n);
	if (off > buf->n)
		e64_zeros(buf, (size_t)(off - buf->n));
}

static uint32_t e64_str(struct e64buf *buf, const char *s)
{
	uint32_t off = (uint32_t)buf->n;
	e64_bytes(buf, s, strlen(s) + 1);
	return off;
}

static void put_le16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void put_le64(uint8_t *p, uint64_t v)
{
	for (int i = 0; i < 8; i++)
		p[i] = (uint8_t)((v >> (i * 8)) & 0xffu);
}

static uint64_t align_up(uint64_t v, uint64_t align)
{
	assert(align != 0 && (align & (align - 1)) == 0);
	return (v + align - 1) & ~(align - 1);
}

/* ---- SysV hash & architecture helpers ---- */

uint32_t elf64_sysv_hash(const char *name)
{
	uint32_t h = 0;
	for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
		h = (h << 4) + *p;
		uint32_t g = h & 0xf0000000u;
		if (g)
			h ^= g >> 24;
		h &= ~g;
	}
	return h;
}

static uint32_t pick_nbucket(uint32_t nsyms)
{
	static const uint32_t primes[] = {
		1, 3, 7, 17, 37, 67, 131, 257, 521, 1031, 2053, 4099, 8209, 16411, 32771, 65537
	};
	for (size_t i = 0; i < sizeof primes / sizeof primes[0]; i++) {
		if (primes[i] >= nsyms)
			return primes[i];
	}
	return nsyms | 1u;
}

static const char *default_interp(uint16_t machine)
{
	if (machine == EM_AARCH64)
		return ELF64_INTERP_AARCH64;
	return ELF64_INTERP_X86_64;
}

static uint32_t glob_dat_reloc(uint16_t machine)
{
	if (machine == EM_AARCH64)
		return ELF64_R_AARCH64_GLOB_DAT;
	return ELF64_R_X86_64_GLOB_DAT;
}

/* ---- internal layout plan ---- */

struct elf64_plan {
	struct elf64_layout L;
	enum elf64_mode mode;
	uint16_t e_type;
	const char *interp;
	int has_soname;

	/* RX segment offsets (vaddr == base_vaddr + offset) */
	uint64_t interp_off, interp_size;
	uint64_t hash_off, hash_size;
	uint32_t hash_nbucket, hash_nchain;
	uint64_t dynsym_off, dynsym_size;
	uint64_t dynstr_off, dynstr_size;
	uint64_t rela_off, rela_size;
	uint64_t text_off;
	uint64_t rodata_off;

	/* RW segment offsets (vaddr == base_vaddr + offset) */
	uint64_t dynamic_off, dynamic_size;
	uint32_t dynamic_count;
	uint64_t got_off, got_size;
	uint64_t data_off;
	uint64_t bss_off;
};

static int validate_image(const struct elf64_image *img, enum elf64_mode mode, int need_bytes)
{
	if (!img)
		return -1;
	if (img->machine != EM_AARCH64 && img->machine != EM_X86_64)
		return -1;
	if (img->tbss_size && mode != MODE_DYNAMIC)
		return -1;
	if (need_bytes) {
		if (img->text_size > 0 && !img->text)
			return -1;
		if (img->rodata_size > 0 && !img->rodata)
			return -1;
		if (img->data_size > 0 && !img->data)
			return -1;
	}
	if (mode != MODE_STATIC) {
		if (img->nneeded > 0 && !img->needed)
			return -1;
		if (img->nimports > 0 && !img->imports)
			return -1;
		if (img->nexports > 0 && !img->exports)
			return -1;
		for (uint32_t i = 0; i < img->nneeded; i++) {
			if (!img->needed[i])
				return -1;
		}
		for (uint32_t i = 0; i < img->nimports; i++) {
			if (!img->imports[i])
				return -1;
		}
		for (uint32_t i = 0; i < img->nexports; i++) {
			if (!img->exports[i].name)
				return -1;
		}
	}
	if (img->debug) {
		if (img->nsyms > 0 && !img->syms)
			return -1;
		if (img->nextra_sects > 0 && !img->extra_sects)
			return -1;
		for (uint32_t i = 0; i < img->nsyms; i++) {
			if (!img->syms[i].name)
				return -1;
		}
		if (img->nextra_sects > 0xf000u)
			return -1;
		for (uint32_t i = 0; i < img->nextra_sects; i++) {
			if (!img->extra_sects[i].name)
				return -1;
			uint64_t al = img->extra_sects[i].align;
			if (al != 0 && (al & (al - 1)) != 0)
				return -1;
			if (need_bytes && img->extra_sects[i].size > 0 && !img->extra_sects[i].bytes)
				return -1;
		}
	}
	return 0;
}

static int plan_build(const struct elf64_image *img, enum elf64_mode mode, int need_bytes,
		      struct elf64_plan *p)
{
	if (!p || validate_image(img, mode, need_bytes) != 0)
		return -1;
	memset(p, 0, sizeof *p);
	p->mode = mode;

	uint64_t base = img->base_vaddr;
	if (mode != MODE_SHARED && base == 0)
		base = ELF64_DEFAULT_BASE;
	if ((base & (ELF64_PAGE_SIZE - 1)) != 0)
		return -1;
	p->L.base_vaddr = base;

	if (mode == MODE_STATIC) {
		p->e_type = ELF64_ET_EXEC;
		p->L.has_rw = (img->data_size > 0 || img->bss_size > 0) ? 1 : 0;
		p->L.phnum = p->L.has_rw ? 3 : 2;

		uint64_t off = EHDR_SIZE + (uint64_t)p->L.phnum * PHDR_SIZE;
		p->text_off = align_up(off, 16);
		p->L.text_vaddr = base + p->text_off;
		off = p->text_off + img->text_size;

		if (img->rodata_size > 0) {
			p->rodata_off = align_up(off, 16);
			p->L.rodata_vaddr = base + p->rodata_off;
			off = p->rodata_off + img->rodata_size;
		} else {
			p->rodata_off = off;
			p->L.rodata_vaddr = base + off;
		}
		p->L.rx_filesz = off;

		if (p->L.has_rw) {
			p->L.rw_off = align_up(off, ELF64_PAGE_SIZE);
			p->L.rw_vaddr = base + p->L.rw_off;
			p->data_off = p->L.rw_off;
			p->L.data_vaddr = p->L.rw_vaddr;
			p->L.rw_filesz = img->data_size;

			if (img->data_size > 0 && img->bss_size > 0)
				p->bss_off = align_up(p->data_off + img->data_size, 16);
			else
				p->bss_off = p->data_off + img->data_size;
			p->L.bss_vaddr = base + p->bss_off;
			p->L.rw_memsz = (p->bss_off + img->bss_size) - p->L.rw_off;
		}
		return 0;
	}

	/* MODE_DYNAMIC or MODE_SHARED */
	p->e_type = (mode == MODE_SHARED) ? ELF64_ET_DYN : ELF64_ET_EXEC;
	p->L.has_rw = 1;
	p->L.phnum = (mode == MODE_DYNAMIC) ? 5 + (img->tbss_size != 0) : 4;
	p->has_soname = (mode == MODE_SHARED && img->soname && img->soname[0] != '\0');

	uint64_t off = EHDR_SIZE + (uint64_t)p->L.phnum * PHDR_SIZE;

	if (mode == MODE_DYNAMIC) {
		p->interp = (img->interp && img->interp[0]) ? img->interp
							    : default_interp(img->machine);
		p->interp_off = off;
		p->interp_size = strlen(p->interp) + 1;
		off += p->interp_size;
	}

	/* .hash */
	uint32_t ndyn = img->nimports + img->nexports;
	p->hash_nchain = 1 + ndyn;
	p->hash_nbucket = pick_nbucket(ndyn);
	p->hash_off = align_up(off, 4);
	p->hash_size = (2 + (uint64_t)p->hash_nbucket + (uint64_t)p->hash_nchain) * 4;
	off = p->hash_off + p->hash_size;

	/* .dynsym */
	p->dynsym_off = align_up(off, 8);
	p->dynsym_size = (uint64_t)p->hash_nchain * SYM64_SIZE;
	off = p->dynsym_off + p->dynsym_size;

	/* .dynstr: '\0', needed..., soname, imports..., exports... */
	p->dynstr_off = off;
	uint64_t dsz = 1;
	for (uint32_t i = 0; i < img->nneeded; i++)
		dsz += strlen(img->needed[i]) + 1;
	if (p->has_soname)
		dsz += strlen(img->soname) + 1;
	for (uint32_t i = 0; i < img->nimports; i++)
		dsz += strlen(img->imports[i]) + 1;
	for (uint32_t i = 0; i < img->nexports; i++)
		dsz += strlen(img->exports[i].name) + 1;
	p->dynstr_size = dsz;
	off = p->dynstr_off + p->dynstr_size;

	/* .rela.dyn (one GLOB_DAT per import) */
	if (img->nimports > 0) {
		p->rela_off = align_up(off, 8);
		p->rela_size = (uint64_t)img->nimports * RELA64_SIZE;
		off = p->rela_off + p->rela_size;
	}

	/* .text */
	p->text_off = align_up(off, 16);
	p->L.text_vaddr = base + p->text_off;
	off = p->text_off + img->text_size;

	/* .rodata */
	if (img->rodata_size > 0) {
		p->rodata_off = align_up(off, 16);
		p->L.rodata_vaddr = base + p->rodata_off;
		off = p->rodata_off + img->rodata_size;
	} else {
		p->rodata_off = off;
		p->L.rodata_vaddr = base + off;
	}
	p->L.rx_filesz = off;

	/* RW segment: page-aligned .dynamic + .got + .data + .bss */
	p->L.rw_off = align_up(off, ELF64_PAGE_SIZE);
	p->L.rw_vaddr = base + p->L.rw_off;
	off = p->L.rw_off;

	/* .dynamic */
	uint32_t ndyn_entries = img->nneeded;
	if (p->has_soname)
		ndyn_entries += 1;
	ndyn_entries += 5; /* DT_HASH, DT_STRTAB, DT_SYMTAB, DT_STRSZ, DT_SYMENT */
	if (img->nimports > 0)
		ndyn_entries += 3; /* DT_RELA, DT_RELASZ, DT_RELAENT */
	ndyn_entries += 2; /* DT_FLAGS (DF_BIND_NOW), DT_NULL */
	p->dynamic_count = ndyn_entries;
	p->dynamic_off = off;
	p->dynamic_size = (uint64_t)ndyn_entries * DYN64_SIZE;
	p->L.dynamic_vaddr = base + p->dynamic_off;
	off = p->dynamic_off + p->dynamic_size;

	/* .got */
	if (img->nimports > 0) {
		p->got_off = align_up(off, 8);
		p->got_size = (uint64_t)img->nimports * 8;
		p->L.got_vaddr = base + p->got_off;
		off = p->got_off + p->got_size;
	}

	/* .data */
	if (img->data_size > 0) {
		p->data_off = align_up(off, 16);
		p->L.data_vaddr = base + p->data_off;
		off = p->data_off + img->data_size;
	} else {
		p->data_off = off;
		p->L.data_vaddr = base + off;
	}
	p->L.rw_filesz = off - p->L.rw_off;

	/* .bss */
	if (img->bss_size > 0 || img->tbss_size)
		p->bss_off = align_up(off, 16);
	else
		p->bss_off = off;
	p->L.bss_vaddr = base + p->bss_off;
	p->L.rw_memsz = (p->bss_off + img->bss_size) - p->L.rw_off;

	return 0;
}

/* ---- section header bookkeeping ---- */

struct shdr_entry {
	const char *name;
	uint32_t name_off;
	uint32_t type;
	uint64_t flags;
	uint64_t addr;
	uint64_t offset;
	uint64_t size;
	uint32_t link;
	uint32_t info;
	uint64_t addralign;
	uint64_t entsize;
};

struct sect_indices {
	uint16_t interp;
	uint16_t hash;
	uint16_t dynsym;
	uint16_t dynstr;
	uint16_t rela;
	uint16_t text;
	uint16_t rodata;
	uint16_t dynamic;
	uint16_t got;
	uint16_t data;
	uint16_t bss;
	uint16_t extra_first;
	uint16_t symtab;
	uint16_t strtab;
	uint16_t shstrtab;
	uint16_t count;
};

static void compute_sect_indices(const struct elf64_image *img, const struct elf64_plan *p,
				 struct sect_indices *si)
{
	memset(si, 0, sizeof *si);
	uint16_t idx = 1; /* 0 is SHT_NULL */
	if (p->mode == MODE_DYNAMIC)
		si->interp = idx++;
	if (p->mode != MODE_STATIC) {
		si->hash = idx++;
		si->dynsym = idx++;
		si->dynstr = idx++;
		if (img->nimports > 0)
			si->rela = idx++;
	}
	si->text = idx++;
	if (img->rodata_size > 0)
		si->rodata = idx++;
	if (p->mode != MODE_STATIC) {
		si->dynamic = idx++;
		if (img->nimports > 0)
			si->got = idx++;
	}
	if (img->data_size > 0)
		si->data = idx++;
	if (img->bss_size > 0)
		si->bss = idx++;
	if (img->debug) {
		si->extra_first = idx;
		idx = (uint16_t)(idx + img->nextra_sects);
		si->symtab = idx++;
		si->strtab = idx++;
	}
	si->shstrtab = idx++;
	si->count = idx;
}

static uint16_t resolve_shndx(const struct elf64_image *img, const struct elf64_plan *p,
			      const struct sect_indices *si, const struct elf64_sym *s,
			      int is_export)
{
	switch ((enum elf64_sect_kind)s->sect) {
	case ELF64_SECT_TEXT:
		return si->text;
	case ELF64_SECT_RODATA:
		return si->rodata ? si->rodata : ELF64_SHN_ABS;
	case ELF64_SECT_DATA:
		return si->data ? si->data : ELF64_SHN_ABS;
	case ELF64_SECT_BSS:
		return si->bss ? si->bss : ELF64_SHN_ABS;
	case ELF64_SECT_ABS:
		return ELF64_SHN_ABS;
	case ELF64_SECT_UNDEF:
	default:
		if (!is_export)
			return ELF64_SHN_UNDEF;
		if (img->rodata_size > 0 && s->value >= p->L.rodata_vaddr &&
		    s->value < p->L.rodata_vaddr + img->rodata_size)
			return si->rodata;
		if (img->data_size > 0 && s->value >= p->L.data_vaddr &&
		    s->value < p->L.data_vaddr + img->data_size)
			return si->data;
		if (img->bss_size > 0 && s->value >= p->L.bss_vaddr &&
		    s->value < p->L.bss_vaddr + img->bss_size)
			return si->bss;
		return si->text;
	}
}

/* ---- record writers ---- */

static void emit_ehdr(struct e64buf *buf, const struct elf64_image *img, const struct elf64_plan *p)
{
	/* e_ident[16] */
	e64_u8(buf, 0x7fu);
	e64_u8(buf, 'E');
	e64_u8(buf, 'L');
	e64_u8(buf, 'F');
	e64_u8(buf, 2u); /* ELFCLASS64 */
	e64_u8(buf, 1u); /* ELFDATA2LSB */
	e64_u8(buf, 1u); /* EV_CURRENT */
	e64_u8(buf, 0u); /* ELFOSABI_NONE (System V) */
	e64_zeros(buf, 8);

	e64_u16(buf, p->e_type);
	e64_u16(buf, img->machine);
	e64_u32(buf, 1u);              /* e_version */
	e64_u64(buf, img->entry);      /* e_entry */
	e64_u64(buf, EHDR_SIZE);       /* e_phoff */
	e64_u64(buf, 0);               /* e_shoff (patched if section headers emitted) */
	e64_u32(buf, 0);               /* e_flags */
	e64_u16(buf, EHDR_SIZE);       /* e_ehsize */
	e64_u16(buf, PHDR_SIZE);       /* e_phentsize */
	e64_u16(buf, p->L.phnum);      /* e_phnum */
	e64_u16(buf, 0);               /* e_shentsize (patched if section headers emitted) */
	e64_u16(buf, 0);               /* e_shnum (patched) */
	e64_u16(buf, 0);               /* e_shstrndx (patched) */
	assert(buf->n == EHDR_SIZE);
}

static void emit_phdr(struct e64buf *buf, uint32_t type, uint32_t flags, uint64_t offset,
		      uint64_t vaddr, uint64_t filesz, uint64_t memsz, uint64_t align)
{
	e64_u32(buf, type);
	e64_u32(buf, flags);
	e64_u64(buf, offset);
	e64_u64(buf, vaddr);
	e64_u64(buf, vaddr); /* p_paddr == p_vaddr */
	e64_u64(buf, filesz);
	e64_u64(buf, memsz);
	e64_u64(buf, align);
}

static void emit_sym64(struct e64buf *buf, uint32_t name, uint8_t bind, uint8_t type,
		       uint16_t shndx, uint64_t value, uint64_t size)
{
	e64_u32(buf, name);
	e64_u8(buf, (uint8_t)(((bind & 0xfu) << 4) | (type & 0xfu)));
	e64_u8(buf, 0); /* STV_DEFAULT */
	e64_u16(buf, shndx);
	e64_u64(buf, value);
	e64_u64(buf, size);
}

static void emit_dyn64(struct e64buf *buf, uint64_t tag, uint64_t val)
{
	e64_u64(buf, tag);
	e64_u64(buf, val);
}

static void emit_shdr(struct e64buf *buf, const struct shdr_entry *sh)
{
	e64_u32(buf, sh->name_off);
	e64_u32(buf, sh->type);
	e64_u64(buf, sh->flags);
	e64_u64(buf, sh->addr);
	e64_u64(buf, sh->offset);
	e64_u64(buf, sh->size);
	e64_u32(buf, sh->link);
	e64_u32(buf, sh->info);
	e64_u64(buf, sh->addralign);
	e64_u64(buf, sh->entsize);
}

/* ---- main emission driver ---- */

static int emit_elf64(arena *a, const struct elf64_image *img, enum elf64_mode mode,
		      struct elf64_buf *out)
{
	if (!a || !out)
		return -1;
	struct elf64_plan p;
	if (plan_build(img, mode, 1, &p) != 0)
		return -1;

	int emit_shdrs = (mode != MODE_STATIC) || (img->debug != 0);
	struct sect_indices si;
	memset(&si, 0, sizeof si);
	if (emit_shdrs)
		compute_sect_indices(img, &p, &si);

	struct e64buf buf = {a, NULL, 0, 0};

	/* 1. ELF64 header */
	emit_ehdr(&buf, img, &p);

	/* 2. Program headers */
	if (mode == MODE_DYNAMIC) {
		emit_phdr(&buf, ELF64_PT_INTERP, ELF64_PF_R, p.interp_off,
			  p.L.base_vaddr + p.interp_off, p.interp_size, p.interp_size, 1);
	}
	emit_phdr(&buf, ELF64_PT_LOAD, ELF64_PF_R | ELF64_PF_X, 0, p.L.base_vaddr,
		  p.L.rx_filesz, p.L.rx_filesz, ELF64_PAGE_SIZE);
	if (p.L.has_rw) {
		emit_phdr(&buf, ELF64_PT_LOAD, ELF64_PF_R | ELF64_PF_W, p.L.rw_off,
			  p.L.rw_vaddr, p.L.rw_filesz, p.L.rw_memsz, ELF64_PAGE_SIZE);
	}
	if (mode != MODE_STATIC) {
		emit_phdr(&buf, ELF64_PT_DYNAMIC, ELF64_PF_R | ELF64_PF_W, p.dynamic_off,
			  p.L.dynamic_vaddr, p.dynamic_size, p.dynamic_size, 8);
	}
	/* .tbss has no file contents. Its template can share the aligned
	 * start of .bss, since the loader allocates it per thread. */
	if (img->tbss_size)
		emit_phdr(&buf, ELF64_PT_TLS, ELF64_PF_R, p.bss_off, p.L.bss_vaddr,
			  0, img->tbss_size, 8);
	emit_phdr(&buf, ELF64_PT_GNU_STACK, ELF64_PF_R | ELF64_PF_W, 0, 0, 0, 0, 16);
	assert(buf.n == EHDR_SIZE + (size_t)p.L.phnum * PHDR_SIZE);

	/* 3. Dynamic metadata in RX segment (dynamic / shared only) */
	uint32_t *needed_str = NULL;
	uint32_t soname_str = 0;

	if (mode != MODE_STATIC) {
		/* .interp */
		if (mode == MODE_DYNAMIC) {
			assert(buf.n == p.interp_off);
			e64_bytes(&buf, p.interp, (size_t)p.interp_size);
		}

		/* Build .dynstr in a side buffer to record exact string offsets. */
		struct e64buf dynstr = {a, NULL, 0, 0};
		e64_u8(&dynstr, 0);

		if (img->nneeded > 0) {
			needed_str = arena_alloc(a, img->nneeded * sizeof *needed_str);
			for (uint32_t i = 0; i < img->nneeded; i++)
				needed_str[i] = e64_str(&dynstr, img->needed[i]);
		}
		if (p.has_soname)
			soname_str = e64_str(&dynstr, img->soname);

		uint32_t *imp_str = NULL;
		if (img->nimports > 0) {
			imp_str = arena_alloc(a, img->nimports * sizeof *imp_str);
			for (uint32_t i = 0; i < img->nimports; i++)
				imp_str[i] = e64_str(&dynstr, img->imports[i]);
		}
		uint32_t *exp_str = NULL;
		if (img->nexports > 0) {
			exp_str = arena_alloc(a, img->nexports * sizeof *exp_str);
			for (uint32_t i = 0; i < img->nexports; i++)
				exp_str[i] = e64_str(&dynstr, img->exports[i].name);
		}
		assert(dynstr.n == p.dynstr_size);

		/* .hash (SysV ELF hash table covering all non-null dynsym entries) */
		e64_pad_to(&buf, p.hash_off);
		uint32_t *buckets = arena_alloc(a, p.hash_nbucket * sizeof *buckets);
		uint32_t *chains = arena_alloc(a, p.hash_nchain * sizeof *chains);
		for (uint32_t i = 0; i < img->nimports; i++) {
			uint32_t sym_idx = 1 + i;
			uint32_t b = elf64_sysv_hash(img->imports[i]) % p.hash_nbucket;
			chains[sym_idx] = buckets[b];
			buckets[b] = sym_idx;
		}
		for (uint32_t i = 0; i < img->nexports; i++) {
			uint32_t sym_idx = 1 + img->nimports + i;
			uint32_t b = elf64_sysv_hash(img->exports[i].name) % p.hash_nbucket;
			chains[sym_idx] = buckets[b];
			buckets[b] = sym_idx;
		}
		e64_u32(&buf, p.hash_nbucket);
		e64_u32(&buf, p.hash_nchain);
		for (uint32_t i = 0; i < p.hash_nbucket; i++)
			e64_u32(&buf, buckets[i]);
		for (uint32_t i = 0; i < p.hash_nchain; i++)
			e64_u32(&buf, chains[i]);
		assert(buf.n == p.hash_off + p.hash_size);

		/* .dynsym */
		e64_pad_to(&buf, p.dynsym_off);
		emit_sym64(&buf, 0, ELF64_STB_LOCAL, ELF64_STT_NOTYPE, ELF64_SHN_UNDEF, 0, 0);
		for (uint32_t i = 0; i < img->nimports; i++) {
			emit_sym64(&buf, imp_str[i], ELF64_STB_GLOBAL, ELF64_STT_FUNC,
				   ELF64_SHN_UNDEF, 0, 0);
		}
		for (uint32_t i = 0; i < img->nexports; i++) {
			const struct elf64_sym *s = &img->exports[i];
			uint8_t bind = (s->bind == ELF64_STB_WEAK) ? ELF64_STB_WEAK
								   : ELF64_STB_GLOBAL;
			uint16_t shndx = resolve_shndx(img, &p, &si, s, 1);
			emit_sym64(&buf, exp_str[i], bind, s->type, shndx, s->value, s->size);
		}
		assert(buf.n == p.dynsym_off + p.dynsym_size);

		/* .dynstr */
		assert(buf.n == p.dynstr_off);
		e64_bytes(&buf, dynstr.b, dynstr.n);

		/* .rela.dyn */
		if (img->nimports > 0) {
			e64_pad_to(&buf, p.rela_off);
			uint32_t rtype = glob_dat_reloc(img->machine);
			for (uint32_t i = 0; i < img->nimports; i++) {
				uint64_t r_offset = p.L.got_vaddr + (uint64_t)i * 8;
				uint64_t r_info = ((uint64_t)(1 + i) << 32) | rtype;
				e64_u64(&buf, r_offset);
				e64_u64(&buf, r_info);
				e64_u64(&buf, 0); /* r_addend */
			}
			assert(buf.n == p.rela_off + p.rela_size);
		}
	}

	/* 4. .text and .rodata in RX segment */
	e64_pad_to(&buf, p.text_off);
	e64_bytes(&buf, img->text, (size_t)img->text_size);
	if (img->rodata_size > 0) {
		e64_pad_to(&buf, p.rodata_off);
		e64_bytes(&buf, img->rodata, (size_t)img->rodata_size);
	}
	assert(buf.n == p.L.rx_filesz);

	/* 5. RW segment (.dynamic, .got, .data) */
	if (p.L.has_rw) {
		e64_pad_to(&buf, p.L.rw_off);
		if (mode != MODE_STATIC) {
			/* .dynamic */
			assert(buf.n == p.dynamic_off);
			for (uint32_t i = 0; i < img->nneeded; i++)
				emit_dyn64(&buf, ELF64_DT_NEEDED, needed_str[i]);
			if (p.has_soname)
				emit_dyn64(&buf, ELF64_DT_SONAME, soname_str);
			emit_dyn64(&buf, ELF64_DT_HASH, p.L.base_vaddr + p.hash_off);
			emit_dyn64(&buf, ELF64_DT_STRTAB, p.L.base_vaddr + p.dynstr_off);
			emit_dyn64(&buf, ELF64_DT_SYMTAB, p.L.base_vaddr + p.dynsym_off);
			emit_dyn64(&buf, ELF64_DT_STRSZ, p.dynstr_size);
			emit_dyn64(&buf, ELF64_DT_SYMENT, SYM64_SIZE);
			if (img->nimports > 0) {
				emit_dyn64(&buf, ELF64_DT_RELA, p.L.base_vaddr + p.rela_off);
				emit_dyn64(&buf, ELF64_DT_RELASZ, p.rela_size);
				emit_dyn64(&buf, ELF64_DT_RELAENT, RELA64_SIZE);
			}
			emit_dyn64(&buf, ELF64_DT_FLAGS, ELF64_DF_BIND_NOW);
			emit_dyn64(&buf, ELF64_DT_NULL, 0);
			assert(buf.n == p.dynamic_off + p.dynamic_size);

			/* .got (zero-initialized slots filled at load time by GLOB_DAT) */
			if (img->nimports > 0) {
				e64_pad_to(&buf, p.got_off);
				e64_zeros(&buf, (size_t)p.got_size);
			}
		}
		if (img->data_size > 0) {
			e64_pad_to(&buf, p.data_off);
			e64_bytes(&buf, img->data, (size_t)img->data_size);
		}
		assert(buf.n == p.L.rw_off + p.L.rw_filesz);
	}

	/* 6. Optional non-allocated debug sections + section header table */
	if (emit_shdrs) {
		struct shdr_entry *shdrs = arena_alloc(a, (size_t)si.count * sizeof *shdrs);
		uint16_t k = 1; /* shdrs[0] stays all-zero SHT_NULL */
		shdrs[0].name = "";

		if (mode == MODE_DYNAMIC) {
			assert(k == si.interp);
			shdrs[k++] = (struct shdr_entry){
				".interp", 0, ELF64_SHT_PROGBITS, ELF64_SHF_ALLOC,
				p.L.base_vaddr + p.interp_off, p.interp_off, p.interp_size,
				0, 0, 1, 0
			};
		}
		if (mode != MODE_STATIC) {
			assert(k == si.hash);
			shdrs[k++] = (struct shdr_entry){
				".hash", 0, ELF64_SHT_HASH, ELF64_SHF_ALLOC,
				p.L.base_vaddr + p.hash_off, p.hash_off, p.hash_size,
				si.dynsym, 0, 4, 4
			};
			assert(k == si.dynsym);
			shdrs[k++] = (struct shdr_entry){
				".dynsym", 0, ELF64_SHT_DYNSYM, ELF64_SHF_ALLOC,
				p.L.base_vaddr + p.dynsym_off, p.dynsym_off, p.dynsym_size,
				si.dynstr, 1, 8, SYM64_SIZE
			};
			assert(k == si.dynstr);
			shdrs[k++] = (struct shdr_entry){
				".dynstr", 0, ELF64_SHT_STRTAB, ELF64_SHF_ALLOC,
				p.L.base_vaddr + p.dynstr_off, p.dynstr_off, p.dynstr_size,
				0, 0, 1, 0
			};
			if (img->nimports > 0) {
				assert(k == si.rela);
				shdrs[k++] = (struct shdr_entry){
					".rela.dyn", 0, ELF64_SHT_RELA, ELF64_SHF_ALLOC,
					p.L.base_vaddr + p.rela_off, p.rela_off, p.rela_size,
					si.dynsym, 0, 8, RELA64_SIZE
				};
			}
		}

		assert(k == si.text);
		shdrs[k++] = (struct shdr_entry){
			".text", 0, ELF64_SHT_PROGBITS, ELF64_SHF_ALLOC | ELF64_SHF_EXECINSTR,
			p.L.text_vaddr, p.text_off, img->text_size,
			0, 0, 16, 0
		};
		if (img->rodata_size > 0) {
			assert(k == si.rodata);
			shdrs[k++] = (struct shdr_entry){
				".rodata", 0, ELF64_SHT_PROGBITS, ELF64_SHF_ALLOC,
				p.L.rodata_vaddr, p.rodata_off, img->rodata_size,
				0, 0, 16, 0
			};
		}
		if (mode != MODE_STATIC) {
			assert(k == si.dynamic);
			shdrs[k++] = (struct shdr_entry){
				".dynamic", 0, ELF64_SHT_DYNAMIC, ELF64_SHF_ALLOC | ELF64_SHF_WRITE,
				p.L.dynamic_vaddr, p.dynamic_off, p.dynamic_size,
				si.dynstr, 0, 8, DYN64_SIZE
			};
			if (img->nimports > 0) {
				assert(k == si.got);
				shdrs[k++] = (struct shdr_entry){
					".got", 0, ELF64_SHT_PROGBITS,
					ELF64_SHF_ALLOC | ELF64_SHF_WRITE,
					p.L.got_vaddr, p.got_off, p.got_size,
					0, 0, 8, 8
				};
			}
		}
		if (img->data_size > 0) {
			assert(k == si.data);
			shdrs[k++] = (struct shdr_entry){
				".data", 0, ELF64_SHT_PROGBITS, ELF64_SHF_ALLOC | ELF64_SHF_WRITE,
				p.L.data_vaddr, p.data_off, img->data_size,
				0, 0, 16, 0
			};
		}
		if (img->bss_size > 0) {
			assert(k == si.bss);
			shdrs[k++] = (struct shdr_entry){
				".bss", 0, ELF64_SHT_NOBITS, ELF64_SHF_ALLOC | ELF64_SHF_WRITE,
				p.L.bss_vaddr, p.L.rw_off + p.L.rw_filesz, img->bss_size,
				0, 0, 16, 0
			};
		}

		if (img->debug) {
			/* Extra sections (e.g. DWARF .debug_info, .debug_line, ...) */
			assert(k == si.extra_first);
			for (uint32_t i = 0; i < img->nextra_sects; i++) {
				const struct elf64_extra_sect *xs = &img->extra_sects[i];
				uint64_t al = xs->align ? xs->align : 1;
				uint64_t xoff = align_up(buf.n, al);
				e64_pad_to(&buf, xoff);
				e64_bytes(&buf, xs->bytes, (size_t)xs->size);
				shdrs[k++] = (struct shdr_entry){
					xs->name, 0, xs->type ? xs->type : ELF64_SHT_PROGBITS,
					xs->flags, 0, xoff, xs->size, 0, 0, al, 0
				};
			}

			/* .symtab and .strtab (locals first, then globals/weak) */
			struct e64buf symtab = {a, NULL, 0, 0};
			struct e64buf strtab = {a, NULL, 0, 0};
			e64_u8(&strtab, 0);
			emit_sym64(&symtab, 0, ELF64_STB_LOCAL, ELF64_STT_NOTYPE,
				   ELF64_SHN_UNDEF, 0, 0);

			uint32_t first_global = 1;
			for (int pass = 0; pass < 2; pass++) {
				for (uint32_t i = 0; i < img->nsyms; i++) {
					const struct elf64_sym *s = &img->syms[i];
					int is_global = (s->bind != ELF64_STB_LOCAL);
					if (is_global != pass)
						continue;
					uint32_t noff = e64_str(&strtab, s->name);
					uint16_t shndx = resolve_shndx(img, &p, &si, s, 0);
					emit_sym64(&symtab, noff, s->bind, s->type, shndx,
						   s->value, s->size);
					if (!is_global)
						first_global++;
				}
			}

			uint64_t sym_off = align_up(buf.n, 8);
			e64_pad_to(&buf, sym_off);
			e64_bytes(&buf, symtab.b, symtab.n);
			assert(k == si.symtab);
			shdrs[k++] = (struct shdr_entry){
				".symtab", 0, ELF64_SHT_SYMTAB, 0,
				0, sym_off, symtab.n,
				si.strtab, first_global, 8, SYM64_SIZE
			};

			uint64_t str_off = buf.n;
			e64_bytes(&buf, strtab.b, strtab.n);
			assert(k == si.strtab);
			shdrs[k++] = (struct shdr_entry){
				".strtab", 0, ELF64_SHT_STRTAB, 0,
				0, str_off, strtab.n,
				0, 0, 1, 0
			};
		}

		/* .shstrtab */
		struct e64buf shstrtab = {a, NULL, 0, 0};
		e64_u8(&shstrtab, 0);
		shdrs[0].name_off = 0;
		assert(k == si.shstrtab);
		shdrs[k++] = (struct shdr_entry){
			".shstrtab", 0, ELF64_SHT_STRTAB, 0,
			0, 0, 0, 0, 0, 1, 0
		};
		assert(k == si.count);

		for (uint16_t i = 1; i < si.count; i++)
			shdrs[i].name_off = e64_str(&shstrtab, shdrs[i].name);

		uint64_t shstr_off = buf.n;
		e64_bytes(&buf, shstrtab.b, shstrtab.n);
		shdrs[si.shstrtab].offset = shstr_off;
		shdrs[si.shstrtab].size = shstrtab.n;

		/* Section header table */
		uint64_t shoff = align_up(buf.n, 8);
		e64_pad_to(&buf, shoff);
		for (uint16_t i = 0; i < si.count; i++)
			emit_shdr(&buf, &shdrs[i]);

		/* Patch Ehdr section table fields:
		 * e_shoff (40), e_shentsize (58), e_shnum (60), e_shstrndx (62) */
		put_le64(buf.b + 40, shoff);
		put_le16(buf.b + 58, SHDR_SIZE);
		put_le16(buf.b + 60, si.count);
		put_le16(buf.b + 62, si.shstrtab);
	}

	out->bytes = buf.b;
	out->size = buf.n;
	return 0;
}

/* ---- public API ---- */

int elf64_static_layout(const struct elf64_image *img, struct elf64_layout *out)
{
	if (!out)
		return -1;
	struct elf64_plan p;
	if (plan_build(img, MODE_STATIC, 0, &p) != 0)
		return -1;
	*out = p.L;
	return 0;
}

int elf64_dynamic_layout(const struct elf64_image *img, struct elf64_layout *out)
{
	if (!out)
		return -1;
	struct elf64_plan p;
	if (plan_build(img, MODE_DYNAMIC, 0, &p) != 0)
		return -1;
	*out = p.L;
	return 0;
}

int elf64_shared_layout(const struct elf64_image *img, struct elf64_layout *out)
{
	if (!out)
		return -1;
	struct elf64_plan p;
	if (plan_build(img, MODE_SHARED, 0, &p) != 0)
		return -1;
	*out = p.L;
	return 0;
}

int elf64_write_static(arena *a, const struct elf64_image *img, struct elf64_buf *out)
{
	return emit_elf64(a, img, MODE_STATIC, out);
}

int elf64_write_dynamic(arena *a, const struct elf64_image *img, struct elf64_buf *out)
{
	return emit_elf64(a, img, MODE_DYNAMIC, out);
}

int elf64_write_shared(arena *a, const struct elf64_image *img, struct elf64_buf *out)
{
	return emit_elf64(a, img, MODE_SHARED, out);
}

int elf64_write_fp(const struct elf64_buf *buf, FILE *fp)
{
	if (!buf || !fp)
		return -1;
	if (buf->size == 0)
		return 0;
	if (!buf->bytes)
		return -1;
	return fwrite(buf->bytes, 1, buf->size, fp) == buf->size ? 0 : -1;
}

/* ---- the segments read back (docs/host.md §10) ---- */

static uint64_t rd64(const uint8_t *p, unsigned n)
{
	uint64_t v = 0;
	for (unsigned i = n; i-- > 0;)
		v = v << 8 | p[i];
	return v;
}

int elf64_print_segments(const uint8_t *b, size_t n, FILE *out)
{
	static const char *const types[] = {"NULL", "LOAD", "DYNAMIC", "INTERP", "NOTE", "SHLIB", "PHDR", "TLS"};
	if (n < EHDR_SIZE || memcmp(b, "\177ELF", 4) != 0 || b[4] != 2 || b[5] != 1) {
		fprintf(out, "not a 64-bit little-endian ELF file\n");
		return -1;
	}
	uint64_t phoff = rd64(b + 0x20, 8);
	unsigned phentsize = (unsigned)rd64(b + 0x36, 2), phnum = (unsigned)rd64(b + 0x38, 2);
	unsigned shnum = (unsigned)rd64(b + 0x3c, 2), type = (unsigned)rd64(b + 0x10, 2);
	unsigned mach = (unsigned)rd64(b + 0x12, 2);
	if (phnum && (phentsize < PHDR_SIZE || phoff > n || (uint64_t)phnum * phentsize > n - phoff)) {
		fprintf(out, "program headers outside the file\n");
		return -1;
	}
	fprintf(out, "ELF64 %s, %s, entry 0x%" PRIx64 ", %u program header%s, %u section header%s\n",
		type == 2 ? "EXEC" : type == 3 ? "DYN" : "?", mach == 183 ? "AArch64" : mach == 62 ? "x86-64" : "?",
		rd64(b + 0x18, 8), phnum, phnum == 1 ? "" : "s", shnum, shnum == 1 ? "" : "s");
	fprintf(out, "  %-12s %-10s %-18s %-10s %-10s %-5s %s\n", "type", "offset", "vaddr", "filesz", "memsz",
		"flags", "align");
	for (unsigned i = 0; i < phnum; i++) {
		const uint8_t *p = b + phoff + (uint64_t)i * phentsize;
		uint32_t pt = (uint32_t)rd64(p, 4), fl = (uint32_t)rd64(p + 4, 4);
		char tn[24];
		if (pt < sizeof types / sizeof *types)
			snprintf(tn, sizeof tn, "%s", types[pt]);
		else if (pt == 0x6474e551u)
			snprintf(tn, sizeof tn, "GNU_STACK");
		else if (pt == 0x6474e552u)
			snprintf(tn, sizeof tn, "GNU_RELRO");
		else
			snprintf(tn, sizeof tn, "0x%08x", (unsigned)pt);
		fprintf(out, "  %-12s 0x%08" PRIx64 " 0x%016" PRIx64 " 0x%08" PRIx64 " 0x%08" PRIx64 " %c%c%c   0x%" PRIx64 "\n",
			tn, rd64(p + 8, 8), rd64(p + 16, 8), rd64(p + 32, 8), rd64(p + 40, 8), fl & 4 ? 'R' : ' ',
			fl & 2 ? 'W' : ' ', fl & 1 ? 'E' : ' ', rd64(p + 48, 8));
	}
	return 0;
}

/* ---- the dynamic section read back (docs/host.md §19.5) ---- */

/* The file offset of vaddr v, len bytes of it in one PT_LOAD's file
 * bytes: 0, or -1. */
static int v2off(const uint8_t *b, size_t n, uint64_t v, uint64_t len, uint64_t *off)
{
	uint64_t phoff = rd64(b + 0x20, 8);
	unsigned phentsize = (unsigned)rd64(b + 0x36, 2), phnum = (unsigned)rd64(b + 0x38, 2);
	for (unsigned i = 0; i < phnum; i++) {
		const uint8_t *p = b + phoff + (uint64_t)i * phentsize;
		uint64_t po = rd64(p + 8, 8), pv = rd64(p + 16, 8), pf = rd64(p + 32, 8);
		if (rd64(p, 4) != ELF64_PT_LOAD || v < pv || v - pv > pf || len > pf - (v - pv))
			continue;
		if (po + (v - pv) + len > n)
			return -1;
		*off = po + (v - pv);
		return 0;
	}
	return -1;
}

static const char *dyn_tag_name(uint64_t t)
{
	switch (t) {
	case ELF64_DT_NEEDED: return "NEEDED";
	case ELF64_DT_HASH: return "HASH";
	case ELF64_DT_STRTAB: return "STRTAB";
	case ELF64_DT_SYMTAB: return "SYMTAB";
	case ELF64_DT_RELA: return "RELA";
	case ELF64_DT_RELASZ: return "RELASZ";
	case ELF64_DT_RELAENT: return "RELAENT";
	case ELF64_DT_STRSZ: return "STRSZ";
	case ELF64_DT_SYMENT: return "SYMENT";
	case ELF64_DT_SONAME: return "SONAME";
	case ELF64_DT_FLAGS: return "FLAGS";
	default: return NULL;
	}
}

static const char *rel_name(uint32_t t, unsigned mach)
{
	if (mach == EM_AARCH64)
		return t == ELF64_R_AARCH64_GLOB_DAT ? "R_AARCH64_GLOB_DAT"
		       : t == ELF64_R_AARCH64_RELATIVE ? "R_AARCH64_RELATIVE" : NULL;
	return t == ELF64_R_X86_64_GLOB_DAT ? "R_X86_64_GLOB_DAT"
	       : t == ELF64_R_X86_64_RELATIVE ? "R_X86_64_RELATIVE" : NULL;
}

int elf64_print_dynamic(const uint8_t *b, size_t n, FILE *out)
{
	if (n < EHDR_SIZE || memcmp(b, "\177ELF", 4) != 0 || b[4] != 2 || b[5] != 1)
		return -1;
	uint64_t phoff = rd64(b + 0x20, 8);
	unsigned phentsize = (unsigned)rd64(b + 0x36, 2), phnum = (unsigned)rd64(b + 0x38, 2);
	unsigned mach = (unsigned)rd64(b + 0x12, 2);
	if (phnum && (phentsize < PHDR_SIZE || phoff > n || (uint64_t)phnum * phentsize > n - phoff))
		return -1;
	uint64_t doff = 0, dsz = 0, dv = 0;
	int have = 0;
	for (unsigned i = 0; i < phnum; i++) {
		const uint8_t *p = b + phoff + (uint64_t)i * phentsize;
		if (rd64(p, 4) == ELF64_PT_INTERP) {
			uint64_t io = rd64(p + 8, 8), is = rd64(p + 32, 8);
			if (io < n && is <= n - io && is > 0 && b[io + is - 1] == '\0')
				fprintf(out, "interpreter: %s\n", (const char *)b + io);
		}
		if (rd64(p, 4) == ELF64_PT_DYNAMIC) {
			doff = rd64(p + 8, 8);
			dv = rd64(p + 16, 8);
			dsz = rd64(p + 32, 8);
			have = 1;
		}
	}
	if (!have)
		return 0;   /* a static image */
	if (doff > n || dsz > n - doff) {
		fprintf(out, "the dynamic section is outside the file\n");
		return -1;
	}
	uint64_t strtab = 0, strsz = 0, symtab = 0, rela = 0, relasz = 0, hash = 0;
	unsigned count = 0;
	for (uint64_t o = doff; o + DYN64_SIZE <= doff + dsz; o += DYN64_SIZE) {
		uint64_t t = rd64(b + o, 8), v = rd64(b + o + 8, 8);
		count++;
		if (t == ELF64_DT_NULL)
			break;
		strtab = t == ELF64_DT_STRTAB ? v : strtab;
		strsz = t == ELF64_DT_STRSZ ? v : strsz;
		symtab = t == ELF64_DT_SYMTAB ? v : symtab;
		rela = t == ELF64_DT_RELA ? v : rela;
		relasz = t == ELF64_DT_RELASZ ? v : relasz;
		hash = t == ELF64_DT_HASH ? v : hash;
	}
	uint64_t stro = 0;
	int strs = strtab && strsz && v2off(b, n, strtab, strsz, &stro) == 0 && b[stro + strsz - 1] == '\0';
	fprintf(out, "dynamic section at 0x%" PRIx64 ": %u entries\n", dv, count);
	for (uint64_t o = doff; o + DYN64_SIZE <= doff + dsz; o += DYN64_SIZE) {
		uint64_t t = rd64(b + o, 8), v = rd64(b + o + 8, 8);
		const char *tn = dyn_tag_name(t);
		if (t == ELF64_DT_NULL) {
			fprintf(out, "  NULL\n");
			break;
		}
		if (!tn)
			fprintf(out, "  0x%-7" PRIx64 " 0x%" PRIx64 "\n", t, v);
		else if ((t == ELF64_DT_NEEDED || t == ELF64_DT_SONAME) && strs && v < strsz)
			fprintf(out, "  %-9s %s\n", tn, (const char *)b + stro + v);
		else if (t == ELF64_DT_FLAGS)
			fprintf(out, "  %-9s 0x%" PRIx64 "%s\n", tn, v, v & ELF64_DF_BIND_NOW ? " BIND_NOW" : "");
		else if (t == ELF64_DT_RELASZ || t == ELF64_DT_RELAENT || t == ELF64_DT_STRSZ ||
			 t == ELF64_DT_SYMENT)
			fprintf(out, "  %-9s %" PRIu64 " bytes\n", tn, v);
		else
			fprintf(out, "  %-9s 0x%" PRIx64 "\n", tn, v);
	}
	/* the symbols: as many as the hash table's chains */
	uint64_t ho = 0, symo = 0;
	uint32_t nsyms = 0;
	if (hash && v2off(b, n, hash, 8, &ho) == 0)
		nsyms = (uint32_t)rd64(b + ho + 4, 4);
	if (!symtab || !nsyms || v2off(b, n, symtab, (uint64_t)nsyms * SYM64_SIZE, &symo) != 0)
		nsyms = 0;
	if (relasz) {
		uint64_t ro = 0;
		if (!rela || v2off(b, n, rela, relasz, &ro) != 0) {
			fprintf(out, "the relocations are outside the file\n");
			return -1;
		}
		fprintf(out, "relocations: %" PRIu64 "\n", relasz / RELA64_SIZE);
		for (uint64_t o = ro; o + RELA64_SIZE <= ro + relasz; o += RELA64_SIZE) {
			uint64_t info = rd64(b + o + 8, 8);
			uint32_t type = (uint32_t)info, sym = (uint32_t)(info >> 32);
			const char *rn = rel_name(type, mach), *sn = "?";
			if (sym < nsyms && strs) {
				uint32_t name = (uint32_t)rd64(b + symo + (uint64_t)sym * SYM64_SIZE, 4);
				if (name < strsz)
					sn = (const char *)b + stro + name;
			}
			char tb[24];
			if (!rn) {
				snprintf(tb, sizeof tb, "type %u", (unsigned)type);
				rn = tb;
			}
			fprintf(out, "  0x%016" PRIx64 " %-20s %s + %" PRIu64 "\n", rd64(b + o, 8), rn, sn,
				rd64(b + o + 16, 8));
		}
	}
	if (nsyms > 1) {
		fprintf(out, "dynamic symbols: %u\n", nsyms - 1);
		for (uint32_t i = 1; i < nsyms; i++) {
			const uint8_t *s = b + symo + (uint64_t)i * SYM64_SIZE;
			uint32_t name = (uint32_t)rd64(s, 4);
			unsigned info = s[4], shndx = (unsigned)rd64(s + 6, 2);
			const char *sn = strs && name < strsz ? (const char *)b + stro + name : "?";
			unsigned bind = info >> 4, type = info & 15;
			fprintf(out, "  %-6s %-6s %s 0x%016" PRIx64 " %6" PRIu64 "  %s\n",
				bind == ELF64_STB_GLOBAL ? "GLOBAL" : bind == ELF64_STB_WEAK ? "WEAK" : "LOCAL",
				type == ELF64_STT_FUNC ? "FUNC" : type == ELF64_STT_OBJECT ? "OBJECT" : "NOTYPE",
				shndx == ELF64_SHN_UNDEF ? "UND" : "DEF", rd64(s + 8, 8), rd64(s + 16, 8), sn);
		}
	}
	return 0;
}
