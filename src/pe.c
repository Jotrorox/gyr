/* 64-bit PE32+ executable and DLL writer & validator for Windows x86-64
 * (Phase 4, Task 92). See src/pe.h for the public interface. */

#include "pe.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* ---- Constants ------------------------------------------------------------- */

#define PE_DOS_HDR_SIZE   64u
#define PE_COFF_HDR_SIZE  20u
#define PE_OPT64_HDR_SIZE 240u /* 112 fixed + 16 * 8 data directories */
#define PE_SECT_HDR_SIZE  40u
#define PE_IMPORT_DESC_SZ 20u
#define PE_EXPORT_DIR_SZ  40u
#define PE_RUNTIME_FN_SZ  12u

#define PE_DEFAULT_STACK_RESERVE 0x100000ULL /* 1 MiB */
#define PE_DEFAULT_STACK_COMMIT  0x1000ULL   /* 4 KiB */
#define PE_DEFAULT_HEAP_RESERVE  0x100000ULL /* 1 MiB */
#define PE_DEFAULT_HEAP_COMMIT   0x1000ULL   /* 4 KiB */

/* Standard 64-byte 16-bit DOS stub: prints "This program cannot be run in DOS
 * mode.\r\r\n$" and exits with status 1. */
static const uint8_t pe_dos_stub[64] = {
	0x0e, 0x1f, 0xba, 0x0e, 0x00, 0xb4, 0x09, 0xcd,
	0x21, 0xb8, 0x01, 0x4c, 0xcd, 0x21, 0x54, 0x68,
	0x69, 0x73, 0x20, 0x70, 0x72, 0x6f, 0x67, 0x72,
	0x61, 0x6d, 0x20, 0x63, 0x61, 0x6e, 0x6e, 0x6f,
	0x74, 0x20, 0x62, 0x65, 0x20, 0x72, 0x75, 0x6e,
	0x20, 0x69, 0x6e, 0x20, 0x44, 0x4f, 0x53, 0x20,
	0x6d, 0x6f, 0x64, 0x65, 0x2e, 0x0d, 0x0d, 0x0a,
	0x24, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

/* ---- Helpers --------------------------------------------------------------- */

static void set_err(char *err, size_t errlen, const char *fmt, ...)
{
	if (!err || errlen == 0)
		return;
	va_list ap;
	va_start(ap, fmt);
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
#endif
	(void)vsnprintf(err, errlen, fmt, ap);
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
	va_end(ap);
}

static uint32_t align_up32(uint32_t v, uint32_t a)
{
	return (v + a - 1u) & ~(a - 1u);
}

static int is_pow2_u32(uint32_t v)
{
	return v != 0 && (v & (v - 1u)) == 0;
}

static uint16_t rd16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const uint8_t *p)
{
	return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

static void wr16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void wr32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void wr64(uint8_t *p, uint64_t v)
{
	wr32(p, (uint32_t)(v & 0xffffffffu));
	wr32(p + 4, (uint32_t)(v >> 32));
}

static int pe_stricmp(const char *a, const char *b)
{
	for (;;) {
		int ca = tolower((unsigned char)*a);
		int cb = tolower((unsigned char)*b);
		if (ca != cb || ca == 0)
			return ca - cb;
		a++;
		b++;
	}
}

/* Returns 1 if imports[idx].dll is the first occurrence of that DLL name. */
static int is_first_dll(const struct pe_import *imps, uint32_t idx)
{
	for (uint32_t j = 0; j < idx; j++) {
		if (pe_stricmp(imps[j].dll, imps[idx].dll) == 0)
			return 0;
	}
	return 1;
}

/* Returns the number of slots required for a single high-level unwind op,
 * or 0 on invalid op. */
static uint32_t unwind_op_slots(const struct pe_func_unwind *fn, const struct pe_unwind_op *op,
				char *err, size_t errlen)
{
	if (op->code_offset > fn->prolog_size) {
		set_err(err, errlen, "unwind code_offset %u exceeds prolog_size %u",
			op->code_offset, fn->prolog_size);
		return 0;
	}
	switch (op->kind) {
	case PE_UNWIND_PUSH_NONVOL:
		if (op->reg > 15u || op->reg == PE_REG_RSP) {
			set_err(err, errlen, "invalid PUSH_NONVOL register %u", op->reg);
			return 0;
		}
		return 1u;
	case PE_UNWIND_ALLOC:
		if (op->size < 8u || (op->size & 7u) != 0) {
			set_err(err, errlen, "unwind ALLOC size %u must be >= 8 and 8-byte aligned",
				op->size);
			return 0;
		}
		if (op->size <= 128u)
			return 1u;
		if ((op->size / 8u) <= 0xffffu)
			return 2u;
		return 3u;
	case PE_UNWIND_SET_FPREG:
		if (fn->frame_reg == 0 || fn->frame_reg > 15u || fn->frame_offset > 15u) {
			set_err(err, errlen, "SET_FPREG requires valid frame_reg (1..15) and frame_offset (0..15)");
			return 0;
		}
		return 1u;
	case PE_UNWIND_SAVE_NONVOL:
		if (op->reg > 15u || (op->size & 7u) != 0) {
			set_err(err, errlen, "invalid SAVE_NONVOL reg=%u offset=%u", op->reg, op->size);
			return 0;
		}
		return (op->size / 8u) <= 0xffffu ? 2u : 3u;
	case PE_UNWIND_SAVE_XMM128:
		if (op->reg > 15u || (op->size & 15u) != 0) {
			set_err(err, errlen, "invalid SAVE_XMM128 reg=%u offset=%u", op->reg, op->size);
			return 0;
		}
		return (op->size / 16u) <= 0xffffu ? 2u : 3u;
	default:
		set_err(err, errlen, "unknown unwind op kind %u", op->kind);
		return 0;
	}
}

/* Computes the byte size of one UNWIND_INFO record (4-byte aligned), or 0 on error. */
static uint32_t unwind_info_size(const struct pe_func_unwind *fn, uint8_t *slots_out,
				 char *err, size_t errlen)
{
	if (fn->frame_reg > 15u || fn->frame_offset > 15u) {
		set_err(err, errlen, "invalid frame_reg=%u or frame_offset=%u",
			fn->frame_reg, fn->frame_offset);
		return 0;
	}
	if (fn->nops > 0 && !fn->ops) {
		set_err(err, errlen, "unwind ops pointer is NULL with nops=%u", fn->nops);
		return 0;
	}
	uint32_t slots = 0;
	for (uint32_t i = 0; i < fn->nops; i++) {
		uint32_t s = unwind_op_slots(fn, &fn->ops[i], err, errlen);
		if (s == 0)
			return 0;
		slots += s;
		if (slots > 255u) {
			set_err(err, errlen, "function exceeds 255 UNWIND_CODE slots");
			return 0;
		}
	}
	if (slots_out)
		*slots_out = (uint8_t)slots;
	uint32_t padded_slots = align_up32(slots, 2u);
	return 4u + padded_slots * 2u;
}

/* ---- PE Checksum ----------------------------------------------------------- */

uint32_t pe_checksum(const uint8_t *buf, size_t len)
{
	if (!buf || len < PE_DOS_HDR_SIZE)
		return 0;
	if (rd16(buf) != PE_DOS_MAGIC)
		return 0;
	uint32_t pe_off = rd32(buf + 0x3c);
	if (pe_off < PE_DOS_HDR_SIZE || (size_t)pe_off + 24u + 68u > len)
		return 0;
	size_t csum_off = (size_t)pe_off + 24u + 64u;
	uint32_t sum = 0;
	for (size_t i = 0; i < len; i += 2) {
		if (i == csum_off || i == csum_off + 2)
			continue;
		uint16_t w = (uint16_t)buf[i];
		if (i + 1 < len)
			w |= (uint16_t)((uint16_t)buf[i + 1] << 8);
		sum += w;
		sum = (sum & 0xffffu) + (sum >> 16);
	}
	sum = (sum & 0xffffu) + (sum >> 16);
	return sum + (uint32_t)len;
}

/* ---- Pass 1: Deterministic Layout ------------------------------------------ */

int pe_layout(const struct pe_input *in, struct pe_layout *out, char *err, size_t errlen)
{
	if (!in || !out) {
		set_err(err, errlen, "NULL pe_input or pe_layout");
		return -1;
	}
	memset(out, 0, sizeof *out);

	if (in->kind != PE_EXE && in->kind != PE_DLL) {
		set_err(err, errlen, "invalid PE kind %u", in->kind);
		return -1;
	}
	if (in->text_size == 0 || in->text_size > 0x70000000u) {
		set_err(err, errlen, "invalid .text size %zu", in->text_size);
		return -1;
	}
	if (in->rodata_size > 0x70000000u || in->data_size > 0x70000000u ||
	    in->bss_size > 0x70000000u) {
		set_err(err, errlen, "section size exceeds PE32+ 32-bit RVA limits");
		return -1;
	}
	if ((in->kind == PE_EXE || in->has_entry) && in->entry_offset >= in->text_size) {
		set_err(err, errlen, "entry_offset %u >= text_size %zu",
			in->entry_offset, in->text_size);
		return -1;
	}

	uint64_t image_base = in->image_base;
	if (image_base == 0)
		image_base = (in->kind == PE_DLL) ? PE_DLL_BASE : PE_EXE_BASE;
	if ((image_base & 0xffffULL) != 0) {
		set_err(err, errlen, "image_base 0x%" PRIx64 " must be 64 KB aligned", image_base);
		return -1;
	}
	out->image_base = image_base;

	if (in->nimports > 0 && !in->imports) {
		set_err(err, errlen, "imports is NULL with nimports=%u", in->nimports);
		return -1;
	}
	if (in->nexports > 0 && !in->exports) {
		set_err(err, errlen, "exports is NULL with nexports=%u", in->nexports);
		return -1;
	}
	if (in->nfuncs > 0 && !in->funcs) {
		set_err(err, errlen, "funcs is NULL with nfuncs=%u", in->nfuncs);
		return -1;
	}
	if (in->nrelocs > 0 && !in->relocs) {
		set_err(err, errlen, "relocs is NULL with nrelocs=%u", in->nrelocs);
		return -1;
	}
	if (in->nextra > PE_MAX_EXTRA || (in->nextra > 0 && !in->extra)) {
		set_err(err, errlen, "%u extra sections (PE_MAX_EXTRA = %u)", in->nextra, PE_MAX_EXTRA);
		return -1;
	}
	if (in->nsyms > 0 && !in->syms) {
		set_err(err, errlen, "syms is NULL with nsyms=%u", in->nsyms);
		return -1;
	}
	for (uint32_t i = 0; i < in->nextra; i++)
		if (!in->extra[i].name || !in->extra[i].name[0] || strlen(in->extra[i].name) > 64u ||
		    (in->extra[i].size && !in->extra[i].bytes) || in->extra[i].size > 0x70000000u) {
			set_err(err, errlen, "extra section %u has no name, a name over 64 bytes or no bytes", i);
			return -1;
		}
	for (uint32_t i = 0; i < in->nsyms; i++)
		if (!in->syms[i].name || !in->syms[i].name[0]) {
			set_err(err, errlen, "symbol %u has no name", i);
			return -1;
		}

	/* Validate imports and measure DLL count, IAT/ILT, hint/name, and DLL name bytes. */
	uint32_t ndlls = 0;
	uint32_t hint_name_bytes = 0;
	uint32_t dll_name_bytes = 0;
	for (uint32_t i = 0; i < in->nimports; i++) {
		const struct pe_import *imp = &in->imports[i];
		if (!imp->dll || !imp->dll[0]) {
			set_err(err, errlen, "import %u has empty DLL name", i);
			return -1;
		}
		if (!imp->name && imp->ordinal == 0) {
			set_err(err, errlen, "import %u has neither name nor ordinal", i);
			return -1;
		}
		if (imp->name && !imp->name[0]) {
			set_err(err, errlen, "import %u has empty symbol name", i);
			return -1;
		}
		if (is_first_dll(in->imports, i)) {
			ndlls++;
			dll_name_bytes += (uint32_t)strlen(imp->dll) + 1u;
		}
		if (imp->name) {
			uint32_t entry_sz = 2u + (uint32_t)strlen(imp->name) + 1u;
			hint_name_bytes += align_up32(entry_sz, 2u);
		}
	}

	/* Validate exports and measure Export Directory bytes. */
	uint32_t export_bytes = 0;
	if (in->nexports > 0) {
		const char *dll_name = (in->dll_name && in->dll_name[0]) ? in->dll_name : "out.dll";
		export_bytes = PE_EXPORT_DIR_SZ + in->nexports * 4u + in->nexports * 4u +
			       in->nexports * 2u + (uint32_t)strlen(dll_name) + 1u;
		for (uint32_t i = 0; i < in->nexports; i++) {
			if (!in->exports[i].name || !in->exports[i].name[0]) {
				set_err(err, errlen, "export %u has empty name", i);
				return -1;
			}
			export_bytes += (uint32_t)strlen(in->exports[i].name) + 1u;
		}
	}

	/* Validate unwind descriptors and measure .xdata bytes. */
	uint32_t xdata_bytes = 0;
	for (uint32_t i = 0; i < in->nfuncs; i++) {
		uint32_t sz = unwind_info_size(&in->funcs[i], NULL, err, errlen);
		if (sz == 0)
			return -1;
		xdata_bytes += sz;
	}

	/* Measure .reloc bytes by counting distinct 4 KiB pages. */
	uint32_t reloc_bytes = 0;
	for (uint32_t i = 0; i < in->nrelocs; i++) {
		uint32_t page = in->relocs[i] & ~0xfffu;
		int seen = 0;
		for (uint32_t j = 0; j < i; j++) {
			if ((in->relocs[j] & ~0xfffu) == page) {
				seen = 1;
				break;
			}
		}
		if (seen)
			continue;
		uint32_t cnt = 0;
		for (uint32_t j = i; j < in->nrelocs; j++) {
			if ((in->relocs[j] & ~0xfffu) == page)
				cnt++;
		}
		reloc_bytes += 8u + align_up32(cnt, 2u) * 2u;
	}

	/* Determine which sections will be emitted. */
	out->has_rdata = (in->rodata_size > 0 || in->nimports > 0 || in->nexports > 0 ||
			  in->nfuncs > 0) ? 1 : 0;
	out->has_pdata = (in->nfuncs > 0) ? 1 : 0;
	out->has_data = (in->data_size > 0 || in->bss_size > 0) ? 1 : 0;
	out->has_reloc = (in->nrelocs > 0) ? 1 : 0;

	uint16_t nsects = 1u; /* .text */
	if (out->has_rdata)
		nsects++;
	if (out->has_pdata)
		nsects++;
	if (out->has_data)
		nsects++;
	if (out->has_reloc)
		nsects++;
	nsects = (uint16_t)(nsects + in->nextra);
	out->nsections = nsects;

	uint32_t raw_hdrs = PE_DOS_STUB_END + 4u + PE_COFF_HDR_SIZE + PE_OPT64_HDR_SIZE +
			    (uint32_t)nsects * PE_SECT_HDR_SIZE;
	out->size_of_headers = align_up32(raw_hdrs, PE_FILE_ALIGN);

	uint32_t cur_rva = PE_SECT_ALIGN;
	uint32_t cur_off = out->size_of_headers;

	/* 1. .text */
	out->text_rva = cur_rva;
	out->text_raw_off = cur_off;
	out->text_raw_size = align_up32((uint32_t)in->text_size, PE_FILE_ALIGN);
	cur_rva += align_up32((uint32_t)in->text_size, PE_SECT_ALIGN);
	cur_off += out->text_raw_size;

	if (in->kind == PE_EXE || in->has_entry)
		out->entry_rva = out->text_rva + in->entry_offset;
	else
		out->entry_rva = 0;

	/* 2. .rdata: IAT -> rodata -> Import Dir (+ ILT + Hint/Name + DLLs) -> Export Dir -> .xdata */
	if (out->has_rdata) {
		out->rdata_rva = cur_rva;
		out->rdata_raw_off = cur_off;
		uint32_t pos = 0;

		if (in->nimports > 0) {
			uint32_t thunk_slots = in->nimports + ndlls;
			out->iat_rva = out->rdata_rva + pos;
			out->iat_size = thunk_slots * 8u;
			pos += out->iat_size;
		}

		if (in->rodata_size > 0) {
			pos = align_up32(pos, 16u);
			out->rodata_rva = out->rdata_rva + pos;
			pos += (uint32_t)in->rodata_size;
		}

		if (in->nimports > 0) {
			pos = align_up32(pos, 4u);
			out->import_dir_rva = out->rdata_rva + pos;
			out->import_dir_size = (ndlls + 1u) * PE_IMPORT_DESC_SZ;
			pos += out->import_dir_size;

			pos = align_up32(pos, 8u);
			/* ILT (OriginalFirstThunk) */
			pos += (in->nimports + ndlls) * 8u;
			/* Hint/Name entries (2-byte aligned) */
			pos = align_up32(pos, 2u);
			pos += hint_name_bytes;
			/* DLL name strings */
			pos += dll_name_bytes;
		}

		if (in->nexports > 0) {
			pos = align_up32(pos, 4u);
			out->export_dir_rva = out->rdata_rva + pos;
			out->export_dir_size = export_bytes;
			pos += export_bytes;
		}

		if (in->nfuncs > 0) {
			pos = align_up32(pos, 4u);
			out->xdata_rva = out->rdata_rva + pos;
			out->xdata_size = xdata_bytes;
			pos += xdata_bytes;
		}

		out->rdata_vsize = pos;
		out->rdata_raw_size = align_up32(pos, PE_FILE_ALIGN);
		cur_rva += align_up32(pos, PE_SECT_ALIGN);
		cur_off += out->rdata_raw_size;
	}

	/* 3. .pdata */
	if (out->has_pdata) {
		out->pdata_rva = cur_rva;
		out->pdata_vsize = in->nfuncs * PE_RUNTIME_FN_SZ;
		out->pdata_raw_off = cur_off;
		out->pdata_raw_size = align_up32(out->pdata_vsize, PE_FILE_ALIGN);
		cur_rva += align_up32(out->pdata_vsize, PE_SECT_ALIGN);
		cur_off += out->pdata_raw_size;
	}

	/* 4. .data (initialized data + zero-filled BSS tail) */
	if (out->has_data) {
		out->data_rva = cur_rva;
		if (in->data_size > 0) {
			out->data_raw_off = cur_off;
			out->data_raw_size = align_up32((uint32_t)in->data_size, PE_FILE_ALIGN);
			uint32_t bss_off = in->bss_size > 0
						   ? align_up32((uint32_t)in->data_size, 8u)
						   : (uint32_t)in->data_size;
			out->bss_rva = out->data_rva + bss_off;
			out->data_vsize = bss_off + (uint32_t)in->bss_size;
			cur_off += out->data_raw_size;
		} else {
			out->data_raw_off = 0;
			out->data_raw_size = 0;
			out->bss_rva = out->data_rva;
			out->data_vsize = (uint32_t)in->bss_size;
		}
		cur_rva += align_up32(out->data_vsize, PE_SECT_ALIGN);
	}

	/* 5. .reloc */
	if (out->has_reloc) {
		out->reloc_rva = cur_rva;
		out->reloc_vsize = reloc_bytes;
		out->reloc_raw_off = cur_off;
		out->reloc_raw_size = align_up32(reloc_bytes, PE_FILE_ALIGN);
		cur_rva += align_up32(reloc_bytes, PE_SECT_ALIGN);
		cur_off += out->reloc_raw_size;
	}

	/* 6. the extra sections (--debug's DWARF, docs/windows.md §3.5) */
	for (uint32_t i = 0; i < in->nextra; i++) {
		out->extra_rva[i] = cur_rva;
		out->extra_raw_off[i] = in->extra[i].size ? cur_off : 0;
		out->extra_raw_size[i] = align_up32(in->extra[i].size, PE_FILE_ALIGN);
		cur_rva += align_up32(in->extra[i].size ? in->extra[i].size : 1u, PE_SECT_ALIGN);
		cur_off += out->extra_raw_size[i];
	}

	/* 7. the COFF symbol table and its string table, after the sections */
	uint32_t strtab = 4u;
	for (uint32_t i = 0; i < in->nextra; i++)
		if (strlen(in->extra[i].name) > 8u)
			strtab += (uint32_t)strlen(in->extra[i].name) + 1u;
	for (uint32_t i = 0; i < in->nsyms; i++)
		if (strlen(in->syms[i].name) > 8u)
			strtab += (uint32_t)strlen(in->syms[i].name) + 1u;
	if (in->nsyms > 0 || strtab > 4u) {
		out->symtab_off = cur_off;
		out->strtab_size = strtab;
		cur_off += in->nsyms * 18u + strtab;
	}

	out->size_of_image = cur_rva;
	out->file_size = cur_off;
	return 0;
}

uint32_t pe_import_rva(const struct pe_input *in, const struct pe_layout *l, uint32_t index)
{
	if (!in || !l || !in->imports || index >= in->nimports || l->iat_rva == 0)
		return 0;
	const char *target_dll = in->imports[index].dll;
	uint32_t first_idx = index;
	for (uint32_t j = 0; j < index; j++) {
		if (pe_stricmp(in->imports[j].dll, target_dll) == 0) {
			first_idx = j;
			break;
		}
	}

	uint32_t slot = 0;
	/* Count all slots belonging to DLLs whose first appearance is before first_idx. */
	for (uint32_t d = 0; d < first_idx; d++) {
		if (!is_first_dll(in->imports, d))
			continue;
		for (uint32_t k = d; k < in->nimports; k++) {
			if (pe_stricmp(in->imports[k].dll, in->imports[d].dll) == 0)
				slot++;
		}
		slot++; /* NULL terminator thunk for DLL d */
	}
	/* Add ordinal position within target_dll's own IAT subarray. */
	for (uint32_t k = first_idx; k < index; k++) {
		if (pe_stricmp(in->imports[k].dll, target_dll) == 0)
			slot++;
	}
	return l->iat_rva + slot * 8u;
}

/* ---- Sorting helpers (O(N log N) heapsort, no VLAs or qsort globals) ------- */

static void sort_u32_asc(uint32_t *arr, uint32_t n)
{
	if (n < 2)
		return;
	for (uint32_t start = n / 2u; start > 0; start--) {
		uint32_t root = start - 1u;
		for (;;) {
			uint32_t child = root * 2u + 1u;
			if (child >= n)
				break;
			if (child + 1u < n && arr[child] < arr[child + 1u])
				child++;
			if (arr[root] >= arr[child])
				break;
			uint32_t tmp = arr[root];
			arr[root] = arr[child];
			arr[child] = tmp;
			root = child;
		}
	}
	for (uint32_t end = n - 1u; end > 0; end--) {
		uint32_t tmp = arr[end];
		arr[end] = arr[0];
		arr[0] = tmp;
		uint32_t root = 0;
		for (;;) {
			uint32_t child = root * 2u + 1u;
			if (child >= end)
				break;
			if (child + 1u < end && arr[child] < arr[child + 1u])
				child++;
			if (arr[root] >= arr[child])
				break;
			tmp = arr[root];
			arr[root] = arr[child];
			arr[child] = tmp;
			root = child;
		}
	}
}

static void sort_export_indices(const struct pe_export *exps, uint32_t *idx, uint32_t n)
{
	if (n < 2)
		return;
	for (uint32_t start = n / 2u; start > 0; start--) {
		uint32_t root = start - 1u;
		for (;;) {
			uint32_t child = root * 2u + 1u;
			if (child >= n)
				break;
			if (child + 1u < n && strcmp(exps[idx[child]].name, exps[idx[child + 1u]].name) < 0)
				child++;
			if (strcmp(exps[idx[root]].name, exps[idx[child]].name) >= 0)
				break;
			uint32_t tmp = idx[root];
			idx[root] = idx[child];
			idx[child] = tmp;
			root = child;
		}
	}
	for (uint32_t end = n - 1u; end > 0; end--) {
		uint32_t tmp = idx[end];
		idx[end] = idx[0];
		idx[0] = tmp;
		uint32_t root = 0;
		for (;;) {
			uint32_t child = root * 2u + 1u;
			if (child >= end)
				break;
			if (child + 1u < end && strcmp(exps[idx[child]].name, exps[idx[child + 1u]].name) < 0)
				child++;
			if (strcmp(exps[idx[root]].name, exps[idx[child]].name) >= 0)
				break;
			tmp = idx[root];
			idx[root] = idx[child];
			idx[child] = tmp;
			root = child;
		}
	}
}

static void sort_func_indices(const struct pe_func_unwind *fns, uint32_t *idx, uint32_t n)
{
	if (n < 2)
		return;
	for (uint32_t start = n / 2u; start > 0; start--) {
		uint32_t root = start - 1u;
		for (;;) {
			uint32_t child = root * 2u + 1u;
			if (child >= n)
				break;
			if (child + 1u < n && fns[idx[child]].begin_rva < fns[idx[child + 1u]].begin_rva)
				child++;
			if (fns[idx[root]].begin_rva >= fns[idx[child]].begin_rva)
				break;
			uint32_t tmp = idx[root];
			idx[root] = idx[child];
			idx[child] = tmp;
			root = child;
		}
	}
	for (uint32_t end = n - 1u; end > 0; end--) {
		uint32_t tmp = idx[end];
		idx[end] = idx[0];
		idx[0] = tmp;
		uint32_t root = 0;
		for (;;) {
			uint32_t child = root * 2u + 1u;
			if (child >= end)
				break;
			if (child + 1u < end && fns[idx[child]].begin_rva < fns[idx[child + 1u]].begin_rva)
				child++;
			if (fns[idx[root]].begin_rva >= fns[idx[child]].begin_rva)
				break;
			tmp = idx[root];
			idx[root] = idx[child];
			idx[child] = tmp;
			root = child;
		}
	}
}

static void emit_section_header(uint8_t *p, const char *name, uint32_t vsize, uint32_t vaddr,
				uint32_t raw_size, uint32_t raw_off, uint32_t chars)
{
	size_t nlen = strlen(name);
	if (nlen > 8u)
		nlen = 8u;
	memcpy(p, name, nlen);
	wr32(p + 8, vsize);
	wr32(p + 12, vaddr);
	wr32(p + 16, raw_size);
	wr32(p + 20, raw_off);
	/* PointerToRelocations, PointerToLinenumbers, NumberOf* = 0 */
	wr32(p + 36, chars);
}

/* Emits one UNWIND_INFO structure at dst and returns its byte size. */
static uint32_t emit_unwind_info(uint8_t *dst, const struct pe_func_unwind *fn)
{
	uint8_t total_slots = 0;
	uint32_t byte_sz = unwind_info_size(fn, &total_slots, NULL, 0);

	/* Sort ops by code_offset descending; break ties by original index descending
	 * (reverse of prologue order). */
	uint32_t order[256];
	for (uint32_t i = 0; i < fn->nops; i++)
		order[i] = i;
	for (uint32_t i = 1; i < fn->nops; i++) {
		uint32_t key = order[i];
		uint32_t j = i;
		while (j > 0) {
			uint32_t prev = order[j - 1u];
			uint8_t c_prev = fn->ops[prev].code_offset;
			uint8_t c_key = fn->ops[key].code_offset;
			if (c_prev > c_key || (c_prev == c_key && prev > key))
				break;
			order[j] = prev;
			j--;
		}
		order[j] = key;
	}

	dst[0] = (uint8_t)((PE_UNW_VERSION & 0x7u) | ((PE_UNW_FLAG_NHANDLER & 0x1fu) << 3));
	dst[1] = fn->prolog_size;
	dst[2] = total_slots;
	dst[3] = (uint8_t)((fn->frame_reg & 0xfu) | ((fn->frame_offset & 0xfu) << 4));

	uint8_t *cp = dst + 4;
	for (uint32_t i = 0; i < fn->nops; i++) {
		const struct pe_unwind_op *op = &fn->ops[order[i]];
		switch (op->kind) {
		case PE_UNWIND_PUSH_NONVOL:
			cp[0] = op->code_offset;
			cp[1] = (uint8_t)(PE_UWOP_PUSH_NONVOL | ((op->reg & 0xfu) << 4));
			cp += 2;
			break;
		case PE_UNWIND_ALLOC:
			if (op->size <= 128u) {
				uint8_t info = (uint8_t)((op->size / 8u) - 1u);
				cp[0] = op->code_offset;
				cp[1] = (uint8_t)(PE_UWOP_ALLOC_SMALL | (info << 4));
				cp += 2;
			} else if ((op->size / 8u) <= 0xffffu) {
				cp[0] = op->code_offset;
				cp[1] = (uint8_t)(PE_UWOP_ALLOC_LARGE | (0u << 4));
				wr16(cp + 2, (uint16_t)(op->size / 8u));
				cp += 4;
			} else {
				cp[0] = op->code_offset;
				cp[1] = (uint8_t)(PE_UWOP_ALLOC_LARGE | (1u << 4));
				wr32(cp + 2, op->size);
				cp += 6;
			}
			break;
		case PE_UNWIND_SET_FPREG:
			cp[0] = op->code_offset;
			cp[1] = (uint8_t)(PE_UWOP_SET_FPREG | (0u << 4));
			cp += 2;
			break;
		case PE_UNWIND_SAVE_NONVOL:
			if ((op->size / 8u) <= 0xffffu) {
				cp[0] = op->code_offset;
				cp[1] = (uint8_t)(PE_UWOP_SAVE_NONVOL | ((op->reg & 0xfu) << 4));
				wr16(cp + 2, (uint16_t)(op->size / 8u));
				cp += 4;
			} else {
				cp[0] = op->code_offset;
				cp[1] = (uint8_t)(PE_UWOP_SAVE_NONVOL_FAR | ((op->reg & 0xfu) << 4));
				wr32(cp + 2, op->size);
				cp += 6;
			}
			break;
		case PE_UNWIND_SAVE_XMM128:
			if ((op->size / 16u) <= 0xffffu) {
				cp[0] = op->code_offset;
				cp[1] = (uint8_t)(PE_UWOP_SAVE_XMM128 | ((op->reg & 0xfu) << 4));
				wr16(cp + 2, (uint16_t)(op->size / 16u));
				cp += 4;
			} else {
				cp[0] = op->code_offset;
				cp[1] = (uint8_t)(PE_UWOP_SAVE_XMM128_FAR | ((op->reg & 0xfu) << 4));
				wr32(cp + 2, op->size);
				cp += 6;
			}
			break;
		}
	}
	return byte_sz;
}

/* ---- Pass 2: Emit Complete PE32+ Image ------------------------------------- */

int pe_write(arena *a, const struct pe_input *in, struct pe_buf *out,
	     struct pe_layout *layout_out, char *err, size_t errlen)
{
	if (!a || !in || !out) {
		set_err(err, errlen, "NULL arena, input, or output");
		return -1;
	}
	struct pe_layout l;
	if (pe_layout(in, &l, err, errlen) != 0)
		return -1;

	if (!in->text) {
		set_err(err, errlen, "text bytes pointer is NULL");
		return -1;
	}
	if (in->rodata_size > 0 && !in->rodata) {
		set_err(err, errlen, "rodata bytes pointer is NULL");
		return -1;
	}
	if (in->data_size > 0 && !in->data) {
		set_err(err, errlen, "data bytes pointer is NULL");
		return -1;
	}

	uint8_t *buf = arena_alloc(a, l.file_size);

	/* 1. DOS Header + DOS Stub */
	wr16(buf + 0x00, PE_DOS_MAGIC);
	wr16(buf + 0x02, 0x0090u); /* e_cblp */
	wr16(buf + 0x04, 0x0003u); /* e_cp */
	wr16(buf + 0x08, 0x0004u); /* e_cparhdr (64 bytes) */
	wr16(buf + 0x0c, 0xffffu); /* e_maxalloc */
	wr16(buf + 0x10, 0x00b8u); /* e_sp */
	wr16(buf + 0x18, 0x0040u); /* e_lfarlc */
	wr32(buf + 0x3c, PE_DOS_STUB_END);
	memcpy(buf + PE_DOS_HDR_SIZE, pe_dos_stub, sizeof pe_dos_stub);

	/* 2. PE\0\0 Signature + COFF File Header */
	uint8_t *pe = buf + PE_DOS_STUB_END;
	wr32(pe + 0, PE_SIGNATURE);

	uint8_t *coff = pe + 4;
	uint16_t file_chars = (uint16_t)(PE_FILE_EXECUTABLE_IMAGE | PE_FILE_LARGE_ADDRESS_AWARE);
	if (in->kind == PE_DLL)
		file_chars = (uint16_t)(file_chars | PE_FILE_DLL);
	wr16(coff + 0, PE_MACHINE_AMD64);
	wr16(coff + 2, l.nsections);
	wr32(coff + 4, in->timestamp);
	wr32(coff + 8, l.symtab_off);  /* PointerToSymbolTable: 0, or MinGW's after the sections */
	wr32(coff + 12, l.symtab_off ? in->nsyms : 0u);
	wr16(coff + 16, PE_OPT64_HDR_SIZE);
	wr16(coff + 18, file_chars);

	/* 3. Optional Header (PE32+) */
	uint8_t *opt = coff + PE_COFF_HDR_SIZE;
	uint32_t init_data_sz = l.rdata_raw_size + l.pdata_raw_size + l.data_raw_size +
				l.reloc_raw_size;
	for (uint32_t i = 0; i < in->nextra; i++)
		init_data_sz += l.extra_raw_size[i];
	uint16_t subsystem = in->subsystem ? in->subsystem : (uint16_t)PE_SUBSYSTEM_CUI;
	uint16_t dll_chars = (uint16_t)(PE_DLLCHAR_HIGH_ENTROPY_VA | PE_DLLCHAR_DYNAMIC_BASE |
					PE_DLLCHAR_NX_COMPAT | PE_DLLCHAR_TERMINAL_SERVER_AWARE);

	wr16(opt + 0, PE_OPT_MAGIC_PE32P);
	opt[2] = 1u; /* MajorLinkerVersion */
	opt[3] = 0u; /* MinorLinkerVersion */
	wr32(opt + 4, l.text_raw_size);
	wr32(opt + 8, init_data_sz);
	wr32(opt + 12, 0u); /* SizeOfUninitializedData */
	wr32(opt + 16, l.entry_rva);
	wr32(opt + 20, l.text_rva);
	wr64(opt + 24, l.image_base);
	wr32(opt + 32, PE_SECT_ALIGN);
	wr32(opt + 36, PE_FILE_ALIGN);
	wr16(opt + 40, 6u); /* MajorOperatingSystemVersion */
	wr16(opt + 42, 0u);
	wr16(opt + 44, 0u); /* MajorImageVersion */
	wr16(opt + 46, 0u);
	wr16(opt + 48, 6u); /* MajorSubsystemVersion */
	wr16(opt + 50, 0u);
	wr32(opt + 52, 0u); /* Win32VersionValue */
	wr32(opt + 56, l.size_of_image);
	wr32(opt + 60, l.size_of_headers);
	wr32(opt + 64, 0u); /* CheckSum (filled after writing all sections) */
	wr16(opt + 68, subsystem);
	wr16(opt + 70, dll_chars);
	wr64(opt + 72, in->stack_reserve ? in->stack_reserve : PE_DEFAULT_STACK_RESERVE);
	wr64(opt + 80, in->stack_commit ? in->stack_commit : PE_DEFAULT_STACK_COMMIT);
	wr64(opt + 88, PE_DEFAULT_HEAP_RESERVE);
	wr64(opt + 96, PE_DEFAULT_HEAP_COMMIT);
	wr32(opt + 104, 0u); /* LoaderFlags */
	wr32(opt + 108, PE_NUM_DIRS);

	/* Data Directories */
	uint8_t *dirs = opt + 112;
	if (l.export_dir_size > 0) {
		wr32(dirs + PE_DIR_EXPORT * 8u, l.export_dir_rva);
		wr32(dirs + PE_DIR_EXPORT * 8u + 4u, l.export_dir_size);
	}
	if (l.import_dir_size > 0) {
		wr32(dirs + PE_DIR_IMPORT * 8u, l.import_dir_rva);
		wr32(dirs + PE_DIR_IMPORT * 8u + 4u, l.import_dir_size);
	}
	if (l.has_pdata) {
		wr32(dirs + PE_DIR_EXCEPTION * 8u, l.pdata_rva);
		wr32(dirs + PE_DIR_EXCEPTION * 8u + 4u, l.pdata_vsize);
	}
	if (l.has_reloc) {
		wr32(dirs + PE_DIR_BASERELOC * 8u, l.reloc_rva);
		wr32(dirs + PE_DIR_BASERELOC * 8u + 4u, l.reloc_vsize);
	}
	if (l.iat_size > 0) {
		wr32(dirs + PE_DIR_IAT * 8u, l.iat_rva);
		wr32(dirs + PE_DIR_IAT * 8u + 4u, l.iat_size);
	}

	/* 4. Section Headers */
	uint8_t *sh = opt + PE_OPT64_HDR_SIZE;
	emit_section_header(sh, ".text", (uint32_t)in->text_size, l.text_rva,
			    l.text_raw_size, l.text_raw_off,
			    PE_SCN_CNT_CODE | PE_SCN_MEM_EXECUTE | PE_SCN_MEM_READ);
	sh += PE_SECT_HDR_SIZE;

	if (l.has_rdata) {
		emit_section_header(sh, ".rdata", l.rdata_vsize, l.rdata_rva,
				    l.rdata_raw_size, l.rdata_raw_off,
				    PE_SCN_CNT_INITIALIZED_DATA | PE_SCN_MEM_READ);
		sh += PE_SECT_HDR_SIZE;
	}
	if (l.has_pdata) {
		emit_section_header(sh, ".pdata", l.pdata_vsize, l.pdata_rva,
				    l.pdata_raw_size, l.pdata_raw_off,
				    PE_SCN_CNT_INITIALIZED_DATA | PE_SCN_MEM_READ);
		sh += PE_SECT_HDR_SIZE;
	}
	if (l.has_data) {
		emit_section_header(sh, ".data", l.data_vsize, l.data_rva,
				    l.data_raw_size, l.data_raw_off,
				    PE_SCN_CNT_INITIALIZED_DATA | PE_SCN_MEM_READ |
					    PE_SCN_MEM_WRITE);
		sh += PE_SECT_HDR_SIZE;
	}
	if (l.has_reloc) {
		emit_section_header(sh, ".reloc", l.reloc_vsize, l.reloc_rva,
				    l.reloc_raw_size, l.reloc_raw_off,
				    PE_SCN_CNT_INITIALIZED_DATA | PE_SCN_MEM_DISCARDABLE |
					    PE_SCN_MEM_READ);
		sh += PE_SECT_HDR_SIZE;
	}
	/* the extra sections, a long name as "/OFFSET" into the string table,
	 * and the symbol table (docs/windows.md §3.5) */
	uint8_t *strtab = l.symtab_off ? buf + l.symtab_off + in->nsyms * 18u : NULL;
	uint32_t strpos = 4u;
	for (uint32_t i = 0; i < in->nextra; i++) {
		const char *nm = in->extra[i].name;
		char shortnm[16];
		if (strlen(nm) > 8u) {
			snprintf(shortnm, sizeof shortnm, "/%u", strpos);
			memcpy(strtab + strpos, nm, strlen(nm) + 1u);
			strpos += (uint32_t)strlen(nm) + 1u;
			nm = shortnm;
		}
		uint32_t flags = PE_SCN_CNT_INITIALIZED_DATA | PE_SCN_MEM_READ;
		if (!strcmp(nm, ".rsrc")) {
			wr32(dirs + PE_DIR_RESOURCE * 8u, l.extra_rva[i]);
			wr32(dirs + PE_DIR_RESOURCE * 8u + 4u, in->extra[i].size);
		} else {
			flags |= PE_SCN_MEM_DISCARDABLE;
		}
		emit_section_header(sh, nm, in->extra[i].size, l.extra_rva[i], l.extra_raw_size[i],
				    l.extra_raw_off[i], flags);
		sh += PE_SECT_HDR_SIZE;
		if (in->extra[i].size)
			memcpy(buf + l.extra_raw_off[i], in->extra[i].bytes, in->extra[i].size);
	}
	for (uint32_t i = 0; l.symtab_off && i < in->nsyms; i++) {
		uint8_t *sy = buf + l.symtab_off + i * 18u;
		const struct pe_symbol *ps = &in->syms[i];
		size_t nl = strlen(ps->name);
		if (nl > 8u) {
			wr32(sy + 4, strpos);
			memcpy(strtab + strpos, ps->name, nl + 1u);
			strpos += (uint32_t)nl + 1u;
		} else {
			memcpy(sy, ps->name, nl);
		}
		/* the section holding it (1-based, in the headers' order) and its offset there */
		uint32_t secrva[5] = {l.text_rva, l.has_rdata ? l.rdata_rva : 0, l.has_pdata ? l.pdata_rva : 0,
				      l.has_data ? l.data_rva : 0, l.has_reloc ? l.reloc_rva : 0};
		uint16_t num = 0, k = 0;
		uint32_t base = 0;
		for (uint32_t j = 0; j < 5u; j++) {
			if (!secrva[j])
				continue;
			k++;
			if (ps->rva >= secrva[j]) {
				num = k;
				base = secrva[j];
			}
		}
		wr32(sy + 8, ps->rva - base);
		wr16(sy + 12, num);
		wr16(sy + 14, ps->func ? 0x20u : 0u);   /* DT_FCN << 4 */
		sy[16] = 2u;                             /* IMAGE_SYM_CLASS_EXTERNAL */
		sy[17] = 0u;
	}
	if (strtab)
		wr32(strtab, strpos);

	/* 5. Section Payloads */

	/* .text */
	memcpy(buf + l.text_raw_off, in->text, in->text_size);

	/* .rdata */
	if (l.has_rdata) {
		uint8_t *rd = buf + l.rdata_raw_off;

		/* rodata */
		if (in->rodata_size > 0)
			memcpy(rd + (l.rodata_rva - l.rdata_rva), in->rodata, in->rodata_size);

		/* Imports: IAT + Import Directory + ILT + Hint/Name + DLL names */
		if (in->nimports > 0) {
			uint32_t ndlls = 0;
			uint32_t hint_name_bytes = 0;
			for (uint32_t i = 0; i < in->nimports; i++) {
				if (is_first_dll(in->imports, i))
					ndlls++;
				if (in->imports[i].name)
					hint_name_bytes += align_up32(
						2u + (uint32_t)strlen(in->imports[i].name) + 1u, 2u);
			}

			uint32_t iat_off = l.iat_rva - l.rdata_rva;
			uint32_t desc_off = l.import_dir_rva - l.rdata_rva;
			uint32_t ilt_off = align_up32(desc_off + l.import_dir_size, 8u);
			uint32_t hn_off = align_up32(ilt_off + (in->nimports + ndlls) * 8u, 2u);
			uint32_t dll_str_off = hn_off + hint_name_bytes;

			uint32_t cur_slot = 0;
			uint32_t cur_desc = 0;
			uint32_t cur_hn = hn_off;
			uint32_t cur_dll_str = dll_str_off;

			for (uint32_t d = 0; d < in->nimports; d++) {
				if (!is_first_dll(in->imports, d))
					continue;
				const char *dll = in->imports[d].dll;
				size_t dlen = strlen(dll) + 1u;
				uint32_t dll_rva = l.rdata_rva + cur_dll_str;
				memcpy(rd + cur_dll_str, dll, dlen);
				cur_dll_str += (uint32_t)dlen;

				uint32_t dll_ilt_rva = l.rdata_rva + ilt_off + cur_slot * 8u;
				uint32_t dll_iat_rva = l.rdata_rva + iat_off + cur_slot * 8u;

				uint8_t *dp = rd + desc_off + cur_desc * PE_IMPORT_DESC_SZ;
				wr32(dp + 0, dll_ilt_rva); /* OriginalFirstThunk */
				wr32(dp + 4, 0u);          /* TimeDateStamp */
				wr32(dp + 8, 0u);          /* ForwarderChain */
				wr32(dp + 12, dll_rva);    /* Name */
				wr32(dp + 16, dll_iat_rva);/* FirstThunk */
				cur_desc++;

				for (uint32_t k = d; k < in->nimports; k++) {
					if (pe_stricmp(in->imports[k].dll, dll) != 0)
						continue;
					uint64_t thunk_val;
					if (in->imports[k].name) {
						uint32_t hn_rva = l.rdata_rva + cur_hn;
						size_t nlen = strlen(in->imports[k].name) + 1u;
						wr16(rd + cur_hn, in->imports[k].hint);
						memcpy(rd + cur_hn + 2u, in->imports[k].name, nlen);
						cur_hn += align_up32(2u + (uint32_t)nlen, 2u);
						thunk_val = (uint64_t)hn_rva;
					} else {
						thunk_val = (1ULL << 63) |
							    (uint64_t)in->imports[k].ordinal;
					}
					wr64(rd + ilt_off + cur_slot * 8u, thunk_val);
					wr64(rd + iat_off + cur_slot * 8u, thunk_val);
					cur_slot++;
				}
				/* Zero terminator for this DLL's ILT and IAT */
				cur_slot++;
			}
		}

		/* Exports */
		if (in->nexports > 0) {
			uint32_t *order = arena_alloc(a, in->nexports * sizeof *order);
			for (uint32_t i = 0; i < in->nexports; i++)
				order[i] = i;
			sort_export_indices(in->exports, order, in->nexports);

			for (uint32_t i = 0; i < in->nexports; i++) {
				const struct pe_export *ex = &in->exports[order[i]];
				if (ex->rva == 0 || ex->rva >= l.size_of_image) {
					set_err(err, errlen, "export '%s' has invalid RVA 0x%x",
						ex->name, ex->rva);
					return -1;
				}
				if (i > 0 && strcmp(in->exports[order[i - 1u]].name, ex->name) == 0) {
					set_err(err, errlen, "duplicate export name '%s'", ex->name);
					return -1;
				}
			}

			const char *dll_name = (in->dll_name && in->dll_name[0]) ? in->dll_name : "out.dll";
			uint32_t base_off = l.export_dir_rva - l.rdata_rva;
			uint32_t eat_off = base_off + PE_EXPORT_DIR_SZ;
			uint32_t names_off = eat_off + in->nexports * 4u;
			uint32_t ords_off = names_off + in->nexports * 4u;
			uint32_t str_off = ords_off + in->nexports * 2u;

			uint32_t dll_rva = l.rdata_rva + str_off;
			size_t dlen = strlen(dll_name) + 1u;
			memcpy(rd + str_off, dll_name, dlen);
			str_off += (uint32_t)dlen;

			uint8_t *ed = rd + base_off;
			wr32(ed + 0, 0u);                          /* Characteristics */
			wr32(ed + 4, in->timestamp);               /* TimeDateStamp */
			wr16(ed + 8, 0u);                          /* MajorVersion */
			wr16(ed + 10, 0u);                         /* MinorVersion */
			wr32(ed + 12, dll_rva);                    /* Name */
			wr32(ed + 16, 1u);                         /* Base (ordinal base = 1) */
			wr32(ed + 20, in->nexports);               /* NumberOfFunctions */
			wr32(ed + 24, in->nexports);               /* NumberOfNames */
			wr32(ed + 28, l.rdata_rva + eat_off);      /* AddressOfFunctions */
			wr32(ed + 32, l.rdata_rva + names_off);    /* AddressOfNames */
			wr32(ed + 36, l.rdata_rva + ords_off);     /* AddressOfNameOrdinals */

			for (uint32_t i = 0; i < in->nexports; i++) {
				const struct pe_export *ex = &in->exports[order[i]];
				size_t nlen = strlen(ex->name) + 1u;
				uint32_t name_rva = l.rdata_rva + str_off;
				memcpy(rd + str_off, ex->name, nlen);
				str_off += (uint32_t)nlen;

				wr32(rd + eat_off + i * 4u, ex->rva);
				wr32(rd + names_off + i * 4u, name_rva);
				wr16(rd + ords_off + i * 2u, (uint16_t)i);
			}
		}

		/* .xdata UNWIND_INFO + .pdata RUNTIME_FUNCTION (sorted by BeginAddress) */
		if (in->nfuncs > 0) {
			uint32_t *order = arena_alloc(a, in->nfuncs * sizeof *order);
			for (uint32_t i = 0; i < in->nfuncs; i++)
				order[i] = i;
			sort_func_indices(in->funcs, order, in->nfuncs);

			uint32_t text_end = l.text_rva + (uint32_t)in->text_size;
			uint32_t x_off = l.xdata_rva - l.rdata_rva;
			uint8_t *pd = buf + l.pdata_raw_off;

			for (uint32_t i = 0; i < in->nfuncs; i++) {
				const struct pe_func_unwind *fn = &in->funcs[order[i]];
				if (fn->begin_rva < l.text_rva || fn->end_rva <= fn->begin_rva ||
				    fn->end_rva > text_end) {
					set_err(err, errlen,
						"function %u range [0x%x, 0x%x) outside .text [0x%x, 0x%x)",
						order[i], fn->begin_rva, fn->end_rva,
						l.text_rva, text_end);
					return -1;
				}
				if (i > 0 &&
				    in->funcs[order[i - 1u]].end_rva > fn->begin_rva) {
					set_err(err, errlen,
						"overlapping .pdata functions [0x%x, 0x%x) and [0x%x, 0x%x)",
						in->funcs[order[i - 1u]].begin_rva,
						in->funcs[order[i - 1u]].end_rva,
						fn->begin_rva, fn->end_rva);
					return -1;
				}
				uint32_t unwind_rva = l.rdata_rva + x_off;
				uint32_t sz = emit_unwind_info(rd + x_off, fn);
				x_off += sz;

				wr32(pd + i * PE_RUNTIME_FN_SZ + 0, fn->begin_rva);
				wr32(pd + i * PE_RUNTIME_FN_SZ + 4, fn->end_rva);
				wr32(pd + i * PE_RUNTIME_FN_SZ + 8, unwind_rva);
			}
		}
	}

	/* .data */
	if (l.has_data && in->data_size > 0)
		memcpy(buf + l.data_raw_off, in->data, in->data_size);

	/* .reloc */
	if (l.has_reloc) {
		uint32_t *sorted = arena_alloc(a, in->nrelocs * sizeof *sorted);
		memcpy(sorted, in->relocs, in->nrelocs * sizeof *sorted);
		sort_u32_asc(sorted, in->nrelocs);

		for (uint32_t i = 0; i < in->nrelocs; i++) {
			if (sorted[i] < PE_SECT_ALIGN || sorted[i] + 8u > l.size_of_image) {
				set_err(err, errlen, "reloc RVA 0x%x out of image bounds", sorted[i]);
				return -1;
			}
			if (i > 0 && sorted[i] == sorted[i - 1u]) {
				set_err(err, errlen, "duplicate reloc RVA 0x%x", sorted[i]);
				return -1;
			}
		}

		uint8_t *rp = buf + l.reloc_raw_off;
		uint32_t i = 0;
		while (i < in->nrelocs) {
			uint32_t page = sorted[i] & ~0xfffu;
			uint32_t j = i;
			while (j < in->nrelocs && (sorted[j] & ~0xfffu) == page)
				j++;
			uint32_t cnt = j - i;
			uint32_t padded = align_up32(cnt, 2u);
			uint32_t blk_sz = 8u + padded * 2u;

			wr32(rp + 0, page);
			wr32(rp + 4, blk_sz);
			for (uint32_t k = 0; k < cnt; k++) {
				uint16_t entry = (uint16_t)((PE_REL_BASED_DIR64 << 12) |
							    (sorted[i + k] & 0xfffu));
				wr16(rp + 8u + k * 2u, entry);
			}
			if (padded > cnt)
				wr16(rp + 8u + cnt * 2u, (uint16_t)(PE_REL_BASED_ABSOLUTE << 12));
			rp += blk_sz;
			i = j;
		}
	}

	/* 6. Compute and patch PE image checksum */
	uint32_t csum = pe_checksum(buf, l.file_size);
	wr32(opt + 64, csum);

	out->bytes = buf;
	out->size = l.file_size;
	if (layout_out)
		*layout_out = l;
	return 0;
}

int pe_write_fp(const struct pe_buf *buf, FILE *fp)
{
	if (!buf || !fp)
		return -1;
	if (buf->size == 0)
		return 0;
	return fwrite(buf->bytes, 1, buf->size, fp) == buf->size ? 0 : -1;
}

/* ---- Parser, Validator & dumpbin-style Dumper ------------------------------ */

struct pe_sect_view {
	char name[33];
	uint32_t vsize;
	uint32_t vaddr;
	uint32_t raw_size;
	uint32_t raw_off;
	uint32_t chars;
};

static int rva_to_off(const struct pe_sect_view *sects, uint32_t nsects, size_t file_len,
		      uint32_t rva, uint32_t req_len, size_t *off_out, uint32_t *sect_idx_out)
{
	if (rva == 0)
		return -1;
	for (uint32_t i = 0; i < nsects; i++) {
		uint32_t span = sects[i].vsize > sects[i].raw_size ? sects[i].vsize
								   : sects[i].raw_size;
		if (rva < sects[i].vaddr || rva - sects[i].vaddr >= span)
			continue;
		uint32_t delta = rva - sects[i].vaddr;
		if (sects[i].raw_size == 0 || delta >= sects[i].raw_size)
			return -1;
		if (req_len > sects[i].raw_size - delta)
			return -1;
		size_t off = (size_t)sects[i].raw_off + (size_t)delta;
		if (off + req_len > file_len)
			return -1;
		if (off_out)
			*off_out = off;
		if (sect_idx_out)
			*sect_idx_out = i;
		return 0;
	}
	return -1;
}

/* Validates a NUL-terminated string at rva within its section's raw data. */
static int rva_cstr(const uint8_t *buf, size_t len, const struct pe_sect_view *sects,
		    uint32_t nsects, uint32_t rva, const char **str_out)
{
	size_t off = 0;
	uint32_t sidx = 0;
	if (rva_to_off(sects, nsects, len, rva, 1u, &off, &sidx) != 0)
		return -1;
	size_t max_end = (size_t)sects[sidx].raw_off + (size_t)sects[sidx].raw_size;
	if (max_end > len)
		max_end = len;
	for (size_t p = off; p < max_end; p++) {
		if (buf[p] == 0) {
			if (str_out)
				*str_out = (const char *)(buf + off);
			return 0;
		}
	}
	return -1;
}

static const char *reg_name(uint8_t r)
{
	static const char *const names[16] = {
		"RAX", "RCX", "RDX", "RBX", "RSP", "RBP", "RSI", "RDI",
		"R8",  "R9",  "R10", "R11", "R12", "R13", "R14", "R15",
	};
	return r < 16u ? names[r] : "?";
}

static int parse_and_dump(const uint8_t *buf, size_t len, struct pe_parsed *out, FILE *fp,
			  char *err, size_t errlen)
{
	if (!buf || len < PE_DOS_HDR_SIZE) {
		set_err(err, errlen, "buffer too small for DOS header (%zu bytes)", len);
		return -1;
	}
	if (rd16(buf) != PE_DOS_MAGIC) {
		set_err(err, errlen, "bad DOS magic 0x%04x (expected 0x5a4d)", rd16(buf));
		return -1;
	}
	uint32_t pe_off = rd32(buf + 0x3c);
	if (pe_off < PE_DOS_HDR_SIZE || (pe_off & 3u) != 0 || (size_t)pe_off + 24u > len) {
		set_err(err, errlen, "invalid e_lfanew 0x%x for file length %zu", pe_off, len);
		return -1;
	}
	if (rd32(buf + pe_off) != PE_SIGNATURE) {
		set_err(err, errlen, "bad PE signature 0x%08x", rd32(buf + pe_off));
		return -1;
	}

	const uint8_t *coff = buf + pe_off + 4u;
	uint16_t machine = rd16(coff + 0);
	uint16_t nsects = rd16(coff + 2);
	uint32_t timestamp = rd32(coff + 4);
	uint16_t opt_sz = rd16(coff + 16);
	uint16_t file_chars = rd16(coff + 18);
	uint32_t symtab_off = rd32(coff + 8), nsyms = rd32(coff + 12);
	/* the COFF symbol table and the string table after it (MinGW's, and
	 * --debug's, docs/windows.md §3.5): long section names are "/N" */
	const uint8_t *strtab = NULL;
	uint32_t strtab_size = 0;
	if (symtab_off) {
		uint64_t st = (uint64_t)symtab_off + (uint64_t)nsyms * 18u;
		if (nsyms > 0x100000u || st + 4u > len || rd32(buf + st) < 4u || st + rd32(buf + st) > len) {
			set_err(err, errlen, "symbol table at 0x%x (%u symbols) or its string table exceeds "
				"the file", symtab_off, nsyms);
			return -1;
		}
		strtab = buf + st;
		strtab_size = rd32(strtab);
	} else if (nsyms) {
		set_err(err, errlen, "%u symbols but no PointerToSymbolTable", nsyms);
		return -1;
	}

	if (machine != PE_MACHINE_AMD64) {
		set_err(err, errlen, "unsupported COFF machine 0x%04x (expected 0x8664)", machine);
		return -1;
	}
	if (nsects == 0 || nsects > 96u) {
		set_err(err, errlen, "invalid section count %u", nsects);
		return -1;
	}
	if (opt_sz < 112u) {
		set_err(err, errlen, "SizeOfOptionalHeader %u too small for PE32+", opt_sz);
		return -1;
	}
	size_t sh_off = (size_t)pe_off + 24u + (size_t)opt_sz;
	size_t hdrs_end = sh_off + (size_t)nsects * PE_SECT_HDR_SIZE;
	if (hdrs_end > len) {
		set_err(err, errlen, "headers end %zu exceeds file size %zu", hdrs_end, len);
		return -1;
	}

	const uint8_t *opt = coff + PE_COFF_HDR_SIZE;
	uint16_t magic = rd16(opt + 0);
	if (magic != PE_OPT_MAGIC_PE32P) {
		set_err(err, errlen, "bad Optional Header magic 0x%04x (expected 0x020b)", magic);
		return -1;
	}
	uint32_t entry_rva = rd32(opt + 16);
	uint32_t base_of_code = rd32(opt + 20);
	uint64_t image_base = rd64(opt + 24);
	uint32_t sect_align = rd32(opt + 32);
	uint32_t file_align = rd32(opt + 36);
	uint32_t size_of_image = rd32(opt + 56);
	uint32_t size_of_headers = rd32(opt + 60);
	uint32_t checksum = rd32(opt + 64);
	uint16_t subsystem = rd16(opt + 68);
	uint16_t dll_chars = rd16(opt + 70);
	uint32_t num_dirs = rd32(opt + 108);

	if (!is_pow2_u32(file_align) || file_align < 512u || file_align > 65536u) {
		set_err(err, errlen, "invalid FileAlignment %u", file_align);
		return -1;
	}
	if (!is_pow2_u32(sect_align) || sect_align < file_align) {
		set_err(err, errlen, "invalid SectionAlignment %u (FileAlignment %u)",
			sect_align, file_align);
		return -1;
	}
	if ((image_base & 0xffffULL) != 0) {
		set_err(err, errlen, "ImageBase 0x%" PRIx64 " not 64 KB aligned", image_base);
		return -1;
	}
	if (size_of_headers < hdrs_end || size_of_headers > len ||
	    (size_of_headers % file_align) != 0) {
		set_err(err, errlen, "invalid SizeOfHeaders 0x%x (min %zu, file_align 0x%x)",
			size_of_headers, hdrs_end, file_align);
		return -1;
	}
	if ((size_of_image % sect_align) != 0 ||
	    size_of_image < align_up32(size_of_headers, sect_align)) {
		set_err(err, errlen, "invalid SizeOfImage 0x%x", size_of_image);
		return -1;
	}
	if (num_dirs > PE_NUM_DIRS || 112u + (size_t)num_dirs * 8u > (size_t)opt_sz) {
		set_err(err, errlen, "invalid NumberOfRvaAndSizes %u (opt_sz %u)",
			num_dirs, opt_sz);
		return -1;
	}
	if (checksum != 0) {
		uint32_t expect_csum = pe_checksum(buf, len);
		if (checksum != expect_csum) {
			set_err(err, errlen, "PE checksum mismatch: header 0x%08x != computed 0x%08x",
				checksum, expect_csum);
			return -1;
		}
	}

	uint32_t dir_rva[PE_NUM_DIRS];
	uint32_t dir_sz[PE_NUM_DIRS];
	memset(dir_rva, 0, sizeof dir_rva);
	memset(dir_sz, 0, sizeof dir_sz);
	for (uint32_t i = 0; i < num_dirs; i++) {
		dir_rva[i] = rd32(opt + 112u + i * 8u);
		dir_sz[i] = rd32(opt + 112u + i * 8u + 4u);
	}

	/* Parse and validate section headers. */
	struct pe_sect_view sects[96];
	uint32_t prev_rva_end = align_up32(size_of_headers, sect_align);
	uint32_t prev_raw_end = size_of_headers;

	for (uint32_t i = 0; i < nsects; i++) {
		const uint8_t *sp = buf + sh_off + (size_t)i * PE_SECT_HDR_SIZE;
		memset(sects[i].name, 0, sizeof sects[i].name);
		memcpy(sects[i].name, sp, 8u);
		if (sects[i].name[0] == '/') {   /* a long name in the string table */
			char *end = NULL;
			unsigned long so = strtoul(sects[i].name + 1, &end, 10);
			size_t k = 0;
			if (!strtab || !end || *end || so < 4u || so >= strtab_size) {
				set_err(err, errlen, "section %u's name %s is not in the string table", i,
					sects[i].name);
				return -1;
			}
			while (k + 1u < sizeof sects[i].name && so + k < strtab_size && strtab[so + k])
				k++;
			memcpy(sects[i].name, strtab + so, k);
			sects[i].name[k] = '\0';
		}
		sects[i].vsize = rd32(sp + 8);
		sects[i].vaddr = rd32(sp + 12);
		sects[i].raw_size = rd32(sp + 16);
		sects[i].raw_off = rd32(sp + 20);
		sects[i].chars = rd32(sp + 36);

		if ((sects[i].vaddr % sect_align) != 0) {
			set_err(err, errlen, "section %s VirtualAddress 0x%x not aligned to 0x%x",
				sects[i].name, sects[i].vaddr, sect_align);
			return -1;
		}
		if (sects[i].vaddr < prev_rva_end) {
			set_err(err, errlen, "section %s VirtualAddress 0x%x overlaps prior 0x%x",
				sects[i].name, sects[i].vaddr, prev_rva_end);
			return -1;
		}
		uint32_t vspan = sects[i].vsize > sects[i].raw_size ? sects[i].vsize
								    : sects[i].raw_size;
		uint32_t aligned_vspan = vspan ? align_up32(vspan, sect_align) : sect_align;
		if (sects[i].vaddr + aligned_vspan < sects[i].vaddr ||
		    sects[i].vaddr + aligned_vspan > size_of_image) {
			set_err(err, errlen, "section %s extends past SizeOfImage 0x%x",
				sects[i].name, size_of_image);
			return -1;
		}
		prev_rva_end = sects[i].vaddr + aligned_vspan;

		if (sects[i].raw_size > 0) {
			if ((sects[i].raw_size % file_align) != 0 ||
			    (sects[i].raw_off % file_align) != 0) {
				set_err(err, errlen, "section %s raw offset/size not FileAligned",
					sects[i].name);
				return -1;
			}
			if (sects[i].raw_off < prev_raw_end) {
				set_err(err, errlen,
					"section %s raw_off 0x%x overlaps prior raw_end 0x%x",
					sects[i].name, sects[i].raw_off, prev_raw_end);
				return -1;
			}
			if ((size_t)sects[i].raw_off + (size_t)sects[i].raw_size > len) {
				set_err(err, errlen,
					"section %s raw data [0x%x, 0x%x) exceeds file length %zu",
					sects[i].name, sects[i].raw_off,
					sects[i].raw_off + sects[i].raw_size, len);
				return -1;
			}
			prev_raw_end = sects[i].raw_off + sects[i].raw_size;
		} else if (sects[i].raw_off != 0) {
			set_err(err, errlen, "section %s has raw_size=0 but raw_off=0x%x",
				sects[i].name, sects[i].raw_off);
			return -1;
		}
	}

	if (entry_rva != 0) {
		uint32_t esect = 0;
		if (rva_to_off(sects, nsects, len, entry_rva, 1u, NULL, &esect) != 0) {
			set_err(err, errlen, "AddressOfEntryPoint 0x%x not in any mapped section",
				entry_rva);
			return -1;
		}
		if ((sects[esect].chars & PE_SCN_MEM_EXECUTE) == 0) {
			set_err(err, errlen, "AddressOfEntryPoint 0x%x not in executable section",
				entry_rva);
			return -1;
		}
	}

	/* Print dumpbin-style headers if fp != NULL */
	if (fp) {
		fprintf(fp, "PE32+ IMAGE DUMP (%zu bytes)\n\n", len);
		fprintf(fp, "FILE HEADER VALUES\n");
		fprintf(fp, "            %04X machine (x64)\n", machine);
		fprintf(fp, "            %4u number of sections\n", nsects);
		fprintf(fp, "        %08X time date stamp\n", timestamp);
		fprintf(fp, "            %04X size of optional header\n", opt_sz);
		fprintf(fp, "            %04X characteristics%s\n", file_chars,
			(file_chars & PE_FILE_DLL) ? " (DLL)" : " (EXE)");

		fprintf(fp, "\nOPTIONAL HEADER VALUES\n");
		fprintf(fp, "             %03X magic # (PE32+)\n", magic);
		fprintf(fp, "        %08X entry point\n", entry_rva);
		fprintf(fp, "        %08X base of code\n", base_of_code);
		fprintf(fp, "%016" PRIX64 " image base\n", image_base);
		fprintf(fp, "        %08X section alignment\n", sect_align);
		fprintf(fp, "        %08X file alignment\n", file_align);
		fprintf(fp, "        %08X size of image\n", size_of_image);
		fprintf(fp, "        %08X size of headers\n", size_of_headers);
		fprintf(fp, "        %08X checksum\n", checksum);
		fprintf(fp, "            %04X subsystem (%s)\n", subsystem,
			subsystem == PE_SUBSYSTEM_CUI ? "Windows CUI"
						      : (subsystem == PE_SUBSYSTEM_GUI ? "Windows GUI" : "Other"));
		fprintf(fp, "            %04X DLL characteristics\n", dll_chars);

		if (symtab_off)
			fprintf(fp, "        %08X file pointer to symbol table\n"
				"        %8u number of symbols\n"
				"        %8u bytes of string table\n", symtab_off, nsyms, strtab_size);
		for (uint32_t i = 0; i < nsects; i++) {
			fprintf(fp, "\nSECTION HEADER #%u\n", i + 1u);
			fprintf(fp, "%8s name\n", sects[i].name);
			fprintf(fp, "%8X virtual size\n", sects[i].vsize);
			fprintf(fp, "%8X virtual address\n", sects[i].vaddr);
			fprintf(fp, "%8X size of raw data\n", sects[i].raw_size);
			fprintf(fp, "%8X file pointer to raw data\n", sects[i].raw_off);
			fprintf(fp, "%8X flags\n", sects[i].chars);
		}
	}

	/* Validate (and optionally dump) IAT Directory */
	if (dir_rva[PE_DIR_IAT] != 0) {
		if (dir_sz[PE_DIR_IAT] == 0 || (dir_sz[PE_DIR_IAT] & 7u) != 0 ||
		    rva_to_off(sects, nsects, len, dir_rva[PE_DIR_IAT], dir_sz[PE_DIR_IAT],
			       NULL, NULL) != 0) {
			set_err(err, errlen, "invalid IAT directory RVA=0x%x size=0x%x",
				dir_rva[PE_DIR_IAT], dir_sz[PE_DIR_IAT]);
			return -1;
		}
	}

	/* Validate (and optionally dump) Import Directory */
	uint32_t nimport_dlls = 0;
	uint32_t nimports = 0;
	if (dir_rva[PE_DIR_IMPORT] != 0) {
		size_t imp_off = 0;
		if (dir_sz[PE_DIR_IMPORT] < PE_IMPORT_DESC_SZ ||
		    rva_to_off(sects, nsects, len, dir_rva[PE_DIR_IMPORT], dir_sz[PE_DIR_IMPORT],
			       &imp_off, NULL) != 0) {
			set_err(err, errlen, "invalid Import Directory RVA=0x%x size=0x%x",
				dir_rva[PE_DIR_IMPORT], dir_sz[PE_DIR_IMPORT]);
			return -1;
		}
		if (fp)
			fprintf(fp, "\nSection contains the following imports:\n\n");

		uint32_t max_descs = dir_sz[PE_DIR_IMPORT] / PE_IMPORT_DESC_SZ;
		int found_null = 0;
		for (uint32_t d = 0; d < max_descs; d++) {
			const uint8_t *dp = buf + imp_off + (size_t)d * PE_IMPORT_DESC_SZ;
			uint32_t orig_ft = rd32(dp + 0);
			uint32_t name_rva = rd32(dp + 12);
			uint32_t first_thunk = rd32(dp + 16);
			if (orig_ft == 0 && name_rva == 0 && first_thunk == 0) {
				found_null = 1;
				break;
			}
			const char *dll = NULL;
			if (rva_cstr(buf, len, sects, nsects, name_rva, &dll) != 0 || !dll[0]) {
				set_err(err, errlen, "import descriptor %u has invalid DLL name RVA 0x%x",
					d, name_rva);
				return -1;
			}
			if (first_thunk == 0) {
				set_err(err, errlen, "import DLL '%s' has NULL FirstThunk", dll);
				return -1;
			}
			if (fp) {
				fprintf(fp, "  %s\n", dll);
				fprintf(fp, "    %08X Import Address Table\n", first_thunk);
				fprintf(fp, "    %08X Import Name Table\n", orig_ft);
			}
			nimport_dlls++;

			uint32_t lookup_rva = orig_ft ? orig_ft : first_thunk;
			uint32_t slot = 0;
			for (;;) {
				size_t loff = 0, ioff = 0;
				if (rva_to_off(sects, nsects, len, lookup_rva + slot * 8u, 8u,
					       &loff, NULL) != 0) {
					set_err(err, errlen, "unterminated ILT for '%s'", dll);
					return -1;
				}
				if (rva_to_off(sects, nsects, len, first_thunk + slot * 8u, 8u,
					       &ioff, NULL) != 0) {
					set_err(err, errlen, "unterminated IAT for '%s'", dll);
					return -1;
				}
				uint64_t lval = rd64(buf + loff);
				uint64_t ival = rd64(buf + ioff);
				if (lval == 0) {
					if (orig_ft && ival != 0) {
						set_err(err, errlen,
							"ILT/IAT length mismatch for '%s'", dll);
						return -1;
					}
					break;
				}
				if (orig_ft && ival == 0) {
					set_err(err, errlen, "IAT shorter than ILT for '%s'", dll);
					return -1;
				}
				if (lval & (1ULL << 63)) {
					uint16_t ord = (uint16_t)(lval & 0xffffu);
					if (fp)
						fprintf(fp, "      [%08X] Ordinal %u\n",
							first_thunk + slot * 8u, ord);
				} else {
					if (lval > 0xffffffffULL) {
						set_err(err, errlen, "invalid thunk RVA in '%s'", dll);
						return -1;
					}
					uint32_t hn_rva = (uint32_t)lval;
					size_t hnoff = 0;
					if (rva_to_off(sects, nsects, len, hn_rva, 3u, &hnoff, NULL) != 0) {
						set_err(err, errlen,
							"invalid Hint/Name RVA 0x%x in '%s'", hn_rva, dll);
						return -1;
					}
					uint16_t hint = rd16(buf + hnoff);
					const char *sym = NULL;
					if (rva_cstr(buf, len, sects, nsects, hn_rva + 2u, &sym) != 0 ||
					    !sym[0]) {
						set_err(err, errlen,
							"unterminated import symbol name at RVA 0x%x",
							hn_rva);
						return -1;
					}
					if (fp)
						fprintf(fp, "      [%08X] %4X %s\n",
							first_thunk + slot * 8u, hint, sym);
				}
				slot++;
				nimports++;
			}
		}
		if (!found_null) {
			set_err(err, errlen, "Import Directory missing null terminator descriptor");
			return -1;
		}
	}

	/* Validate (and optionally dump) Export Directory */
	uint32_t nexports = 0;
	if (dir_rva[PE_DIR_EXPORT] != 0) {
		size_t exp_off = 0;
		if (dir_sz[PE_DIR_EXPORT] < PE_EXPORT_DIR_SZ ||
		    rva_to_off(sects, nsects, len, dir_rva[PE_DIR_EXPORT], dir_sz[PE_DIR_EXPORT],
			       &exp_off, NULL) != 0) {
			set_err(err, errlen, "invalid Export Directory RVA=0x%x size=0x%x",
				dir_rva[PE_DIR_EXPORT], dir_sz[PE_DIR_EXPORT]);
			return -1;
		}
		const uint8_t *ed = buf + exp_off;
		uint32_t dll_name_rva = rd32(ed + 12);
		uint32_t ord_base = rd32(ed + 16);
		uint32_t num_fns = rd32(ed + 20);
		uint32_t num_names = rd32(ed + 24);
		uint32_t eat_rva = rd32(ed + 28);
		uint32_t names_rva = rd32(ed + 32);
		uint32_t ords_rva = rd32(ed + 36);

		const char *dll_name = NULL;
		if (rva_cstr(buf, len, sects, nsects, dll_name_rva, &dll_name) != 0 || !dll_name[0]) {
			set_err(err, errlen, "invalid Export Directory DLL name RVA 0x%x", dll_name_rva);
			return -1;
		}
		size_t eat_off = 0, names_off = 0, ords_off = 0;
		if (num_fns > 0 &&
		    rva_to_off(sects, nsects, len, eat_rva, num_fns * 4u, &eat_off, NULL) != 0) {
			set_err(err, errlen, "invalid Export Address Table RVA 0x%x", eat_rva);
			return -1;
		}
		if (num_names > 0) {
			if (rva_to_off(sects, nsects, len, names_rva, num_names * 4u, &names_off, NULL) != 0 ||
			    rva_to_off(sects, nsects, len, ords_rva, num_names * 2u, &ords_off, NULL) != 0) {
				set_err(err, errlen, "invalid Export Name/Ordinal table RVAs");
				return -1;
			}
		}
		if (fp) {
			fprintf(fp, "\nSection contains the following exports for %s\n", dll_name);
			fprintf(fp, "    %8u ordinal base\n", ord_base);
			fprintf(fp, "    %8u number of functions\n", num_fns);
			fprintf(fp, "    %8u number of names\n\n", num_names);
			fprintf(fp, "    ordinal hint RVA      name\n");
		}
		const char *prev_name = NULL;
		for (uint32_t i = 0; i < num_names; i++) {
			uint32_t nrva = rd32(buf + names_off + (size_t)i * 4u);
			uint16_t ord_idx = rd16(buf + ords_off + (size_t)i * 2u);
			const char *ename = NULL;
			if (rva_cstr(buf, len, sects, nsects, nrva, &ename) != 0 || !ename[0]) {
				set_err(err, errlen, "invalid export name %u at RVA 0x%x", i, nrva);
				return -1;
			}
			if (prev_name && strcmp(prev_name, ename) >= 0) {
				set_err(err, errlen,
					"export names not strictly sorted: '%s' >= '%s'",
					prev_name, ename);
				return -1;
			}
			prev_name = ename;
			if (ord_idx >= num_fns) {
				set_err(err, errlen, "export '%s' ordinal index %u >= %u",
					ename, ord_idx, num_fns);
				return -1;
			}
			uint32_t fn_rva = rd32(buf + eat_off + (size_t)ord_idx * 4u);
			if (fn_rva == 0 || fn_rva >= size_of_image) {
				set_err(err, errlen, "export '%s' has invalid RVA 0x%x", ename, fn_rva);
				return -1;
			}
			if (fp)
				fprintf(fp, "    %7u %4X %08X %s\n",
					ord_base + ord_idx, i, fn_rva, ename);
		}
		nexports = num_names;
	}

	/* Validate (and optionally dump) Exception Directory (.pdata / .xdata) */
	uint32_t nfuncs = 0;
	if (dir_rva[PE_DIR_EXCEPTION] != 0) {
		size_t pd_off = 0;
		if (dir_sz[PE_DIR_EXCEPTION] == 0 || (dir_sz[PE_DIR_EXCEPTION] % PE_RUNTIME_FN_SZ) != 0 ||
		    rva_to_off(sects, nsects, len, dir_rva[PE_DIR_EXCEPTION],
			       dir_sz[PE_DIR_EXCEPTION], &pd_off, NULL) != 0) {
			set_err(err, errlen, "invalid Exception Directory (.pdata) RVA=0x%x size=0x%x",
				dir_rva[PE_DIR_EXCEPTION], dir_sz[PE_DIR_EXCEPTION]);
			return -1;
		}
		nfuncs = dir_sz[PE_DIR_EXCEPTION] / PE_RUNTIME_FN_SZ;
		if (fp)
			fprintf(fp, "\nFunction Table (.pdata / .xdata) (%u entries):\n", nfuncs);

		uint32_t prev_end = 0;
		for (uint32_t i = 0; i < nfuncs; i++) {
			const uint8_t *rf = buf + pd_off + (size_t)i * PE_RUNTIME_FN_SZ;
			uint32_t begin_rva = rd32(rf + 0);
			uint32_t end_rva = rd32(rf + 4);
			uint32_t unwind_rva = rd32(rf + 8);
			if (begin_rva >= end_rva) {
				set_err(err, errlen,
					".pdata[%u] BeginAddress 0x%x >= EndAddress 0x%x",
					i, begin_rva, end_rva);
				return -1;
			}
			if (i > 0 && begin_rva < prev_end) {
				set_err(err, errlen,
					".pdata not sorted / overlaps at [%u]: 0x%x < prev end 0x%x",
					i, begin_rva, prev_end);
				return -1;
			}
			prev_end = end_rva;

			uint32_t csect = 0;
			if (rva_to_off(sects, nsects, len, begin_rva, 1u, NULL, &csect) != 0 ||
			    (sects[csect].chars & PE_SCN_MEM_EXECUTE) == 0 ||
			    rva_to_off(sects, nsects, len, end_rva - 1u, 1u, NULL, NULL) != 0) {
				set_err(err, errlen,
					".pdata[%u] range [0x%x, 0x%x) outside executable section",
					i, begin_rva, end_rva);
				return -1;
			}

			if ((unwind_rva & 3u) != 0) {
				set_err(err, errlen, ".pdata[%u] UnwindInfoAddress 0x%x not 4-byte aligned",
					i, unwind_rva);
				return -1;
			}
			size_t uoff = 0;
			if (rva_to_off(sects, nsects, len, unwind_rva, 4u, &uoff, NULL) != 0) {
				set_err(err, errlen, ".pdata[%u] invalid UnwindInfoAddress 0x%x",
					i, unwind_rva);
				return -1;
			}
			uint8_t ver_flags = buf[uoff + 0];
			uint8_t ver = (uint8_t)(ver_flags & 0x7u);
			uint8_t flags = (uint8_t)(ver_flags >> 3);
			uint8_t prolog = buf[uoff + 1];
			uint8_t count = buf[uoff + 2];
			uint8_t frame_byte = buf[uoff + 3];
			uint8_t frame_reg = (uint8_t)(frame_byte & 0xfu);
			uint8_t frame_off = (uint8_t)(frame_byte >> 4);

			if (ver != 1u && ver != 2u) {
				set_err(err, errlen, ".pdata[%u] invalid UNWIND_INFO version %u",
					i, ver);
				return -1;
			}
			uint32_t total_uinfo = 4u + align_up32(count, 2u) * 2u;
			if (rva_to_off(sects, nsects, len, unwind_rva, total_uinfo, NULL, NULL) != 0) {
				set_err(err, errlen, ".pdata[%u] UNWIND_INFO truncated at RVA 0x%x",
					i, unwind_rva);
				return -1;
			}
			if (fp) {
				fprintf(fp, "  %08X %08X %08X  ver=%u flags=%u prolog=0x%02X codes=%u",
					begin_rva, end_rva, unwind_rva, ver, flags, prolog, count);
				if (frame_reg != 0)
					fprintf(fp, " frame=%s+0x%X", reg_name(frame_reg),
						(unsigned)frame_off * 16u);
				fprintf(fp, "\n");
			}

			/* Walk and validate UNWIND_CODE entries */
			const uint8_t *cp = buf + uoff + 4u;
			uint32_t slot = 0;
			uint8_t prev_off = 0xffu;
			while (slot < count) {
				uint8_t coff_b = cp[slot * 2u];
				uint8_t op_byte = cp[slot * 2u + 1u];
				uint8_t uwop = (uint8_t)(op_byte & 0xfu);
				uint8_t info = (uint8_t)(op_byte >> 4);

				if (coff_b > prolog) {
					set_err(err, errlen,
						".pdata[%u] unwind code_offset 0x%x > prolog 0x%x",
						i, coff_b, prolog);
					return -1;
				}
				if (slot > 0 && coff_b > prev_off) {
					set_err(err, errlen,
						".pdata[%u] unwind codes not in descending offset order",
						i);
					return -1;
				}
				prev_off = coff_b;

				switch (uwop) {
				case PE_UWOP_PUSH_NONVOL:
					if (fp)
						fprintf(fp, "    +0x%02X: PUSH_NONVOL %s\n",
							coff_b, reg_name(info));
					slot += 1u;
					break;
				case PE_UWOP_ALLOC_SMALL:
					if (fp)
						fprintf(fp, "    +0x%02X: ALLOC_SMALL 0x%X\n",
							coff_b, ((unsigned)info + 1u) * 8u);
					slot += 1u;
					break;
				case PE_UWOP_ALLOC_LARGE:
					if (info == 0) {
						if (slot + 2u > count) {
							set_err(err, errlen,
								".pdata[%u] truncated ALLOC_LARGE(0)", i);
							return -1;
						}
						uint32_t sz = (uint32_t)rd16(cp + (slot + 1u) * 2u) * 8u;
						if (fp)
							fprintf(fp, "    +0x%02X: ALLOC_LARGE 0x%X\n",
								coff_b, sz);
						slot += 2u;
					} else if (info == 1u) {
						if (slot + 3u > count) {
							set_err(err, errlen,
								".pdata[%u] truncated ALLOC_LARGE(1)", i);
							return -1;
						}
						uint32_t sz = rd32(cp + (slot + 1u) * 2u);
						if (fp)
							fprintf(fp, "    +0x%02X: ALLOC_LARGE 0x%X\n",
								coff_b, sz);
						slot += 3u;
					} else {
						set_err(err, errlen,
							".pdata[%u] invalid ALLOC_LARGE info %u", i, info);
						return -1;
					}
					break;
				case PE_UWOP_SET_FPREG:
					if (frame_reg == 0) {
						set_err(err, errlen,
							".pdata[%u] SET_FPREG with FrameRegister=0", i);
						return -1;
					}
					if (fp)
						fprintf(fp, "    +0x%02X: SET_FPREG %s=RSP+0x%X\n",
							coff_b, reg_name(frame_reg),
							(unsigned)frame_off * 16u);
					slot += 1u;
					break;
				case PE_UWOP_SAVE_NONVOL:
					if (slot + 2u > count) {
						set_err(err, errlen, ".pdata[%u] truncated SAVE_NONVOL", i);
						return -1;
					}
					if (fp)
						fprintf(fp, "    +0x%02X: SAVE_NONVOL %s [RSP+0x%X]\n",
							coff_b, reg_name(info),
							(unsigned)rd16(cp + (slot + 1u) * 2u) * 8u);
					slot += 2u;
					break;
				case PE_UWOP_SAVE_NONVOL_FAR:
					if (slot + 3u > count) {
						set_err(err, errlen, ".pdata[%u] truncated SAVE_NONVOL_FAR", i);
						return -1;
					}
					if (fp)
						fprintf(fp, "    +0x%02X: SAVE_NONVOL_FAR %s [RSP+0x%X]\n",
							coff_b, reg_name(info),
							rd32(cp + (slot + 1u) * 2u));
					slot += 3u;
					break;
				case PE_UWOP_SAVE_XMM128:
					if (slot + 2u > count) {
						set_err(err, errlen, ".pdata[%u] truncated SAVE_XMM128", i);
						return -1;
					}
					if (fp)
						fprintf(fp, "    +0x%02X: SAVE_XMM128 XMM%u [RSP+0x%X]\n",
							coff_b, info,
							(unsigned)rd16(cp + (slot + 1u) * 2u) * 16u);
					slot += 2u;
					break;
				case PE_UWOP_SAVE_XMM128_FAR:
					if (slot + 3u > count) {
						set_err(err, errlen, ".pdata[%u] truncated SAVE_XMM128_FAR", i);
						return -1;
					}
					if (fp)
						fprintf(fp, "    +0x%02X: SAVE_XMM128_FAR XMM%u [RSP+0x%X]\n",
							coff_b, info,
							rd32(cp + (slot + 1u) * 2u));
					slot += 3u;
					break;
				default:
					set_err(err, errlen, ".pdata[%u] unsupported UWOP %u", i, uwop);
					return -1;
				}
			}
		}
	}

	/* Validate (and optionally dump) Base Relocations (.reloc) */
	uint32_t nreloc_blocks = 0;
	uint32_t nrelocs = 0;
	if (dir_rva[PE_DIR_BASERELOC] != 0) {
		size_t rel_off = 0;
		uint32_t rel_sz = dir_sz[PE_DIR_BASERELOC];
		if (rel_sz < 8u ||
		    rva_to_off(sects, nsects, len, dir_rva[PE_DIR_BASERELOC], rel_sz,
			       &rel_off, NULL) != 0) {
			set_err(err, errlen, "invalid Base Relocation directory RVA=0x%x size=0x%x",
				dir_rva[PE_DIR_BASERELOC], rel_sz);
			return -1;
		}
		if (fp)
			fprintf(fp, "\nBASE RELOCATIONS\n");

		uint32_t pos = 0;
		while (pos < rel_sz) {
			if (pos + 8u > rel_sz) {
				set_err(err, errlen, "truncated base relocation block header");
				return -1;
			}
			uint32_t page_rva = rd32(buf + rel_off + pos);
			uint32_t blk_sz = rd32(buf + rel_off + pos + 4u);
			if (blk_sz < 8u || (blk_sz & 3u) != 0 || pos + blk_sz > rel_sz) {
				set_err(err, errlen, "invalid base relocation block size %u", blk_sz);
				return -1;
			}
			if ((page_rva & 0xfffu) != 0) {
				set_err(err, errlen, "base reloc PageRVA 0x%x not 4 KB aligned", page_rva);
				return -1;
			}
			nreloc_blocks++;
			if (fp)
				fprintf(fp, "  %08X RVA, %8X SizeOfBlock\n", page_rva, blk_sz);
			uint32_t nent = (blk_sz - 8u) / 2u;
			for (uint32_t k = 0; k < nent; k++) {
				uint16_t e = rd16(buf + rel_off + pos + 8u + k * 2u);
				uint32_t rtype = (uint32_t)(e >> 12);
				uint32_t roff = (uint32_t)(e & 0xfffu);
				if (rtype == PE_REL_BASED_ABSOLUTE)
					continue;
				if (page_rva + roff >= size_of_image) {
					set_err(err, errlen,
						"base reloc target 0x%x outside SizeOfImage 0x%x",
						page_rva + roff, size_of_image);
					return -1;
				}
				nrelocs++;
				if (fp)
					fprintf(fp, "    %4X %s\n", roff,
						rtype == PE_REL_BASED_DIR64 ? "DIR64" : "OTHER");
			}
			pos += blk_sz;
		}
	}

	if (out) {
		memset(out, 0, sizeof *out);
		out->machine = machine;
		out->nsections = nsects;
		out->characteristics = file_chars;
		out->magic = magic;
		out->subsystem = subsystem;
		out->dll_characteristics = dll_chars;
		out->entry_rva = entry_rva;
		out->base_of_code = base_of_code;
		out->section_align = sect_align;
		out->file_align = file_align;
		out->size_of_image = size_of_image;
		out->size_of_headers = size_of_headers;
		out->checksum = checksum;
		out->image_base = image_base;
		memcpy(out->dir_rva, dir_rva, sizeof dir_rva);
		memcpy(out->dir_size, dir_sz, sizeof dir_sz);
		out->nimport_dlls = nimport_dlls;
		out->nimports = nimports;
		out->nexports = nexports;
		out->nfuncs = nfuncs;
		out->nreloc_blocks = nreloc_blocks;
		out->nrelocs = nrelocs;
		uint32_t store = nsects < PE_MAX_PARSED_SECTS ? nsects : PE_MAX_PARSED_SECTS;
		out->nsections_stored = store;
		for (uint32_t i = 0; i < store; i++) {
			memcpy(out->sections[i].name, sects[i].name, sizeof out->sections[i].name);
			out->sections[i].vsize = sects[i].vsize;
			out->sections[i].vaddr = sects[i].vaddr;
			out->sections[i].raw_size = sects[i].raw_size;
			out->sections[i].raw_off = sects[i].raw_off;
			out->sections[i].characteristics = sects[i].chars;
		}
	}
	return 0;
}

int pe_parse(const uint8_t *buf, size_t len, struct pe_parsed *out, char *err, size_t errlen)
{
	return parse_and_dump(buf, len, out, NULL, err, errlen);
}

int pe_dump(const uint8_t *buf, size_t len, FILE *out, char *err, size_t errlen)
{
	return parse_and_dump(buf, len, NULL, out, err, errlen);
}
