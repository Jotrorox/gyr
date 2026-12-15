/* 64-bit ARM64 Mach-O writer for macOS (Phase 4, Tasks 81–83). */

#define _POSIX_C_SOURCE 200809L

#include "macho.h"
#include "sha256.h"
#include "sign.h"

#include <assert.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

/* Section flags. */
#define MACHO_S_REGULAR                 0x00000000u
#define MACHO_S_ZEROFILL                0x00000001u
#define MACHO_S_ATTR_PURE_INSTRUCTIONS  0x80000000u
#define MACHO_S_ATTR_SOME_INSTRUCTIONS  0x00000400u

/* nlist_64 constants. */
#define MACHO_N_EXT                     0x01u
#define MACHO_N_UNDF                    0x00u
#define MACHO_N_SECT                    0x0eu

/* dyld rebase opcodes. */
#define REBASE_TYPE_POINTER                       1u
#define REBASE_OPCODE_DONE                        0x00u
#define REBASE_OPCODE_SET_TYPE_IMM                0x10u
#define REBASE_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB 0x20u
#define REBASE_OPCODE_DO_REBASE_IMM_TIMES         0x50u

/* dyld bind opcodes. */
#define BIND_TYPE_POINTER                       1u
#define BIND_OPCODE_DONE                        0x00u
#define BIND_OPCODE_SET_DYLIB_ORDINAL_IMM       0x10u
#define BIND_OPCODE_SET_DYLIB_ORDINAL_ULEB      0x20u
#define BIND_OPCODE_SET_DYLIB_SPECIAL_IMM       0x30u
#define BIND_SPECIAL_DYLIB_FLAT_LOOKUP          0x0eu   /* -2, four bits */
#define DYNAMIC_LOOKUP_ORDINAL                  0xfeu   /* n_desc's library ordinal */
#define BIND_OPCODE_SET_SYMBOL_TRAILING_FLAGS   0x40u
#define BIND_OPCODE_SET_TYPE_IMM                0x50u
#define BIND_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB 0x70u
#define BIND_OPCODE_DO_BIND                     0x90u

/* Export trie symbol flags. */
#define EXPORT_SYMBOL_FLAGS_KIND_REGULAR        0x00u

/* Structural sizes. */
#define MH_HEADER_64_SIZE   32u
#define SEG_CMD_64_SIZE     72u
#define SECT_64_SIZE        80u
#define DYLD_INFO_CMD_SIZE  48u
#define SYMTAB_CMD_SIZE     24u
#define DYSYMTAB_CMD_SIZE   80u
#define UUID_CMD_SIZE       24u
#define BUILD_VER_CMD_SIZE  24u
#define SRC_VER_CMD_SIZE    16u
#define MAIN_CMD_SIZE       24u
#define LINKEDIT_CMD_SIZE   16u
#define NLIST_64_SIZE       16u

static void put16_le(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static void put32_le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static void put64_le(uint8_t *p, uint64_t v)
{
	put32_le(p, (uint32_t)v);
	put32_le(p + 4, (uint32_t)(v >> 32));
}

static uint64_t align_up64(uint64_t v, uint64_t align)
{
	assert(align > 0 && (align & (align - 1)) == 0);
	return (v + align - 1) & ~(align - 1);
}

static uint32_t align_up32(uint32_t v, uint32_t align)
{
	assert(align > 0 && (align & (align - 1)) == 0);
	return (v + align - 1) & ~(align - 1);
}

static void copy_name16(uint8_t dst[16], const char *name)
{
	memset(dst, 0, 16);
	size_t n = strlen(name);
	if (n > 16)
		n = 16;
	memcpy(dst, name, n);
}

static uint32_t dylinker_cmd_size(const char *path)
{
	return align_up32((uint32_t)(12 + strlen(path) + 1), 8);
}

static uint32_t dylib_cmd_size(const char *path)
{
	return align_up32((uint32_t)(24 + strlen(path) + 1), 8);
}

static const char *effective_ident(const struct macho_input *in)
{
	return (in->ident && in->ident[0] != '\0') ? in->ident : "a.out";
}

static const char *effective_install_name(const struct macho_input *in)
{
	if (in->install_name && in->install_name[0] != '\0')
		return in->install_name;
	if (in->ident && in->ident[0] != '\0')
		return in->ident;
	return "libgyr.dylib";
}

static void effective_dylibs(const struct macho_input *in, const char *const **list_out,
			     uint32_t *count_out)
{
	static const char *const default_dylibs[1] = { MACHO_DEFAULT_LIBSYSTEM };
	if (in->ndylibs > 0) {
		*list_out = in->dylibs;
		*count_out = in->ndylibs;
	} else {
		*list_out = default_dylibs;
		*count_out = 1;
	}
}

/* ---- Arena-backed growable byte buffer --------------------------------------------- */

struct byte_buf {
	arena *a;
	uint8_t *data;
	size_t len;
	size_t cap;
};

static void bb_reserve(struct byte_buf *b, size_t extra)
{
	if (b->len + extra <= b->cap)
		return;
	size_t new_cap = b->cap ? b->cap * 2 : 128;
	while (new_cap < b->len + extra)
		new_cap *= 2;
	uint8_t *new_data = arena_alloc(b->a, new_cap);
	if (b->len > 0)
		memcpy(new_data, b->data, b->len);
	b->data = new_data;
	b->cap = new_cap;
}

static void bb_push(struct byte_buf *b, uint8_t byte)
{
	bb_reserve(b, 1);
	b->data[b->len++] = byte;
}

static void bb_append(struct byte_buf *b, const void *src, size_t n)
{
	if (n == 0)
		return;
	bb_reserve(b, n);
	memcpy(b->data + b->len, src, n);
	b->len += n;
}

static size_t uleb_len(uint64_t v)
{
	size_t n = 1;
	while (v >= 0x80ULL) {
		v >>= 7;
		n++;
	}
	return n;
}

static void bb_uleb(struct byte_buf *b, uint64_t v)
{
	do {
		uint8_t byte = (uint8_t)(v & 0x7fu);
		v >>= 7;
		if (v != 0)
			byte |= 0x80u;
		bb_push(b, byte);
	} while (v != 0);
}

static void bb_pad(struct byte_buf *b, size_t align)
{
	size_t target = (size_t)align_up64((uint64_t)b->len, (uint64_t)align);
	if (target > b->len) {
		bb_reserve(b, target - b->len);
		memset(b->data + b->len, 0, target - b->len);
		b->len = target;
	}
}

/* ---- Layout calculation ------------------------------------------------------------ */

int macho_layout(const struct macho_input *in, struct macho_layout *out, char *err, size_t errlen)
{
	if (!in || !out) {
		if (err && errlen)
			snprintf(err, errlen, "NULL argument to macho_layout");
		return -1;
	}
	if (in->filetype != MACHO_EXECUTE && in->filetype != MACHO_DYLIB) {
		if (err && errlen)
			snprintf(err, errlen, "unsupported Mach-O filetype %u", in->filetype);
		return -1;
	}
	if (in->text_size == 0) {
		if (err && errlen)
			snprintf(err, errlen, "Mach-O __text section cannot be empty");
		return -1;
	}
	if (in->filetype == MACHO_EXECUTE && in->entry_offset >= in->text_size) {
		if (err && errlen)
			snprintf(err, errlen,
				 "entry_offset (%" PRIu64 ") out of bounds for __text (%zu)",
				 in->entry_offset, in->text_size);
		return -1;
	}

	const char *const *dylibs = NULL;
	uint32_t ndylibs = 0;
	effective_dylibs(in, &dylibs, &ndylibs);
	if (!dylibs) {
		if (err && errlen)
			snprintf(err, errlen, "NULL dylibs array with ndylibs=%u", ndylibs);
		return -1;
	}
	for (uint32_t i = 0; i < ndylibs; i++) {
		if (!dylibs[i] || !dylibs[i][0]) {
			if (err && errlen)
				snprintf(err, errlen, "empty dylib path at index %u", i);
			return -1;
		}
	}

	memset(out, 0, sizeof(*out));

	uint32_t text_nsects = 1u + (in->rodata_size > 0 ? 1u : 0u);
	int has_data = (in->nimports > 0 || in->data_size > 0 || in->bss_size > 0);
	int data_zerofill = (has_data && in->data_size == 0);
	uint32_t data_nsects = 0;
	if (in->nimports > 0)
		data_nsects++;
	if (in->data_size > 0)
		data_nsects++;
	if (in->bss_size > 0)
		data_nsects++;

	uint32_t ncmds = 0;
	uint32_t sizeofcmds = 0;

	/* Segment load commands. */
	if (in->filetype == MACHO_EXECUTE) {
		ncmds++;
		sizeofcmds += SEG_CMD_64_SIZE; /* __PAGEZERO */
	}
	ncmds++;
	sizeofcmds += SEG_CMD_64_SIZE + text_nsects * SECT_64_SIZE; /* __TEXT */
	if (has_data) {
		ncmds++;
		sizeofcmds += SEG_CMD_64_SIZE + data_nsects * SECT_64_SIZE; /* __DATA */
	}
	ncmds++;
	sizeofcmds += SEG_CMD_64_SIZE; /* __LINKEDIT */

	/* Dyld info, symbol tables, linker/id, UUID, build/source versions, main, dylibs, sig. */
	ncmds += 3;
	sizeofcmds += DYLD_INFO_CMD_SIZE + SYMTAB_CMD_SIZE + DYSYMTAB_CMD_SIZE;

	if (in->filetype == MACHO_EXECUTE) {
		ncmds++;
		sizeofcmds += dylinker_cmd_size(MACHO_DEFAULT_DYLINKER);
	} else {
		ncmds++;
		sizeofcmds += dylib_cmd_size(effective_install_name(in));
	}

	ncmds += 3;
	sizeofcmds += UUID_CMD_SIZE + BUILD_VER_CMD_SIZE + SRC_VER_CMD_SIZE;

	if (in->filetype == MACHO_EXECUTE) {
		ncmds++;
		sizeofcmds += MAIN_CMD_SIZE;
	}

	for (uint32_t i = 0; i < ndylibs; i++) {
		ncmds++;
		sizeofcmds += dylib_cmd_size(dylibs[i]);
	}

	if (!in->no_sign) {
		ncmds++;
		sizeofcmds += LINKEDIT_CMD_SIZE; /* LC_CODE_SIGNATURE */
	}

	uint32_t headers_end = MH_HEADER_64_SIZE + sizeofcmds;
	/* When no_sign is requested, reserve 16 bytes so macho_sign_buf() can
	 * later insert LC_CODE_SIGNATURE without moving __text. */
	uint64_t text_fileoff =
	    align_up64((uint64_t)headers_end + (in->no_sign ? LINKEDIT_CMD_SIZE : 0ULL), 16);

	uint64_t base = (in->filetype == MACHO_EXECUTE) ? MACHO_EXEC_BASE : MACHO_DYLIB_BASE;
	uint64_t const_fileoff = in->rodata_size > 0
				     ? align_up64(text_fileoff + in->text_size, 16)
				     : (text_fileoff + in->text_size);
	uint64_t text_end = const_fileoff + in->rodata_size;
	uint64_t text_filesize = align_up64(text_end, MACHO_PAGE_SIZE);
	if (text_filesize < MACHO_PAGE_SIZE)
		text_filesize = MACHO_PAGE_SIZE;

	out->text_seg_vmaddr = base;
	out->text_seg_vmsize = text_filesize;
	out->text_seg_filesize = text_filesize;
	out->text_vmaddr = base + text_fileoff;
	out->text_fileoff = text_fileoff;
	out->const_vmaddr = base + const_fileoff;
	out->const_fileoff = const_fileoff;
	out->text_nsects = text_nsects;

	out->has_data_seg = has_data;
	out->data_zerofill = data_zerofill;
	out->data_nsects = data_nsects;

	if (has_data) {
		out->data_seg_index = (in->filetype == MACHO_EXECUTE) ? 2u : 1u;
		out->data_seg_vmaddr = out->text_seg_vmaddr + out->text_seg_vmsize;
		out->got_size = (uint64_t)in->nimports * 8ULL;
		out->got_vmaddr = out->data_seg_vmaddr;
		out->data_vmaddr = out->data_seg_vmaddr + out->got_size;
		uint64_t bss_rel = align_up64(out->got_size + in->data_size, 8);
		out->bss_vmaddr = out->data_seg_vmaddr + bss_rel;

		uint64_t data_vmsize = align_up64(bss_rel + in->bss_size, MACHO_PAGE_SIZE);
		if (data_vmsize < MACHO_PAGE_SIZE)
			data_vmsize = MACHO_PAGE_SIZE;
		out->data_seg_vmsize = data_vmsize;

		if (data_zerofill) {
			/* Pure zero-initialized __DATA (__got and/or __bss only): occupies
			 * zero file bytes, keeping small executables under 20 KB. */
			out->data_seg_fileoff = 0;
			out->data_seg_filesize = 0;
			out->got_fileoff = 0;
			out->data_fileoff = 0;
			out->linkedit_fileoff = out->text_seg_filesize;
		} else {
			out->data_seg_fileoff = out->text_seg_filesize;
			uint64_t data_fs =
			    align_up64(out->got_size + in->data_size, MACHO_PAGE_SIZE);
			if (data_fs < MACHO_PAGE_SIZE)
				data_fs = MACHO_PAGE_SIZE;
			out->data_seg_filesize = data_fs;
			out->got_fileoff = out->data_seg_fileoff;
			out->data_fileoff = out->data_seg_fileoff + out->got_size;
			out->linkedit_fileoff = out->data_seg_fileoff + out->data_seg_filesize;
		}
		out->linkedit_vmaddr = out->data_seg_vmaddr + out->data_seg_vmsize;
	} else {
		out->linkedit_vmaddr = out->text_seg_vmaddr + out->text_seg_vmsize;
		out->linkedit_fileoff = out->text_seg_filesize;
	}

	out->ncmds = ncmds;
	out->sizeofcmds = sizeofcmds;
	out->headers_end = headers_end;
	if (in->filetype == MACHO_EXECUTE) {
		uint64_t entry_off = out->text_fileoff + in->entry_offset;
		if (entry_off > UINT32_MAX) {
			if (err && errlen)
				snprintf(err, errlen, "entry_fileoff exceeds 32-bit range");
			return -1;
		}
		out->entry_fileoff = (uint32_t)entry_off;
	}

	return 0;
}

/* ---- Export trie builder ----------------------------------------------------------- */

struct trie_edge;

struct trie_node {
	int is_terminal;
	uint64_t sym_offset;
	struct trie_edge *edges;
	uint32_t nedges;
	uint64_t encoded_off;
};

struct trie_edge {
	const char *label;
	size_t label_len;
	struct trie_node *child;
	struct trie_edge *next;
};

static int trie_insert(arena *a, struct trie_node *root, const char *name, uint64_t sym_offset,
		       char *err, size_t errlen)
{
	struct trie_node *cur = root;
	const char *rem = name;
	size_t rem_len = strlen(name);

	for (;;) {
		if (rem_len == 0) {
			if (cur->is_terminal) {
				if (err && errlen)
					snprintf(err, errlen, "duplicate exported symbol '%s'",
						 name);
				return -1;
			}
			cur->is_terminal = 1;
			cur->sym_offset = sym_offset;
			return 0;
		}

		struct trie_edge *match = NULL;
		for (struct trie_edge *e = cur->edges; e; e = e->next) {
			if (e->label[0] == rem[0]) {
				match = e;
				break;
			}
		}

		if (!match) {
			if (cur->nedges >= 255) {
				if (err && errlen)
					snprintf(err, errlen, "export trie node child overflow");
				return -1;
			}
			struct trie_node *leaf = arena_alloc(a, sizeof(*leaf));
			leaf->is_terminal = 1;
			leaf->sym_offset = sym_offset;

			struct trie_edge *edge = arena_alloc(a, sizeof(*edge));
			edge->label = rem;
			edge->label_len = rem_len;
			edge->child = leaf;
			edge->next = cur->edges;
			cur->edges = edge;
			cur->nedges++;
			return 0;
		}

		size_t common = 0;
		size_t limit = match->label_len < rem_len ? match->label_len : rem_len;
		while (common < limit && match->label[common] == rem[common])
			common++;

		if (common == match->label_len) {
			cur = match->child;
			rem += common;
			rem_len -= common;
			continue;
		}

		/* Split match->label at common prefix length. */
		struct trie_node *mid = arena_alloc(a, sizeof(*mid));
		struct trie_edge *tail = arena_alloc(a, sizeof(*tail));
		tail->label = match->label + common;
		tail->label_len = match->label_len - common;
		tail->child = match->child;
		tail->next = NULL;

		mid->edges = tail;
		mid->nedges = 1;

		match->label_len = common;
		match->child = mid;

		cur = mid;
		rem += common;
		rem_len -= common;
	}
}

static void trie_sort_edges(struct trie_node *n)
{
	/* Insertion sort the small linked list of edges by first byte (deterministic). */
	struct trie_edge *sorted = NULL;
	struct trie_edge *e = n->edges;
	while (e) {
		struct trie_edge *next = e->next;
		uint8_t key = (uint8_t)e->label[0];
		struct trie_edge **pp = &sorted;
		while (*pp && (uint8_t)(*pp)->label[0] < key)
			pp = &(*pp)->next;
		e->next = *pp;
		*pp = e;
		e = next;
	}
	n->edges = sorted;
}

struct node_list {
	arena *a;
	struct trie_node **items;
	size_t len;
	size_t cap;
};

static void nl_push(struct node_list *nl, struct trie_node *n)
{
	if (nl->len == nl->cap) {
		size_t new_cap = nl->cap ? nl->cap * 2 : 32;
		struct trie_node **new_items = arena_alloc(nl->a, new_cap * sizeof(*new_items));
		if (nl->len > 0)
			memcpy(new_items, nl->items, nl->len * sizeof(*new_items));
		nl->items = new_items;
		nl->cap = new_cap;
	}
	nl->items[nl->len++] = n;
}

static void trie_collect(struct node_list *nl, struct trie_node *root)
{
	/* Breadth-first collection keeps root at index 0 with no recursion depth risk. */
	nl_push(nl, root);
	for (size_t i = 0; i < nl->len; i++) {
		struct trie_node *n = nl->items[i];
		trie_sort_edges(n);
		for (struct trie_edge *e = n->edges; e; e = e->next)
			nl_push(nl, e->child);
	}
}

static int build_export_trie(arena *a, const struct macho_input *in, const struct macho_layout *lay,
			     struct byte_buf *out, char *err, size_t errlen)
{
	if (in->nexports == 0)
		return 0;
	if (!in->exports) {
		if (err && errlen)
			snprintf(err, errlen, "NULL exports array with nexports=%u", in->nexports);
		return -1;
	}

	struct trie_node *root = arena_alloc(a, sizeof(*root));
	for (uint32_t i = 0; i < in->nexports; i++) {
		const struct macho_export *ex = &in->exports[i];
		if (!ex->name || !ex->name[0]) {
			if (err && errlen)
				snprintf(err, errlen, "empty export symbol name at index %u", i);
			return -1;
		}
		if (ex->vmaddr < lay->text_seg_vmaddr) {
			if (err && errlen)
				snprintf(err, errlen,
					 "export '%s' vmaddr 0x%" PRIx64
					 " below __TEXT base 0x%" PRIx64,
					 ex->name, ex->vmaddr, lay->text_seg_vmaddr);
			return -1;
		}
		uint64_t sym_off = ex->vmaddr - lay->text_seg_vmaddr;
		if (trie_insert(a, root, ex->name, sym_off, err, errlen) != 0)
			return -1;
	}

	struct node_list nl = {0};
	nl.a = a;
	trie_collect(&nl, root);

	/* Fixed-point layout of node offsets (converges monotonically as ULEBs settle). */
	int changed = 1;
	while (changed) {
		changed = 0;
		uint64_t cursor = 0;
		for (size_t i = 0; i < nl.len; i++) {
			struct trie_node *n = nl.items[i];
			if (n->encoded_off != cursor) {
				n->encoded_off = cursor;
				changed = 1;
			}
			if (n->is_terminal) {
				uint64_t info_len =
				    (uint64_t)uleb_len(EXPORT_SYMBOL_FLAGS_KIND_REGULAR) +
				    (uint64_t)uleb_len(n->sym_offset);
				cursor += (uint64_t)uleb_len(info_len) + info_len;
			} else {
				cursor += 1;
			}
			cursor += 1; /* child count */
			for (struct trie_edge *e = n->edges; e; e = e->next) {
				cursor += (uint64_t)e->label_len + 1;
				cursor += (uint64_t)uleb_len(e->child->encoded_off);
			}
		}
	}

	/* Emit serialized export trie bytes. */
	for (size_t i = 0; i < nl.len; i++) {
		struct trie_node *n = nl.items[i];
		assert(out->len == n->encoded_off);
		if (n->is_terminal) {
			uint64_t info_len = (uint64_t)uleb_len(EXPORT_SYMBOL_FLAGS_KIND_REGULAR) +
					    (uint64_t)uleb_len(n->sym_offset);
			bb_uleb(out, info_len);
			bb_uleb(out, EXPORT_SYMBOL_FLAGS_KIND_REGULAR);
			bb_uleb(out, n->sym_offset);
		} else {
			bb_push(out, 0u);
		}
		bb_push(out, (uint8_t)n->nedges);
		for (struct trie_edge *e = n->edges; e; e = e->next) {
			bb_append(out, e->label, e->label_len);
			bb_push(out, 0u);
			bb_uleb(out, e->child->encoded_off);
		}
	}

	bb_pad(out, 8);
	return 0;
}

/* ---- Rebase & Bind opcode builders ------------------------------------------------- */

static int build_rebase_opcodes(const struct macho_input *in, const struct macho_layout *lay,
				struct byte_buf *out, char *err, size_t errlen)
{
	if (in->nrebases == 0)
		return 0;
	if (!in->rebases) {
		if (err && errlen)
			snprintf(err, errlen, "NULL rebases array with nrebases=%u", in->nrebases);
		return -1;
	}
	if (!lay->has_data_seg || lay->data_zerofill) {
		if (err && errlen)
			snprintf(err, errlen, "rebases require initialized __DATA segment");
		return -1;
	}

	bb_push(out, (uint8_t)(REBASE_OPCODE_SET_TYPE_IMM | REBASE_TYPE_POINTER));
	for (uint32_t i = 0; i < in->nrebases; i++) {
		uint64_t off = in->rebases[i];
		if (off + 8 > lay->data_seg_filesize) {
			if (err && errlen)
				snprintf(err, errlen,
					 "rebase offset 0x%" PRIx64 " outside __DATA filesize",
					 off);
			return -1;
		}
		bb_push(out, (uint8_t)(REBASE_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB |
				       (lay->data_seg_index & 0x0fu)));
		bb_uleb(out, off);
		bb_push(out, (uint8_t)(REBASE_OPCODE_DO_REBASE_IMM_TIMES | 1u));
	}
	bb_push(out, REBASE_OPCODE_DONE);
	bb_pad(out, 8);
	return 0;
}

static int build_bind_opcodes(const struct macho_input *in, const struct macho_layout *lay,
			      uint32_t eff_ndylibs, struct byte_buf *out, char *err, size_t errlen)
{
	if (in->nimports == 0)
		return 0;
	if (!in->imports) {
		if (err && errlen)
			snprintf(err, errlen, "NULL imports array with nimports=%u", in->nimports);
		return -1;
	}

	bb_push(out, (uint8_t)(BIND_OPCODE_SET_TYPE_IMM | BIND_TYPE_POINTER));
	bb_push(out, (uint8_t)(BIND_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB |
			       (lay->data_seg_index & 0x0fu)));
	bb_uleb(out, 0);

	uint32_t cur_ord = 0;
	for (uint32_t i = 0; i < in->nimports; i++) {
		const struct macho_import *imp = &in->imports[i];
		if (!imp->name || !imp->name[0]) {
			if (err && errlen)
				snprintf(err, errlen, "empty import symbol name at index %u", i);
			return -1;
		}
		uint32_t ord = imp->dylib_ordinal ? imp->dylib_ordinal : 1u;
		if (ord != MACHO_ORDINAL_FLAT && ord > eff_ndylibs) {
			if (err && errlen)
				snprintf(err, errlen,
					 "import '%s' dylib_ordinal %u exceeds ndylibs %u",
					 imp->name, ord, eff_ndylibs);
			return -1;
		}
		if (ord != cur_ord) {
			if (ord == MACHO_ORDINAL_FLAT) {
				bb_push(out, (uint8_t)(BIND_OPCODE_SET_DYLIB_SPECIAL_IMM |
						       BIND_SPECIAL_DYLIB_FLAT_LOOKUP));
			} else if (ord <= 15) {
				bb_push(out, (uint8_t)(BIND_OPCODE_SET_DYLIB_ORDINAL_IMM | ord));
			} else {
				bb_push(out, BIND_OPCODE_SET_DYLIB_ORDINAL_ULEB);
				bb_uleb(out, ord);
			}
			cur_ord = ord;
		}
		bb_push(out, BIND_OPCODE_SET_SYMBOL_TRAILING_FLAGS);
		bb_append(out, imp->name, strlen(imp->name) + 1);
		bb_push(out, BIND_OPCODE_DO_BIND);
	}

	bb_push(out, BIND_OPCODE_DONE);
	bb_pad(out, 8);
	return 0;
}

/* ---- Symbol & string tables -------------------------------------------------------- */

struct sect_span {
	uint64_t vmaddr;
	uint64_t size;
	uint8_t sect_idx; /* 1-based */
};

static uint8_t find_section_for_addr(const struct sect_span *spans, uint32_t nspans, uint64_t addr)
{
	for (uint32_t i = 0; i < nspans; i++) {
		if (addr >= spans[i].vmaddr && addr < spans[i].vmaddr + spans[i].size)
			return spans[i].sect_idx;
	}
	return 1u;
}

static uint32_t add_str(struct byte_buf *strtab, const char *s)
{
	uint32_t off = (uint32_t)strtab->len;
	bb_append(strtab, s, strlen(s) + 1);
	return off;
}

static void emit_nlist64(struct byte_buf *symtab, uint32_t strx, uint8_t n_type, uint8_t n_sect,
			 uint16_t n_desc, uint64_t n_value)
{
	uint8_t rec[NLIST_64_SIZE];
	put32_le(rec + 0, strx);
	rec[4] = n_type;
	rec[5] = n_sect;
	put16_le(rec + 6, n_desc);
	put64_le(rec + 8, n_value);
	bb_append(symtab, rec, sizeof(rec));
}

/* ---- Load command emission helpers ------------------------------------------------- */

static void write_seg64(uint8_t *p, uint32_t cmdsize, const char *segname, uint64_t vmaddr,
			uint64_t vmsize, uint64_t fileoff, uint64_t filesize, uint32_t maxprot,
			uint32_t initprot, uint32_t nsects, uint32_t flags)
{
	put32_le(p + 0, MACHO_LC_SEGMENT_64);
	put32_le(p + 4, cmdsize);
	copy_name16(p + 8, segname);
	put64_le(p + 24, vmaddr);
	put64_le(p + 32, vmsize);
	put64_le(p + 40, fileoff);
	put64_le(p + 48, filesize);
	put32_le(p + 56, maxprot);
	put32_le(p + 60, initprot);
	put32_le(p + 64, nsects);
	put32_le(p + 68, flags);
}

static void write_sect64(uint8_t *p, const char *sectname, const char *segname, uint64_t addr,
			 uint64_t size, uint32_t offset, uint32_t align_log2, uint32_t flags)
{
	copy_name16(p + 0, sectname);
	copy_name16(p + 16, segname);
	put64_le(p + 32, addr);
	put64_le(p + 40, size);
	put32_le(p + 48, offset);
	put32_le(p + 52, align_log2);
	put32_le(p + 56, 0); /* reloff */
	put32_le(p + 60, 0); /* nreloc */
	put32_le(p + 64, flags);
	put32_le(p + 68, 0); /* reserved1 */
	put32_le(p + 72, 0); /* reserved2 */
	put32_le(p + 76, 0); /* reserved3 */
}

static uint32_t write_dylib_cmd(uint8_t *p, uint32_t cmd, const char *path, uint32_t timestamp,
				uint32_t cur_ver, uint32_t compat_ver)
{
	uint32_t csz = dylib_cmd_size(path);
	put32_le(p + 0, cmd);
	put32_le(p + 4, csz);
	put32_le(p + 8, 24u); /* name offset */
	put32_le(p + 12, timestamp);
	put32_le(p + 16, cur_ver);
	put32_le(p + 20, compat_ver);
	memcpy(p + 24, path, strlen(path) + 1);
	return csz;
}

/* ---- Full Mach-O writer ------------------------------------------------------------ */

int macho_write(arena *a, const struct macho_input *in, uint8_t **out, size_t *out_len,
		struct macho_layout *layout_out, char *err, size_t errlen)
{
	if (!a || !in || !out || !out_len) {
		if (err && errlen)
			snprintf(err, errlen, "NULL argument to macho_write");
		return -1;
	}
	if (!in->text) {
		if (err && errlen)
			snprintf(err, errlen, "NULL __text byte buffer in macho_write");
		return -1;
	}
	if (in->rodata_size > 0 && !in->rodata) {
		if (err && errlen)
			snprintf(err, errlen, "NULL __const byte buffer with rodata_size=%zu",
				 in->rodata_size);
		return -1;
	}
	if (in->data_size > 0 && !in->data) {
		if (err && errlen)
			snprintf(err, errlen, "NULL __data byte buffer with data_size=%zu",
				 in->data_size);
		return -1;
	}

	struct macho_layout lay;
	if (macho_layout(in, &lay, err, errlen) != 0)
		return -1;

	const char *const *dylibs = NULL;
	uint32_t ndylibs = 0;
	effective_dylibs(in, &dylibs, &ndylibs);

	/* Build __LINKEDIT payloads first so exact file size is known. */
	struct byte_buf rebase_buf = {0};
	struct byte_buf bind_buf = {0};
	struct byte_buf export_buf = {0};
	struct byte_buf sym_buf = {0};
	struct byte_buf str_buf = {0};
	rebase_buf.a = a;
	bind_buf.a = a;
	export_buf.a = a;
	sym_buf.a = a;
	str_buf.a = a;

	if (build_rebase_opcodes(in, &lay, &rebase_buf, err, errlen) != 0)
		return -1;
	if (build_bind_opcodes(in, &lay, ndylibs, &bind_buf, err, errlen) != 0)
		return -1;
	if (build_export_trie(a, in, &lay, &export_buf, err, errlen) != 0)
		return -1;

	/* Section span table for assigning 1-based n_sect to defined symbols. */
	struct sect_span spans[5];
	uint32_t nspans = 0;
	uint8_t next_sect = 1;
	spans[nspans++] = (struct sect_span){ lay.text_vmaddr, in->text_size, next_sect++ };
	if (in->rodata_size > 0)
		spans[nspans++] =
		    (struct sect_span){ lay.const_vmaddr, in->rodata_size, next_sect++ };
	if (in->nimports > 0)
		spans[nspans++] = (struct sect_span){ lay.got_vmaddr, lay.got_size, next_sect++ };
	if (in->data_size > 0)
		spans[nspans++] =
		    (struct sect_span){ lay.data_vmaddr, in->data_size, next_sect++ };
	if (in->bss_size > 0)
		spans[nspans++] = (struct sect_span){ lay.bss_vmaddr, in->bss_size, next_sect++ };

	/* String table always starts with NUL byte at index 0. */
	bb_push(&str_buf, 0u);

	uint32_t n_local = 0;
	if (in->nlocals > 0) {
		if (!in->locals) {
			if (err && errlen)
				snprintf(err, errlen, "NULL locals array with nlocals=%u",
					 in->nlocals);
			return -1;
		}
		for (uint32_t i = 0; i < in->nlocals; i++) {
			if (!in->locals[i].name || !in->locals[i].name[0])
				continue;
			uint32_t strx = add_str(&str_buf, in->locals[i].name);
			uint8_t sect = find_section_for_addr(spans, nspans, in->locals[i].vmaddr);
			emit_nlist64(&sym_buf, strx, MACHO_N_SECT, sect, 0, in->locals[i].vmaddr);
			n_local++;
		}
	}

	uint32_t n_extdef = 0;
	for (uint32_t i = 0; i < in->nexports; i++) {
		uint32_t strx = add_str(&str_buf, in->exports[i].name);
		uint8_t sect = find_section_for_addr(spans, nspans, in->exports[i].vmaddr);
		emit_nlist64(&sym_buf, strx, (uint8_t)(MACHO_N_EXT | MACHO_N_SECT), sect, 0,
			     in->exports[i].vmaddr);
		n_extdef++;
	}

	uint32_t n_undef = 0;
	for (uint32_t i = 0; i < in->nimports; i++) {
		uint32_t ord = in->imports[i].dylib_ordinal ? in->imports[i].dylib_ordinal : 1u;
		uint32_t strx = add_str(&str_buf, in->imports[i].name);
		uint16_t desc = (uint16_t)(((ord == MACHO_ORDINAL_FLAT ? DYNAMIC_LOOKUP_ORDINAL : ord) & 0xffu) << 8);
		emit_nlist64(&sym_buf, strx, (uint8_t)(MACHO_N_EXT | MACHO_N_UNDF), 0, desc, 0);
		n_undef++;
	}

	uint32_t total_syms = n_local + n_extdef + n_undef;
	bb_pad(&str_buf, 8);
	if (str_buf.len < 8)
		bb_pad(&str_buf, 8);

	/* Compute __LINKEDIT file offsets. */
	uint64_t cursor = lay.linkedit_fileoff;
	uint64_t rebase_off = 0;
	if (rebase_buf.len > 0) {
		rebase_off = cursor;
		cursor += rebase_buf.len;
	}
	uint64_t bind_off = 0;
	if (bind_buf.len > 0) {
		bind_off = cursor;
		cursor += bind_buf.len;
	}
	uint64_t export_off = 0;
	if (export_buf.len > 0) {
		export_off = cursor;
		cursor += export_buf.len;
	}
	uint64_t sym_off = cursor;
	cursor += sym_buf.len;
	uint64_t str_off = cursor;
	cursor += str_buf.len;

	const char *ident = effective_ident(in);
	uint64_t sig_off = 0;
	size_t sig_size = 0;
	uint64_t total_size = cursor;
	if (!in->no_sign) {
		sig_off = align_up64(cursor, 16);
		sig_size = macho_sign_size(sig_off, ident);
		total_size = sig_off + (uint64_t)sig_size;
	}

	if (total_size > UINT32_MAX) {
		if (err && errlen)
			snprintf(err, errlen, "Mach-O file exceeds 4 GB 32-bit command offsets");
		return -1;
	}

	uint64_t le_filesize = total_size - lay.linkedit_fileoff;
	uint64_t le_vmsize = align_up64(le_filesize, MACHO_PAGE_SIZE);
	if (le_vmsize < MACHO_PAGE_SIZE)
		le_vmsize = MACHO_PAGE_SIZE;

	/* Allocate zeroed image buffer in arena. */
	uint8_t *buf = arena_alloc(a, (size_t)total_size);

	/* mach_header_64 (32 bytes). */
	uint32_t mh_flags = (in->filetype == MACHO_EXECUTE)
				? (MACHO_MH_NOUNDEFS | MACHO_MH_DYLDLINK | MACHO_MH_TWOLEVEL |
				   MACHO_MH_PIE)
				: (MACHO_MH_NOUNDEFS | MACHO_MH_DYLDLINK | MACHO_MH_TWOLEVEL |
				   MACHO_MH_NO_REEXPORTED);
	put32_le(buf + 0, MACHO_MAGIC_64);
	put32_le(buf + 4, MACHO_CPU_TYPE_ARM64);
	put32_le(buf + 8, MACHO_CPU_SUBTYPE_ARM64_ALL);
	put32_le(buf + 12, in->filetype);
	put32_le(buf + 16, lay.ncmds);
	put32_le(buf + 20, lay.sizeofcmds);
	put32_le(buf + 24, mh_flags);
	put32_le(buf + 28, 0u); /* reserved */

	uint8_t *cmd = buf + MH_HEADER_64_SIZE;

	/* 1. __PAGEZERO (MH_EXECUTE only). */
	if (in->filetype == MACHO_EXECUTE) {
		write_seg64(cmd, SEG_CMD_64_SIZE, "__PAGEZERO", 0, MACHO_PAGEZERO_SIZE, 0, 0,
			    MACHO_PROT_NONE, MACHO_PROT_NONE, 0, 0);
		cmd += SEG_CMD_64_SIZE;
	}

	/* 2. __TEXT segment + sections (__text, optional __const). */
	uint32_t text_seg_csz = SEG_CMD_64_SIZE + lay.text_nsects * SECT_64_SIZE;
	write_seg64(cmd, text_seg_csz, "__TEXT", lay.text_seg_vmaddr, lay.text_seg_vmsize, 0,
		    lay.text_seg_filesize, MACHO_PROT_READ | MACHO_PROT_EXEC,
		    MACHO_PROT_READ | MACHO_PROT_EXEC, lay.text_nsects, 0);
	cmd += SEG_CMD_64_SIZE;
	write_sect64(cmd, "__text", "__TEXT", lay.text_vmaddr, in->text_size,
		     (uint32_t)lay.text_fileoff, 2,
		     MACHO_S_ATTR_PURE_INSTRUCTIONS | MACHO_S_ATTR_SOME_INSTRUCTIONS);
	cmd += SECT_64_SIZE;
	if (in->rodata_size > 0) {
		write_sect64(cmd, "__const", "__TEXT", lay.const_vmaddr, in->rodata_size,
			     (uint32_t)lay.const_fileoff, 4, MACHO_S_REGULAR);
		cmd += SECT_64_SIZE;
	}

	/* 3. Optional __DATA segment + sections (__got, __data, __bss). */
	if (lay.has_data_seg) {
		uint32_t data_seg_csz = SEG_CMD_64_SIZE + lay.data_nsects * SECT_64_SIZE;
		write_seg64(cmd, data_seg_csz, "__DATA", lay.data_seg_vmaddr, lay.data_seg_vmsize,
			    lay.data_seg_fileoff, lay.data_seg_filesize,
			    MACHO_PROT_READ | MACHO_PROT_WRITE, MACHO_PROT_READ | MACHO_PROT_WRITE,
			    lay.data_nsects, 0);
		cmd += SEG_CMD_64_SIZE;
		if (in->nimports > 0) {
			write_sect64(cmd, "__got", "__DATA", lay.got_vmaddr, lay.got_size,
				     (uint32_t)lay.got_fileoff, 3,
				     lay.data_zerofill ? MACHO_S_ZEROFILL : MACHO_S_REGULAR);
			cmd += SECT_64_SIZE;
		}
		if (in->data_size > 0) {
			write_sect64(cmd, "__data", "__DATA", lay.data_vmaddr, in->data_size,
				     (uint32_t)lay.data_fileoff, 3, MACHO_S_REGULAR);
			cmd += SECT_64_SIZE;
		}
		if (in->bss_size > 0) {
			write_sect64(cmd, "__bss", "__DATA", lay.bss_vmaddr, in->bss_size, 0, 3,
				     MACHO_S_ZEROFILL);
			cmd += SECT_64_SIZE;
		}
	}

	/* 4. __LINKEDIT segment. */
	write_seg64(cmd, SEG_CMD_64_SIZE, "__LINKEDIT", lay.linkedit_vmaddr, le_vmsize,
		    lay.linkedit_fileoff, le_filesize, MACHO_PROT_READ, MACHO_PROT_READ, 0, 0);
	cmd += SEG_CMD_64_SIZE;

	/* 5. LC_DYLD_INFO_ONLY. */
	put32_le(cmd + 0, MACHO_LC_DYLD_INFO_ONLY);
	put32_le(cmd + 4, DYLD_INFO_CMD_SIZE);
	put32_le(cmd + 8, (uint32_t)rebase_off);
	put32_le(cmd + 12, (uint32_t)rebase_buf.len);
	put32_le(cmd + 16, (uint32_t)bind_off);
	put32_le(cmd + 20, (uint32_t)bind_buf.len);
	put32_le(cmd + 24, 0u); /* weak_bind_off */
	put32_le(cmd + 28, 0u); /* weak_bind_size */
	put32_le(cmd + 32, 0u); /* lazy_bind_off */
	put32_le(cmd + 36, 0u); /* lazy_bind_size */
	put32_le(cmd + 40, (uint32_t)export_off);
	put32_le(cmd + 44, (uint32_t)export_buf.len);
	cmd += DYLD_INFO_CMD_SIZE;

	/* 6. LC_SYMTAB. */
	put32_le(cmd + 0, MACHO_LC_SYMTAB);
	put32_le(cmd + 4, SYMTAB_CMD_SIZE);
	put32_le(cmd + 8, (uint32_t)sym_off);
	put32_le(cmd + 12, total_syms);
	put32_le(cmd + 16, (uint32_t)str_off);
	put32_le(cmd + 20, (uint32_t)str_buf.len);
	cmd += SYMTAB_CMD_SIZE;

	/* 7. LC_DYSYMTAB. */
	put32_le(cmd + 0, MACHO_LC_DYSYMTAB);
	put32_le(cmd + 4, DYSYMTAB_CMD_SIZE);
	put32_le(cmd + 8, 0u);                  /* ilocalsym */
	put32_le(cmd + 12, n_local);            /* nlocalsym */
	put32_le(cmd + 16, n_local);            /* iextdefsym */
	put32_le(cmd + 20, n_extdef);           /* nextdefsym */
	put32_le(cmd + 24, n_local + n_extdef); /* iundefsym */
	put32_le(cmd + 28, n_undef);            /* nundefsym */
	cmd += DYSYMTAB_CMD_SIZE;

	/* 8. LC_LOAD_DYLINKER (MH_EXECUTE) or LC_ID_DYLIB (MH_DYLIB). */
	if (in->filetype == MACHO_EXECUTE) {
		uint32_t csz = dylinker_cmd_size(MACHO_DEFAULT_DYLINKER);
		put32_le(cmd + 0, MACHO_LC_LOAD_DYLINKER);
		put32_le(cmd + 4, csz);
		put32_le(cmd + 8, 12u);
		memcpy(cmd + 12, MACHO_DEFAULT_DYLINKER, sizeof(MACHO_DEFAULT_DYLINKER));
		cmd += csz;
	} else {
		cmd += write_dylib_cmd(cmd, MACHO_LC_ID_DYLIB, effective_install_name(in), 1u,
				       MACHO_VERSION(1, 0, 0), MACHO_VERSION(1, 0, 0));
	}

	/* 9. LC_UUID (populated deterministically after copying payloads). */
	put32_le(cmd + 0, MACHO_LC_UUID);
	put32_le(cmd + 4, UUID_CMD_SIZE);
	size_t uuid_off = (size_t)(cmd - buf) + 8;
	cmd += UUID_CMD_SIZE;

	/* 10. LC_BUILD_VERSION. */
	put32_le(cmd + 0, MACHO_LC_BUILD_VERSION);
	put32_le(cmd + 4, BUILD_VER_CMD_SIZE);
	put32_le(cmd + 8, MACHO_PLATFORM_MACOS);
	put32_le(cmd + 12, in->minos ? in->minos : MACHO_DEFAULT_MINOS);
	put32_le(cmd + 16, in->sdk ? in->sdk : MACHO_DEFAULT_SDK);
	put32_le(cmd + 20, 0u); /* ntools */
	cmd += BUILD_VER_CMD_SIZE;

	/* 11. LC_SOURCE_VERSION. */
	put32_le(cmd + 0, MACHO_LC_SOURCE_VERSION);
	put32_le(cmd + 4, SRC_VER_CMD_SIZE);
	put64_le(cmd + 8, 0ULL);
	cmd += SRC_VER_CMD_SIZE;

	/* 12. LC_MAIN (MH_EXECUTE only). */
	if (in->filetype == MACHO_EXECUTE) {
		put32_le(cmd + 0, MACHO_LC_MAIN);
		put32_le(cmd + 4, MAIN_CMD_SIZE);
		put64_le(cmd + 8, lay.entry_fileoff);
		put64_le(cmd + 16, in->stack_size);
		cmd += MAIN_CMD_SIZE;
	}

	/* 13. LC_LOAD_DYLIB for each dependency. */
	for (uint32_t i = 0; i < ndylibs; i++) {
		cmd += write_dylib_cmd(cmd, MACHO_LC_LOAD_DYLIB, dylibs[i], 2u,
				       MACHO_VERSION(1, 0, 0), MACHO_VERSION(1, 0, 0));
	}

	/* 14. LC_CODE_SIGNATURE (unless no_sign). */
	if (!in->no_sign) {
		put32_le(cmd + 0, MACHO_LC_CODE_SIGNATURE);
		put32_le(cmd + 4, LINKEDIT_CMD_SIZE);
		put32_le(cmd + 8, (uint32_t)sig_off);
		put32_le(cmd + 12, (uint32_t)sig_size);
		cmd += LINKEDIT_CMD_SIZE;
	}

	assert((size_t)(cmd - buf) == lay.headers_end);

	/* Copy section payloads and __LINKEDIT tables. */
	memcpy(buf + lay.text_fileoff, in->text, in->text_size);
	if (in->rodata_size > 0)
		memcpy(buf + lay.const_fileoff, in->rodata, in->rodata_size);
	if (in->data_size > 0)
		memcpy(buf + lay.data_fileoff, in->data, in->data_size);
	if (rebase_buf.len > 0)
		memcpy(buf + rebase_off, rebase_buf.data, rebase_buf.len);
	if (bind_buf.len > 0)
		memcpy(buf + bind_off, bind_buf.data, bind_buf.len);
	if (export_buf.len > 0)
		memcpy(buf + export_off, export_buf.data, export_buf.len);
	if (sym_buf.len > 0)
		memcpy(buf + sym_off, sym_buf.data, sym_buf.len);
	if (str_buf.len > 0)
		memcpy(buf + str_off, str_buf.data, str_buf.len);

	/* Deterministic RFC 4122 v5-shaped UUID derived from SHA-256 of image bytes. */
	uint8_t digest[SHA256_LEN];
	size_t hash_len = (size_t)(!in->no_sign ? sig_off : total_size);
	sha256(buf, hash_len, digest);
	digest[6] = (uint8_t)((digest[6] & 0x0fu) | 0x50u);
	digest[8] = (uint8_t)((digest[8] & 0x3fu) | 0x80u);
	memcpy(buf + uuid_off, digest, 16);

	/* Embed ad-hoc Apple Silicon code signature over [0 .. sig_off). */
	if (!in->no_sign) {
		uint64_t exec_flags =
		    (in->filetype == MACHO_EXECUTE) ? CS_EXECSEG_MAIN_BINARY : 0ULL;
		size_t written = 0;
		if (macho_sign_blob(buf, sig_off, 0, lay.text_seg_filesize, exec_flags, ident,
				    buf + sig_off, sig_size, &written) != 0) {
			if (err && errlen)
				snprintf(err, errlen, "failed to sign Mach-O image");
			return -1;
		}
		assert(written == sig_size);
	}

	if (layout_out)
		*layout_out = lay;
	*out = buf;
	*out_len = (size_t)total_size;
	return 0;
}

int macho_write_file(const char *path, const uint8_t *buf, size_t len, int executable, char *err,
		     size_t errlen)
{
	if (!path || !path[0] || !buf || len == 0) {
		if (err && errlen)
			snprintf(err, errlen, "invalid arguments to macho_write_file");
		return -1;
	}

	/* A target that is no regular file (-o /dev/null, a FIFO) is written as
	 * it is: there is no vnode to replace, and a sibling temporary file may
	 * not be creatable at all (/dev). On Windows the null device is NUL
	 * (Git for Windows' sh hands -o /dev/null over as nul), which stat
	 * does not report and which no file can be renamed onto. */
	struct stat st;
#if defined(_WIN32)
	int device = !strcmp(path, "/dev/null") || !_stricmp(path, "nul");
#else
	int device = 0;
#endif
	if (device || (stat(path, &st) == 0 && !S_ISREG(st.st_mode))) {
		FILE *fp = fopen(path, "wb");
		if (!fp) {
			if (err && errlen)
				snprintf(err, errlen, "cannot open '%s': %s", path, strerror(errno));
			return -1;
		}
		int ok = fwrite(buf, 1, len, fp) == len && fflush(fp) == 0;
		ok = (fclose(fp) == 0) && ok;
		if (!ok) {
			if (err && errlen)
				snprintf(err, errlen, "write failed on '%s': %s", path,
					 strerror(errno));
			return -1;
		}
		return 0;
	}

	arena a = {0};
	size_t path_len = strlen(path);
	static const char suffix[] = ".gyr_macho.tmp";
	char *tmp_path = arena_alloc(&a, path_len + sizeof(suffix));
	memcpy(tmp_path, path, path_len);
	memcpy(tmp_path + path_len, suffix, sizeof(suffix));

	FILE *fp = fopen(tmp_path, "wb");
	if (!fp) {
		if (err && errlen)
			snprintf(err, errlen, "cannot create '%s': %s", tmp_path, strerror(errno));
		arena_free(&a);
		return -1;
	}
	if (fwrite(buf, 1, len, fp) != len || fflush(fp) != 0) {
		if (err && errlen)
			snprintf(err, errlen, "write failed on '%s': %s", tmp_path,
				 strerror(errno));
		fclose(fp);
		remove(tmp_path);
		arena_free(&a);
		return -1;
	}
	if (fclose(fp) != 0) {
		if (err && errlen)
			snprintf(err, errlen, "close failed on '%s': %s", tmp_path,
				 strerror(errno));
		remove(tmp_path);
		arena_free(&a);
		return -1;
	}

#if !defined(_WIN32)
	if (chmod(tmp_path, executable ? 0755 : 0644) != 0) {
		if (err && errlen)
			snprintf(err, errlen, "chmod failed on '%s': %s", tmp_path,
				 strerror(errno));
		remove(tmp_path);
		arena_free(&a);
		return -1;
	}
#else
	(void)executable;
#endif

	if (rename(tmp_path, path) != 0) {
		if (err && errlen)
			snprintf(err, errlen, "rename '%s' -> '%s' failed: %s", tmp_path, path,
				 strerror(errno));
		remove(tmp_path);
		arena_free(&a);
		return -1;
	}

	arena_free(&a);
	return 0;
}

/* ---- the load commands read back (docs/host.md §10) ---- */

static uint64_t rdle(const uint8_t *p, unsigned n)
{
	uint64_t v = 0;
	for (unsigned i = n; i-- > 0;)
		v = v << 8 | p[i];
	return v;
}

static const char *lc_name(uint32_t cmd)
{
	switch (cmd) {
	case 0x2: return "LC_SYMTAB";
	case 0xb: return "LC_DYSYMTAB";
	case 0xc: return "LC_LOAD_DYLIB";
	case 0xd: return "LC_ID_DYLIB";
	case 0xe: return "LC_LOAD_DYLINKER";
	case 0x19: return "LC_SEGMENT_64";
	case 0x1b: return "LC_UUID";
	case 0x1d: return "LC_CODE_SIGNATURE";
	case 0x26: return "LC_FUNCTION_STARTS";
	case 0x29: return "LC_DATA_IN_CODE";
	case 0x2a: return "LC_SOURCE_VERSION";
	case 0x32: return "LC_BUILD_VERSION";
	case 0x80000022u: return "LC_DYLD_INFO_ONLY";
	case 0x80000028u: return "LC_MAIN";
	case 0x80000033u: return "LC_DYLD_EXPORTS_TRIE";
	case 0x80000034u: return "LC_DYLD_CHAINED_FIXUPS";
	default: return NULL;
	}
}

int macho_print_segments(const uint8_t *b, size_t n, FILE *out)
{
	if (n < 32 || rdle(b, 4) != 0xfeedfacfu) {
		fprintf(out, "not a 64-bit Mach-O file\n");
		return -1;
	}
	uint32_t ft = (uint32_t)rdle(b + 12, 4), ncmds = (uint32_t)rdle(b + 16, 4);
	uint32_t sizeofcmds = (uint32_t)rdle(b + 20, 4);
	if ((uint64_t)32 + sizeofcmds > n) {
		fprintf(out, "load commands outside the file\n");
		return -1;
	}
	fprintf(out, "Mach-O 64 %s, %s, %u load commands\n", rdle(b + 4, 4) == 0x0100000cu ? "arm64" : "?",
		ft == 2 ? "MH_EXECUTE" : ft == 6 ? "MH_DYLIB" : "?", (unsigned)ncmds);
	fprintf(out, "  %-12s %-18s %-10s %-10s %-10s %s\n", "segment", "vmaddr", "vmsize", "fileoff", "filesize",
		"prot");
	size_t off = 32, end = 32 + (size_t)sizeofcmds;
	char others[1024] = "";
	for (uint32_t i = 0; i < ncmds; i++) {
		if (off + 8 > end) {
			fprintf(out, "a load command runs past sizeofcmds\n");
			return -1;
		}
		uint32_t cmd = (uint32_t)rdle(b + off, 4), cs = (uint32_t)rdle(b + off + 4, 4);
		if (cs < 8 || off + cs > end) {
			fprintf(out, "a load command runs past sizeofcmds\n");
			return -1;
		}
		if (cmd == 0x19 && cs >= 72) {
			char name[17];
			memcpy(name, b + off + 8, 16);
			name[16] = '\0';
			uint32_t ip = (uint32_t)rdle(b + off + 60, 4);
			fprintf(out, "  %-12s 0x%016" PRIx64 " 0x%08" PRIx64 " 0x%08" PRIx64 " 0x%08" PRIx64 " %c%c%c\n",
				name, rdle(b + off + 24, 8), rdle(b + off + 32, 8), rdle(b + off + 40, 8),
				rdle(b + off + 48, 8), ip & 1 ? 'r' : '-', ip & 2 ? 'w' : '-', ip & 4 ? 'x' : '-');
		} else {
			const char *nm = lc_name(cmd);
			char hex[16];
			if (!nm) {
				snprintf(hex, sizeof hex, "0x%x", (unsigned)cmd);
				nm = hex;
			}
			size_t ol = strlen(others);
			snprintf(others + ol, sizeof others - ol, "%s%s", ol ? " " : "", nm);
		}
		off += cs;
	}
	fprintf(out, "  other load commands: %s\n", others[0] ? others : "none");
	return 0;
}

/* ---- what dyld reads, read back (docs/host.md §19.5) ---- */

#define PRINT_SEGS_MAX  16    /* LC_SEGMENT_64 commands a bind may name */
#define TRIE_STACK_MAX  64    /* export trie nodes pending at once */
#define TRIE_NAME_MAX   256   /* bytes of an exported name */

/* A ULEB128 at *p below end; *p past it. -1 when it runs out. */
static int rd_uleb(const uint8_t **p, const uint8_t *end, uint64_t *v)
{
	uint64_t r = 0;
	for (unsigned sh = 0; *p < end && sh < 64; sh += 7) {
		uint8_t c = *(*p)++;
		r |= (uint64_t)(c & 0x7f) << sh;
		if (!(c & 0x80)) {
			*v = r;
			return 0;
		}
	}
	return -1;
}

/* The rebases (the image's own addresses in its data, slid by dyld), when
 * there are any: their addresses, the first 64 of them. */
static int print_rebases(const uint8_t *b, const uint8_t *end, const uint64_t *segs, uint32_t nsegs,
			 FILE *out)
{
	const uint8_t *p = b;
	uint64_t seg = 0, off = 0, v = 0, times = 0, skip = 0;
	unsigned count = 0, nl = 0;
	uint64_t at[64];
	while (p < end) {
		uint8_t op = *p & 0xf0, imm = *p & 0x0f;
		p++;
		times = 0;
		skip = 0;
		switch (op) {
		case 0x00:   /* DONE */
			p = end;
			break;
		case 0x10:   /* SET_TYPE_IMM */
			break;
		case 0x20:   /* SET_SEGMENT_AND_OFFSET_ULEB */
			seg = imm;
			if (rd_uleb(&p, end, &off) != 0)
				return -1;
			break;
		case 0x30:   /* ADD_ADDR_ULEB */
			if (rd_uleb(&p, end, &v) != 0)
				return -1;
			off += v;
			break;
		case 0x40:   /* ADD_ADDR_IMM_SCALED */
			off += (uint64_t)imm * 8;
			break;
		case 0x50:   /* DO_REBASE_IMM_TIMES */
			times = imm;
			break;
		case 0x60:   /* DO_REBASE_ULEB_TIMES */
			if (rd_uleb(&p, end, &times) != 0)
				return -1;
			break;
		case 0x70:   /* DO_REBASE_ADD_ADDR_ULEB */
			times = 1;
			if (rd_uleb(&p, end, &skip) != 0)
				return -1;
			break;
		case 0x80:   /* DO_REBASE_ULEB_TIMES_SKIPPING_ULEB */
			if (rd_uleb(&p, end, &times) != 0 || rd_uleb(&p, end, &skip) != 0)
				return -1;
			break;
		default:
			return -1;
		}
		for (uint64_t k = 0; k < times && k < 4096; k++) {
			if (seg >= nsegs)
				return -1;
			if (nl < sizeof at / sizeof *at)
				at[nl++] = segs[seg] + off;
			count++;
			off += 8 + skip;
		}
	}
	if (!count)
		return 0;
	fprintf(out, "rebases: %u\n", count);
	for (unsigned i = 0; i < nl; i++)
		fprintf(out, "  0x%016" PRIx64 "\n", at[i]);
	if (count > nl)
		fprintf(out, "  … and %u more\n", count - nl);
	return 0;
}

static int print_binds(const uint8_t *b, const uint8_t *end, const uint64_t *segs, uint32_t nsegs,
		       FILE *out)
{
	const uint8_t *p = b;
	int64_t ord = 0;
	const char *sym = "?";
	uint64_t seg = 0, off = 0, v = 0, skip = 0;
	unsigned count = 0;
	char line[64][300];
	unsigned nl = 0;
	while (p < end) {
		uint8_t op = *p & 0xf0, imm = *p & 0x0f;
		p++;
		switch (op) {
		case 0x00:   /* DONE */
			p = end;
			break;
		case 0x10:
			ord = imm;
			break;
		case 0x20:
			if (rd_uleb(&p, end, &v) != 0)
				return -1;
			ord = (int64_t)v;
			break;
		case 0x30:   /* SPECIAL_IMM: 0, -1, -2 (flat), -3 */
			ord = imm ? (int64_t)(imm | ~(uint64_t)0x0f) : 0;
			break;
		case 0x40:
			sym = (const char *)p;
			while (p < end && *p)
				p++;
			if (p >= end)
				return -1;
			p++;
			break;
		case 0x50:
			break;
		case 0x60:   /* SET_ADDEND_SLEB */
			if (rd_uleb(&p, end, &v) != 0)
				return -1;
			break;
		case 0x70:
			seg = imm;
			if (rd_uleb(&p, end, &off) != 0)
				return -1;
			break;
		case 0x80:
			if (rd_uleb(&p, end, &v) != 0)
				return -1;
			off += v;
			break;
		case 0x90: case 0xa0: case 0xb0: case 0xc0: {
			uint64_t times = 1;
			skip = 0;
			if (op == 0xc0 && (rd_uleb(&p, end, &times) != 0 || rd_uleb(&p, end, &skip) != 0))
				return -1;
			for (uint64_t k = 0; k < times && k < 4096; k++) {
				if (seg >= nsegs)
					return -1;
				char ob[32];
				if (ord == -2)
					snprintf(ob, sizeof ob, "flat lookup");
				else if (ord <= 0)
					snprintf(ob, sizeof ob, "special %" PRId64, ord);
				else
					snprintf(ob, sizeof ob, "library %" PRId64, ord);
				if (nl < sizeof line / sizeof *line)
					snprintf(line[nl++], sizeof line[0], "  0x%016" PRIx64 " %s (%s)",
						 segs[seg] + off, sym, ob);
				count++;
				off += 8 + skip;
			}
			if (op == 0xa0) {
				if (rd_uleb(&p, end, &v) != 0)
					return -1;
				off += v;
			} else if (op == 0xb0) {
				off += (uint64_t)imm * 8;
			}
			break;
		}
		default:
			return -1;
		}
	}
	fprintf(out, "binds: %u\n", count);
	for (unsigned i = 0; i < nl; i++)
		fprintf(out, "%s\n", line[i]);
	if (count > nl)
		fprintf(out, "  … and %u more\n", count - nl);
	return 0;
}

static int cmp_export_line(const void *a, const void *b)
{
	return strcmp((const char *)a + 21, (const char *)b + 21);   /* past '  0x' and 16 digits */
}

/* The export trie's names, depth first: an explicit stack of nodes, each
 * with the name that leads to it, and no recursion. */
static int print_exports(const uint8_t *t, uint64_t size, uint64_t base, FILE *out)
{
	static struct {
		uint64_t node;
		char name[TRIE_NAME_MAX];
	} st[TRIE_STACK_MAX];
	static char names[64][TRIE_NAME_MAX + 32];
	unsigned n = 0, nn = 0, sp = 0;
	if (!size)
		return 0;
	st[sp].node = 0;
	st[sp++].name[0] = '\0';
	uint32_t visits = 0;
	while (sp) {
		sp--;
		uint64_t node = st[sp].node;
		char name[TRIE_NAME_MAX];
		memcpy(name, st[sp].name, sizeof name);
		if (node >= size || ++visits > 65536)
			return -1;
		const uint8_t *p = t + node, *end = t + size;
		uint64_t tsize;
		if (rd_uleb(&p, end, &tsize) != 0 || tsize > (uint64_t)(end - p))
			return -1;
		if (tsize) {
			const uint8_t *q = p;
			uint64_t flags, addr;
			if (rd_uleb(&q, end, &flags) != 0 || rd_uleb(&q, end, &addr) != 0)
				return -1;
			if (nn < sizeof names / sizeof *names)
				snprintf(names[nn++], sizeof names[0], "  0x%016" PRIx64 " %s", base + addr, name);
			n++;
		}
		p += tsize;
		if (p >= end)
			return -1;
		unsigned nch = *p++;
		size_t plen = strlen(name);
		for (unsigned c = 0; c < nch; c++) {
			const char *lab = (const char *)p;
			while (p < end && *p)
				p++;
			if (p >= end)
				return -1;
			size_t ll = (size_t)((const char *)p - lab);
			p++;
			uint64_t child;
			if (rd_uleb(&p, end, &child) != 0 || plen + ll >= TRIE_NAME_MAX || sp == TRIE_STACK_MAX)
				return -1;
			st[sp].node = child;
			memcpy(st[sp].name, name, plen);
			memcpy(st[sp].name + plen, lab, ll);
			st[sp++].name[plen + ll] = '\0';
		}
	}
	qsort(names, nn, sizeof names[0], cmp_export_line);
	fprintf(out, "exports: %u\n", n);
	for (unsigned i = 0; i < nn; i++)
		fprintf(out, "%s\n", names[i]);
	return 0;
}

int macho_print_dynamic(const uint8_t *b, size_t n, FILE *out)
{
	if (n < 32 || rdle(b, 4) != 0xfeedfacfu)
		return -1;
	uint32_t ncmds = (uint32_t)rdle(b + 16, 4), sizeofcmds = (uint32_t)rdle(b + 20, 4);
	if ((uint64_t)32 + sizeofcmds > n)
		return -1;
	uint64_t segs[PRINT_SEGS_MAX] = {0}, text_vm = 0;
	uint32_t nsegs = 0;
	uint64_t bind_off = 0, bind_size = 0, exp_off = 0, exp_size = 0, reb_off = 0, reb_size = 0;
	size_t off = 32, end = 32 + (size_t)sizeofcmds;
	fprintf(out, "dylibs:\n");
	for (uint32_t i = 0; i < ncmds && off + 8 <= end; i++) {
		uint32_t cmd = (uint32_t)rdle(b + off, 4), cs = (uint32_t)rdle(b + off + 4, 4);
		if (cs < 8 || off + cs > end)
			return -1;
		if (cmd == 0x19 && cs >= 72) {
			if (nsegs < PRINT_SEGS_MAX)
				segs[nsegs++] = rdle(b + off + 24, 8);
			if (!memcmp(b + off + 8, "__TEXT\0", 7))
				text_vm = rdle(b + off + 24, 8);
		} else if ((cmd == 0xc || cmd == 0xd) && cs >= 24) {
			uint32_t so = (uint32_t)rdle(b + off + 8, 4);
			if (so >= cs || !memchr(b + off + so, '\0', cs - so))
				return -1;
			fprintf(out, "  %s %s\n", cmd == 0xc ? "load" : "id  ", (const char *)b + off + so);
		} else if (cmd == 0x80000022u && cs >= 48) {
			reb_off = rdle(b + off + 8, 4);
			reb_size = rdle(b + off + 12, 4);
			bind_off = rdle(b + off + 16, 4);
			bind_size = rdle(b + off + 20, 4);
			exp_off = rdle(b + off + 40, 4);
			exp_size = rdle(b + off + 44, 4);
		}
		off += cs;
	}
	if (bind_off > n || bind_size > n - bind_off || exp_off > n || exp_size > n - exp_off ||
	    reb_off > n || reb_size > n - reb_off) {
		fprintf(out, "the dyld info is outside the file\n");
		return -1;
	}
	if (print_rebases(b + reb_off, b + reb_off + reb_size, segs, nsegs, out) != 0) {
		fprintf(out, "a rebase opcode that cannot be read\n");
		return -1;
	}
	if (print_binds(b + bind_off, b + bind_off + bind_size, segs, nsegs, out) != 0) {
		fprintf(out, "a bind opcode that cannot be read\n");
		return -1;
	}
	if (print_exports(b + exp_off, exp_size, text_vm, out) != 0) {
		fprintf(out, "an export trie that cannot be read\n");
		return -1;
	}
	return 0;
}
