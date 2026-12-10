/* The bundled C parser's text: a type as C writes it, the dump of the
 * declaration table, and the layouts as _Static_assert lines
 * (docs/cparse.md §7). */

#include "cparse.h"

#include <inttypes.h>
#include <string.h>

static void quals_text(unsigned quals, char *buf, size_t cap)
{
	snprintf(buf, cap, "%s%s%s", quals & CQ_CONST ? "const " : "", quals & CQ_VOLATILE ? "volatile " : "",
		 quals & CQ_ATOMIC ? "_Atomic " : "");
}

static void tag_text(const struct ctype *ty, char *buf, size_t cap)
{
	if (ty->kind == CT_ENUM) {
		if (ty->en->name)
			snprintf(buf, cap, "enum %s", ty->en->name);
		else
			snprintf(buf, cap, "enum <anon %u>", ty->en->id);
	} else if (ty->rec->name) {
		snprintf(buf, cap, "%s %s", ty->rec->is_union ? "union" : "struct", ty->rec->name);
	} else {
		snprintf(buf, cap, "%s <anon %u>", ty->rec->is_union ? "union" : "struct", ty->rec->id);
	}
}

/* The declaration of `inner` (a declarator so far) with type ty. The
 * recursion is as deep as the type, which the parser bounds. */
static void decl_text(const struct ctype *ty, const char *inner, char *out, size_t cap)
{
	char tmp[1024], q[40];
	switch (ty->kind) {
	case CT_PTR:
		snprintf(q, sizeof q, "%s%s%s%s", ty->quals & CQ_CONST ? "const " : "",
			 ty->quals & CQ_VOLATILE ? "volatile " : "", ty->quals & CQ_RESTRICT ? "restrict " : "",
			 ty->quals & CQ_ATOMIC ? "_Atomic " : "");
		if (!inner[0] && q[0])
			q[strlen(q) - 1] = 0;
		if (ty->base->kind == CT_ARRAY || ty->base->kind == CT_FUNC)
			snprintf(tmp, sizeof tmp, "(*%s%s)", q, inner);
		else
			snprintf(tmp, sizeof tmp, "*%s%s", q, inner);
		decl_text(ty->base, tmp, out, cap);
		return;
	case CT_ARRAY:
		if (ty->incomplete)
			snprintf(tmp, sizeof tmp, "%s[]", inner);
		else
			snprintf(tmp, sizeof tmp, "%s[%" PRIu64 "]", inner, ty->count);
		decl_text(ty->base, tmp, out, cap);
		return;
	case CT_FUNC: {
		size_t n = (size_t)snprintf(tmp, sizeof tmp, "%s(", inner);
		if (n >= sizeof tmp)
			n = sizeof tmp - 1;
		for (uint32_t i = 0; i < ty->nparams && n + 8 < sizeof tmp; i++) {
			char one[512];
			decl_text(ty->params[i].type, ty->params[i].name ? ty->params[i].name : "", one, sizeof one);
			int r = snprintf(tmp + n, sizeof tmp - n, "%s%s", i ? ", " : "", one);
			n += r > 0 ? (size_t)r : 0;
			if (n >= sizeof tmp)
				n = sizeof tmp - 1;
		}
		snprintf(tmp + n, sizeof tmp - n, "%s)", ty->variadic ? (ty->nparams ? ", ..." : "...")
							       : ty->nparams || ty->noproto ? "" : "void");
		decl_text(ty->base, tmp, out, cap);
		return;
	}
	default: {
		char spec[200];
		quals_text(ty->quals, q, sizeof q);
		if (ty->kind == CT_TYPEDEF)
			snprintf(spec, sizeof spec, "%s", ty->name);
		else if (ty->kind < CT__NBASIC)
			snprintf(spec, sizeof spec, "%s", ctype_kind_name(ty->kind));
		else
			tag_text(ty, spec, sizeof spec);
		snprintf(out, cap, "%s%s%s%s", q, spec, inner[0] ? " " : "", inner);
		return;
	}
	}
}

char *ctype_text(const struct ctype *ty, const char *name, char *buf, size_t cap)
{
	decl_text(ty, name ? name : "", buf, cap);
	return buf;
}

static void loc(FILE *out, span sp)
{
	uint32_t line = 0, col = 0;
	if (sp.file < diag_file_count()) {
		diag_line_col(sp.file, sp.start, &line, &col);
		fprintf(out, "%s:%u: ", diag_file(sp.file)->name, line);
	}
}

static void string_text(FILE *out, const char *s, uint32_t len)
{
	fputc('"', out);
	for (uint32_t i = 0; i < len; i++) {
		unsigned char ch = (unsigned char)s[i];
		if (ch == '"' || ch == '\\')
			fprintf(out, "\\%c", ch);
		else if (ch == '\n')
			fputs("\\n", out);
		else if (ch == '\t')
			fputs("\\t", out);
		else if (ch == '\r')
			fputs("\\r", out);
		else if (ch < 0x20 || ch == 0x7f)
			fprintf(out, "\\x%02x", ch);
		else
			fputc(ch, out);
	}
	fputc('"', out);
}

static void flags_text(unsigned flags, char *buf, size_t cap)
{
	snprintf(buf, cap, "%s%s%s%s%s", flags & CDF_EXTERN ? "extern " : "", flags & CDF_STATIC ? "static " : "",
		 flags & CDF_THREAD ? "_Thread_local " : "", flags & CDF_INLINE ? "inline " : "",
		 flags & CDF_NORETURN ? "_Noreturn " : "");
}

static void dump_record(const struct cparse *t, FILE *out, const struct c_decl *d)
{
	const struct crecord *r = d->type->rec;
	char text[1100];
	tag_text(d->type, text, sizeof text);
	fprintf(out, "%s: size %" PRIu64 ", align %u%s\n", text, r->size, r->align, r->packed ? ", packed" : "");
	for (uint32_t i = 0; i < r->nfields; i++) {
		const struct cfield *f = &r->fields[i];
		ctype_text(f->type, f->name ? f->name : "", text, sizeof text);
		if (f->bit_width >= 0)
			fprintf(out, "  %6" PRIu64 ".%u :%-2d %s\n", f->bit_offset / 8, (unsigned)(f->bit_offset % 8),
				f->bit_width, text);
		else
			fprintf(out, "  %6" PRIu64 "       %s\n", f->offset, text);
	}
	(void)t;
}

void cparse_dump(const struct cparse *t, FILE *out, int what)
{
	const struct cabi *a = t->abi;
	uint32_t counts[CD_CONST + 1] = {0}, nunions = 0, nskipped = 0;
	char text[1100], fl[80];
	if (what & CPARSE_DUMP_FILES) {
		for (uint32_t i = 0; i < t->nfiles; i++)
			fprintf(out, "%s\n", t->files[i]);
		if (!(what & (CPARSE_DUMP_DECLS | CPARSE_DUMP_SKIPPED)))
			return;
	}
	fprintf(out, "abi %s: char %s, short %u, int %u, long %u, long long %u/%u, pointer %u, float %u, "
		     "double %u/%u, long double %u/%u, enums %s\n",
		a->name, a->char_signed ? "signed" : "unsigned", a->size[CT_SHORT], a->size[CT_INT],
		a->size[CT_LONG], a->size[CT_LLONG], a->align[CT_LLONG], a->ptr_size, a->size[CT_FLOAT],
		a->size[CT_DOUBLE], a->align[CT_DOUBLE], a->size[CT_LDOUBLE], a->align[CT_LDOUBLE],
		a->short_enums ? "short" : "int");
	for (uint32_t i = 0; i < t->ndecls; i++) {
		const struct c_decl *d = &t->decls[i];
		uint64_t size = 0;
		uint32_t align = 0;
		if (d->builtin && !(what & CPARSE_DUMP_BUILTIN))
			continue;
		counts[d->kind]++;
		if (d->kind == CD_STRUCT && d->type->rec->is_union)
			nunions++;
		if (!(what & CPARSE_DUMP_DECLS))
			continue;
		loc(out, d->sp);
		switch (d->kind) {
		case CD_TYPEDEF:
			fprintf(out, "typedef %s = %s", d->name, ctype_text(d->type->base, "", text, sizeof text));
			if (ctype_layout(t, d->type, &size, &align) == 0)
				fprintf(out, ": size %" PRIu64 ", align %u", size, align);
			fputc('\n', out);
			break;
		case CD_STRUCT:
			dump_record(t, out, d);
			break;
		case CD_ENUM: {
			const struct cenum *en = d->type->en;
			tag_text(d->type, text, sizeof text);
			fprintf(out, "%s: %s\n", text, ctype_kind_name(en->underlying));
			for (uint32_t k = 0; k < en->nitems; k++)
				fprintf(out, "         %s = %" PRId64 "\n", en->items[k].name, en->items[k].value);
			break;
		}
		case CD_FUNC:
		case CD_VAR:
		case CD_INLINE:
			flags_text(d->flags, fl, sizeof fl);
			fprintf(out, "%s %s%s%s\n", d->kind == CD_FUNC ? "fn" : d->kind == CD_VAR ? "var" : "inline", fl,
				ctype_text(d->type, d->name, text, sizeof text), d->flags & CDF_INIT ? " = ..." : "");
			break;
		case CD_CONST:
			fprintf(out, "const %s = ", d->name);
			if (d->const_kind == CC_STRING) {
				string_text(out, d->text, d->text_len);
				fputs(": string\n", out);
			} else if (d->const_kind == CC_FLOAT) {
				fprintf(out, "%s: float\n", d->text);
			} else if (d->const_kind == CC_ADDRESS) {
				fprintf(out, "0x%" PRIx64 ": address %s\n", d->value, ctype_text(d->type, "", text, sizeof text));
			} else {
				int k = d->type->kind;
				int uns = k == CT_UINT || k == CT_ULONG || k == CT_ULLONG;
				if (uns && d->value >= 10)
					fprintf(out, "%" PRIu64 " (0x%" PRIx64 ")", d->value, d->value);
				else if (uns)
					fprintf(out, "%" PRIu64, d->value);
				else
					fprintf(out, "%" PRId64, (int64_t)d->value);
				fprintf(out, ": %s\n", ctype_kind_name(k));
			}
			break;
		}
	}
	for (uint32_t i = 0; i < t->nskips; i++)
		nskipped += !t->skips[i].builtin || (what & CPARSE_DUMP_BUILTIN);
	if ((what & CPARSE_DUMP_SKIPPED) && nskipped) {
		fprintf(out, "skipped:\n");
		for (uint32_t i = 0; i < t->nskips; i++) {
			const struct cskip *s = &t->skips[i];
			if (s->builtin && !(what & CPARSE_DUMP_BUILTIN))
				continue;
			fputs("  ", out);
			loc(out, s->sp);
			fprintf(out, "%s: %s\n", s->what, s->why);
		}
	}
	fprintf(out, "summary: %u typedefs, %u structs, %u unions, %u enums, %u functions, %u variables, "
		     "%u with a body, %u constants, %u skipped\n",
		counts[CD_TYPEDEF], counts[CD_STRUCT] - nunions, nunions, counts[CD_ENUM], counts[CD_FUNC],
		counts[CD_VAR], counts[CD_INLINE], counts[CD_CONST], nskipped);
}

void cparse_dump_asserts(const struct cparse *t, FILE *out)
{
	char spec[300];
	for (uint32_t i = 0; i < t->ndecls; i++) {
		const struct c_decl *d = &t->decls[i];
		uint64_t size = 0;
		uint32_t align = 0;
		if (d->builtin)
			continue;
		if (d->kind == CD_CONST) {
			/* a constant's value and, for an integer, its type (C11 6.5.1.1) */
			if (d->const_kind == CC_STRING) {
				fprintf(out, "_Static_assert(sizeof(%s) == %u, \"%s is not %u bytes\");\n", d->name,
					d->text_len + 1, d->name, d->text_len + 1);
			} else if (d->const_kind == CC_INT) {
				int k = d->type->kind;
				int uns = k == CT_UINT || k == CT_ULONG || k == CT_ULLONG;
				char val[48];
				if (uns)
					snprintf(val, sizeof val, "%" PRIu64 "ULL", d->value);
				else if ((int64_t)d->value == INT64_MIN)
					snprintf(val, sizeof val, "(-9223372036854775807LL - 1)");
				else
					snprintf(val, sizeof val, "%" PRId64 "LL", (int64_t)d->value);
				fprintf(out, "_Static_assert((%s) == %s, \"%s is not %s\");\n", d->name, val, d->name, val);
				fprintf(out, "_Static_assert(_Generic((%s), %s: 1, default: 0), \"%s is not %s\");\n", d->name,
					ctype_kind_name(k), d->name, ctype_kind_name(k));
			}
			continue;
		}
		if (d->kind == CD_ENUM) {
			const struct cenum *en = d->type->en;
			for (uint32_t k = 0; k < en->nitems; k++)
				fprintf(out, "_Static_assert(%s == %" PRId64 "LL, \"%s is not %" PRId64 "\");\n",
					en->items[k].name, en->items[k].value, en->items[k].name, en->items[k].value);
		}
		if (d->kind == CD_TYPEDEF) {
			if (ctype_layout(t, d->type, &size, &align) != 0)
				continue;
			snprintf(spec, sizeof spec, "%s", d->name);
		} else if ((d->kind == CD_STRUCT || d->kind == CD_ENUM) && d->name) {
			if (ctype_layout(t, d->type, &size, &align) != 0)
				continue;
			snprintf(spec, sizeof spec, "%s %s", d->kind == CD_ENUM ? "enum" :
				 d->type->rec->is_union ? "union" : "struct", d->name);
		} else {
			continue;
		}
		fprintf(out, "_Static_assert(sizeof(%s) == %" PRIu64 ", \"sizeof(%s) is not %" PRIu64 "\");\n", spec,
			size, spec, size);
		fprintf(out, "_Static_assert(_Alignof(%s) == %u, \"_Alignof(%s) is not %u\");\n", spec, align, spec,
			align);
		const struct ctype *r = ctype_resolve(d->type);
		if ((r->kind != CT_STRUCT && r->kind != CT_UNION) || !r->rec->laid_out)
			continue;
		/* an anonymous record is reached through the first typedef of it only */
		if (d->kind == CD_TYPEDEF && (r->rec->name || d->type->base->kind == CT_TYPEDEF))
			continue;
		for (uint32_t k = 0; k < r->rec->nfields; k++) {
			const struct cfield *f = &r->rec->fields[k];
			if (!f->name || f->bit_width >= 0)
				continue;
			fprintf(out, "_Static_assert(__builtin_offsetof(%s, %s) == %" PRIu64 ", \"offsetof(%s, %s) is not %"
				     PRIu64 "\");\n", spec, f->name, f->offset, spec, f->name, f->offset);
		}
	}
}
