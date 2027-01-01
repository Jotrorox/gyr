/* gyr build --lib's outputs (docs/export.md §2-§4): the object of a
 * library image as an ar archive (or alone), the C header that declares
 * its exports, and the summary. The object itself is the backend's
 * (thumb_object, src/thumb_lib.c); the writer elf_obj.c's; the types the
 * header spells are the type checker's. */

#include "export.h"

#include "a64.h"
#include "host.h"

#include "cabi.h"
#include "diag.h"
#include "elf.h"
#include "macho.h"
#include "manifest.h"
#include "rv32.h"
#include "sim_rv32.h"
#include "stack.h"
#include "thumb.h"
#include "types_impl.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* ---- text ------------------------------------------------------------------------ */

#if defined(__GNUC__)
__attribute__((format(printf, 2, 3)))
#endif
static void say(struct dbuf *b, const char *fmt, ...)
{
	char buf[1024];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	if ((size_t)n >= sizeof buf)
		n = sizeof buf - 1;
	for (int i = 0; i < n; i++)
		dbuf_byte(b, (uint8_t)buf[i]);
}

static const char *base_name(const char *path)
{
	const char *b = strrchr(path, '/');
#ifdef _WIN32
	const char *back = strrchr(path, '\\');
	if (back && (!b || back > b))
		b = back;
#endif
	return b ? b + 1 : path;
}

/* ---- C types (docs/export.md §4) ----------------------------------------------------- */

static const char *struct_name(const struct type *t)
{
	const struct node *sn = struct_node(t);
	return sn && sn->name ? sn->name : "?";
}

static int is_pointer(const struct type *t)
{
	return t->kind == TY_REF || t->kind == TY_PTR || (t->kind == TY_OPTION && t->a->kind == TY_REF);
}

/* The C type of t (not an array: a declarator's dimensions are decl's). */
static void ctype(struct dbuf *b, const struct type *t)
{
	switch (t->kind) {
	case TY_BOOL:
		say(b, "bool");
		return;
	case TY_FLOAT:
		say(b, "%s", t->bits == 64 ? "double" : "float");
		return;
	case TY_UNIT: case TY_NEVER:
		say(b, "void");
		return;
	case TY_INT:
		if (t->name && !strcmp(t->name, "usize"))
			say(b, "size_t");
		else if (t->name && !strcmp(t->name, "isize"))
			say(b, "ptrdiff_t");
		else
			say(b, "%sint%u_t", t->flags & INT_SIGNED ? "" : "u", t->bits);
		return;
	case TY_STRUCT:
		say(b, "%s", struct_name(t));
		return;
	case TY_OPTION:
		ctype(b, t->a);
		return;
	case TY_REF: case TY_PTR: {
		const struct type *p = t->a;
		while (p->kind == TY_ARRAY)   /* a pointer to an array: to its first element */
			p = p->a;
		int cnst = !(t->sub & REF_MUT);
		if (is_pointer(p)) {
			ctype(b, p);
			say(b, cnst ? " const *" : " *");
		} else {
			say(b, cnst ? "const " : "");
			ctype(b, p);
			say(b, " *");
		}
		return;
	}
	default:
		say(b, "void /* ? */");
		return;
	}
}

/* A declaration of name with type t: `uint8_t buf[4][2]`. */
static void decl(struct dbuf *b, const struct type *t, const char *name)
{
	const struct type *e = t;
	while (e->kind == TY_ARRAY)
		e = e->a;
	ctype(b, e);
	say(b, "%s%s", b->n && b->b[b->n - 1] == '*' ? "" : " ", name);
	for (e = t; e->kind == TY_ARRAY; e = e->a)
		say(b, "[%u]", e->len);
}

/* ---- the c structs a header declares ---------------------------------------------- */

struct structs {
	struct type *t[EXPORT_MAX_STRUCTS];
	uint32_t n;
	int full;
};

static int have(const struct structs *S, const struct type *t)
{
	for (uint32_t i = 0; i < S->n; i++)
		if (S->t[i] == t)
			return 1;
	return 0;
}

/* Every c struct t reaches, by-value fields' structs before their holder
 * (depth bounds the walk: a struct reaches itself only through a pointer,
 * which needs only the typedef). */
static void collect(struct structs *S, struct type *t, int byval, int depth)
{
	if (!t || depth > 64)
		return;
	switch (t->kind) {
	case TY_REF: case TY_PTR: case TY_OPTION:
		collect(S, t->a, 0, depth + 1);
		return;
	case TY_ARRAY:
		collect(S, t->a, byval, depth + 1);
		return;
	case TY_STRUCT: {
		if (have(S, t))
			return;
		if (type_layout(t) != 0)
			return;
		struct type *ft[64];
		uint32_t offs[64];
		uint32_t nf = type_fields(t, ft, offs, 64);
		/* by-value fields first; pointer fields after it is placed */
		for (uint32_t i = 0; i < nf; i++)
			if (!is_pointer(ft[i]))
				collect(S, ft[i], 1, depth + 1);
		if (have(S, t))
			return;
		if (S->n == EXPORT_MAX_STRUCTS) {
			S->full = 1;
			return;
		}
		S->t[S->n++] = t;
		for (uint32_t i = 0; i < nf; i++)
			if (is_pointer(ft[i]))
				collect(S, ft[i], 0, depth + 1);
		return;
	}
	default:
		return;
	}
}

static void struct_def(struct dbuf *b, struct type *t)
{
	const struct node *sn = struct_node(t);
	struct type *ft[64];
	uint32_t offs[64];
	uint32_t nf = type_fields(t, ft, offs, 64), k = 0;
	say(b, "struct %s {\n", struct_name(t));
	for (uint32_t i = 0; sn && i < sn->n && k < nf; i++) {
		if (sn->list[i]->kind != N_FIELD)
			continue;
		say(b, "\t");
		char nm[160];
		snprintf(nm, sizeof nm, "%s%s", sn->list[i]->name, cabi_c_keyword(sn->list[i]->name) ? "_" : "");
		decl(b, ft[k++], nm);
		say(b, ";\n");
	}
	say(b, "};\n");
}

static void struct_asserts(struct dbuf *b, struct type *t)
{
	const struct node *sn = struct_node(t);
	struct type *ft[64];
	uint32_t offs[64];
	uint32_t nf = type_fields(t, ft, offs, 64), k = 0;
	const char *n = struct_name(t);
	say(b, "_Static_assert(sizeof(%s) == %u && _Alignof(%s) == %u, \"%s as Gyr lays it out\");\n", n,
	    t->size, n, t->align, n);
	for (uint32_t i = 0; sn && i < sn->n && k < nf; i++) {
		if (sn->list[i]->kind != N_FIELD)
			continue;
		const char *f = sn->list[i]->name;
		const char *u = cabi_c_keyword(f) ? "_" : "";
		say(b, "_Static_assert(offsetof(%s, %s%s) == %u, \"%s.%s as Gyr lays it out\");\n", n, f, u,
		    offs[k++], n, f);
	}
}

/* ---- the header ------------------------------------------------------------------- */

static void prototype(struct dbuf *b, const struct ir_func *f)
{
	const struct node *fn = f->fn;
	const struct type *ft = f->decl ? f->decl->ty : NULL;
	ctype(b, ft->a);
	say(b, "%s%s(", b->b[b->n - 1] == '*' ? "" : " ", f->decl->name);
	uint32_t np = 0;
	for (uint32_t i = 0; i < ft->n; i++) {
		const struct type *t = ft->list[i];
		const char *pn = i < fn->n && fn->list[i]->name ? fn->list[i]->name : "arg";
		char nm[160];
		snprintf(nm, sizeof nm, "%s%s", pn, cabi_c_keyword(pn) ? "_" : "");
		if (np++)
			say(b, ", ");
		if (t->kind == TY_REF && t->a->kind == TY_ARRAY && t->a->sub == ARR_FROZEN) {
			/* a slice: two parameters (docs/cabi.md §2) */
			say(b, "%s", t->sub & REF_MUT ? "" : "const ");
			ctype(b, t->a->a);
			say(b, " *%s, size_t %s_len", nm, nm);
			continue;
		}
		ctype(b, t);
		say(b, "%s%s", b->b[b->n - 1] == '*' ? "" : " ", nm);
	}
	say(b, "%s);\n", np ? "" : "void");
}

/* What a header declares: the target's name, the exports in order with
 * their worst-case stacks (STACK_INF: unbounded; NULL: none known), and
 * the trap hook's reset, or NULL when the library has none. */
struct export_desc {
	const char *target;
	uint32_t n;
	const struct ir_func **fns;
	const uint64_t *depth;
	const char *trap_reset;
};

static void header(struct dbuf *b, const char *hname, const char *oname, const char *aname,
		   const char *root, const struct export_desc *e, int *full)
{
	char guard[256];
	size_t g = 0;
	g += (size_t)snprintf(guard, sizeof guard, "GYR_");
	for (const char *c = hname; *c && g + 1 < sizeof guard; c++)
		guard[g++] = (char)((*c >= 'a' && *c <= 'z') ? *c - 32
			: ((*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9')) ? *c : '_');
	guard[g] = 0;
	say(b, "/* %s: the C interface of %s", hname, oname);
	if (aname)
		say(b, " (%s)", aname);
	say(b, ", made by gyr build --lib\n * from %s for the %s (docs/toolchain.md). Do not edit. */\n",
	    root, e->target);
	say(b, "#ifndef %s\n#define %s\n\n", guard, guard);
	say(b, "#include <stdbool.h>\n#include <stddef.h>\n#include <stdint.h>\n\n");
	say(b, "#ifdef __cplusplus\nextern \"C\" {\n#endif\n\n");
	struct structs *S = arena_alloc(b->a, sizeof *S);
	memset(S, 0, sizeof *S);
	for (uint32_t k = 0; k < e->n; k++) {
		const struct ir_func *f = e->fns[k];
		const struct type *ft = f->decl->ty;
		for (uint32_t i = 0; i < ft->n; i++)
			collect(S, ft->list[i], 1, 0);
		collect(S, ft->a, 1, 0);
	}
	*full = S->full;
	for (uint32_t i = 0; i < S->n; i++)
		say(b, "typedef struct %s %s;\n", struct_name(S->t[i]), struct_name(S->t[i]));
	for (uint32_t i = 0; i < S->n; i++)
		struct_def(b, S->t[i]);
	if (S->n)
		say(b, "\n");
	for (uint32_t k = 0; k < e->n; k++) {
		const struct ir_func *f = e->fns[k];
		uint32_t line, col;
		diag_line_col(f->fn->nsp.file, f->fn->nsp.start, &line, &col);
		say(b, "/* %s:%u: ", base_name(diag_file(f->fn->nsp.file)->name), line);
		uint64_t d = e->depth ? e->depth[k] : STACK_INF;
		if (d == STACK_INF)
			say(b, "stack unbounded (a recursion without a bound) */\n");
		else
			say(b, "stack %llu bytes */\n", (unsigned long long)d);
		prototype(b, f);
	}
	if (e->trap_reset) {
		say(b, "\n/* A check of the Gyr code failed: code 1 overflow, 2 division by zero,\n"
		    " * 3 shift, 4 bounds, 5 unreachable, 6 cancelled, 7 unwrap; pc the address\n"
		    " * of the check. The library's own gyr_trap is weak and returns, and the\n"
		    " * library then resets the part (%s); define it to do\n"
		    " * otherwise. */\nvoid gyr_trap(uint32_t code, uint32_t pc);\n", e->trap_reset);
	}
	if (S->n) {
		say(b, "\n#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L\n");
		for (uint32_t i = 0; i < S->n; i++)
			struct_asserts(b, S->t[i]);
		say(b, "#endif\n");
	}
	say(b, "\n#ifdef __cplusplus\n}\n#endif\n#endif\n");
}

/* ---- the files ------------------------------------------------------------------- */

static int write_parts(const char *path, const struct dbuf *prefix, const uint8_t *bytes, size_t n)
{
	FILE *f = fopen(path, "wb");
	if (!f) {
		error_plain("cannot write '%s'", path);
		return -1;
	}
	int bad = prefix && fwrite(prefix->b, 1, prefix->n, f) != prefix->n;
	if (!bad)
		bad = fwrite(bytes, 1, n, f) != n;
	if (fclose(f) != 0 || bad) {
		error_plain("cannot write '%s'", path);
		return -1;
	}
	return 0;
}

static int write_file(const char *path, const uint8_t *bytes, uint32_t n)
{
	return write_parts(path, NULL, bytes, n);
}

int export_write(struct thumb_image *img, const char *out, FILE *report)
{
	arena a = {0};
	int rc = -1;
	size_t ol = strlen(out);
	int is_obj = ol > 2 && !strcmp(out + ol - 2, ".o");
	if (!is_obj && (ol < 2 || strcmp(out + ol - 2, ".a"))) {
		error_plain("build --lib: '%s' is neither an archive (libNAME.a) nor an object (NAME.o)", out);
		return -1;
	}
	/* NAME: the archive's base name without lib and .a, or the object's */
	const char *bn = base_name(out);
	size_t nl = strlen(bn) - 2;
	if (!is_obj && nl > 3 && !strncmp(bn, "lib", 3)) {
		bn += 3;
		nl -= 3;
	}
	char name[256], oname[300], hpath[4400], hname[300];
	snprintf(name, sizeof name, "%.*s", (int)nl, bn);
	snprintf(oname, sizeof oname, "%s.o", name);
	snprintf(hname, sizeof hname, "%s.h", name);
	snprintf(hpath, sizeof hpath, "%.*s%s", (int)(base_name(out) - out), out, hname);

	const struct ir_func *any = img->nexports ? img->fns[img->exports[0]].ir : NULL;
	const char *root = any && any->fn ? base_name(diag_file(any->fn->nsp.file)->name) : "?";
	struct obj_file o;
	struct dbuf ob = {&a, NULL, 0, 0}, ab = {&a, NULL, 0, 0}, hb = {&a, NULL, 0, 0};
	if ((img->rv ? rv32_object(img, &a, root, &o) : thumb_object(img, &a, root, &o)) != 0 ||
	    obj_encode(&o, &ob) != 0)
		goto done;
	const char *syms[EXPORT_MAX + 1];
	uint32_t nsyms = 0;
	for (uint32_t i = 0; i < o.nsyms && nsyms < EXPORT_MAX + 1; i++)
		if (o.syms[i].bind != ELF_STB_LOCAL && o.syms[i].sect)
			syms[nsyms++] = o.syms[i].name;
	int full = 0;
	const struct ir_func *efns[EXPORT_MAX + 1];
	uint64_t edepth[EXPORT_MAX + 1];
	for (uint32_t k = 0; k < img->nexports && k <= EXPORT_MAX; k++) {
		efns[k] = img->fns[img->exports[k]].ir;
		edepth[k] = img->stack ? img->stack->p[img->exports[k]].depth : STACK_INF;
	}
	struct export_desc e = {img->m->name, img->nexports, efns, edepth,
				!img->trap_hook ? NULL : img->rv ? "the manifest's RESET store"
								 : "AIRCR.SYSRESETREQ"};
	header(&hb, hname, oname, is_obj ? NULL : base_name(out), root, &e, &full);
	if (full) {
		error_plain("build --lib: the exports' signatures name more than EXPORT_MAX_STRUCTS = %d c "
			    "structs", EXPORT_MAX_STRUCTS);
		goto done;
	}
	if (is_obj) {
		if (write_file(out, ob.b, ob.n) != 0)
			goto done;
	} else {
		struct ar_member m = {oname, ob.b, ob.n, syms, nsyms};
		if (ar_encode(&a, &m, 1, &ab) != 0 || write_file(out, ab.b, ab.n) != 0)
			goto done;
	}
	if (write_file(hpath, hb.b, hb.n) != 0)
		goto done;

	/* the summary (docs/export.md §2) */
	if (img->rv)   /* docs/export.md §7 */
		fprintf(report, "%s: %s for the %s (%s, %s)\n", base_name(out), oname, img->m->name,
			img->m->riscv.isa.text, (img->rv & RV_E) ? "ilp32e" : "ilp32");
	else
		fprintf(report, "%s: %s for the %s (%s, soft-float AAPCS)\n", base_name(out), oname,
			img->m->name, img->v7em ? "ARMv7E-M" : img->v8m ? "ARMv8-M Main" : "ARMv6-M");
	fprintf(report, " ");
	for (uint32_t k = 0; k < o.nsects; k++)
		fprintf(report, " %s %u", o.sects[k].name, o.sects[k].size);
	fprintf(report, "\n%s: %u export%s\n", hname, img->nexports, img->nexports == 1 ? "" : "s");
	for (uint32_t k = 0; k < img->nexports; k++) {
		uint32_t part = img->exports[k];
		const struct ir_func *f = img->fns[part].ir;
		char ts[200];
		type_str(f->decl->ty, ts, sizeof ts);
		uint64_t d = img->stack ? img->stack->p[part].depth : STACK_INF;
		char sd[48];
		if (d == STACK_INF)
			snprintf(sd, sizeof sd, "stack unbounded");
		else
			snprintf(sd, sizeof sd, "stack %llu bytes", (unsigned long long)d);
		fprintf(report, "  %-18s %-28s %s\n", f->decl->name, ts, sd);
	}
	for (uint32_t i = 0; i < o.nsyms; i++)
		if (o.syms[i].bind == ELF_STB_GLOBAL && !o.syms[i].sect)
			fprintf(report, "  needs %s (extern \"C\", undefined in %s)\n", o.syms[i].name, oname);
	if (img->trap_hook)
		fprintf(report, "  gyr_trap: weak in %s, the default resets the part\n", oname);
	if (img->uses_fp)
		fprintf(report, "  uses the FPU, which the C program's startup turns on\n");
	rc = 0;
done:
	arena_free(&a);
	return rc;
}

/* Apple's linker expects a BSD archive with a __.SYMDEF index. A BSD
 * extended name follows its 60-byte header, padded to put the member's
 * contents on an 8-byte boundary. Dates and owners are deterministic. */
static void bsd_member(struct dbuf *b, const char *name, uint32_t size)
{
	uint32_t n = (((uint32_t)strlen(name) + 60u + 7u) & ~7u) - 60u;
	say(b, "#1/%-13u%-12s%-6s%-6s%-8s%-10u`\n%s", n, "0", "0", "0", "100644", n + size, name);
	while (b->n & 7u)
		dbuf_byte(b, 0);
}

/* All ranlib entries point to the one object's member header. Keep the
 * object bytes in the image arena and write them after this prefix. */
static void bsd_archive(struct dbuf *b, const char *oname, uint32_t size, const struct export_desc *e)
{
	struct dbuf names = {b->a, NULL, 0, 0};
	uint32_t *offset = arena_alloc(b->a, e->n * sizeof *offset);
	for (uint32_t i = 0; i < e->n; i++) {
		offset[i] = names.n;
		dbuf_byte(&names, '_');
		dbuf_str(&names, ir_csym(e->fns[i]));
	}
	while (names.n & 7u)
		dbuf_byte(&names, 0);
	uint32_t index_size = 8u + 8u * e->n + names.n;
	say(b, "!<arch>\n");
	bsd_member(b, "__.SYMDEF", index_size);
	uint32_t member = b->n + index_size;
	dbuf_u32(b, 8u * e->n);
	for (uint32_t i = 0; i < e->n; i++) {
		dbuf_u32(b, offset[i]);
		dbuf_u32(b, member);
	}
	dbuf_u32(b, names.n);
	for (uint32_t i = 0; i < names.n; i++)
		dbuf_byte(b, names.b[i]);
	bsd_member(b, oname, size);
}

/* gyr build --lib for an AArch64 host (docs/export.md §10): the object
 * the backend wrote (a Mach-O MH_OBJECT or an ELF64 ET_REL), NAME.h beside
 * it, and the summary. */
int export_write_host(const struct a64_image *img, const char *out, FILE *report)
{
	arena a = {0};
	int rc = -1;
	const char *bn = base_name(out);
	size_t ol = strlen(bn);
	int macho = img->host->image == HOST_IMAGE_MACHO64, pe = img->host->image == HOST_IMAGE_PE64;
	int archive = host_is_mobile(img->host) && ol > 2 && !strcmp(bn + ol - 2, ".a");
	const char *ext = img->is_shared ? (macho ? ".dylib" : pe ? ".dll" : ".so") : ".o";
	size_t el = strlen(ext);
	if (!archive && (ol <= el || strcmp(bn + ol - el, ext))) {
		if (host_is_mobile(img->host)) {
			error_plain("build --lib: for %s, -o names an object (NAME.o) or a static archive "
				    "(libNAME.a), got '%s'", img->host->name, out);
			return -1;
		}
		error_plain("build --lib: for a host, -o names an object (NAME.o), which the host's C "
			    "toolchain links, or a shared library (lib%s%s); '%s' is not one "
			    "(docs/toolchain.md)", "NAME", macho ? ".dylib" : pe ? ".dll" : ".so", out);
		return -1;
	}
	char name[256], hpath[4400], hname[300], oname[300];
	/* libcrc.so and libcrc.a both declare their exports in crc.h. */
	const char *stem = (img->is_shared || archive) && !strncmp(bn, "lib", 3) && ol > 3 + el ? bn + 3 : bn;
	snprintf(name, sizeof name, "%.*s", (int)(strlen(stem) - el), stem);
	snprintf(oname, sizeof oname, "%s.o", name);
	snprintf(hname, sizeof hname, "%s.h", name);
	snprintf(hpath, sizeof hpath, "%.*s%s", (int)(bn - out), out, hname);
	const struct ir_func *efns[EXPORT_MAX + 1];
	uint64_t edepth[EXPORT_MAX + 1];
	uint32_t n = 0;
	for (uint32_t i = 0; i < img->nfuncs && n <= EXPORT_MAX; i++)
		if (img->funcs[i].is_export && img->funcs[i].ir_fn) {
			efns[n] = img->funcs[i].ir_fn;
			edepth[n++] = img->funcs[i].depth;
		}
	if (!n) {
		error_plain("build --lib: the program exports no function: mark what C calls pub extern "
			    "\"C\" fn");
		return -1;
	}
	const char *root = efns[0]->fn ? base_name(diag_file(efns[0]->fn->nsp.file)->name) : "?";
	struct export_desc e = {img->host->name, n, efns, edepth, NULL};
	struct dbuf hb = {&a, NULL, 0, 0};
	int full = 0;
	header(&hb, hname, archive ? oname : bn, archive ? bn : NULL, root, &e, &full);
	if (full) {
		error_plain("build --lib: the exports' signatures name more than EXPORT_MAX_STRUCTS = %d c "
			    "structs", EXPORT_MAX_STRUCTS);
		goto done;
	}
	if (archive && !macho) {
		const char *syms[EXPORT_MAX];
		for (uint32_t i = 0; i < n; i++)
			syms[i] = ir_csym(efns[i]);
		struct ar_member m = {oname, img->bytes, (uint32_t)img->size, syms, n};
		struct dbuf ab = {&a, NULL, 0, 0};
		if (ar_encode(&a, &m, 1, &ab) != 0 || write_file(out, ab.b, ab.n) != 0)
			goto done;
	} else if (archive) {
		struct dbuf prefix = {&a, NULL, 0, 0};
		bsd_archive(&prefix, oname, (uint32_t)img->size, &e);
		if (write_parts(out, &prefix, img->bytes, img->size) != 0)
			goto done;
	} else if (img->is_shared && macho) {
		/* a fresh inode, so the kernel never sees a stale signature (docs/host.md §10) */
		char err[300];
		if (macho_write_file(out, img->bytes, img->size, 1, err, sizeof err) != 0) {
			error_plain("cannot write '%s': %s", out, err);
			goto done;
		}
	} else if (write_file(out, img->bytes, (uint32_t)img->size) != 0) {
		goto done;
	}
	if (write_file(hpath, hb.b, hb.n) != 0)
		goto done;
	if (img->is_shared && pe) {   /* docs/windows.md §3.4 */
		fprintf(report, "%s: a PE32+ DLL for the %s (Win64), exporting by name\n", bn,
			img->host->name);
		fprintf(report, "  text %zu rodata %zu data %zu bss %zu, %zu bytes\n", img->text_size,
			img->rodata_size, img->data_size, img->bss_size, img->size);
	} else if (img->is_shared) {
		fprintf(report, "%s: %s for the %s (AAPCS64%s), %s %s%s\n", bn,
			macho ? "a Mach-O MH_DYLIB" : "an ELF64 ET_DYN shared object", img->host->name,
			macho ? ", Apple's variant" : "", macho ? "install name" : "soname",
			img->soname ? img->soname : bn, macho ? ", signed ad hoc" : "");
		fprintf(report, "  text %zu rodata %zu data %zu bss %zu, %zu bytes\n", img->text_size,
			img->rodata_size, img->data_size, img->bss_size, img->size);
	} else {
		const char *abi = img->host->arch == HOST_ARCH_X86_64 ? "System V AMD64" :
				  macho ? "AAPCS64, Apple's variant" : "AAPCS64";
		fprintf(report, "%s: %s%s for the %s (%s)\n", bn, archive ? "a static archive of " : "",
			macho ? "a Mach-O MH_OBJECT" : "an ELF64 ET_REL object", img->host->name, abi);
		fprintf(report, "  text %zu rodata %zu data %zu bss %zu, %u relocations\n", img->text_size,
			img->rodata_size, img->data_size, img->bss_size, img->nrelocs);
	}
	fprintf(report, "%s: %u export%s\n", hname, n, n == 1 ? "" : "s");
	for (uint32_t k = 0; k < n; k++) {
		char ts[200], sd[48];
		type_str(efns[k]->decl->ty, ts, sizeof ts);
		if (edepth[k] == STACK_INF)
			snprintf(sd, sizeof sd, "stack unbounded");
		else
			snprintf(sd, sizeof sd, "stack %llu bytes", (unsigned long long)edepth[k]);
		fprintf(report, "  %-18s %-28s %s\n", efns[k]->decl->name, ts, sd);
	}
	for (uint32_t i = 0; i < img->nimports && !img->is_shared; i++)
		fprintf(report, "  needs %s (undefined in %s: %s)\n", img->imports[i], bn,
			macho ? "libSystem's, or the C program's" : "the C program's");
	if (img->ds_region)   /* docs/export.md §11.3 */
		fprintf(report, "  the first call of an export reserves the data stacks: %llu bytes of "
			"address space\n", (unsigned long long)img->ds_region);
	if (img->ntraps)
		fprintf(report, "  a failed check ends the process as an image's does (docs/toolchain.md"
			")\n");
	rc = 0;
done:
	arena_free(&a);
	return rc;
}
