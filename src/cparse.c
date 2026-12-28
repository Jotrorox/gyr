/* The declaration parser of the bundled C parser (docs/cparse.md §3-§6).
 *
 * Reads the preprocessor's tokens (src/cpp.c) as a list of C11 external
 * declarations and records what they declare in the table of cparse.h,
 * with the layout of every struct and union on the target's ABI. Nothing
 * here is fatal: a declaration the parser does not understand is skipped
 * to its end and listed with the reason. Recursion is bounded by
 * CPARSE_MAX_DEPTH, counted in p->depth and in every type's depth. */

#include "cparse.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

enum kw {
	K_NONE, K_VOID, K_CHAR, K_SHORT, K_INT, K_LONG, K_FLOAT, K_DOUBLE, K_SIGNED, K_UNSIGNED, K_BOOL,
	K_COMPLEX, K_STRUCT, K_UNION, K_ENUM, K_TYPEDEF, K_EXTERN, K_STATIC, K_AUTO, K_REGISTER, K_THREAD,
	K_CONST, K_VOLATILE, K_RESTRICT, K_ATOMIC, K_INLINE, K_NORETURN, K_ALIGNAS, K_ALIGNOF, K_SIZEOF,
	K_STATIC_ASSERT, K_ATTRIBUTE, K_EXTENSION, K_ASM, K_TYPEOF, K_INT128, K_VALIST, K_OFFSETOF,
	K_PRAGMA, K_GENERIC, K_FLOATN,
};

static const struct {
	const char *name;
	uint8_t kw;
} keywords[] = {
	{"void", K_VOID}, {"char", K_CHAR}, {"short", K_SHORT}, {"int", K_INT}, {"long", K_LONG},
	{"float", K_FLOAT}, {"double", K_DOUBLE}, {"signed", K_SIGNED}, {"__signed__", K_SIGNED},
	{"__signed", K_SIGNED}, {"unsigned", K_UNSIGNED}, {"_Bool", K_BOOL}, {"_Complex", K_COMPLEX},
	{"__complex__", K_COMPLEX}, {"struct", K_STRUCT}, {"union", K_UNION}, {"enum", K_ENUM},
	{"typedef", K_TYPEDEF}, {"extern", K_EXTERN}, {"static", K_STATIC}, {"auto", K_AUTO},
	{"register", K_REGISTER}, {"_Thread_local", K_THREAD}, {"__thread", K_THREAD}, {"const", K_CONST},
	{"__const", K_CONST}, {"__const__", K_CONST}, {"volatile", K_VOLATILE}, {"__volatile", K_VOLATILE},
	{"__volatile__", K_VOLATILE}, {"restrict", K_RESTRICT}, {"__restrict", K_RESTRICT},
	{"__restrict__", K_RESTRICT}, {"_Atomic", K_ATOMIC}, {"inline", K_INLINE}, {"__inline", K_INLINE},
	{"__inline__", K_INLINE}, {"_Noreturn", K_NORETURN}, {"_Alignas", K_ALIGNAS},
	{"_Alignof", K_ALIGNOF}, {"__alignof__", K_ALIGNOF}, {"__alignof", K_ALIGNOF}, {"sizeof", K_SIZEOF},
	{"_Static_assert", K_STATIC_ASSERT}, {"__attribute__", K_ATTRIBUTE}, {"__attribute", K_ATTRIBUTE},
	{"__extension__", K_EXTENSION}, {"__asm__", K_ASM}, {"__asm", K_ASM}, {"asm", K_ASM},
	{"__typeof__", K_TYPEOF}, {"__typeof", K_TYPEOF}, {"typeof", K_TYPEOF}, {"__int128", K_INT128},
	{"__int128_t", K_INT128}, {"__uint128_t", K_INT128}, {"__builtin_va_list", K_VALIST},
	{"__builtin_offsetof", K_OFFSETOF}, {"_Pragma", K_PRAGMA}, {"_Generic", K_GENERIC},
	{"_Float16", K_FLOATN}, {"_Float32", K_FLOATN}, {"_Float64", K_FLOATN}, {"_Float128", K_FLOATN},
	{"__float128", K_FLOATN}, {"__fp16", K_FLOATN},
};

enum { SY_KEYWORD, SY_TYPEDEF, SY_FUNC, SY_VAR, SY_ENUMCONST };

struct sym {
	const char *name;
	uint8_t kind;
	const struct ctype *type;
	int64_t value;                 /* SY_KEYWORD: enum kw; SY_ENUMCONST: its value */
	struct sym *next;
};

struct tag {
	const char *name;
	struct ctype *type;
	struct tag *next;
};

#define SYM_BUCKETS 4096

struct attrs {
	uint8_t packed, noreturn, mode;
	uint32_t aligned;
};

struct declspec {
	const struct ctype *type;
	uint8_t storage;               /* 0 or K_TYPEDEF, K_EXTERN, K_STATIC, K_AUTO, K_REGISTER */
	uint8_t flags;                 /* CDF_INLINE, CDF_NORETURN, CDF_THREAD */
	struct attrs at;
};

struct parser {
	struct cparse *t;
	struct cpp *pp;
	const struct ctok *tok;
	uint32_t n, i;
	int depth;
	uint8_t depth_reported;
	const char *why;               /* why the declaration being parsed is skipped */
	struct sym *syms[SYM_BUCKETS];
	struct tag *tags[SYM_BUCKETS];
	const struct ctype *basic[CT__NBASIC];
	int linkage_depth;             /* extern "C" { open */
	int in_macro;                  /* evaluating a macro's expansion: no tables change */
};

/* ---- the ABIs --------------------------------------------------------------- */

#define SZ(c, s, i, l, ll, f, d, ld, p) \
	{[CT_BOOL] = 1, [CT_CHAR] = c, [CT_SCHAR] = c, [CT_UCHAR] = c, [CT_SHORT] = s, [CT_USHORT] = s, \
	 [CT_INT] = i, [CT_UINT] = i, [CT_LONG] = l, [CT_ULONG] = l, [CT_LLONG] = ll, [CT_ULLONG] = ll, \
	 [CT_FLOAT] = f, [CT_DOUBLE] = d, [CT_LDOUBLE] = ld, [CT_VALIST] = p}

static const struct cabi abis[] = {
	/* The model without a target: ILP32, every type aligned to its size. */
	{"ilp32", SZ(1, 2, 4, 4, 8, 4, 8, 8, 4), SZ(1, 2, 4, 4, 8, 4, 8, 8, 4), 4, 4, 1, 0, 0,
	 CT_SHORT, CT_INT, CT_LLONG, CT_UINT, CT_INT, CT_INT, CT_INT, ""},
	/* avr-gcc: int is 16 bits, nothing is aligned, double is float. */
	{"avr", SZ(1, 2, 2, 4, 8, 4, 4, 8, 2), SZ(1, 1, 1, 1, 1, 1, 1, 1, 1), 2, 1, 1, 0, 0,
	 CT_INT, CT_LONG, CT_LLONG, CT_UINT, CT_INT, CT_INT, CT_INT, "#define __AVR__ 1\n"},
	/* AAPCS32 as arm-none-eabi-gcc has it: char unsigned, enums short. */
	{"arm", SZ(1, 2, 4, 4, 8, 4, 8, 8, 4), SZ(1, 2, 4, 4, 8, 4, 8, 8, 4), 4, 4, 0, 1, 1,
	 CT_SHORT, CT_LONG, CT_LLONG, CT_UINT, CT_INT, CT_INT, CT_UINT,
	 "#define __arm__ 1\n#define __thumb__ 1\n#define __ARM_EABI__ 1\n#define __ARMEL__ 1\n"},
	/* The RISC-V psABI's ILP32 (and ILP32E, whose types are the same). */
	{"rv32", SZ(1, 2, 4, 4, 8, 4, 8, 16, 4), SZ(1, 2, 4, 4, 8, 4, 8, 16, 4), 4, 4, 0, 0, 0,
	 CT_SHORT, CT_LONG, CT_LLONG, CT_UINT, CT_INT, CT_INT, CT_INT,
	 "#define __riscv 1\n#define __riscv_xlen 32\n"},
	/* WebAssembly C ABI: ILP32, signed char, 128-bit long double. */
	{"wasm32", SZ(1, 2, 4, 4, 8, 4, 8, 16, 4), SZ(1, 2, 4, 4, 8, 4, 8, 16, 4), 4, 4, 1, 0, 0,
	 CT_SHORT, CT_INT, CT_LLONG, CT_ULONG, CT_LONG, CT_LONG, CT_INT,
	 "#define __wasm__ 1\n#define __wasm32__ 1\n#define __wasm_bulk_memory__ 1\n"
	 "#define __wasm_sign_ext__ 1\n#define __wasm_multivalue__ 1\n#define __wasm_nontrapping_fptoint__ 1\n"},
	/* Generic 64-bit LP64 model: long and pointers are 64 bits. */
	{"lp64", SZ(1, 2, 4, 8, 8, 4, 8, 16, 8), SZ(1, 2, 4, 8, 8, 4, 8, 16, 8), 8, 8, 1, 0, 0,
	 CT_SHORT, CT_INT, CT_LONG, CT_ULONG, CT_LONG, CT_LONG, CT_INT,
	 "#define __LP64__ 1\n"},
	/* AAPCS64 (Linux): char unsigned, LP64. */
	{"aarch64", SZ(1, 2, 4, 8, 8, 4, 8, 16, 8), SZ(1, 2, 4, 8, 8, 4, 8, 16, 8), 8, 8, 0, 0, 0,
	 CT_SHORT, CT_INT, CT_LONG, CT_ULONG, CT_LONG, CT_LONG, CT_INT,
	 "#define __aarch64__ 1\n#define __AARCH64EL__ 1\n#define __LP64__ 1\n"},
	/* Apple arm64: char is signed, long double is double and int64_t
	 * is long long, including in the iOS Simulator. */
	{"darwin-aarch64", SZ(1, 2, 4, 8, 8, 4, 8, 8, 8), SZ(1, 2, 4, 8, 8, 4, 8, 8, 8), 8, 8, 1, 0, 0,
	 CT_SHORT, CT_INT, CT_LLONG, CT_ULONG, CT_LONG, CT_LONG, CT_INT,
	 "#define __aarch64__ 1\n#define __arm64__ 1\n#define __AARCH64EL__ 1\n#define __LP64__ 1\n"
	 "#define __APPLE__ 1\n#define __MACH__ 1\n#define __arm64 1\n#define __ARM_ARCH 8\n#define __ARM_NEON 1\n"},
	/* System V AMD64 ABI (Linux/BSD/macOS x86_64): char signed, LP64. */
	{"sysv64", SZ(1, 2, 4, 8, 8, 4, 8, 16, 8), SZ(1, 2, 4, 8, 8, 4, 8, 16, 8), 8, 8, 1, 0, 0,
	 CT_SHORT, CT_INT, CT_LONG, CT_ULONG, CT_LONG, CT_LONG, CT_INT,
	 "#define __x86_64__ 1\n#define __LP64__ 1\n"},
	/* Microsoft x64 LLP64 ABI: long is 32 bits, long long and pointers are 64 bits. */
	{"win64", SZ(1, 2, 4, 4, 8, 4, 8, 8, 8), SZ(1, 2, 4, 4, 8, 4, 8, 8, 8), 8, 8, 1, 0, 0,
	 CT_SHORT, CT_INT, CT_LLONG, CT_ULLONG, CT_LLONG, CT_LLONG, CT_USHORT,
	 "#define _WIN64 1\n#define _M_X64 1\n"},
};

const struct cabi *cabi_find(const char *name)
{
	for (size_t i = 0; i < sizeof abis / sizeof abis[0]; i++)
		if (!strcmp(abis[i].name, name))
			return &abis[i];
	return NULL;
}

const struct cabi *cabi_default(void)
{
	return &abis[0];
}

const struct cabi *cabi_of_arch(const char *arch)
{
	if (!strncmp(arch, "Avr", 3))
		return cabi_find("avr");
	if (!strncmp(arch, "Arm", 3))
		return cabi_find("arm");
	if (!strncmp(arch, "Rv32", 4) || !strncmp(arch, "Riscv32", 7))
		return cabi_find("rv32");
	if (!strcmp(arch, "AArch64"))
		return cabi_find("aarch64");
	if (!strcmp(arch, "X86_64"))
		return cabi_find("sysv64");
	if (!strcmp(arch, "Wasm32"))
		return cabi_find("wasm32");
	return NULL;
}

void cabi_wasm_defines(const char *host, int scalar, char *buf, size_t cap)
{
	snprintf(buf, cap, "%s%s", !strcmp(host, "wasm32-wasi") ? "#define __wasi__ 1\n" : "",
		 scalar ? "" : "#define __wasm_simd128__ 1\n");
}

void cabi_arch_defines(const char *arch, char *buf, size_t cap)
{
	buf[0] = 0;
	if (!strcmp(arch, "ArmV6m"))
		snprintf(buf, cap, "#define __ARM_ARCH 6\n#define __ARM_ARCH_6M__ 1\n");
	else if (!strcmp(arch, "ArmV7em"))
		snprintf(buf, cap, "#define __ARM_ARCH 7\n#define __ARM_ARCH_7EM__ 1\n");
	else if (!strcmp(arch, "ArmV8mMain"))
		snprintf(buf, cap, "#define __ARM_ARCH 8\n#define __ARM_ARCH_8M_MAIN__ 1\n");
	else if (!strcmp(arch, "ArmV8mBase"))
		snprintf(buf, cap, "#define __ARM_ARCH 8\n#define __ARM_ARCH_8M_BASE__ 1\n");
	else if (!strncmp(arch, "Avr", 3) && arch[3] >= '0' && arch[3] <= '9')
		snprintf(buf, cap, "#define __AVR_ARCH__ %.3s\n", arch + 3);
	else if (!strncmp(arch, "Rv32", 4))
		snprintf(buf, cap, "%s%s%s%s", strchr(arch + 4, 'e') ? "#define __riscv_32e 1\n" : "",
			 strchr(arch + 4, 'm') ? "#define __riscv_mul 1\n#define __riscv_div 1\n" : "",
			 strchr(arch + 4, 'a') ? "#define __riscv_atomic 1\n" : "",
			 strchr(arch + 4, 'c') ? "#define __riscv_compressed 1\n" : "");
	else if (!strcmp(arch, "AArch64"))
		snprintf(buf, cap, "#define __ARM_ARCH 8\n#define __ARM_NEON 1\n");
	else if (!strcmp(arch, "X86_64"))
		snprintf(buf, cap, "#define __amd64__ 1\n");
}

static const char *const kind_names[CT__NBASIC] = {
	[CT_VOID] = "void", [CT_BOOL] = "_Bool", [CT_CHAR] = "char", [CT_SCHAR] = "signed char",
	[CT_UCHAR] = "unsigned char", [CT_SHORT] = "short", [CT_USHORT] = "unsigned short",
	[CT_INT] = "int", [CT_UINT] = "unsigned int", [CT_LONG] = "long", [CT_ULONG] = "unsigned long",
	[CT_LLONG] = "long long", [CT_ULLONG] = "unsigned long long", [CT_FLOAT] = "float",
	[CT_DOUBLE] = "double", [CT_LDOUBLE] = "long double", [CT_VALIST] = "__builtin_va_list",
};

const char *ctype_kind_name(int kind)
{
	return kind >= 0 && kind < CT__NBASIC ? kind_names[kind] : "?";
}

/* ---- failing ---------------------------------------------------------------- */

static int fail(struct parser *p, const char *fmt, ...) DIAG_PRINTF(2, 3);
static int fail(struct parser *p, const char *fmt, ...)
{
	if (!p->why) {
		char msg[240];
		va_list ap;
		va_start(ap, fmt);
		vsnprintf(msg, sizeof msg, fmt, ap);
		va_end(ap);
		p->why = intern_cstr(&p->t->names, msg);
	}
	return 0;
}

static const struct ctok *cur(const struct parser *p)
{
	return &p->tok[p->i < p->n ? p->i : p->n];
}

static int is_punct(const struct parser *p, int punct)
{
	const struct ctok *t = cur(p);
	return t->kind == TK_PUNCT && t->punct == punct;
}

static int accept(struct parser *p, int punct)
{
	if (!is_punct(p, punct))
		return 0;
	p->i++;
	return 1;
}

/* "before 'x'", or "at the end". */
static const char *where(const struct ctok *t, char *buf, size_t cap)
{
	if (t->kind == TK_EOF)
		snprintf(buf, cap, "at the end");
	else
		snprintf(buf, cap, "before '%.60s'", t->text);
	return buf;
}

static int expect(struct parser *p, int punct, const char *what)
{
	char w[80];
	if (accept(p, punct))
		return 1;
	return fail(p, "expected %s %s", what, where(cur(p), w, sizeof w));
}

/* Nesting one level deeper: 0 (an error naming the limit, once per
 * declaration) when that passes CPARSE_MAX_DEPTH. */
static int enter(struct parser *p)
{
	if (p->depth >= CPARSE_MAX_DEPTH) {
		if (!p->depth_reported && !p->in_macro)
			error_at(cur(p)->sp, "declaration nested deeper than CPARSE_MAX_DEPTH = %d",
				 CPARSE_MAX_DEPTH);
		p->depth_reported = 1;
		return fail(p, "nested deeper than CPARSE_MAX_DEPTH = %d", CPARSE_MAX_DEPTH);
	}
	p->depth++;
	return 1;
}

/* ---- symbols ---------------------------------------------------------------- */

static uint32_t name_hash(const char *name)
{
	return (uint32_t)(((uintptr_t)name >> 3) * 2654435761u) % SYM_BUCKETS;
}

static struct sym *sym_find(const struct parser *p, const char *name)
{
	for (struct sym *s = p->syms[name_hash(name)]; s; s = s->next)
		if (s->name == name)
			return s;
	return NULL;
}

static struct sym *sym_add(struct parser *p, const char *name, int kind, const struct ctype *type)
{
	struct sym *s = arena_alloc(&p->t->mem, sizeof *s);
	uint32_t h = name_hash(name);
	s->name = name;
	s->kind = (uint8_t)kind;
	s->type = type;
	s->next = p->syms[h];
	p->syms[h] = s;
	return s;
}

static int kw_of(const struct parser *p, const struct ctok *t)
{
	if (t->kind != TK_IDENT)
		return K_NONE;
	const struct sym *s = sym_find(p, t->text);
	return s && s->kind == SY_KEYWORD ? (int)s->value : K_NONE;
}

static int kw(const struct parser *p)
{
	return kw_of(p, cur(p));
}

static const struct sym *typedef_at(const struct parser *p, const struct ctok *t)
{
	if (t->kind != TK_IDENT)
		return NULL;
	const struct sym *s = sym_find(p, t->text);
	return s && s->kind == SY_TYPEDEF ? s : NULL;
}

/* ---- types ------------------------------------------------------------------ */

static struct ctype *type_new(struct parser *p, int kind, const struct ctype *base)
{
	struct ctype *ty = arena_alloc(&p->t->mem, sizeof *ty);
	ty->kind = (uint8_t)kind;
	ty->base = base;
	ty->depth = (uint8_t)(base ? base->depth + 1 : 1);
	return ty;
}

/* A type one derivation above base; NULL (failed) past the depth limit. */
static struct ctype *derive(struct parser *p, int kind, const struct ctype *base)
{
	if (base->depth >= CPARSE_MAX_DEPTH) {
		fail(p, "type nested deeper than CPARSE_MAX_DEPTH = %d", CPARSE_MAX_DEPTH);
		return NULL;
	}
	return type_new(p, kind, base);
}

static const struct ctype *qualified(struct parser *p, const struct ctype *ty, unsigned quals,
				     uint32_t align)
{
	if ((ty->quals | quals) == ty->quals && align <= ty->align)
		return ty;
	struct ctype *q = arena_alloc(&p->t->mem, sizeof *q);
	*q = *ty;
	q->quals |= (uint8_t)quals;
	if (align > q->align)
		q->align = align;
	return q;
}

const struct ctype *ctype_resolve(const struct ctype *ty)
{
	while (ty && ty->kind == CT_TYPEDEF)
		ty = ty->base;
	return ty;
}

static int is_integer_kind(int k)
{
	return k >= CT_BOOL && k <= CT_ULLONG;
}

static int kind_unsigned(const struct cabi *abi, int k)
{
	return k == CT_BOOL || k == CT_UCHAR || k == CT_USHORT || k == CT_UINT || k == CT_ULONG ||
	       k == CT_ULLONG || (k == CT_CHAR && !abi->char_signed);
}

int ctype_layout(const struct cparse *t, const struct ctype *ty, uint64_t *size, uint32_t *align)
{
	uint32_t over = 0;
	uint64_t s = 0;
	uint32_t a = 1;
	while (ty->kind == CT_TYPEDEF) {
		if (ty->align > over)
			over = ty->align;
		ty = ty->base;
	}
	if (ty->align > over)
		over = ty->align;
	if (ty->kind == CT_VOID || ty->kind == CT_FUNC)
		return -1;
	if (ty->kind < CT__NBASIC) {
		s = t->abi->size[ty->kind];
		a = t->abi->align[ty->kind];
	} else if (ty->kind == CT_PTR) {
		s = t->abi->ptr_size;
		a = t->abi->ptr_align;
	} else if (ty->kind == CT_ARRAY) {
		if (ty->incomplete || ctype_layout(t, ty->base, &s, &a) != 0)
			return -1;
		if (s && ty->count > CPARSE_MAX_SIZE / s)
			return -1;
		s *= ty->count;
	} else if (ty->kind == CT_ENUM) {
		if (!ty->en->complete)
			return -1;
		s = t->abi->size[ty->en->underlying];
		a = t->abi->align[ty->en->underlying];
	} else {
		if (!ty->rec->laid_out)
			return -1;
		s = ty->rec->size;
		a = ty->rec->align;
	}
	*size = s;
	*align = over > a ? over : a;
	return 0;
}

static int types_equal(const struct ctype *a, const struct ctype *b)
{
	unsigned qa = 0, qb = 0;
	for (; a->kind == CT_TYPEDEF; a = a->base)
		qa |= a->quals;
	for (; b->kind == CT_TYPEDEF; b = b->base)
		qb |= b->quals;
	if (a->kind != b->kind || (qa | a->quals) != (qb | b->quals))
		return 0;
	switch (a->kind) {
	case CT_PTR:
		return types_equal(a->base, b->base);
	case CT_ARRAY:
		return (a->incomplete || b->incomplete || a->count == b->count) && types_equal(a->base, b->base);
	case CT_FUNC:
		if (!types_equal(a->base, b->base))
			return 0;
		if (a->noproto || b->noproto)
			return 1;
		if (a->nparams != b->nparams || a->variadic != b->variadic)
			return 0;
		for (uint32_t i = 0; i < a->nparams; i++)
			if (!types_equal(a->params[i].type, b->params[i].type))
				return 0;
		return 1;
	case CT_STRUCT: case CT_UNION:
		return a->rec == b->rec;
	case CT_ENUM:
		return a->en == b->en;
	default:
		return 1;
	}
}

/* ---- the tables ------------------------------------------------------------- */

static struct c_decl *add_decl(struct parser *p, int kind, const char *name, const struct ctype *type,
			      const struct ctok *at)
{
	struct cparse *t = p->t;
	if (t->ndecls == t->decls_cap) {
		uint32_t cap = t->decls_cap ? t->decls_cap * 2 : 64;
		struct c_decl *nd = arena_alloc(&t->mem, (size_t)cap * sizeof *nd);
		if (t->ndecls)
			memcpy(nd, t->decls, (size_t)t->ndecls * sizeof *nd);
		t->decls = nd;
		t->decls_cap = cap;
	}
	struct c_decl *d = &t->decls[t->ndecls++];
	memset(d, 0, sizeof *d);
	d->kind = (uint8_t)kind;
	d->name = name;
	d->type = type;
	d->sp = at->sp;
	d->builtin = (at->flags & TF_BUILTIN) != 0;
	return d;
}

static void add_skip(struct parser *p, span sp, int builtin, const char *what, const char *why)
{
	struct cparse *t = p->t;
	if (t->nskips == t->skips_cap) {
		uint32_t cap = t->skips_cap ? t->skips_cap * 2 : 32;
		struct cskip *ns = arena_alloc(&t->mem, (size_t)cap * sizeof *ns);
		if (t->nskips)
			memcpy(ns, t->skips, (size_t)t->nskips * sizeof *ns);
		t->skips = ns;
		t->skips_cap = cap;
	}
	struct cskip *s = &t->skips[t->nskips++];
	s->sp = sp;
	s->builtin = (uint8_t)builtin;
	s->what = what;
	s->why = why ? why : "not understood";
}

const struct c_decl *cparse_find(const struct cparse *t, const char *name, int kind)
{
	for (uint32_t i = 0; i < t->ndecls; i++)
		if (t->decls[i].name && (kind < 0 || t->decls[i].kind == kind) && !strcmp(t->decls[i].name, name))
			return &t->decls[i];
	return NULL;
}

/* ---- balanced skipping ---------------------------------------------------------- */

/* Past the group that opens at the current token ( (, [ or { ): 1, or 0
 * when the tokens end first. Brackets of the three kinds are matched
 * together, as a C compiler would. */
static int skip_group(struct parser *p)
{
	uint32_t depth = 0;
	for (; p->i < p->n; p->i++) {
		const struct ctok *t = &p->tok[p->i];
		if (t->kind != TK_PUNCT)
			continue;
		if (t->punct == '(' || t->punct == '[' || t->punct == '{') {
			depth++;
		} else if (t->punct == ')' || t->punct == ']' || t->punct == '}') {
			if (depth <= 1) {
				p->i++;
				return depth == 1;
			}
			depth--;
		}
	}
	return fail(p, "unbalanced brackets");
}

/* ---- constant expressions (C11 6.6) --------------------------------------------- */

struct cval {
	uint64_t v;
	uint8_t kind;              /* CT_INT .. CT_ULLONG */
	const struct ctype *ptr;   /* not NULL: an integer cast to this pointer type, an address */
};

static unsigned kind_bits(const struct parser *p, int kind)
{
	return p->t->abi->size[kind] * 8u;
}

/* v as a value of that kind: truncated and sign-extended to 64 bits. */
static uint64_t wrap(const struct parser *p, uint64_t v, int kind)
{
	unsigned bits = kind_bits(p, kind);
	if (kind == CT_BOOL)
		return v != 0;
	if (bits >= 64)
		return v;
	v &= ((uint64_t)1 << bits) - 1;
	if (!kind_unsigned(p->t->abi, kind) && (v >> (bits - 1)))
		v |= ~(((uint64_t)1 << bits) - 1);
	return v;
}

/* The integer promotions (C11 6.3.1.1). */
static int promote(const struct parser *p, int kind)
{
	const struct cabi *abi = p->t->abi;
	if (kind >= CT_INT)
		return kind;
	if (abi->size[kind] == abi->size[CT_INT] && kind_unsigned(abi, kind))
		return CT_UINT;
	return CT_INT;
}

/* The usual arithmetic conversions (C11 6.3.1.8) of two promoted kinds. */
static int common_kind(const struct parser *p, int a, int b)
{
	const struct cabi *abi = p->t->abi;
	if (a == b)
		return a;
	int ua = kind_unsigned(abi, a), ub = kind_unsigned(abi, b);
	if (ua == ub)
		return a > b ? a : b;
	int u = ua ? a : b, s = ua ? b : a;
	if (u > s)   /* the kinds are ordered by rank, the unsigned of a pair above the signed */
		return u;
	if (abi->size[s] > abi->size[u])
		return s;
	return s + 1;
}

static struct cval cv(const struct parser *p, uint64_t v, int kind)
{
	return (struct cval){wrap(p, v, kind), (uint8_t)kind, NULL};
}

static const struct ctype *type_name(struct parser *p);
static int const_expr(struct parser *p, struct cval *out, int ev);
static int cast_expr(struct parser *p, struct cval *out, int ev);

/* Whether the token starts a type name. */
static int starts_type(const struct parser *p, const struct ctok *t)
{
	switch (kw_of(p, t)) {
	case K_VOID: case K_CHAR: case K_SHORT: case K_INT: case K_LONG: case K_FLOAT: case K_DOUBLE:
	case K_SIGNED: case K_UNSIGNED: case K_BOOL: case K_COMPLEX: case K_STRUCT: case K_UNION:
	case K_ENUM: case K_CONST: case K_VOLATILE: case K_RESTRICT: case K_ATOMIC: case K_TYPEOF:
	case K_INT128: case K_VALIST: case K_ATTRIBUTE: case K_EXTENSION: case K_FLOATN: case K_ALIGNAS:
		return 1;
	default:
		return typedef_at(p, t) != NULL;
	}
}

/* The integer kind a value of type ty has in an expression; -1 when ty is
 * no integer type. */
static int int_kind_of(const struct ctype *ty)
{
	ty = ctype_resolve(ty);
	if (ty->kind == CT_ENUM)
		return ty->en->complete ? ty->en->underlying : -1;
	return is_integer_kind(ty->kind) ? ty->kind : -1;
}

/* The member of that name, or of an anonymous struct or union inside
 * (C11 6.7.2.1p13); *base the offset of the record it is found in. */
static const struct cfield *find_member(const struct crecord *rec, const char *name, uint64_t *base, int depth)
{
	if (depth >= CPARSE_MAX_DEPTH)
		return NULL;
	for (uint32_t i = 0; i < rec->nfields; i++) {
		const struct cfield *f = &rec->fields[i];
		if (f->name == name)
			return f;
		if (f->name || f->bit_width >= 0)
			continue;
		const struct ctype *rt = ctype_resolve(f->type);
		uint64_t inner = 0;
		const struct cfield *got = rt->rec ? find_member(rt->rec, name, &inner, depth + 1) : NULL;
		if (got) {
			*base += f->offset + inner;
			return got;
		}
	}
	return NULL;
}

/* __builtin_offsetof(type, member-designator) after its '('. */
static int offsetof_expr(struct parser *p, struct cval *out)
{
	const struct ctype *ty = type_name(p);
	if (!ty || !expect(p, ',', "','"))
		return 0;
	uint64_t off = 0;
	for (int first = 1;; first = 0) {
		if (!first && accept(p, '[')) {
			struct cval idx;
			uint64_t es = 0;
			uint32_t ea = 0;
			const struct ctype *r = ctype_resolve(ty);
			if (!const_expr(p, &idx, 1) || !expect(p, ']', "']'"))
				return 0;
			if (r->kind != CT_ARRAY || ctype_layout(p->t, r->base, &es, &ea) != 0)
				return fail(p, "offsetof indexes what is no array");
			off += es * idx.v;
			ty = r->base;
			continue;
		}
		if (!first && !accept(p, '.'))
			break;
		const struct ctok *m = cur(p);
		const struct ctype *r = ctype_resolve(ty);
		if (m->kind != TK_IDENT)
			return fail(p, "offsetof needs a member name");
		if ((r->kind != CT_STRUCT && r->kind != CT_UNION) || !r->rec->laid_out)
			return fail(p, "offsetof of a type that is no complete struct or union");
		p->i++;
		uint64_t base = 0;
		const struct cfield *found = find_member(r->rec, m->text, &base, 0);
		if (!found)
			return fail(p, "offsetof: no member '%s'", m->text);
		if (found->bit_width >= 0)
			return fail(p, "offsetof of bit-field '%s'", m->text);
		off += base + found->offset;
		ty = found->type;
	}
	if (!expect(p, ')', "')'"))
		return 0;
	*out = cv(p, off, p->t->abi->size_t_);
	return 1;
}

static int primary_expr(struct parser *p, struct cval *out, int ev)
{
	const struct ctok *t = cur(p);
	const struct cabi *abi = p->t->abi;
	if (t->kind == TK_NUMBER) {
		int kind = CT_INT;
		uint64_t v = 0;
		int r = cnum_int(abi, t->text, &v, &kind);
		if (r == -1)
			return fail(p, "'%s' is not an integer constant", t->text);
		if (r == -2)
			return fail(p, "integer constant '%s' is too large", t->text);
		p->i++;
		*out = cv(p, v, kind);
		return 1;
	}
	if (t->kind == TK_CHAR) {
		int64_t v = 0;
		if (cchar_value(abi, t->text, &v) != 0)
			return fail(p, "malformed character constant %s", t->text);
		p->i++;
		*out = cv(p, (uint64_t)v, CT_INT);
		return 1;
	}
	if (t->kind == TK_PUNCT && t->punct == '(') {
		p->i++;
		if (!const_expr(p, out, ev))
			return 0;
		return expect(p, ')', "')'");
	}
	if (t->kind == TK_IDENT) {
		int k = kw_of(p, t);
		if (k == K_SIZEOF || k == K_ALIGNOF) {
			const struct ctype *ty = NULL;
			uint64_t size = 0;
			uint32_t align = 0;
			p->i++;
			if (is_punct(p, '(') && starts_type(p, &p->tok[p->i + 1 < p->n ? p->i + 1 : p->n])) {
				p->i++;
				ty = type_name(p);
				if (!ty || !expect(p, ')', "')'"))
					return 0;
			} else {
				/* sizeof of an expression: only of a declared object */
				int paren = accept(p, '(');
				const struct ctok *id = cur(p);
				const struct sym *s = id->kind == TK_IDENT ? sym_find(p, id->text) : NULL;
				if (!s || s->kind != SY_VAR)
					return fail(p, "sizeof of an expression");
				p->i++;
				if (paren && !expect(p, ')', "')'"))
					return 0;
				ty = s->type;
			}
			if (ctype_layout(p->t, ty, &size, &align) != 0)
				return fail(p, "%s of an incomplete type", k == K_SIZEOF ? "sizeof" : "_Alignof");
			*out = cv(p, k == K_SIZEOF ? size : align, abi->size_t_);
			return 1;
		}
		if (k == K_OFFSETOF) {
			p->i++;
			if (!expect(p, '(', "'('"))
				return 0;
			return offsetof_expr(p, out);
		}
		const struct sym *s = sym_find(p, t->text);
		if (s && s->kind == SY_ENUMCONST) {
			int kind = CT_INT;
			unsigned ib = kind_bits(p, CT_INT);
			if (s->value < -((int64_t)1 << (ib - 1)) || s->value >= ((int64_t)1 << (ib - 1)))
				kind = s->value >= 0 && s->value < ((int64_t)1 << ib) ? CT_UINT : CT_LLONG;
			p->i++;
			*out = cv(p, (uint64_t)s->value, kind);
			return 1;
		}
		return fail(p, "'%s' is not a constant", t->text);
	}
	if (t->kind == TK_STRING)
		return fail(p, "a string where an integer constant is expected");
	char w[80];
	return fail(p, "expected a constant expression %s", where(t, w, sizeof w));
}

/* Arithmetic takes integers: an address is no operand. */
static int is_int(struct parser *p, const struct cval *v)
{
	return v->ptr ? fail(p, "arithmetic on an address") : 1;
}

static int cast_expr(struct parser *p, struct cval *out, int ev)
{
	if (!enter(p))
		return 0;
	int ok = 0;
	const struct ctok *t = cur(p);
	if (t->kind == TK_PUNCT && t->punct == '(' && starts_type(p, &p->tok[p->i + 1 < p->n ? p->i + 1 : p->n])) {
		p->i++;
		const struct ctype *ty = type_name(p);
		if (ty && expect(p, ')', "')'")) {
			int kind = int_kind_of(ty);
			int to_ptr = ctype_resolve(ty)->kind == CT_PTR;
			if (is_punct(p, '{'))
				fail(p, "a compound literal is not a constant");
			else if (kind < 0 && !to_ptr)
				fail(p, "a cast to a type that is neither an integer nor a pointer");
			else if (cast_expr(p, out, ev)) {
				if (to_ptr) {
					/* an address: (T *)0x40000000. It stays one until cast back */
					*out = cv(p, out->v, p->t->abi->intptr + 1);
					out->ptr = ty;
				} else {
					/* the cast's type, not promoted: (unsigned char)1 is one */
					*out = cv(p, out->v, kind);
				}
				ok = 1;
			}
		}
	} else if (t->kind == TK_PUNCT && (t->punct == '+' || t->punct == '-' || t->punct == '~' || t->punct == '!')) {
		p->i++;
		if (cast_expr(p, out, ev) && is_int(p, out)) {
			out->kind = (uint8_t)promote(p, out->kind);
			if (t->punct == '-')
				*out = cv(p, 0 - out->v, out->kind);
			else if (t->punct == '~')
				*out = cv(p, ~out->v, out->kind);
			else if (t->punct == '!')
				*out = cv(p, out->v == 0, CT_INT);
			ok = 1;
		}
	} else if (kw_of(p, t) == K_EXTENSION) {
		p->i++;
		ok = cast_expr(p, out, ev);
	} else {
		ok = primary_expr(p, out, ev);
	}
	p->depth--;
	return ok;
}

static int binary_prec(int op)
{
	switch (op) {
	case '*': case '/': case '%': return 10;
	case '+': case '-': return 9;
	case P_SHL: case P_SHR: return 8;
	case '<': case '>': case P_LE: case P_GE: return 7;
	case P_EQ: case P_NE: return 6;
	case '&': return 5;
	case '^': return 4;
	case '|': return 3;
	case P_ANDAND: return 2;
	case P_OROR: return 1;
	default: return 0;
	}
}

static int binary_expr(struct parser *p, struct cval *out, int min, int ev)
{
	struct cval a, b;
	if (!cast_expr(p, &a, ev))
		return 0;
	for (;;) {
		const struct ctok *t = cur(p);
		int op = t->kind == TK_PUNCT ? t->punct : 0, prec = binary_prec(op);
		if (prec == 0 || prec < min)
			break;
		if (!is_int(p, &a))
			return 0;
		p->i++;
		if (op == P_ANDAND || op == P_OROR) {
			int decided = op == P_ANDAND ? a.v == 0 : a.v != 0;
			if (!binary_expr(p, &b, prec + 1, ev && !decided) || !is_int(p, &b))
				return 0;
			a = cv(p, op == P_ANDAND ? (a.v && b.v) : (a.v || b.v), CT_INT);
			continue;
		}
		if (!binary_expr(p, &b, prec + 1, ev) || !is_int(p, &b))
			return 0;
		const struct cabi *abi = p->t->abi;
		a.kind = (uint8_t)promote(p, a.kind);
		b.kind = (uint8_t)promote(p, b.kind);
		if (op == P_SHL || op == P_SHR) {
			unsigned bits = kind_bits(p, a.kind);
			int neg = !kind_unsigned(abi, a.kind) && (int64_t)a.v < 0;
			if (b.v >= bits)
				a.v = op == P_SHR && neg ? UINT64_MAX : 0;
			else if (op == P_SHL)
				a.v <<= b.v;
			else
				a.v = neg ? ~(~a.v >> b.v) : a.v >> b.v;
			a = cv(p, a.v, a.kind);
			continue;
		}
		int k = common_kind(p, a.kind, b.kind), uns = kind_unsigned(abi, k);
		uint64_t x = wrap(p, a.v, k), y = wrap(p, b.v, k), r = 0;
		int64_t sx = (int64_t)x, sy = (int64_t)y;
		int rk = k;
		switch (op) {
		case '*': r = x * y; break;
		case '+': r = x + y; break;
		case '-': r = x - y; break;
		case '/': case '%':
			if (y == 0) {
				if (ev)
					return fail(p, "division by zero in a constant expression");
			} else if (uns) {
				r = op == '/' ? x / y : x % y;
			} else if (sy == -1) {
				r = op == '/' ? 0 - x : 0;
			} else {
				r = (uint64_t)(op == '/' ? sx / sy : sx % sy);
			}
			break;
		case '<': r = uns ? x < y : sx < sy; rk = CT_INT; break;
		case '>': r = uns ? x > y : sx > sy; rk = CT_INT; break;
		case P_LE: r = uns ? x <= y : sx <= sy; rk = CT_INT; break;
		case P_GE: r = uns ? x >= y : sx >= sy; rk = CT_INT; break;
		case P_EQ: r = x == y; rk = CT_INT; break;
		case P_NE: r = x != y; rk = CT_INT; break;
		case '&': r = x & y; break;
		case '^': r = x ^ y; break;
		case '|': r = x | y; break;
		}
		a = cv(p, r, rk);
	}
	*out = a;
	return 1;
}

/* conditional-expression: what C11 6.6 calls a constant expression. */
static int const_expr(struct parser *p, struct cval *out, int ev)
{
	struct cval c, a, b;
	if (!binary_expr(p, &c, 1, ev))
		return 0;
	if (!is_punct(p, '?')) {
		*out = c;
		return 1;
	}
	if (!is_int(p, &c) || !enter(p))
		return 0;
	p->i++;
	int ok = const_expr(p, &a, ev && c.v != 0) && expect(p, ':', "':'") && const_expr(p, &b, ev && c.v == 0);
	p->depth--;
	if (!ok || !is_int(p, &a) || !is_int(p, &b))
		return 0;
	int k = common_kind(p, promote(p, a.kind), promote(p, b.kind));
	*out = cv(p, c.v ? a.v : b.v, k);
	return 1;
}

/* A constant expression that is a count: not negative, below the limit. */
static int const_count(struct parser *p, uint64_t *out, const char *what)
{
	struct cval v;
	if (!const_expr(p, &v, 1) || !is_int(p, &v))
		return 0;
	if (!kind_unsigned(p->t->abi, v.kind) && (int64_t)v.v < 0)
		return fail(p, "%s is negative", what);
	if (v.v > CPARSE_MAX_SIZE)
		return fail(p, "%s is more than CPARSE_MAX_SIZE", what);
	*out = v.v;
	return 1;
}

/* ---- attributes ----------------------------------------------------------------- */

/* Any number of __attribute__((...)) at the current token; __extension__
 * and asm labels among them are passed over. */
static int attributes(struct parser *p, struct attrs *at)
{
	for (;;) {
		int k = kw(p);
		if (k == K_EXTENSION) {
			p->i++;
			continue;
		}
		if (k == K_ASM) {
			p->i++;
			while (kw(p) == K_VOLATILE || kw(p) == K_INLINE)
				p->i++;
			if (!is_punct(p, '('))
				return fail(p, "expected '(' after asm");
			if (!skip_group(p))
				return 0;
			continue;
		}
		if (k != K_ATTRIBUTE)
			return 1;
		p->i++;
		if (!is_punct(p, '(') || p->i + 1 >= p->n || p->tok[p->i + 1].kind != TK_PUNCT ||
		    p->tok[p->i + 1].punct != '(')
			return fail(p, "expected '((' after __attribute__");
		uint32_t start = p->i;
		if (!skip_group(p))
			return 0;
		uint32_t end = p->i;
		/* the attributes that change a layout, at the top level of the list */
		uint32_t depth = 0;
		for (uint32_t i = start; i < end; i++) {
			const struct ctok *t = &p->tok[i];
			if (t->kind == TK_PUNCT && (t->punct == '(' || t->punct == '[' || t->punct == '{'))
				depth++;
			else if (t->kind == TK_PUNCT && (t->punct == ')' || t->punct == ']' || t->punct == '}'))
				depth--;
			if (depth != 2 || t->kind != TK_IDENT)
				continue;
			const char *a = t->text;
			int prev_sep = p->tok[i - 1].kind == TK_PUNCT && (p->tok[i - 1].punct == '(' || p->tok[i - 1].punct == ',');
			if (!prev_sep)
				continue;
			if (!strcmp(a, "packed") || !strcmp(a, "__packed__")) {
				at->packed = 1;
			} else if (!strcmp(a, "noreturn") || !strcmp(a, "__noreturn__")) {
				at->noreturn = 1;
			} else if (!strcmp(a, "mode") || !strcmp(a, "__mode__") || !strcmp(a, "vector_size") ||
				   !strcmp(a, "__vector_size__")) {
				at->mode = 1;
			} else if (!strcmp(a, "aligned") || !strcmp(a, "__aligned__")) {
				uint64_t v = p->t->abi->align[CT_LDOUBLE];   /* aligned alone: the largest */
				if (p->tok[i + 1].kind == TK_PUNCT && p->tok[i + 1].punct == '(') {
					uint32_t save = p->i;
					p->i = i + 2;
					int ok = const_count(p, &v, "the alignment") && is_punct(p, ')');
					p->i = save;
					if (!ok)
						return fail(p, "the aligned attribute needs a constant");
				}
				if (v == 0 || (v & (v - 1)) || v > 0x10000000)
					return fail(p, "the alignment is not a power of two");
				if (v > at->aligned)
					at->aligned = (uint32_t)v;
			}
		}
	}
}

/* _Alignas(type) or _Alignas(constant), after the keyword. */
static int alignas_spec(struct parser *p, struct attrs *at)
{
	uint64_t v = 0;
	if (!expect(p, '(', "'('"))
		return 0;
	if (starts_type(p, cur(p))) {
		const struct ctype *ty = type_name(p);
		uint64_t size = 0;
		uint32_t align = 0;
		if (!ty)
			return 0;
		if (ctype_layout(p->t, ty, &size, &align) != 0)
			return fail(p, "_Alignas of an incomplete type");
		v = align;
	} else if (!const_count(p, &v, "the alignment")) {
		return 0;
	}
	if (v & (v - 1) || v > 0x10000000)
		return fail(p, "the alignment is not a power of two");
	if (v > at->aligned)
		at->aligned = (uint32_t)v;
	return expect(p, ')', "')'");
}

/* ---- structs, unions, enums --------------------------------------------------- */

static struct tag *tag_find(const struct parser *p, const char *name)
{
	for (struct tag *g = p->tags[name_hash(name)]; g; g = g->next)
		if (g->name == name)
			return g;
	return NULL;
}

static uint64_t round_up(uint64_t v, uint64_t a)
{
	return a ? (v + a - 1) / a * a : v;
}

struct fvec {
	struct cfield *v;
	uint32_t n, cap;
};

static struct cfield *field_push(struct parser *p, struct fvec *fv)
{
	if (fv->n == fv->cap) {
		uint32_t cap = fv->cap ? fv->cap * 2 : 8;
		struct cfield *nv = arena_alloc(&p->t->mem, (size_t)cap * sizeof *nv);
		if (fv->n)
			memcpy(nv, fv->v, (size_t)fv->n * sizeof *nv);
		fv->v = nv;
		fv->cap = cap;
	}
	memset(&fv->v[fv->n], 0, sizeof fv->v[0]);
	fv->v[fv->n].bit_width = -1;
	return &fv->v[fv->n++];
}

/* Per-field facts the layout needs beside the type. */
struct fextra {
	uint8_t packed;
	uint32_t aligned;
};

/* The layout of a record on the target's ABI (docs/cparse.md §4.2). */
static int layout_record(struct parser *p, struct crecord *r, const struct fextra *fx, uint32_t pack,
			 uint32_t aligned)
{
	const struct cabi *abi = p->t->abi;
	uint64_t bitpos = 0, maxbits = 0;
	uint32_t align = 1;
	for (uint32_t i = 0; i < r->nfields; i++) {
		struct cfield *f = &r->fields[i];
		uint64_t s = 0;
		uint32_t a = 1;
		const struct ctype *rt = ctype_resolve(f->type);
		int flexible = rt->kind == CT_ARRAY && rt->incomplete;
		if (flexible) {
			if (r->is_union || i + 1 != r->nfields)
				return fail(p, "member '%s' is an array without a size", f->name ? f->name : "");
			if (ctype_layout(p->t, rt->base, &s, &a) != 0)
				return fail(p, "member '%s' has an incomplete type", f->name ? f->name : "");
			s = 0;
		} else if (ctype_layout(p->t, f->type, &s, &a) != 0) {
			return fail(p, "member '%s' has an incomplete type", f->name ? f->name : "");
		}
		int packed = r->packed || fx[i].packed;
		if (r->is_union)
			bitpos = 0;
		if (f->bit_width >= 0) {
			uint64_t w = (uint64_t)f->bit_width;
			uint32_t ua = pack && pack < a ? pack : a;   /* the unit's alignment */
			if (w == 0) {
				/* C11 6.7.2.1p12: the next field starts a new unit */
				bitpos = round_up(bitpos, (uint64_t)ua * 8);
				if (abi->anon_bitfield_align && ua > align)
					align = ua;
				f->bit_offset = bitpos;
				f->offset = bitpos / 8;
			} else {
				if (packed)
					ua = 1;
				/* GCC, PCC_BITFIELD_TYPE_MATTERS: a field does not cross a
				 * boundary of its declared type's alignment unless packed */
				if (!packed && bitpos % ((uint64_t)ua * 8) + w > s * 8)
					bitpos = round_up(bitpos, (uint64_t)ua * 8);
				f->bit_offset = bitpos;
				f->offset = bitpos / 8;
				bitpos += w;
				if ((f->name || abi->anon_bitfield_align) && ua > align)
					align = ua;
			}
		} else {
			if (packed)
				a = 1;
			if (pack && pack < a)
				a = pack;
			if (fx[i].aligned > a)
				a = fx[i].aligned;
			uint64_t off = round_up((bitpos + 7) / 8, a);
			f->offset = off;
			bitpos = (off + s) * 8;
			if (a > align)
				align = a;
		}
		if (bitpos > maxbits)
			maxbits = bitpos;
		if (maxbits / 8 > CPARSE_MAX_SIZE)
			return fail(p, "the %s is larger than CPARSE_MAX_SIZE", r->is_union ? "union" : "struct");
	}
	if (aligned > align)
		align = aligned;
	r->align = align;
	r->size = round_up((maxbits + 7) / 8, align);
	r->laid_out = 1;
	return 1;
}

static const struct ctype *declarator(struct parser *p, const struct ctype *base, const struct ctok **name,
				      int abstract_ok);
static int declspec(struct parser *p, struct declspec *ds);
static int static_assert_decl(struct parser *p);

/* struct or union, after the keyword. */
static const struct ctype *record_spec(struct parser *p, int is_union, struct attrs *outer)
{
	struct attrs at = {0};
	const struct ctok *kwtok = &p->tok[p->i - 1];
	if (!attributes(p, &at))
		return NULL;
	const struct ctok *name = NULL;
	if (cur(p)->kind == TK_IDENT && kw(p) == K_NONE) {
		name = cur(p);
		p->i++;
	}
	if (!attributes(p, &at))
		return NULL;
	struct ctype *ty = NULL;
	struct tag *g = name ? tag_find(p, name->text) : NULL;
	int kind = is_union ? CT_UNION : CT_STRUCT;
	if (g) {
		if (g->type->kind != kind) {
			fail(p, "'%s' is declared as another kind of tag", name->text);
			return NULL;
		}
		ty = g->type;
	} else {
		if (!name && !is_punct(p, '{')) {
			fail(p, "expected a tag or '{' after %s", is_union ? "union" : "struct");
			return NULL;
		}
		ty = type_new(p, kind, NULL);
		ty->rec = arena_alloc(&p->t->mem, sizeof *ty->rec);
		ty->rec->is_union = (uint8_t)is_union;
		ty->rec->name = name ? name->text : NULL;
		ty->rec->sp = name ? name->sp : kwtok->sp;
		ty->rec->id = name ? 0 : ++p->t->nrecords;
		if (name && !p->in_macro) {
			uint32_t h = name_hash(name->text);
			g = arena_alloc(&p->t->mem, sizeof *g);
			g->name = name->text;
			g->type = ty;
			g->next = p->tags[h];
			p->tags[h] = g;
		}
	}
	if (!is_punct(p, '{'))
		return ty;
	struct crecord *r = ty->rec;
	const struct ctok *open = cur(p);
	uint32_t pack = cpp_pack_at(p->pp, p->i);
	if (r->complete || r->nfields == UINT32_MAX) {
		fail(p, "%s '%s' is defined twice", is_union ? "union" : "struct", r->name ? r->name : "");
		return NULL;
	}
	if (p->in_macro) {
		fail(p, "a type is defined in a macro");
		return NULL;
	}
	if (!enter(p))
		return NULL;
	p->i++;
	struct fvec fv = {0};
	struct fextra *fx = NULL;
	uint32_t fx_cap = 0;
	int ok = 1;
	r->nfields = UINT32_MAX;   /* being defined: a definition inside is a second one */
	while (ok && !is_punct(p, '}')) {
		if (cur(p)->kind == TK_EOF) {
			ok = fail(p, "the %s has no '}'", is_union ? "union" : "struct");
			break;
		}
		if (accept(p, ';'))
			continue;
		if (kw(p) == K_STATIC_ASSERT) {
			ok = static_assert_decl(p);
			continue;
		}
		struct declspec ds;
		if (!declspec(p, &ds)) {
			ok = 0;
			break;
		}
		if (ds.storage || ds.flags) {
			ok = fail(p, "a storage class in a member declaration");
			break;
		}
		for (int first = 1; ok; first = 0) {
			struct attrs fa = ds.at;
			const struct ctok *fname = NULL;
			const struct ctype *fty = ds.type;
			int64_t width = -1;
			ok = attributes(p, &fa);
			if (!ok)
				break;
			if (first && is_punct(p, ';')) {
				/* C11 6.7.2.1p13: an anonymous struct or union; anything
				 * else declares no member */
				const struct ctype *rt = ctype_resolve(fty);
				if (rt->kind != CT_STRUCT && rt->kind != CT_UNION)
					break;
			} else if (!is_punct(p, ':')) {
				fty = declarator(p, ds.type, &fname, 0);
				if (!fty) {
					ok = 0;
					break;
				}
			}
			if (accept(p, ':')) {
				uint64_t w = 0;
				uint64_t s = 0;
				uint32_t a = 1;
				ok = const_count(p, &w, "the bit-field's width");
				if (!ok)
					break;
				if (int_kind_of(fty) < 0 || ctype_layout(p->t, fty, &s, &a) != 0)
					ok = fail(p, "bit-field '%s' has a type that is no integer", fname ? fname->text : "");
				else if (w > s * 8)
					ok = fail(p, "bit-field '%s' is wider than its type", fname ? fname->text : "");
				else if (w == 0 && fname)
					ok = fail(p, "bit-field '%s' has no width", fname->text);
				if (!ok)
					break;
				width = (int64_t)w;
			}
			ok = attributes(p, &fa);
			if (!ok)
				break;
			if (fa.mode) {
				ok = fail(p, "the mode or vector_size attribute is not supported");
				break;
			}
			if (ctype_resolve(fty)->kind == CT_FUNC) {
				ok = fail(p, "member '%s' is a function", fname ? fname->text : "");
				break;
			}
			struct cfield *f = field_push(p, &fv);
			f->name = fname ? fname->text : NULL;
			f->type = fty;
			f->bit_width = (int32_t)width;
			f->sp = fname ? fname->sp : cur(p)->sp;
			if (fv.n > fx_cap) {
				uint32_t cap = fx_cap ? fx_cap * 2 : 8;
				struct fextra *nx = arena_alloc(&p->t->mem, (size_t)cap * sizeof *nx);
				if (fx_cap)
					memcpy(nx, fx, (size_t)fx_cap * sizeof *nx);
				fx = nx;
				fx_cap = cap;
			}
			fx[fv.n - 1].packed = fa.packed;
			fx[fv.n - 1].aligned = fa.aligned;
			if (accept(p, ','))
				continue;
			break;
		}
		if (ok)
			ok = expect(p, ';', "';'");
	}
	p->depth--;
	r->nfields = 0;
	if (!ok)
		return NULL;
	p->i++;   /* the } */
	if (!attributes(p, &at))
		return NULL;
	r->packed = at.packed;
	r->fields = fv.v;
	r->nfields = fv.n;
	if (!layout_record(p, r, fx, pack, at.aligned)) {
		r->nfields = 0;
		r->fields = NULL;
		return NULL;
	}
	r->complete = 1;
	if (!name)
		r->sp = open->sp;
	struct c_decl *d = add_decl(p, CD_STRUCT, r->name, ty, name ? name : open);
	(void)d;
	(void)outer;
	return ty;
}

/* enum, after the keyword. */
static const struct ctype *enum_spec(struct parser *p)
{
	struct attrs at = {0};
	const struct ctok *kwtok = &p->tok[p->i - 1];
	const struct cabi *abi = p->t->abi;
	if (!attributes(p, &at))
		return NULL;
	const struct ctok *name = NULL;
	if (cur(p)->kind == TK_IDENT && kw(p) == K_NONE) {
		name = cur(p);
		p->i++;
	}
	if (!attributes(p, &at))
		return NULL;
	struct ctype *ty = NULL;
	struct tag *g = name ? tag_find(p, name->text) : NULL;
	if (g) {
		if (g->type->kind != CT_ENUM) {
			fail(p, "'%s' is declared as another kind of tag", name->text);
			return NULL;
		}
		ty = g->type;
	} else {
		if (!name && !is_punct(p, '{')) {
			fail(p, "expected a tag or '{' after enum");
			return NULL;
		}
		ty = type_new(p, CT_ENUM, NULL);
		ty->en = arena_alloc(&p->t->mem, sizeof *ty->en);
		ty->en->name = name ? name->text : NULL;
		ty->en->sp = name ? name->sp : kwtok->sp;
		ty->en->id = name ? 0 : ++p->t->nenums;
		ty->en->underlying = CT_INT;
		if (name && !p->in_macro) {
			uint32_t h = name_hash(name->text);
			g = arena_alloc(&p->t->mem, sizeof *g);
			g->name = name->text;
			g->type = ty;
			g->next = p->tags[h];
			p->tags[h] = g;
		}
	}
	if (!is_punct(p, '{'))
		return ty;
	struct cenum *en = ty->en;
	const struct ctok *open = cur(p);
	if (en->complete) {
		fail(p, "enum '%s' is defined twice", en->name ? en->name : "");
		return NULL;
	}
	if (p->in_macro) {
		fail(p, "a type is defined in a macro");
		return NULL;
	}
	p->i++;
	struct cenumerator *items = NULL;
	uint32_t n = 0, cap = 0;
	int64_t next = 0, lo = 0, hi = 0;
	int over = 0;      /* the next implicit value does not fit 64 bits */
	while (!is_punct(p, '}')) {
		const struct ctok *id = cur(p);
		struct attrs ea = {0};
		if (id->kind != TK_IDENT || kw(p) != K_NONE) {
			char w[80];
			fail(p, "expected an enumerator %s", where(id, w, sizeof w));
			return NULL;
		}
		p->i++;
		if (!attributes(p, &ea))
			return NULL;
		int64_t v = next;
		if (accept(p, '=')) {
			struct cval cvl;
			if (!const_expr(p, &cvl, 1) || !is_int(p, &cvl))
				return NULL;
			if (kind_unsigned(abi, cvl.kind) && (int64_t)cvl.v < 0) {
				fail(p, "enumerator '%s' does not fit 64 bits signed", id->text);
				return NULL;
			}
			v = (int64_t)cvl.v;
		} else if (over) {
			fail(p, "enumerator '%s' overflows", id->text);
			return NULL;
		}
		if (sym_find(p, id->text)) {
			fail(p, "enumerator '%s' is already declared", id->text);
			return NULL;
		}
		if (n == cap) {
			uint32_t ncap = cap ? cap * 2 : 8;
			struct cenumerator *ni = arena_alloc(&p->t->mem, (size_t)ncap * sizeof *ni);
			if (n)
				memcpy(ni, items, (size_t)n * sizeof *ni);
			items = ni;
			cap = ncap;
		}
		items[n].name = id->text;
		items[n].value = v;
		items[n].sp = id->sp;
		n++;
		/* in scope at once: a later enumerator may be written with it */
		sym_add(p, id->text, SY_ENUMCONST, p->basic[CT_INT])->value = v;
		if (v < lo)
			lo = v;
		if (v > hi)
			hi = v;
		over = v == INT64_MAX;
		next = over ? v : v + 1;
		if (!accept(p, ','))
			break;
	}
	if (!expect(p, '}', "'}'"))
		return NULL;
	if (n == 0) {
		fail(p, "an enum without enumerators");
		return NULL;
	}
	if (!attributes(p, &at))
		return NULL;
	/* The type it is laid out as (C11 6.7.2.2p4 leaves it to the
	 * implementation; GCC's choice, docs/cparse.md §4.3). */
	static const uint8_t uns_order[] = {CT_UCHAR, CT_USHORT, CT_UINT, CT_ULONG, CT_ULLONG};
	static const uint8_t sig_order[] = {CT_SCHAR, CT_SHORT, CT_INT, CT_LONG, CT_LLONG};
	int underlying = CT_LLONG;
	for (int k = abi->short_enums || at.packed ? 0 : 2; k < 5; k++) {
		unsigned bits = abi->size[sig_order[k]] * 8u;
		int64_t smin = bits >= 64 ? INT64_MIN : -((int64_t)1 << (bits - 1));
		int64_t smax = bits >= 64 ? INT64_MAX : ((int64_t)1 << (bits - 1)) - 1;
		uint64_t umax = bits >= 64 ? UINT64_MAX : ((uint64_t)1 << bits) - 1;
		if (lo >= 0 && (uint64_t)hi <= umax) {
			underlying = uns_order[k];
			break;
		}
		if (lo >= smin && hi <= smax) {
			underlying = sig_order[k];
			break;
		}
	}
	en->items = items;
	en->nitems = n;
	en->underlying = (uint8_t)underlying;
	en->complete = 1;
	if (!name)
		en->sp = open->sp;
	add_decl(p, CD_ENUM, en->name, ty, name ? name : open);
	return ty;
}

/* ---- declaration specifiers ------------------------------------------------------ */

static int declspec(struct parser *p, struct declspec *ds)
{
	int base = 0, nlong = 0, nshort = 0, nsigned = 0, nunsigned = 0, seen = 0;
	unsigned quals = 0;
	const struct ctype *ty = NULL;
	memset(ds, 0, sizeof *ds);
	if (!enter(p))
		return 0;
	for (;;) {
		const struct ctok *t = cur(p);
		int k = kw_of(p, t);
		if (k == K_NONE) {
			const struct sym *s = seen ? NULL : typedef_at(p, t);
			if (!s)
				break;
			ty = s->type;
			seen = 1;
			p->i++;
			continue;
		}
		if (k == K_ATTRIBUTE || k == K_EXTENSION) {
			if (!attributes(p, &ds->at))
				goto bad;
			continue;
		}
		p->i++;
		switch (k) {
		case K_TYPEDEF: case K_EXTERN: case K_STATIC: case K_AUTO: case K_REGISTER:
			if (ds->storage && ds->storage != k) {
				fail(p, "two storage classes");
				goto bad;
			}
			ds->storage = (uint8_t)k;
			break;
		case K_THREAD: ds->flags |= CDF_THREAD; break;
		case K_INLINE: ds->flags |= CDF_INLINE; break;
		case K_NORETURN: ds->flags |= CDF_NORETURN; break;
		case K_CONST: quals |= CQ_CONST; break;
		case K_VOLATILE: quals |= CQ_VOLATILE; break;
		case K_RESTRICT: quals |= CQ_RESTRICT; break;
		case K_ATOMIC:
			if (is_punct(p, '(')) {
				fail(p, "_Atomic(type) is not supported");
				goto bad;
			}
			quals |= CQ_ATOMIC;
			break;
		case K_ALIGNAS:
			if (!alignas_spec(p, &ds->at))
				goto bad;
			break;
		case K_VOID: case K_CHAR: case K_INT: case K_FLOAT: case K_DOUBLE: case K_BOOL: case K_VALIST:
			if (base || ty) {
				fail(p, "two types in one declaration");
				goto bad;
			}
			base = k;
			seen = 1;
			break;
		case K_LONG: nlong++; seen = 1; break;
		case K_SHORT: nshort++; seen = 1; break;
		case K_SIGNED: nsigned++; seen = 1; break;
		case K_UNSIGNED: nunsigned++; seen = 1; break;
		case K_STRUCT: case K_UNION: case K_ENUM:
			if (seen) {
				fail(p, "two types in one declaration");
				goto bad;
			}
			ty = k == K_ENUM ? enum_spec(p) : record_spec(p, k == K_UNION, &ds->at);
			if (!ty)
				goto bad;
			seen = 1;
			break;
		case K_COMPLEX: fail(p, "_Complex is not supported"); goto bad;
		case K_INT128: fail(p, "__int128 is not supported"); goto bad;
		case K_FLOATN: fail(p, "'%s' is not supported", t->text); goto bad;
		case K_TYPEOF: fail(p, "typeof is not supported"); goto bad;
		default:
			p->i--;
			goto done;
		}
	}
done:
	if (!seen) {
		char w[80];
		fail(p, "expected a type %s", where(cur(p), w, sizeof w));
		goto bad;
	}
	if (ty) {
		if (base || nlong || nshort || nsigned || nunsigned) {
			fail(p, "two types in one declaration");
			goto bad;
		}
	} else {
		int kind = -1;
		int uns = nunsigned > 0;
		if (nsigned && nunsigned)
			kind = -1;
		else if (base == K_VOID && !nlong && !nshort && !nsigned && !nunsigned)
			kind = CT_VOID;
		else if (base == K_BOOL && !nlong && !nshort && !nsigned && !nunsigned)
			kind = CT_BOOL;
		else if (base == K_VALIST && !nlong && !nshort && !nsigned && !nunsigned)
			kind = CT_VALIST;
		else if (base == K_FLOAT && !nlong && !nshort && !nsigned && !nunsigned)
			kind = CT_FLOAT;
		else if (base == K_DOUBLE && !nshort && !nsigned && !nunsigned && nlong <= 1)
			kind = nlong ? CT_LDOUBLE : CT_DOUBLE;
		else if (base == K_CHAR && !nlong && !nshort)
			kind = uns ? CT_UCHAR : nsigned ? CT_SCHAR : CT_CHAR;
		else if ((base == 0 || base == K_INT) && nshort == 1 && !nlong)
			kind = uns ? CT_USHORT : CT_SHORT;
		else if ((base == 0 || base == K_INT) && !nshort && nlong <= 2)
			kind = (nlong == 0 ? CT_INT : nlong == 1 ? CT_LONG : CT_LLONG) + uns;
		if (kind < 0) {
			fail(p, "these type specifiers make no type");
			goto bad;
		}
		ty = p->basic[kind];
	}
	if (ds->at.mode) {
		fail(p, "the mode or vector_size attribute is not supported");
		goto bad;
	}
	ds->type = qualified(p, ty, quals, 0);
	if (ds->at.noreturn)
		ds->flags |= CDF_NORETURN;
	p->depth--;
	return 1;
bad:
	p->depth--;
	return 0;
}

/* ---- declarators --------------------------------------------------------------- */

struct suffix {
	uint8_t is_func, incomplete, variadic, noproto;
	uint64_t count;
	struct cparam *params;
	uint32_t nparams;
};

/* A parameter list after its '('. */
static int params(struct parser *p, struct suffix *s)
{
	struct cparam *v = NULL;
	uint32_t n = 0, cap = 0;
	s->is_func = 1;
	if (accept(p, ')')) {
		s->noproto = 1;
		return 1;
	}
	if (kw(p) == K_VOID && p->i + 1 < p->n && p->tok[p->i + 1].kind == TK_PUNCT &&
	    p->tok[p->i + 1].punct == ')') {
		p->i += 2;
		return 1;
	}
	for (;;) {
		if (accept(p, P_ELLIPSIS)) {
			s->variadic = 1;
			break;
		}
		struct declspec ds;
		const struct ctok *name = NULL;
		struct attrs at = {0};
		if (!declspec(p, &ds))
			return 0;
		if (ds.storage && ds.storage != K_REGISTER)
			return fail(p, "a storage class in a parameter");
		const struct ctype *ty = declarator(p, ds.type, &name, 1);
		if (!ty || !attributes(p, &at))
			return 0;
		const struct ctype *r = ctype_resolve(ty);
		if (r->kind == CT_VOID)
			return fail(p, "a parameter of type void");
		/* C11 6.7.6.3p7, p8: arrays and functions are passed as pointers */
		if (r->kind == CT_ARRAY) {
			ty = derive(p, CT_PTR, r->base);
		} else if (r->kind == CT_FUNC) {
			ty = derive(p, CT_PTR, ty);
		}
		if (!ty)
			return 0;
		if (n == cap) {
			uint32_t ncap = cap ? cap * 2 : 4;
			struct cparam *nv = arena_alloc(&p->t->mem, (size_t)ncap * sizeof *nv);
			if (n)
				memcpy(nv, v, (size_t)n * sizeof *nv);
			v = nv;
			cap = ncap;
		}
		v[n].name = name ? name->text : NULL;
		v[n].type = ty;
		n++;
		if (!accept(p, ','))
			break;
	}
	s->params = v;
	s->nparams = n;
	return expect(p, ')', "')'");
}

/* An array declarator's [ ] after its '['. */
static int array_suffix(struct parser *p, struct suffix *s)
{
	for (;;) {
		int k = kw(p);
		if (k != K_STATIC && k != K_CONST && k != K_VOLATILE && k != K_RESTRICT && k != K_ATOMIC)
			break;
		p->i++;
	}
	if (accept(p, ']')) {
		s->incomplete = 1;
		return 1;
	}
	if (is_punct(p, '*') && p->i + 1 < p->n && p->tok[p->i + 1].kind == TK_PUNCT &&
	    p->tok[p->i + 1].punct == ']')
		return fail(p, "a variable length array");
	if (!const_count(p, &s->count, "the array's size")) {
		/* say what a size that is no constant is */
		return 0;
	}
	return expect(p, ']', "']'");
}

static const struct ctype *declarator(struct parser *p, const struct ctype *base, const struct ctok **name,
				      int abstract_ok)
{
	const struct ctype *result = NULL;
	if (!enter(p))
		return NULL;
	for (;;) {
		struct attrs at = {0};
		if (!attributes(p, &at))
			goto out;
		if (is_punct(p, '^')) {
			fail(p, "a block pointer");
			goto out;
		}
		if (!accept(p, '*'))
			break;
		unsigned quals = 0;
		for (;;) {
			int k = kw(p);
			if (k == K_CONST)
				quals |= CQ_CONST;
			else if (k == K_VOLATILE)
				quals |= CQ_VOLATILE;
			else if (k == K_RESTRICT)
				quals |= CQ_RESTRICT;
			else if (k == K_ATOMIC)
				quals |= CQ_ATOMIC;
			else
				break;
			p->i++;
		}
		struct ctype *pt = derive(p, CT_PTR, base);
		if (!pt)
			goto out;
		pt->quals = (uint8_t)quals;
		base = pt;
	}
	/* ( declarator ): a group when what follows the ( cannot start a
	 * parameter list */
	uint32_t inner_start = 0, inner_end = 0;
	int group = 0;
	if (is_punct(p, '(')) {
		const struct ctok *n = &p->tok[p->i + 1 < p->n ? p->i + 1 : p->n];
		int nk = kw_of(p, n);
		if ((n->kind == TK_PUNCT && (n->punct == '*' || n->punct == '(' || n->punct == '[' || n->punct == '^')) ||
		    (n->kind == TK_IDENT && nk == K_NONE && !typedef_at(p, n)) ||
		    (nk == K_ATTRIBUTE && !abstract_ok)) {
			group = 1;
			inner_start = p->i + 1;
			if (!skip_group(p))
				goto out;
			inner_end = p->i - 1;
		}
	}
	if (!group) {
		const struct ctok *t = cur(p);
		if (t->kind == TK_IDENT && kw_of(p, t) == K_NONE) {
			*name = t;
			p->i++;
		} else if (!abstract_ok) {
			char w[80];
			fail(p, "expected a name %s", where(t, w, sizeof w));
			goto out;
		}
	}
	/* the suffixes bind tighter than the pointers and apply right to left */
	struct suffix sfx[CPARSE_MAX_DEPTH];
	int ns = 0;
	for (;;) {
		struct suffix s = {0};
		if (accept(p, '[')) {
			if (!array_suffix(p, &s))
				goto out;
		} else if (accept(p, '(')) {
			if (!params(p, &s))
				goto out;
		} else {
			break;
		}
		if (ns == CPARSE_MAX_DEPTH) {
			fail(p, "more than CPARSE_MAX_DEPTH = %d array and function declarators", CPARSE_MAX_DEPTH);
			goto out;
		}
		sfx[ns++] = s;
	}
	const struct ctype *ty = base;
	for (int k = ns - 1; k >= 0; k--) {
		const struct ctype *r = ctype_resolve(ty);
		struct ctype *d;
		if (sfx[k].is_func) {
			if (r->kind == CT_ARRAY || r->kind == CT_FUNC) {
				fail(p, "a function returning %s", r->kind == CT_ARRAY ? "an array" : "a function");
				goto out;
			}
			d = derive(p, CT_FUNC, ty);
			if (!d)
				goto out;
			d->params = sfx[k].params;
			d->nparams = sfx[k].nparams;
			d->variadic = sfx[k].variadic;
			d->noproto = sfx[k].noproto;
			for (uint32_t i = 0; i < d->nparams; i++)
				if (d->params[i].type->depth >= d->depth) {
					if (d->params[i].type->depth >= CPARSE_MAX_DEPTH) {
						fail(p, "type nested deeper than CPARSE_MAX_DEPTH = %d", CPARSE_MAX_DEPTH);
						goto out;
					}
					d->depth = (uint8_t)(d->params[i].type->depth + 1);
				}
		} else {
			if (r->kind == CT_FUNC || r->kind == CT_VOID) {
				fail(p, "an array of %s", r->kind == CT_VOID ? "void" : "functions");
				goto out;
			}
			if (r->kind == CT_ARRAY && r->incomplete) {
				fail(p, "an array of arrays without a size");
				goto out;
			}
			d = derive(p, CT_ARRAY, ty);
			if (!d)
				goto out;
			d->count = sfx[k].count;
			d->incomplete = sfx[k].incomplete;
		}
		ty = d;
	}
	if (group) {
		uint32_t after = p->i;
		p->i = inner_start;
		ty = declarator(p, ty, name, abstract_ok);
		if (ty && p->i != inner_end) {
			fail(p, "unexpected '%s' in a declarator", cur(p)->text);
			ty = NULL;
		}
		p->i = after;
		if (!ty)
			goto out;
		if (!abstract_ok && !*name) {
			fail(p, "expected a name in the declarator");
			goto out;
		}
	}
	result = ty;
out:
	p->depth--;
	return result;
}

static const struct ctype *type_name(struct parser *p)
{
	struct declspec ds;
	const struct ctok *name = NULL;
	if (!declspec(p, &ds))
		return NULL;
	if (ds.storage) {
		fail(p, "a storage class in a type name");
		return NULL;
	}
	const struct ctype *ty = declarator(p, ds.type, &name, 1);
	if (ty && name) {
		fail(p, "a name in a type name");
		return NULL;
	}
	if (ty && ds.at.aligned)
		ty = qualified(p, ty, 0, ds.at.aligned);
	return ty;
}

/* ---- external declarations ----------------------------------------------------- */

/* _Static_assert(expr, "message"); at the keyword. One that fails is
 * listed as skipped: it says the layout here is not the header's. */
static int static_assert_decl(struct parser *p)
{
	const struct ctok *at = cur(p);
	struct cval v;
	p->i++;
	uint32_t open = p->i;
	if (!is_punct(p, '('))
		return fail(p, "expected '(' after _Static_assert");
	p->i++;
	const char *why = p->why;
	int known = const_expr(p, &v, 1) && !v.ptr;
	if (!known)
		p->why = why;   /* an expression the parser cannot value is not checked */
	p->i = open;
	if (!skip_group(p))
		return 0;
	if (known && v.v == 0 && !p->in_macro)
		add_skip(p, at->sp, (at->flags & TF_BUILTIN) != 0, "_Static_assert", "the assertion fails here");
	accept(p, ';');
	return 1;
}

/* Declares name as kind with that type; 0 (failed) when it is already
 * something else. *fresh: it was not declared before. */
static int declare(struct parser *p, const struct ctok *name, int kind, const struct ctype *type, int *fresh)
{
	struct sym *s = sym_find(p, name->text);
	*fresh = !s;
	if (!s) {
		sym_add(p, name->text, kind, type);
		return 1;
	}
	if (s->kind != kind)
		return fail(p, "'%s' is already declared as something else", name->text);
	if (!types_equal(s->type, type))
		return fail(p, "'%s' is already declared with another type", name->text);
	return 1;
}

/* What a skipped declaration is called: its first tokens. */
static const char *first_tokens(struct parser *p, uint32_t start, uint32_t end)
{
	char buf[64];
	size_t n = 0;
	buf[0] = 0;
	for (uint32_t i = start; i < end && i < start + 6; i++) {
		size_t l = strlen(p->tok[i].text);
		if (n + l + 6 > sizeof buf) {
			if (n + 4 < sizeof buf)
				n += (size_t)snprintf(buf + n, sizeof buf - n, "%s...", n ? " " : "");
			break;
		}
		n += (size_t)snprintf(buf + n, sizeof buf - n, "%s%s", n ? " " : "", p->tok[i].text);
	}
	return intern_cstr(&p->t->names, buf);
}

/* From the start of a declaration that failed to its end: the ';' at the
 * top level, or the '}' of a function body. */
static void recover(struct parser *p, uint32_t start)
{
	uint32_t depth = 0;
	uint32_t i = start;
	int after_name = 0;   /* the bracket at depth 0 follows a name: f( */
	int old_style = 0;    /* f(a, b) int a; ... : declarations up to the body */
	for (; i < p->n; i++) {
		const struct ctok *t = &p->tok[i];
		if (t->kind != TK_PUNCT)
			continue;
		if (t->punct == '(' || t->punct == '[') {
			if (depth++ == 0)
				after_name = t->punct == '(' && i > start && p->tok[i - 1].kind == TK_IDENT &&
					     kw_of(p, &p->tok[i - 1]) == K_NONE;
		} else if (t->punct == ')' || t->punct == ']') {
			if (depth && --depth == 0 && after_name && i + 1 < p->n && p->tok[i + 1].kind == TK_IDENT &&
			    starts_type(p, &p->tok[i + 1]) && kw_of(p, &p->tok[i + 1]) != K_ATTRIBUTE)
				old_style = 1;
		} else if (t->punct == '{') {
			if (depth == 0) {
				/* a function's body ends the declaration; a struct's,
				 * an enum's or an initializer's does not */
				uint32_t b = i;
				int body = 1;
				if (b > start && p->tok[b - 1].kind == TK_PUNCT && p->tok[b - 1].punct == '=')
					body = 0;
				if (b > start && p->tok[b - 1].kind == TK_IDENT) {
					int k = kw_of(p, &p->tok[b - 1]);
					if (k == K_NONE && b - 1 > start)
						k = kw_of(p, &p->tok[b - 2]);
					if (k == K_STRUCT || k == K_UNION || k == K_ENUM)
						body = 0;
				}
				uint32_t save = p->i;
				const char *why = p->why;
				p->i = i;
				int closed = skip_group(p);
				i = p->i;
				p->i = save;
				p->why = why;
				if (!closed || body)
					break;
				i--;
				continue;
			}
			depth++;
		} else if (t->punct == '}') {
			if (depth == 0) {
				/* a stray }: it ends nothing of ours; step over it */
				i++;
				break;
			}
			depth--;
		} else if (t->punct == ';' && !old_style) {
			/* outside braces a ; is in no bracket: one that is not closed
			 * ends here */
			i++;
			break;
		}
	}
	p->i = i > start ? i : start + 1;
	if (p->i > p->n)
		p->i = p->n;
}

static void external_decl(struct parser *p)
{
	uint32_t start = p->i;
	const struct ctok *first = cur(p);
	const struct ctok *named = NULL;
	p->why = NULL;
	p->depth = 0;
	p->depth_reported = 0;
	if (accept(p, ';'))
		return;
	int k = kw(p);
	if (k == K_STATIC_ASSERT) {
		if (!static_assert_decl(p))
			goto skipped;
		return;
	}
	if (k == K_PRAGMA) {
		p->i++;
		if (!is_punct(p, '(') || !skip_group(p))
			goto skipped;
		return;
	}
	if (k == K_ASM) {
		fail(p, "assembly at file scope");
		goto skipped;
	}
	if (is_punct(p, '}') && p->linkage_depth) {
		p->linkage_depth--;
		p->i++;
		return;
	}
	if (k == K_EXTERN && p->i + 1 < p->n && p->tok[p->i + 1].kind == TK_STRING) {
		/* extern "C" { ... } or extern "C" declaration */
		p->i += 2;
		if (accept(p, '{'))
			p->linkage_depth++;
		return;
	}
	struct declspec ds;
	if (!declspec(p, &ds))
		goto skipped;
	if (accept(p, ';'))
		return;
	for (int first_d = 1;; first_d = 0) {
		struct attrs at = ds.at;
		const struct ctok *name = NULL;
		if (!attributes(p, &at))
			goto skipped;
		const struct ctype *ty = declarator(p, ds.type, &name, 0);
		if (!ty)
			goto skipped;
		named = name;
		if (!attributes(p, &at))
			goto skipped;
		if (at.mode) {
			fail(p, "the mode or vector_size attribute is not supported");
			goto skipped;
		}
		if (at.aligned && ds.storage == K_TYPEDEF)
			ty = qualified(p, ty, 0, at.aligned);
		const struct ctype *r = ctype_resolve(ty);
		int flags = ds.flags | (ds.storage == K_STATIC ? CDF_STATIC : 0) | (ds.storage == K_EXTERN ? CDF_EXTERN : 0) |
			    (at.noreturn ? CDF_NORETURN : 0);
		int fresh;
		if (ds.storage == K_TYPEDEF) {
			if (is_punct(p, '=') || is_punct(p, '{')) {
				fail(p, "a typedef with an initializer");
				goto skipped;
			}
			struct ctype *td = derive(p, CT_TYPEDEF, ty);
			if (!td)
				goto skipped;
			td->name = name->text;
			if (!declare(p, name, SY_TYPEDEF, td, &fresh))
				goto skipped;
			if (fresh)
				add_decl(p, CD_TYPEDEF, name->text, td, name);
		} else if (r->kind == CT_FUNC) {
			int body = first_d && is_punct(p, '{');
			if (!body && !is_punct(p, ',') && !is_punct(p, ';')) {
				if (starts_type(p, cur(p)))
					fail(p, "an old-style function definition");
				else
					expect(p, ';', "';'");
				goto skipped;
			}
			if (body && !skip_group(p))
				goto skipped;
			if (!declare(p, name, SY_FUNC, ty, &fresh))
				goto skipped;
			if (fresh || body) {
				struct c_decl *d = add_decl(p, body ? CD_INLINE : CD_FUNC, name->text, ty, name);
				d->flags = (uint8_t)flags;
			}
			if (body)
				return;
		} else {
			if (r->kind == CT_VOID) {
				fail(p, "'%s' is declared void", name->text);
				goto skipped;
			}
			if (accept(p, '=')) {
				/* the initializer is not read: to the , or ; outside brackets */
				flags |= CDF_INIT;
				while (p->i < p->n && !is_punct(p, ',') && !is_punct(p, ';')) {
					const struct ctok *t = cur(p);
					if (t->kind == TK_PUNCT && (t->punct == '(' || t->punct == '[' || t->punct == '{')) {
						if (!skip_group(p))
							goto skipped;
					} else if (t->kind == TK_PUNCT && (t->punct == ')' || t->punct == ']' || t->punct == '}')) {
						fail(p, "unbalanced brackets");
						goto skipped;
					} else {
						p->i++;
					}
				}
			}
			if (!declare(p, name, SY_VAR, ty, &fresh))
				goto skipped;
			if (fresh) {
				struct c_decl *d = add_decl(p, CD_VAR, name->text, ty, name);
				d->flags = (uint8_t)flags;
			}
		}
		if (accept(p, ','))
			continue;
		if (!expect(p, ';', "';'"))
			goto skipped;
		return;
	}
skipped:
	recover(p, start);
	add_skip(p, first->sp, (first->flags & TF_BUILTIN) != 0,
		 named ? named->text : first_tokens(p, start, p->i), p->why);
}

/* ---- macros as constants --------------------------------------------------------- */

static int float_text(const char *s)
{
	int digits = 0, dot = 0, exp = 0, hex = s[0] == '0' && (s[1] == 'x' || s[1] == 'X');
	if (hex)
		s += 2;
	for (; *s; s++) {
		if ((*s >= '0' && *s <= '9') || (hex && ((*s >= 'a' && *s <= 'f') || (*s >= 'A' && *s <= 'F')))) {
			digits++;
		} else if (*s == '.' && !dot && !exp) {
			dot = 1;
		} else if (!exp && digits && (hex ? (*s == 'p' || *s == 'P') : (*s == 'e' || *s == 'E'))) {
			exp = 1;
			if (s[1] == '+' || s[1] == '-')
				s++;
			if (!(s[1] >= '0' && s[1] <= '9'))
				return 0;
			hex = 0;
		} else {
			break;
		}
	}
	if (!digits || (!dot && !exp))
		return 0;
	if (*s == 'f' || *s == 'F' || *s == 'l' || *s == 'L')
		s++;
	return *s == 0;
}

static void macro_constants(struct parser *p)
{
	const struct cmacro_info *ms;
	uint32_t n = cpp_macros(p->pp, &ms);
	char *str = arena_alloc(&p->t->mem, 4096);
	for (uint32_t m = 0; m < n; m++) {
		const struct cmacro_info *mi = &ms[m];
		struct ctok at = {mi->name, mi->sp, TK_IDENT, mi->builtin ? TF_BUILTIN : 0, 0};
		if (mi->builtin)
			continue;
		if (mi->function_like) {
			add_skip(p, mi->sp, 0, mi->name, "a function-like macro");
			continue;
		}
		if (mi->nbody == 0)
			continue;
		uint32_t nt;
		const struct ctok *toks = cpp_expand_macro(p->pp, mi, &nt);
		if (!toks) {
			add_skip(p, mi->sp, 0, mi->name, "the macro does not expand on its own");
			continue;
		}
		if (nt == 0)
			continue;
		/* adjacent string literals */
		size_t len = 0;
		uint32_t k = 0;
		int wide = 0;
		while (k < nt && toks[k].kind == TK_STRING && cstring_bytes(toks[k].text, str, 4095, &len) == 0) {
			wide |= toks[k].text[0] == 'L' || toks[k].text[0] == 'U' || (toks[k].text[0] == 'u' && toks[k].text[1] != '8');
			k++;
		}
		if (k == nt && wide) {
			add_skip(p, mi->sp, 0, mi->name, "a wide string");
			continue;
		}
		if (k == nt) {
			struct c_decl *d = add_decl(p, CD_CONST, mi->name, NULL, &at);
			d->const_kind = CC_STRING;
			d->text = arena_strndup(&p->t->mem, str, len);
			d->text_len = (uint32_t)len;
			continue;
		}
		/* a floating constant, in parentheses or with a sign */
		uint32_t a = 0, b = nt;
		while (b - a >= 3 && toks[a].kind == TK_PUNCT && toks[a].punct == '(' && toks[b - 1].kind == TK_PUNCT &&
		       toks[b - 1].punct == ')') {
			a++;
			b--;
		}
		int sign = b - a == 2 && toks[a].kind == TK_PUNCT && (toks[a].punct == '-' || toks[a].punct == '+');
		if (b - a == 1u + (uint32_t)sign && toks[b - 1].kind == TK_NUMBER && float_text(toks[b - 1].text)) {
			struct c_decl *d = add_decl(p, CD_CONST, mi->name, NULL, &at);
			char num[80];
			snprintf(num, sizeof num, "%s%.70s", sign && toks[a].punct == '-' ? "-" : "", toks[b - 1].text);
			d->const_kind = CC_FLOAT;
			d->text = arena_strndup(&p->t->mem, num, strlen(num));
			continue;
		}
		struct cval v;
		p->tok = toks;
		p->n = nt;
		p->i = 0;
		p->why = NULL;
		p->depth = 0;
		p->depth_reported = 0;
		if (const_expr(p, &v, 1) && (p->i == nt || fail(p, "'%s' after the constant", cur(p)->text))) {
			struct c_decl *d = add_decl(p, CD_CONST, mi->name, v.ptr ? v.ptr : p->basic[v.kind], &at);
			d->const_kind = v.ptr ? CC_ADDRESS : CC_INT;
			d->value = v.v;
		} else {
			add_skip(p, mi->sp, 0, mi->name, p->why);
		}
	}
}

/* ---- the run ------------------------------------------------------------------- */

static void print_tokens(const struct ctok *toks, uint32_t n, FILE *out)
{
	for (uint32_t i = 0; i < n; i++) {
		const struct ctok *t = &toks[i], *prev = i ? &toks[i - 1] : NULL;
		if (prev && (t->flags & TF_BOL))
			fputc('\n', out);
		else if (prev && ((t->flags & TF_SPACE) || (prev->kind != TK_PUNCT && t->kind != TK_PUNCT) ||
				  (prev->kind == TK_PUNCT && t->kind == TK_PUNCT &&
				   !strchr("()[]{};,", t->text[0]) && !strchr("()[]{};,", prev->text[0]))))
			fputc(' ', out);
		fputs(t->text, out);
	}
	if (n)
		fputc('\n', out);
}

int cparse_run(struct cparse *t, const struct cparse_opts *o, const char *const *headers, int n)
{
	memset(t, 0, sizeof *t);
	arena_init(&t->mem, 256 * 1024);
	intern_init(&t->names);
	t->abi = o->abi ? o->abi : cabi_default();
	const struct ctok *toks;
	uint32_t ntoks;
	struct cpp *pp = cpp_run(t, o, headers, n, &toks, &ntoks);
	if (o->pp_out) {
		print_tokens(toks, ntoks, o->pp_out);
		cpp_free(pp);
		return t->nheaders ? 0 : -1;
	}
	struct parser *p = arena_alloc(&t->mem, sizeof *p);
	p->t = t;
	p->pp = pp;
	p->tok = toks;
	p->n = ntoks;
	for (size_t i = 0; i < sizeof keywords / sizeof keywords[0]; i++)
		sym_add(p, intern_cstr(&t->names, keywords[i].name), SY_KEYWORD, NULL)->value = keywords[i].kw;
	for (int k = 0; k < CT__NBASIC; k++)
		p->basic[k] = type_new(p, k, NULL);
	while (p->i < p->n)
		external_decl(p);
	p->in_macro = 1;
	macro_constants(p);
	cpp_free(pp);
	return t->nheaders ? 0 : -1;
}

void cparse_free(struct cparse *t)
{
	intern_free(&t->names);
	arena_free(&t->mem);
	memset(t, 0, sizeof *t);
}
