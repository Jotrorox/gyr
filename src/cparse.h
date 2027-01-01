/* The bundled C preprocessor and declaration parser (docs/cparse.md).
 *
 * cparse_run() preprocesses a list of headers as one translation unit
 * (src/cpp.c) and parses its declarations (src/cparse.c) into the table
 * below: types with their layouts on the target's C ABI, typedefs,
 * functions, variables, the constants object-like macros expand to, and
 * the list of what was skipped. Nothing here knows Gyr's types: tasks 52
 * (extern "C") and 54 (gyr bindgen) read this table.
 *
 * Everything is allocated in the table's arena and lives until
 * cparse_free(). Names are NUL-terminated and compare with strcmp()
 * (inside one table equal names are also equal pointers). */
#ifndef GYR_CPARSE_H
#define GYR_CPARSE_H

#include "arena.h"
#include "diag.h"
#include "intern.h"

#include <stdint.h>
#include <stdio.h>

/* ---- limits (docs/cparse.md §8) ------------------------------------------ */

#define CPP_MAX_INCLUDE_DEPTH 64       /* nested #include */
#define CPP_MAX_INCLUDES 8192          /* #include directives carried out in one run */
#define CPP_MAX_FILES 2048             /* distinct files read */
#define CPP_MAX_DIRS 256               /* search directories: -I, then [c] headers */
#define CPP_MAX_COND_DEPTH 64          /* nested #if in one file */
#define CPP_MAX_EXPAND_DEPTH 200       /* macro expansions open at once */
#define CPP_MAX_PARAMS 127             /* parameters of one macro (C11 5.2.4.1) */
#define CPP_MAX_EXPANSION 65536        /* tokens in one macro's replacement */
#define CPP_MAX_WORK 8000000           /* token steps of one run */
#define CPP_MAX_TOKENS 2000000         /* tokens handed to the parser */
#define CPP_MAX_PACK_DEPTH 16          /* #pragma pack(push) */
#define CPARSE_MAX_DEPTH 64            /* nesting of declarators, types and expressions */
#define CPARSE_MAX_SIZE 0x7fffffffu    /* bytes of one object */

/* ---- the target's C ABI (docs/cparse.md §4.1) ------------------------------- */

enum ctype_kind {
	CT_VOID,
	CT_BOOL,
	CT_CHAR, CT_SCHAR, CT_UCHAR,
	CT_SHORT, CT_USHORT,
	CT_INT, CT_UINT,
	CT_LONG, CT_ULONG,
	CT_LLONG, CT_ULLONG,
	CT_FLOAT, CT_DOUBLE, CT_LDOUBLE,
	CT_VALIST,     /* __builtin_va_list */
	CT__NBASIC,
	CT_PTR = CT__NBASIC,
	CT_ARRAY,
	CT_FUNC,
	CT_STRUCT,
	CT_UNION,
	CT_ENUM,
	CT_TYPEDEF,    /* a typedef name; base is what it names */
};

struct cabi {
	const char *name;                  /* "ilp32", "avr", "arm", "rv32" */
	uint8_t size[CT__NBASIC];          /* bytes, by kind */
	uint8_t align[CT__NBASIC];
	uint8_t ptr_size, ptr_align;
	uint8_t char_signed;
	uint8_t short_enums;               /* an enum is the smallest type that holds its values */
	uint8_t anon_bitfield_align;       /* an unnamed bit-field's type aligns the record (AAPCS) */
	uint8_t int16, int32, int64;       /* the kinds of int16_t, int32_t, int64_t (unsigned: +1) */
	uint8_t size_t_, ptrdiff, intptr, wchar; /* the kinds of size_t, ptrdiff_t, intptr_t, wchar_t */
	const char *defines;               /* the target's own predefined macros, as #define lines */
};

/* The ABI by name; NULL when there is none of that name. */
const struct cabi *cabi_find(const char *name);
/* The ABI of a manifest's arch ("Avr25", "ArmV6m", "Rv32imc"): NULL when
 * the arch belongs to no ABI known here. */
const struct cabi *cabi_of_arch(const char *arch);
/* What a compiler for that arch predefines beside its ABI's macros, as
 * #define lines into buf ("ArmV6m": __ARM_ARCH 6 and __ARM_ARCH_6M__;
 * "Rv32imac": __riscv_mul, __riscv_atomic, __riscv_compressed). */
void cabi_arch_defines(const char *arch, char *buf, size_t cap);
/* Additional macros for a canonical WebAssembly host and its feature set. */
void cabi_wasm_defines(const char *host, int scalar, char *buf, size_t cap);
void cabi_android_defines(uint32_t minimum, char *buf, size_t cap);
void cabi_darwin_defines(const char *host, uint32_t minimum, char *buf, size_t cap);
/* The model used when no target is named: "ilp32". */
const struct cabi *cabi_default(void);

/* ---- types ------------------------------------------------------------------ */

enum { CQ_CONST = 1, CQ_VOLATILE = 2, CQ_RESTRICT = 4, CQ_ATOMIC = 8 };

struct crecord;
struct cenum;

/* A type. Immutable once made; a qualified type is a copy with quals set. */
struct ctype {
	uint8_t kind;                      /* enum ctype_kind */
	uint8_t quals;                     /* CQ_* */
	uint8_t variadic;                  /* CT_FUNC: ends in ... */
	uint8_t noproto;                   /* CT_FUNC: declared with () */
	uint8_t incomplete;                /* CT_ARRAY: [] (a flexible array member, an extern array) */
	uint8_t depth;                     /* derivations and typedefs down to a basic type or a tag */
	uint32_t align;                    /* an aligned attribute or _Alignas on it; 0: none */
	const struct ctype *base;          /* pointee, element, return type, typedef's type */
	uint64_t count;                    /* CT_ARRAY: elements */
	const struct cparam *params;       /* CT_FUNC */
	uint32_t nparams;
	const char *name;                  /* CT_TYPEDEF: the typedef's name */
	struct crecord *rec;               /* CT_STRUCT, CT_UNION */
	struct cenum *en;                  /* CT_ENUM */
};

struct cparam {
	const char *name;                  /* NULL when the prototype names none */
	const struct ctype *type;          /* arrays and functions already adjusted to pointers */
};

struct cfield {
	const char *name;                  /* NULL: an unnamed bit-field or an anonymous struct/union */
	const struct ctype *type;
	uint64_t offset;                   /* bytes from the start of the record (a bit-field's:
					    * of the byte its first bit is in) */
	int32_t bit_width;                 /* -1 when not a bit-field */
	uint64_t bit_offset;               /* a bit-field's first bit, from the start of the record,
					    * bit 0 the least significant of byte 0 (the parts are
					    * little-endian) */
	span sp;
};

struct crecord {
	uint8_t is_union;
	uint8_t complete;                  /* its { } was seen */
	uint8_t laid_out;                  /* size, align and the offsets are valid */
	uint8_t packed;
	const char *name;                  /* the tag; NULL when anonymous */
	struct cfield *fields;
	uint32_t nfields;
	uint64_t size;
	uint32_t align;
	uint32_t id;                       /* anonymous records are numbered in the dump */
	span sp;                           /* the tag, or the keyword */
};

struct cenumerator {
	const char *name;
	int64_t value;
	span sp;
};

struct cenum {
	const char *name;                  /* the tag; NULL when anonymous */
	uint8_t complete;
	uint8_t underlying;                /* the integer kind it is laid out as */
	struct cenumerator *items;
	uint32_t nitems;
	uint32_t id;
	span sp;
};

/* ---- declarations ----------------------------------------------------------- */

enum cdecl_kind {
	CD_TYPEDEF,
	CD_STRUCT,     /* a struct or union defined (type->rec) */
	CD_ENUM,       /* an enum defined (type->en) */
	CD_FUNC,       /* a prototype */
	CD_VAR,        /* an object declared */
	CD_INLINE,     /* a function with a body: present, not translated */
	CD_CONST,      /* an object-like macro that is a constant */
};

enum { CDF_STATIC = 1, CDF_EXTERN = 2, CDF_INLINE = 4, CDF_NORETURN = 8, CDF_INIT = 16,
       CDF_THREAD = 32 };

enum cconst_kind { CC_INT, CC_STRING, CC_FLOAT, CC_ADDRESS };

struct c_decl {
	uint8_t kind;                      /* enum cdecl_kind */
	uint8_t flags;                     /* CDF_* */
	uint8_t builtin;                   /* from a bundled header or the prelude */
	uint8_t const_kind;                /* CD_CONST: enum cconst_kind */
	const char *name;                  /* NULL for an anonymous record or enum */
	const struct ctype *type;          /* CD_CONST CC_INT: the constant's integer type;
					    * CC_ADDRESS: the pointer type it is cast to */
	uint64_t value;                    /* CC_INT: the value (two's complement in its type);
					    * CC_ADDRESS: the address */
	const char *text;                  /* CC_STRING: the bytes; CC_FLOAT: the literal */
	uint32_t text_len;                 /* CC_STRING: bytes (text may hold NULs) */
	span sp;
};

struct cskip {
	span sp;
	uint8_t builtin;
	const char *what;                  /* the name it would have declared, or its first tokens */
	const char *why;
};

struct cparse_opts {
	const struct cabi *abi;            /* NULL: cabi_default() */
	const char *const *dirs;           /* search directories, in order */
	int ndirs;
	const char *const *defs;           /* -D NAME or NAME=VALUE */
	int ndefs;
	const char *arch_defines;          /* cabi_arch_defines() of the part's arch, or NULL */
	FILE *pp_out;                      /* not NULL: print the preprocessed tokens there and
					    * parse nothing (gyr cparse -E) */
};

struct cparse {
	arena mem;
	intern_table names;
	const struct cabi *abi;
	struct c_decl *decls;               /* in source order; the constants last, in the order
					    * their macros were first defined */
	uint32_t ndecls, decls_cap;
	struct cskip *skips;               /* in source order, then the macros' */
	uint32_t nskips, skips_cap;
	const char **files;                /* every file read, in the order first read */
	uint32_t nfiles, files_cap;
	uint32_t *header_ids;              /* diagnostic file IDs of the named input headers */
	int nheaders;
	uint32_t ntokens;                  /* tokens the preprocessor handed to the parser */
	uint32_t nrecords, nenums;         /* ids given to anonymous records and enums */
};

/* Preprocesses and parses the headers as one translation unit, in order.
 * Errors (a file that cannot be read, a malformed directive, a limit) go
 * through diag.h and are counted there; what the parser does not
 * understand is no error but an entry of t->skips. Always leaves t valid;
 * returns 0, or -1 when no header could be read at all. */
int cparse_run(struct cparse *t, const struct cparse_opts *o, const char *const *headers, int n);
void cparse_free(struct cparse *t);

/* The first declaration of that name and kind (kind < 0: any), or NULL. */
const struct c_decl *cparse_find(const struct cparse *t, const char *name, int kind);

/* A type's size and alignment in bytes on t->abi: 0, or -1 when it has
 * none (void, a function, an incomplete record or array). */
int ctype_layout(const struct cparse *t, const struct ctype *ty, uint64_t *size, uint32_t *align);
/* The type with its typedefs resolved (qualifiers are those of the outermost). */
const struct ctype *ctype_resolve(const struct ctype *ty);
/* "int", "unsigned long", ... for a basic kind. */
const char *ctype_kind_name(int kind);
/* A declaration of `name` with that type as C writes it ("int (*f)(void)");
 * name may be NULL or "". Returns buf. */
char *ctype_text(const struct ctype *ty, const char *name, char *buf, size_t cap);

/* The dump (docs/cparse.md §7). what: CPARSE_DUMP_* or'ed together. */
enum {
	CPARSE_DUMP_DECLS = 1,     /* the ABI line, declarations, layouts, constants */
	CPARSE_DUMP_SKIPPED = 2,   /* the skipped list */
	CPARSE_DUMP_FILES = 4,     /* the files read */
	CPARSE_DUMP_BUILTIN = 8,   /* also what the bundled headers declare */
};
void cparse_dump(const struct cparse *t, FILE *out, int what);
/* The layouts as C11 _Static_assert lines (size, alignment and the offset
 * of every member that is not a bit-field), for a C compiler of the
 * target to check (test/cparse/abi/check.sh). */
void cparse_dump_asserts(const struct cparse *t, FILE *out);

/* The bundled headers (src/cparse_hdrs.c): the text of <name>, or NULL. */
const char *cparse_builtin_header(const char *name);

/* [c] headers of the gyr.toml at path: the directories, joined to the
 * file's own, into dirs (arena a), at most max. Returns the number read,
 * or -1 after reporting what is wrong with the table. A file without [c]
 * gives 0. */
int cparse_toml_headers(const char *path, arena *a, const char **dirs, int max);
/* C imports are resolved before the full manifest is loaded. */
struct cparse_target {
	char name[64];
	uint32_t ios_minimum, android_minimum;
};

/* The same, and [c] defines into defs (*ndefs counts them, at most
 * maxdefs) and the project target into target (docs/bindgen.md §5). */
int cparse_toml_c(const char *path, arena *a, const char **dirs, int max, const char **defs, int maxdefs,
		  int *ndefs, struct cparse_target *target);

/* ---- between cpp.c and cparse.c -------------------------------------------- */

enum ctok_kind {
	TK_EOF,
	TK_IDENT,
	TK_NUMBER,     /* a pp-number */
	TK_CHAR,       /* 'a', L'a', u'a', U'a' */
	TK_STRING,     /* "a", L"a", u8"a", u"a", U"a" */
	TK_PUNCT,
	TK_OTHER,      /* a byte that starts no token, an unterminated literal */
};

enum {
	P_ARROW = 256, P_INC, P_DEC, P_SHL, P_SHR, P_LE, P_GE, P_EQ, P_NE, P_ANDAND, P_OROR,
	P_ELLIPSIS, P_HASHHASH, P_ASSIGNOP,
};

enum { TF_BOL = 1, TF_SPACE = 2, TF_NOEXPAND = 4, TF_BUILTIN = 8, TF_PASTED = 16 };

struct ctok {
	const char *text;                  /* interned spelling */
	span sp;                           /* where it is in a file; a macro's tokens: where the
					    * macro was invoked */
	uint8_t kind;
	uint8_t flags;
	uint16_t punct;                    /* TK_PUNCT: the character, or P_* */
};

struct cmacro_info {
	const char *name;
	span sp;
	uint8_t function_like, builtin;
	const struct ctok *body;           /* the replacement list as written */
	uint32_t nbody;
};

struct cpp;

/* Preprocesses the headers; the tokens end with a TK_EOF. */
struct cpp *cpp_run(struct cparse *t, const struct cparse_opts *o, const char *const *headers,
		    int n, const struct ctok **toks, uint32_t *ntoks);
/* The macros still defined at the end, in the order first defined. */
uint32_t cpp_macros(struct cpp *pp, const struct cmacro_info **out);
/* A macro's replacement list fully expanded with the final definitions.
 * Returns the tokens (arena), *n their number; NULL when a limit was hit. */
const struct ctok *cpp_expand_macro(struct cpp *pp, const struct cmacro_info *m, uint32_t *n);
void cpp_free(struct cpp *pp);
/* Whether the file is a bundled header or the prelude. */
int cpp_file_builtin(const struct cpp *pp, uint32_t file);
/* The record alignment #pragma pack set at a token index (0: none). */
uint32_t cpp_pack_at(const struct cpp *pp, uint32_t tok_index);

/* The value of a pp-number as an integer constant on abi: 0 and *kind its
 * type (CT_INT..CT_ULLONG) per C11 6.4.4.1; -1 when it is not an integer
 * constant; -2 when it fits no type. */
int cnum_int(const struct cabi *abi, const char *text, uint64_t *value, int *kind);
/* A character constant's value (C11 6.4.4.4; multi-character constants
 * as GCC values them): 0, or -1 when malformed. */
int cchar_value(const struct cabi *abi, const char *text, int64_t *value);
/* A string literal's bytes without the quotes and with the escapes
 * decoded, appended to buf at *len (cap bytes): 0, or -1 when malformed
 * or too long. A prefix (L, u, U, u8) is accepted and ignored. */
int cstring_bytes(const char *text, char *buf, size_t cap, size_t *len);

#endif
